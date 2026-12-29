#pragma once

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>

#include "recording_file.h"
#include "recording_replies.h"

class WavRecorder {
 public:
  ~WavRecorder();

  // Start recording. Returns empty string on success, error message on failure.
  // A file already at `path` is replaced when the recording stops, never by a
  // failed start.
  std::string start(const std::string& path, uint32_t sample_rate,
                    uint16_t bits_per_sample, uint16_t channels);

  // Stop recording. Returns bytes of PCM data written. error() says
  // afterwards whether the file is complete.
  uint32_t stop();
  // stop(), and what it did, read together under the lock: the path, the
  // count, the error and the size-limit note (beads-vtww).
  RecordingStopResult stop_and_report();

  // Write PCM samples to WAV file. Thread-safe. The frame runner calls it
  // with each frame's samples (beads-vtww), whether or not an audio device
  // is open.
  void write_samples(const uint8_t* data, uint32_t len);

  // Lock-free: the frame runner asks this every frame.
  bool is_recording() const { return active_.load(std::memory_order_relaxed); }
  std::string current_path() const;
  uint32_t bytes_written() const;
  bool has_error() const;
  // Why the last (or current) recording's file is incomplete; empty when it
  // is fine. Kept after stop() until the next start().
  std::string error() const;
  // The file reached the size limit and ended there, complete: the samples
  // after it are not in it. Kept after stop() until the next start().
  bool truncated() const;
  // The file has stopped growing (error() or truncated()).
  bool stopped_writing() const;

  // The largest file a recording may make: the RIFF sizes are 32-bit. Tests
  // lower it; set before start().
  void set_size_limit(uint64_t bytes) { size_limit_ = bytes; }

 private:
  FILE* file_ = nullptr;
  RecordingFile out_;
  std::string path_;
  uint32_t data_bytes_ = 0;
  uint32_t sample_rate_ = 0;
  uint16_t bits_per_sample_ = 0;
  uint16_t channels_ = 0;
  std::string error_;
  bool truncated_ = false;
  uint64_t size_limit_ = UINT32_MAX;
  std::atomic<bool> active_{false};
  mutable std::mutex mutex_;

  bool write_header() const;
  bool finalize_header() const;
  void fail(const char* what);
};

// Global instance
extern WavRecorder g_wav_recorder;
