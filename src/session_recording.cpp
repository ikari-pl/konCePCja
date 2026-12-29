#include "session_recording.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>

#include "keyboard.h"
#include "koncepcja.h"
#include "slotshandler.h"
#include "startup_manifest.h"
#include "subcycle_bridge.h"

SessionRecorder g_session;

// RAII wrapper for FILE*
namespace {
struct FileCloser {
  void operator()(FILE* f) const {
    if (f) fclose(f);
  }
};
}  // namespace
using FilePtr = std::unique_ptr<FILE, FileCloser>;

// Portable little-endian helpers
namespace {
void write_le32_buf(uint8_t* buf, uint32_t val) {
  buf[0] = static_cast<uint8_t>(val);
  buf[1] = static_cast<uint8_t>(val >> 8);
  buf[2] = static_cast<uint8_t>(val >> 16);
  buf[3] = static_cast<uint8_t>(val >> 24);
}
}  // namespace

namespace {
// A name in the temporary folder that no other call and no other process
// uses. The snapshot beside the recording would take a name the user may have
// a file under.
std::string temp_snapshot_path() {
  static std::atomic<uint32_t> serial{0};
  std::error_code ec;
  std::filesystem::path const dir = std::filesystem::temp_directory_path(ec);
  if (ec) return {};
  return (dir /
          ("koncepcja-session-" + std::to_string(startup_manifest_self_pid()) +
           "-" + std::to_string(serial.fetch_add(1)) + ".sna"))
      .string();
}

void remove_file(const std::string& path) {
  std::error_code ec;
  std::filesystem::remove(path, ec);
}
}  // namespace

namespace {
uint32_t read_le32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}
}  // namespace

namespace {
uint16_t read_le16(const uint8_t* p) {
  return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}
}  // namespace

SessionRecorder::~SessionRecorder() {
  if (state_ == SessionState::RECORDING) stop_recording();
  if (state_ == SessionState::PLAYING) stop_playback();
}

bool SessionRecorder::start_recording(const std::string& path,
                                      const std::string& snap_path) {
  if (state_ != SessionState::IDLE) return false;

  // Read the SNA file that was saved before calling us
  FilePtr snap_f(fopen(snap_path.c_str(), "rb"));
  if (!snap_f) return false;
  fseek(snap_f.get(), 0, SEEK_END);
  long const snap_size = ftell(snap_f.get());
  fseek(snap_f.get(), 0, SEEK_SET);
  if (snap_size <= 0) return false;

  std::vector<uint8_t> snap_data(static_cast<size_t>(snap_size));
  if (fread(snap_data.data(), 1, snap_data.size(), snap_f.get()) !=
      snap_data.size()) {
    return false;
  }
  snap_f.reset();  // done with SNA input

  // Open the KSR file
  rec_file_ = out_.open(path);
  if (!rec_file_) return false;

  // Write header (32 bytes)
  uint8_t header[KSR_HEADER_SIZE] = {};
  header[0] = 'K';
  header[1] = 'S';
  header[2] = 'R';
  header[3] = 0x1A;
  header[4] = KSR_VERSION;
  // SNA size at offset 8 (LE32)
  write_le32_buf(header + 8, static_cast<uint32_t>(snap_size));
  // Event count at offset 12 will be filled on stop
  if (fwrite(header, 1, KSR_HEADER_SIZE, rec_file_) != KSR_HEADER_SIZE) {
    fclose(rec_file_);
    rec_file_ = nullptr;
    out_.discard();
    return false;
  }

  // Write embedded SNA
  if (fwrite(snap_data.data(), 1, snap_data.size(), rec_file_) !=
      snap_data.size()) {
    fclose(rec_file_);
    rec_file_ = nullptr;
    out_.discard();
    return false;
  }

  path_ = path;
  state_ = SessionState::RECORDING;
  frame_count_ = 0;
  event_count_ = 0;
  error_.clear();
  have_prev_rows_ = false;
  return true;
}

// The first failure is kept, and nothing is written after it.
void SessionRecorder::write(const void* data, size_t size) {
  if (!error_.empty()) return;
  errno = 0;
  if (fwrite(data, 1, size, rec_file_) != size) {
    error_ = std::string("cannot write: ") +
             (errno != 0 ? strerror(errno) : "I/O error");
  }
}

