// konCePCja — a --connect frontend's session (beads-3sp.3) against the real
// kcpc::Server with the fake machine of kcpc_fake_machine.h, and a frame ring
// of the test's own: the connection, control (decision D-H), pause and run,
// the frames handed to the window, and a core that goes away (decision D-G).

#include "remote_session.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "kcpc/fb_ring.h"
#include "kcpc/kcpc_client.h"
#include "kcpc/kcpc_events.h"
#include "kcpc/kcpc_proto.h"
#include "kcpc/kcpc_server.h"
#include "kcpc_fake_machine.h"
#include "kcpc_test_wire.h"
#include "keyboard.h"
#include "net_socket.h"
#include "remote_input.h"
#include "shm_region.h"
#include "startup_manifest.h"

namespace {

using kcpc::Opcode;
using kcpc::Status;

// Away from the other KCPC tests' ranges (kcpc_server_test 47545,
// kcpc_client_test 47645, its refused ports 47800).
constexpr int kTestBasePort = 48145;
constexpr int kTestProbeCount = 40;
constexpr int kWidth = 768;
constexpr int kHeight = 272;
constexpr int kStride = kWidth * 3;
constexpr int kWaitMs = 5000;
// For a test that lets a request time out. It bounds the connect too, so it
// must be more than a busy CI machine needs to answer (400 ms was not), and
// less than kWaitMs.
constexpr int kShortCallMs = 2000;

std::vector<std::uint8_t> frame_pixels(std::uint8_t n) {
  std::vector<std::uint8_t> pixels(std::size_t{kStride} * kHeight);
  for (std::size_t i = 0; i < pixels.size(); ++i) {
    pixels[i] = static_cast<std::uint8_t>(n + (i % 7));
  }
  return pixels;
}

// A pid no other test server reports, so a server another test_runner
// starts on a port this one let go of is told apart (beads-05pe).
std::uint32_t unique_pid() {
  static std::atomic<std::uint32_t> next{std::random_device{}() | 1U};
  return next.fetch_add(2, std::memory_order_relaxed);
}

// Polls `done` every 5 ms for up to `limit`.
bool soon(const std::function<bool()>& done,
          std::chrono::seconds limit = std::chrono::seconds(5)) {
  auto const deadline = std::chrono::steady_clock::now() + limit;
  while (!done()) {
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return true;
}

// What the session handed to the window.
struct Sink {
  std::mutex mutex;
  std::vector<std::uint8_t> last;
  std::vector<const std::uint8_t*> buffers;  // the address of each frame
  int width = 0;
  int height = 0;
  // Called first, outside `mutex` (may be empty): a test holds a frame in
  // flight with it. Set before the session starts.
  std::function<void()> gate;

  remote::FrameSink fn() {
    return [this](const std::uint8_t* rgb, int w, int h) {
      if (gate) gate();
      std::scoped_lock const lock(mutex);
      last.assign(rgb, rgb + (std::size_t{3} * w * h));
      buffers.push_back(rgb);
      width = w;
      height = h;
    };
  }
  // The initial ring refresh and EVT_FRAME can both present the first
  // frame. Wait for the pixels, since a callback count can skip straight
  // from zero to two before the test thread runs (beads-8ra0).
  bool shows(std::uint8_t n) {
    auto const expected = frame_pixels(n);
    return soon([&] {
      std::scoped_lock const lock(mutex);
      return last == expected;
    });
  }

  std::size_t count() {
    std::scoped_lock const lock(mutex);
    return buffers.size();
  }
};

class RemoteSessionTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ring_base_ = "kcpc-rs-" + std::to_string(startup_manifest_self_pid());
    std::string error;
    ASSERT_TRUE(region_.create(ring_base_,
                               kcpc::fb_ring_bytes(kStride, kHeight), error))
        << error;
    ASSERT_TRUE(writer_.init(region_.data(), region_.size(), kWidth, kHeight,
                             kStride, 99));
    start_server(kTestBasePort, kTestProbeCount);
  }

  void TearDown() override {
    session_.stop();
    server_.stop();
  }

  bool start_server(int base_port, int probe_count) {
    kcpc::ServerConfig c;
    c.base_port = base_port;
    c.probe_count = probe_count;
    c.server_version = "v0.0.0-session-test";
    pid_ = unique_pid();
    c.pid = pid_;
    c.machine_info = [](kcpc::MachineInfo& info) {
      info = kcpc_fake::fake_machine();
      return Status::kOk;
    };
    // Every group, as the core has: CONTROL is a MACHINE_WRITE request.
    reads_.attach(c);
    writes_.attach(c);
    run_.attach(c, server_);
    devtools_.attach(c, server_);
    input_.attach(c);
    if (run_hook_) {
      // RUN, then the machine stops at once (a breakpoint on its first
      // instruction): the stop is posted while the reply is made, so it
      // follows the reply on the wire.
      c.run = [this](const kcpc::Cause& cause, kcpc::Stamp& stamp) {
        run_.note_run(cause);
        kcpc::Event e;
        e.opcode = Opcode::kEvtStopped;
        e.frame = 60;
        e.reason = static_cast<std::uint8_t>(kcpc::StopReason::kBreakpoint);
        server_.post(e);
        stamp = {57, false};
        return Status::kOk;
      };
    }
    std::string const ring = shm::os_name(ring_base_);
    c.fb_info = [this, ring](kcpc::FbInfo& info) {
      info.width = kWidth;
      info.height = kHeight;
      info.stride = kStride;
      if (with_ring_.load()) {
        info.transport = kcpc::kFbTransportShm;
        info.shm_name = ring;
      }
      return Status::kOk;
    };
    return server_.start(c);
  }

  void start_session(std::function<void()> after_reply = nullptr,
                     int ring_retry_ms = 1000,
                     std::size_t max_queued_input = 256,
                     int call_timeout_ms = 5000) {
    remote::Options o;
    o.ring_retry_ms = ring_retry_ms;
    o.max_queued_input = max_queued_input;
    o.call_timeout_ms = call_timeout_ms;
    o.port = server_.port();
    o.client_name = "remote_session_test";
    o.sink = sink_.fn();
    o.after_run_state_reply = std::move(after_reply);
    o.notice = [this](const std::string& why) {
      std::scoped_lock const lock(notices_mutex_);
      notices_.push_back(why);
    };
    session_.start(o);
    ASSERT_TRUE(session_.wait_link(remote::Link::kConnected, kWaitMs))
        << session_.status().why;
  }

  // A frame published in the ring and announced, as the core's runner does.
  void publish(std::uint8_t n) {
    std::vector<std::uint8_t> const pixels = frame_pixels(n);
    std::uint64_t const seq = writer_.publish(pixels.data());
    kcpc::Event e;
    e.opcode = Opcode::kEvtFrame;
    e.frame = seq;
    e.fb_seq = seq;
    server_.post(e);
  }

  std::string ring_base_;
  shm::Region region_;
  kcpc::FbRingWriter writer_;
  std::atomic<bool> with_ring_{true};
  bool run_hook_ = false;
  std::uint32_t pid_ = 0;
  kcpc::Server server_;
  kcpc_fake::FakeReads reads_;
  kcpc_fake::FakeWrites writes_;
  kcpc_fake::FakeRun run_;
  kcpc_fake::FakeDevtools devtools_;
  kcpc_fake::FakeInput input_;
  Sink sink_;
  std::mutex notices_mutex_;
  std::vector<std::string> notices_;  // Options::notice
  remote::Session session_;
};

}  // namespace

TEST_F(RemoteSessionTest, ConnectsAsControllerAndShowsTheRing) {
  start_session();
  remote::Status const st = session_.status();
  EXPECT_TRUE(st.is_controller()) << "client " << st.client_id << " controller "
                                  << st.controller << " " << st.why;
  EXPECT_TRUE(st.ring) << st.why;
  EXPECT_EQ(st.core_pid, pid_);
  EXPECT_EQ(st.interval, 1u);
  EXPECT_EQ(sink_.count(), 0u) << "an empty ring shows nothing";

  for (std::uint8_t n = 1; n <= 3; ++n) {
    publish(n);
    ASSERT_TRUE(sink_.shows(n)) << "frame " << +n;
    std::this_thread::sleep_for(std::chrono::milliseconds(25));  // > 15 ms
  }
  std::scoped_lock const lock(sink_.mutex);
  EXPECT_EQ(sink_.last, frame_pixels(3));
  EXPECT_EQ(sink_.width, kWidth);
  EXPECT_EQ(sink_.height, kHeight);
  // One buffer for every frame: the presenter caches its view by address.
  for (const std::uint8_t* b : sink_.buffers) EXPECT_EQ(b, sink_.buffers[0]);
}

TEST_F(RemoteSessionTest, RefreshShowsAndCopiesTheLatestFrame) {
  writer_.publish(frame_pixels(9).data());  // published, not announced
  start_session();
  std::vector<std::uint8_t> rgb;
  std::uint64_t seq = 0;
  bool paused = true;
  ASSERT_EQ(session_.refresh_and_copy(rgb, seq, paused, kWaitMs), Status::kOk);
  EXPECT_EQ(rgb, frame_pixels(9));
  EXPECT_EQ(seq, 1u);
  EXPECT_FALSE(paused);
  std::vector<std::uint8_t> shown;
  ASSERT_TRUE(session_.copy_shown(shown, seq, paused));
  EXPECT_EQ(shown, rgb);
}

