#include "remote_session.h"

#include <algorithm>
#include <chrono>
#include <utility>

#include "log.h"

namespace remote {

namespace {

// How many times the session looks for a ring the core has not laid out yet
// (FbOpenFailure::kNotYet), and how long apart.
constexpr int kRingOpenAttempts = 20;
constexpr int kRingOpenRetryMs = 50;
// The event classes the session asks for: the run state, the frames, and the
// changes of the breakpoint lists and the symbol table the DevTools copy
// (beads-3sp.7).
constexpr std::uint32_t kSessionEventClasses =
    kcpc::kEventClassRun | kcpc::kEventClassFrame | kcpc::kEventClassDebug;
// How many ring reads a refresh makes before it gives up on a whole frame.
constexpr int kRefreshAttempts = 4;

std::int64_t now_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

kcpc::Result not_connected() {
  kcpc::Result r;
  r.outcome = kcpc::Outcome::kClosed;
  r.status = kcpc::Status::kOk;
  r.message = "not connected to the core";
  return r;
}

const char* command_name(Command command) {
  switch (command) {
    case Command::kPause:
      return "PAUSE";
    case Command::kRun:
      return "RUN";
    case Command::kTogglePause:
      return "PAUSE/RUN";
    case Command::kTakeControl:
      return "CONTROL";
    case Command::kKeysRelease:
      return "KEYS_RELEASE";
  }
  return "?";
}

// Why the core ended the connection, from the status of its ERROR.
std::string ended_why(kcpc::Status status, const std::string& reason) {
  switch (status) {
    case kcpc::Status::kOk:
      return "the connection to the core ended: " + reason;
    case kcpc::Status::kShuttingDown:
      return "the core shut down";
    case kcpc::Status::kTooManyClients:
      return "the core has as many clients as it takes";
    case kcpc::Status::kIdleTimeout:
      return "the core dropped this frontend as silent";
    default:
      return "the core ended the connection (status " +
             std::to_string(static_cast<int>(status)) + ")";
  }
}

}  // namespace

const char* link_name(Link link) {
  switch (link) {
    case Link::kConnecting:
      return "connecting";
    case Link::kConnected:
      return "connected";
    case Link::kDisconnected:
      return "disconnected";
  }
  return "?";
}

std::string link_down_text(const Status& status) {
  std::string const port = std::to_string(status.port);
  if (status.failures == 0) {
    return status.ever_connected
               ? "Disconnected from the core on port " + port + ": retrying"
               : "Connecting to the core on port " + port + "...";
  }
  std::string const tries = " (" + std::to_string(status.failures) + ")";
  if (status.ever_connected) {
    return "Disconnected from the core on port " + port + ": retrying" + tries;
  }
  return "No core answers on port " + port + ": retrying" + tries +
         "\nStart konCePCja first and give --connect the port of its log line "
         "\"KCPC: listening on port\"";
}

void Session::start(const Options& options) {
  stop();
  options_ = options;
  {
    std::scoped_lock const lock(mutex_);
    stopping_ = false;
    status_ = Status();
    status_.port = options.port;
    frame_pending_ = false;
    stop_pending_ = false;
    show_pending_ = false;
    wanted_interval_ = 1;
  }
  pump_thread_ = std::thread(&Session::pump, this);
  thread_ = std::thread(&Session::run, this);
}

void Session::stop() {
  {
    std::scoped_lock const lock(mutex_);
    stopping_ = true;
  }
  cv_.notify_all();
  pump_cv_.notify_all();
  // Ends whatever request the session thread is waiting on: close() is safe
  // beside it (kcpc_client.h, "Threads").
  client_.close();
  if (thread_.joinable()) thread_.join();
  client_.close();
  // The pump after the session thread: nothing wakes it any more. A frame
  // it is handing to the sink finishes first; the ring goes after it.
  if (pump_thread_.joinable()) pump_thread_.join();
  close_ring();
}

Status Session::status() const {
  std::scoped_lock const lock(mutex_);
  Status s = status_;
  // The client folds every change of control in as it arrives (HELLO,
  // RUN_STATE, EVT_CONTROL_CHANGED), atomically.
  s.controller = s.link == Link::kConnected ? client_.controller() : 0;
  return s;
}

void Session::post(Command command) {
  auto job = std::make_shared<Job>();
  job->command = command;
  {
    std::scoped_lock const lock(mutex_);
    if (stopping_ || status_.link != Link::kConnected) return;
    jobs_.push_back(std::move(job));
  }
  cv_.notify_all();
}

namespace {

std::uint8_t line_bit(const kcpc::KeyRequest& k) {
  return static_cast<std::uint8_t>(1U << (k.bit & 7U));
}

bool valid_line(const kcpc::KeyRequest& k) {
  return k.row < kcpc::kKeyRows && k.bit < 8;
}

// What `op` does to a shadow; false for a KEY that changes nothing there.
bool apply_to_shadow(kcpc::KeyMatrix& shadow, const InputOp& op) {
  switch (op.kind) {
    case InputOp::Kind::kKey: {
      if (!valid_line(op.key)) return true;  // the core refuses it
      std::uint8_t& row = shadow[op.key.row];
      std::uint8_t const bit = line_bit(op.key);
      bool const down = (row & bit) != 0;
      if ((op.key.down != 0) == down) return false;
      row =
          static_cast<std::uint8_t>(op.key.down != 0 ? row | bit : row & ~bit);
      return true;
    }
    case InputOp::Kind::kReleaseAll:
    case InputOp::Kind::kReleaseOwn:
      shadow.fill(0);
      return true;
    case InputOp::Kind::kText:
      return true;
  }
  return true;
}

}  // namespace

const char* drop_reason_name(DropReason why) {
  switch (why) {
    case DropReason::kNone:
      return "none";
    case DropReason::kObserver:
      return "observer";
    case DropReason::kNotConnected:
      return "not-connected";
    case DropReason::kQueueFull:
      return "queue-full";
    case DropReason::kRefused:
      return "refused";
    case DropReason::kTimeout:
      return "timeout";
    case DropReason::kSkippedText:
      return "skipped-text";
  }
  return "?";
}

InputQueued Session::post_input(InputOp op) {
  std::vector<InputOp> event;
  event.push_back(std::move(op));
  return post_input(std::move(event));
}

InputQueued Session::post_input(std::vector<InputOp> event) {
  {
    std::scoped_lock const lock(mutex_);
    if (stopping_ || status_.link != Link::kConnected) {
      // The core let go of this client's keys when its connection ended.
      status_.input_dropped += event.size();
      status_.last_drop = DropReason::kNotConnected;
      sent_shadow_.fill(0);
      shadow_.fill(0);
      return InputQueued::kNotConnected;
    }
    if (!client_.is_controller()) {
      status_.input_dropped += event.size();
      status_.last_drop = DropReason::kObserver;
      sent_shadow_.fill(0);
      shadow_.fill(0);
      return InputQueued::kObserver;
    }
    // What the event changes; a line already as asked is not sent again.
    kcpc::KeyMatrix shadow = shadow_;
    std::vector<InputOp> send;
    bool release = false;
    for (InputOp& op : event) {
      if (op.kind == InputOp::Kind::kReleaseOwn) {
        // KEY ups for exactly the lines held: the keys first, SHIFT and
        // CONTROL (row 2, bits 5 and 7) last, so no scan sees a key without
        // the modifiers it was pressed with.
        auto const up = [&](std::uint8_t row, std::uint8_t bit) {
          if ((shadow[row] & (1U << bit)) == 0) return;
          InputOp line;
          line.key.row = row;
          line.key.bit = bit;
          line.key.down = 0;
          send.push_back(line);
          release = true;
        };
        auto const modifier = [](std::uint8_t row, std::uint8_t bit) {
          return row == 2 && (bit == 5 || bit == 7);
        };
        for (std::uint8_t row = 0; row < kcpc::kKeyRows; ++row) {
          for (std::uint8_t bit = 0; bit < 8; ++bit) {
            if (!modifier(row, bit)) up(row, bit);
          }
        }
        up(2, 5);
        up(2, 7);
        shadow.fill(0);
        continue;
      }
      if (!apply_to_shadow(shadow, op)) continue;
      release = release || op.is_release();
      send.push_back(std::move(op));
    }
    if (send.empty()) return InputQueued::kQueued;
    if (input_.size() + send.size() > options_.max_queued_input) {
      status_.input_dropped += send.size();
      status_.last_drop = DropReason::kQueueFull;
      // What is queued still goes; then every key is let go, so a release
      // dropped here leaves nothing held. One such KEYS_RELEASE is enough.
      if (release && (input_.empty() ||
                      input_.back().kind != InputOp::Kind::kReleaseAll)) {
        InputOp all;
        all.kind = InputOp::Kind::kReleaseAll;
        input_.push_back(std::move(all));
        rebuild_shadow_locked();
      }
      return InputQueued::kFull;
    }
    for (InputOp& op : send) input_.push_back(std::move(op));
    shadow_ = shadow;
  }
  cv_.notify_all();
  return InputQueued::kQueued;
}

kcpc::KeyMatrix Session::held_lines() const {
  std::scoped_lock const lock(mutex_);
  return shadow_;
}

void Session::note_dropped(std::uint64_t count, DropReason why) {
  std::scoped_lock const lock(mutex_);
  status_.input_dropped += count;
  status_.last_drop = why;
}

void Session::rebuild_shadow_locked() {
  shadow_ = sent_shadow_;
  for (const InputOp& op : input_) apply_to_shadow(shadow_, op);
}

kcpc::Result Session::call(Command command, int timeout_ms) {
  auto job = std::make_shared<Job>();
  job->command = command;
  std::unique_lock lock(mutex_);
  if (stopping_ || status_.link != Link::kConnected) return not_connected();
  jobs_.push_back(job);
  cv_.notify_all();
  if (!cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                    [&job] { return job->done; })) {
    kcpc::Result r;
    r.outcome = kcpc::Outcome::kTimeout;
    r.message = std::string(command_name(command)) + " is still waiting";
    return r;
  }
  return job->result;
}

