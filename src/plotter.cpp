/* konCePCja — HP-GL Plotter Emulation (HP 7470A via Centronics)
 *
 * Parses HP-GL commands from the CPC's parallel port and renders them
 * as vector graphics.  Exports to SVG.
 */

#include "plotter.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

#include "log.h"
#include "recording_file.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// Escape special XML characters so label text doesn't break SVG output
namespace {
std::string xml_escape(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (char const c : s) {
    switch (c) {
      case '&':
        out += "&amp;";
        break;
      case '<':
        out += "&lt;";
        break;
      case '>':
        out += "&gt;";
        break;
      case '"':
        out += "&quot;";
        break;
      default:
        // XML 1.0 allows no control character but these, escaped or not.
        if (static_cast<unsigned char>(c) >= 0x20 || c == '\t' || c == '\n' ||
            c == '\r')
          out += c;
        break;
    }
  }
  return out;
}
}  // namespace

HpglPlotter g_plotter;

HpglPlotter::HpglPlotter() { reset(); }

void HpglPlotter::reset() {
  pen_x_ = 0;
  pen_y_ = 0;
  pen_down_ = false;
  selected_pen_ = 0;
  line_type_ = -1;
  pattern_percent_ = plotter_page::kPatternPercent;
  default_p1p2();
  scaling_active_ = false;
  default_window();
  char_width_ = 0.187f;
  char_height_ = 0.269f;
  char_dir_run_ = 1;
  char_dir_rise_ = 0;
  char_slant_ = 0;
  label_terminator_ = 0x03;
  cmd_buf_.clear();
  in_label_ = false;
  label_buf_.clear();
}

void HpglPlotter::clear() {
  segments_.clear();
  reset();
}

void HpglPlotter::feed_byte(uint8_t byte) {
  char const c = static_cast<char>(byte);

  // Inside a label: accumulate until terminator
  if (in_label_) {
    if (c == label_terminator_) {
      cmd_LB(label_buf_);
      label_buf_.clear();
      in_label_ = false;
    } else {
      label_buf_ += c;
    }
    return;
  }

  // Accumulate command bytes. A semicolon ends a command, and so does the
  // first letter of the next one ("PA0,0LBFoo\x03").
  auto const run_command = [this] {
    if (!cmd_buf_.empty()) process_command(cmd_buf_);
    cmd_buf_.clear();
  };
  auto const upper = [this](size_t i) {
    return toupper(static_cast<unsigned char>(cmd_buf_[i]));
  };
  if (c == ';') {
    run_command();
  } else if (c >= 0x20) {  // skip control chars
    bool const letter = isalpha(static_cast<unsigned char>(c)) != 0;
    // DT and SM take the character after them, whatever it is
    bool const takes_any =
        cmd_buf_.size() == 2 && ((upper(0) == 'D' && upper(1) == 'T') ||
                                 (upper(0) == 'S' && upper(1) == 'M'));
    if (cmd_buf_.size() >= 2 && letter && !takes_any) run_command();
    // Skip separators before a command and between its two letters, and what
    // an ESC. sequence (".I81;;17:") leaves behind its last ';'
    if (cmd_buf_.empty() && !letter && c != '.') return;
    if (cmd_buf_.size() == 1 && (c == ' ' || c == ',')) return;
    cmd_buf_ += c;
    // LB (Label) has no ';' terminator — label text follows the two-letter
    // mnemonic directly, terminated by the label terminator (default
    // ETX=0x03). Switch to label mode as soon as the mnemonic is complete.
    if (cmd_buf_.size() == 2 && upper(0) == 'L' && upper(1) == 'B') {
      in_label_ = true;
      label_buf_.clear();
      cmd_buf_.clear();
    }
  }
}

void HpglPlotter::parse_params(const std::string& params,
                               std::vector<float>& out) {
  out.clear();
  const char* pos = params.c_str();
  float v = 0;
  while (plotter_page::next_param(&pos, &v)) out.push_back(v);
}

