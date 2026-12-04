#pragma once

// A --connect frontend's link to a remote core (beads-3sp.3): one KCPC
// connection (kcpc::Client), the core's frame ring (kcpc::FbRingReader) and
// the one thread that owns both.
//
// Threads. The session thread connects, subscribes, reads the ring and runs
// every request; it is the only thread that calls the client or the ring
// reader. The client's reader thread runs on_event(), which only notes what
// happened (under mutex_) and wakes the session thread: it never waits for a
// reply. Every other thread (the render thread, the text IPC) talks to the
// session through what is below:
//   - status() and copy_shown() copy state under mutex_, never block on the
//     socket, and are safe on the render thread;
//   - post() queues a request and returns at once (render thread: the
//     topbar's Pause, Take control);
//   - call(), refresh_and_copy() and wait_link() wait for the session
//     thread, bounded by their timeout. Never on the render thread.
//
// Frames. The session copies the ring's latest frame into ONE buffer of its
// own, whose address never changes, and hands that buffer to the FrameSink on
// the session thread (the presenter caches its view of the frame by address,
// beads-3sp.2). Pacing is remote::FramePacing (decision D-B).
//
// Losing the core. The session never gives up: when the connection fails or
// ends it says so (link kDisconnected, with why) and tries the same port
// again, remote::ReconnectBackoff apart (decision D-G).
//
// Control. HELLO asks for control without force (decision D-H): when another
// client holds it the session is an observer, and kTakeControl forces it.
//
// Input (beads-3sp.4). post_input() queues keys, KEYS_RELEASE and text from
// any thread without waiting; the session thread sends them in the order
// they were queued. The queue is bounded (Options::max_queued_input). What is
// not sent is dropped, never sent late out of order:
//   - as an observer: dropped, and the caller is told (kObserver), so the UI
//     can say why; an observer holds no keys on the core, so nothing is owed;
//   - while the link is down: dropped (kNotConnected). The core already let
//     go of what this client held when the connection ended, but a release
//     dropped meanwhile, after keys were pressed on the link that ended, is
//     answered with a KEYS_RELEASE as soon as the link is up again, before
//     anything else (a frontend that never pressed a key owes none);
//   - when the queue is full: dropped (kFull), and when it was a release a
//     KEYS_RELEASE is queued after what is waiting (one, past the bound), so
//     no key stays down on the core.
// A press dropped leaves nothing held, so it costs no KEYS_RELEASE.
//
// SDL-free and emulator-free: test_runner runs it against kcpc::Server.

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "kcpc/fb_ring_reader.h"
#include "kcpc/kcpc_client.h"
#include "remote_pacing.h"

namespace remote {

enum class Link : std::uint8_t {
  kConnecting,    // an attempt is under way
  kConnected,     // HELLO done, subscribed, run state read
  kDisconnected,  // the last attempt failed or the connection ended
};

const char* link_name(Link link);

struct Status {
  Link link = Link::kConnecting;
  int port = 0;
  std::uint32_t client_id = 0;   // this connection's, 0 while not connected
  std::uint32_t controller = 0;  // who holds control, 0 = nobody
  bool paused = false;           // the core's announced run state
  bool ring = false;             // the core's frame ring is mapped
  std::uint32_t core_pid = 0;
  std::string server_version;
  std::uint64_t shown = 0;       // frames handed to the sink, all connections
  std::uint64_t seq = 0;         // the ring sequence number of the shown frame
  std::uint32_t interval = 0;    // the EVT_FRAME interval subscribed with
  int failures = 0;              // attempts failed since the last connection
  std::uint64_t run_events = 0;  // EVT_STOPPED/EVT_RESUMED seen, all time
  std::uint64_t input_sent = 0;  // input requests the core took, all time
  std::uint64_t input_dropped = 0;  // input not sent (see "Input"), all time
  std::string why;                  // why the link is down, or the last refusal

  bool is_controller() const {
    return link == Link::kConnected && client_id != 0 &&
           controller == client_id;
  }
};

// Requests the session runs on its own thread.
enum class Command : std::uint8_t {
  kPause,
  kRun,
  kTogglePause,  // pause when running, run when paused
  kTakeControl,  // CONTROL acquire with force
  kKeysRelease,  // KEYS_RELEASE (focus left the window, decision D-H)
};

// One piece of input for the core (see "Input" above).
struct InputOp {
  enum class Kind : std::uint8_t {
    kKey,         // KEY: one matrix line
    kReleaseAll,  // KEYS_RELEASE
    kText,        // TEXT, in its own ~KEY~ syntax
  };
  Kind kind = Kind::kKey;
  kcpc::KeyRequest key;  // kKey
  std::string text;      // kText

  bool is_release() const {
    return kind == Kind::kReleaseAll || (kind == Kind::kKey && key.down == 0);
  }
};

// How post_input() took it.
enum class InputQueued : std::uint8_t {
  kQueued,
  kObserver,      // another client holds control: dropped
  kNotConnected,  // no link to the core: dropped
  kFull,          // the queue is full: dropped
};

// Called on the session thread with the shown frame (RGB24, width x height,
// stride width * 3), always the same buffer.
using FrameSink =
    std::function<void(const std::uint8_t* rgb24, int width, int height)>;

struct Options {
  int port = 0;
  std::string client_name = "koncepcja --connect";
  FrameSink sink;  // may be empty: frames are then only kept for copies
  int call_timeout_ms = 5000;
  // The client's keepalive (kcpc::ClientOptions): a PING after this long
  // without sending, and the connection ends when one goes unanswered this
  // long. Short, for a loopback core: a paused or stopped core still
  // answers PING (its client thread does, not the machine), so silence
  // means the core is gone or frozen.
  int keepalive_ms = 2000;
  int keepalive_timeout_ms = 6000;
  // While connected without a frame ring (the core has not published one
  // yet, or it stopped reading as one), FB_INFO is asked again this often.
  int ring_retry_ms = 1000;
  // A SUBSCRIBE that failed (timed out, not refused) is tried again after
  // this long.
  int subscribe_retry_ms = 1000;
  // How often the session looks at the connection while nothing happens:
  // a connection that ended is noticed within this.
  int idle_check_ms = 100;
  // How much input may wait for the session thread (see "Input").
  std::size_t max_queued_input = 256;
  // Tests only: called on the session thread right after a reply that
  // carries the run state (RUN_STATE, PAUSE, RUN) and before the session
  // applies it (apply_run_state_reply), so a test can let an event overtake
  // it.
  std::function<void()> after_run_state_reply;
};

class Session {
 public:
  Session() = default;
  ~Session() { stop(); }
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;