kcpc::Status Session::refresh_and_copy(std::vector<std::uint8_t>& rgb24,
                                       std::uint64_t& seq, bool& paused,
                                       int timeout_ms) {
  auto job = std::make_shared<Job>();
  job->refresh = true;
  std::unique_lock lock(mutex_);
  if (stopping_ || status_.link != Link::kConnected) {
    return kcpc::Status::kNotPresent;
  }
  jobs_.push_back(job);
  cv_.notify_all();
  if (!cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                    [&job] { return job->done; })) {
    return kcpc::Status::kBusy;
  }
  if (job->copy_status == kcpc::Status::kOk) {
    rgb24 = std::move(job->rgb24);
    seq = job->seq;
    paused = job->paused;
  }
  return job->copy_status;
}

bool Session::copy_shown(std::vector<std::uint8_t>& rgb24, std::uint64_t& seq,
                         bool& paused) const {
  std::scoped_lock const lock(mutex_);
  if (!have_shown_) return false;
  rgb24 = shown_;
  seq = status_.seq;
  paused = status_.paused;
  return true;
}

void Session::wake() {
  {
    std::scoped_lock const lock(mutex_);
    wake_pending_ = true;
  }
  cv_.notify_all();
}

bool Session::wait_link(Link link, int timeout_ms, Status* seen) const {
  std::unique_lock lock(mutex_);
  bool const reached =
      cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                   [&] { return stopping_ || status_.link == link; }) &&
      !stopping_;
  if (seen != nullptr) {
    // The status the wait ended on, taken under the same lock: read later,
    // the link may have moved on (a retry already connecting).
    *seen = status_;
    seen->controller =
        seen->link == Link::kConnected ? client_.controller() : 0;
  }
  return reached;
}