TEST_F(RemoteSessionTest, PauseAndRunReachTheCoreAsThisClient) {
  start_session();
  std::uint32_t const me = session_.status().client_id;
  ASSERT_TRUE(session_.call(remote::Command::kPause, kWaitMs).ok());
  EXPECT_EQ(run_.pauses.load(), 1);
  EXPECT_EQ(run_.last().cause.client, me);
  EXPECT_TRUE(session_.status().paused);
  ASSERT_TRUE(session_.call(remote::Command::kTogglePause, kWaitMs).ok());
  EXPECT_EQ(run_.runs.load(), 1);
  EXPECT_FALSE(session_.status().paused);
}

TEST_F(RemoteSessionTest, AnotherControllerMakesItAnObserverUntilItTakes) {
  kcpc::Client other;
  kcpc::ClientOptions options;
  options.role = kcpc::Role::kController;
  kcpc::Result r;
  ASSERT_TRUE(other.connect(server_.port(), options, r)) << r.message;
  start_session();
  remote::Status st = session_.status();
  EXPECT_FALSE(st.is_controller());
  EXPECT_EQ(st.controller, other.client_id());

  kcpc::Result const refused = session_.call(remote::Command::kPause, kWaitMs);
  EXPECT_EQ(refused.outcome, kcpc::Outcome::kReplied);
  EXPECT_EQ(refused.status, Status::kNotController);
  EXPECT_EQ(run_.pauses.load(), 0);
  // An observer holds no keys: nothing is sent, nothing is refused.
  EXPECT_TRUE(session_.call(remote::Command::kKeysRelease, kWaitMs).ok());

  ASSERT_TRUE(session_.call(remote::Command::kTakeControl, kWaitMs).ok());
  ASSERT_TRUE(soon([&] { return session_.status().is_controller(); }));
  EXPECT_TRUE(soon([&] { return !other.is_controller(); }));
}

TEST_F(RemoteSessionTest, CommandAndPictureFailuresClearIndependently) {
  with_ring_ = false;
  start_session(nullptr, 50);
  const auto missing = session_.status().why;
  ASSERT_FALSE(missing.empty());
  run_.refuse = Status::kBusy;
  ASSERT_FALSE(session_.call(remote::Command::kPause, kWaitMs).ok());
  const auto refused = session_.status().command_error;
  ASSERT_FALSE(refused.empty());
  EXPECT_EQ(missing, session_.status().why);
  run_.refuse = Status::kOk;
  ASSERT_TRUE(session_.call(remote::Command::kPause, kWaitMs).ok());
  EXPECT_TRUE(session_.status().command_error.empty());
  EXPECT_EQ(missing, session_.status().why);

  run_.refuse = Status::kBusy;
  ASSERT_FALSE(session_.call(remote::Command::kPause, kWaitMs).ok());
  with_ring_ = true;
  ASSERT_TRUE(soon([&] { return session_.status().ring; }));
  EXPECT_TRUE(session_.status().why.empty());
  EXPECT_EQ(refused, session_.status().command_error);
  server_.stop();
  ASSERT_TRUE(soon([&] { return session_.status().command_error.empty(); }));
}

TEST_F(RemoteSessionTest, ACoreWithoutARingStillConnects) {
  with_ring_ = false;
  start_session();
  remote::Status const st = session_.status();
  EXPECT_FALSE(st.ring);
  EXPECT_FALSE(st.why.empty());
  std::vector<std::uint8_t> rgb;
  std::uint64_t seq = 0;
  bool paused = false;
  EXPECT_EQ(session_.refresh_and_copy(rgb, seq, paused, kWaitMs),
            Status::kNotPresent);
  EXPECT_TRUE(session_.call(remote::Command::kPause, kWaitMs).ok());
}

TEST_F(RemoteSessionTest, ACoreThatGoesAwayIsDisconnectedAndFoundAgain) {
  start_session();
  int const port = server_.port();
  std::uint32_t const first = pid_;
  server_.stop();
  // No longer connected to that server. Another test_runner may start one on
  // the port at once, and the session may connect to it: it is told apart by
  // its pid, never taken for this one.
  ASSERT_TRUE(soon([&] {
    remote::Status const st = session_.status();
    return st.link != remote::Link::kConnected || st.core_pid != first;
  }));
  // Nothing waits on a core that is not there.
  if (session_.status().link != remote::Link::kConnected) {
    kcpc::Result const r = session_.call(remote::Command::kPause, kWaitMs);
    EXPECT_TRUE(r.outcome == kcpc::Outcome::kClosed || r.ok()) << r.message;
  }

  // The same port again (decision D-G), from a server of a new pid. When
  // another test_runner holds the port there is nothing to reconnect to.
  if (!start_server(port, 1) || server_.port() != port) {
    GTEST_SKIP() << "port " << port << " was taken by someone else";
  }
  ASSERT_TRUE(soon([&] {
    remote::Status const st = session_.status();
    return st.link == remote::Link::kConnected && st.core_pid == pid_;
  })) << session_.status().why;
  EXPECT_NE(pid_, first);
  EXPECT_TRUE(soon([&] {
    std::scoped_lock const lock(notices_mutex_);
    return std::any_of(
        notices_.begin(), notices_.end(), [&](const std::string& n) {
          return n.find(std::to_string(pid_)) != std::string::npos &&
                 n.find(std::to_string(first)) != std::string::npos;
        });
  })) << "nobody was told that this is another core";
  EXPECT_TRUE(session_.status().is_controller());
  EXPECT_EQ(session_.status().failures, 0);
  // Nothing was dropped while it was away, so nothing is owed: no
  // KEYS_RELEASE that would let go of keys other sources hold.
  EXPECT_EQ(input_.count(&kcpc_fake::FakeInput::release_alls), 0);
}

TEST_F(RemoteSessionTest, AReplacementCoreStartsWithoutTheOldPicture) {
  start_session(nullptr, 50);
  publish(7);
  ASSERT_TRUE(soon([&] { return sink_.count() != 0; }));
  const int port = server_.port();
  server_.stop();
  with_ring_ = false;
  run_.paused = true;
  if (!start_server(port, 1) || server_.port() != port)
    GTEST_SKIP() << "port " << port << " was taken by someone else";
  ASSERT_TRUE(soon([&] {
    const auto s = session_.status();
    return s.link == remote::Link::kConnected && s.core_pid == pid_;
  }));
  EXPECT_TRUE(session_.status().paused);
  EXPECT_EQ(0u, session_.status().seq);
  std::vector<std::uint8_t> rgb;
  std::uint64_t seq = 0;
  bool paused = false;
  EXPECT_FALSE(session_.copy_shown(rgb, seq, paused));
  {
    std::scoped_lock const lock(sink_.mutex);
    EXPECT_EQ(sink_.last, std::vector<std::uint8_t>(kStride * kHeight));
  }
  // The replacement starts its own sequence at one too.
  ASSERT_TRUE(writer_.init(region_.data(), region_.size(), kWidth, kHeight,
                           kStride, 100));
  publish(8);
  with_ring_ = true;
  ASSERT_TRUE(soon([&] {
    return session_.copy_shown(rgb, seq, paused) && rgb == frame_pixels(8);
  }));
  EXPECT_EQ(1u, seq);
}

TEST_F(RemoteSessionTest, AStopThatOvertakesTheRunReplyWins) {
  run_hook_ = true;
  server_.stop();
  ASSERT_TRUE(start_server(kTestBasePort, kTestProbeCount));
  // Forced: after RUN's reply, before the session applies it, the hook
  // waits until the client's reader has delivered the stop that follows the
  // reply (the run-event count moved past what it was before RUN). Without
  // the ordering, the reply's "running" then lands on a stopped core.
  std::atomic<bool> in_run{false};
  std::atomic<std::uint64_t> before_run{0};
  std::atomic<bool> stop_delivered{false};
  start_session([&] {
    if (!in_run.load()) return;
    stop_delivered =
        soon([&] { return session_.status().run_events > before_run.load(); });
  });
  ASSERT_TRUE(session_.call(remote::Command::kPause, kWaitMs).ok());
  ASSERT_TRUE(session_.status().paused);
  before_run = session_.status().run_events;
  in_run = true;
  ASSERT_TRUE(session_.call(remote::Command::kRun, kWaitMs).ok());
  ASSERT_TRUE(stop_delivered.load()) << "the stop never came";
  EXPECT_EQ(run_.runs.load(), 1);
  // The reply said running; the stop after it is the newer word.
  EXPECT_TRUE(session_.status().paused);
}

TEST_F(RemoteSessionTest, ARingPublishedAfterTheConnectionIsFoundAndShown) {
  // A core that has not laid its ring out yet when the frontend connects
  // (its KCPC server starts first).
  with_ring_ = false;
  start_session(nullptr, /*ring_retry_ms=*/100);
  ASSERT_FALSE(session_.status().ring);
  EXPECT_FALSE(session_.status().why.empty());
  writer_.publish(frame_pixels(5).data());
  with_ring_ = true;
  ASSERT_TRUE(soon([&] { return session_.status().ring; }))
      << session_.status().why;
  EXPECT_TRUE(session_.status().why.empty()) << session_.status().why;
  // The latest frame is shown at once, without waiting for the next one.
  // Once or twice: the pump's own 100 ms look can land between the ring
  // opening and the show that follows it, and then both present frame 5
  // (beads-86cm: "== 1" failed when both came before this thread looked).
  ASSERT_TRUE(soon([&] { return sink_.count() >= 1; }));
  std::scoped_lock const lock(sink_.mutex);
  EXPECT_EQ(sink_.last, frame_pixels(5));
}

namespace {

// Copies the session's status in on_connected(): on the session thread, after
// the ring opened and before the session writes its status again.
class StatusAtConnect : public remote::SessionService {
 public:
  explicit StatusAtConnect(const remote::Session& session)
      : session_(session) {}
  void on_connected(kcpc::Client&) override { seen = session_.status(); }
  void on_disconnected() override {}
  void on_event(const kcpc::ClientEvent&) override {}
  int service(kcpc::Client&) override { return -1; }

