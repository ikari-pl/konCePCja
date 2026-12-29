/* plotter_view.h — the plotter's page for the UI, IPC and SVG surfaces.
 *
 * The page lives in the plotter Device (plotter_hp7470a_segments), which
 * draws on it while a frame runs, so nobody here reads it beside a running
 * frame: the preview shows a copy the frame runner makes between two frames,
 * and the commands take the machine for a moment. With no plotter plugged in
 * the page is empty. */

#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "plotter.h"

// Carriage/pen status, and how many segments the page holds.
struct PlotterViewStatus {
  int pen = 0;
  bool pen_down = false;
  float x = 0, y = 0;
  size_t segments = 0;
  bool page_overflow = false;  // at least one segment did not fit
};

struct PlotterPage {
  std::vector<PlotSegment> segments;
  PlotterViewStatus status;
};

// The page for a window that draws it every frame, at most a frame old. UI
// thread only: the reference is good until the next call. Waits for no frame.
const PlotterPage& plotter_view_page();

// Copies the page for plotter_view_page() when it asked for one and something
// changed. The frame runner calls it between two frames.
void plotter_view_service_frame();

// The rest may be called from any thread, and waits for the frame in progress.
// False when the machine could not be had.
bool plotter_view_status(PlotterViewStatus& status);

// Tear the sheet off.
bool plotter_view_clear();

// Export the page as SVG. Clears `err`; on failure it carries the failure
// kind and the OS-level reason.
bool plotter_view_export_svg(const std::string& path, PlotExportError& err);