std::uint64_t Session::run_events() const {
  std::scoped_lock const lock(mutex_);
  return run_events_;
}

void Session::apply_run_state_reply(bool paused, std::uint64_t asked_at) {
  if (options_.after_run_state_reply) options_.after_run_state_reply();
  std::scoped_lock const lock(mutex_);
  // A run-state event that arrived after the request was sent is newer than
  // the reply: the reply's word would undo it.
  if (run_events_ == asked_at) status_.paused = paused;
}

bool Session::wait_or_stop(int ms) {
  std::unique_lock lock(mutex_);
  return !cv_.wait_for(lock, std::chrono::milliseconds(ms),
                       [this] { return stopping_.load(); });
}

void Session::run() {
  while (true) {
    {
      std::scoped_lock const lock(mutex_);
      if (stopping_) break;
      status_.link = Link::kConnecting;
    }
    cv_.notify_all();
    std::string why;
    if (connect_once(why)) {
      backoff_.connected();
      serve(why);
    }
    client_.close();
    int const delay = backoff_.failed();
    set_down(why);
    if (!wait_or_stop(delay)) break;
  }
  kcpc::Result stopped = not_connected();
  stopped.message = "the frontend is closing";
  finish_jobs(stopped);
}

bool Session::connect_once(std::string& why) {
  kcpc::ClientOptions o;
  o.name = options_.client_name;
  // Asked for, not forced: when another client holds control this one is
  // an observer, and the user may take control (decision D-H).
  o.role = kcpc::Role::kController;
  o.call_timeout_ms = options_.call_timeout_ms;
  o.keepalive_ms = options_.keepalive_ms;
  o.keepalive_timeout_ms = options_.keepalive_timeout_ms;
  o.on_event = [this](const kcpc::ClientEvent& e) { on_event(e); };
  kcpc::Result r;
  if (!client_.connect(options_.port, o, r, &stopping_)) {
    why = r.message.empty() ? "cannot connect" : r.message;
    return false;
  }
  subscribed_interval_ = 0;
  asked_interval_ = 1;
  next_subscribe_ns_ = 0;
  kcpc::Subscription accepted;
  r = client_.subscribe({kSessionEventClasses, 1}, accepted);
  if (!r.ok()) {
    why = "SUBSCRIBE: " + r.message;
    return false;
  }
  subscribed_interval_ = 1;
  kcpc::RunState run_state;
  std::uint64_t const asked_at = run_events();
  r = client_.run_state(run_state);
  if (!r.ok()) {
    why = "RUN_STATE: " + r.message;
    return false;
  }
  apply_run_state_reply(run_state.stamp.paused, asked_at);

  // No picture from the previous process may outlive the new identity,
  // even when a paused core has no ring yet.
  clear_previous_frame();

  // The ring: a core without one (none published yet, or another transport)
  // still runs and pauses from here; retry_ring() looks again while
  // connected.
  std::string ring_why;
  bool const ring = open_ring(kRingOpenAttempts, ring_why);
  // Before the link says connected: whoever waits for that may use the
  // service at once.
  if (options_.service != nullptr) options_.service->on_connected(client_);
  std::uint32_t previous_pid = 0;
  {
    std::scoped_lock const lock(mutex_);
    previous_pid = status_.core_pid;
    status_.link = Link::kConnected;
    // The pump starts its pacing again: nothing measured on this one.
    ++connection_;
    wanted_interval_ = 1;
    status_.client_id = client_.client_id();
    // status_.ring is the ring's own (open_ring(), close_ring(), the pump):
    // set here from `ring`, it could undo a close the pump made since.
    status_.core_pid = client_.hello().pid;
    status_.server_version = client_.hello().server_version;
    status_.interval = subscribed_interval_;
    status_.failures = 0;
    status_.ever_connected = true;
    // With a ring, why is not touched: open_ring() emptied it, and what is
    // there now is the pump's, which found the ring unreadable since.
    if (!ring) {
      status_.why = ring_why;
      ring_why_.clear();  // so ring_down() logs it once per connection
    }
    // Nothing of this client's is down on the core: its last connection's
    // end let go of it (the server's release_held()).
    sent_shadow_.fill(0);
    shadow_.fill(0);
  }
  LOG_INFO("--connect: connected to the core on port "
           << options_.port << ", pid " << client_.hello().pid << ", "
           << client_.hello().server_version << ", client "
           << client_.client_id());
  std::uint32_t const pid = client_.hello().pid;
  if (previous_pid != 0 && pid != previous_pid && options_.notice) {
    options_.notice("This is another core than before: process " +
                    std::to_string(pid) + ", not " +
                    std::to_string(previous_pid));
  }
  if (!ring) ring_down(ring_why);
  next_ring_try_ns_ =
      now_ns() + (std::int64_t{options_.ring_retry_ms} * 1'000'000);
  cv_.notify_all();
  request_show();
  return true;
}

