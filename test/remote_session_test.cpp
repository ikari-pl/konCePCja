// konCePCja — a --connect frontend's session (beads-3sp.3) against the real
// kcpc::Server with the fake machine of kcpc_fake_machine.h, and a frame ring
// of the test's own: the connection, control (decision D-H), pause and run,
// the frames handed to the window, and a core that goes away (decision D-G).

#include "remote_session.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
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
#include "net_socket.h"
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

// Polls `done` every 5 ms for up to 5 s.
bool soon(const std::function<bool()>& done) {
  auto const deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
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

  remote::FrameSink fn() {
    return [this](const std::uint8_t* rgb, int w, int h) {
      std::scoped_lock const lock(mutex);
      last.assign(rgb, rgb + (std::size_t{3} * w * h));
      buffers.push_back(rgb);
      width = w;
      height = h;
    };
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
        run_.runs.fetch_add(1);
        run_.last_cause = cause;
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
                     int ring_retry_ms = 1000) {
    remote::Options o;
    o.ring_retry_ms = ring_retry_ms;
    o.port = server_.port();
    o.client_name = "remote_session_test";
    o.sink = sink_.fn();
    o.after_run_state_reply = std::move(after_reply);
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
    ASSERT_TRUE(soon([&] { return sink_.count() == n; })) << "frame " << +n;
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
  EXPECT_EQ(run_.last_cause.client, me);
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
  if (!start_server(port, 1)) {
    GTEST_SKIP() << "port " << port << " was taken by someone else";
  }
  ASSERT_TRUE(soon([&] {
    remote::Status const st = session_.status();
    return st.link == remote::Link::kConnected && st.core_pid == pid_;
  })) << session_.status().why;
  EXPECT_NE(pid_, first);
  EXPECT_TRUE(session_.status().is_controller());
  EXPECT_EQ(session_.status().failures, 0);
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
  ASSERT_TRUE(soon([&] { return sink_.count() == 1; }));
  std::scoped_lock const lock(sink_.mutex);
  EXPECT_EQ(sink_.last, frame_pixels(5));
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

  // Pushes EVT_FRAME for `frame` to the connection, if there is one.
  void frame(std::uint64_t frame) {
    kcpc::Event e;
    e.opcode = Opcode::kEvtFrame;
    e.frame = frame;
    std::scoped_lock const lock(mutex_);
    if (peer_ == net::kInvalidSocket || silent.load()) return;
    kcpc_test::send_all(
        peer_,
        kcpc::encode_frame(kcpc::Kind::kEvent,
                           static_cast<std::uint16_t>(Opcode::kEvtFrame),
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
        state.controller = kClientId;
        kcpc::write_run_state(w, state);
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
  o.call_timeout_ms = 300;
  o.subscribe_retry_ms = 200;
  return o;
}

}  // namespace

// The session acts on the pacing (decision D-B): frames faster than a paced
// core's make it SUBSCRIBE every second frame; paced frames again bring it
// back to every frame; a new connection starts at every frame.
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

// A core that accepts and then stops answering (frozen, not paused: a paused
// core still answers PING) is seen as gone within the keepalive timeout.
TEST(RemoteSessionPacing, ACoreThatStopsAnsweringIsDisconnected) {
  ScriptedCore core;
  ASSERT_NE(core.port(), 0);
  remote::Options o = scripted_options(core.port());
  o.keepalive_ms = 100;
  o.keepalive_timeout_ms = 400;
  remote::Session session;
  session.start(o);
  ASSERT_TRUE(session.wait_link(remote::Link::kConnected, kWaitMs));
  core.silent = true;
  auto const t0 = std::chrono::steady_clock::now();
  remote::Status seen;
  ASSERT_TRUE(session.wait_link(remote::Link::kDisconnected, kWaitMs, &seen));
  EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(3));
  EXPECT_FALSE(seen.why.empty());
  session.stop();
}

// The defaults a --connect frontend runs with: a frozen loopback core is
// noticed in seconds, not the client's general 40.
TEST(RemoteSessionPacing, TheKeepaliveIsShortForALoopbackCore) {
  remote::Options const o;
  EXPECT_LE(o.keepalive_ms, 2000);
  EXPECT_LE(o.keepalive_timeout_ms, 6000);
}
