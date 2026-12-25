/* plotter_hp7470a.cpp — the HP 7470A plotter Device. See
 * docs/hardware/plotter-device.md and plotter_hp7470a.h.
 *
 * The HP-GL parser is transplanted logic-for-logic from the legacy
 * src/plotter.cpp HpglPlotter (the parity oracle, acid test 1): the same
 * byte filter (control chars dropped — ESC sequences fall apart into ignored
 * fragments exactly as they do on the oracle), the same handler bodies, and
 * the parameter format, clipping and label layout both take from
 * plotter_page.h. Around it: UART engines adapted from rs232.cpp (roles
 * reversed — the plotter receives on serial.txd and transmits on serial.rxd),
 * the 255-byte input buffer, XON/XOFF, and the query responder. */

#include "plotter_hp7470a.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <new>

#include "plotter_page.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace {

constexpr float PLT_MAX_X = plotter_page::kMaxX;
constexpr float PLT_MAX_Y = plotter_page::kMaxY;
// HP-GL coordinates are 16-bit signed integers (HP 7470A manual, ch. 2).
constexpr float PLT_COORD_MIN = -32768.0f;
constexpr float PLT_COORD_MAX = 32767.0f;

constexpr uint32_t PLOTTER_MAX_SEGS = PLOTTER_HP7470A_MAX_SEGS;
constexpr uint16_t INBUF_SIZE = 255;
constexpr uint8_t RESP_SIZE = 32;
constexpr uint16_t CMDBUF_SIZE = 256;
constexpr int MAX_PARAMS = CMDBUF_SIZE / 2;  // a digit and a comma each
// A list of points this long is plotted as it comes in (points_so_far()).
constexpr uint16_t POINTS_FROM = CMDBUF_SIZE / 2;
// Label text collected before it is plotted: whole segments, so that a long
// line does not split elsewhere.
constexpr uint16_t LABEL_PIECE = 4 * plotter_page::kMaxRun;
static_assert(LABEL_PIECE < CMDBUF_SIZE);
// plotter_state::label_open: the label has been plotted up to `label`. No byte
// of older snapshots, which have text or zeros there.
constexpr uint8_t LABEL_OPEN = 0xA5;
constexpr float kDefaultCharHeight = 0.269f;  // cm
constexpr float kDefaultPatternLen = 492.9f;  // 4 % of the default P1-P2

// Input buffer service period, in byte times (10 bit times each). Two byte
// times per parsed byte — the mechanism (pen motion outpaced by the wire)
// that makes the buffer, ENQ answers, and XON/XOFF real. Deterministic.
constexpr uint32_t DRAIN_BYTE_TIMES = 2;

constexpr uint8_t XON = 0x11;
constexpr uint8_t XOFF = 0x13;
constexpr uint8_t ENQ = 0x05;
constexpr uint16_t XOFF_BELOW_FREE = 32;  // send XOFF when free < 32
constexpr uint16_t XON_ABOVE_FREE = 128;  // send XON when free > 128

struct plotter_state {
  uint8_t plugged = 0;
  uint16_t divisor = 1;  // DIP-fixed; bit time = divisor * 128 cycles

  // UART RX (samples serial.txd — the card's transmit line)
  uint8_t rx_phase = 0;  // 0 idle, 1 start verify, 2 data, 3 stop
  uint8_t rx_shift = 0;
  uint8_t rx_bits = 0;
  uint32_t rx_cycle = 0;
  uint8_t line_prev = 1;

  // UART TX (drives serial.rxd — responses + flow control)
  uint16_t tx_shift = 0;
  uint8_t tx_bits_left = 0;
  uint32_t tx_cycle = 0;
  uint8_t tx_level = 1;

  // 255-byte input buffer (ring)
  uint8_t inbuf[INBUF_SIZE] = {0};
  uint16_t in_head = 0;
  uint16_t in_count = 0;
  uint32_t drain_cnt = 0;  // master cycles until the next byte is serviced
  uint8_t flow_stopped = 0;
  uint8_t flow_pending = 0;  // XON/XOFF byte awaiting the TX line, 0 = none

  // Response ring (OS;/OD;/OI;/ENQ replies)
  uint8_t resp[RESP_SIZE] = {0};
  uint8_t resp_head = 0;
  uint8_t resp_count = 0;

  uint8_t label_open = 0;       // LABEL_OPEN, or anything else for no
  uint8_t label_line[8] = {0};  // then: where its line began, x and y
  uint8_t unused[55] = {0};     // keeps the layout of the saved state
  uint8_t error = 0;            // what OE answers and clears: 0 none, 1 unknown
                                // instruction, 2 too few parameters

  // HP-GL parser (the legacy HpglPlotter, flattened)
  char cmd[CMDBUF_SIZE] = {0};
  uint16_t cmd_len = 0;
  char label[CMDBUF_SIZE] = {0};
  uint16_t label_len = 0;
  uint8_t in_label = 0;
  char label_term = 0x03;

  float pen_x = 0, pen_y = 0;
  uint8_t pen_down = 0;
  int8_t selected_pen = 0;
  int8_t line_type = -1;
  float p1_x = plotter_page::kP1X, p1_y = plotter_page::kP1Y;
  float p2_x = plotter_page::kP2X, p2_y = plotter_page::kP2Y;
  uint8_t scaling_active = 0;
  float sc_xmin = 0, sc_xmax = 1, sc_ymin = 0, sc_ymax = 1;
  float win_x1 = 0, win_y1 = 0, win_x2 = PLT_MAX_X, win_y2 = PLT_MAX_Y;
  float char_width = 0.187f, char_height = 0.269f;
  float char_dir_run = 1, char_dir_rise = 0;
  float char_slant = 0;

  // The page
  uint32_t page_rev = 0;
  uint8_t page_overflow = 0;
  uint32_t seg_count = 0;