void Session::clear_previous_frame() {
  std::scoped_lock const frame_lock(frame_mutex_);
  {
    std::scoped_lock const lock(mutex_);
    if (!have_shown_ || status_.core_pid == client_.hello().pid) return;
    have_shown_ = false;
    status_.seq = 0;
    std::fill(shown_.begin(), shown_.end(), 0);
  }
  // Blank the presenter as well as invalidating copies. The sink may
  // take the presentation lock, so never call it under mutex_.
  if (options_.sink) options_.sink(shown_.data(), shown_width_, shown_height_);
}

void Session::close_ring() {
  std::scoped_lock const lock(frame_mutex_);
  ring_.close();
  std::scoped_lock const status_lock(mutex_);
  status_.ring = false;
}

void Session::request_show() {
  {
    std::scoped_lock const lock(mutex_);
    show_pending_ = true;
  }
  pump_cv_.notify_all();
}

bool Session::open_ring(int attempts, std::string& why) {
  close_ring();
  // The request without frame_mutex_: the pump never waits on the socket.
  kcpc::FbInfo fb;
  kcpc::Result const r = client_.fb_info(fb);
  if (!r.ok()) {
    why = "FB_INFO: " + r.message;
    return false;
  }
  if (fb.transport != kcpc::kFbTransportShm) {
    why = "the core publishes no frame ring (yet)";
    return false;
  }
  for (int i = 0; i < attempts; ++i) {
    {
      std::scoped_lock const lock(frame_mutex_);
      if (ring_.open(fb.shm_name, why)) {
        if (ring_.width() == 0 || ring_.height() == 0 ||
            ring_.stride() != ring_.width() * 3 ||
            ring_.frame_bytes() !=
                static_cast<std::size_t>(ring_.stride()) * ring_.height()) {
          why = "the frame ring is not packed RGB24";
          ring_.close();
          return false;
        }
        // Under the lock that owns the ring: the pump, which may close it
        // the moment this one is let go, clears it under the same lock. The
        // reason there was no picture ends in the same step (Status::ring).
        std::scoped_lock const status_lock(mutex_);
        status_.ring = true;
        status_.why.clear();
        ring_why_.clear();
        return true;
      }
      if (ring_.failure() != kcpc::FbOpenFailure::kNotYet) return false;
    }
    // Waited for without the lock.
    if (i + 1 == attempts || !wait_or_stop(kRingOpenRetryMs)) return false;
  }
  return false;
}

void Session::retry_ring() {
  {
    // status_.ring follows the ring (read under mutex_): set true only with
    // frame_mutex_ held as well, when this thread opens it; set false when
    // it closes or the pump finds it no longer reads as one.
    std::scoped_lock const lock(mutex_);
    if (status_.ring) return;
  }
  std::int64_t const now = now_ns();
  if (now < next_ring_try_ns_) return;
  next_ring_try_ns_ = now + (std::int64_t{options_.ring_retry_ms} * 1'000'000);
  std::string why;
  if (!open_ring(1, why)) {
    ring_down(why);
    return;
  }
  // status_ is not touched here: the pump may have found the ring unreadable
  // already and said why. The next turn then tries again.
  LOG_INFO("--connect: the core's frame ring is open");
  cv_.notify_all();
  request_show();
}

