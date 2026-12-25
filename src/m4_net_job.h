/* konCePCja - Amstrad CPC Emulator
   M4 Board - downloads and name lookups on their own thread

   A server or a resolver can take half a minute to answer, or never do it, and
   M4 commands run on the emulation thread. The board starts a job here and
   looks at it once a frame.
*/

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace m4net {

// What a job came to. Only read it once finished() has said so.
struct Result {
  bool ok = false;
  std::string error;          // why not, for the CPC's screen
  std::vector<uint8_t> data;  // download_to_memory()
  uint32_t ip = 0;            // lookup(): the first octet in the top byte
};

struct State;

// One running job. Destroying or cancelling it does not wait: the worker stops
// on its own and removes what it wrote.
class Job {
 public:
  Job() = default;
  ~Job() { cancel(); }
  Job(const Job&) = delete;
  Job& operator=(const Job&) = delete;

  // Each replaces the job before it. False when no worker could be started.
  // `allow_loopback` lets the transfer reach this computer's own addresses.
  bool download_to_file(const std::string& url, const std::string& path,
                        bool allow_loopback);
  // `size` bytes at most, after `skip` bytes of the file.
  bool download_to_memory(const std::string& url, size_t skip, size_t size,
                          bool allow_loopback);
  bool lookup(const std::string& host);

  bool active() const { return state_ != nullptr; }
  // True once, when the job is done: moves the outcome to `out` and forgets it.
  bool finished(Result& out);
  void cancel();

 private:
  std::shared_ptr<State> state_;
};

// 127.0.0.0/8 and 0.0.0.0/8: this computer, whoever asks. First octet on top.
bool is_this_computer(uint32_t ip);

// Wait up to `timeout_ms` for cancelled workers to end; false if one remains.
// libcurl must not be shut down under it.
bool wait_for_workers(int timeout_ms);

}  // namespace m4net