  remote::Status seen;  // the session thread's: read it after stop()

 private:
  const remote::Session& session_;
};

}  // namespace

// The ring opens and the old reason goes in one step (Status::ring): the
// first status that says ring has no reason from before it.
TEST_F(RemoteSessionTest, ARingThatOpensTakesTheOldReasonWithIt) {
  StatusAtConnect service(session_);
  run_.refuse_run_state = true;  // the first attempt fails and leaves a why
  remote::Options o;
  o.port = server_.port();
  o.service = &service;
  session_.start(o);
  bool const connected = session_.wait_link(remote::Link::kConnected, kWaitMs);
  session_.stop();  // before `service` goes, and before it is read
  ASSERT_TRUE(connected);
  ASSERT_GT(service.seen.failures, 0) << "no attempt failed: no old reason";
  ASSERT_TRUE(service.seen.ring);
  EXPECT_EQ(service.seen.why, "");
}

TEST_F(RemoteSessionTest, StopWhileTheCoreIsAwayEndsAtOnce) {
  remote::Options o;
  o.port = 1;  // privileged: nothing listens there, a connect is refused
  session_.start(o);
  ASSERT_TRUE(session_.wait_link(remote::Link::kDisconnected, kWaitMs));
  // Not held up by the wait before the next attempt; at most by one attempt
  // under way (a refused loopback connect takes about 2 s on Windows).
  auto const t0 = std::chrono::steady_clock::now();
  session_.stop();
  EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(6));
  EXPECT_FALSE(session_.wait_link(remote::Link::kConnected, 10));
}

// -- Input (beads-3sp.4) ------------------------------------------------------

namespace {

remote::InputOp key_op(std::uint8_t row, std::uint8_t bit, bool down) {
  remote::InputOp op;
  op.kind = remote::InputOp::Kind::kKey;
  op.key.row = row;
  op.key.bit = bit;
  op.key.down = down ? 1 : 0;
  return op;
}

remote::InputOp release_op() {
  remote::InputOp op;
  op.kind = remote::InputOp::Kind::kReleaseAll;
  return op;
}

remote::InputOp text_op(const std::string& text) {
  remote::InputOp op;
  op.kind = remote::InputOp::Kind::kText;
  op.text = text;
  return op;
}

using Log = std::vector<std::string>;

// Holds the fake core's KEY handler (its server reader thread) until opened:
// the session's request is then in flight. Shared with the hook, so the hook
// never outlives it; open() from a guard, so a failed assertion cannot leave
// the server's thread blocked for TearDown.
struct KeyGate {
  std::mutex m;
  std::condition_variable cv;
  bool armed = true;
  bool open = false;
  int entered = 0;

  void install(kcpc_fake::FakeInput& input, std::shared_ptr<KeyGate> self,
               bool on_text = false) {
    (on_text ? input.before_text : input.before_key) = [self] {
      std::unique_lock lock(self->m);
      if (!self->armed) return;
      ++self->entered;
      self->cv.notify_all();
      self->cv.wait(lock, [&] { return self->open; });
    };
  }
  void arm() {
    std::scoped_lock const lock(m);
    armed = true;
    open = false;
  }
  bool wait_entered(int n) {
    std::unique_lock lock(m);
    return cv.wait_for(lock, std::chrono::seconds(5),
                       [&] { return entered >= n; });
  }
  void release() {
    {
      std::scoped_lock const lock(m);
      open = true;
      armed = false;
    }
    cv.notify_all();
  }
};

struct GateOpener {
  std::shared_ptr<KeyGate> gate;
  ~GateOpener() { gate->release(); }
};

// The scancodes of a few CPC keys: row in the high nibble, bit in the low.
constexpr CPCScancode kKeyA = 0x85;
constexpr CPCScancode kKey2 = 0x81;
constexpr CPCScancode kJoyUp = 0x90;

}  // namespace

TEST_F(RemoteSessionTest, InputReachesTheCoreInTheOrderItWasMade) {
  start_session();
  std::vector<remote::InputOp> const ops = {
      key_op(2, 5, true),  key_op(5, 3, true), key_op(5, 3, false),
      key_op(2, 5, false), text_op("run\n"),   key_op(9, 0, true),
      release_op()};
  for (const remote::InputOp& op : ops) {
    ASSERT_EQ(session_.post_input(op), remote::InputQueued::kQueued);
  }
  ASSERT_TRUE(soon([&] { return input_.events().size() == ops.size(); }))
      << input_.events().size();
  EXPECT_EQ(input_.events(),
            (Log{"K2.5d", "K5.3d", "K5.3u", "K2.5u", "Trun\n", "K9.0d", "R"}));
  EXPECT_TRUE(soon([&] { return session_.status().input_sent == ops.size(); }));
  EXPECT_EQ(session_.status().input_dropped, 0u);
}

// What the virtual keyboard types goes out as it is: the core reads the same
// ~KEY~ tokens. Each call is one paste, in order with the keys around it.
TEST_F(RemoteSessionTest, TypedKeysReachTheCoreUnchanged) {
  start_session();
  remote::RemoteInputSink sink(session_, nullptr);
  sink.type_keys("run\"");
  sink.type_keys("");
  sink.key(kKeyA, true, true);
  sink.type_keys("~+SHIFT~a~-SHIFT~~RETURN~");
  ASSERT_TRUE(soon([&] { return input_.events().size() == 3; }));
  EXPECT_EQ(input_.events(),
            (Log{"Trun\"", "K8.5d", "T~+SHIFT~a~-SHIFT~~RETURN~"}));
}

// The keymap's scancode becomes the lines the local path writes, and the
// core's matrix ends as a local one would. Order at the core: a press sends
// its modifiers first and the key last, a release the key first, so the
// firmware never scans the key without them.
TEST_F(RemoteSessionTest, ModifiersGoBeforeAPressAndAfterARelease) {
  start_session();
  remote::RemoteInputSink sink(session_, nullptr);
  CPCScancode const both = kKeyA | MOD_CPC_SHIFT | MOD_CPC_CTRL;
  sink.key(both, true, true);
  sink.key(both, false, true);
  ASSERT_TRUE(soon([&] { return input_.events().size() == 6; }));
  EXPECT_EQ(input_.events(),
            (Log{"K2.5d", "K2.7d", "K8.5d", "K8.5u", "K2.5u", "K2.7u"}));
}

// SHIFT held on its own is a key like any other, and is still down when a key
// typed with it comes up; a symbol that needs it up gets that meanwhile.
TEST_F(RemoteSessionTest, AHeldShiftOutlivesTheKeysTypedWithIt) {
  start_session();
  remote::RemoteInputSink sink(session_, nullptr);
  constexpr CPCScancode kShift = 0x25;
  constexpr CPCScancode kAt = 0x32;  // '@', unshifted on the CPC
  sink.key(kShift, true, true);
  sink.key(kKeyA | MOD_CPC_SHIFT, true, true);
  sink.key(kKeyA | MOD_CPC_SHIFT, false, true);
  sink.key(kAt, true, true);
  sink.key(kAt, false, true);
  sink.key(kShift, false, true);
  Log const want{"K2.5d", "K8.5d", "K8.5u", "K2.5u",
                 "K3.2d", "K3.2u", "K2.5d", "K2.5u"};
  ASSERT_TRUE(soon([&] { return input_.events().size() == want.size(); }));
  EXPECT_EQ(input_.events(), want);
}

TEST_F(RemoteSessionTest, TheSinkSendsTheLinesTheLocalPathWrites) {
  start_session();
  remote::RemoteInputSink sink(session_, nullptr);
  std::atomic<byte> local[16];
  for (auto& row : local) row.store(0xFF);
  struct Step {
    CPCScancode key;
    bool pressed;
    bool release_modifiers;
  };
  // '"' is SHIFT + 2 on the CPC (row 8 bit 1); 'a' is row 8 bit 5; CONTROL
  // + 'c' (row 7 bit 6); a release that keeps the modifiers.
  std::vector<Step> const steps = {
      {kKey2 | MOD_CPC_SHIFT, true, true},
      {kKey2 | MOD_CPC_SHIFT, false, false},
      {kKeyA, true, true},
      {kKeyA, false, true},
      {0x76 | MOD_CPC_CTRL, true, true},
      {kKey2 | MOD_CPC_SHIFT, true, true},
      {0x76 | MOD_CPC_CTRL, false, false},
  };
  for (const Step& step : steps) {
    sink.key(step.key, step.pressed, step.release_modifiers);
    applyKeypressDirect(step.key, local, step.pressed, step.release_modifiers);
  }
  // Only lines that change go out: SHIFT down, '2' down, '2' up, SHIFT up
  // (with 'a' down), 'a' up, CONTROL down, 'c' down, SHIFT down, CONTROL up,
  // '2' down, 'c' up.
  ASSERT_TRUE(soon([&] { return input_.events().size() == 12; }))
      << input_.events().size();
  Log const log = input_.events();
  EXPECT_EQ((Log{log.begin(), log.begin() + 2}), (Log{"K2.5d", "K8.1d"}))
      << "a shifted key: SHIFT down first, then the key";
  for (std::uint8_t row = 0; row < 10; ++row) {
    EXPECT_EQ(input_.row(row), local[row].load()) << "row " << +row;
  }
  EXPECT_NE(input_.row(8), 0xFF) << "the last keys are still down";
}