void Session::ring_down(const std::string& why) {
  bool changed = false;
  {
    std::scoped_lock const lock(mutex_);
    status_.ring = false;
    status_.why = why;
    changed = why != ring_why_;
    ring_why_ = why;
  }
  if (changed) LOG_WARNING("--connect: no frame from the core: " << why);
}

void Session::serve(std::string& why) {
  // How long the service said it can wait; -1: until woken. 0 at first: a
  // new connection is served at once.
  int service_wait_ms = options_.service != nullptr ? 0 : -1;
  std::int64_t retry_state_ns = 0;
  while (true) {
    std::size_t job_count = 0;
    std::uint32_t wanted = 1;
    bool resync = false;
    {
      int wait_ms = options_.idle_check_ms;
      if (service_wait_ms >= 0) wait_ms = std::min(wait_ms, service_wait_ms);
      std::unique_lock lock(mutex_);
      // Frames are the pump's: it wakes this thread (wake_pending_) when
      // its pacing wants another EVT_FRAME interval.
      cv_.wait_for(lock, std::chrono::milliseconds(wait_ms), [this] {
        // Deferred commands must not spin the loop during a busy retry.
        return stopping_ || wake_pending_ ||
               (!resync_pending_ && (!jobs_.empty() || !input_.empty()));
      });
      wake_pending_ = false;
      if (stopping_) {
        why = "the frontend is closing";
        return;
      }
      job_count = jobs_.size();
      wanted = wanted_interval_;
      if (resync_pending_ && now_ns() >= retry_state_ns)
        resync = std::exchange(resync_pending_, false);
    }
    // Refresh before sending input or toggling pause. The client folds in
    // the controller on its reader thread, in wire order. A second overrun
    // during the request stays pending for the next turn.
    if (resync) {
      kcpc::RunState state;
      const auto asked_at = run_events();
      if (client_.run_state(state).ok()) {
        apply_run_state_reply(state.stamp.paused, asked_at);
        std::scoped_lock const lock(mutex_);
        if (!client_.is_controller()) {
          sent_shadow_.fill(0);
          rebuild_shadow_locked();
        }
      } else {
        retry_state_ns =
            now_ns() + (std::int64_t{options_.idle_check_ms} * 1'000'000);
        std::scoped_lock const lock(mutex_);
        resync_pending_ = true;
      }
    }
    send_input();
    for (std::size_t i = 0; i < job_count; ++i) {
      std::shared_ptr<Job> job;
      {
        // An overrun can arrive during the refresh or any earlier command.
        // Leave the remaining jobs queued until the state is current.
        std::scoped_lock const lock(mutex_);
        if (resync_pending_) break;
        job = std::move(jobs_.front());
        jobs_.pop_front();
        // Decide a toggle at the same instant as the overrun check.
        job->paused = status_.paused;
      }
      run_job(*job);
      {
        std::scoped_lock const lock(mutex_);
        job->done = true;
      }
      cv_.notify_all();
    }
    // Asked once per change of the pacing's mind: a core that refuses (or
    // rounds) an interval is not asked again; one that failed to answer is,
    // after subscribe_retry_ms.
    if (wanted != asked_interval_ && client_.connected() &&
        now_ns() >= next_subscribe_ns_) {
      if (subscribe_interval(wanted) == Subscribed::kFailed) {
        next_subscribe_ns_ =
            now_ns() + (std::int64_t{options_.subscribe_retry_ms} * 1'000'000);
      } else {
        asked_interval_ = wanted;
      }
    }
    if (client_.connected()) retry_ring();
    if (options_.service != nullptr && client_.connected()) {
      service_wait_ms = options_.service->service(client_);
    }
    if (!client_.connected()) {
      why = ended_why(client_.close_status(), client_.close_reason());
      return;
    }
  }
}

Session::Subscribed Session::subscribe_interval(std::uint32_t interval) {
  kcpc::Subscription accepted;
  kcpc::Result const r =
      client_.subscribe({kSessionEventClasses, interval}, accepted);
  if (r.outcome == kcpc::Outcome::kReplied && !r.ok()) {
    return Subscribed::kRefused;
  }
  if (!r.ok()) return Subscribed::kFailed;
  subscribed_interval_ = accepted.frame_interval;
  std::scoped_lock const lock(mutex_);
  status_.interval = subscribed_interval_;
  return Subscribed::kOk;
}

