/* plotter_view.cpp — see plotter_view.h. */

#include "plotter_view.h"

#include <atomic>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <utility>

#include "hw/plotter_hp7470a.h"
#include "kcpc/kcpc_host.h"
#include "koncepcja.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"

namespace {

// The plugged-in plotter, or nullptr. For whoever holds the machine.
const Device* live_device(PlotterRegs& regs) {
  regs = PlotterRegs{};
  subcycle::Machine const* m = subcycle_bridge_machine();
  if (!m) return nullptr;
  const Device* dev = m->plotter();
  plotter_hp7470a_peek(dev, &regs);
  if (!regs.plugged) {
    regs = PlotterRegs{};
    return nullptr;
  }
  return dev;
}

// Without a machine there is no plotter: read() is not called, and the page
// stays the empty one. False when the machine could not be had.
bool read_board(size_t cost, const std::function<void()>& read) {
  kcpc::Status const got = kcpc_host_read_machine(
      cost, [&read](const subcycle::Machine& /*machine*/) { read(); });
  return got == kcpc::Status::kOk || got == kcpc::Status::kInternal;
}

PlotterViewStatus status_of(const PlotterRegs& r, size_t segments) {
  PlotterViewStatus st;
  st.pen = r.selected_pen;
  st.pen_down = r.pen_down != 0;
  st.x = r.pen_x;
  st.y = r.pen_y;
  st.segments = segments;
  st.page_overflow = r.page_overflow != 0;
  return st;
}

PlotPrimitive prim_of(uint8_t t) {
  switch (t) {
    case 1:
      return PlotPrimitive::Circle;
    case 2:
      return PlotPrimitive::Arc;
    case 3:
      return PlotPrimitive::Label;
    default:
      return PlotPrimitive::Line;
  }
}

std::vector<PlotSegment> converted(const PlotSeg* segs, size_t n) {
  std::vector<PlotSegment> out;
  out.reserve(n);
  for (size_t i = 0; i < n; i++) {
    PlotSegment s;
    s.type = prim_of(segs[i].type);
    s.pen = segs[i].pen;
    s.x1 = segs[i].x1;
    s.y1 = segs[i].y1;
    s.x2 = segs[i].x2;
    s.y2 = segs[i].y2;
    s.radius = segs[i].radius;
    s.start_angle = segs[i].start_angle;
    s.sweep_angle = segs[i].sweep_angle;
    s.line_type = segs[i].line_type;
    s.pattern_len = segs[i].pattern_len;
    s.char_height = segs[i].char_height;
    s.text.assign(segs[i].text, strnlen(segs[i].text, sizeof(segs[i].text)));
    out.push_back(std::move(s));
  }
  return out;
}

// What the frame runner hands to the window. The runner copies raw records
// under the mutex; the window converts them after it has let go.
std::atomic<bool> g_page_wanted{false};
std::mutex g_shared_mutex;
struct Shared {
  std::vector<PlotSeg> segs;
  PlotterRegs regs{};
  uint64_t copies = 0;  // counts the changes of segs
} g_shared;

// For whoever holds the machine.
void copy_page() {
  PlotterRegs regs{};
  const PlotSeg* segs = nullptr;
  size_t n = 0;
  if (const Device* dev = live_device(regs))
    n = plotter_hp7470a_segments(dev, &segs);
  std::scoped_lock const lock(g_shared_mutex);
  // page_rev counts every change; the last segment tells apart two pages with
  // the same count of them (a snapshot was loaded).
  bool const same =
      n == g_shared.segs.size() && regs.page_rev == g_shared.regs.page_rev &&
      (n == 0 ||
       std::memcmp(&segs[n - 1], &g_shared.segs[n - 1], sizeof(PlotSeg)) == 0);
  g_shared.regs = regs;
  if (same) return;
  g_shared.segs.assign(segs, segs + n);
  ++g_shared.copies;
}

}  // namespace

void plotter_view_service_frame() {
  if (g_page_wanted.exchange(false, std::memory_order_acq_rel)) copy_page();
}

const PlotterPage& plotter_view_page() {
  static PlotterPage page;
  static uint64_t copies = 0;
  g_page_wanted.store(true, std::memory_order_release);
  // No frame is coming on a stopped machine, and none is in the way.
  if (cpc_announced_stopped())
    cpc_read_while_stopped([] { plotter_view_service_frame(); });
  std::vector<PlotSeg> segs;
  bool changed = false;
  {
    std::scoped_lock const lock(g_shared_mutex);
    page.status = status_of(g_shared.regs, g_shared.segs.size());
    changed = copies != g_shared.copies;
    if (changed) segs = g_shared.segs;
    copies = g_shared.copies;
  }
  if (changed) page.segments = converted(segs.data(), segs.size());
  return page;
}

bool plotter_view_status(PlotterViewStatus& status) {
  status = status_of(PlotterRegs{}, 0);
  return read_board(sizeof(PlotterRegs), [&status] {
    PlotterRegs regs{};
    const PlotSeg* segs = nullptr;
    const Device* dev = live_device(regs);
    status = status_of(regs, dev ? plotter_hp7470a_segments(dev, &segs) : 0);
  });
}

bool plotter_view_clear() {
  auto const clear = [] {
    PlotterRegs regs{};
    if (const Device* dev = live_device(regs)) plotter_hp7470a_clear_page(dev);
  };
  if (cpc_in_frame_turn()) {  // an IPC event: the runner has the machine
    clear();
    return true;
  }
  return kcpc_host_write_machine(1, clear);
}

bool plotter_view_export_svg(const std::string& path, PlotExportError& err) {
  // Room for a full page: the copy is made while the machine waits.
  std::vector<PlotSeg> segs(PLOTTER_HP7470A_MAX_SEGS);
  size_t n = 0;
  bool const read = read_board(segs.size() * sizeof(PlotSeg), [&segs, &n] {
    PlotterRegs regs{};
    const PlotSeg* from = nullptr;
    const Device* dev = live_device(regs);
    n = dev ? plotter_hp7470a_segments(dev, &from) : 0;
    if (n != 0) std::memcpy(segs.data(), from, n * sizeof(PlotSeg));
  });
  if (!read) {
    err.kind = PlotExportError::Kind::MachineBusy;
    err.reason = "the machine did not stop";
    return false;
  }
  return plotter_export_svg_segments(converted(segs.data(), n), path, err);
}
