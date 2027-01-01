#pragma once

// UI-neutral state owned by the host runtime (beads-cv2.4, beads-cv2.5).
//
// Data the emulation side produces and both the modern UI and the IPC server
// read: frame/audio telemetry, the tape scopes and block index, the drive
// LEDs and the FPS text.  It used to live in imgui_state, which made the
// emulation loop, the bridge and the IPC server depend on a UI header.
// Nothing here knows about ImGui; the core build links it as is.

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "types.h"

// A pointer-free snapshot. Presenting a frame does not keep the next frame
// from overwriting the rings while ImGui walks them.
struct HostTapeScope {
  uint64_t wave_sequence = 0;
  uint64_t decoded_sequence = 0;
  int blocks = 0;
  bool playing = false;
  bool motor = false;
  int current_block = 0;  // the deck's block ordinal, mirrored each frame

  // RAW scope: the deck's output level, one sample per frame while it plays.
  static constexpr int kWaveSamples = 128;
  byte wave_buf[kWaveSamples] = {};
  int wave_head = 0;  // next slot to write == the oldest sample

  // BITS scope: the data bits the deck decoded.
  static constexpr int kDecodedSamples = 200;
  byte decoded_buf[kDecodedSamples] = {};
  int decoded_head = 0;
};

// Only the runner or a pause-lease holder touches the working copy. The
// block table belongs to pbTapeImage and never travels to the renderer.
struct HostTapeView : HostTapeScope {
  std::vector<uint32_t> block_offsets;  // byte offsets from the first CDT block
};
extern HostTapeView g_host_tape;

HostTapeScope host_tape_scope();
void host_tape_publish(bool motor, bool playing);

void host_tape_push_wave(byte level);
void host_tape_push_decoded(byte bit);
void host_tape_clear_decoded();

// The status-bar values the frame runner refreshes once per completed frame.
struct HostDriveStatus {
  bool present = false;
  unsigned track = 0;
};
struct HostStatusView {
  bool drive_a_led = false;
  bool drive_b_led = false;
  bool disc_altered = false;
  std::string fps_text;  // "50FPS 100%", empty when CPC.scr_fps is off
  std::array<HostDriveStatus, 2> drives{};

  // Frame runner or stopped-machine reader only.
  void capture_drives();
};

// A copy, and its replacement, under a lock: the render thread draws while the
// next frame is already running. Safe from any thread.
HostStatusView host_status();
void host_status_publish(const HostStatusView& status);

// One sample of the frame/audio telemetry the frame runner publishes once a
// second.  The IPC 'metrics' command and the --debug bar report it.
struct HostFrameMetrics {
  float frame_time_avg_us = 0.0f;
  float frame_time_min_us = 0.0f;
  float frame_time_max_us = 0.0f;
  float display_time_avg_us = 0.0f;
  float sleep_time_avg_us = 0.0f;
  float z80_time_avg_us = 0.0f;
  int audio_underruns = 0;       // SDL queue empty when we pushed
  int audio_near_underruns = 0;  // queue below one buffer
  int audio_pushes = 0;          // pushes this second
  float audio_queue_avg_ms = 0.0f;
  float audio_queue_min_ms = 0.0f;
  float audio_push_interval_max_us = 0.0f;  // longest gap between pushes
};

// Consistent snapshot of the telemetry, taken under the stats lock.  Safe
// from any thread.
HostFrameMetrics host_frame_metrics();
// Replace the telemetry under the stats lock.  The frame runner is the only
// writer, so it may read with host_frame_metrics(), change some fields and
// publish without losing an update.
void host_frame_metrics_publish(const HostFrameMetrics& m);