// A gamepad stick held past its threshold presses the same direction on
// every axis event (controller_apply_bit() repeats it, and must, locally).
// The core is sent the line once.
TEST_F(RemoteSessionTest, AHeldStickSendsOnePress) {
  start_session();
  remote::RemoteInputSink sink(session_, nullptr);
  for (int i = 0; i < 1000; ++i) {
    sink.key(kJoyUp, true, true);  // up past the threshold
    sink.key(0x91, false, true);   // down: not held, a no-op
  }
  sink.key(kJoyUp, false, true);
  ASSERT_TRUE(soon([&] {
    Log const log = input_.events();
    return !log.empty() && log.back() == "K9.0u";
  }));
  EXPECT_EQ(input_.events(), (Log{"K9.0d", "K9.0u"}));
  EXPECT_EQ(input_.count(&kcpc_fake::FakeInput::release_alls), 0);
  EXPECT_EQ(session_.status().input_dropped, 0u);
}

// Focus left the window (decision D-H, narrowed by the maintainer): the keys
// this frontend holds go up after the keys sent before, and only those; a
// key another source holds stays down; nothing is sent when nothing is
// held; the core is not paused.
TEST_F(RemoteSessionTest, FocusLossLetsGoOfThisFrontendsKeysOnly) {
  start_session();
  remote::RemoteInputSink sink(session_, nullptr);
  input_.press_from_elsewhere(7, 3);  // the core's text IPC, say
  sink.key(kKeyA, true, true);
  sink.release_all();
  ASSERT_TRUE(soon([&] { return input_.events().size() == 2; }));
  EXPECT_EQ(input_.events(), (Log{"K8.5d", "K8.5u"}));
  EXPECT_EQ(input_.row(7), 0xF7) << "another source's key was let go";
  EXPECT_EQ(input_.row(8), 0xFF);
  EXPECT_EQ(input_.count(&kcpc_fake::FakeInput::release_alls), 0);
  EXPECT_EQ(run_.pauses.load(), 0);
  // Nothing held: nothing sent. A key after it shows nothing came between.
  sink.release_all();
  sink.key(kKeyA, true, true);
  ASSERT_TRUE(soon([&] { return input_.events().size() == 3; }));
  EXPECT_EQ(input_.events().back(), "K8.5d");
}

// Control is taken while this frontend holds a key and sends nothing, then
// given back: only EVT_CONTROL_CHANGED says so (no request is refused), and
// the core let go of the key. The same key must go down again.
TEST_F(RemoteSessionTest, ControlLostAndBackWithoutARefusalClearsTheShadow) {
  start_session();
  ASSERT_EQ(session_.post_input(key_op(8, 5, true)),
            remote::InputQueued::kQueued);
  ASSERT_TRUE(soon([&] { return input_.events().size() == 1; }));
  kcpc::Client other;
  kcpc::ClientOptions options;
  kcpc::Result r;
  ASSERT_TRUE(other.connect(server_.port(), options, r)) << r.message;
  kcpc::ControlReply reply;
  ASSERT_TRUE(other.acquire_control(/*force=*/true, reply).ok());
  ASSERT_TRUE(soon([&] { return !session_.status().is_controller(); }));
  EXPECT_EQ(input_.row(8), 0xFF) << "the core let go of the key";
  ASSERT_TRUE(other.release_control(reply).ok());
  ASSERT_TRUE(session_.call(remote::Command::kTakeControl, kWaitMs).ok());
  ASSERT_TRUE(soon([&] { return session_.status().is_controller(); }));
  EXPECT_EQ(session_.status().input_dropped, 0u) << "nothing was refused";
  ASSERT_EQ(session_.post_input(key_op(8, 5, true)),
            remote::InputQueued::kQueued);
  ASSERT_TRUE(soon([&] {
    return input_.count(&kcpc_fake::FakeInput::presses) == 2;
  })) << "the second press was taken for one already down";
  EXPECT_EQ(input_.row(8), 0xDF);
}

// The other way to let go (kReleaseOwn): KEY ups for exactly this
// frontend's lines; a key another source holds stays down.
TEST_F(RemoteSessionTest, ReleaseOwnLetsGoOfThisFrontendsLinesOnly) {
  start_session();
  input_.press_from_elsewhere(7, 3);
  ASSERT_EQ(session_.post_input(key_op(8, 5, true)),
            remote::InputQueued::kQueued);
  ASSERT_EQ(session_.post_input(key_op(2, 5, true)),
            remote::InputQueued::kQueued);
  remote::InputOp own;
  own.kind = remote::InputOp::Kind::kReleaseOwn;
  ASSERT_EQ(session_.post_input(own), remote::InputQueued::kQueued);
  ASSERT_TRUE(soon([&] { return input_.events().size() == 4; }));
  EXPECT_EQ(input_.events(), (Log{"K8.5d", "K2.5d", "K8.5u", "K2.5u"}));
  EXPECT_EQ(input_.row(7), 0xF7) << "another source's key stays down";
}

TEST_F(RemoteSessionTest, AnObserverSendsNothingAndSaysWhy) {
  kcpc::Client other;
  kcpc::ClientOptions options;
  options.role = kcpc::Role::kController;
  kcpc::Result r;
  ASSERT_TRUE(other.connect(server_.port(), options, r)) << r.message;
  start_session();
  ASSERT_FALSE(session_.status().is_controller());
  std::vector<std::string> notices;
  remote::RemoteInputSink sink(
      session_, [&](const std::string& why) { notices.push_back(why); });
  sink.key(kKeyA, true, true);
  sink.key(kKeyA, false, true);
  EXPECT_EQ(sink.type_text("run\n"), remote::InputQueued::kObserver);
  sink.release_all();
  EXPECT_EQ(session_.post_input(key_op(8, 5, true)),
            remote::InputQueued::kObserver);
  // Refused here, synchronously: nothing was queued, nothing can follow.
  EXPECT_EQ(session_.status().input_dropped, 3u + 3u + 1u + 1u + 1u);
  EXPECT_EQ(session_.status().last_drop, remote::DropReason::kObserver);
  EXPECT_EQ(session_.status().input_sent, 0u);
  ASSERT_FALSE(notices.empty());
  EXPECT_NE(notices[0].find("take control"), std::string::npos) << notices[0];
  EXPECT_EQ(notices.size(), 1u) << "said once, not for every key";

  // Once it has control, input goes again.
  ASSERT_TRUE(session_.call(remote::Command::kTakeControl, kWaitMs).ok());
  ASSERT_TRUE(soon([&] { return session_.status().is_controller(); }));
  EXPECT_EQ(session_.post_input(key_op(8, 5, true)),
            remote::InputQueued::kQueued);
  ASSERT_TRUE(soon([&] { return input_.events().size() == 1; }));
  EXPECT_EQ(input_.events(), Log{"K8.5d"}) << "nothing from the observer days";
}

// A full queue drops what does not fit, keeps the order of what does, and
// answers a dropped release with one KEYS_RELEASE after what is waiting.
TEST_F(RemoteSessionTest, AFullQueueDropsAndLetsEveryKeyGo) {
  auto gate = std::make_shared<KeyGate>();
  GateOpener const opener{gate};
  gate->install(input_, gate);
  start_session(nullptr, 1000, /*max_queued_input=*/2);
  // The first key holds the session thread in its request...
  ASSERT_EQ(session_.post_input(key_op(8, 5, true)),
            remote::InputQueued::kQueued);
  ASSERT_TRUE(gate->wait_entered(1));
  // ... so these wait, two of them, and the rest find the queue full.
  EXPECT_EQ(session_.post_input(key_op(8, 4, true)),
            remote::InputQueued::kQueued);
  EXPECT_EQ(session_.post_input(key_op(8, 4, false)),
            remote::InputQueued::kQueued);
  EXPECT_EQ(session_.post_input(key_op(7, 4, true)),
            remote::InputQueued::kFull);  // a press: nothing owed
  EXPECT_EQ(session_.post_input(key_op(8, 5, false)),
            remote::InputQueued::kFull);  // a release: KEYS_RELEASE owed
  // Owed already, and nothing of ours is held once it is queued: a no-op.
  EXPECT_EQ(session_.post_input(key_op(8, 5, false)),
            remote::InputQueued::kQueued);
  EXPECT_EQ(session_.status().last_drop, remote::DropReason::kQueueFull);
  gate->release();
  ASSERT_TRUE(soon([&] { return input_.events().size() == 4; }));
  EXPECT_EQ(input_.events(), (Log{"K8.5d", "K8.4d", "K8.4u", "R"}));
  for (std::uint8_t row = 0; row < 10; ++row) EXPECT_EQ(input_.row(row), 0xFF);
  EXPECT_EQ(session_.status().input_dropped, 2u);
}

// The lines of one key go all or none: a key needing SHIFT and CONTROL that
// does not fit whole is not sent in part (its bare key line would stay down
// without its modifiers).
TEST_F(RemoteSessionTest, AKeyThatDoesNotFitIsNotSentInPart) {
  auto gate = std::make_shared<KeyGate>();
  GateOpener const opener{gate};
  gate->install(input_, gate);
  start_session(nullptr, 1000, /*max_queued_input=*/4);
  remote::RemoteInputSink sink(session_, nullptr);
  ASSERT_EQ(session_.post_input(key_op(9, 0, true)),
            remote::InputQueued::kQueued);
  ASSERT_TRUE(gate->wait_entered(1));
  ASSERT_EQ(session_.post_input(key_op(9, 1, true)),
            remote::InputQueued::kQueued);
  ASSERT_EQ(session_.post_input(key_op(9, 2, true)),
            remote::InputQueued::kQueued);
  // Two waiting and room for two: SHIFT, CONTROL and the key do not fit.
  CPCScancode const both = kKeyA | MOD_CPC_SHIFT | MOD_CPC_CTRL;
  sink.key(both, true, true);
  sink.key(both, false, true);  // nothing of it is held: nothing to send
  gate->release();
  ASSERT_TRUE(soon([&] { return input_.events().size() == 3; }));
  ASSERT_TRUE(session_.call(remote::Command::kPause, kWaitMs).ok());  // drain
  EXPECT_EQ(input_.events(), (Log{"K9.0d", "K9.1d", "K9.2d"}));
  EXPECT_EQ(input_.row(8), 0xFF) << "the bare key line went down";
  EXPECT_EQ(input_.row(2), 0xFF);
  EXPECT_EQ(input_.count(&kcpc_fake::FakeInput::release_alls), 0)
      << "a press dropped whole owes nothing";
}