  // Format 3 of the saved state begins here: new fields go below, so a
  // format 2 blob stays the start of this one (plt_load()).
  float pattern_percent = plotter_page::kPatternPercent;  // LT's length

  PlotSeg segs[PLOTTER_MAX_SEGS];
};

plotter_state* self_of(void* self) { return static_cast<plotter_state*>(self); }

uint32_t bit_time(const plotter_state* s) {
  uint16_t div = s->divisor;
  if (div == 0) div = 1;
  return static_cast<uint32_t>(div) * 128u;
}

// ── the page ─────────────────────────────────────────────────────────────

void seg_push(plotter_state* s, const PlotSeg& seg) {
  if (s->seg_count >= PLOTTER_MAX_SEGS) {
    s->page_overflow = 1;  // silent stop at the cap; peek surfaces it
    return;
  }
  s->segs[s->seg_count++] = seg;
  s->page_rev++;
}

// Draws a line, circle or arc: what of it is inside the window, on the paper.
void draw(plotter_state* s, PlotSeg seg) {
  seg.pen = static_cast<uint8_t>(s->selected_pen);
  seg.line_type = s->line_type;
  if (s->line_type >= 0) {
    seg.pattern_len = std::hypot(s->p2_x - s->p1_x, s->p2_y - s->p1_y) *
                      s->pattern_percent / 100.0f;
  }
  plotter_page::clip(
      plotter_page::Window{s->win_x1, s->win_y1, s->win_x2, s->win_y2}, seg,
      [s](const PlotSeg& part) { seg_push(s, part); });
}

// ── coordinate transform (legacy tx/ty) ──────────────────────────────────

float txf(const plotter_state* s, float x) {
  if (!s->scaling_active) return x;
  float const frac = (x - s->sc_xmin) / (s->sc_xmax - s->sc_xmin);
  return s->p1_x + (frac * (s->p2_x - s->p1_x));
}

float tyf(const plotter_state* s, float y) {
  if (!s->scaling_active) return y;
  float const frac = (y - s->sc_ymin) / (s->sc_ymax - s->sc_ymin);
  return s->p1_y + (frac * (s->p2_y - s->p1_y));
}

// A distance along an axis, user units to plotter units.
float dxf(const plotter_state* s, float dx) { return txf(s, dx) - txf(s, 0); }
float dyf(const plotter_state* s, float dy) { return tyf(s, dy) - tyf(s, 0); }

// What a coordinate can hold; anything that is no number is out of range too.
float to_coord(float v) {
  return v >= PLT_COORD_MIN ? std::min(v, PLT_COORD_MAX) : PLT_COORD_MIN;
}

void hold_pen_in_range(plotter_state* s) {
  s->pen_x = to_coord(s->pen_x);
  s->pen_y = to_coord(s->pen_y);
}

void move_to(plotter_state* s, float x, float y) {
  x = to_coord(x);
  y = to_coord(y);
  if (s->pen_down && s->selected_pen > 0) {
    PlotSeg seg{};
    seg.type = 0;  // Line
    seg.x1 = s->pen_x;
    seg.y1 = s->pen_y;
    seg.x2 = x;
    seg.y2 = y;
    draw(s, seg);
  }
  s->pen_x = x;
  s->pen_y = y;
}

// ── command handlers (legacy bodies, flattened) ──────────────────────────

void default_p1p2(plotter_state* s) {
  s->p1_x = plotter_page::kP1X;
  s->p1_y = plotter_page::kP1Y;
  s->p2_x = plotter_page::kP2X;
  s->p2_y = plotter_page::kP2Y;
}

void default_window(plotter_state* s) {
  s->win_x1 = 0;
  s->win_y1 = 0;
  s->win_x2 = PLT_MAX_X;
  s->win_y2 = PLT_MAX_Y;
}

void cmd_IN(plotter_state* s) {
  s->pen_down = 0;
  s->selected_pen = 0;
  s->pen_x = 0;
  s->pen_y = 0;
  s->line_type = -1;
  s->pattern_percent = plotter_page::kPatternPercent;
  default_p1p2(s);
  s->scaling_active = 0;
  default_window(s);
  s->char_width = 0.187f;
  s->char_height = 0.269f;
  s->char_dir_run = 1;
  s->char_dir_rise = 0;
  s->char_slant = 0;
  s->label_term = 0x03;
  s->error = 0;
}

void cmd_DF(plotter_state* s) {
  default_window(s);
  s->line_type = -1;
  s->pattern_percent = plotter_page::kPatternPercent;
  s->scaling_active = 0;
  s->char_width = 0.187f;
  s->char_height = 0.269f;
  s->char_dir_run = 1;
  s->char_dir_rise = 0;
  s->char_slant = 0;
  s->label_term = 0x03;
}

void cmd_SP(plotter_state* s, const float* p, int n) {
  s->pen_down = 0;  // pen lifts during change
  const bool there = n != 0 && p[0] >= 0 && p[0] < 3;  // two pens, and none
  s->selected_pen = there ? static_cast<int8_t>(p[0]) : int8_t{0};
}

void cmd_PU(plotter_state* s, const float* p, int n) {
  s->pen_down = 0;
  for (int i = 0; i + 1 < n; i += 2) {
    s->pen_x = txf(s, p[i]);
    s->pen_y = tyf(s, p[i + 1]);
  }
}

void cmd_PD(plotter_state* s, const float* p, int n) {
  s->pen_down = 1;
  for (int i = 0; i + 1 < n; i += 2) move_to(s, txf(s, p[i]), tyf(s, p[i + 1]));
}

void cmd_PA(plotter_state* s, const float* p, int n) {
  for (int i = 0; i + 1 < n; i += 2) move_to(s, txf(s, p[i]), tyf(s, p[i + 1]));
}

