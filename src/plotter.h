/* plotter.h — a page of the HP 7470A plotter as the host shows and exports it.
 * The plotter itself is a Device (hw/plotter_hp7470a.cpp); plotter_view.cpp
 * copies the page out of the machine. */

#pragma once

#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "hw/plotter_page.h"

// HP 7470A hard-clip limits (plotter units, A4 landscape)
constexpr int HPGL_MAX_X = plotter_page::kMaxX;
constexpr int HPGL_MAX_Y = plotter_page::kMaxY;
constexpr float HPGL_UNITS_PER_MM = 40.0f;

// Drawing primitive types
enum class PlotPrimitive : std::uint8_t {
  Line,    // from (x1,y1) to (x2,y2)
  Circle,  // center (x1,y1), radius r
  Arc,     // center (x1,y1), start angle, sweep angle, radius
  Label,   // text at (x1,y1)
};

struct PlotSegment {
  PlotPrimitive type = PlotPrimitive::Line;
  int pen = 1;                 // 1 or 2
  float x1 = 0, y1 = 0;        // start or center (plotter units)
  float x2 = 0, y2 = 0;        // end (for lines)
  float radius = 0.0f;         // for circles/arcs
  float start_angle = 0.0f;    // for arcs; direction of labels (degrees)
  float sweep_angle = 0.0f;    // for arcs (degrees)
  std::string text;            // for labels
  int line_type = -1;          // -1=solid, 0=dots at the points, 1-6=patterns
  float pattern_len = 0.0f;    // one repeat of the pattern (plotter units)
  float char_height = 0.269f;  // for labels (cm)
};

// The dashes and gaps of a segment's line type, as SVG's stroke-dasharray
// takes them: drawn and blank lengths in turn, plotter units. count 0 = solid.
struct PlotDash {
  int count = 0;
  float len[6] = {0};
  float total = 0.0f;   // of len
  float offset = 0.0f;  // where in the pattern the segment starts
};

// Gives each segment of a page, in drawing order, its dashes. The pattern
// runs on from one segment into the next that starts where it ended.
class PlotDasher {
 public:
  PlotDash next(const PlotSegment& seg);

 private:
  int pen_ = 0;
  int line_type_ = -1;
  float pattern_len_ = 0.0f;
  float x_ = 0, y_ = 0;
  float offset_ = 0.0f;
};

// Why an SVG export failed. `kind` is the stable, machine-readable part;
// `reason` is the OS text (strerror, locale-dependent) for humans.
struct PlotExportError {
  enum class Kind : uint8_t { None, CannotOpen, WriteError, MachineBusy };
  Kind kind = Kind::None;
  std::string reason;
  // Stable protocol token for `kind` ("" for None).
  const char* token() const {
    switch (kind) {
      case Kind::CannotOpen:
        return "cannot-open";
      case Kind::WriteError:
        return "write-error";
      case Kind::MachineBusy:
        return "machine-busy";
      case Kind::None:
        break;
    }
    return "";
  }
  // Human text: "<token words>: <reason>".
  std::string text() const {
    switch (kind) {
      case Kind::CannotOpen:
        return "cannot open: " + reason;
      case Kind::WriteError:
        return "write error: " + reason;
      case Kind::MachineBusy:
        return "machine busy: " + reason;
      case Kind::None:
        break;
    }
    return {};
  }
};

// Writes a page as an SVG file. Clears `err` first; on failure returns false
// and fills it with the failure kind and the OS-level reason (open/write/close
// errno text).
bool plotter_export_svg_segments(const std::vector<PlotSegment>& segments,
                                 const std::string& path, PlotExportError& err);
