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
std::string ended_why(kcpc::Status status) {
  switch (status) {
    case kcpc::Status::kOk:
      return "the connection to the core ended (closed, or it stopped "
             "answering)";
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

void Session::start(const Options& options) {
  stop();
  options_ = options;
  {
    std::scoped_lock const lock(mutex_);
    stopping_ = false;
    status_ = Status();
    status_.port = options.port;
  }
  thread_ = std::thread(&Session::run, this);
}

void Session::stop() {
  {
    std::scoped_lock const lock(mutex_);
    stopping_ = true;
  }
  cv_.notify_all();
  // Ends whatever request the session thread is waiting on: close() is safe
  // beside it (kcpc_client.h, "Threads").
  client_.close();
  if (thread_.joinable()) thread_.join();
  client_.close();
  ring_.close();
}

Status Session::status() const {
  Status s;
  {
    std::scoped_lock const lock(mutex_);
    s = status_;
  }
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
                       [this] { return stopping_; });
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
    ring_.close();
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
  if (!client_.connect(options_.port, o, r)) {
    why = r.message.empty() ? "cannot connect" : r.message;
    return false;
  }
  pacing_.reset();
  subscribed_interval_ = 0;
  asked_interval_ = 1;
  next_subscribe_ns_ = 0;
  kcpc::Subscription accepted;
  r = client_.subscribe({kcpc::kEventClassRun | kcpc::kEventClassFrame, 1},
                        accepted);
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

  // The ring: a core without one (none published yet, or another transport)
  // still runs and pauses from here; retry_ring() looks again while
  // connected.
  std::string ring_why;
  bool const ring = open_ring(kRingOpenAttempts, ring_why);
  // Before the link says connected: whoever waits for that may use the
  // service at once.
  if (options_.service != nullptr) options_.service->on_connected(client_);
  {
    std::scoped_lock const lock(mutex_);
    status_.link = Link::kConnected;
    status_.client_id = client_.client_id();
    status_.ring = ring;
    status_.core_pid = client_.hello().pid;
    status_.server_version = client_.hello().server_version;
    status_.interval = subscribed_interval_;
    status_.failures = 0;
    status_.why = ring ? std::string() : ring_why;
  }
  LOG_INFO("--connect: connected to the core on port "
           << options_.port << ", pid " << client_.hello().pid << ", "
           << client_.hello().server_version << ", client "
           << client_.client_id());
  ring_why_.clear();
  if (!ring) ring_down(ring_why);
  next_ring_try_ns_ =
      now_ns() + (std::int64_t{options_.ring_retry_ms} * 1'000'000);
  cv_.notify_all();
  show_latest(/*force=*/true);
  return true;
}

bool Session::open_ring(int attempts, std::string& why) {
  ring_.close();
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
    if (ring_.open(fb.shm_name, why)) break;
    if (ring_.failure() != kcpc::FbOpenFailure::kNotYet || i + 1 == attempts ||
        !wait_or_stop(kRingOpenRetryMs)) {
      return false;
    }
  }
  if (!ring_.is_open()) return false;
  if (ring_.width() == 0 || ring_.height() == 0 ||
      ring_.stride() != ring_.width() * 3 ||
      ring_.frame_bytes() !=
          static_cast<std::size_t>(ring_.stride()) * ring_.height()) {
    why = "the frame ring is not packed RGB24";
    ring_.close();
    return false;
  }
  return true;
}

void Session::retry_ring() {
  if (ring_.is_open()) return;
  std::int64_t const now = now_ns();
  if (now < next_ring_try_ns_) return;
  next_ring_try_ns_ = now + (std::int64_t{options_.ring_retry_ms} * 1'000'000);
  std::string why;
  if (!open_ring(1, why)) {
    ring_down(why);
    return;
  }
  LOG_INFO("--connect: the core's frame ring is open");
  ring_why_.clear();
  {
    std::scoped_lock const lock(mutex_);
    status_.ring = true;
    status_.why.clear();
  }
  cv_.notify_all();
  show_latest(/*force=*/true);
}

void Session::ring_down(const std::string& why) {
  {
    std::scoped_lock const lock(mutex_);
    status_.ring = false;
    status_.why = why;
  }
  if (why != ring_why_) {
    LOG_WARNING("--connect: no frame from the core: " << why);
    ring_why_ = why;
  }
}