  void start(const Options& options);
  // Closes the connection and joins the session thread. Any thread but the
  // session's own; safe to call twice.
  void stop();

  Status status() const;
  // Queues a request; returns at once.
  void post(Command command);
  // Queues input for the core; returns at once (see "Input").
  InputQueued post_input(InputOp op);
  // Runs a request and waits for it; kTimeout when the session did not get
  // to it in time (it may still run it later).
  kcpc::Result call(Command command, int timeout_ms);
  // Reads the ring's latest frame now, shows it, and copies it out: what
  // the window shows from then on. kNotPresent without a ring.
  kcpc::Status refresh_and_copy(std::vector<std::uint8_t>& rgb24,
                                std::uint64_t& seq, bool& paused,
                                int timeout_ms);
  // The frame shown last, copied; false before the first.
  bool copy_shown(std::vector<std::uint8_t>& rgb24, std::uint64_t& seq,
                  bool& paused) const;
  // Waits until the link is `link`; false on timeout or stop(). `seen`
  // (may be null) gets the status the wait ended on, taken under the same
  // lock as the check.
  bool wait_link(Link link, int timeout_ms, Status* seen = nullptr) const;

 private:
  struct Job {
    Command command = Command::kPause;
    bool refresh = false;  // refresh_and_copy(): read the ring, copy out
    bool done = false;
    kcpc::Result result;
    kcpc::Status copy_status = kcpc::Status::kNotPresent;
    std::vector<std::uint8_t> rgb24;
    std::uint64_t seq = 0;
    bool paused = false;
  };

  void run();
  // `why` says why the link went down, when it does.
  bool connect_once(std::string& why);
  void serve(std::string& why);
  // FB_INFO and the ring's mapping; true when the ring is open. `attempts`
  // bounds the waits for a ring the core is still laying out.
  bool open_ring(int attempts, std::string& why);
  // While connected without a ring: try again, at most every ring_retry_ms.
  void retry_ring();
  // Notes why the ring is not open, logged only when the reason changes.
  void ring_down(const std::string& why);
  void run_job(Job& job);
  kcpc::Result run_command(Command command);
  // Reads the ring's latest frame into shown_ and hands it to the sink;
  // `force` shows it even when it is the frame already shown. False when no
  // whole frame was read (none yet, lapped, no ring).
  bool show_latest(bool force);
  // How many EVT_STOPPED/EVT_RESUMED have arrived, and a reply's run state
  // applied only when none arrived since the request was sent: the event,
  // whichever thread gets to the mutex first, is the newer word.
  std::uint64_t run_events() const;
  void apply_run_state_reply(bool paused, std::uint64_t asked_at);
  // How a SUBSCRIBE ended.
  enum class Subscribed : std::uint8_t { kOk, kRefused, kFailed };
  Subscribed subscribe_interval(std::uint32_t interval);
  // Sends the queued input, in order (the session thread).
  void send_input();
  void finish_jobs(const kcpc::Result& why);
  void set_down(const std::string& why);
  void on_event(const kcpc::ClientEvent& event);
  bool wait_or_stop(int ms);

  Options options_;
  std::thread thread_;

  // The session thread's own.
  kcpc::Client client_;
  kcpc::FbRingReader ring_;
  FramePacing pacing_;
  ReconnectBackoff backoff_;
  std::vector<std::uint8_t> scratch_;  // a ring read, before it is checked
  std::uint32_t subscribed_interval_ = 0;
  // The interval the core last accepted or refused: asked again only when
  // the pacing wants another. A failed request leaves it, and is retried
  // after subscribe_retry_ms (next_subscribe_ns_).
  std::uint32_t asked_interval_ = 1;
  std::int64_t next_subscribe_ns_ = 0;
  std::int64_t next_ring_try_ns_ = 0;
  std::string ring_why_;  // the last ring failure logged

  mutable std::mutex mutex_;  // everything below
  mutable std::condition_variable cv_;
  bool stopping_ = false;
  Status status_;
  std::deque<std::shared_ptr<Job>> jobs_;
  std::deque<InputOp> input_;
  // A release was dropped while the link was down: KEYS_RELEASE goes first
  // once it is up again, if a key was pressed on the link before.
  bool release_on_connect_ = false;
  bool pressed_on_link_ = false;  // a KEY press was sent on this link
  // What on_event() noted for the session thread.
  bool frame_pending_ = false;
  std::uint64_t frame_number_ = 0;
  bool stop_pending_ = false;
  std::uint64_t run_events_ = 0;  // EVT_STOPPED and EVT_RESUMED seen
  // The one frame buffer the sink is handed (its address never changes once
  // sized) and whether it holds a frame.
  std::vector<std::uint8_t> shown_;
  bool have_shown_ = false;
  int shown_width_ = 0;
  int shown_height_ = 0;
};

}  // namespace remote