void Session::run_job(Job& job) {
  if (!job.refresh) {
    job.result = run_command(job.command, job.paused);
    return;
  }
  bool ring = false;
  {
    std::scoped_lock const lock(mutex_);
    ring = status_.ring;
  }
  if (!ring) {
    job.copy_status = kcpc::Status::kNotPresent;
    return;
  }
  // The run state as of now, from the core: an EVT_STOPPED the core sent
  // before this request may still be on its way.
  kcpc::RunState run_state;
  std::uint64_t const asked_at = run_events();
  kcpc::Result const r = client_.run_state(run_state);
  if (!r.ok()) {
    job.copy_status = kcpc::Status::kBusy;
    return;
  }
  apply_run_state_reply(run_state.stamp.paused, asked_at);
  // The frame as of now, whole: a read the producer lapped is tried again,
  // and one that never comes whole is no copy (never the frame before it).
  bool fresh = false;
  for (int attempt = 0; attempt < kRefreshAttempts && !fresh; ++attempt) {
    fresh = show_latest(/*force=*/true);
  }
  std::scoped_lock const lock(mutex_);
  if (!fresh || !have_shown_) {
    job.copy_status = kcpc::Status::kBusy;
    return;
  }
  job.rgb24 = shown_;
  job.seq = status_.seq;
  job.paused = run_state.stamp.paused;
  job.copy_status = kcpc::Status::kOk;
}

kcpc::Result Session::run_command(Command command, bool paused) {
  kcpc::Result r;
  kcpc::Stamp stamp;
  std::uint64_t const asked_at = run_events();
  switch (command) {
    case Command::kTogglePause:
    case Command::kPause:
    case Command::kRun: {
      bool const pause = command == Command::kTogglePause
                             ? !paused
                             : command == Command::kPause;
      r = pause ? client_.pause(stamp) : client_.run(stamp);
      if (r.ok()) apply_run_state_reply(stamp.paused, asked_at);
      break;
    }
    case Command::kTakeControl: {
      kcpc::ControlReply reply;
      r = client_.acquire_control(/*force=*/true, reply);
      break;
    }
    case Command::kKeysRelease:
      // An observer holds no keys down, and is refused.
      if (client_.controller() != client_.client_id()) {
        r.outcome = kcpc::Outcome::kReplied;
        r.status = kcpc::Status::kOk;
        return r;
      }
      r = client_.keys_release();
      if (r.ok()) {
        std::scoped_lock const lock(mutex_);
        sent_shadow_.fill(0);
        rebuild_shadow_locked();
      }
      break;
  }
  std::scoped_lock const lock(mutex_);
  if (!r.ok()) {
    status_.command_error = std::string(command_name(command)) + ": " +
                            (r.message.empty() ? "refused" : r.message);
  } else {
    status_.command_error.clear();
  }
  return r;
}

void Session::pump() {
  std::uint64_t connection = 0;
  while (true) {
    bool frame = false;
    bool stopped = false;
    bool show = false;
    bool linked = false;
    std::uint64_t frame_number = 0;
    {
      std::unique_lock lock(mutex_);
      pump_cv_.wait_for(lock, std::chrono::milliseconds(options_.idle_check_ms),
                        [this] {
                          return stopping_ || frame_pending_ || stop_pending_ ||
                                 show_pending_;
                        });
      if (stopping_) return;
      ++status_.pump_looks;
      if (connection != connection_) {
        connection = connection_;
        pacing_.reset();
      }
      frame = std::exchange(frame_pending_, false);
      stopped = std::exchange(stop_pending_, false);
      show = std::exchange(show_pending_, false);
      frame_number = frame_number_;
      linked = status_.link == Link::kConnected;
    }
    if (!linked) continue;
    if (show) {
      // A new ring or connection: its latest frame, even the one shown.
      show_latest(/*force=*/true);
    } else if (stopped) {
      // The core stopped: its last frame is the one to show, whatever the
      // pacing skipped before it.
      show_latest(/*force=*/false);
    } else if (frame) {
      if (pacing_.on_frame(frame_number, now_ns())) {
        std::int64_t const t0 = now_ns();
        show_latest(/*force=*/false);
        pacing_.shown(now_ns() - t0);
      }
    } else {
      // No event for idle_check_ms: a frame the pacing skipped last, or one
      // no event announced, is shown; nothing is read when there is none.
      std::scoped_lock const lock(frame_mutex_);
      show_if_new_locked();
    }
    std::uint32_t const wanted = pacing_.interval();
    bool changed = false;
    {
      std::scoped_lock const lock(mutex_);
      if (connection == connection_ && wanted != wanted_interval_) {
        wanted_interval_ = wanted;
        wake_pending_ = true;
        changed = true;
      }
    }
    if (changed) cv_.notify_all();
  }
}

void Session::show_if_new_locked() {
  if (!ring_.is_open()) return;
  std::uint64_t const latest = ring_.latest_seq();
  {
    std::scoped_lock const lock(mutex_);
    if (latest == 0 || (have_shown_ && latest == status_.seq)) return;
  }
  show_latest_locked(/*force=*/false);
}