void cmd_PR(plotter_state* s, const float* p, int n) {
  for (int i = 0; i + 1 < n; i += 2) {
    float const dx = s->scaling_active ? (p[i] / (s->sc_xmax - s->sc_xmin)) *
                                             (s->p2_x - s->p1_x)
                                       : p[i];
    float const dy =
        s->scaling_active
            ? (p[i + 1] / (s->sc_ymax - s->sc_ymin)) * (s->p2_y - s->p1_y)
            : p[i + 1];
    move_to(s, s->pen_x + dx, s->pen_y + dy);
  }
}

void cmd_CI(plotter_state* s, const float* p, int n) {
  if (n == 0) return;
  float radius = p[0];
  if (s->scaling_active)
    radius = (radius / (s->sc_xmax - s->sc_xmin)) * (s->p2_x - s->p1_x);
  if (s->selected_pen > 0) {
    PlotSeg seg{};
    seg.type = 1;  // Circle
    seg.x1 = s->pen_x;
    seg.y1 = s->pen_y;
    seg.radius = std::abs(radius);
    draw(s, seg);
  }
}

// An arc from the pen around (cx, cy), in plotter units.
void arc_to(plotter_state* s, float cx, float cy, float sweep) {
  float const dx = s->pen_x - cx;
  float const dy = s->pen_y - cy;
  float const radius = std::sqrt((dx * dx) + (dy * dy));
  float const start = std::atan2(dy, dx) * 180.0f / static_cast<float>(M_PI);
  if (s->selected_pen > 0 && radius > 0) {
    PlotSeg seg{};
    seg.type = 2;  // Arc
    seg.x1 = cx;
    seg.y1 = cy;
    seg.radius = radius;
    seg.start_angle = start;
    // More than one turn draws over the same circle.
    seg.sweep_angle = std::clamp(sweep, -360.0f, 360.0f);
    draw(s, seg);
  }
  // Move pen to arc endpoint
  float const end_angle = (start + sweep) * static_cast<float>(M_PI) / 180.0f;
  s->pen_x = cx + (radius * std::cos(end_angle));
  s->pen_y = cy + (radius * std::sin(end_angle));
}

void cmd_AA(plotter_state* s, const float* p, int n) {
  if (n < 3) return;
  arc_to(s, txf(s, p[0]), tyf(s, p[1]), p[2]);
}

void cmd_AR(plotter_state* s, const float* p, int n) {
  if (n < 3) return;
  arc_to(s, s->pen_x + dxf(s, p[0]), s->pen_y + dyf(s, p[1]), p[2]);
}

// The rectangle between the pen and (x2, y2), in plotter units.
void edge_rect(plotter_state* s, float x2, float y2) {
  if (s->selected_pen > 0) {
    float const x1 = s->pen_x;
    float const y1 = s->pen_y;
    auto add_line = [&](float ax, float ay, float bx, float by) {
      PlotSeg seg{};
      seg.type = 0;  // Line
      seg.x1 = ax;
      seg.y1 = ay;
      seg.x2 = bx;
      seg.y2 = by;
      draw(s, seg);
    };
    add_line(x1, y1, x2, y1);
    add_line(x2, y1, x2, y2);
    add_line(x2, y2, x1, y2);
    add_line(x1, y2, x1, y1);
  }
}

void cmd_EA(plotter_state* s, const float* p, int n) {
  if (n < 2) return;
  edge_rect(s, txf(s, p[0]), tyf(s, p[1]));
}

void cmd_ER(plotter_state* s, const float* p, int n) {
  if (n < 2) return;
  edge_rect(s, s->pen_x + dxf(s, p[0]), s->pen_y + dyf(s, p[1]));
}

void cmd_LT(plotter_state* s, const float* p, int n) {
  if (n == 0 || p[0] < 0) {
    s->line_type = -1;
    s->pattern_percent = plotter_page::kPatternPercent;
  } else if (p[0] < 7) {  // any other number changes nothing
    s->line_type = static_cast<int8_t>(p[0]);
    s->pattern_percent =
        n < 2 ? plotter_page::kPatternPercent
              : std::clamp(p[1], 0.0f, plotter_page::kPatternPercentMax);
  }
}

// Plots the text collected so far of the label the parser is in.
void plot_label(plotter_state* s) {
  uint16_t const len = s->label_len;
  s->label_len = 0;
  if (s->selected_pen == 0) return;
  plotter_page::LabelPen pen{s->pen_x, s->pen_y, s->pen_x, s->pen_y};
  if (s->label_open == LABEL_OPEN) {
    std::memcpy(&pen.line_x, s->label_line, 4);
    std::memcpy(&pen.line_y, s->label_line + 4, 4);
  }
  plotter_page::LabelStyle const style{s->char_width, s->char_height,
                                       s->char_dir_run, s->char_dir_rise};
  plotter_page::lay_out_label(
      plotter_page::Window{s->win_x1, s->win_y1, s->win_x2, s->win_y2}, style,
      s->label, len, pen,
      [&](float x, float y, const char* run, size_t run_len) {
        PlotSeg seg{};
        seg.type = 3;  // Label
        seg.pen = static_cast<uint8_t>(s->selected_pen);
        seg.x1 = x;
        seg.y1 = y;
        seg.line_type = -1;
        seg.start_angle = plotter_page::label_angle(style);
        seg.char_height = s->char_height;
        static_assert(sizeof(seg.text) == plotter_page::kMaxRun + 1);
        std::memcpy(seg.text, run, run_len);
        seg_push(s, seg);
      });
  s->pen_x = pen.x;
  s->pen_y = pen.y;
  hold_pen_in_range(s);
  s->label_open = LABEL_OPEN;
  std::memcpy(s->label_line, &pen.line_x, 4);
  std::memcpy(s->label_line + 4, &pen.line_y, 4);
}

