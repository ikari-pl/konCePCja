#pragma once

// The text IPC's replies to `record wav|ym|avi stop|status`, built from what
// a recorder reports (beads-vtww). Pure functions, so the reply forms that
// docs/ipc-protocol.md documents are unit-tested
// (test/recording_replies_test.cpp).

#include <cstdint>
#include <string>

// What a recorder's stop() hands back, read in one go under its lock, so a
// second stop on another thread cannot clear the path between the stop and
// the reply.
struct RecordingStopResult {
  bool was_recording = false;
  std::string path;
  uint64_t count = 0;      // bytes (WAV) or frames (YM, AVI) in the file
  std::string error;       // why the file is incomplete; empty when it is fine
  bool truncated = false;  // ended cleanly at the size limit
};

// `OK <path> <count>`, then ` truncated=size-limit` when the file ended at
// the size limit; `ERR 500 write-failed: <why> (<path>)` when it could not
// be written in full (the recording is stopped either way, the file stays on
// disk); `ERR not-recording` when nothing was recording.
inline std::string record_stop_reply(const RecordingStopResult& r) {
  if (!r.was_recording) return "ERR not-recording\n";
  if (!r.error.empty()) {
    return "ERR 500 write-failed: " + r.error + " (" + r.path + ")\n";
  }
  return "OK " + r.path + " " + std::to_string(r.count) +
         (r.truncated ? " truncated=size-limit" : "") + "\n";
}

// The end of a `record wav|avi status` line while the file has stopped
// growing but the recording is not stopped yet.
inline std::string record_status_note(bool truncated,
                                      const std::string& error) {
  if (truncated) return " truncated=size-limit";
  if (!error.empty()) return " write-failed";
  return "";
}