bool Session::show_latest(bool force) {
  std::scoped_lock const lock(frame_mutex_);
  return show_latest_locked(force);
}

bool Session::show_latest_locked(bool force) {
  if (!ring_.is_open()) return false;
  std::uint64_t seq = 0;
  kcpc::FbReadStatus const read = ring_.read_latest(scratch_, seq);
  if (read == kcpc::FbReadStatus::kBadHeader) {
    ring_.close();
    ring_down("the frame ring no longer reads as one");
    return false;
  }
  if (read != kcpc::FbReadStatus::kOk) return false;  // nothing yet, or lapped
  {
    std::scoped_lock const lock(mutex_);
    if (!force && have_shown_ && seq == status_.seq) return true;
    // Sized once: the same size keeps the same address, which the sink's
    // presenter caches its view of the frame by.
    if (shown_.size() != scratch_.size()) shown_.resize(scratch_.size());
    std::copy(scratch_.begin(), scratch_.end(), shown_.begin());
    have_shown_ = true;
    shown_width_ = static_cast<int>(ring_.width());
    shown_height_ = static_cast<int>(ring_.height());
    status_.seq = seq;
    ++status_.shown;
  }
  // shown_ is written only under frame_mutex_, held here, so the sink reads
  // it without mutex_.
  if (options_.sink) options_.sink(shown_.data(), shown_width_, shown_height_);
  return true;
}

void Session::send_input() {
  std::size_t count = 0;
  {
    std::scoped_lock const lock(mutex_);
    count = input_.size();
  }
  if (count == 0) return;
  std::uint64_t sent = 0;
  std::uint64_t dropped = 0;
  bool lost_release = false;  // a release that may not have reached the core
  bool lost_control = false;
  bool abandoned = false;  // a request went unanswered: drop the rest
  std::uint32_t cut_paste = 0;
  DropReason why = DropReason::kNone;
  std::vector<std::uint32_t> told;  // pastes the user was told were cut
  std::string notice;
  auto const paste_lost = [&](const InputOp& op, const std::string& how) {
    if (op.kind != InputOp::Kind::kText || op.paste == 0) return;
    if (std::find(told.begin(), told.end(), op.paste) != told.end()) return;
    told.push_back(op.paste);
    if (!notice.empty()) notice += "; ";
    notice += how;
  };
  for (std::size_t i = 0; i < count; ++i) {
    InputOp op;
    std::uint64_t epoch = 0;
    {
      std::scoped_lock const lock(mutex_);
      // A KEY reply can arrive behind an overrun. Leave unsent lines at
      // the front, except for a batch or paste we already have to discard.
      if (resync_pending_ && !abandoned &&
          (cut_paste == 0 || input_.front().paste != cut_paste))
        break;
      op = std::move(input_.front());
      input_.pop_front();
      epoch = control_epoch_;
    }
    bool const connected = client_.connected();
    if (abandoned || !connected || !client_.is_controller() ||
        (op.paste != 0 && op.paste == cut_paste)) {
      // Unsent: a release among it is owed only while the link is up (its
      // end lets go of everything this client holds).
      paste_lost(op,
                 "A paste was not sent: an earlier request of the "
                 "frontend's went unanswered, or control or the link "
                 "was lost");
      ++dropped;
      if (connected && op.is_release()) lost_release = true;
      if (connected && !client_.is_controller()) lost_control = true;
      if (why == DropReason::kNone) {
        if (!connected) {
          why = DropReason::kNotConnected;
        } else if (!client_.is_controller()) {
          why = DropReason::kObserver;
        } else {
          why = DropReason::kTimeout;
        }
      }
      continue;
    }
    kcpc::Result r;
    switch (op.kind) {
      case InputOp::Kind::kKey:
        r = client_.key(op.key);
        break;
      case InputOp::Kind::kReleaseAll:
      case InputOp::Kind::kReleaseOwn:  // expanded when queued; not seen here
        r = client_.keys_release();
        break;
      case InputOp::Kind::kText: {
        std::uint32_t pending = 0;
        r = client_.text(op.text, pending);
        break;
      }
    }
    if (r.ok()) {
      ++sent;
      // What the core holds of ours, unless control changed hands while
      // the request was out (the takeover let go of it).
      std::scoped_lock const lock(mutex_);
      if (epoch == control_epoch_) apply_to_shadow(sent_shadow_, op);
      continue;
    }
    ++dropped;
    if (r.outcome == kcpc::Outcome::kReplied) {
      why = DropReason::kRefused;
      if (r.status == kcpc::Status::kNotController) lost_control = true;
    } else if (r.outcome == kcpc::Outcome::kTimeout) {
      why = DropReason::kTimeout;
      abandoned = true;
      // A KEYS_RELEASE that went unanswered is not owed again: the core
      // takes it late, after the release it stood in for.
      if (op.is_release() && op.kind != InputOp::Kind::kReleaseAll) {
        lost_release = true;
      }
    } else {
      why = DropReason::kNotConnected;
    }
    if (op.kind == InputOp::Kind::kText && op.paste != 0) {
      cut_paste = op.paste;
      paste_lost(op,
                 "The paste was cut short: the core " +
                     std::string(r.outcome == kcpc::Outcome::kReplied
                                     ? "refused part of it (" + r.message + ")"
                                     : "did not answer"));
    }
  }
  {
    std::scoped_lock const lock(mutex_);
    status_.input_sent += sent;
    status_.input_dropped += dropped;
    if (why != DropReason::kNone) status_.last_drop = why;
    if (lost_control) {
      // The core let go of this client's keys when control was taken.
      sent_shadow_.fill(0);
    } else if (lost_release && client_.connected()) {
      // Before whatever was queued since: it came after the lost release.
      InputOp release;
      release.kind = InputOp::Kind::kReleaseAll;
      input_.push_front(std::move(release));
    }
    // What is held once the queue is sent: what the core took, then what
    // waits. A press dropped or unanswered is not held; one still queued
    // is, and is owed its release.
    rebuild_shadow_locked();
  }
  if (!notice.empty() && options_.notice) options_.notice(notice);
}