void HpglPlotter::process_command(const std::string& cmd) {
  if (cmd.size() < 2) return;

  // Extract 2-letter mnemonic (uppercase)
  char const m0 = static_cast<char>(toupper(cmd[0]));
  char const m1 = static_cast<char>(toupper(cmd[1]));
  std::string const params = cmd.substr(2);
  std::vector<float> p;

  if (m0 == 'I' && m1 == 'N') {
    cmd_IN();
    return;
  }
  if (m0 == 'D' && m1 == 'F') {
    cmd_DF();
    return;
  }

  // LB is special — the rest of input until terminator is the label text
  if (m0 == 'L' && m1 == 'B') {
    in_label_ = true;
    label_buf_ = params;  // may already contain part of the text
    return;
  }
  if (m0 == 'D' && m1 == 'T') {
    cmd_DT(params);
    return;
  }

  parse_params(params, p);

  if (m0 == 'S' && m1 == 'P') {
    cmd_SP(p);
  } else if (m0 == 'P' && m1 == 'U') {
    cmd_PU(p);
  } else if (m0 == 'P' && m1 == 'D') {
    cmd_PD(p);
  } else if (m0 == 'P' && m1 == 'A') {
    cmd_PA(p);
  } else if (m0 == 'P' && m1 == 'R') {
    cmd_PR(p);
  } else if (m0 == 'C' && m1 == 'I') {
    cmd_CI(p);
  } else if (m0 == 'A' && m1 == 'A') {
    cmd_AA(p);
  } else if (m0 == 'A' && m1 == 'R') {
    cmd_AR(p);
  } else if (m0 == 'E' && m1 == 'A') {
    cmd_EA(p);
  } else if (m0 == 'E' && m1 == 'R') {
    cmd_ER(p);
  } else if (m0 == 'L' && m1 == 'T') {
    cmd_LT(p);
  } else if (m0 == 'S' && m1 == 'I') {
    cmd_SI(p);
  } else if (m0 == 'D' && m1 == 'I') {
    cmd_DI(p);
  } else if (m0 == 'S' && m1 == 'C') {
    cmd_SC(p);
  } else if (m0 == 'I' && m1 == 'P') {
    cmd_IP(p);
  } else if (m0 == 'I' && m1 == 'W') {
    cmd_IW(p);
    // Ignored commands: VS (velocity), PT, SL, SR, DR, CP, ES, TL, XT, YT,
    // FT, RA, RR, and all query commands (OA, OC, OE, OF, OH, OP, OS)
  } else {
    LOG_DEBUG("HP-GL: unknown command " << m0 << m1);
  }
}

// ── Coordinate transform ──────────────────────────────────────────────

float HpglPlotter::tx(float x) const {
  if (!scaling_active_) return x;
  float const frac = (x - sc_xmin_) / (sc_xmax_ - sc_xmin_);
  return p1_x_ + (frac * (p2_x_ - p1_x_));
}

float HpglPlotter::ty(float y) const {
  if (!scaling_active_) return y;
  float const frac = (y - sc_ymin_) / (sc_ymax_ - sc_ymin_);
  return p1_y_ + (frac * (p2_y_ - p1_y_));
}

void HpglPlotter::move_to(float x, float y) {
  if (pen_down_ && selected_pen_ > 0) {
    PlotSegment seg;
    seg.type = PlotPrimitive::Line;
    seg.x1 = pen_x_;
    seg.y1 = pen_y_;
    seg.x2 = x;
    seg.y2 = y;
    draw(seg);
  }
  pen_x_ = x;
  pen_y_ = y;
}

void HpglPlotter::draw(PlotSegment seg) {
  seg.pen = selected_pen_;
  seg.line_type = line_type_;
  if (line_type_ >= 0) {
    seg.pattern_len =
        std::hypot(p2_x_ - p1_x_, p2_y_ - p1_y_) * pattern_percent_ / 100.0f;
  }
  plotter_page::clip(
      plotter_page::Window{win_x1_, win_y1_, win_x2_, win_y2_}, seg,
      [this](const PlotSegment& part) { segments_.push_back(part); });
}

// ── Command handlers ──────────────────────────────────────────────────

