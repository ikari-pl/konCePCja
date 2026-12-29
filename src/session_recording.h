#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "recording_file.h"

// konCePCja Session Recording (.ksr format)
//
// File layout:
//   [32-byte header]
//   [SNA snapshot data (variable length)]
//   [event records until EOF]
//
// Header (32 bytes):
//   0-3:   magic "KSR\x1A"
//   4:     version (1)
//   5-7:   reserved
//   8-11:  SNA size (LE32)
//   12-15: event count (LE32) — filled on close
//   16-31: reserved

constexpr uint32_t KSR_MAGIC = 0x1A52534B;  // "KSR\x1A" little-endian
constexpr uint8_t KSR_VERSION = 1;
constexpr size_t KSR_HEADER_SIZE = 32;

// Event types
enum class SessionEventType : uint8_t {
  FRAME_SYNC = 0x00,  // 1 byte: type only (marks frame boundary)
  KEY_DOWN = 0x01,    // 3 bytes: type + CPC key code (uint16_t LE)
  KEY_UP = 0x02,      // 3 bytes: type + CPC key code (uint16_t LE)
  JOY_STATE = 0x03,   // 3 bytes: type + joystick bitmask (uint16_t LE)
};

struct SessionEvent {
  SessionEventType type;
  uint16_t data;  // key code or joystick state
};

// Recording states
enum class SessionState : std::uint8_t {
  IDLE,
  RECORDING,
  PLAYING,
};

class SessionRecorder {
 public:
  SessionRecorder() = default;
  ~SessionRecorder();

  // Recording
  bool start_recording(const std::string& path, const std::string& snap_path);
  void record_event(SessionEventType type, uint16_t data = 0);
  void record_frame_sync();
  // One frame's keyboard matrix (16 rows): the rows that changed since the
  // last frame of this recording, all of them on its first frame.
  void record_keys(const uint8_t* rows);
  // Ends the recording. False when none was running or its file is not whole
  // (see error()).
  bool stop_recording();

  // Playback. The embedded snapshot is written to a temporary file of its own,
  // named in snap_path_out; the caller removes it.
  bool start_playback(const std::string& path, std::string& snap_path_out);
  // Get next event for current frame. Returns false when no more events this
  // frame.
  bool next_event(SessionEvent& evt);
  // Advance to next frame. Returns false if recording is finished.
  bool advance_frame();
  bool stop_playback();

  // State
  SessionState state() const { return state_; }
  uint32_t frame_count() const { return frame_count_; }
  uint32_t event_count() const { return event_count_; }
  uint32_t total_frames() const { return total_frames_; }
  const std::string& path() const { return path_; }
  // Why the last recording's file is incomplete; empty when it is whole.
  // Kept after stop_recording() until the next start_recording().
  const std::string& error() const { return error_; }

 private:
  SessionState state_ = SessionState::IDLE;
  std::string path_;
  uint32_t frame_count_ = 0;
  uint32_t event_count_ = 0;
  uint32_t total_frames_ = 0;

  // Recording state
  FILE* rec_file_ = nullptr;
  RecordingFile out_;
  std::string error_;
  uint8_t prev_rows_[16] = {0};
  bool have_prev_rows_ = false;

  void write(const void* data, size_t size);

  // Playback state
  std::vector<SessionEvent> events_;  // all events loaded at once
  size_t play_pos_ = 0;               // current position in events_
};

extern SessionRecorder g_session;

// g_session is read and written by the frame runner after every frame, and a
// session starts from a snapshot of the machine. These hold the machine still
// (cpc_with_machine_held()) for both, so the first recorded or replayed frame
// is the one after the snapshot.
enum class SessionStart : std::uint8_t {
  Ok,
  NotIdle,         // the machine could not be held; nothing was done
  SnapshotFailed,  // the snapshot was not written, or not loaded
  SessionFailed,   // the .ksr file, or a session already in progress
};
// Records to `path`, starting with a snapshot of the machine inside it.
SessionStart session_start_recording(const std::string& path);
// Loads the snapshot in `path` and replays its events. A fitted Silicon Disc
// has the recorded contents until the replay ends, then the user's again.
SessionStart session_start_playback(const std::string& path);
// Ends the recording or the replay. False when the machine could not be held.
// A recording that was not written whole has g_session.error() set.
bool session_stop();
// Ends a replay whose machine is reset or replaced: the keys left in it belong
// to the program that is gone. The caller holds the machine still.
void session_end_playback();
// What the end of every replay owes the user: no key left down whose recorded
// release will not come, and their own Silicon Disc.
void session_give_back_machine();