// (a) A press and its release are queued; the core goes away while the
// press is in flight. Nothing of ours stays down on it, and the frontend
// owes nothing on reconnect: the end of the connection let go of its keys.
TEST_F(RemoteSessionTest, ALinkLostMidBatchLeavesNothingHeld) {
  auto gate = std::make_shared<KeyGate>();
  GateOpener const opener{gate};
  gate->install(input_, gate);
  start_session();
  int const port = server_.port();
  ASSERT_EQ(session_.post_input(key_op(8, 5, true)),
            remote::InputQueued::kQueued);
  ASSERT_TRUE(gate->wait_entered(1));
  ASSERT_EQ(session_.post_input(key_op(8, 5, false)),
            remote::InputQueued::kQueued);
  // The server stops while the press is inside its KEY handler; the stop
  // waits for that handler, so the gate opens once the stop has begun.
  std::thread stopper([&] { server_.stop(); });
  ASSERT_TRUE(soon([&] { return !server_.running(); }));
  gate->release();
  stopper.join();
  for (std::uint8_t row = 0; row < 10; ++row) {
    EXPECT_EQ(input_.row(row), 0xFF) << "row " << +row << " left down";
  }
  if (!start_server(port, 1) || server_.port() != port) {
    GTEST_SKIP() << "port " << port << " was taken by someone else";
  }
  ASSERT_TRUE(soon([&] {
    return session_.status().link == remote::Link::kConnected &&
           session_.status().core_pid == pid_;
  })) << session_.status().why;
  // A key after the reconnect: what reached the core before it is all
  // there is.
  std::size_t const before = input_.events().size();
  ASSERT_EQ(session_.post_input(key_op(8, 3, true)),
            remote::InputQueued::kQueued);
  ASSERT_TRUE(soon([&] { return input_.events().size() == before + 1; }));
  EXPECT_EQ(input_.events().back(), "K8.3d");
  EXPECT_EQ(input_.count(&kcpc_fake::FakeInput::release_alls), 0);
}

// (b) A release the core does not answer in time while the link stays up:
// one KEYS_RELEASE follows it, before anything queued since, and later
// input goes through in order.
TEST_F(RemoteSessionTest, AnUnansweredReleaseIsFollowedByOneKeysRelease) {
  auto gate = std::make_shared<KeyGate>();
  GateOpener const opener{gate};
  gate->install(input_, gate);
  gate->release();  // the press goes through
  start_session(nullptr, 1000, 256, kShortCallMs);
  ASSERT_EQ(session_.post_input(key_op(8, 5, true)),
            remote::InputQueued::kQueued);
  ASSERT_TRUE(soon([&] { return input_.events().size() == 1; }));
  gate->arm();
  ASSERT_EQ(session_.post_input(key_op(8, 5, false)),
            remote::InputQueued::kQueued);
  ASSERT_TRUE(gate->wait_entered(1));
  ASSERT_TRUE(soon([&] {
    return session_.status().last_drop == remote::DropReason::kTimeout;
  }));
  ASSERT_EQ(session_.post_input(key_op(8, 3, true)),
            remote::InputQueued::kQueued);
  gate->release();
  ASSERT_TRUE(soon([&] { return input_.events().size() == 4; }))
      << input_.events().size();
  EXPECT_EQ(input_.events(), (Log{"K8.5d", "K8.5u", "R", "K8.3d"}));
  ASSERT_TRUE(session_.call(remote::Command::kPause, kWaitMs).ok());  // drain
  EXPECT_EQ(input_.count(&kcpc_fake::FakeInput::release_alls), 1);
}

// (c) A release dropped while the core is away, when no key was pressed on
// the link: nothing is sent on reconnect.
TEST_F(RemoteSessionTest, AReleaseLostWhileAwayOwesNothing) {
  start_session();
  int const port = server_.port();
  std::uint32_t const first = pid_;
  server_.stop();
  ASSERT_TRUE(soon([&] {
    return session_.status().link != remote::Link::kConnected ||
           session_.status().core_pid != first;
  }));
  if (session_.status().link == remote::Link::kConnected) {
    GTEST_SKIP() << "another test_runner's server took port " << port;
  }
  EXPECT_EQ(session_.post_input(key_op(8, 5, false)),
            remote::InputQueued::kNotConnected);
  EXPECT_EQ(session_.status().last_drop, remote::DropReason::kNotConnected);
  if (!start_server(port, 1) || server_.port() != port) {
    GTEST_SKIP() << "port " << port << " was taken by someone else";
  }
  ASSERT_TRUE(soon([&] {
    return session_.status().link == remote::Link::kConnected &&
           session_.status().core_pid == pid_;
  })) << session_.status().why;
  ASSERT_EQ(session_.post_input(key_op(8, 3, true)),
            remote::InputQueued::kQueued);
  ASSERT_TRUE(soon([&] { return input_.events().size() == 1; }));
  EXPECT_EQ(input_.events(), Log{"K8.3d"});
}

// (d) Control is taken while a batch is being sent: the rest of it is not
// sent, nothing of ours stays down, and once control is back the same key
// goes down again (the shadow was cleared).
TEST_F(RemoteSessionTest, ControlTakenMidBatchLeavesNothingHeld) {
  auto gate = std::make_shared<KeyGate>();
  GateOpener const opener{gate};
  gate->install(input_, gate);
  start_session();
  kcpc::Client other;
  kcpc::ClientOptions options;
  kcpc::Result r;
  ASSERT_TRUE(other.connect(server_.port(), options, r)) << r.message;
  ASSERT_EQ(session_.post_input(key_op(8, 5, true)),
            remote::InputQueued::kQueued);
  ASSERT_TRUE(gate->wait_entered(1));
  ASSERT_EQ(session_.post_input(key_op(8, 4, true)),
            remote::InputQueued::kQueued);
  ASSERT_EQ(session_.post_input(key_op(8, 3, true)),
            remote::InputQueued::kQueued);
  // The takeover waits for the press inside the KEY handler (it lets go of
  // what the old controller holds under the same lock): open the gate once
  // control has changed hands.
  std::thread taker([&] {
    kcpc::ControlReply reply;
    EXPECT_TRUE(other.acquire_control(/*force=*/true, reply).ok());
  });
  ASSERT_TRUE(soon([&] { return server_.controller() == other.client_id(); }));
  gate->release();
  taker.join();
  ASSERT_TRUE(soon([&] { return !session_.status().is_controller(); }));
  ASSERT_TRUE(session_.call(remote::Command::kRun, kWaitMs).outcome ==
              kcpc::Outcome::kReplied);  // drain
  for (std::uint8_t row = 0; row < 10; ++row) {
    EXPECT_EQ(input_.row(row), 0xFF) << "row " << +row << " left down";
  }
  EXPECT_EQ(input_.count(&kcpc_fake::FakeInput::presses), 1)
      << "the rest of the batch was sent as an observer";

  ASSERT_TRUE(session_.call(remote::Command::kTakeControl, kWaitMs).ok());
  ASSERT_TRUE(soon([&] { return session_.status().is_controller(); }));
  ASSERT_EQ(session_.post_input(key_op(8, 5, true)),
            remote::InputQueued::kQueued);
  ASSERT_TRUE(
      soon([&] { return input_.count(&kcpc_fake::FakeInput::presses) == 2; }));
  EXPECT_EQ(input_.row(8), 0xDF);
}

// Control goes elsewhere while a press waits in the queue behind a request
// in flight: the core let go of what it held of ours, but the queued press
// is still owed its release, so it stays in the shadow (rebuilt from the
// queue, not emptied).
TEST_F(RemoteSessionTest, AQueuedPressStaysOwedWhenControlIsTaken) {
  auto gate = std::make_shared<KeyGate>();
  GateOpener const opener{gate};
  gate->install(input_, gate, /*on_text=*/true);
  start_session();
  ASSERT_EQ(session_.post_input(text_op("x")), remote::InputQueued::kQueued);
  ASSERT_TRUE(gate->wait_entered(1));
  ASSERT_EQ(session_.post_input(key_op(8, 5, true)),
            remote::InputQueued::kQueued);
  kcpc::Client other;
  kcpc::ClientOptions options;
  kcpc::Result r;
  ASSERT_TRUE(other.connect(server_.port(), options, r)) << r.message;
  kcpc::ControlReply reply;
  ASSERT_TRUE(other.acquire_control(/*force=*/true, reply).ok());
  ASSERT_TRUE(soon([&] { return !session_.status().is_controller(); }));
  EXPECT_EQ(session_.held_lines()[8], 1U << 5)
      << "the queued press was forgotten: its release would be skipped";
}

// Focus loss with Shift+A held: A goes up before SHIFT.
TEST_F(RemoteSessionTest, FocusLossReleasesKeysBeforeModifiers) {
  start_session();
  remote::RemoteInputSink sink(session_, nullptr);
  sink.key(kKeyA | MOD_CPC_SHIFT, true, true);
  sink.release_all();
  ASSERT_TRUE(soon([&] { return input_.events().size() == 4; }));
  EXPECT_EQ(input_.events(), (Log{"K2.5d", "K8.5d", "K8.5u", "K2.5u"}));
}