void Session::finish_jobs(const kcpc::Result& why) {
  std::deque<std::shared_ptr<Job>> jobs;
  {
    std::scoped_lock const lock(mutex_);
    jobs.swap(jobs_);
    for (const auto& job : jobs) {
      job->result = why;
      job->copy_status = kcpc::Status::kNotPresent;
      job->done = true;
    }
  }
  cv_.notify_all();
}

void Session::set_down(const std::string& why) {
  bool was_connected = false;
  {
    // The ring closes in the step that says why the link is down: closed
    // before it, a reader finds a connected core with no ring and no reason.
    std::scoped_lock const frame_lock(frame_mutex_);
    ring_.close();
    std::scoped_lock const lock(mutex_);
    was_connected = status_.link == Link::kConnected;
    status_.link = Link::kDisconnected;
    status_.client_id = 0;
    status_.ring = false;
    status_.failures = backoff_.failures();
    status_.command_error.clear();
    status_.why = why;
    resync_pending_ = false;
    frame_pending_ = false;
    stop_pending_ = false;
    show_pending_ = false;
    // Input that will not be sent now. Nothing is owed: the end of the
    // connection lets go of everything this client held.
    if (!input_.empty()) {
      status_.input_dropped += input_.size();
      status_.last_drop = DropReason::kNotConnected;
    }
    input_.clear();
    sent_shadow_.fill(0);
    shadow_.fill(0);
  }
  // Every connection lost is logged; failed attempts once, not every retry.
  if (was_connected || backoff_.failures() == 1) {
    LOG_INFO("--connect: disconnected from the core on port " << options_.port
                                                              << ": " << why);
  }
  kcpc::Result down = not_connected();
  down.message = why;
  finish_jobs(down);
  if (options_.service != nullptr) options_.service->on_disconnected();
}

void Session::on_event(const kcpc::ClientEvent& event) {
  // The client's reader thread: note what happened and wake the session
  // thread, nothing more (never a request: this thread delivers the reply).
  // The session's own word first (the run state), then the service's, then
  // the wake: a reader who sees a step end sees the stop that ended it, and
  // the turn the wake starts sees what the service noted.
  {
    std::scoped_lock const lock(mutex_);
    switch (event.event.opcode) {
      case kcpc::Opcode::kEvtFrame:
      case kcpc::Opcode::kEvtReset:
        frame_pending_ = true;
        frame_number_ = event.event.frame;
        break;
      case kcpc::Opcode::kEvtStopped:
        status_.paused = true;
        stop_pending_ = true;
        status_.run_events = ++run_events_;
        break;
      case kcpc::Opcode::kEvtResumed:
        status_.paused = false;
        status_.run_events = ++run_events_;
        break;
      case kcpc::Opcode::kEvtOverrun:
        // Both a stop and a transfer of control may have been lost.
        resync_pending_ = true;
        wake_pending_ = true;
        stop_pending_ = true;
        break;
      case kcpc::Opcode::kEvtControlChanged:
        // Control went elsewhere: the core let go of this client's keys.
        // The client folds the controller in itself.
        if (event.event.controller != status_.client_id) {
          sent_shadow_.fill(0);
          ++control_epoch_;
          // A press still queued is still owed its release.
          rebuild_shadow_locked();
        }
        break;
      default:
        break;
    }
  }
  if (options_.service != nullptr) {
    options_.service->on_event(event);
    std::scoped_lock const lock(mutex_);
    wake_pending_ = true;
  }
  switch (event.event.opcode) {
    case kcpc::Opcode::kEvtFrame:
    case kcpc::Opcode::kEvtReset:
    case kcpc::Opcode::kEvtStopped:
    case kcpc::Opcode::kEvtOverrun:
      pump_cv_.notify_all();
      break;
    default:
      break;
  }
  cv_.notify_all();
}

}  // namespace remote