void cmd_DT(plotter_state* s, const char* params, uint16_t len) {
  if (len != 0)
    s->label_term = params[0];
  else
    s->label_term = 0x03;
}

void cmd_SI(plotter_state* s, const float* p, int n) {
  if (n >= 2) {
    s->char_width = p[0];
    s->char_height = p[1];
  }
}

void cmd_DI(plotter_state* s, const float* p, int n) {
  if (n >= 2) {
    s->char_dir_run = p[0];
    s->char_dir_rise = p[1];
  }
}

void cmd_SC(plotter_state* s, const float* p, int n) {
  if (n >= 4) {
    float const xmin = p[0];
    float const xmax = p[1];
    float const ymin = p[2];
    float const ymax = p[3];
    // Reject degenerate ranges (division by zero downstream)
    if (xmax == xmin || ymax == ymin) return;
    s->sc_xmin = xmin;
    s->sc_xmax = xmax;
    s->sc_ymin = ymin;
    s->sc_ymax = ymax;
    s->scaling_active = 1;
  } else {
    s->scaling_active = 0;
  }
}

void cmd_IP(plotter_state* s, const float* p, int n) {
  if (n >= 4) {
    s->p1_x = p[0];
    s->p1_y = p[1];
    s->p2_x = p[2];
    s->p2_y = p[3];
  } else {
    default_p1p2(s);
  }
}

void cmd_IW(plotter_state* s, const float* p, int n) {
  if (n >= 4) {
    s->win_x1 = p[0];
    s->win_y1 = p[1];
    s->win_x2 = p[2];
    s->win_y2 = p[3];
  } else {
    default_window(s);
  }
}

// ── parameter parsing ────────────────────────────────────────────────────

// `params` is NUL-terminated.
int parse_params(const char* params, float* out) {
  int n = 0;
  while (n < MAX_PARAMS && plotter_page::next_param(&params, &out[n])) n++;
  return n;
}

// ── responses ───────────────────────────────────────────────

void resp_push(plotter_state* s, const char* str) {
  for (const char* c = str; *c; c++) {
    if (s->resp_count >= RESP_SIZE) return;  // ring full: drop (32 is ample)
    s->resp[(s->resp_head + s->resp_count) % RESP_SIZE] =
        static_cast<uint8_t>(*c);
    s->resp_count++;
  }
}

void resp_ints(plotter_state* s, std::initializer_list<float> values) {
  char buf[RESP_SIZE + 1];
  size_t at = 0;
  for (float const v : values)
    at += static_cast<size_t>(std::snprintf(buf + at, sizeof(buf) - at, "%ld,",
                                            std::lround(to_coord(v))));
  buf[at - 1] = '\r';
  resp_push(s, buf);
}

void answer_query(plotter_state* s, char m1) {
  switch (m1) {
    case 'S':
      // ready (16), and 32 while an error waits for OE
      resp_push(s, s->error != 0 ? "48\r" : "16\r");
      return;
    case 'D':
      resp_push(s, "0,0,10900,7650\r");  // plottable area, A4
      return;
    case 'I':
      resp_push(s, "7470A\r");  // model
      return;
    case 'A':  // where the pen is, plotter units, and whether it is down
      resp_ints(s, {s->pen_x, s->pen_y, s->pen_down != 0 ? 1.0f : 0.0f});
      return;
    case 'C': {  // the same in the program's own units
      if (!s->scaling_active) {
        answer_query(s, 'A');
        return;
      }
      float const w = s->p2_x - s->p1_x;
      float const h = s->p2_y - s->p1_y;
      float const x = w == 0 ? 0 : (s->pen_x - s->p1_x) / w;
      float const y = h == 0 ? 0 : (s->pen_y - s->p1_y) / h;
      char buf[RESP_SIZE + 1];
      std::snprintf(buf, sizeof(buf), "%.4f,%.4f,%d\r",
                    to_coord(s->sc_xmin + (x * (s->sc_xmax - s->sc_xmin))),
                    to_coord(s->sc_ymin + (y * (s->sc_ymax - s->sc_ymin))),
                    s->pen_down != 0 ? 1 : 0);
      resp_push(s, buf);
      return;
    }
    case 'E':  // the first error since the last OE or IN
      resp_ints(s, {static_cast<float>(s->error)});
      s->error = 0;
      return;
    case 'F':  // plotter units per mm
      resp_push(s, "40,40\r");
      return;
    case 'O':  // options: selects pens, draws arcs and circles
      resp_push(s, "0,1,0,0,1,0,0,0\r");
      return;
    case 'P':
      resp_ints(s, {s->p1_x, s->p1_y, s->p2_x, s->p2_y});
      return;
    case 'W':
      resp_ints(s, {s->win_x1, s->win_y1, s->win_x2, s->win_y2});
      return;
    default:
      if (s->error == 0) s->error = 1;
      return;
  }
}

// What the 7470A knows and this one passes over: nothing on the page depends on
// it, or it is not drawn yet.
bool ignored_instruction(char m0, char m1) {
  constexpr char kIgnored[] =
      "CA CP CS DR EW FT IM PT RA RR SA SL SM SR SS TL UC VS WG XT YT ";
  for (const char* k = kIgnored; *k != 0; k += 3)
    if (k[0] == m0 && k[1] == m1) return true;
  return false;
}

// The fewest parameters an instruction needs to do anything.
int params_needed(char m0, char m1) {
  if (m0 == 'A') return 3;  // AA, AR
  if (m0 == 'E' && (m1 == 'A' || m1 == 'R')) return 2;
  return m0 == 'C' && m1 == 'I' ? 1 : 0;
}

// ── command dispatch (legacy process_command) ────────────────────────────

