/* plotter.cpp — what the host does with a page the HP 7470A plotter has drawn:
 * the dashes of its line patterns, and the SVG export. */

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