void SessionRecorder::record_event(SessionEventType type, uint16_t data) {
  if (state_ != SessionState::RECORDING || !rec_file_) return;
  uint8_t const record[3] = {static_cast<uint8_t>(type),
                             static_cast<uint8_t>(data),
                             static_cast<uint8_t>(data >> 8)};
  write(record, type == SessionEventType::FRAME_SYNC ? 1 : sizeof(record));
  event_count_++;
}

void SessionRecorder::record_keys(const uint8_t* rows) {
  for (int row = 0; row < 16; row++) {
    if (have_prev_rows_ && rows[row] == prev_rows_[row]) continue;
    // Encode as row in high byte, value in low byte
    record_event(SessionEventType::KEY_DOWN,
                 static_cast<uint16_t>((row << 8) | rows[row]));
    prev_rows_[row] = rows[row];
  }
  have_prev_rows_ = true;
}

void SessionRecorder::record_frame_sync() {
  record_event(SessionEventType::FRAME_SYNC);
  frame_count_++;
}

bool SessionRecorder::stop_recording() {
  if (state_ != SessionState::RECORDING) return false;
  if (rec_file_) {
    // Update event count in header (offset 12)
    uint8_t count[4];
    write_le32_buf(count, event_count_);
    errno = 0;
    if (fseek(rec_file_, 12, SEEK_SET) != 0 && error_.empty()) {
      error_ = std::string("cannot write: ") +
               (errno != 0 ? strerror(errno) : "I/O error");
    }
    write(count, sizeof(count));
    errno = 0;
    if (fclose(rec_file_) != 0 && error_.empty()) {
      error_ = std::string("cannot close: ") +
               (errno != 0 ? strerror(errno) : "I/O error");
    }
    rec_file_ = nullptr;
    std::string const kept = error_.empty() ? out_.commit() : out_.keep();
    if (!kept.empty()) error_ += error_.empty() ? kept : "; " + kept;
  }
  state_ = SessionState::IDLE;
  return error_.empty();
}

bool SessionRecorder::start_playback(const std::string& path,
                                     std::string& snap_path_out) {
  if (state_ != SessionState::IDLE) return false;

  FilePtr const f(fopen(path.c_str(), "rb"));
  if (!f) return false;

  // Read header
  uint8_t header[KSR_HEADER_SIZE];
  if (fread(header, 1, KSR_HEADER_SIZE, f.get()) != KSR_HEADER_SIZE) {
    return false;
  }
  if (header[0] != 'K' || header[1] != 'S' || header[2] != 'R' ||
      header[3] != 0x1A) {
    return false;
  }
  if (header[4] != KSR_VERSION) {
    return false;
  }

  uint32_t const sna_size = read_le32(header + 8);
  uint32_t const evt_count = read_le32(header + 12);

  // Both numbers are the file's own claim: hold them against its size before
  // making room for them.
  if (fseek(f.get(), 0, SEEK_END) != 0) return false;
  long const file_size = ftell(f.get());
  if (file_size < static_cast<long>(KSR_HEADER_SIZE) ||
      fseek(f.get(), static_cast<long>(KSR_HEADER_SIZE), SEEK_SET) != 0) {
    return false;
  }
  size_t const payload = static_cast<size_t>(file_size) - KSR_HEADER_SIZE;
  if (sna_size > payload) return false;

  // Read and write SNA to temp file
  std::vector<uint8_t> sna_data(sna_size);
  if (fread(sna_data.data(), 1, sna_size, f.get()) != sna_size) {
    return false;
  }

  // Write SNA to a temp file for snapshot_load
  snap_path_out = temp_snapshot_path();
  FILE* snap_f = fopen(snap_path_out.c_str(), "wb");
  if (!snap_f) return false;
  bool const wrote = fwrite(sna_data.data(), 1, sna_size, snap_f) == sna_size;
  if (fclose(snap_f) != 0 || !wrote) {
    remove_file(snap_path_out);
    return false;
  }

  // Read all events (read-first loop avoids feof() anti-pattern)
  events_.clear();
  events_.reserve(std::min<size_t>(evt_count, payload - sna_size));
  total_frames_ = 0;

  for (;;) {
    uint8_t type_byte;
    if (fread(&type_byte, 1, 1, f.get()) != 1) break;

    SessionEvent evt;
    evt.type = static_cast<SessionEventType>(type_byte);
    evt.data = 0;

    if (evt.type != SessionEventType::FRAME_SYNC) {
      uint8_t d[2];
      if (fread(d, 1, 2, f.get()) != 2) break;
      evt.data = read_le16(d);
    } else {
      total_frames_++;
    }
    events_.push_back(evt);
  }

  path_ = path;
  state_ = SessionState::PLAYING;
  frame_count_ = 0;
  event_count_ = static_cast<uint32_t>(events_.size());
  play_pos_ = 0;
  return true;
}