void process_command(plotter_state* s, const char* cmd, uint16_t len) {
  if (len < 2) return;

  char const m0 =
      static_cast<char>(toupper(static_cast<unsigned char>(cmd[0])));
  char const m1 =
      static_cast<char>(toupper(static_cast<unsigned char>(cmd[1])));
  const char* params = cmd + 2;
  uint16_t const plen = static_cast<uint16_t>(len - 2);
  float p[MAX_PARAMS];

  if (m0 == 'I' && m1 == 'N') {
    cmd_IN(s);
    return;
  }
  if (m0 == 'D' && m1 == 'F') {
    cmd_DF(s);
    return;
  }
  if (m0 == 'L' && m1 == 'B') {
    // Reached only via a ';'-terminated LB (the byte feed normally switches
    // to label mode at the mnemonic) — kept for oracle fidelity.
    s->in_label = 1;
    s->label_open = 0;
    uint16_t const copy = plen < CMDBUF_SIZE ? plen : CMDBUF_SIZE - 1;
    std::memcpy(s->label, params, copy);
    s->label_len = copy;
    return;
  }
  if (m0 == 'D' && m1 == 'T') {
    cmd_DT(s, params, plen);
    return;
  }
  if (m0 == 'O') {
    answer_query(s, m1);
    return;
  }

  int const n = parse_params(params, p);
  if (n < params_needed(m0, m1) && s->error == 0) s->error = 2;

  if (m0 == 'S' && m1 == 'P')
    cmd_SP(s, p, n);
  else if (m0 == 'P' && m1 == 'U')
    cmd_PU(s, p, n);
  else if (m0 == 'P' && m1 == 'D')
    cmd_PD(s, p, n);
  else if (m0 == 'P' && m1 == 'A')
    cmd_PA(s, p, n);
  else if (m0 == 'P' && m1 == 'R')
    cmd_PR(s, p, n);
  else if (m0 == 'C' && m1 == 'I')
    cmd_CI(s, p, n);
  else if (m0 == 'A' && m1 == 'A')
    cmd_AA(s, p, n);
  else if (m0 == 'A' && m1 == 'R')
    cmd_AR(s, p, n);
  else if (m0 == 'E' && m1 == 'A')
    cmd_EA(s, p, n);
  else if (m0 == 'E' && m1 == 'R')
    cmd_ER(s, p, n);
  else if (m0 == 'L' && m1 == 'T')
    cmd_LT(s, p, n);
  else if (m0 == 'S' && m1 == 'I')
    cmd_SI(s, p, n);
  else if (m0 == 'D' && m1 == 'I')
    cmd_DI(s, p, n);
  else if (m0 == 'S' && m1 == 'C')
    cmd_SC(s, p, n);
  else if (m0 == 'I' && m1 == 'P')
    cmd_IP(s, p, n);
  else if (m0 == 'I' && m1 == 'W')
    cmd_IW(s, p, n);
  else if (m0 >= 'A' && m0 <= 'Z' && !ignored_instruction(m0, m1) &&
           s->error == 0)
    s->error = 1;  // (what an ESC. sequence leaves behind starts with a '.')
  hold_pen_in_range(s);
}

// How a move takes any number of points: once the command buffer is half full,
// `c` begins a new number and the numbers before it make whole points, those
// are plotted and the instruction goes on with the rest.
void points_so_far(plotter_state* s, char c) {
  if (s->cmd_len < POINTS_FROM) return;
  if (toupper(static_cast<unsigned char>(s->cmd[0])) != 'P' ||
      std::strchr("UDAR", toupper(static_cast<unsigned char>(s->cmd[1]))) ==
          nullptr) {
    return;
  }
  // A digit or a point may belong to the number before it; a sign never does.
  char const last = s->cmd[s->cmd_len - 1];
  if (c != '+' && c != '-' && std::strchr("0123456789.+-", last) != nullptr)
    return;
  s->cmd[s->cmd_len] = 0;
  float p[MAX_PARAMS];
  int const n = parse_params(s->cmd + 2, p);
  if (n == 0 || n % 2 != 0) return;
  process_command(s, s->cmd, s->cmd_len);
  s->cmd_len = 2;
}

// ── byte feed (legacy feed_byte) ─────────────────────────────────────────

void parser_feed(plotter_state* s, uint8_t byte) {
  char const c = static_cast<char>(byte);

  // Inside a label: accumulate until the terminator (control chars allowed)
  if (s->in_label) {
    if (c == s->label_term) {
      plot_label(s);
      s->label_open = 0;
      s->in_label = 0;
    } else {
      if (s->label_len >= LABEL_PIECE) plot_label(s);
      s->label[s->label_len++] = c;
    }
    return;
  }

  auto const run_command = [s] {
    s->cmd[s->cmd_len] = 0;
    process_command(s, s->cmd, s->cmd_len);
    s->cmd_len = 0;
  };
  bool const letter = isalpha(static_cast<unsigned char>(c)) != 0;
  // ';' ends an instruction, and so does the first letter of the next one.
  // Control characters are dropped: ESC never enters the buffer, so ESC.
  // sequences shed their ESC and the rest parses as an unknown mnemonic
  // (".I"), which is ignored.
  if (c == ';') {
    run_command();
    return;
  }
  // A query is also answered at a CR, LF or ':' (the legacy PlotterBackend):
  // the program that sent it sends nothing more until the reply is there.
  if ((c == '\r' || c == '\n' || c == ':') && s->cmd_len >= 2 &&
      toupper(static_cast<unsigned char>(s->cmd[0])) == 'O') {
    run_command();
    return;
  }
  if (c < 0x20) return;
  // DT and SM take the character after them, whatever it is.
  bool const takes_any =
      s->cmd_len == 2 &&
      ((toupper(static_cast<unsigned char>(s->cmd[0])) == 'D' &&
        toupper(static_cast<unsigned char>(s->cmd[1])) == 'T') ||
       (toupper(static_cast<unsigned char>(s->cmd[0])) == 'S' &&
        toupper(static_cast<unsigned char>(s->cmd[1])) == 'M'));
  if (s->cmd_len >= 2 && letter && !takes_any) run_command();
  // Before an instruction and between its two letters: separators, and what
  // an ESC. sequence leaves behind its last ';'.
  if (s->cmd_len == 0 && !letter && c != '.') return;
  if (s->cmd_len == 1 && (c == ' ' || c == ',')) return;
  points_so_far(s, c);
  if (s->cmd_len < CMDBUF_SIZE - 1) s->cmd[s->cmd_len++] = c;
  // LB has no ';' terminator — switch to label mode at the mnemonic.
  if (s->cmd_len == 2 &&
      toupper(static_cast<unsigned char>(s->cmd[0])) == 'L' &&
      toupper(static_cast<unsigned char>(s->cmd[1])) == 'B') {
    s->in_label = 1;
    s->label_open = 0;
    s->label_len = 0;
    s->cmd_len = 0;
  }
}

