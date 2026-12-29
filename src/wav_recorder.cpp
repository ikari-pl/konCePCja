#include "wav_recorder.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

namespace {
bool write_le_u16(uint16_t val, FILE* f) {
  return fputc(val & 0xff, f) != EOF && fputc((val >> 8) & 0xff, f) != EOF;
}
bool write_le_u32(uint32_t val, FILE* f) {
  return fputc(val & 0xff, f) != EOF && fputc((val >> 8) & 0xff, f) != EOF &&
         fputc((val >> 16) & 0xff, f) != EOF &&
         fputc((val >> 24) & 0xff, f) != EOF;
}
}  // namespace

WavRecorder g_wav_recorder;

namespace {
constexpr uint32_t kHeaderBytes = 44;
}  // namespace

WavRecorder::~WavRecorder() {
  if (file_) {
    stop();
  }
}

std::string WavRecorder::start(const std::string& path, uint32_t sample_rate,
                               uint16_t bits_per_sample, uint16_t channels) {
  std::scoped_lock const lock(mutex_);
  if (file_) {
    return "already recording";
  }

  file_ = out_.open(path);
  if (!file_) {
    return std::string("cannot open file: ") + strerror(errno);
  }

  path_ = path;
  data_bytes_ = 0;
  sample_rate_ = sample_rate;
  bits_per_sample_ = bits_per_sample;
  channels_ = channels;
  error_.clear();
  truncated_ = false;

  errno = 0;
  if (!write_header()) {
    fail("cannot write");
    std::string const why = error_;
    static_cast<void>(fclose(file_));  // already failed: that is the reason
    file_ = nullptr;
    out_.discard();
    path_.clear();
    return why;
  }
  active_.store(true);
  return "";
}

uint32_t WavRecorder::stop() {
  return static_cast<uint32_t>(stop_and_report().count);
}

RecordingStopResult WavRecorder::stop_and_report() {
  std::scoped_lock const lock(mutex_);
  RecordingStopResult r;
  if (!file_) {
    return r;
  }

  active_.store(false);
  errno = 0;
  if (!finalize_header()) fail("cannot write");
  errno = 0;
  if (fclose(file_) != 0) fail("cannot close");
  file_ = nullptr;
  std::string const kept = error_.empty() ? out_.commit() : out_.keep();
  if (!kept.empty()) error_ += error_.empty() ? kept : "; " + kept;

  r.was_recording = true;
  r.path = path_;
  r.count = data_bytes_;
  r.error = error_;
  r.truncated = truncated_;
  data_bytes_ = 0;
  path_.clear();
  return r;
}

void WavRecorder::write_samples(const uint8_t* data, uint32_t len) {
  std::scoped_lock const lock(mutex_);
  if (!file_ || len == 0 || truncated_ || !error_.empty()) return;

  // The RIFF sizes are 32-bit: end the file before a write that would take
  // it past the limit, with the header still right (beads-vtww).
  if (uint64_t{kHeaderBytes} + data_bytes_ + len > size_limit_) {
    truncated_ = true;
    return;
  }
  errno = 0;
  size_t const written = fwrite(data, 1, len, file_);
  data_bytes_ += static_cast<uint32_t>(written);
  if (written < len) fail("cannot write");
}

void WavRecorder::fail(const char* what) {
  if (error_.empty()) {
    error_ =
        std::string(what) + ": " + (errno != 0 ? strerror(errno) : "I/O error");
  }
}

std::string WavRecorder::current_path() const {
  std::scoped_lock const lock(mutex_);
  return path_;
}

uint32_t WavRecorder::bytes_written() const {
  std::scoped_lock const lock(mutex_);
  return data_bytes_;
}

bool WavRecorder::truncated() const {
  std::scoped_lock const lock(mutex_);
  return truncated_;
}

bool WavRecorder::stopped_writing() const {
  std::scoped_lock const lock(mutex_);
  return truncated_ || !error_.empty();
}

bool WavRecorder::has_error() const {
  std::scoped_lock const lock(mutex_);
  return !error_.empty();
}

std::string WavRecorder::error() const {
  std::scoped_lock const lock(mutex_);
  return error_;
}

// Write the initial 44-byte WAV header with placeholder sizes.
// Sizes will be patched by finalize_header() when recording stops.
bool WavRecorder::write_header() const {
  uint32_t const byte_rate = sample_rate_ * channels_ * (bits_per_sample_ / 8);
  uint16_t const block_align =
      static_cast<uint16_t>(channels_ * (bits_per_sample_ / 8));
  bool ok = true;

  // RIFF header
  ok = ok && fwrite("RIFF", 1, 4, file_) == 4;
  ok = ok && write_le_u32(0, file_);  // file size placeholder, will be patched
  ok = ok && fwrite("WAVE", 1, 4, file_) == 4;

  // fmt sub-chunk
  ok = ok && fwrite("fmt ", 1, 4, file_) == 4;
  ok = ok && write_le_u32(16, file_);  // fmt chunk size
  ok = ok && write_le_u16(1, file_);   // audio format = PCM
  ok = ok && write_le_u16(channels_, file_);
  ok = ok && write_le_u32(sample_rate_, file_);
  ok = ok && write_le_u32(byte_rate, file_);
  ok = ok && write_le_u16(block_align, file_);
  ok = ok && write_le_u16(bits_per_sample_, file_);

  // data sub-chunk
  ok = ok && fwrite("data", 1, 4, file_) == 4;
  ok = ok && write_le_u32(0, file_);  // data size placeholder, will be patched
  return ok;
}

// Seek back to the header and patch the file size and data size fields.
bool WavRecorder::finalize_header() const {
  bool ok = true;

  // Patch data sub-chunk size at offset 40
  ok = ok && fseek(file_, 40, SEEK_SET) == 0;
  ok = ok && write_le_u32(data_bytes_, file_);

  // Patch RIFF chunk size at offset 4: total file size - 8
  uint32_t const riff_size =
      data_bytes_ + 36;  // 44 - 8 = 36 bytes of header after RIFF size
  ok = ok && fseek(file_, 4, SEEK_SET) == 0;
  ok = ok && write_le_u32(riff_size, file_);

  return ok && fflush(file_) == 0;
}
