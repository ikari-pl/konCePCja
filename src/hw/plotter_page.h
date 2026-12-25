/* plotter_page.h — what reaches the paper of the HP 7470A: its geometry, the
 * number format of HP-GL parameters, clipping, and the layout of a label.
 * Pure functions, shared by the plotter Device (plotter_hp7470a.cpp) and the
 * host's HpglPlotter (src/plotter.cpp), which the parity test compares.
 * Facts from the HP 7470A Interfacing and Programming Manual (07470-90001);
 * see docs/hardware/plotter-device.md. */
#ifndef KONCPC_HW_PLOTTER_PAGE_H
#define KONCPC_HW_PLOTTER_PAGE_H

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdlib>

namespace plotter_page {

// Plotter units: 0.025 mm. The hard-clip limits with A4 paper, and the
// scaling points P1 and P2 as the plotter sets them at power on, at IN and at
// an IP without parameters.
constexpr int kMaxX = 10900;
constexpr int kMaxY = 7650;
constexpr float kUnitsPerCm = 400.0f;
constexpr float kP1X = 250, kP1Y = 279, kP2X = 10250, kP2Y = 7479;
// The length of a line pattern, % of the distance P1-P2.
constexpr float kPatternPercent = 4.0f;
constexpr float kPatternPercentMax = 127.9999f;

constexpr double kPi = 3.14159265358979323846;

// PlotSeg::type, and PlotPrimitive on the host.
enum SegType : unsigned char { kLine, kCircle, kArc, kLabel };

// The next number of a NUL-terminated parameter list, false at its end.
// Commas and spaces separate numbers, and so does a sign ("10-20").
inline bool next_param(const char** pos, float* out) {
  while (**pos != '\0') {
    char* end = nullptr;
    errno = 0;
    float const v = std::strtof(*pos, &end);
    if (end == *pos) {
      ++*pos;
      continue;
    }
    *pos = end;
    if (errno == ERANGE) continue;
    *out = v;
    return true;
  }
  return false;
}

struct Window {
  float x1, y1, x2, y2;
};

// What an IW window leaves of the paper. Empty (x1 > x2 or y1 > y2) when the
// two do not meet, or when the window has its corners swapped: then nothing
// is plotted.
inline Window on_paper(const Window& w) {
  return {std::max(w.x1, 0.0f), std::max(w.y1, 0.0f),
          std::min(w.x2, static_cast<float>(kMaxX)),
          std::min(w.y2, static_cast<float>(kMaxY))};
}

inline bool inside(const Window& w, double x, double y) {
  return x >= w.x1 && x <= w.x2 && y >= w.y1 && y <= w.y2;
}

// Calls emit() with the part of a line inside the window (Liang-Barsky).
template <typename Seg, typename Emit>
void clip_line(const Window& w, const Seg& seg, Emit&& emit) {
  double const x1 = seg.x1;
  double const y1 = seg.y1;
  double const dx = seg.x2 - x1;
  double const dy = seg.y2 - y1;
  double t0 = 0;
  double t1 = 1;
  // For each edge: the line crosses it at t = q / p, inwards when p < 0.
  double const p[] = {-dx, dx, -dy, dy};
  double const q[] = {x1 - w.x1, w.x2 - x1, y1 - w.y1, w.y2 - y1};
  for (int i = 0; i < 4; ++i) {
    if (p[i] == 0) {
      if (q[i] < 0) return;
    } else if (p[i] < 0) {
      t0 = std::max(t0, q[i] / p[i]);
    } else {
      t1 = std::min(t1, q[i] / p[i]);
    }
  }
  if (t0 > t1) return;
  Seg part = seg;
  if (t0 > 0) {
    part.x1 = static_cast<float>(x1 + (t0 * dx));
    part.y1 = static_cast<float>(y1 + (t0 * dy));
  }
  if (t1 < 1) {
    part.x2 = static_cast<float>(x1 + (t1 * dx));
    part.y2 = static_cast<float>(y1 + (t1 * dy));
  }
  emit(part);
}

// Calls emit() with each arc of a circle or an arc that is inside the window,
// or with the shape as it came when all of it is.
template <typename Seg, typename Emit>
void clip_arc(const Window& w, const Seg& seg, Emit&& emit) {
  double const cx = seg.x1;
  double const cy = seg.y1;
  double const r = seg.radius;
  if (cx - r >= w.x1 && cx + r <= w.x2 && cy - r >= w.y1 && cy + r <= w.y2) {
    emit(seg);
    return;
  }
  bool const circle = static_cast<int>(seg.type) == kCircle;
  double const start = circle ? 0.0 : seg.start_angle;
  double const turn = circle ? 360.0 : seg.sweep_angle;
  double const dir = turn < 0 ? -1.0 : 1.0;
  double const total = std::min(std::abs(turn), 360.0);

  // Where along the sweep, in degrees, it crosses an edge, in order. (Kept in
  // order here: GCC 14 takes std::sort on so small an array for an overrun.)
  double cut[10];
  size_t n = 0;
  cut[n++] = 0;
  cut[n++] = total;
  auto const add = [&](double angle) {
    double t = std::fmod((angle - start) * dir, 360.0);
    if (t < 0) t += 360.0;
    if (!(t < total)) return;
    size_t i = n++;
    for (; cut[i - 1] > t; --i) cut[i] = cut[i - 1];  // cut[0] is 0
    cut[i] = t;
  };
  for (double const edge : {w.x1, w.x2}) {
    double const c = edge - cx;
    if (std::abs(c) >= r) continue;
    double const a = std::acos(c / r) * 180.0 / kPi;
    add(a);
    add(-a);
  }
  for (double const edge : {w.y1, w.y2}) {
    double const c = edge - cy;
    if (std::abs(c) >= r) continue;
    double const a = std::asin(c / r) * 180.0 / kPi;
    add(a);
    add(180.0 - a);
  }

  auto const piece = [&](double from, double to) {
    Seg part = seg;
    if (from > 0 || to < total) {
      part.type = static_cast<decltype(part.type)>(kArc);
      part.start_angle = static_cast<float>(start + (dir * from));
      part.sweep_angle = static_cast<float>(dir * (to - from));
    }
    emit(part);
  };
  double from = -1;  // where the piece being collected began, -1 none
  for (size_t i = 0; i + 1 < n; ++i) {
    if (cut[i + 1] - cut[i] < 1e-6) continue;
    double const mid =
        (start + (dir * (cut[i] + cut[i + 1]) / 2)) * kPi / 180.0;
    if (inside(w, cx + (r * std::cos(mid)), cy + (r * std::sin(mid)))) {
      if (from < 0) from = cut[i];
    } else if (from >= 0) {
      piece(from, cut[i]);
      from = -1;
    }
  }
  if (from >= 0) piece(from, total);
}

// Calls emit() with what is left of a line, circle or arc on the paper. A
// label is clipped by lay_out_label().
template <typename Seg, typename Emit>
void clip(const Window& window, const Seg& seg, Emit&& emit) {
  Window const w = on_paper(window);
  if (w.x1 > w.x2 || w.y1 > w.y2) return;
  if (static_cast<int>(seg.type) == kLine) {
    clip_line(w, seg, emit);
  } else {
    clip_arc(w, seg, emit);
  }
}

struct LabelStyle {
  float width, height;  // of a character, cm (SI)
  float run, rise;      // the direction of the text (DI)
};

inline float label_angle(const LabelStyle& style) {
  return static_cast<float>(std::atan2(style.rise, style.run) * 180.0 / kPi);
}

// The longest run of characters one segment holds (PlotSeg::text).
constexpr size_t kMaxRun = 63;

// Where the pen is in a label, and where the line it writes began.
struct LabelPen {
  float x, y;
  float line_x, line_y;
};

// Moves the pen through a label and calls emit(x, y, text, len) for
// each run of characters: a new one after a control character that moves the
// pen, and around characters that would start outside the window. CR goes back
// to where the line began, LF a line down, BS one character back; the plotter
// prints no other control character. Each run is `len` characters, not
// NUL-terminated and only good during the call; one longer than kMaxRun comes
// in pieces. The label may come in pieces too, with the same pen.
template <typename Emit>
void lay_out_label(const Window& window, const LabelStyle& style,
                   const char* text, size_t len, LabelPen& pen, Emit&& emit) {
  Window const w = on_paper(window);
  float const size = std::hypot(style.run, style.rise);
  float const run = size > 0 ? style.run / size : 1.0f;
  float const rise = size > 0 ? style.rise / size : 0.0f;
  float const step = style.width * kUnitsPerCm;
  float const line = style.height * kUnitsPerCm * 2;
  float from_x = 0;
  float from_y = 0;
  char printed[kMaxRun];
  size_t count = 0;
  auto const flush = [&] {
    if (count != 0) emit(from_x, from_y, printed, count);
    count = 0;
  };
  for (size_t i = 0; i < len; ++i) {
    char const c = text[i];
    if (c == '\r') {
      flush();
      pen.x = pen.line_x;
      pen.y = pen.line_y;
    } else if (c == '\n') {
      flush();
      pen.x += rise * line;
      pen.y -= run * line;
      pen.line_x += rise * line;
      pen.line_y -= run * line;
    } else if (c == '\b') {
      flush();
      pen.x -= run * step;
      pen.y -= rise * step;
    } else if (c >= 0x20 && c < 0x7F) {
      if (!inside(w, pen.x, pen.y)) {
        flush();
      } else {
        if (count == kMaxRun) flush();
        if (count == 0) {
          from_x = pen.x;
          from_y = pen.y;
        }
        printed[count++] = c;
      }
      pen.x += run * step;
      pen.y += rise * step;
    }
  }
  flush();
}

}  // namespace plotter_page

#endif /* KONCPC_HW_PLOTTER_PAGE_H */
