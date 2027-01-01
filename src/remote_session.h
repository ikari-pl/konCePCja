#pragma once

// A --connect frontend's link to a remote core (beads-3sp.3): one KCPC
// connection (kcpc::Client), the core's frame ring (kcpc::FbRingReader), the
// session thread that owns the connection and the frame pump that shows the
// frames.
//
// Threads.
//   - The session thread connects, subscribes, opens the ring (FB_INFO is a
//     request) and runs every request; it is the only thread that calls the
//     client.
//   - The frame pump reads the ring and hands frames to the FrameSink. It
//     never calls the client and never waits for the session thread, so a
//     request that takes long (a slow reply, a step, a call that times out)
//     never holds up the picture (beads-o24c). It wakes on EVT_FRAME,
//     EVT_STOPPED, EVT_OVERRUN and on a new ring, and on its own every
//     idle_check_ms to show a frame no event announced.
//   - The client's reader thread runs on_event(), which only notes what
//     happened (under mutex_) and wakes the pump or the session thread: it
//     never waits for a reply.
// The ring reader belongs to whichever thread holds frame_mutex_: the pump
// reading a frame, or the session thread opening or closing the ring (never
// across a request). Every other thread (the render thread, the text IPC)
// talks to the session through what is below:
//   - status() and copy_shown() copy state under mutex_, never block on the
//     socket, and are safe on the render thread;
//   - post() queues a request and returns at once (render thread: the
//     topbar's Pause, Take control);
//   - call(), refresh_and_copy() and wait_link() wait for the session
//     thread, bounded by their timeout. Never on the render thread.
//
// Frames. The pump copies the ring's latest frame into ONE buffer of its
// own, whose address never changes, and hands that buffer to the FrameSink
// (the presenter caches its view of the frame by address, beads-3sp.2). The
// sink runs on the pump, or on the session thread for refresh_and_copy()
// and to blank the picture when connecting to a different process,
// never on both at once: it runs with frame_mutex_ held. So a slow sink (the
// window rebuilt for fullscreen) holds up what needs that lock on the
// session thread too: opening or closing the ring (a reconnect, a ring
// retry) and `remote refresh`; keys, pause and the other requests do not
// take it. Pacing is remote::FramePacing
// (decision D-B), judged on the pump: the time a frame takes to show is the
// pump's alone, so requests never make the frontend look behind. The
// EVT_FRAME interval it asks for is subscribed by the session thread.
//
// Losing the core. The session never gives up: when the connection fails or
// ends it says so (link kDisconnected, with why) and tries the same port
// again, remote::ReconnectBackoff apart (decision D-G).
//
// Control. HELLO asks for control without force (decision D-H): when another
// client holds it the session is an observer, and kTakeControl forces it.
//
// Input (beads-3sp.4). post_input() queues one input event (the KEY lines of
// one key, a KEYS_RELEASE, the TEXT of one paste) from any thread without
// waiting; the session thread sends events in the order they were queued.
//   - The lines of one event are queued all or none, so a key never goes
//     without the modifier lines that come with it.
//   - A shadow of the lines this frontend holds down (the ten rows) drops a
//     KEY that would change nothing: a held gamepad stick repeats its press
//     on every axis event. The shadow is cleared by KEYS_RELEASE, by the
//     loss of control and when the link goes down.
//   - The queue is bounded (Options::max_queued_input). What is not sent is
//     dropped, never sent late out of order, and Status says why
//     (last_drop):
//       - as an observer: the caller is told (kObserver), so the UI can say
//         why; an observer holds no keys on the core, so nothing is owed;
//       - while the link is down (kNotConnected): nothing is owed either,
//         the core let go of this client's keys when its connection ended;
//       - when the queue is full (kFull): when the event held a release, a
//         KEYS_RELEASE is queued after what is waiting (one, past the
//         bound), so no key stays down on the core;
//       - a release the core did not answer (timeout) is followed by a
//         KEYS_RELEASE before anything queued since, and the rest of that
//         batch is dropped instead of timing out request by request; a
//         paste chunk refused or unanswered drops the rest of that paste,
//         and Options::notice says so.
//
// SDL-free and emulator-free: test_runner runs it against kcpc::Server.