// A press the core did not answer, with only presses after it, is not taken
// for held: the next press of the same key is sent.
TEST_F(RemoteSessionTest, AnUnansweredPressIsSentAgain) {
  auto gate = std::make_shared<KeyGate>();
  GateOpener const opener{gate};
  gate->install(input_, gate);
  start_session(nullptr, 1000, 256, kShortCallMs);
  ASSERT_EQ(session_.post_input(key_op(8, 5, true)),
            remote::InputQueued::kQueued);
  ASSERT_TRUE(gate->wait_entered(1));
  ASSERT_EQ(session_.post_input(key_op(8, 4, true)),
            remote::InputQueued::kQueued);
  ASSERT_TRUE(soon([&] {
    return session_.status().last_drop == remote::DropReason::kTimeout;
  }));
  gate->release();
  // Both reach the core late (the second press waited behind the first).
  ASSERT_TRUE(soon([&] { return input_.events().size() == 2; }))
      << input_.events().size();
  ASSERT_TRUE(session_.call(remote::Command::kPause, kWaitMs).ok());  // drain
  ASSERT_EQ(session_.post_input(key_op(8, 5, true)),
            remote::InputQueued::kQueued);
  ASSERT_TRUE(soon([&] { return input_.events().size() == 3; }))
      << "the press was skipped as already held";
  EXPECT_EQ(input_.events().back(), "K8.5d");
}

// Command::kKeysRelease lets go of everything: the same key goes down again.
TEST_F(RemoteSessionTest, TheKeysReleaseCommandClearsTheShadow) {
  start_session();
  ASSERT_EQ(session_.post_input(key_op(8, 5, true)),
            remote::InputQueued::kQueued);
  ASSERT_TRUE(soon([&] { return input_.events().size() == 1; }));
  ASSERT_TRUE(session_.call(remote::Command::kKeysRelease, kWaitMs).ok());
  EXPECT_EQ(session_.held_lines()[8], 0);
  ASSERT_EQ(session_.post_input(key_op(8, 5, true)),
            remote::InputQueued::kQueued);
  ASSERT_TRUE(soon([&] { return input_.events().size() == 3; }));
  EXPECT_EQ(input_.events(), (Log{"K8.5d", "R", "K8.5d"}));
}

// A paste dropped with the rest of a batch after a timeout is told about.
TEST_F(RemoteSessionTest, APasteDroppedAfterATimeoutIsToldAbout) {
  auto gate = std::make_shared<KeyGate>();
  GateOpener const opener{gate};
  gate->install(input_, gate);
  start_session(nullptr, 1000, 256, kShortCallMs);
  ASSERT_EQ(session_.post_input(key_op(8, 5, true)),
            remote::InputQueued::kQueued);
  ASSERT_TRUE(gate->wait_entered(1));
  remote::InputOp paste = text_op("run\n");
  paste.paste = 7;
  ASSERT_EQ(session_.post_input(paste), remote::InputQueued::kQueued);
  // Two requests time out first, the key's and the one after it.
  ASSERT_TRUE(soon(
      [&] {
        std::scoped_lock const lock(notices_mutex_);
        return !notices_.empty();
      },
      std::chrono::seconds(15)));
  std::scoped_lock const lock(notices_mutex_);
  EXPECT_NE(notices_[0].find("paste"), std::string::npos) << notices_[0];
}

// A paste over 64 KiB is cut, and the caller is told how much went.
TEST_F(RemoteSessionTest, ALongPasteIsCutAndSaysWhere) {
  start_session();
  std::vector<std::string> notices;
  remote::RemoteInputSink sink(
      session_, [&](const std::string& why) { notices.push_back(why); });
  std::string const text(remote::kMaxPasteBytes + 5000, 'a');
  std::size_t cut_at = 0;
  EXPECT_EQ(sink.type_text(text, &cut_at), remote::InputQueued::kQueued);
  EXPECT_GT(cut_at, 0u);
  EXPECT_LE(cut_at, remote::kMaxPasteBytes);
  ASSERT_FALSE(notices.empty());
  EXPECT_NE(notices.back().find("cut"), std::string::npos);
  std::size_t none = 1;
  EXPECT_EQ(sink.type_text("ab", &none), remote::InputQueued::kQueued);
  EXPECT_EQ(none, 0u);
}

// -- The frame pump (beads-o24c) ----------------------------------------------

// A request the core takes long to answer holds the session thread, never
// the picture: frames announced meanwhile are shown, at the rate they come
// (not only the pump's idle look at the ring), and the request still ends.
TEST_F(RemoteSessionTest, FramesKeepComingWhileARequestIsHeld) {
  auto gate = std::make_shared<KeyGate>();
  GateOpener const opener{gate};
  gate->install(input_, gate);
  start_session();
  ASSERT_EQ(session_.post_input(key_op(8, 5, true)),
            remote::InputQueued::kQueued);
  // The session thread now waits for the KEY's reply.
  ASSERT_TRUE(gate->wait_entered(1));
  std::size_t const before = sink_.count();
  constexpr int kFrames = 20;
  for (int n = 1; n <= kFrames; ++n) {
    publish(static_cast<std::uint8_t>(n));
    std::this_thread::sleep_for(std::chrono::milliseconds(25));  // > 15 ms
  }
  ASSERT_TRUE(soon([&] {
    std::scoped_lock const lock(sink_.mutex);
    return sink_.last == frame_pixels(kFrames);
  })) << "the last frame was not shown while a request was held";
  // Every frame or nearly: the pump woke on each EVT_FRAME, not just every
  // idle_check_ms (100 ms: about five in 500 ms).
  // On master the picture froze here: 1 of 20. A slow runner may run two
  // events into one wake (the pump shows the latest), so not all 20.
  EXPECT_GE(sink_.count() - before, std::size_t{8});
  EXPECT_EQ(input_.events().size(), 0u) << "the request was not held";
  gate->release();
  ASSERT_TRUE(soon([&] { return input_.events().size() == 1; }));
  EXPECT_TRUE(soon([&] { return session_.status().input_sent == 1; }));
}

// A frame in the ring that no event announced (events lost, or a pacing
// skip that was the last frame) is shown by the pump's own look at the ring.
TEST_F(RemoteSessionTest, AFrameNoEventAnnouncedIsShown) {
  start_session();
  // An announced frame first, and all that can show a frame without the
  // idle look used up before the unannounced one: the show asked for when
  // the ring opened (it may read frame 4 before EVT_FRAME(4) arrives),
  // then EVT_FRAME(4) itself. A round trip makes sure the event is in
  // (it goes ahead of the reply on the wire), and two more looks of the
  // pump that it was taken.
  publish(4);
  ASSERT_TRUE(sink_.shows(4));
  ASSERT_TRUE(session_.call(remote::Command::kKeysRelease, kWaitMs).ok());
  std::uint64_t const looks = session_.status().pump_looks;
  ASSERT_TRUE(soon([&] { return session_.status().pump_looks >= looks + 2; }));
  auto const before = sink_.count();
  writer_.publish(frame_pixels(5).data());  // published, not announced
  ASSERT_TRUE(sink_.shows(5));
  EXPECT_EQ(sink_.count(), before + 1);
}

// The pump looks at the ring on its own while no frame comes (a paused
// core): `pump_looks` moves, so a stuck pump can be told from a paused core.
TEST_F(RemoteSessionTest, ThePumpLooksWhileNoFrameComes) {
  start_session();
  std::uint64_t const first = session_.status().pump_looks;
  EXPECT_TRUE(soon([&] { return session_.status().pump_looks >= first + 3; }));
  EXPECT_EQ(sink_.count(), 0u);
}

// A ring that stops reading as one while the pump reads it (its header
// rewritten) is closed, the status says so, the session opens it again, and
// frames come again.
TEST_F(RemoteSessionTest, ARingThatNoLongerReadsIsOpenedAgain) {
  start_session(nullptr, /*ring_retry_ms=*/100);
  publish(1);
  // Opening the ring and the frame event can both present frame 1.
  ASSERT_TRUE(soon([&] {
    std::scoped_lock const lock(sink_.mutex);
    return sink_.last == frame_pixels(1);
  }));
  ASSERT_TRUE(session_.status().ring);
  auto* header = static_cast<kcpc::FbRingHeader*>(region_.data());
  std::uint32_t const magic = header->magic.load();
  header->magic.store(0);
  publish(2);  // the pump reads it: kBadHeader
  remote::Status seen;
  ASSERT_TRUE(soon([&] {
    seen = session_.status();
    return !seen.ring;
  })) << "the pump did not close a ring that no longer reads";
  EXPECT_FALSE(seen.why.empty());
  header->magic.store(magic);
  ASSERT_TRUE(soon([&] { return session_.status().ring; }))
      << "the ring was not opened again: " << session_.status().why;
  publish(3);
  EXPECT_TRUE(soon([&] {
    std::scoped_lock const lock(sink_.mutex);
    return sink_.last == frame_pixels(3);
  }));
}

