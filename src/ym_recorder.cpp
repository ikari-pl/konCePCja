#include "ym_recorder.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

#include "recording_file.h"

namespace {

bool write_be_u16(uint16_t val, FILE* f) {
  return fputc((val >> 8) & 0xff, f) != EOF && fputc(val & 0xff, f) != EOF;
}

bool write_be_u32(uint32_t val, FILE* f) {
  return fputc((val >> 24) & 0xff, f) != EOF &&
         fputc((val >> 16) & 0xff, f) != EOF &&
         fputc((val >> 8) & 0xff, f) != EOF && fputc(val & 0xff, f) != EOF;
}

}  // namespace

YmRecorder g_ym_recorder;

YmRecorder::~YmRecorder() {
  if (recording_) {
    stop();
  }
}

std::string YmRecorder::start(const std::string& path) {
  std::scoped_lock const lock(mutex_);
  if (recording_) {
    return "already recording";
  }

  // Verify the path is writable by opening it briefly. A file already there
  // is untouched until stop(), unless its folder takes no new file.
  RecordingFile out;
  FILE* f = out.open(path);
  if (!f) {
    return std::string("cannot open file: ") + strerror(errno);
  }
  bool const closed = fclose(f) == 0;
  int const close_error = errno;
  out.discard();
  if (!closed) {
    return std::string("cannot close file: ") + strerror(close_error);
  }

  path_ = path;
  frames_.clear();
  stored_shape_ = -1;
  recording_ = true;
  error_.clear();
  active_.store(true);
  return "";
}

uint32_t YmRecorder::stop() {
  return static_cast<uint32_t>(stop_and_report().count);
}

RecordingStopResult YmRecorder::stop_and_report() {
  std::scoped_lock const lock(mutex_);
  RecordingStopResult r;
  if (!recording_) {
    return r;
  }

  recording_ = false;
  active_.store(false);
  uint32_t const count = static_cast<uint32_t>(frames_.size());

  RecordingFile out;
  errno = 0;
  if (write_ym5_file(out)) {
    error_ = out.commit();
  } else {
    error_ = std::string("cannot write: ") +
             (errno != 0 ? strerror(errno) : "I/O error");
    out.discard();
  }

  r.was_recording = true;
  r.path = path_;
  r.count = count;
  r.error = error_;
  path_.clear();
  frames_.clear();
  return r;
}

void YmRecorder::capture_frame(const uint8_t* regs, bool shape_written) {
  std::scoped_lock const lock(mutex_);
  if (!recording_) return;

  std::array<uint8_t, 14> frame;
  for (int i = 0; i < NUM_REGISTERS; i++) {
    frame[i] = regs[i];
  }
  // A channel that follows the envelope needs its shape in the file, also
  // when it was written before the recording began (or came with a snapshot).
  bool const envelope_used = ((regs[8] | regs[9] | regs[10]) & 0x10) != 0;
  if (shape_written || (envelope_used && regs[ENV_SHAPE] != stored_shape_)) {
    stored_shape_ = regs[ENV_SHAPE];
  } else {
    frame[ENV_SHAPE] = SHAPE_NOT_WRITTEN;
  }
  frames_.push_back(frame);
}

bool YmRecorder::has_error() const {
  std::scoped_lock const lock(mutex_);
  return !error_.empty();
}

std::string YmRecorder::error() const {
  std::scoped_lock const lock(mutex_);
  return error_;
}

uint32_t YmRecorder::frame_count() const {
  std::scoped_lock const lock(mutex_);
  return static_cast<uint32_t>(frames_.size());
}

std::string YmRecorder::current_path() const {
  std::scoped_lock const lock(mutex_);
  return path_;
}

bool YmRecorder::write_ym5_file(RecordingFile& out) {
  FILE* f = out.open(path_);
  if (!f) return false;

  bool ok = true;
  uint32_t const num_frames = static_cast<uint32_t>(frames_.size());

  // 1. Magic: "YM5!"
  ok = ok && fwrite("YM5!", 1, 4, f) == 4;

  // 2. Check string: "LeOnArD!"
  ok = ok && fwrite("LeOnArD!", 1, 8, f) == 8;

  // 3. Number of frames (uint32_t BE)
  ok = ok && write_be_u32(num_frames, f);

  // 4. Song attributes (uint32_t BE) - 1 = interleaved
  ok = ok && write_be_u32(1, f);

  // 5. Number of digidrums (uint16_t BE) - 0
  ok = ok && write_be_u16(0, f);

  // 6. Master clock (uint32_t BE) - 1000000 for CPC
  ok = ok && write_be_u32(1000000, f);

  // 7. Player frequency (uint16_t BE) - 50 Hz for PAL CPC
  ok = ok && write_be_u16(50, f);

  // 8. VBL loop frame (uint32_t BE) - 0
  ok = ok && write_be_u32(0, f);

  // 9. Additional data size (uint16_t BE) - 0
  ok = ok && write_be_u16(0, f);

  // 10. Song name (null-terminated)
  const char* song_name = "konCePCja recording";
  size_t const name_len = strlen(song_name) + 1;
  ok = ok && fwrite(song_name, 1, name_len, f) == name_len;

  // 11. Author name (null-terminated)
  ok = ok && fputc(0, f) != EOF;

  // 12. Comment (null-terminated)
  ok = ok && fputc(0, f) != EOF;

  // 13. Register data: interleaved format
  // 16 blocks, each block is num_frames bytes (one byte per frame for that
  // register)
  for (int reg = 0; reg < NUM_FILE_REGISTERS && ok; reg++) {
    for (uint32_t frame = 0; frame < num_frames && ok; frame++) {
      int const val = reg < NUM_REGISTERS ? frames_[frame][reg] : 0;
      ok = ok && (fputc(val, f) != EOF);
    }
  }

  // 14. End marker: "End!"
  ok = ok && fwrite("End!", 1, 4, f) == 4;

  if (fclose(f) != 0) {
    ok = false;
  }
  return ok;
}
