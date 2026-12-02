// konCePCja — a --connect frontend's session (beads-3sp.3) against the real
// kcpc::Server with the fake machine of kcpc_fake_machine.h, and a frame ring
// of the test's own: the connection, control (decision D-H), pause and run,
// the frames handed to the window, and a core that goes away (decision D-G).

#include "remote_session.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "kcpc/fb_ring.h"
#include "kcpc/kcpc_client.h"
#include "kcpc/kcpc_server.h"
#include "kcpc_fake_machine.h"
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
    c.pid = 4242;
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
    std::string const ring = shm::os_name(ring_base_);
    c.fb_info = [this, ring](kcpc::FbInfo& info) {
      info.width = kWidth;
      info.height = kHeight;
      info.stride = kStride;
      if (with_ring_) {
        info.transport = kcpc::kFbTransportShm;
        info.shm_name = ring;
      }
      return Status::kOk;
    };
    return server_.start(c);
  }

  void start_session() {
    remote::Options o;
    o.port = server_.port();
    o.client_name = "remote_session_test";
    o.sink = sink_.fn();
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
  bool with_ring_ = true;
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
  EXPECT_EQ(st.core_pid, 4242u);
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
  server_.stop();
  ASSERT_TRUE(session_.wait_link(remote::Link::kDisconnected, kWaitMs));
  remote::Status st = session_.status();
  EXPECT_FALSE(st.why.empty());
  EXPECT_EQ(st.client_id, 0u);
  // Nothing waits on a core that is not there.
  EXPECT_EQ(session_.call(remote::Command::kPause, kWaitMs).outcome,
            kcpc::Outcome::kClosed);
  EXPECT_TRUE(soon([&] { return session_.status().failures >= 1; }));

  // The same port again (decision D-G). Another test_runner may have taken
  // it in the meantime: then there is nothing to reconnect to here.
  if (!start_server(port, 1)) {
    GTEST_SKIP() << "port " << port << " was taken by someone else";
  }
  ASSERT_TRUE(session_.wait_link(remote::Link::kConnected, kWaitMs))
      << session_.status().why;
  EXPECT_TRUE(session_.status().is_controller());
  EXPECT_EQ(session_.status().failures, 0);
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