void HpglPlotter::default_p1p2() {
  p1_x_ = plotter_page::kP1X;
  p1_y_ = plotter_page::kP1Y;
  p2_x_ = plotter_page::kP2X;
  p2_y_ = plotter_page::kP2Y;
}

void HpglPlotter::default_window() {
  win_x1_ = 0;
  win_y1_ = 0;
  win_x2_ = HPGL_MAX_X;
  win_y2_ = HPGL_MAX_Y;
}

void HpglPlotter::cmd_IN() {
  pen_down_ = false;
  selected_pen_ = 0;
  pen_x_ = 0;
  pen_y_ = 0;
  line_type_ = -1;
  pattern_percent_ = plotter_page::kPatternPercent;
  default_p1p2();
  scaling_active_ = false;
  default_window();
  char_width_ = 0.187f;
  char_height_ = 0.269f;
  char_dir_run_ = 1;
  char_dir_rise_ = 0;
  char_slant_ = 0;
  label_terminator_ = 0x03;
}

void HpglPlotter::cmd_DF() {
  default_window();
  line_type_ = -1;
  pattern_percent_ = plotter_page::kPatternPercent;
  scaling_active_ = false;
  char_width_ = 0.187f;
  char_height_ = 0.269f;
  char_dir_run_ = 1;
  char_dir_rise_ = 0;
  char_slant_ = 0;
  label_terminator_ = 0x03;
}

void HpglPlotter::cmd_SP(const std::vector<float>& p) {
  pen_down_ = false;  // pen lifts during change
  selected_pen_ = p.empty() ? 0 : static_cast<int>(p[0]);
  if (selected_pen_ < 0 || selected_pen_ > 2) selected_pen_ = 0;
}

void HpglPlotter::cmd_PU(const std::vector<float>& p) {
  pen_down_ = false;
  // Optional coordinate pairs
  for (size_t i = 0; i + 1 < p.size(); i += 2) {
    pen_x_ = tx(p[i]);
    pen_y_ = ty(p[i + 1]);
  }
}

void HpglPlotter::cmd_PD(const std::vector<float>& p) {
  pen_down_ = true;
  for (size_t i = 0; i + 1 < p.size(); i += 2) move_to(tx(p[i]), ty(p[i + 1]));
}

void HpglPlotter::cmd_PA(const std::vector<float>& p) {
  for (size_t i = 0; i + 1 < p.size(); i += 2) move_to(tx(p[i]), ty(p[i + 1]));
}

void HpglPlotter::cmd_PR(const std::vector<float>& p) {
  for (size_t i = 0; i + 1 < p.size(); i += 2) {
    float const dx = scaling_active_
                         ? (p[i] / (sc_xmax_ - sc_xmin_)) * (p2_x_ - p1_x_)
                         : p[i];
    float const dy = scaling_active_
                         ? (p[i + 1] / (sc_ymax_ - sc_ymin_)) * (p2_y_ - p1_y_)
                         : p[i + 1];
    move_to(pen_x_ + dx, pen_y_ + dy);
  }
}

void HpglPlotter::cmd_CI(const std::vector<float>& p) {
  if (p.empty()) return;
  float radius = p[0];
  if (scaling_active_)
    radius = (radius / (sc_xmax_ - sc_xmin_)) * (p2_x_ - p1_x_);
  if (selected_pen_ > 0) {
    PlotSegment seg;
    seg.type = PlotPrimitive::Circle;
    seg.x1 = pen_x_;
    seg.y1 = pen_y_;
    seg.radius = std::abs(radius);
    draw(seg);
  }
}

void HpglPlotter::cmd_AA(const std::vector<float>& p) {
  if (p.size() < 3) return;
  arc_to(tx(p[0]), ty(p[1]), p[2]);
}