bool SessionRecorder::next_event(SessionEvent& evt) {
  if (state_ != SessionState::PLAYING) return false;
  while (play_pos_ < events_.size()) {
    if (events_[play_pos_].type == SessionEventType::FRAME_SYNC) {
      return false;  // hit frame boundary, caller should call advance_frame()
    }
    evt = events_[play_pos_++];
    return true;
  }
  return false;  // end of recording
}

bool SessionRecorder::advance_frame() {
  if (state_ != SessionState::PLAYING) return false;
  // Skip to the FRAME_SYNC and past it
  while (play_pos_ < events_.size()) {
    if (events_[play_pos_].type == SessionEventType::FRAME_SYNC) {
      play_pos_++;
      frame_count_++;
      // If no more events remain, the recording is finished
      if (play_pos_ >= events_.size()) {
        stop_playback();
        return false;
      }
      return true;
    }
    play_pos_++;  // skip events that weren't consumed
  }
  // End of recording
  stop_playback();
  return false;
}

bool SessionRecorder::stop_playback() {
  if (state_ != SessionState::PLAYING && state_ != SessionState::IDLE)
    return false;
  events_.clear();
  play_pos_ = 0;
  state_ = SessionState::IDLE;
  return true;
}

SessionStart session_start_recording(const std::string& path) {
  SessionStart result = SessionStart::NotIdle;
  cpc_with_machine_held([&] {
    result = SessionStart::SessionFailed;
    if (g_session.state() != SessionState::IDLE) return 0;
    std::string const snap_path = temp_snapshot_path();
    if (snapshot_save(snap_path) != 0) {
      result = SessionStart::SnapshotFailed;
    } else if (g_session.start_recording(path, snap_path)) {
#ifdef KONCPC_ULTRA
      subcycle_bridge_disconnect_ultra();
#endif
      result = SessionStart::Ok;
    }
    remove_file(snap_path);
    return 0;
  });
  return result;
}

SessionStart session_start_playback(const std::string& path) {
  SessionStart result = SessionStart::NotIdle;
  cpc_with_machine_held([&] {
    result = SessionStart::SessionFailed;
    std::string snap_path;
    if (!g_session.start_playback(path, snap_path)) return 0;
#ifdef KONCPC_ULTRA
    subcycle_bridge_disconnect_ultra();
#endif
    subcycle_bridge_silicon_disc_set_aside();
    if (snapshot_load(snap_path, SnapshotSiliconDisc::Restore) != 0) {
      session_end_playback();
      result = SessionStart::SnapshotFailed;
    } else {
      cpc_announce_reset({});  // as for any other snapshot
      result = SessionStart::Ok;
    }
    remove_file(snap_path);
    return 0;
  });
  return result;
}

void session_end_playback() {
  if (g_session.state() != SessionState::PLAYING) return;
  g_session.stop_playback();
  session_give_back_machine();
}

void session_give_back_machine() {
  kbd_matrix_release_all(keyboard_matrix);
  subcycle_bridge_silicon_disc_put_back();
}

bool session_stop() {
  return cpc_with_machine_held([] {
           if (g_session.state() == SessionState::RECORDING) {
             g_session.stop_recording();
           } else {
             session_end_playback();
           }
           return 0;
         }) == 0;
}