#include <array>
#include <atomic>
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

// Why input was not sent (see "Input").
enum class DropReason : std::uint8_t {
  kNone,
  kObserver,      // another client holds control
  kNotConnected,  // no link to the core
  kQueueFull,     // the queue was full
  kRefused,       // the core answered with a refusal
  kTimeout,       // the core did not answer in time
  kSkippedText,   // text the protocol cannot carry (remote_input.h)
};

const char* drop_reason_name(DropReason why);

struct Status {
  Link link = Link::kConnecting;
  int port = 0;
  std::uint32_t client_id = 0;   // this connection's, 0 while not connected
  std::uint32_t controller = 0;  // who holds control, 0 = nobody
  bool paused = false;           // the core's announced run state
  // The core's frame ring is mapped. Session side: read under mutex_, never
  // under frame_mutex_ alone. Set true only with frame_mutex_ and mutex_
  // both held, in the scope that opened the ring; set false under mutex_,
  // with frame_mutex_ too wherever the ring could still be open (a close,
  // the pump finding it unreadable). So it never says open after a close.
  // It changes in the same hold of mutex_ as `why`: a copy never has a ring
  // beside the reason there was none, nor a connected core with neither.
  bool ring = false;
  std::uint32_t core_pid = 0;
  std::string server_version;
  std::uint64_t shown = 0;  // frames handed to the sink, all connections
  // Times the frame pump woke and looked, all time: an event or its own
  // look every idle_check_ms. It moves while the pump lives, paused core
  // or not; `shown` does not tell a dead pump from a paused core.
  std::uint64_t pump_looks = 0;
  std::uint64_t seq = 0;         // the ring sequence number of the shown frame
  std::uint32_t interval = 0;    // the EVT_FRAME interval subscribed with
  int failures = 0;              // attempts failed since the last connection
  bool ever_connected = false;   // a core answered on this port before
  std::uint64_t run_events = 0;  // EVT_STOPPED/EVT_RESUMED seen, all time
  std::uint64_t input_sent = 0;  // input requests the core took, all time
  std::uint64_t input_dropped = 0;  // input not sent (see "Input"), all time
  DropReason last_drop = DropReason::kNone;  // why input was last dropped
  // Link or frame-ring failure. A command can fail independently of it.
  std::string why;
  std::string command_error;  // cleared by a successful command or disconnect

  bool is_controller() const {
    return link == Link::kConnected && client_id != 0 &&
           controller == client_id;
  }
};

// What to tell the user while the link is down.
std::string link_down_text(const Status& status);

// Requests the session runs on its own thread.
enum class Command : std::uint8_t {
  kPause,
  kRun,
  kTogglePause,  // pause when running, run when paused
  kTakeControl,  // CONTROL acquire with force
  kKeysRelease,  // KEYS_RELEASE: every key of the core's matrix
};

// One piece of input for the core (see "Input" above).
struct InputOp {
  enum class Kind : std::uint8_t {
    kKey,         // KEY: one matrix line
    kReleaseAll,  // KEYS_RELEASE: every key of the core's matrix
    kReleaseOwn,  // KEY ups for exactly the lines this frontend holds
    kText,        // TEXT, in its own ~KEY~ syntax
  };
  Kind kind = Kind::kKey;
  kcpc::KeyRequest key;     // kKey
  std::string text;         // kText
  std::uint32_t paste = 0;  // kText: the paste it is part of (0: none)

  bool is_release() const {
    return kind == Kind::kReleaseAll || kind == Kind::kReleaseOwn ||
           (kind == Kind::kKey && key.down == 0);
  }
};

// How post_input() took it.
enum class InputQueued : std::uint8_t {
  kQueued,
  kObserver,      // another client holds control: dropped
  kNotConnected,  // no link to the core: dropped
  kFull,          // the queue is full: dropped
};