// ── input buffer + flow control ──────────────────────────────────────────

uint16_t in_free(const plotter_state* s) {
  return static_cast<uint16_t>(INBUF_SIZE - s->in_count);
}

void on_receive_byte(plotter_state* s, uint8_t byte) {
  if (byte == ENQ) {
    // Buffer-space query, answered immediately (bypasses the buffer):
    // decimal free space capped at 128 + CR — "128\r" on an idle plotter,
    // the oracle's constant.
    char buf[8];
    unsigned free_now = in_free(s);
    free_now = std::min<unsigned int>(free_now, 128);
    std::snprintf(buf, sizeof(buf), "%u\r", free_now);
    resp_push(s, buf);
    return;
  }
  if (s->in_count < INBUF_SIZE) {
    s->inbuf[(s->in_head + s->in_count) % INBUF_SIZE] = byte;
    s->in_count++;
    if (s->drain_cnt == 0) s->drain_cnt = 10u * bit_time(s) * DRAIN_BYTE_TIMES;
  }
  // (a byte arriving at a full buffer is lost — the 7470A's overrun)
  if (!s->flow_stopped && in_free(s) < XOFF_BELOW_FREE) {
    s->flow_stopped = 1;
    s->flow_pending = XOFF;
  }
}

void service_input(plotter_state* s) {
  if (s->in_count == 0) return;
  if (s->drain_cnt > 1) {
    s->drain_cnt--;
    return;
  }
  s->drain_cnt = s->in_count > 1 ? 10u * bit_time(s) * DRAIN_BYTE_TIMES : 0;
  uint8_t const byte = s->inbuf[s->in_head];
  s->in_head = static_cast<uint16_t>((s->in_head + 1) % INBUF_SIZE);
  s->in_count--;
  parser_feed(s, byte & 0x7F);  // HP-GL is 7-bit ASCII
  if (s->flow_stopped && in_free(s) > XON_ABOVE_FREE) {
    s->flow_stopped = 0;
    s->flow_pending = XON;
  }
}

// ── UART engines (rs232.cpp bit engines, roles reversed) ─────────────────

void tx_advance(plotter_state* s) {
  if (s->tx_bits_left == 0) {
    uint8_t byte = 0;
    bool have = false;
    if (s->flow_pending != 0) {
      byte = s->flow_pending;
      s->flow_pending = 0;
      have = true;
    } else if (s->resp_count != 0) {
      byte = s->resp[s->resp_head];
      s->resp_head = static_cast<uint8_t>((s->resp_head + 1) % RESP_SIZE);
      s->resp_count--;
      have = true;
    }
    if (!have) {
      s->tx_level = 1;  // idle mark
      return;
    }
    // start(0) + 8 data LSB-first + stop(1)
    s->tx_shift = static_cast<uint16_t>((byte << 1) | 0x200u);
    s->tx_bits_left = 10;
    s->tx_cycle = 0;
  }
  s->tx_level = s->tx_shift & 1u;
  s->tx_cycle++;
  if (s->tx_cycle >= bit_time(s)) {
    s->tx_cycle = 0;
    s->tx_shift >>= 1;
    s->tx_bits_left--;
    if (s->tx_bits_left == 0) s->tx_level = 1;
  }
}

void rx_advance(plotter_state* s, uint8_t line) {
  const uint32_t bt = bit_time(s);
  switch (s->rx_phase) {
    case 0:  // idle: hunt for the start edge
      if (s->line_prev && !line) {
        s->rx_phase = 1;
        s->rx_cycle = 0;
      }
      break;
    case 1:  // verify the start bit at mid-bit
      s->rx_cycle++;
      if (s->rx_cycle >= bt / 2) {
        if (!line) {
          s->rx_phase = 2;
          s->rx_cycle = 0;
          s->rx_shift = 0;
          s->rx_bits = 0;
        } else {
          s->rx_phase = 0;
        }
      }
      break;
    case 2:  // sample 8 data bits
      s->rx_cycle++;
      if (s->rx_cycle >= bt) {
        s->rx_cycle = 0;
        s->rx_shift =
            static_cast<uint8_t>((s->rx_shift >> 1) | (line ? 0x80u : 0u));
        s->rx_bits++;
        if (s->rx_bits == 8) s->rx_phase = 3;
      }
      break;
    default:  // stop bit
      s->rx_cycle++;
      if (s->rx_cycle >= bt) {
        if (line) on_receive_byte(s, s->rx_shift);
        // (stop bit low = framing error: byte discarded)
        s->rx_phase = 0;
        s->rx_cycle = 0;
      }
      break;
  }
  s->line_prev = line;
}

// ── the Device ───────────────────────────────────────────────────────────

void plt_tick(void* self, const Bus* __restrict in, Bus* __restrict out) {
  plotter_state* s = self_of(self);
  if (!s->plugged) return;  // wire rests at mark via bus_resting()

  tx_advance(s);
  rx_advance(s, in->serial.txd ? 1 : 0);
  service_input(s);
  out->serial.rxd = s->tx_level != 0;
}

