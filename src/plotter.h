/* konCePCja — HP-GL Plotter Emulation (HP 7470A via Centronics)
 *
 * Emulates an HP 7470A 2-pen flatbed plotter connected to the CPC's
 * Centronics parallel port.  The GSX driver DDHP7470.PRL sends HP-GL
 * commands which this module parses into drawable primitives and
 * exports as SVG.
 */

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

class HpglPlotter {
 public:
  HpglPlotter();

  // Feed a byte from the serial data port
  void feed_byte(uint8_t byte);

  // Reset plotter state (IN command)
  void reset();

  // Export accumulated drawing to SVG file
  bool export_svg(const std::string& path, PlotExportError& err) const;

  // Get drawing segments for ImGui preview
  const std::vector<PlotSegment>& segments() const { return segments_; }

  // Clear all segments
  void clear();

  // Is there any output?
  bool has_output() const { return !segments_.empty(); }

  // Get current pen position (for preview)
  float pen_x() const { return pen_x_; }
  float pen_y() const { return pen_y_; }
  bool pen_down() const { return pen_down_; }
  int selected_pen() const { return selected_pen_; }

 private:
  // Command parsing
  void process_command(const std::string& cmd);
  void parse_params(const std::string& params, std::vector<float>& out);

  // Command handlers
  void default_p1p2();
  void default_window();
  void cmd_IN();                             // Initialize
  void cmd_SP(const std::vector<float>& p);  // Select Pen
  void cmd_PU(const std::vector<float>& p);  // Pen Up
  void cmd_PD(const std::vector<float>& p);  // Pen Down
  void cmd_PA(const std::vector<float>& p);  // Plot Absolute
  void cmd_PR(const std::vector<float>& p);  // Plot Relative
  void cmd_CI(const std::vector<float>& p);  // Circle
  void cmd_AA(const std::vector<float>& p);  // Arc Absolute
  void cmd_AR(const std::vector<float>& p);  // Arc Relative
  void cmd_EA(const std::vector<float>& p);  // Edge Rectangle Absolute
  void cmd_ER(const std::vector<float>& p);  // Edge Rectangle Relative
  void cmd_LT(const std::vector<float>& p);  // Line Type
  void cmd_LB(const std::string& text);      // Label
  void cmd_DT(const std::string& params);    // Define label Terminator
  void cmd_SI(const std::vector<float>& p);  // Absolute character Size
  void cmd_DI(const std::vector<float>& p);  // label Direction
  void cmd_SC(const std::vector<float>& p);  // Scale
  void cmd_IP(const std::vector<float>& p);  // Input P1/P2
  void cmd_IW(const std::vector<float>& p);  // Input Window
  void cmd_DF();                             // Default

  // Coordinate transform (user → plotter units)
  float tx(float x) const;
  float ty(float y) const;

  // A distance along an axis (user → plotter units)
  float dtx(float dx) const { return tx(dx) - tx(0); }
  float dty(float dy) const { return ty(dy) - ty(0); }

  // Move pen, optionally drawing
  void move_to(float x, float y);
  // An arc around (cx,cy) and a rectangle to (x2,y2), in plotter units
  void arc_to(float cx, float cy, float sweep);
  void edge_rect(float x2, float y2);
  // Add a segment with the current pen and line type, clipped to the window
  void draw(PlotSegment seg);

  // State
  float pen_x_ = 0, pen_y_ = 0;
  bool pen_down_ = false;
  int selected_pen_ = 0;  // 0=stowed, 1-2=active
  int line_type_ = -1;    // -1=solid, 0-6=patterns
  float pattern_percent_ = plotter_page::kPatternPercent;  // of P1-P2

  // Scaling
  float p1_x_ = plotter_page::kP1X, p1_y_ = plotter_page::kP1Y;
  float p2_x_ = plotter_page::kP2X, p2_y_ = plotter_page::kP2Y;
  bool scaling_active_ = false;
  float sc_xmin_ = 0, sc_xmax_ = 1, sc_ymin_ = 0, sc_ymax_ = 1;

  // Clipping window
  float win_x1_ = 0, win_y1_ = 0;
  float win_x2_ = HPGL_MAX_X, win_y2_ = HPGL_MAX_Y;

  // Character settings
  float char_width_ = 0.187f;   // cm
  float char_height_ = 0.269f;  // cm
  float char_dir_run_ = 1, char_dir_rise_ = 0;
  float char_slant_ = 0;
  char label_terminator_ = 0x03;  // ETX

  // Command buffer
  std::string cmd_buf_;
  bool in_label_ = false;  // inside LB command (waiting for terminator)
  std::string label_buf_;

  // Drawing output
  std::vector<PlotSegment> segments_;
};

// Free-function SVG writer over a segment list — shared by HpglPlotter and
// the sub-cycle plotter Device's page (plotter_view.cpp).
// Clears `err` first; on failure returns false and fills it with the failure
// kind and the OS-level reason (open/write/close errno text).
bool plotter_export_svg_segments(const std::vector<PlotSegment>& segments,
                                 const std::string& path, PlotExportError& err);

// Global plotter instance
extern HpglPlotter g_plotter;