// Work of another part of the frontend that needs the connection: the
// DevTools data cache (debug_target_remote.h, beads-3sp.6). The session
// calls it; it never calls the client from another thread, so the session
// thread stays the only one that does (one connection, beads-o24c).
class SessionService {
 public:
  SessionService() = default;
  virtual ~SessionService() = default;
  SessionService(const SessionService&) = delete;
  SessionService& operator=(const SessionService&) = delete;
  SessionService(SessionService&&) = delete;
  SessionService& operator=(SessionService&&) = delete;

  // Session thread: a new connection is up (HELLO, subscribed, run state
  // read), or the one there was is gone. What the last one said is stale.
  virtual void on_connected(kcpc::Client& client) = 0;
  virtual void on_disconnected() = 0;
  // The client's reader thread: an event arrived. Note it and return: no
  // request from here (this thread delivers the replies), no wait.
  virtual void on_event(const kcpc::ClientEvent& event) = 0;
  // Session thread, every turn of its loop while connected, after the
  // queued commands and the frame: do what is due. Returns how many
  // milliseconds until something is due again, or -1 for nothing until an
  // event or Session::wake().
  virtual int service(kcpc::Client& client) = 0;
};

// Called with the shown frame (RGB24, width x height, stride width * 3),
// always the same buffer: on the frame pump, or on the session thread for
// refresh_and_copy(), one at a time (see "Frames").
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
  // a connection that ended is noticed within this. The pump looks at the
  // ring this often too, for a frame no event announced.
  int idle_check_ms = 100;
  // Runs beside the session's own work on its thread (may be null). Not
  // owned: it must outlive the session thread (stop() first).
  SessionService* service = nullptr;
  // How much input may wait for the session thread (see "Input").
  std::size_t max_queued_input = 256;
  // Told, on the session thread, when input already queued is given up (a
  // paste cut short), and when a reconnect found another core on the port.
  // May be empty.
  std::function<void(const std::string&)> notice;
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
  // Closes the connection and joins the session thread, then the pump. Any
  // thread but those two (not from the sink); safe to call twice.
  void stop();

  Status status() const;
  // Queues a request; returns at once.
  void post(Command command);
  // Queues one input event for the core, all of it or none; returns at once
  // (see "Input"). An event the shadow makes empty is kQueued.
  InputQueued post_input(std::vector<InputOp> event);
  InputQueued post_input(InputOp op);
  // The lines this frontend holds down on the core once the queue is sent
  // (set bit = down), for diagnostics and tests.
  kcpc::KeyMatrix held_lines() const;
  // Counts input the caller could not even turn into a request.
  void note_dropped(std::uint64_t count, DropReason why);
  // Runs a request and waits for it; kTimeout when the session did not get
  // to it in time (it may still run it later).
  kcpc::Result call(Command command, int timeout_ms);
  // Reads the ring's latest frame now, shows it, and copies it out: what
  // the window shows from then on. kNotPresent without a ring.
  kcpc::Status refresh_and_copy(std::vector<std::uint8_t>& rgb24,
                                std::uint64_t& seq, bool& paused,
                                int timeout_ms);
  // The frame shown last, copied. False until this core has shown one.
  bool copy_shown(std::vector<std::uint8_t>& rgb24, std::uint64_t& seq,
                  bool& paused) const;
  // Wakes the session thread for its service (a window asked for data the
  // cache does not have). Any thread; returns at once.
  void wake();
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
  // The frame pump's thread (see "Threads").
  void pump();
  // Asks the pump to show the ring's latest frame, even the one shown.
  void request_show();
  void close_ring();
  void clear_previous_frame();
  // `why` says why the link went down, when it does.
  bool connect_once(std::string& why);
  void serve(std::string& why);
  // FB_INFO and the ring's mapping; true when the ring opened, and status_
  // has said so, with an empty `why`. The caller writes neither then: the
  // pump may have closed the ring and said why since. `attempts` bounds the
  // waits for a ring the core is still laying out.
  bool open_ring(int attempts, std::string& why);
  // While connected without a ring: try again, at most every ring_retry_ms.
  void retry_ring();
  // Notes why the ring is not open, logged only when the reason changes.
  void ring_down(const std::string& why);
  void run_job(Job& job);
  kcpc::Result run_command(Command command, bool paused);
  // Reads the ring's latest frame into shown_ and hands it to the sink;
  // `force` shows it even when it is the frame already shown. False when no
  // whole frame was read (none yet, lapped, no ring). Takes frame_mutex_.
  bool show_latest(bool force);
  // The pump's timer: shows the ring's latest frame when it is not the one
  // shown, without reading a frame that is (frame_mutex_ held).
  void show_if_new_locked();
  bool show_latest_locked(bool force);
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
  // The shadow as the queue leaves it: what the core took, then the queue
  // replayed over it (mutex_ held).
  void rebuild_shadow_locked();
  void finish_jobs(const kcpc::Result& why);
  // Closes the ring and says that the link is down, and why, in one step.
  void set_down(const std::string& why);
  void on_event(const kcpc::ClientEvent& event);
  bool wait_or_stop(int ms);

  Options options_;
  std::thread thread_;
  std::thread pump_thread_;

  // The session thread's own.
  kcpc::Client client_;
  ReconnectBackoff backoff_;
  std::uint32_t subscribed_interval_ = 0;
  // The interval the core last accepted or refused: asked again only when
  // the pacing wants another. A failed request leaves it, and is retried
  // after subscribe_retry_ms (next_subscribe_ns_).
  std::uint32_t asked_interval_ = 1;
  std::int64_t next_subscribe_ns_ = 0;
  std::int64_t next_ring_try_ns_ = 0;

  // The pump's own.
  FramePacing pacing_;

  // The ring and the frame being read: the pump's, or the session thread's
  // while it opens or closes the ring. Never taken under mutex_.
  std::mutex frame_mutex_;
  kcpc::FbRingReader ring_;
  std::vector<std::uint8_t> scratch_;  // a ring read, before it is checked

  mutable std::mutex mutex_;            // everything below
  mutable std::condition_variable cv_;  // the session thread and waiters
  std::condition_variable pump_cv_;     // the pump
  std::string ring_why_;                // the last ring failure logged
  // Also read during socket setup, outside mutex_.
  std::atomic<bool> stopping_{false};
  Status status_;
  std::deque<std::shared_ptr<Job>> jobs_;
  std::deque<InputOp> input_;
  // The lines this frontend holds down on the core once the queue is sent:
  // one bit per line, rows 0 to 9 (see "Input").
  kcpc::KeyMatrix shadow_{};
  // What the core took of this client's lines: KEYs it answered OK, since
  // the last KEYS_RELEASE, loss of control or connection. shadow_ is this
  // plus the queue.
  kcpc::KeyMatrix sent_shadow_{};
  // Bumped when control goes elsewhere: a KEY answered after it is not
  // held (the takeover let go of it).
  std::uint64_t control_epoch_ = 0;
  // What on_event() noted for the pump.
  bool frame_pending_ = false;
  std::uint64_t frame_number_ = 0;
  bool stop_pending_ = false;
  bool show_pending_ = false;  // request_show(): a new ring or connection
  // Bumped for every connection: the pump starts its pacing again.
  std::uint64_t connection_ = 0;
  // The EVT_FRAME interval the pump's pacing wants: written by the pump,
  // read by the session thread, which subscribes with it.
  std::uint32_t wanted_interval_ = 1;
  // What on_event() and the pump noted for the session thread.
  bool resync_pending_ = false;   // RUN_STATE after lost events
  bool wake_pending_ = false;     // wake(): the service has work
  std::uint64_t run_events_ = 0;  // EVT_STOPPED and EVT_RESUMED seen
  // The one frame buffer the sink is handed (its address never changes once
  // sized) and whether it holds a frame. Written with frame_mutex_ and
  // mutex_ both held, so the sink (frame_mutex_) and copy_shown() (mutex_)
  // each read it under one.
  std::vector<std::uint8_t> shown_;
  bool have_shown_ = false;
  int shown_width_ = 0;
  int shown_height_ = 0;
};

}  // namespace remote
