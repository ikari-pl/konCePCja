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
}

ChipView chip_view() {
  g_view_wanted.store(true, std::memory_order_release);
  // No frame is coming on a stopped machine, and none is in the way.
  if (cpc_announced_stopped())
    cpc_read_while_stopped([] { chip_view_service_frame(); });
  std::scoped_lock const lock(g_view_mutex);
  return g_view;
}

namespace {
std::atomic<bool> g_scope_requested{false};
uint64_t g_scope_until = 0;
uint64_t g_frame_start_tick = 0;
AudioScope g_recording;
std::mutex g_scope_mutex;
AudioScope g_published;
}  // namespace

void audio_scope_request() {
  g_scope_requested.store(true, std::memory_order_release);
}

const AudioScope& audio_scope_at_boundary() {
  audio_scope_request();
  return g_recording;
}

AudioScope audio_scope_view() {
  audio_scope_request();
  std::scoped_lock const lock(g_scope_mutex);
  return g_published;
}

void audio_scope_reset() {
  g_scope_until = 0;
  g_frame_start_tick = 0;
  g_recording = {};
  std::scoped_lock const lock(g_scope_mutex);
  g_published = {};
}

subcycle::PsgTrace* audio_scope_begin(uint64_t now_ms) {
  if (g_scope_requested.exchange(false, std::memory_order_acq_rel)) {
    // Wall time keeps the history continuous even in an unpaced run.
    g_scope_until = now_ms + 500;
  }
  if (now_ms >= g_scope_until) {
    if (g_scope_until) audio_scope_reset();
    return nullptr;
  }
  return &g_recording.trace;
}

void audio_scope_end(const Device* psg, bool completed) {
  auto& trace = g_recording.trace;
  if (completed) {
    trace.finish_frame(g_frame_start_tick);
    g_frame_start_tick = trace.ticks;
  }
  psg_peek(psg, &g_recording.psg);
  std::scoped_lock const lock(g_scope_mutex);
  g_published = g_recording;
}