void HpglPlotter::arc_to(float cx, float cy, float sweep) {
  float const dx = pen_x_ - cx;
  float const dy = pen_y_ - cy;
  float const radius = std::sqrt((dx * dx) + (dy * dy));
  float const start = std::atan2(dy, dx) * 180.0f / static_cast<float>(M_PI);
  if (selected_pen_ > 0 && radius > 0) {
    PlotSegment seg;
    seg.type = PlotPrimitive::Arc;
    seg.x1 = cx;
    seg.y1 = cy;
    seg.radius = radius;
    seg.start_angle = start;
    // More than one turn draws over the same circle.
    seg.sweep_angle = std::clamp(sweep, -360.0f, 360.0f);
    draw(seg);
  }
  // Move pen to arc endpoint
  float const end_angle = (start + sweep) * static_cast<float>(M_PI) / 180.0f;
  pen_x_ = cx + (radius * std::cos(end_angle));
  pen_y_ = cy + (radius * std::sin(end_angle));
}

void HpglPlotter::cmd_AR(const std::vector<float>& p) {
  if (p.size() < 3) return;
  // Convert relative center to absolute
  arc_to(pen_x_ + dtx(p[0]), pen_y_ + dty(p[1]), p[2]);
}

void HpglPlotter::cmd_EA(const std::vector<float>& p) {
  if (p.size() < 2) return;
  edge_rect(tx(p[0]), ty(p[1]));
}

void HpglPlotter::edge_rect(float x2, float y2) {
  if (selected_pen_ > 0) {
    float const x1 = pen_x_;
    float const y1 = pen_y_;
    auto add_line = [&](float ax, float ay, float bx, float by) {
      PlotSegment seg;
      seg.type = PlotPrimitive::Line;
      seg.x1 = ax;
      seg.y1 = ay;
      seg.x2 = bx;
      seg.y2 = by;
      draw(seg);
    };
    add_line(x1, y1, x2, y1);
    add_line(x2, y1, x2, y2);
    add_line(x2, y2, x1, y2);
    add_line(x1, y2, x1, y1);
  }
}

void HpglPlotter::cmd_ER(const std::vector<float>& p) {
  if (p.size() < 2) return;
  edge_rect(pen_x_ + dtx(p[0]), pen_y_ + dty(p[1]));
}

void HpglPlotter::cmd_LT(const std::vector<float>& p) {
  if (p.empty() || p[0] < 0) {
    line_type_ = -1;
  } else if (p[0] < 7) {  // any other number changes nothing
    line_type_ = static_cast<int>(p[0]);
    pattern_percent_ =
        p.size() < 2 ? plotter_page::kPatternPercent
                     : std::clamp(p[1], 0.0f, plotter_page::kPatternPercentMax);
  }
}

void HpglPlotter::cmd_LB(const std::string& text) {
  if (selected_pen_ == 0) return;
  plotter_page::LabelStyle const style{char_width_, char_height_, char_dir_run_,
                                       char_dir_rise_};
  plotter_page::LabelPen at{pen_x_, pen_y_, pen_x_, pen_y_};
  plotter_page::lay_out_label(
      plotter_page::Window{win_x1_, win_y1_, win_x2_, win_y2_}, style,
      text.data(), text.size(), at,
      [&](float x, float y, const char* run, size_t run_len) {
        PlotSegment seg;
        seg.type = PlotPrimitive::Label;
        seg.pen = selected_pen_;
        seg.x1 = x;
        seg.y1 = y;
        seg.start_angle = plotter_page::label_angle(style);
        seg.char_height = char_height_;
        seg.text.assign(run, run_len);
        segments_.push_back(seg);
      });
  pen_x_ = at.x;
  pen_y_ = at.y;
}

void HpglPlotter::cmd_DT(const std::string& params) {
  if (!params.empty())
    label_terminator_ = params[0];
  else
    label_terminator_ = 0x03;
}

void HpglPlotter::cmd_SI(const std::vector<float>& p) {
  if (p.size() >= 2) {
    char_width_ = p[0];
    char_height_ = p[1];
  }
}

void HpglPlotter::cmd_DI(const std::vector<float>& p) {
  if (p.size() >= 2) {
    char_dir_run_ = p[0];
    char_dir_rise_ = p[1];
  }
}

