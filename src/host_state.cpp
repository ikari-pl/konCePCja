// UI-neutral host state (beads-cv2.4, beads-cv2.5).  See host_state.h.

#include "host_state.h"

#include <mutex>

HostTapeView g_host_tape;

namespace {
// Guards g_metrics: the frame runner writes it once a second, the render
// thread (--debug bar) and the IPC thread ('metrics') read it.
std::mutex g_metrics_mutex;
HostFrameMetrics g_metrics;
// Guards g_status: written once a frame, read once a drawn frame.
std::mutex g_status_mutex;
HostStatusView g_status;
std::mutex g_tape_mutex;
HostTapeScope g_tape_scope;
}  // namespace

HostTapeScope host_tape_scope() {
  std::scoped_lock const lock(g_tape_mutex);
  return g_tape_scope;
}

void host_tape_publish(bool motor, bool playing) {
  g_host_tape.blocks = static_cast<int>(g_host_tape.block_offsets.size());
  g_host_tape.motor = motor;
  g_host_tape.playing = playing;
  std::scoped_lock const lock(g_tape_mutex);
  g_tape_scope = g_host_tape;
}

void host_tape_push_wave(byte level) {
  ++g_host_tape.wave_sequence;
  g_host_tape.wave_buf[g_host_tape.wave_head] = level;
  g_host_tape.wave_head =
      (g_host_tape.wave_head + 1) % HostTapeView::kWaveSamples;
}

void host_tape_push_decoded(byte bit) {
  ++g_host_tape.decoded_sequence;
  g_host_tape.decoded_buf[g_host_tape.decoded_head] = bit;
  g_host_tape.decoded_head =
      (g_host_tape.decoded_head + 1) % HostTapeView::kDecodedSamples;
}

void host_tape_clear_decoded() {
  g_host_tape.decoded_sequence = 0;
  g_host_tape.decoded_head = 0;
  for (byte& b : g_host_tape.decoded_buf) b = 0;
}

HostStatusView host_status() {
  std::scoped_lock const lock(g_status_mutex);
  return g_status;
}

void host_status_publish(const HostStatusView& status) {
  std::scoped_lock const lock(g_status_mutex);
  g_status = status;
}

HostFrameMetrics host_frame_metrics() {
  std::scoped_lock const lock(g_metrics_mutex);
  return g_metrics;
}

void host_frame_metrics_publish(const HostFrameMetrics& m) {
  std::scoped_lock const lock(g_metrics_mutex);
  g_metrics = m;
}