void Session::serve(std::string& why) {
  // How long the service said it can wait; -1: until woken. 0 at first: a
  // new connection is served at once.
  int service_wait_ms = options_.service != nullptr ? 0 : -1;
  while (true) {
    std::deque<std::shared_ptr<Job>> jobs;
    bool frame = false;
    bool stopped = false;
    std::uint64_t frame_number = 0;
    {
      int wait_ms = options_.idle_check_ms;
      if (service_wait_ms >= 0) wait_ms = std::min(wait_ms, service_wait_ms);
      std::unique_lock lock(mutex_);
      cv_.wait_for(lock, std::chrono::milliseconds(wait_ms), [this] {
        return stopping_ || !jobs_.empty() || frame_pending_ || stop_pending_ ||
               wake_pending_;
      });
      wake_pending_ = false;
      if (stopping_) {
        why = "the frontend is closing";
        return;
      }
      jobs.swap(jobs_);
      frame = std::exchange(frame_pending_, false);
      stopped = std::exchange(stop_pending_, false);
      frame_number = frame_number_;
    }
    for (const auto& job : jobs) {
      run_job(*job);
      {
        std::scoped_lock const lock(mutex_);
        job->done = true;
      }
      cv_.notify_all();
    }
    if (stopped) {
      // The core stopped: its last frame is the one to show, whatever the
      // pacing skipped before it.
      show_latest(/*force=*/false);
    } else if (frame && pacing_.on_frame(frame_number, now_ns())) {
      std::int64_t const t0 = now_ns();
      show_latest(/*force=*/false);
      pacing_.shown(now_ns() - t0);
    }
    // Asked once per change of the pacing's mind: a core that refuses (or
    // rounds) an interval is not asked again; one that failed to answer is,
    // after subscribe_retry_ms.
    std::uint32_t const wanted = pacing_.interval();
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
      why = ended_why(client_.close_status());
      return;
    }
  }
}

Session::Subscribed Session::subscribe_interval(std::uint32_t interval) {
  kcpc::Subscription accepted;
  kcpc::Result const r = client_.subscribe(
      {kcpc::kEventClassRun | kcpc::kEventClassFrame, interval}, accepted);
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
    job.result = run_command(job.command);
    return;
  }
  if (!ring_.is_open()) {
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

kcpc::Result Session::run_command(Command command) {
  kcpc::Result r;
  kcpc::Stamp stamp;
  bool paused = false;
  {
    std::scoped_lock const lock(mutex_);
    paused = status_.paused;
  }
  std::uint64_t const asked_at = run_events();
  switch (command) {
    case Command::kTogglePause:
      return run_command(paused ? Command::kRun : Command::kPause);
    case Command::kPause:
      r = client_.pause(stamp);
      if (r.ok()) apply_run_state_reply(stamp.paused, asked_at);
      break;
    case Command::kRun:
      r = client_.run(stamp);
      if (r.ok()) apply_run_state_reply(stamp.paused, asked_at);
      break;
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
      break;
  }
  std::scoped_lock const lock(mutex_);
  if (!r.ok()) {
    status_.why = std::string(command_name(command)) + ": " +
                  (r.message.empty() ? "refused" : r.message);
  } else if (status_.ring) {
    status_.why.clear();  // a refusal that is over (without a ring, why that)
  }
  return r;
}

bool Session::show_latest(bool force) {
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
  // shown_ is written only on this thread, so the sink reads it unlocked.
  if (options_.sink) options_.sink(shown_.data(), shown_width_, shown_height_);
  return true;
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
    std::scoped_lock const lock(mutex_);
    was_connected = status_.link == Link::kConnected;
    status_.link = Link::kDisconnected;
    status_.client_id = 0;
    status_.ring = false;
    status_.failures = backoff_.failures();
    status_.why = why;
    frame_pending_ = false;
    stop_pending_ = false;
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
        // Events were lost: show the latest frame whatever came of them.
        stop_pending_ = true;
        break;
      default:
        break;  // EVT_CONTROL_CHANGED: the client folds it in; wake waiters
    }
  }
  if (options_.service != nullptr) {
    options_.service->on_event(event);
    std::scoped_lock const lock(mutex_);
    wake_pending_ = true;
  }
  cv_.notify_all();
}

}  // namespace remote