// stop() while the pump is handing a frame to the sink: it returns only
// once the frame is through (the pump is joined before the ring and what
// the sink uses go), and nothing is shown after it.
TEST_F(RemoteSessionTest, StopWaitsForAFrameInFlight) {
  struct Hold {
    std::mutex m;
    std::condition_variable cv;
    bool entered = false;
    bool open = false;
  };
  auto hold = std::make_shared<Hold>();
  sink_.gate = [hold] {
    std::unique_lock lock(hold->m);
    hold->entered = true;
    hold->cv.notify_all();
    hold->cv.wait(lock, [&] { return hold->open; });
  };
  struct Opener {
    std::shared_ptr<Hold> hold;
    ~Opener() {
      {
        std::scoped_lock const lock(hold->m);
        hold->open = true;
      }
      hold->cv.notify_all();
    }
  };
  Opener const opener{hold};
  start_session();
  publish(1);
  {
    std::unique_lock lock(hold->m);
    ASSERT_TRUE(hold->cv.wait_for(lock, std::chrono::seconds(5),
                                  [&] { return hold->entered; }));
  }
  std::atomic<bool> stopped{false};
  std::thread stopper([&] {
    session_.stop();
    stopped = true;
  });
  // Not a synchronisation: stop() has nothing to wait for but the frame, so
  // it would be back well within this if it did not wait for it.
  auto const until =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
  while (std::chrono::steady_clock::now() < until) {
    EXPECT_FALSE(stopped.load()) << "stop() returned with a frame in flight";
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  {
    std::scoped_lock const lock(hold->m);
    hold->open = true;
  }
  hold->cv.notify_all();
  stopper.join();
  EXPECT_TRUE(stopped.load());
  EXPECT_EQ(sink_.count(), 1u);
  {
    std::scoped_lock const lock(sink_.mutex);
    EXPECT_EQ(sink_.last, frame_pixels(1)) << "the frame in flight was torn";
  }
  // Nothing runs any more: a frame in the ring is not shown.
  writer_.publish(frame_pixels(2).data());
  std::this_thread::sleep_for(std::chrono::milliseconds(250));
  EXPECT_EQ(sink_.count(), 1u);
  // And it starts again from scratch, a pump of its own included.
  start_session();
  publish(3);
  EXPECT_TRUE(soon([&] {
    std::scoped_lock const lock(sink_.mutex);
    return sink_.last == frame_pixels(3);
  }));
}

// The pump outlives a connection: after the core goes and comes back, the
// new connection's frames are shown.
TEST_F(RemoteSessionTest, FramesAreShownAgainAfterAReconnect) {
  start_session();
  publish(1);
  ASSERT_TRUE(sink_.shows(1));
  int const port = server_.port();
  std::uint32_t const first = pid_;
  server_.stop();
  ASSERT_TRUE(soon([&] {
    remote::Status const st = session_.status();
    return st.link != remote::Link::kConnected || st.core_pid != first;
  }));
  if (!start_server(port, 1) || server_.port() != port) {
    GTEST_SKIP() << "port " << port << " was taken by someone else";
  }
  // A new connection starts at every frame: connect_once() says so in the
  // same step that says the link is up.
  ASSERT_TRUE(soon([&] {
    remote::Status const st = session_.status();
    return st.link == remote::Link::kConnected && st.core_pid == pid_ &&
           st.interval == 1;
  })) << session_.status().why;
  for (std::uint8_t n = 2; n <= 4; ++n) {
    publish(n);
    ASSERT_TRUE(sink_.shows(n)) << "frame " << +n << " after the reconnect";
    std::this_thread::sleep_for(std::chrono::milliseconds(25));  // > 15 ms
  }
}

namespace {

// A core written out by hand on the wire (kcpc_test_wire.h), for what the
// real server never does: leave a SUBSCRIBE unanswered, or stop answering
// altogether. It answers HELLO (granting control), SUBSCRIBE (recording the
// interval), RUN_STATE, FB_INFO (no ring) and anything else with OK, one
// connection at a time, and accepts the next when one ends.
class ScriptedCore {
 public:
  ScriptedCore() {
    net::startup();
    for (int i = 0; i < kTestProbeCount && listener_ == net::kInvalidSocket;
         ++i) {
      port_ = kTestBasePort + (2 * kTestProbeCount) + i;
      listener_ = net::listen_loopback(port_, 4);
    }
    if (listener_ != net::kInvalidSocket)
      thread_ = std::thread([this] { run(); });
  }
  ~ScriptedCore() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
    if (listener_ != net::kInvalidSocket) net::close_socket(listener_);
    net::cleanup();
  }
  ScriptedCore(const ScriptedCore&) = delete;
  ScriptedCore& operator=(const ScriptedCore&) = delete;

  int port() const { return listener_ != net::kInvalidSocket ? port_ : 0; }

  // Leave the next SUBSCRIBE that asks for this interval unanswered, once.
  std::atomic<std::uint32_t> drop_subscribe_once{0};
  // Read and answer nothing from now on (a core that is frozen).
  std::atomic<bool> silent{false};
  // End the connection the next time round (a core that restarted).
  std::atomic<bool> drop_connection{false};

  std::vector<std::uint32_t> subscribes() {
    std::scoped_lock const lock(mutex_);
    return subscribes_;
  }
  int connections() const { return connections_.load(); }

  std::atomic<bool> changed{false};
  std::atomic<bool> paused{false};
  std::function<void()> on_busy;
  std::atomic<bool> overrun_on_read{false};
  std::atomic<Opcode> toggle{Opcode::kHello};
  std::atomic<int> keys{0};
  std::atomic<bool> stale_key{false};
  std::atomic<bool> refuse_state_once{false};

  // Pushes EVT_FRAME for `frame` to the connection, if there is one.
  void frame(std::uint64_t frame) {
    kcpc::Event e;
    e.opcode = Opcode::kEvtFrame;
    e.frame = frame;
    send_event(e);
  }

  void send_event(const kcpc::Event& e) {
    std::scoped_lock const lock(mutex_);
    if (peer_ == net::kInvalidSocket || silent.load()) return;
    kcpc_test::send_all(peer_,
                        kcpc::encode_frame(kcpc::Kind::kEvent,
                                           static_cast<std::uint16_t>(e.opcode),
                                           ++event_seq_, kcpc::encode_event(e)),
                        1000);
  }

 private:
  void run() {
    while (!stop_) {
      if (!net::wait_readable(listener_, 50)) continue;
      net::Socket const s = net::accept_client(listener_);
      if (s == net::kInvalidSocket) continue;
      {
        std::scoped_lock const lock(mutex_);
        peer_ = s;
        event_seq_ = 0;
      }
      connections_.fetch_add(1);
      serve();
      std::scoped_lock const lock(mutex_);
      net::close_socket(peer_);
      peer_ = net::kInvalidSocket;
    }
  }

  void serve() {
    bool state_current = false;
    while (!stop_ && !drop_connection.exchange(false)) {
      if (!net::wait_readable(peer_, 50)) continue;
      kcpc::FrameHeader header;
      std::vector<std::uint8_t> payload;
      if (!kcpc_test::read_frame(peer_, header, payload,
                                 kcpc::kMaxRequestPayload, 2000)) {
        return;  // the client went
      }
      if (silent.load()) continue;
      kcpc::Writer w;
      kcpc::write_status(w, Status::kOk);
      auto const op = static_cast<Opcode>(header.opcode);
      if (op == Opcode::kHello) {
        kcpc::HelloReply hello;
        hello.role = kcpc::Role::kController;
        hello.client_id = kClientId;
        hello.pid = 777;
        kcpc::write_hello_reply(w, hello);
      } else if (op == Opcode::kSubscribe) {
        kcpc::Reader r(payload);
        kcpc::Subscription asked;
        kcpc::read_subscription(r, asked);
        {
          std::scoped_lock const lock(mutex_);
          subscribes_.push_back(asked.frame_interval);
        }
        std::uint32_t drop = asked.frame_interval;
        if (drop_subscribe_once.compare_exchange_strong(drop, 0)) continue;
        kcpc::write_subscription(w, asked);
      } else if (op == Opcode::kRunState) {
        kcpc::RunState state;
        state.stamp.paused = changed || paused;
        if (overrun_on_read.exchange(false)) {
          kcpc::Event event;
          event.opcode = Opcode::kEvtOverrun;
          event.dropped = 1;
          send_event(event);
          paused = true;  // This reply predates the missed stop.
        }
        state.controller = changed ? 17 : kClientId;
        if (refuse_state_once.exchange(false)) {
          w = kcpc::Writer{};
          kcpc::write_status(w, Status::kBusy);
          w.str("retry");
          if (on_busy) on_busy();
        } else {
          kcpc::write_run_state(w, state);
          state_current = state.stamp.paused;
        }
      } else if (op == Opcode::kKey) {
        if (!state_current) stale_key = true;
        if (++keys == 1) {
          // A second loss between two KEYs from the same input batch.
          state_current = false;
          kcpc::Event event;
          event.opcode = Opcode::kEvtOverrun;
          event.dropped = 1;
          send_event(event);
        }
      } else if (op == Opcode::kRun || op == Opcode::kPause) {
        toggle = op;
        kcpc::write_stamp(w, {0, op == Opcode::kPause});
      } else if (op == Opcode::kFbInfo) {
        kcpc::write_fb_info(w, kcpc::FbInfo{});
      }
      std::scoped_lock const lock(mutex_);
      kcpc_test::send_all(
          peer_,
          kcpc::encode_frame(kcpc::Kind::kResponse, header.opcode, header.id,
                             w.take()),
          1000);
    }
  }

  static constexpr std::uint32_t kClientId = 9;
  net::Socket listener_ = net::kInvalidSocket;
  int port_ = 0;
  std::thread thread_;
  std::atomic<bool> stop_{false};
  std::atomic<int> connections_{0};
  std::mutex mutex_;  // peer_ writes, subscribes_, event_seq_
  net::Socket peer_ = net::kInvalidSocket;
  std::uint32_t event_seq_ = 0;
  std::vector<std::uint32_t> subscribes_;
};

// Announces `count` frames from `first`, `gap_ms` apart.
std::uint64_t announce(ScriptedCore& core, std::uint64_t first, int count,
                       int gap_ms, std::uint64_t step = 1) {
  std::uint64_t frame = first;
  for (int i = 0; i < count; ++i) {
    core.frame(frame);
    frame += step;
    std::this_thread::sleep_for(std::chrono::milliseconds(gap_ms));
  }
  return frame;
}

// Announces frames as an unpaced core does, until `done` or 10 s: twenty
// frames on per event, so the rate is far above 62.5 a second however long
// a sleep takes on a loaded machine.
bool unpaced_until(ScriptedCore& core, std::uint64_t& frame,
                   const std::function<bool()>& done) {
  auto const deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!done()) {
    if (std::chrono::steady_clock::now() >= deadline) return false;
    frame = announce(core, frame, 10, 10, 20);
  }
  return true;
}