void HpglPlotter::cmd_SC(const std::vector<float>& p) {
  if (p.size() >= 4) {
    float const xmin = p[0];
    float const xmax = p[1];
    float const ymin = p[2];
    float const ymax = p[3];
    // Reject degenerate ranges — division by (xmax-xmin) or (ymax-ymin) would
    // be undefined
    if (xmax == xmin || ymax == ymin) {
      LOG_ERROR("HP-GL: SC command has zero-range axis, ignoring");
      return;
    }
    sc_xmin_ = xmin;
    sc_xmax_ = xmax;
    sc_ymin_ = ymin;
    sc_ymax_ = ymax;
    scaling_active_ = true;
  } else {
    scaling_active_ = false;
  }
}

void HpglPlotter::cmd_IP(const std::vector<float>& p) {
  if (p.size() >= 4) {
    p1_x_ = p[0];
    p1_y_ = p[1];
    p2_x_ = p[2];
    p2_y_ = p[3];
  } else {
    default_p1p2();
  }
}

void HpglPlotter::cmd_IW(const std::vector<float>& p) {
  if (p.size() >= 4) {
    win_x1_ = p[0];
    win_y1_ = p[1];
    win_x2_ = p[2];
    win_y2_ = p[3];
  } else {
    default_window();
  }
}

// ── Line patterns ─────────────────────────────────────────────────────

PlotDash PlotDasher::next(const PlotSegment& seg) {
  PlotDash dash;
  float const rad = static_cast<float>(M_PI) / 180.0f;
  float length = 0;
  float from_x = seg.x1;
  float from_y = seg.y1;
  float to_x = seg.x2;
  float to_y = seg.y2;
  switch (seg.type) {
    case PlotPrimitive::Line:
      length = std::hypot(to_x - from_x, to_y - from_y);
      break;
    case PlotPrimitive::Circle:
      length = 2 * static_cast<float>(M_PI) * seg.radius;
      from_x = to_x = seg.x1 + seg.radius;
      to_y = from_y;
      break;
    case PlotPrimitive::Arc: {
      float const end = (seg.start_angle + seg.sweep_angle) * rad;
      length = std::abs(seg.sweep_angle) * rad * seg.radius;
      from_x = seg.x1 + (seg.radius * std::cos(seg.start_angle * rad));
      from_y = seg.y1 + (seg.radius * std::sin(seg.start_angle * rad));
      to_x = seg.x1 + (seg.radius * std::cos(end));
      to_y = seg.y1 + (seg.radius * std::sin(end));
      break;
    }
    case PlotPrimitive::Label:
      return dash;
  }
  bool const goes_on = seg.pen == pen_ && seg.line_type == line_type_ &&
                       seg.pattern_len == pattern_len_ &&
                       std::hypot(from_x - x_, from_y - y_) < 1.0f;
  float const start = goes_on ? offset_ : 0.0f;
  pen_ = seg.pen;
  line_type_ = seg.line_type;
  pattern_len_ = seg.pattern_len;
  x_ = to_x;
  y_ = to_y;
  offset_ = 0;
  if (seg.line_type == 0) {
    // Dots where the pen was sent: both ends of a line, and every 5 degrees
    // of a circle, which the plotter draws as chords. The last dot must not
    // fall behind the end.
    float turn = 0;
    if (seg.type == PlotPrimitive::Circle) turn = 360;
    if (seg.type == PlotPrimitive::Arc) turn = seg.sweep_angle;
    float const steps = std::max(1.0f, std::ceil(std::abs(turn) / 5.0f));
    if (length <= 0) return dash;
    dash.count = 2;
    dash.len[1] = length * 0.999f / steps;
    dash.total = dash.len[1];
    return dash;
  }
  // HP 7470A manual, LT: drawn and blank parts of one pattern, in percent.
  struct Pattern {
    int count;
    float percent[6];
  };
  static constexpr Pattern kPatterns[] = {
      {2, {0, 100}},         {2, {50, 50}},
      {2, {70, 30}},         {4, {80, 10, 0, 10}},
      {4, {70, 10, 10, 10}}, {6, {50, 10, 10, 10, 10, 10}},
  };
  if (seg.line_type < 1 || seg.line_type > 6 || seg.pattern_len <= 0)
    return dash;
  Pattern const& pattern = kPatterns[seg.line_type - 1];
  dash.count = pattern.count;
  for (int i = 0; i < pattern.count; ++i)
    dash.len[i] = pattern.percent[i] * seg.pattern_len / 100.0f;
  dash.total = seg.pattern_len;
  dash.offset = start;
  offset_ = std::fmod(start + length, seg.pattern_len);
  return dash;
}