void plt_dev_reset(void* self) {
  // Power cycle: parser, UART, buffer and flow state reset; the PAGE stays
  // (the sheet is still on the platen), as do plug state and the DIP rate.
  plotter_state* s = self_of(self);
  s->rx_phase = 0;
  s->rx_shift = 0;
  s->rx_bits = 0;
  s->rx_cycle = 0;
  s->line_prev = 1;
  s->tx_shift = 0;
  s->tx_bits_left = 0;
  s->tx_cycle = 0;
  s->tx_level = 1;
  s->in_head = 0;
  s->in_count = 0;
  s->drain_cnt = 0;
  s->flow_stopped = 0;
  s->flow_pending = 0;
  s->resp_head = 0;
  s->resp_count = 0;
  s->error = 0;
  s->cmd_len = 0;
  s->label_len = 0;
  s->in_label = 0;
  s->label_open = 0;
  s->label_term = 0x03;
  s->pen_x = 0;
  s->pen_y = 0;
  s->pen_down = 0;
  s->selected_pen = 0;
  s->line_type = -1;
  s->pattern_percent = plotter_page::kPatternPercent;
  default_p1p2(s);
  s->scaling_active = 0;
  default_window(s);
  s->char_width = 0.187f;
  s->char_height = 0.269f;
  s->char_dir_run = 1;
  s->char_dir_rise = 0;
  s->char_slant = 0;
}

// The state blob (format 3): the version byte, the segment count (u32, host
// order), the state up to the segment store, then only the segments drawn.
// A fresh page is a few KB, not the whole 16384-segment store. The count
// sets the blob's length, so a caller loading a file checks the two agree
// (plotter_hp7470a_state_fits) before load() trusts it.
//
// Format 2, in snapshots saved before the line patterns were drawn, is the
// same without the fields at the end of the state and of each segment; it
// still loads.
constexpr uint8_t kStateVersion = 3;
constexpr size_t kStatePrefix = 1 + 4;

struct BlobLayout {
  size_t state;  // bytes of plotter_state
  size_t seg;    // bytes of each PlotSeg
};

constexpr BlobLayout kLayout2 = {offsetof(plotter_state, pattern_percent),
                                 offsetof(PlotSeg, pattern_len)};
constexpr BlobLayout kLayout3 = {offsetof(plotter_state, segs),
                                 sizeof(PlotSeg)};
static_assert(offsetof(plotter_state, error) ==
                  offsetof(plotter_state, label_open) + 64,
              "the label's fields take the place of 64 bytes no format used");
static_assert(kLayout2.state == offsetof(plotter_state, seg_count) + 4 &&
                  kLayout2.seg == 96,
              "a format 2 blob must stay the start of this one");

constexpr BlobLayout plt_layout(uint8_t version) {
  return version == 2 ? kLayout2 : kLayout3;
}

size_t plt_blob_size(uint8_t version, uint32_t seg_count) {
  BlobLayout const at = plt_layout(version);
  return kStatePrefix + at.state + (static_cast<size_t>(seg_count) * at.seg);
}

uint32_t plt_blob_seg_count(const uint8_t* b) {
  uint32_t n = 0;
  std::memcpy(&n, b + 1, sizeof(n));
  return n;
}

size_t plt_dev_state_size(const void* self) {
  return plt_blob_size(kStateVersion,
                       static_cast<const plotter_state*>(self)->seg_count);
}
void plt_save(const void* self, void* buf) {
  uint8_t* b = static_cast<uint8_t*>(buf);
  const plotter_state* s = static_cast<const plotter_state*>(self);
  b[0] = kStateVersion;
  std::memcpy(b + 1, &s->seg_count, 4);
  std::memcpy(b + kStatePrefix, s, kLayout3.state);
  std::memcpy(b + kStatePrefix + kLayout3.state, s->segs,
              static_cast<size_t>(s->seg_count) * sizeof(PlotSeg));
}
// A float from a state blob: finite, and within the HP-GL integer range.
// The exponent is tested bit-wise: under -ffast-math the compiler may assume
// std::isfinite() is always true.
float plt_load_coord(float v) {
  uint32_t bits = 0;
  std::memcpy(&bits, &v, sizeof(bits));
  if ((bits & 0x7F800000u) == 0x7F800000u) return 0.0f;  // NaN or infinity
  return std::clamp(v, PLT_COORD_MIN, PLT_COORD_MAX);
}