remote::Options scripted_options(int port) {
  remote::Options o;
  o.port = port;
  o.client_name = "remote_session_test";
  o.call_timeout_ms = kShortCallMs;
  o.subscribe_retry_ms = 200;
  return o;
}

}  // namespace

TEST(RemoteSessionPacing, OverrunRecoversMissedStopAndControlWithoutARing) {
  ScriptedCore core;
  ASSERT_NE(0, core.port());
  remote::Session session;
  session.start(scripted_options(core.port()));
  ASSERT_TRUE(session.wait_link(remote::Link::kConnected, kWaitMs));
  ASSERT_TRUE(session.status().is_controller());
  ASSERT_FALSE(session.status().paused);
  core.changed = true;
  core.refuse_state_once = true;
  kcpc::Event event;
  event.opcode = Opcode::kEvtOverrun;
  event.dropped = 2;
  core.send_event(event);
  ASSERT_TRUE(soon([&] {
    auto const s = session.status();
    return s.paused && s.controller == 17 && !s.is_controller();
  }));
  EXPECT_EQ(1, core.connections());
}

TEST(RemoteSessionPacing, ToggleWaitsForBusyAndSupersededStateReplies) {
  ScriptedCore core;
  ASSERT_NE(0, core.port());
  remote::Session session;
  core.on_busy = [&] {
    core.overrun_on_read = true;
    session.post_input({key_op(8, 5, true), key_op(8, 5, false)});
    session.post(remote::Command::kTogglePause);
  };
  session.start(scripted_options(core.port()));
  ASSERT_TRUE(session.wait_link(remote::Link::kConnected, kWaitMs));
  core.refuse_state_once = true;
  kcpc::Event event;
  event.opcode = Opcode::kEvtOverrun;
  event.dropped = 1;
  core.send_event(event);
  ASSERT_TRUE(soon([&] { return core.toggle != Opcode::kHello; }));
  EXPECT_EQ(Opcode::kRun, core.toggle.load());
  ASSERT_TRUE(soon([&] { return session.status().input_sent == 2; }));
  EXPECT_EQ(2, core.keys.load());
  EXPECT_FALSE(core.stale_key);
}

// The session acts on the pacing (decision D-B): frames faster than a paced
// core's make it SUBSCRIBE every second frame; paced frames again bring it
// back to every frame; a new connection starts at every frame.
TEST(RemoteSessionText, APortNothingEverAnsweredIsNotADisconnect) {
  remote::Status st;
  st.port = 6545;
  EXPECT_EQ("Connecting to the core on port 6545...",
            remote::link_down_text(st));
  st.link = remote::Link::kDisconnected;
  st.failures = 3;
  EXPECT_EQ(0u, remote::link_down_text(st).find(
                    "No core answers on port 6545: retrying (3)"));
  st.ever_connected = true;
  EXPECT_EQ("Disconnected from the core on port 6545: retrying (3)",
            remote::link_down_text(st));
}

TEST(RemoteSessionPacing, TheSubscriptionFollowsThePacing) {
  ScriptedCore core;
  ASSERT_NE(core.port(), 0);
  remote::Session session;
  session.start(scripted_options(core.port()));
  ASSERT_TRUE(session.wait_link(remote::Link::kConnected, kWaitMs))
      << session.status().why;
  EXPECT_EQ(session.status().interval, 1u);

  // Far more than 50 frames a second: unpaced.
  std::uint64_t frame = 1;
  ASSERT_TRUE(unpaced_until(core, frame,
                            [&] { return session.status().interval == 2; }));
  EXPECT_EQ(core.subscribes().back(), 2u);

  // Paced again, as an interval-2 subscription sees it: every 40 ms, two
  // frames on. Two good seconds restore every frame.
  for (int i = 0; i < 40 && session.status().interval != 1; ++i) {
    frame = announce(core, frame, 25, 40, 2);
  }
  EXPECT_EQ(session.status().interval, 1u);
  EXPECT_EQ(core.subscribes().back(), 1u);

  // Degraded again, then the core restarts: the new connection asks for
  // every frame first.
  ASSERT_TRUE(unpaced_until(core, frame,
                            [&] { return session.status().interval == 2; }));
  int const before = core.connections();
  core.drop_connection = true;
  ASSERT_TRUE(soon([&] {
    return core.connections() > before &&
           session.status().link == remote::Link::kConnected;
  }));
  EXPECT_EQ(session.status().interval, 1u);
  EXPECT_EQ(core.subscribes().back(), 1u);
  session.stop();
}

// A SUBSCRIBE that times out is asked again (it was a failure, not a
// refusal), after subscribe_retry_ms rather than on every pass.
TEST(RemoteSessionPacing, AFailedSubscribeIsRetried) {
  ScriptedCore core;
  ASSERT_NE(core.port(), 0);
  core.drop_subscribe_once = 2;
  remote::Session session;
  session.start(scripted_options(core.port()));
  ASSERT_TRUE(session.wait_link(remote::Link::kConnected, kWaitMs));
  std::uint64_t frame = 1;
  ASSERT_TRUE(unpaced_until(core, frame, [&] {
    return session.status().interval == 2;
  })) << "the degrade was not asked again after it timed out";
  std::vector<std::uint32_t> const asked = core.subscribes();
  ASSERT_GE(asked.size(), 3u);
  EXPECT_EQ(asked[0], 1u);
  EXPECT_EQ(asked[1], 2u);  // dropped
  EXPECT_EQ(asked[2], 2u);  // asked again, answered
  EXPECT_LE(asked.size(), 4u) << "asked on every pass";
  session.stop();
}

TEST(RemoteSessionPacing, StopInterruptsAnUnansweredHello) {
  ScriptedCore core;
  ASSERT_NE(0, core.port());
  core.silent = true;
  remote::Session session;
  remote::Options options;
  options.port = core.port();
  session.start(options);
  ASSERT_TRUE(soon([&] { return core.connections() == 1; }));
  const auto start = std::chrono::steady_clock::now();
  session.stop();
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(2));

  // If stop won before connect entered setup there is no second close
  // to interrupt HELLO. The connection must never be attempted.
  kcpc::Client client;
  kcpc::Result result;
  const std::atomic<bool> stopped{true};
  EXPECT_FALSE(client.connect(core.port(), {}, result, &stopped));
  EXPECT_EQ(kcpc::Outcome::kClosed, result.outcome);
  EXPECT_EQ(1, core.connections());

  core.silent = false;
  session.start(options);
  EXPECT_TRUE(session.wait_link(remote::Link::kConnected, kWaitMs));
}

// A core that accepts and then stops answering (frozen, not paused: a paused
// core still answers PING) is seen as gone within the keepalive timeout.
TEST(RemoteSessionPacing, ACoreThatStopsAnsweringIsDisconnected) {
  ScriptedCore core;
  ASSERT_NE(core.port(), 0);
  remote::Options o = scripted_options(core.port());
  o.keepalive_ms = 100;
  o.keepalive_timeout_ms = 2000;
  remote::Session session;
  session.start(o);
  ASSERT_TRUE(session.wait_link(remote::Link::kConnected, kWaitMs));
  core.silent = true;
  auto const t0 = std::chrono::steady_clock::now();
  remote::Status seen;
  ASSERT_TRUE(session.wait_link(remote::Link::kDisconnected, kWaitMs, &seen));
  EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(5));
  EXPECT_NE(seen.why.find("stopped answering"), std::string::npos) << seen.why;
  session.stop();
}

TEST(RemoteSessionPacing, APortThatIsNoCoresBinaryPortIsSaid) {
  // A listener that answers in another protocol, as the text IPC would.
  ASSERT_TRUE(net::startup());
  net::ListenResult const other = net::listen_ipv4("127.0.0.1", 0, 4);
  ASSERT_EQ(other.status, net::ListenStatus::kOk);
  std::atomic<bool> stop{false};
  std::thread answering([&] {
    std::string const text = "ERR 400 this is not the binary protocol\n";
    while (!stop) {
      if (!net::wait_readable(other.socket, 20)) continue;
      net::Socket const s = net::accept_client(other.socket);
      if (s == net::kInvalidSocket) continue;
      net::wait_readable(s, 1000);
      net::send_some(s, reinterpret_cast<const std::uint8_t*>(text.data()),
                     text.size());
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      net::close_socket(s);
    }
  });
  remote::Options o;
  o.port = other.port;
  remote::Session session;
  session.start(o);
  remote::Status seen;
  EXPECT_TRUE(session.wait_link(remote::Link::kDisconnected, kWaitMs, &seen));
  EXPECT_NE(seen.why.find("ports.binary"), std::string::npos) << seen.why;
  session.stop();
  stop = true;
  answering.join();
  net::close_socket(other.socket);
  net::cleanup();
}

// The defaults a --connect frontend runs with: a frozen loopback core is
// noticed in seconds, not the client's general 40.
TEST(RemoteSessionPacing, TheKeepaliveIsShortForALoopbackCore) {
  remote::Options const o;
  EXPECT_LE(o.keepalive_ms, 2000);
  EXPECT_LE(o.keepalive_timeout_ms, 6000);
}