// ── SVG Export ────────────────────────────────────────────────────────

bool HpglPlotter::export_svg(const std::string& path,
                             PlotExportError& err) const {
  return plotter_export_svg_segments(segments_, path, err);
}

// Free-function SVG writer over a segment list — shared by
// HpglPlotter above and the sub-cycle plotter Device's page (plotter_view).
bool plotter_export_svg_segments(const std::vector<PlotSegment>& segments,
                                 const std::string& path,
                                 PlotExportError& err) {
  err = PlotExportError{};
  RecordingFile out;
  FILE* f = out.open(path);
  if (!f) {
    err.kind = PlotExportError::Kind::CannotOpen;
    err.reason = std::strerror(errno);
    LOG_ERROR("HP-GL: SVG export to " << path << " failed: " << err.text());
    return false;
  }
  // Start clean so a failed write reports its own errno, not a stale one.
  errno = 0;

  // SVG coordinate system: Y is flipped (HP-GL Y-up → SVG Y-down)
  // Viewbox covers the full plotter area
  float const svg_w = static_cast<float>(HPGL_MAX_X) / HPGL_UNITS_PER_MM;  // mm
  float const svg_h = static_cast<float>(HPGL_MAX_Y) / HPGL_UNITS_PER_MM;

  fprintf(f, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n");
  fprintf(f,
          "<svg xmlns=\"http://www.w3.org/2000/svg\" "
          "viewBox=\"0 0 %d %d\" "
          "width=\"%.1fmm\" height=\"%.1fmm\">\n",
          HPGL_MAX_X, HPGL_MAX_Y, svg_w, svg_h);

  // White paper background
  fprintf(f, "  <rect width=\"%d\" height=\"%d\" fill=\"white\"/>\n",
          HPGL_MAX_X, HPGL_MAX_Y);

  // Pen colors: pen 1 = black, pen 2 = red (HP 7470A convention)
  auto pen_color = [](int pen) -> const char* {
    return (pen == 2) ? "#cc0000" : "#000000";
  };

  // Pen width: 0.3mm = 12 plotter units (standard HP fiber-tip pen)
  const float pen_width = 12.0f;

  // Group by pen for cleaner SVG
  for (int pen = 1; pen <= 2; pen++) {
    bool has_content = false;
    for (const auto& seg : segments) {
      if (seg.pen == pen) {
        has_content = true;
        break;
      }
    }
    if (!has_content) continue;

    fprintf(f,
            "  <g stroke=\"%s\" fill=\"none\" stroke-width=\"%.1f\" "
            "stroke-linecap=\"round\" stroke-linejoin=\"round\">\n",
            pen_color(pen), pen_width);

    PlotDasher dasher;
    for (const auto& seg : segments) {
      if (seg.pen != pen) continue;
      PlotDash const dash = dasher.next(seg);
      std::string dashes;  // attributes, empty for a solid line
      if (dash.count > 0) {
        char num[32];
        dashes = " stroke-dasharray=\"";
        for (int i = 0; i < dash.count; ++i) {
          snprintf(num, sizeof(num), i == 0 ? "%.2f" : " %.2f", dash.len[i]);
          dashes += num;
        }
        snprintf(num, sizeof(num), R"(" stroke-dashoffset="%.2f")",
                 dash.offset);
        dashes += num;
      }
      // Flip Y: SVG_Y = HPGL_MAX_Y - HPGL_Y
      float const fy1 = HPGL_MAX_Y - seg.y1;
      float const fy2 = HPGL_MAX_Y - seg.y2;

      switch (seg.type) {
        case PlotPrimitive::Line:
          fprintf(f,
                  "    <line x1=\"%.1f\" y1=\"%.1f\" "
                  "x2=\"%.1f\" y2=\"%.1f\"%s/>\n",
                  seg.x1, fy1, seg.x2, fy2, dashes.c_str());
          break;

        case PlotPrimitive::Circle:
          fprintf(f, "    <circle cx=\"%.1f\" cy=\"%.1f\" r=\"%.1f\"%s/>\n",
                  seg.x1, fy1, seg.radius, dashes.c_str());
          break;

        case PlotPrimitive::Arc: {
          // A full turn ends where it starts, which draws nothing as a path
          if (std::abs(seg.sweep_angle) >= 360.0f) {
            fprintf(f, "    <circle cx=\"%.1f\" cy=\"%.1f\" r=\"%.1f\"%s/>\n",
                    seg.x1, fy1, seg.radius, dashes.c_str());
            break;
          }
          // Convert center+start+sweep to an SVG arc path. In two halves
          // above 180 degrees: with the ends of the arc close together, one
          // arc is left to the rounding of its coordinates.
          float const r = seg.radius;
          int const parts = std::abs(seg.sweep_angle) > 180 ? 2 : 1;
          int const sweep_flag =
              seg.sweep_angle > 0 ? 0 : 1;  // Y flip inverts sweep
          for (int i = 0; i <= parts; ++i) {
            float const a =
                (seg.start_angle +
                 (seg.sweep_angle * static_cast<float>(i) / parts)) *
                static_cast<float>(M_PI) / 180.0f;
            float const x = seg.x1 + (r * std::cos(a));
            float const y = HPGL_MAX_Y - (seg.y1 + (r * std::sin(a)));
            if (i == 0)
              fprintf(f, "    <path d=\"M%.1f,%.1f", x, y);
            else
              fprintf(f, " A%.1f,%.1f 0 0,%d %.1f,%.1f", r, r, sweep_flag, x,
                      y);
          }
          fprintf(f, "\"%s/>\n", dashes.c_str());
          break;
        }

        case PlotPrimitive::Label: {
          float const font_size =
              std::abs(seg.char_height) * HPGL_UNITS_PER_MM * 10.0f;
          char turn[64] = "";
          if (seg.start_angle != 0)
            snprintf(turn, sizeof(turn),
                     " transform=\"rotate(%.2f %.1f %.1f)\"", -seg.start_angle,
                     seg.x1, fy1);  // SVG turns clockwise
          fprintf(f,
                  "    <text x=\"%.1f\" y=\"%.1f\" "
                  "font-family=\"monospace\" font-size=\"%.1f\" "
                  "fill=\"%s\" stroke=\"none\"%s>%s</text>\n",
                  seg.x1, fy1, font_size, pen_color(pen), turn,
                  xml_escape(seg.text).c_str());
          break;
        }
      }
    }
    fprintf(f, "  </g>\n");
  }

  fprintf(f, "</svg>\n");
  // One check covers every fprintf above: the stream's error flag is sticky,
  // and fclose() flushes the tail (where a full disk usually shows up).
  bool const write_failed = ferror(f) != 0;
  int const write_errno = errno;  // set by the failed fprintf, if any
  int const close_rc = fclose(f);
  if (close_rc != 0 || write_failed) {
    int const e = close_rc != 0 ? errno : write_errno;
    err.kind = PlotExportError::Kind::WriteError;
    err.reason = e != 0 ? std::strerror(e) : "unknown error";
    LOG_ERROR("HP-GL: SVG export to " << path << " failed: " << err.text());
    out.discard();
    return false;
  }
  err.reason = out.commit();
  if (!err.reason.empty()) {
    err.kind = PlotExportError::Kind::WriteError;
    LOG_ERROR("HP-GL: SVG export to " << path << " failed: " << err.text());
    return false;
  }
  LOG_INFO("HP-GL: exported SVG to " << path);
  return true;
}