void plt_load(void* self, const void* buf) {
  // The caller has checked the length (plotter_hp7470a_state_fits), so the
  // blob holds the segments its count claims.
  const uint8_t* b = static_cast<const uint8_t*>(buf);
  if (b[0] != kStateVersion && b[0] != 2) return;
  BlobLayout const at = plt_layout(b[0]);
  plotter_state* s = static_cast<plotter_state*>(self);
  // Raw bytes into the fixed part. The struct is trivially copyable; its
  // member initialisers only make it non-trivial, which GCC's
  // class-memaccess warning would flag without the void* cast.
  s->pattern_percent = plotter_page::kPatternPercent;  // not in format 2
  std::memcpy(static_cast<void*>(s), b + kStatePrefix, at.state);
  s->seg_count = std::min(plt_blob_seg_count(b), PLOTTER_MAX_SEGS);
  const uint8_t* seg = b + kStatePrefix + at.state;
  for (uint32_t i = 0; i < s->seg_count; ++i, seg += at.seg) {
    // What format 2 does not say: the plotter's defaults.
    s->segs[i].pattern_len = kDefaultPatternLen;
    s->segs[i].char_height = kDefaultCharHeight;
    std::memcpy(&s->segs[i], seg, at.seg);
  }
  // The host re-applies the DIP-fixed divisor every frame; until then a 0
  // from the file would mean a zero bit time.
  s->divisor = std::max<uint16_t>(s->divisor, 1);
  // The blob can come from a file (the .SNA KCDV chunk): ring heads, counts
  // and lengths back inside their buffers.
  s->in_head %= INBUF_SIZE;
  s->in_count = std::min(s->in_count, INBUF_SIZE);
  s->resp_head %= RESP_SIZE;
  s->resp_count = std::min(s->resp_count, RESP_SIZE);
  // Format 2 had something else in this byte.
  if (b[0] == 2 || s->error > 2) s->error = 0;
  s->cmd_len = std::min<uint16_t>(s->cmd_len, CMDBUF_SIZE - 1);
  s->label_len = std::min<uint16_t>(s->label_len, CMDBUF_SIZE - 1);
  if (s->selected_pen < 0 || s->selected_pen > 2) s->selected_pen = 0;
  if (s->line_type < -1 || s->line_type > 6) s->line_type = -1;
  if (s->rx_bits > 8 || s->rx_phase > 3) s->rx_phase = s->rx_bits = 0;
  // Coordinates, scales and angles: a NaN or infinity becomes 0, and every
  // value stays inside the HP-GL integer range the plotter accepts.
  for (float* v : {&s->pen_x,       &s->pen_y,          &s->p1_x,
                   &s->p1_y,        &s->p2_x,           &s->p2_y,
                   &s->sc_xmin,     &s->sc_xmax,        &s->sc_ymin,
                   &s->sc_ymax,     &s->win_x1,         &s->win_y1,
                   &s->win_x2,      &s->win_y2,         &s->char_width,
                   &s->char_height, &s->char_dir_run,   &s->char_dir_rise,
                   &s->char_slant,  &s->pattern_percent})
    *v = plt_load_coord(*v);
  for (size_t at = 0; at < sizeof(s->label_line); at += 4) {
    float v = 0;
    std::memcpy(&v, s->label_line + at, 4);
    v = plt_load_coord(v);
    std::memcpy(s->label_line + at, &v, 4);
  }
  // SC refuses an empty range; one from the blob would divide by zero in
  // txf()/tyf() on the next plotted point.
  if (s->sc_xmax == s->sc_xmin || s->sc_ymax == s->sc_ymin)
    s->scaling_active = 0;
  for (uint32_t i = 0; i < s->seg_count; ++i) {
    PlotSeg& g = s->segs[i];
    for (float* v : {&g.x1, &g.y1, &g.x2, &g.y2, &g.start_angle, &g.sweep_angle,
                     &g.pattern_len, &g.char_height})
      *v = plt_load_coord(*v);
    g.sweep_angle = std::clamp(g.sweep_angle, -360.0f, 360.0f);
    if (g.line_type < -1 || g.line_type > 6) g.line_type = -1;
    g.radius = std::max(plt_load_coord(g.radius), 0.0f);
  }
}

}  // namespace

extern "C" {

size_t plotter_hp7470a_state_size(void) { return sizeof(plotter_state); }

int plotter_hp7470a_state_fits(const void* buf, size_t len) {
  const uint8_t* b = static_cast<const uint8_t*>(buf);
  if (len < kStatePrefix || (b[0] != kStateVersion && b[0] != 2)) return 0;
  const uint32_t n = plt_blob_seg_count(b);
  return n <= PLOTTER_MAX_SEGS && len == plt_blob_size(b[0], n) ? 1 : 0;
}

Device plotter_hp7470a_init(void* storage) {
  // The pointer is stored in Device::self (void*), so it cannot be const.
  // NOLINTNEXTLINE(misc-const-correctness)
  plotter_state* s = new (storage) plotter_state();
  return Device{
      s,        "plotter-hp7470a", plt_tick, plt_dev_reset, plt_dev_state_size,
      plt_save, plt_load};
}

int plotter_hp7470a_quiet(const Device* dev) {
  const plotter_state* s = static_cast<const plotter_state*>(dev->self);
  // Idle: no TX frame (responses/flow), RX not mid-frame, input ring drained
  // (drain_cnt only runs while in_count > 0), no queued response, no pending
  // flow byte. The pen/parser state is host-observable only at frame boundary,
  // so it needs no per-cycle presence once the input ring is empty.
  return (s->tx_bits_left == 0 && s->rx_phase == 0 && s->in_count == 0 &&
          s->resp_count == 0 && s->flow_pending == 0)
             ? 1
             : 0;
}

void plotter_hp7470a_peek(const Device* dev, PlotterRegs* out) {
  const plotter_state* s = static_cast<const plotter_state*>(dev->self);
  out->pen_x = s->pen_x;
  out->pen_y = s->pen_y;
  out->pen_down = s->pen_down;
  out->selected_pen = s->selected_pen;
  out->buffer_fill = s->in_count;
  out->page_rev = s->page_rev;
  out->page_overflow = s->page_overflow;
  out->flow_stopped = s->flow_stopped;
  out->plugged = s->plugged;
}

size_t plotter_hp7470a_segments(const Device* dev, const PlotSeg** out) {
  const plotter_state* s = static_cast<const plotter_state*>(dev->self);
  *out = s->segs;
  return s->seg_count;
}

void plotter_hp7470a_clear_page(const Device* dev) {
  plotter_state* s = static_cast<plotter_state*>(dev->self);
  s->seg_count = 0;
  s->page_overflow = 0;
  s->page_rev++;
}

void plotter_hp7470a_set_plugged(const Device* dev, int on) {
  static_cast<plotter_state*>(dev->self)->plugged = on ? 1 : 0;
}

void plotter_hp7470a_set_baud_divisor(const Device* dev, uint16_t divisor) {
  static_cast<plotter_state*>(dev->self)->divisor = divisor;
}

}  // extern "C"
