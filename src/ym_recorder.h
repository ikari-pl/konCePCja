#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include "recording_file.h"
#include "recording_replies.h"

class YmRecorder {
 public:
  ~YmRecorder();

  // Start recording. Returns empty string on success, error message on failure.
  std::string start(const std::string& path);

  // Stop recording and write YM5 file. Returns frame count, or 0 if not
  // recording.
  uint32_t stop();
  // stop(), and what it did, read together under the lock: the path, the
  // count, the error and the size-limit note (beads-vtww).
  RecordingStopResult stop_and_report();

  // Capture one frame of PSG register data (14 registers).
  // Call once per VBL. `shape_written`: the program wrote register 13 during
  // the frame. A player restarts the envelope at every value it finds there,
  // so a frame that only holds the shape is stored as 0xFF, "not written".
  void capture_frame(const uint8_t* regs, bool shape_written);

  // Lock-free: the frame runner asks this every frame.
  bool is_recording() const { return active_.load(std::memory_order_relaxed); }
  bool has_error() const;
  // Why the last recording's file could not be written; empty when it was.
  // Kept after stop() until the next start().
  std::string error() const;
  uint32_t frame_count() const;
  std::string current_path() const;

 private:
  static constexpr int NUM_REGISTERS = 14;
  // A YM5 frame is 16 bytes: the last two carry timer effects of the Atari
  // ST, which the CPC does not have. Written as zeros.
  static constexpr int NUM_FILE_REGISTERS = 16;
  static constexpr int ENV_SHAPE = 13;
  static constexpr uint8_t SHAPE_NOT_WRITTEN = 0xFF;

  std::string path_;
  std::vector<std::array<uint8_t, 14>> frames_;
  int stored_shape_ = -1;  // the last shape stored in frames_, -1 none yet
  bool recording_ = false;
  RecordingFile out_;
  FILE* file_ = nullptr;  // open from start(), so that no other recorder has it
  std::string error_;
  std::atomic<bool> active_{false};
  mutable std::mutex mutex_;

  bool write_ym5_file(FILE* f) const;
};

// Global instance
extern YmRecorder g_ym_recorder;
