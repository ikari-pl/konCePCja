#include "chip_view.h"

#include <algorithm>
#include <atomic>
#include <mutex>

#include "koncepcja.h"

extern t_CRTC CRTC;
extern t_GateArray GateArray;
extern t_PSG PSG;

// What the frame runner hands to the windows, as asic_debug.cpp does.
namespace {
std::atomic<bool> g_view_wanted{false};
std::mutex g_view_mutex;
ChipView g_view;
}  // namespace

void chip_view_service_frame() {
  if (!g_view_wanted.exchange(false, std::memory_order_acq_rel)) return;
  std::scoped_lock const lock(g_view_mutex);
  std::copy_n(CRTC.registers, g_view.crtc_registers.size(),
              g_view.crtc_registers.begin());
  g_view.screen_mode = GateArray.scr_mode;
  g_view.rom_config = GateArray.ROM_config;
  g_view.ram_config = GateArray.RAM_config;
  g_view.pen = GateArray.pen;
  g_view.psg = PSG.RegisterAY;
  g_view.scope = g_psg_scope;
}

ChipView chip_view() {
  g_view_wanted.store(true, std::memory_order_release);
  // No frame is coming on a stopped machine, and none is in the way.
  if (cpc_announced_stopped())
    cpc_read_while_stopped([] { chip_view_service_frame(); });
  std::scoped_lock const lock(g_view_mutex);
  return g_view;
}
