// konCePCja — tests for the C++ KCPC client and the frame-ring reader
// (beads-3sp.1).
//
// The client runs against the real kcpc::Server over loopback, with the fake
// machine of kcpc_server_test.cpp (kcpc_fake_machine.h): every reply the
// client parses was written by the server's own code. The ring reader reads
// frames an FbRingWriter wrote into a region of the test's own.

#include "kcpc/kcpc_client.h"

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
#include "kcpc/fb_ring_reader.h"
#include "kcpc/kcpc_proto.h"
#include "kcpc/kcpc_server.h"
#include "kcpc_fake_machine.h"
#include "kcpc_test_wire.h"
#include "net_socket.h"
#include "shm_region.h"
#include "startup_manifest.h"

namespace {

using kcpc::Opcode;
using kcpc::Outcome;
using kcpc::Status;
using kcpc_fake::FakeBreakpoints;
using kcpc_fake::FakeDevtools;
using kcpc_fake::FakeInput;
using kcpc_fake::FakeMedia;
using kcpc_fake::FakeReads;
using kcpc_fake::FakeRun;
using kcpc_fake::FakeWrites;

// Away from 6545 and from kcpc_server_test's range, wide so two test_runners
// at once (another worktree) do not collide. Each test connects only to the
// port its own server bound.
constexpr int kTestBasePort = 47645;
constexpr int kTestProbeCount = 40;
// Ports no test and no server probe (the servers use kTestBasePort and the 80
// above it; the silent peer 40 above that), where a connect is refused.
constexpr int kRefusedBasePort = 47800;
constexpr int kRefusedPortCount = 100;

// A controller with a long call timeout: a test that holds a request on
// purpose times the holding itself.
kcpc::ClientOptions controller_options() {
  kcpc::ClientOptions options;
  options.role = kcpc::Role::kController;
  options.call_timeout_ms = 20000;
  return options;
}

// A port that nothing in the test suite listens on, for a connect that has to
// be refused. A stopped server's port will not do: every test_runner probes
// the same range, so another one can take the port the moment it is let go
// and answer HELLO (beads-awvh). Nobody binds this range, and the test never
// does either, so two test_runners cannot meet on it. Starts at a random
// port, and skips one that something accepts on.
int refused_port() {
  net::startup();
  static std::atomic<unsigned> next{std::random_device{}()};
  int port = 0;
  for (int i = 0; i < kRefusedPortCount && port == 0; ++i) {
    int const candidate =
        kRefusedBasePort +
        static_cast<int>(next.fetch_add(1, std::memory_order_relaxed) %
                         kRefusedPortCount);
    net::Socket const s = net::connect_loopback(candidate, 500);
    if (s == net::kInvalidSocket) {
      port = candidate;
    } else {
      net::close_socket(s);
    }
  }
  net::cleanup();
  return port;
}

class KcpcClientTest : public ::testing::Test {
 protected:
  void SetUp() override { start_with(nullptr); }

  // (Re)starts the server with every group of callbacks, as the core has,
  // then lets `tweak` change the config.
  void start_with(const std::function<void(kcpc::ServerConfig&)>& tweak) {
    server_.stop();
    kcpc::ServerConfig c;
    c.base_port = kTestBasePort;
    c.probe_count = kTestProbeCount;
    c.server_version = "v0.0.0-client-test";
    c.pid = 4242;
    c.machine_info = [](kcpc::MachineInfo& info) {
      info = kcpc_fake::fake_machine();
      return Status::kOk;
    };
    reads_.attach(c);
    writes_.attach(c);
    run_.attach(c, server_);
    breakpoints_.attach(c, server_);
    input_.attach(c);
    devtools_.attach(c, server_);
    media_.attach(c, server_);
    if (tweak) tweak(c);
    ASSERT_TRUE(server_.start(c));
  }

  void TearDown() override { server_.stop(); }

  // A client connected with HELLO.
  std::unique_ptr<kcpc::Client> join(kcpc::Role role,
                                     kcpc::EventFn on_event = nullptr) {
    kcpc::ClientOptions options;
    options.role = role;
    options.on_event = std::move(on_event);
    return join_with(options);
  }

  std::unique_ptr<kcpc::Client> join_with(kcpc::ClientOptions options) {
    auto client = std::make_unique<kcpc::Client>();
    options.name = "kcpc_client_test";
    kcpc::Result result;
    EXPECT_TRUE(client->connect(server_.port(), options, result))
        << result.message;
    return client;
  }

  // Polls `done` every 10 ms for up to 5 s.
  static bool soon(const std::function<bool()>& done) {
    auto const deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done()) {
      if (std::chrono::steady_clock::now() >= deadline) return false;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return true;
  }

  // The next queued EVT_CONTROL_CHANGED with this reason; the events
  // before it are dropped.
  static bool wait_control(kcpc::Client& client, std::uint8_t reason,
                           kcpc::ClientEvent& out) {
    while (client.next_event(out, 5000)) {
      if (out.event.opcode == Opcode::kEvtControlChanged &&
          out.event.reason == reason) {
        return true;
      }
    }
    return false;
  }

  kcpc::Server server_;
  FakeReads reads_;
  FakeWrites writes_;
  FakeRun run_;
  FakeBreakpoints breakpoints_;
  FakeInput input_;
  FakeDevtools devtools_;
  FakeMedia media_;
};

}  // namespace

TEST_F(KcpcClientTest, HelloReportsTheServerItsCapsAndTheRole) {
  auto first = join(kcpc::Role::kController);
  auto second = join(kcpc::Role::kController);
  const kcpc::HelloReply& hello = first->hello();
  EXPECT_EQ(hello.server_version, "v0.0.0-client-test");
  EXPECT_EQ(hello.pid, 4242U);
  EXPECT_EQ(hello.caps, kcpc::kServerCaps);
  EXPECT_EQ(hello.machine.model, kcpc_fake::fake_machine().model);
  EXPECT_NE(hello.client_id, 0U);
  EXPECT_NE(second->client_id(), hello.client_id);
  // Control goes to whoever asked first; HELLO never takes it away.
  EXPECT_TRUE(first->is_controller());
  EXPECT_FALSE(second->is_controller());
  EXPECT_EQ(server_.controller(), hello.client_id);
}

TEST_F(KcpcClientTest, NoServerIsAClosedResult) {
  int const port = refused_port();
  ASSERT_NE(port, 0) << "every port in the refused range accepts";
  kcpc::Client client;
  kcpc::Result result;
  EXPECT_FALSE(client.connect(port, kcpc::ClientOptions{}, result));
  EXPECT_EQ(result.outcome, Outcome::kClosed);
  EXPECT_FALSE(client.connected());
  kcpc::Stamp stamp;
  EXPECT_EQ(client.pause(stamp).outcome, Outcome::kClosed);
}

TEST_F(KcpcClientTest, RegsGetReadsTheStampAndTheBlock) {
  auto client = join(kcpc::Role::kObserver);
  kcpc::Stamp stamp;
  kcpc::Regs regs;
  ASSERT_TRUE(client->regs_get(stamp, regs).ok());
  EXPECT_EQ(stamp.frame, 77U);
  EXPECT_TRUE(stamp.paused);
  kcpc::Regs const want = FakeReads::regs();
  EXPECT_EQ(regs.af, want.af);
  EXPECT_EQ(regs.pc, want.pc);
  EXPECT_EQ(regs.hl_alt, want.hl_alt);
  EXPECT_EQ(regs.im, want.im);
  EXPECT_EQ(regs.halt, want.halt);
}

TEST_F(KcpcClientTest, MemReadOf64KiBIsOneReply) {
  auto client = join(kcpc::Role::kObserver);
  kcpc::MemReadRequest request;
  request.space = static_cast<std::uint8_t>(kcpc::MemSpace::kCpu);
  request.len = FakeReads::kSize;
  kcpc::Stamp stamp;
  std::vector<std::uint8_t> data;
  ASSERT_TRUE(client->mem_read(request, stamp, data).ok());
  EXPECT_EQ(reads_.mem_reads.load(), 1);
  EXPECT_EQ(stamp.frame, 79U);
  EXPECT_EQ(data, reads_.memory);
}

// The server keeps an event a request caused behind that request's reply.
// To test the keeping and not a race, the fake machine's PAUSE posts its stop
// and then waits until a second client has seen a marker posted after it:
// the fan-out thread hands events to every connection in order, so by then
// the stop is at the controller's connection, with no reply to follow yet.
TEST_F(KcpcClientTest, AStopIsDeliveredInOrderAfterTheReplyThatCausedIt) {
  std::mutex mutex;
  std::condition_variable cv;
  std::vector<std::string> seen;
  std::uint32_t stop_cause = 0;
  auto client = join(kcpc::Role::kController, [&](const kcpc::ClientEvent& e) {
    if (e.event.opcode != Opcode::kEvtStopped) return;
    std::scoped_lock const lock(mutex);
    seen.emplace_back("EVT_STOPPED");
    stop_cause = e.event.cause_request;
    cv.notify_all();
  });
  kcpc::Subscription accepted;
  ASSERT_TRUE(
      client->subscribe(kcpc::Subscription{kcpc::kEventClassRun, 0}, accepted)
          .ok());
  auto witness = join(kcpc::Role::kObserver);
  ASSERT_TRUE(
      witness->subscribe(kcpc::Subscription{kcpc::kEventClassRun, 0}, accepted)
          .ok());
  run_.post_from_request = true;
  run_.after_post = [&] {
    kcpc::Event marker;
    marker.opcode = Opcode::kEvtResumed;
    marker.frame = 999;
    server_.post(marker);
    kcpc::ClientEvent e;
    while (witness->next_event(e, 5000)) {
      if (e.event.opcode == Opcode::kEvtResumed && e.event.frame == 999) return;
    }
    ADD_FAILURE() << "the witness never saw the marker";
  };
  std::uint32_t const id =
      client->send(Opcode::kPause, {}, [&](const kcpc::Reply& reply) {
        std::scoped_lock const lock(mutex);
        EXPECT_TRUE(reply.ok());
        seen.emplace_back("PAUSE reply");
        cv.notify_all();
      });
  ASSERT_NE(id, 0U);
  std::unique_lock lock(mutex);
  ASSERT_TRUE(cv.wait_for(lock, std::chrono::seconds(5),
                          [&] { return seen.size() == 2; }));
  EXPECT_EQ(seen, (std::vector<std::string>{"PAUSE reply", "EVT_STOPPED"}));
  EXPECT_EQ(stop_cause, id);
  lock.unlock();
  run_.after_post = nullptr;
}

// The same order on the queue path: a blocking PAUSE returns, and the stop
// it caused is the next event, after it.
TEST_F(KcpcClientTest, ABlockingPauseIsFollowedByItsStopOnTheQueue) {
  auto client = join(kcpc::Role::kController);
  kcpc::Subscription accepted;
  ASSERT_TRUE(
      client->subscribe(kcpc::Subscription{kcpc::kEventClassRun, 0}, accepted)
          .ok());
  auto witness = join(kcpc::Role::kObserver);
  ASSERT_TRUE(
      witness->subscribe(kcpc::Subscription{kcpc::kEventClassRun, 0}, accepted)
          .ok());
  run_.post_from_request = true;
  run_.after_post = [&] {
    kcpc::Event marker;
    marker.opcode = Opcode::kEvtResumed;
    marker.frame = 999;
    server_.post(marker);
    kcpc::ClientEvent e;
    while (witness->next_event(e, 5000)) {
      if (e.event.opcode == Opcode::kEvtResumed && e.event.frame == 999) return;
    }
    ADD_FAILURE() << "the witness never saw the marker";
  };
  kcpc::Stamp stamp;
  ASSERT_TRUE(client->pause(stamp).ok());
  EXPECT_EQ(stamp.frame, 56U);
  // The stop is on the queue after the reply (behind the control change of
  // the client's own HELLO, which came before either).
  kcpc::ClientEvent stopped;
  bool seen = false;
  while (!seen && client->next_event(stopped, 5000)) {
    seen = stopped.event.opcode == Opcode::kEvtStopped;
  }
  ASSERT_TRUE(seen);
  EXPECT_EQ(stopped.event.cause_client, client->client_id());
  EXPECT_EQ(stopped.event.frame, 56U);
  run_.after_post = nullptr;
}

TEST_F(KcpcClientTest, QueuedEventsKeepTheirConnectionSequence) {
  // An observer: a controller's HELLO is itself announced to it.
  auto client = join(kcpc::Role::kObserver);
  kcpc::Subscription accepted;
  ASSERT_TRUE(
      client->subscribe(kcpc::Subscription{kcpc::kEventClassAll, 0}, accepted)
          .ok());
  EXPECT_EQ(accepted.classes, kcpc::kEventClassAll);
  for (std::uint64_t frame = 1; frame <= 3; ++frame) {
    kcpc::Event e;
    e.opcode = Opcode::kEvtResumed;
    e.frame = frame;
    server_.post(e);
  }
  for (std::uint32_t n = 1; n <= 3; ++n) {
    kcpc::ClientEvent event;
    ASSERT_TRUE(client->next_event(event, 5000));
    EXPECT_EQ(event.seq, n);
    EXPECT_EQ(event.event.opcode, Opcode::kEvtResumed);
    EXPECT_EQ(event.event.frame, n);
  }
  kcpc::ClientEvent none;
  EXPECT_FALSE(client->next_event(none, 50));
}

TEST_F(KcpcClientTest, AForcedTakeoverDemotesTheClient) {
  auto first = join(kcpc::Role::kController);
  auto second = join(kcpc::Role::kObserver);
  ASSERT_TRUE(first->is_controller());

  kcpc::ControlReply reply;
  ASSERT_TRUE(second->acquire_control(false, reply).ok());
  EXPECT_EQ(reply.role, kcpc::Role::kObserver);
  EXPECT_EQ(reply.controller, first->client_id());
  ASSERT_TRUE(second->acquire_control(true, reply).ok());
  EXPECT_EQ(reply.role, kcpc::Role::kController);
  EXPECT_TRUE(second->is_controller());

  kcpc::ClientEvent event;
  ASSERT_TRUE(wait_control(*first, kcpc::kControlTaken, event));
  EXPECT_EQ(event.event.controller, second->client_id());
  EXPECT_EQ(event.event.previous, first->client_id());
  EXPECT_FALSE(first->is_controller());
  EXPECT_EQ(first->controller(), second->client_id());

  kcpc::Stamp stamp;
  kcpc::Result const refused = first->pause(stamp);
  EXPECT_EQ(refused.outcome, Outcome::kReplied);
  EXPECT_EQ(refused.status, Status::kNotController);
  EXPECT_EQ(run_.pauses.load(), 0);
  EXPECT_TRUE(second->pause(stamp).ok());
  EXPECT_EQ(run_.pauses.load(), 1);
}

TEST_F(KcpcClientTest, ATimedOutCallLeavesTheConnectionUsable) {
  std::atomic<bool> release{false};
  start_with([&](kcpc::ServerConfig& c) {
    c.reset = [&](const kcpc::Cause&, bool, kcpc::Stamp& stamp) {
      while (!release.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      stamp = {1, false};
      return Status::kOk;
    };
  });
  kcpc::ClientOptions options;
  options.role = kcpc::Role::kController;
  // For the connection and the last request too, on a busy machine.
  options.call_timeout_ms = 2000;
  kcpc::Client client;
  kcpc::Result result;
  ASSERT_TRUE(client.connect(server_.port(), options, result));
  kcpc::Stamp stamp;
  EXPECT_EQ(client.reset(false, stamp).outcome, Outcome::kTimeout);
  release = true;
  // The late reply is dropped; the next request gets its own.
  kcpc::Regs regs;
  kcpc::Result const r = client.regs_get(stamp, regs);
  EXPECT_TRUE(r.ok()) << r.message;
  EXPECT_EQ(regs.pc, FakeReads::regs().pc);
}

// Every typed request reaches the machine with what was asked and reads back
// what the server answered: a request or reply laid out differently from the
// server's codec fails here.
TEST_F(KcpcClientTest, EveryTypedRequestRoundTrips) {
  auto client = join(kcpc::Role::kController);
  kcpc::Stamp stamp;

  EXPECT_TRUE(client->ping().ok());
  kcpc::MachineInfo info;
  ASSERT_TRUE(client->machine_info(info).ok());
  EXPECT_EQ(info.rom_slots, kcpc_fake::fake_machine().rom_slots);
  kcpc::RunState state;
  ASSERT_TRUE(client->run_state(state).ok());
  EXPECT_EQ(state.stamp.frame, 55U);
  EXPECT_EQ(state.controller, client->client_id());
  ASSERT_TRUE(client->pause(stamp).ok());
  EXPECT_EQ(stamp.frame, 56U);
  ASSERT_TRUE(client->run(stamp).ok());
  EXPECT_EQ(stamp.frame, 57U);
  ASSERT_TRUE(client->reset(true, stamp).ok());
  EXPECT_TRUE(run_.last().stay_paused);
  kcpc::StepRequest step;
  step.mode = static_cast<std::uint8_t>(kcpc::StepMode::kTo);
  step.addr = 0x4321;
  std::uint32_t step_id = 0;
  ASSERT_TRUE(client->step(step, step_id).ok());
  EXPECT_EQ(run_.last().step.addr, 0x4321);
  EXPECT_EQ(run_.last().cause.request, step_id);

  kcpc::RegsSetRequest set;
  set.mask = 1U << 3;  // HL
  set.regs.hl = 0xBEEF;
  kcpc::Regs after;
  ASSERT_TRUE(client->regs_set(set, stamp, after).ok());
  EXPECT_EQ(writes_.last().mask, set.mask);
  EXPECT_EQ(after.hl, 0xBEEF);
  kcpc::MemInfo mem;
  ASSERT_TRUE(client->mem_info(mem).ok());
  EXPECT_EQ(mem.upper_rom, 7);
  kcpc::MemWriteRequest write;
  write.space = static_cast<std::uint8_t>(kcpc::MemSpace::kCpuRam);
  write.addr = 0x4000;
  std::uint8_t const bytes[] = {1, 2, 3};
  ASSERT_TRUE(client->mem_write(write, bytes, sizeof bytes, stamp).ok());
  EXPECT_EQ(writes_.last().written, (std::vector<std::uint8_t>{1, 2, 3}));
  EXPECT_EQ(stamp.frame, 91U);

  std::uint64_t generation = 0;
  kcpc::BpEntry bp;
  bp.addr = 0x1234;
  bp.condition = "a == 1";
  ASSERT_TRUE(client->bp_add(bp, generation).ok());
  EXPECT_EQ(generation, 41U);
  std::vector<kcpc::BpEntry> entries;
  ASSERT_TRUE(client->bp_list(generation, entries).ok());
  ASSERT_EQ(entries.size(), 1U);
  EXPECT_EQ(entries[0].condition, "a == 1");
  kcpc::BpDelRequest del;
  del.addr = 0x1234;
  ASSERT_TRUE(client->bp_del(del, generation).ok());
  EXPECT_EQ(breakpoints_.last().del.addr, 0x1234);
  ASSERT_TRUE(client->bp_clear(kcpc::kBpKindAll, generation).ok());
  EXPECT_EQ(breakpoints_.last().clear_kind, kcpc::kBpKindAll);

  ASSERT_TRUE(client->key(kcpc::KeyRequest{8, 5, 1}).ok());
  kcpc::KeyMatrix rows{};
  ASSERT_TRUE(client->input_state(rows).ok());
  EXPECT_EQ(rows[8], 0xFF & ~(1U << 5));
  ASSERT_TRUE(client->keys_release().ok());
  EXPECT_EQ(input_.row(8), 0xFF);
  std::uint32_t pending = 0;
  ASSERT_TRUE(client->text("run\"", pending).ok());
  EXPECT_EQ(pending, 4U);
  ASSERT_TRUE(client->text("ab", pending, kcpc::kTextFlagReplace).ok());
  EXPECT_EQ(pending, 2U);
  kcpc::MouseRequest mouse;
  mouse.dx = -3;
  mouse.dy = 4;
  mouse.buttons = kcpc::kMouseButtonLeft;
  mouse.flags = kcpc::kMouseFlagButtons;
  ASSERT_TRUE(client->mouse(mouse).ok());
  EXPECT_EQ(input_.buttons(), kcpc::kMouseButtonLeft);
  kcpc::GunRequest gun;
  gun.trigger = 1;
  gun.flags = kcpc::kGunFlagTrigger;
  ASSERT_TRUE(client->gun(gun).ok());
  EXPECT_TRUE(input_.pulled());

  kcpc::ChipState chip;
  std::uint16_t layout = 0;
  kcpc::ScopeReply scope;
  ASSERT_TRUE(client->scope_read({}, scope).ok());
  ASSERT_EQ(1u, scope.wave.size());
  EXPECT_EQ(31, scope.wave.front());
  ASSERT_TRUE(client->scope_read({kcpc::Scope::kTape}, scope).ok());
  EXPECT_EQ(1u, scope.deck.blocks);
  EXPECT_EQ(scope.deck.blocks, scope.deck.block);
  ASSERT_TRUE(client->chip_get(kcpc::Chip::kAsic, chip, layout).ok());
  EXPECT_EQ(layout, kcpc::kChipLayoutAsic);
  EXPECT_EQ(chip.stamp.frame, 77U);
  ASSERT_TRUE(client->sym_add(kcpc::Symbol{0x4000, "main"}, generation).ok());
  EXPECT_EQ(generation, 11U);
  std::uint32_t loaded = 0;
  ASSERT_TRUE(client->sym_load("game.sym", generation, loaded).ok());
  EXPECT_EQ(loaded, 2U);
  std::vector<kcpc::Symbol> symbols;
  ASSERT_TRUE(client->sym_list(generation, symbols).ok());
  ASSERT_EQ(symbols.size(), 3U);
  EXPECT_EQ(symbols[0].name, "main");
  ASSERT_TRUE(client->sym_del("main", generation).ok());
  EXPECT_EQ(client->sym_del("main", generation).status, Status::kNotFound);
  kcpc::FbInfo fb;
  ASSERT_TRUE(client->fb_info(fb).ok());
  EXPECT_EQ(fb.stride, 2304U);
  EXPECT_EQ(fb.shm_name, "/kcpc-fb-4242");

  kcpc::MediaInsertRequest insert;
  insert.slot = static_cast<std::uint8_t>(kcpc::MediaSlot::kTape);
  insert.path = "game.cdt";
  ASSERT_TRUE(client->media_insert(insert, generation).ok());
  EXPECT_EQ(generation, 41U);
  kcpc::MediaInfo media;
  ASSERT_TRUE(client->media_info(kcpc::MediaSlot::kTape, media).ok());
  EXPECT_EQ(media.path, "game.cdt");
  EXPECT_EQ(media.tape.blocks, 3U);
  EXPECT_EQ(media.cart.block, 0) << "the tape slot carries no cart tail";
  kcpc::MediaInfo cart_media;
  ASSERT_TRUE(client->media_info(kcpc::MediaSlot::kCartridge, cart_media).ok());
  EXPECT_EQ(cart_media.cart.block, 1) << "the cartridge tail is parsed";
  EXPECT_EQ(cart_media.cart.banks, 96);
  EXPECT_EQ(cart_media.tape.block, 0U);
  kcpc::TapeState tape;
  ASSERT_TRUE(
      client
          ->tape_control(
              kcpc::TapeControlRequest{
                  static_cast<std::uint8_t>(kcpc::TapeAction::kSeek), 2},
              tape)
          .ok());
  EXPECT_EQ(tape.block, 2U);
  kcpc::MediaEjected ejected;
  ASSERT_TRUE(client->media_eject(kcpc::MediaSlot::kTape, ejected).ok());
  EXPECT_EQ(ejected.generation, 42U);
  EXPECT_EQ(ejected.saved_as, "game.cdt.saved");
  EXPECT_EQ(ejected.flags, kcpc::kMediaEjectUnsaved);
  ASSERT_TRUE(client->snapshot_save("state.sna", stamp).ok());
  EXPECT_EQ(stamp.frame, 500U);
  kcpc::Result const missing =
      client->snapshot_save("/nowhere/state.sna", stamp);
  EXPECT_EQ(missing.status, Status::kNotFound);
  EXPECT_EQ(missing.message, "no such directory");
  ASSERT_TRUE(client
                  ->snapshot_load(
                      kcpc::SnapshotLoadRequest{kcpc::kSnapshotFlagStayPaused,
                                                "state.sna"},
                      stamp)
                  .ok());
  EXPECT_TRUE(stamp.paused);
  kcpc::ConfigEffect effect = kcpc::ConfigEffect::kNow;
  ASSERT_TRUE(
      client->config_set(kcpc::ConfigSetRequest{"model", "3"}, effect).ok());
  EXPECT_EQ(effect, kcpc::ConfigEffect::kStaged);
  kcpc::ConfigValue value;
  ASSERT_TRUE(client->config_get("model", value).ok());
  EXPECT_EQ(value.value, "2");
  EXPECT_TRUE(value.has_pending);
  EXPECT_EQ(value.pending, "3");
  ASSERT_TRUE(client->config_apply(stamp).ok());
  EXPECT_EQ(stamp.frame, 900U);

  kcpc::ControlReply control;
  ASSERT_TRUE(client->release_control(control).ok());
  EXPECT_EQ(control.controller, 0U);
  EXPECT_FALSE(client->is_controller());
}

TEST_F(KcpcClientTest, AQuietControllerIsKeptAliveByPing) {
  // Ten PINGs to one timeout: with 600 ms a loaded machine could keep the
  // client's reader thread waiting for that long, a real silence.
  start_with(
      [](kcpc::ServerConfig& c) { c.controller_idle_timeout_ms = 1500; });
  kcpc::ClientOptions options;
  options.role = kcpc::Role::kController;
  options.keepalive_ms = 150;
  kcpc::Client client;
  kcpc::Result result;
  ASSERT_TRUE(client.connect(server_.port(), options, result))
      << result.message;
  std::this_thread::sleep_for(std::chrono::milliseconds(2500));
  EXPECT_TRUE(client.connected())
      << "close status " << static_cast<int>(client.close_status());
  EXPECT_TRUE(client.is_controller());
  EXPECT_TRUE(client.ping().ok());

  // Without it the same silence ends the connection.
  kcpc::ControlReply released;
  ASSERT_TRUE(client.release_control(released).ok());
  options.keepalive_ms = 0;
  kcpc::Client quiet;
  ASSERT_TRUE(quiet.connect(server_.port(), options, result)) << result.message;
  ASSERT_TRUE(quiet.is_controller());
  auto const deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (quiet.connected() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  EXPECT_FALSE(quiet.connected());
  EXPECT_EQ(quiet.close_status(), Status::kIdleTimeout);
  // The role went with the connection.
  EXPECT_FALSE(quiet.is_controller());
  EXPECT_EQ(quiet.controller(), 0U);
}

// beads-9kj2: events on a connection start after its HELLO. A change of
// control the fan-out thread had not sent anywhere yet when a client joined
// happened before it joined: its HELLO reply already says who has control,
// and the event must not follow it and undo that. It once did: the client
// that had just been granted control by HELLO read "control is free" next,
// and is_controller() was false until the event of its own grant came.
TEST_F(KcpcClientTest, AClientIsNotToldOfAControlChangeFromBeforeItsHello) {
  // Holds the fan-out thread inside the EVT_MEDIA_CHANGED it is sending, so
  // what is posted meanwhile waits in the ring: a slow fan-out, on purpose.
  struct Gate {
    std::mutex m;
    std::condition_variable cv;
    bool hold = true;
    bool inside = false;
    void open() {
      {
        std::scoped_lock const lock(m);
        hold = false;
      }
      cv.notify_all();
    }
  };
  auto gate = std::make_shared<Gate>();
  start_with([gate](kcpc::ServerConfig& c) {
    c.media_state = [gate, inner = c.media_state](std::uint8_t slot,
                                                  kcpc::MediaNote& note) {
      {
        std::unique_lock lock(gate->m);
        gate->inside = true;
        gate->cv.notify_all();
        gate->cv.wait(lock, [&] { return !gate->hold; });
      }
      if (inner) inner(slot, note);
    };
  });
  // Whatever fails below, the fan-out thread is let go, or stop() waits on it.
  struct Opener {
    std::shared_ptr<Gate> gate;
    ~Opener() { gate->open(); }
  } const opener{gate};

  auto first = join_with(controller_options());
  ASSERT_TRUE(first->is_controller());

  kcpc::Event media;
  media.opcode = Opcode::kEvtMediaChanged;
  server_.post(media);
  {
    std::unique_lock lock(gate->m);
    ASSERT_TRUE(gate->cv.wait_for(lock, std::chrono::seconds(5),
                                  [&] { return gate->inside; }));
  }
  // Posted while the fan-out thread is held: it waits behind the media event.
  kcpc::ControlReply released;
  ASSERT_TRUE(first->release_control(released).ok());

  kcpc::Client quiet;
  kcpc::Result result;
  ASSERT_TRUE(quiet.connect(server_.port(), controller_options(), result));
  ASSERT_TRUE(quiet.is_controller());

  gate->open();
  // The first event this client hears is the grant its own HELLO made, not
  // the release before it.
  kcpc::ClientEvent event;
  ASSERT_TRUE(quiet.next_event(event, 5000));
  EXPECT_EQ(event.event.opcode, Opcode::kEvtControlChanged);
  EXPECT_EQ(event.event.controller, quiet.client_id());
  EXPECT_EQ(event.event.previous, 0U);
  EXPECT_EQ(event.event.reason, kcpc::kControlAcquired);
  EXPECT_EQ(event.seq, 1U);
  EXPECT_TRUE(quiet.is_controller());
}

// A refusal the server sends as ERROR (id 0) ends the HELLO with kClosed; the
// server's status is in the result all the same, not just in close_status().
TEST_F(KcpcClientTest, AClientBeyondTheLimitIsRefusedWithTooManyClients) {
  start_with([](kcpc::ServerConfig& c) { c.max_clients = 1; });
  auto first = join(kcpc::Role::kObserver);
  kcpc::Client second;
  kcpc::Result result;
  EXPECT_FALSE(second.connect(server_.port(), kcpc::ClientOptions{}, result));
  EXPECT_EQ(result.outcome, Outcome::kClosed);
  EXPECT_EQ(result.status, Status::kTooManyClients);
  EXPECT_EQ(second.close_status(), Status::kTooManyClients);
  EXPECT_FALSE(second.connected());
  // The same status again, from the shut connection.
  kcpc::Stamp stamp;
  kcpc::Result const later = second.pause(stamp);
  EXPECT_EQ(later.outcome, Outcome::kClosed);
  EXPECT_EQ(later.status, Status::kTooManyClients);
}

// A refusal the server answers the HELLO itself with is a reply.
TEST_F(KcpcClientTest, AHelloTheMachineRefusesCarriesTheMachinesStatus) {
  start_with([](kcpc::ServerConfig& c) {
    c.machine_info = [](kcpc::MachineInfo&) { return Status::kBusy; };
  });
  kcpc::Client client;
  kcpc::Result result;
  EXPECT_FALSE(client.connect(server_.port(), kcpc::ClientOptions{}, result));
  EXPECT_EQ(result.outcome, Outcome::kReplied);
  EXPECT_EQ(result.status, Status::kBusy);
  EXPECT_FALSE(client.connected());
}

TEST_F(KcpcClientTest, AFailedConnectIsTheReasonLaterCallsReport) {
  int const port = refused_port();
  ASSERT_NE(port, 0) << "every port in the refused range accepts";
  kcpc::Client client;
  kcpc::Result result;
  ASSERT_FALSE(client.connect(port, kcpc::ClientOptions{}, result));
  EXPECT_NE(result.message.find("cannot connect"), std::string::npos)
      << result.message;
  kcpc::Stamp stamp;
  kcpc::Result const later = client.pause(stamp);
  EXPECT_EQ(later.outcome, Outcome::kClosed);
  EXPECT_EQ(later.message, result.message);
  EXPECT_EQ(client.send(Opcode::kPing, {}, nullptr), 0U);
}

// close() from a callback cannot join the reader (it is the reader); the
// reader stops once the callback returns, half-closes the socket so the
// server sees the client go, and the destructor joins it.
TEST_F(KcpcClientTest, CloseFromACallbackStopsTheReaderAndFreesThePlace) {
  start_with([](kcpc::ServerConfig& c) { c.max_clients = 1; });
  std::atomic<bool> closed_from_callback{false};
  std::unique_ptr<kcpc::Client> client;
  client = join(kcpc::Role::kObserver, [&](const kcpc::ClientEvent& e) {
    if (e.event.opcode != Opcode::kEvtResumed) return;
    client->close();
    closed_from_callback = true;
  });
  kcpc::Subscription accepted;
  ASSERT_TRUE(
      client->subscribe(kcpc::Subscription{kcpc::kEventClassAll, 0}, accepted)
          .ok());
  kcpc::Event e;
  e.opcode = Opcode::kEvtResumed;
  e.frame = 1;
  server_.post(e);
  ASSERT_TRUE(soon([&] { return closed_from_callback.load(); }));
  EXPECT_TRUE(soon([&] { return !client->connected(); }));
  kcpc::Stamp stamp;
  EXPECT_EQ(client->pause(stamp).outcome, Outcome::kClosed);
  // The server sees the end of the stream and gives the place back before
  // the client object is gone.
  EXPECT_TRUE(soon([&] { return server_.client_count() == 0; }));
  auto next = join(kcpc::Role::kObserver);
  EXPECT_TRUE(next->connected());
  client.reset();  // joins the reader
}

TEST_F(KcpcClientTest, TheOldestQueuedEventsAreDroppedAndCounted) {
  kcpc::ClientOptions options;
  options.role = kcpc::Role::kObserver;
  options.max_queued_events = 2;
  auto client = join_with(options);
  kcpc::Subscription accepted;
  ASSERT_TRUE(
      client->subscribe(kcpc::Subscription{kcpc::kEventClassAll, 0}, accepted)
          .ok());
  for (std::uint64_t frame = 1; frame <= 5; ++frame) {
    kcpc::Event e;
    e.opcode = Opcode::kEvtResumed;
    e.frame = frame;
    server_.post(e);
  }
  ASSERT_TRUE(soon([&] { return client->dropped_events() == 3; }));
  for (std::uint64_t frame = 4; frame <= 5; ++frame) {
    kcpc::ClientEvent event;
    ASSERT_TRUE(client->next_event(event, 5000));
    EXPECT_EQ(event.event.frame, frame);
    EXPECT_EQ(event.seq, frame);
  }
  kcpc::ClientEvent none;
  EXPECT_FALSE(client->next_event(none, 50));
  EXPECT_EQ(client->dropped_events(), 3U);
}

// close() from any number of threads at once is one close: one join of the
// reader, the rest wait for it. (A second join of a joined std::thread
// throws std::system_error, which ends the process.)
TEST_F(KcpcClientTest, CloseFromSeveralThreadsAtOnceIsOneClose) {
  constexpr int kClosers = 6;
  for (int round = 0; round < 25; ++round) {
    auto client = join(kcpc::Role::kController);
    ASSERT_TRUE(client->connected());
    std::atomic<int> ready{0};
    std::vector<std::thread> closers;
    for (int i = 0; i < kClosers; ++i) {
      closers.emplace_back([&] {
        ready.fetch_add(1);
        while (ready.load() < kClosers) {
        }
        client->close();
      });
    }
    for (std::thread& t : closers) t.join();
    EXPECT_FALSE(client->connected());
    kcpc::Stamp stamp;
    EXPECT_EQ(client->pause(stamp).outcome, Outcome::kClosed);
    // And the client is still whole: it connects again.
    kcpc::Result result;
    ASSERT_TRUE(client->connect(server_.port(), controller_options(), result))
        << result.message;
  }
}

// An observer that joins while somebody holds control hears who from
// RUN_STATE (HELLO does not say), before any EVT_CONTROL_CHANGED.
TEST_F(KcpcClientTest, RunStateTellsAnObserverWhoHoldsControl) {
  auto first = join(kcpc::Role::kController);
  auto second = join(kcpc::Role::kObserver);
  EXPECT_EQ(second->controller(), 0U) << "nothing said yet";
  kcpc::RunState state;
  ASSERT_TRUE(second->run_state(state).ok());
  EXPECT_EQ(state.controller, first->client_id());
  EXPECT_EQ(second->controller(), first->client_id());
  EXPECT_FALSE(second->is_controller());
  // What the server says next (the release, announced) wins.
  kcpc::ControlReply released;
  ASSERT_TRUE(first->release_control(released).ok());
  kcpc::ClientEvent event;
  ASSERT_TRUE(wait_control(*second, kcpc::kControlReleased, event));
  EXPECT_EQ(second->controller(), 0U);
}

// One Client, connected twice in a row: the second connection starts with
// nothing of the first (no pending requests, no queued events, no close
// status, ids from the start, the role asked for).
TEST_F(KcpcClientTest, ReconnectOnOneClientStartsAfresh) {
  auto client = join(kcpc::Role::kController);
  kcpc::Subscription accepted;
  ASSERT_TRUE(
      client->subscribe(kcpc::Subscription{kcpc::kEventClassAll, 0}, accepted)
          .ok());
  kcpc::StepRequest step;
  step.mode = static_cast<std::uint8_t>(kcpc::StepMode::kIn);
  std::uint32_t first_step_id = 0;
  ASSERT_TRUE(client->step(step, first_step_id).ok());
  // Events left unread, a HELLO and two requests sent.
  kcpc::Event e;
  e.opcode = Opcode::kEvtResumed;
  e.frame = 1;
  server_.post(e);
  ASSERT_TRUE(
      soon([&] { return server_.controller() == client->client_id(); }));
  std::uint32_t const old_id = client->client_id();
  client->close();
  EXPECT_FALSE(client->connected());
  EXPECT_FALSE(client->is_controller());
  ASSERT_TRUE(soon([&] { return server_.controller() == 0; }));

  kcpc::Result result;
  ASSERT_TRUE(client->connect(server_.port(), controller_options(), result))
      << result.message;
  EXPECT_TRUE(client->connected());
  EXPECT_EQ(client->close_status(), Status::kOk);
  EXPECT_TRUE(client->is_controller());
  EXPECT_NE(client->client_id(), old_id);
  // What is queued is this connection's (its own HELLO's control change,
  // numbered from 1 again), never the old one's EVT_RESUMED.
  kcpc::ClientEvent queued;
  for (std::uint32_t n = 1; client->next_event(queued, 50); ++n) {
    EXPECT_EQ(queued.seq, n);
    EXPECT_NE(queued.event.opcode, Opcode::kEvtResumed)
        << "an event of the old connection";
  }
  EXPECT_EQ(client->dropped_events(), 0U);
  ASSERT_TRUE(
      client->subscribe(kcpc::Subscription{kcpc::kEventClassAll, 0}, accepted)
          .ok());
  std::uint32_t second_step_id = 0;
  ASSERT_TRUE(client->step(step, second_step_id).ok());
  EXPECT_EQ(second_step_id, first_step_id) << "ids start over";
  EXPECT_EQ(run_.steps.load(), 2);
}

// After the server ended the connection (IDLE_TIMEOUT), the same Client
// connects again and reports nothing of the old end.
TEST_F(KcpcClientTest, ConnectAfterAServerInitiatedCloseWorks) {
  // Far above the keepalive below: a busy machine can hold a 50 ms ping back
  // for hundreds of ms, and the second connection must outlive that.
  start_with(
      [](kcpc::ServerConfig& c) { c.controller_idle_timeout_ms = 2000; });
  kcpc::ClientOptions options = controller_options();
  options.keepalive_ms = 0;
  kcpc::Client client;
  kcpc::Result result;
  ASSERT_TRUE(client.connect(server_.port(), options, result));
  ASSERT_TRUE(soon([&] { return !client.connected(); }));
  EXPECT_EQ(client.close_status(), Status::kIdleTimeout);
  EXPECT_FALSE(client.is_controller());

  options.keepalive_ms = 50;
  ASSERT_TRUE(client.connect(server_.port(), options, result))
      << result.message;
  EXPECT_TRUE(client.connected());
  EXPECT_EQ(client.close_status(), Status::kOk);
  EXPECT_TRUE(client.is_controller());
  kcpc::Stamp stamp;
  kcpc::Result const r = client.pause(stamp);
  EXPECT_TRUE(r.ok()) << r.message;
}

// Requests from several threads at once, each answered to the thread that
// asked: a reply is matched by its id, never by its place in the stream.
TEST_F(KcpcClientTest, ConcurrentCallsFromSeveralThreadsAreMatchedById) {
  auto client = join(kcpc::Role::kController);
  constexpr int kThreads = 6;
  constexpr int kRounds = 40;
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < kRounds; ++i) {
        kcpc::MemReadRequest request;
        request.space = static_cast<std::uint8_t>(kcpc::MemSpace::kCpu);
        request.addr = static_cast<std::uint32_t>(t * 1000 + i);
        request.len = static_cast<std::uint32_t>(16 + (t * 7) + i);
        kcpc::Stamp stamp;
        std::vector<std::uint8_t> data;
        kcpc::Result const r = client->mem_read(request, stamp, data);
        bool ok = r.ok() && data.size() == request.len &&
                  std::equal(data.begin(), data.end(),
                             reads_.memory.begin() + request.addr);
        kcpc::Regs regs;
        ok = ok && client->regs_get(stamp, regs).ok() && stamp.frame == 77 &&
             regs.pc == FakeReads::regs().pc;
        ok = ok && client->ping().ok();
        if (!ok) failures.fetch_add(1);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  EXPECT_EQ(failures.load(), 0);
  EXPECT_EQ(reads_.mem_reads.load(), kThreads * kRounds);
}

// -- a peer that never answers ------------------------------------------------

namespace {

// One loopback connection the test speaks for the server: it answers HELLO,
// then reads requests and answers none, so they stay pending for as long as
// the test likes. kcpc::Server answers everything it has read before it
// shuts down; this is how a connection ends with requests still waiting.
class SilentPeer {
 public:
  SilentPeer() {
    net::startup();
    for (int i = 0; i < kTestProbeCount && listener_ == net::kInvalidSocket;
         ++i) {
      port_ = kTestBasePort + kTestProbeCount + i;
      listener_ = net::listen_loopback(port_, 1);
    }
  }
  ~SilentPeer() {
    if (peer_ != net::kInvalidSocket) net::close_socket(peer_);
    if (listener_ != net::kInvalidSocket) net::close_socket(listener_);
    net::cleanup();
  }
  SilentPeer(const SilentPeer&) = delete;
  SilentPeer& operator=(const SilentPeer&) = delete;

  int port() const { return listener_ != net::kInvalidSocket ? port_ : 0; }

  // Accepts the client and answers its HELLO, granting control (or, with
  // `role` kObserver, not). With `whole` false the answer is the status
  // alone, without the HELLO fields.
  bool greet(bool whole = true, kcpc::Role role = kcpc::Role::kController) {
    auto const deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (peer_ == net::kInvalidSocket &&
           std::chrono::steady_clock::now() < deadline) {
      if (net::wait_readable(listener_, 100)) {
        peer_ = net::accept_client(listener_);
      }
    }
    kcpc::FrameHeader header;
    std::vector<std::uint8_t> payload;
    if (!read_frame(header, payload) ||
        header.opcode != static_cast<std::uint16_t>(Opcode::kHello)) {
      return false;
    }
    kcpc::HelloReply hello;
    hello.role = role;
    hello.client_id = kClientId;
    kcpc::Writer w;
    kcpc::write_status(w, Status::kOk);
    if (whole) kcpc::write_hello_reply(w, hello);
    return answer(header, header.opcode, w.data());
  }

  // The client_id greet() hands out.
  static constexpr std::uint32_t kClientId = 5;

  // Answers one request, as whatever opcode and payload the test says.
  bool answer(const kcpc::FrameHeader& request, std::uint16_t opcode,
              const std::vector<std::uint8_t>& payload) const {
    return write(
        kcpc::encode_frame(kcpc::Kind::kResponse, opcode, request.id, payload));
  }

  // Pushes one event frame, as `opcode` (an Opcode's value, or any number
  // the test likes) with `payload`.
  bool event(std::uint16_t opcode, const std::vector<std::uint8_t>& payload,
             std::uint32_t seq = 1) const {
    return write(kcpc::encode_frame(kcpc::Kind::kEvent, opcode, seq, payload));
  }

  // Reads and discards until the client half-closes (end of stream): false
  // when it has not within `timeout_ms`.
  bool read_end(int timeout_ms) const {
    return kcpc_test::read_end(peer_, timeout_ms, /*discard_data=*/true) ==
           kcpc_test::StreamEnd::kClosed;
  }

  // Reads one frame and answers nothing. A PING is counted (pings()).
  bool read_frame(kcpc::FrameHeader& header, std::vector<std::uint8_t>& payload,
                  int timeout_ms = 5000) {
    if (!kcpc_test::read_frame(peer_, header, payload, kcpc::kMaxRequestPayload,
                               timeout_ms)) {
      return false;
    }
    if (header.kind == static_cast<std::uint8_t>(kcpc::Kind::kRequest) &&
        header.opcode == static_cast<std::uint16_t>(Opcode::kPing)) {
      pings_.fetch_add(1);
    }
    return true;
  }

  // Reads frames, answering none, until the client half-closes: false when
  // it has not within `timeout_ms` (or sent something unreadable).
  bool read_frames_to_end(int timeout_ms) {
    auto const deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
      if (!net::wait_readable(peer_, 100)) continue;
      // The first bytes of the next frame, or the end of the stream.
      std::uint8_t raw[kcpc::kHeaderSize];
      net::IoResult const first = net::recv_some(peer_, raw, sizeof raw);
      if (first.status == net::IoStatus::kClosed) return true;
      if (first.status == net::IoStatus::kWouldBlock) continue;
      if (first.status != net::IoStatus::kOk ||
          !kcpc_test::read_exact(peer_, raw + first.bytes,
                                 sizeof raw - first.bytes, 5000)) {
        return false;
      }
      kcpc::FrameHeader header;
      if (kcpc::parse_header(raw, kcpc::kMaxRequestPayload, header) !=
          kcpc::HeaderError::kOk) {
        return false;
      }
      std::vector<std::uint8_t> payload(header.length);
      if (!kcpc_test::read_exact(peer_, payload.data(), payload.size(), 5000)) {
        return false;
      }
      if (header.opcode == static_cast<std::uint16_t>(Opcode::kPing)) {
        pings_.fetch_add(1);
      }
    }
    return false;
  }

  // The PINGs read so far.
  int pings() const { return pings_.load(); }

  bool write(const std::vector<std::uint8_t>& frame) const {
    return kcpc_test::send_all(peer_, frame, 5000);
  }

  // What a core that quits sends: EVT_SHUTDOWN, then ERROR, then the end.
  void shut_down() const {
    write(kcpc::encode_frame(kcpc::Kind::kEvent,
                             static_cast<std::uint16_t>(Opcode::kEvtShutdown),
                             1, {}));
    write(kcpc::encode_frame(
        kcpc::Kind::kResponse, static_cast<std::uint16_t>(Opcode::kError), 0,
        kcpc::error_payload(Status::kShuttingDown, "the core is quitting")));
    net::shutdown_send(peer_);
  }

  void drop() {
    net::close_socket(peer_);
    peer_ = net::kInvalidSocket;
  }

 private:
  net::Socket listener_ = net::kInvalidSocket;
  net::Socket peer_ = net::kInvalidSocket;
  int port_ = 0;
  std::atomic<int> pings_{0};
};

// Connects `client` to `peer`, which greets it on a thread of its own.
bool greeted(SilentPeer& peer, kcpc::Client& client,
             const kcpc::ClientOptions& options, kcpc::Result& result,
             bool whole_hello = true,
             kcpc::Role role = kcpc::Role::kController) {
  if (peer.port() == 0) return false;
  std::thread greeter([&] { EXPECT_TRUE(peer.greet(whole_hello, role)); });
  bool const ok = client.connect(peer.port(), options, result);
  greeter.join();
  return ok;
}

// Two blocking calls and two asynchronous requests the peer has read and
// will never answer, then `end` ends the connection. Every one of them ends
// with kClosed and the status the connection ended with.
void expect_pending_calls_end(SilentPeer& peer,
                              const std::function<void()>& end,
                              Status close_status) {
  std::atomic<int> shutdowns{0};
  kcpc::ClientOptions options = controller_options();
  options.on_event = [&](const kcpc::ClientEvent& e) {
    if (e.event.opcode == Opcode::kEvtShutdown) shutdowns.fetch_add(1);
  };
  kcpc::Client client;
  kcpc::Result result;
  ASSERT_TRUE(greeted(peer, client, options, result)) << result.message;
  EXPECT_TRUE(client.is_controller());

  std::atomic<int> ended{0};
  auto const count = [&](const kcpc::Result& r) {
    if (r.outcome == Outcome::kClosed && r.status == close_status) {
      ended.fetch_add(1);
    }
  };
  std::vector<std::thread> callers;
  for (int i = 0; i < 2; ++i) {
    callers.emplace_back([&] {
      kcpc::Stamp stamp;
      count(client.pause(stamp));
    });
    client.send(Opcode::kPing, {},
                [&](const kcpc::Reply& reply) { count(reply); });
  }
  for (int i = 0; i < 4; ++i) {
    kcpc::FrameHeader header;
    std::vector<std::uint8_t> payload;
    ASSERT_TRUE(peer.read_frame(header, payload));
  }
  end();
  for (std::thread& t : callers) t.join();
  // The asynchronous replies run on the reader thread, after the blocking
  // callers were woken: joining it settles the count.
  client.close();
  EXPECT_EQ(ended.load(), 4);
  EXPECT_FALSE(client.connected());
  EXPECT_EQ(client.close_status(), close_status);
  // The role went with the connection.
  EXPECT_FALSE(client.is_controller());
  EXPECT_EQ(client.controller(), 0U);
  EXPECT_EQ(shutdowns.load(), close_status == Status::kOk ? 0 : 1);
  // Nothing more is sent, and asking again fails at once.
  kcpc::Stamp stamp;
  kcpc::Result const later = client.pause(stamp);
  EXPECT_EQ(later.outcome, Outcome::kClosed);
  EXPECT_EQ(later.status, close_status);
  EXPECT_EQ(client.send(Opcode::kPing, {}, nullptr), 0U);
}

}  // namespace

TEST(KcpcClientClose, ShutdownWakesEveryPendingCallWithAnError) {
  SilentPeer peer;
  expect_pending_calls_end(
      peer,
      [&] {
        peer.shut_down();
        // The client answers the ERROR by half-closing at once, so a
        // server's linger ends as soon as it has been read: no close()
        // from the owner is needed for that.
        EXPECT_TRUE(peer.read_end(5000));
      },
      Status::kShuttingDown);
}

TEST(KcpcClientClose, AConnectionThatJustEndsWakesThemToo) {
  SilentPeer peer;
  expect_pending_calls_end(peer, [&] { peer.drop(); }, Status::kOk);
}

// connect() from a callback would have the reader thread join itself; it is
// refused with kClosed instead, and the client stays usable from a thread of
// the owner's.
TEST(KcpcClientClose, ConnectFromACallbackIsRefusedNotACrash) {
  SilentPeer first;
  SilentPeer second;
  ASSERT_NE(first.port(), 0);
  ASSERT_NE(second.port(), 0);
  std::atomic<bool> tried{false};
  kcpc::Result inner;
  kcpc::Client client;
  kcpc::ClientOptions options = controller_options();
  options.on_event = [&](const kcpc::ClientEvent& e) {
    if (e.event.opcode != Opcode::kEvtShutdown) return;
    EXPECT_FALSE(client.connect(second.port(), controller_options(), inner));
    tried = true;
  };
  kcpc::Result result;
  ASSERT_TRUE(greeted(first, client, options, result)) << result.message;
  first.shut_down();
  auto const deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!tried.load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_TRUE(tried.load());
  EXPECT_EQ(inner.outcome, Outcome::kClosed);
  EXPECT_NE(inner.message.find("callback"), std::string::npos) << inner.message;
  EXPECT_TRUE(greeted(second, client, controller_options(), result))
      << result.message;
  EXPECT_TRUE(client.connected());
  EXPECT_TRUE(client.is_controller());
}

// -- a send the peer does not take --------------------------------------------

// A call's timeout bounds the send too. The peer reads nothing, so a writer
// fills the socket and then holds the client's one turn at it, for as long
// as its timeout; meanwhile another caller times out at its own deadline
// with the connection as it was, and the reader thread (which would send a
// PING now) keeps reading. The held send ends at its deadline: untouched
// (kTimeout, connection intact) or cut short (the connection ends).
TEST(KcpcClientSend, AStalledSendEndsAtItsDeadlineAndHoldsNobodyElse) {
  SilentPeer peer;
  kcpc::ClientOptions options = controller_options();
  options.call_timeout_ms = 3000;
  options.keepalive_ms = 50;
  std::atomic<int> events{0};
  options.on_event = [&](const kcpc::ClientEvent&) { events.fetch_add(1); };
  kcpc::Client client;
  kcpc::Result result;
  ASSERT_TRUE(greeted(peer, client, options, result)) << result.message;

  std::vector<std::uint8_t> const big(kcpc::kMaxRequestPayload, 0x5A);
  std::atomic<int> started{0};
  std::atomic<int> finished{0};
  std::atomic<std::uint32_t> last_id{1};
  std::atomic<Outcome> last_outcome{Outcome::kReplied};
  std::thread writer([&] {
    while (last_id.load() != 0) {
      started.fetch_add(1);
      last_id = client.send(Opcode::kMemWrite, big, [&](const kcpc::Reply& r) {
        last_outcome = r.outcome;
      });
      finished.fetch_add(1);
    }
  });
  // Until one send has been inside the client for 100 ms: stuck.
  auto const deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  bool stuck = false;
  while (!stuck && std::chrono::steady_clock::now() < deadline) {
    int const seen = started.load();
    if (seen != finished.load() + 1) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
      continue;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    stuck = started.load() == seen && finished.load() == seen - 1;
  }
  ASSERT_TRUE(stuck);

  // Another caller: its own timeout, the connection untouched.
  std::atomic<bool> pinged{false};
  kcpc::Result ping;
  std::thread pinger([&] {
    ping = client.ping(100);
    pinged = true;
  });
  auto const ping_deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!pinged.load() && std::chrono::steady_clock::now() < ping_deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_TRUE(pinged.load()) << "ping(100) is held by the stalled send";
  if (pinged.load()) {
    EXPECT_EQ(ping.outcome, Outcome::kTimeout) << ping.message;
    EXPECT_TRUE(client.connected());
  }

  // The reader is not parked behind the stalled send: an event gets through.
  kcpc::Event resumed;
  resumed.opcode = Opcode::kEvtResumed;
  resumed.frame = 1;
  ASSERT_TRUE(peer.write(kcpc::encode_frame(
      kcpc::Kind::kEvent, static_cast<std::uint16_t>(Opcode::kEvtResumed), 1,
      kcpc::encode_event(resumed))));
  auto const event_deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (events.load() == 0 &&
         std::chrono::steady_clock::now() < event_deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(events.load(), 1) << "the reader is held by the stalled send";

  // The stalled send itself ends at its deadline.
  auto const send_deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(6);
  while (last_id.load() != 0 &&
         std::chrono::steady_clock::now() < send_deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(last_id.load(), 0U) << "the stalled send never ended";
  if (last_id.load() == 0) {
    if (last_outcome.load() == Outcome::kTimeout) {
      // Nothing of it was taken: the connection is as it was.
      EXPECT_TRUE(client.connected());
    } else {
      // Part of it was: the stream is cut, so the connection is over (the
      // reader notices within its slice).
      EXPECT_EQ(last_outcome.load(), Outcome::kClosed);
      auto const close_deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(2);
      while (client.connected() &&
             std::chrono::steady_clock::now() < close_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      EXPECT_FALSE(client.connected());
      kcpc::Stamp stamp;
      kcpc::Result const later = client.pause(stamp);
      EXPECT_EQ(later.outcome, Outcome::kClosed);
      EXPECT_NE(later.message.find("cut short"), std::string::npos)
          << later.message;
    }
  }
  client.close();
  if (pinger.joinable()) pinger.join();
  writer.join();
}

// -- answers the client cannot use --------------------------------------------

namespace {

// `request` on a thread, while the test answers it through the peer.
class Asked {
 public:
  explicit Asked(std::function<kcpc::Result()> request)
      : thread_([this, request = std::move(request)] { result_ = request(); }) {
  }
  ~Asked() {
    if (thread_.joinable()) thread_.join();
  }
  Asked(const Asked&) = delete;
  Asked& operator=(const Asked&) = delete;

  const kcpc::Result& result() {
    if (thread_.joinable()) thread_.join();
    return result_;
  }

 private:
  kcpc::Result result_;
  std::thread thread_;
};

std::vector<std::uint8_t> status_only(Status status) {
  kcpc::Writer w;
  kcpc::write_status(w, status);
  return w.data();
}

}  // namespace

TEST(KcpcClientBadReply, AResponseWithoutItsStatusIsABadReply) {
  SilentPeer peer;
  kcpc::Client client;
  kcpc::Result result;
  ASSERT_TRUE(greeted(peer, client, controller_options(), result));
  Asked asked([&] {
    kcpc::Stamp stamp;
    return client.pause(stamp);
  });
  kcpc::FrameHeader header;
  std::vector<std::uint8_t> payload;
  ASSERT_TRUE(peer.read_frame(header, payload));
  ASSERT_TRUE(peer.answer(header, header.opcode, {0x00}));
  EXPECT_EQ(asked.result().outcome, Outcome::kBadReply);
  EXPECT_EQ(asked.result().message, "a response without its status");
  EXPECT_TRUE(client.connected());
}

TEST(KcpcClientBadReply, AResponseNamingAnotherOpcodeIsABadReply) {
  SilentPeer peer;
  kcpc::Client client;
  kcpc::Result result;
  ASSERT_TRUE(greeted(peer, client, controller_options(), result));
  Asked asked([&] {
    kcpc::Stamp stamp;
    return client.pause(stamp);
  });
  kcpc::FrameHeader header;
  std::vector<std::uint8_t> payload;
  ASSERT_TRUE(peer.read_frame(header, payload));
  ASSERT_TRUE(peer.answer(header, static_cast<std::uint16_t>(Opcode::kPing),
                          status_only(Status::kOk)));
  EXPECT_EQ(asked.result().outcome, Outcome::kBadReply);
  EXPECT_EQ(asked.result().message, "the response names another opcode");
}

TEST(KcpcClientBadReply, AReplyShorterThanItsFieldsIsABadReply) {
  SilentPeer peer;
  kcpc::Client client;
  kcpc::Result result;
  ASSERT_TRUE(greeted(peer, client, controller_options(), result));
  Asked asked([&] {
    kcpc::Stamp stamp;
    kcpc::Regs regs;
    return client.regs_get(stamp, regs);
  });
  kcpc::FrameHeader header;
  std::vector<std::uint8_t> payload;
  ASSERT_TRUE(peer.read_frame(header, payload));
  std::vector<std::uint8_t> three = status_only(Status::kOk);
  three.insert(three.end(), {1, 2, 3});
  ASSERT_TRUE(peer.answer(header, header.opcode, three));
  EXPECT_EQ(asked.result().outcome, Outcome::kBadReply);
  EXPECT_EQ(asked.result().message, "the reply is shorter than its fields");
  // The connection is fine: the next request is answered as usual.
  EXPECT_TRUE(client.connected());
  Asked ping([&] { return client.ping(); });
  ASSERT_TRUE(peer.read_frame(header, payload));
  ASSERT_TRUE(peer.answer(header, header.opcode, status_only(Status::kOk)));
  EXPECT_TRUE(ping.result().ok()) << ping.result().message;
}

TEST(KcpcClientBadReply, AHelloWithoutItsFieldsIsABadReply) {
  SilentPeer peer;
  kcpc::Client client;
  kcpc::Result result;
  EXPECT_FALSE(
      greeted(peer, client, controller_options(), result, /*whole=*/false));
  EXPECT_EQ(result.outcome, Outcome::kBadReply);
  EXPECT_EQ(result.message, "HELLO reply too short");
  EXPECT_FALSE(client.connected());
}

TEST(KcpcClientBadReply, AFrameTheClientCannotReadEndsTheConnection) {
  SilentPeer peer;
  kcpc::Client client;
  kcpc::Result result;
  ASSERT_TRUE(greeted(peer, client, controller_options(), result));
  Asked asked([&] {
    kcpc::Stamp stamp;
    return client.pause(stamp);
  });
  kcpc::FrameHeader header;
  std::vector<std::uint8_t> payload;
  ASSERT_TRUE(peer.read_frame(header, payload));
  ASSERT_TRUE(peer.write(std::vector<std::uint8_t>(16, 0xFF)));
  EXPECT_EQ(asked.result().outcome, Outcome::kClosed);
  EXPECT_EQ(asked.result().message,
            "the server sent a frame this client cannot read");
  EXPECT_EQ(asked.result().status, Status::kOk);
  EXPECT_TRUE(peer.read_end(5000));
  EXPECT_FALSE(client.connected());
}

// -- the keepalive against a peer that is up but silent -----------------------

// A keepalive PING is sent only while none is unanswered, and one unanswered
// for keepalive_timeout_ms ends the connection: a core that is stopped
// (SIGSTOP, a debugger) shows as kClosed, not as a request a time.
TEST(KcpcClientKeepalive, AServerThatStopsAnsweringPingsEndsTheConnection) {
  SilentPeer peer;
  kcpc::ClientOptions options = controller_options();
  options.keepalive_ms = 100;
  options.keepalive_timeout_ms = 400;
  kcpc::Client client;
  kcpc::Result result;
  ASSERT_TRUE(greeted(peer, client, options, result)) << result.message;
  // The peer reads what comes and answers nothing; the client gives up.
  EXPECT_TRUE(peer.read_frames_to_end(5000)) << "the client never gave up";
  EXPECT_EQ(peer.pings(), 1) << "a PING went out beside an unanswered one";
  // The reader half-closes (what the peer just saw) and then ends the
  // requests and marks the connection shut: a moment later.
  auto const deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (client.connected() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_FALSE(client.connected());
  EXPECT_EQ(client.close_status(), Status::kOk);
  kcpc::Stamp stamp;
  kcpc::Result const later = client.pause(stamp);
  EXPECT_EQ(later.outcome, Outcome::kClosed);
  EXPECT_NE(later.message.find("stopped answering"), std::string::npos)
      << later.message;
}

TEST(KcpcClientKeepalive, OnePingIsOutstandingAtATime) {
  SilentPeer peer;
  kcpc::ClientOptions options = controller_options();
  options.keepalive_ms = 50;
  options.keepalive_timeout_ms = 5000;
  kcpc::Client client;
  kcpc::Result result;
  ASSERT_TRUE(greeted(peer, client, options, result)) << result.message;
  for (int i = 0; i < 3; ++i) {
    kcpc::FrameHeader ping;
    std::vector<std::uint8_t> payload;
    ASSERT_TRUE(peer.read_frame(ping, payload));
    ASSERT_EQ(ping.opcode, static_cast<std::uint16_t>(Opcode::kPing));
    // Unanswered for three keepalive periods: no second one.
    kcpc::FrameHeader other;
    EXPECT_FALSE(peer.read_frame(other, payload, 150))
        << "a second PING while the first is unanswered";
    ASSERT_TRUE(peer.answer(ping, ping.opcode, status_only(Status::kOk)));
  }
  EXPECT_TRUE(client.connected());
  EXPECT_EQ(peer.pings(), 3);
}

// -- frames the client cannot use, continued ---------------------------------

// An event of an opcode this client does not know (a later minor's) is
// skipped; the connection goes on and the next reply is matched as usual.
TEST(KcpcClientBadReply, AnEventOfAnUnknownOpcodeIsSkipped) {
  SilentPeer peer;
  std::atomic<int> events{0};
  kcpc::ClientOptions options = controller_options();
  options.on_event = [&](const kcpc::ClientEvent&) { events.fetch_add(1); };
  kcpc::Client client;
  kcpc::Result result;
  ASSERT_TRUE(greeted(peer, client, options, result));
  Asked asked([&] {
    kcpc::Stamp stamp;
    return client.pause(stamp);
  });
  kcpc::FrameHeader header;
  std::vector<std::uint8_t> payload;
  ASSERT_TRUE(peer.read_frame(header, payload));
  ASSERT_TRUE(peer.event(0x80FF, {1, 2, 3, 4}));
  kcpc::Stamp stamp;
  stamp.frame = 56;
  kcpc::Writer w;
  kcpc::write_status(w, Status::kOk);
  kcpc::write_stamp(w, stamp);
  ASSERT_TRUE(peer.answer(header, header.opcode, w.data()));
  EXPECT_TRUE(asked.result().ok()) << asked.result().message;
  EXPECT_TRUE(client.connected());
  // A known event after it still arrives.
  kcpc::Event resumed;
  resumed.opcode = Opcode::kEvtResumed;
  resumed.frame = 2;
  ASSERT_TRUE(peer.event(static_cast<std::uint16_t>(Opcode::kEvtResumed),
                         kcpc::encode_event(resumed), 2));
  auto const deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (events.load() == 0 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(events.load(), 1) << "the unknown event was delivered, or the "
                                 "known one was not";
}

// A reply that arrives after its call() timed out is dropped, and a late
// CONTROL reply does not change what the client believes about its role:
// only an answer somebody is waiting for, or an event, does.
TEST(KcpcClientBadReply, ALateReplyIsDroppedAndALateControlLeavesTheRole) {
  SilentPeer peer;
  kcpc::Client client;
  kcpc::Result result;
  ASSERT_TRUE(greeted(peer, client, controller_options(), result));
  ASSERT_TRUE(client.is_controller());
  kcpc::Writer w;
  kcpc::write_control_request(w,
                              kcpc::ControlRequest{kcpc::kControlRelease, 0});
  kcpc::Reply const timed_out = client.call(Opcode::kControl, w.data(), 100);
  EXPECT_EQ(timed_out.outcome, Outcome::kTimeout);
  kcpc::FrameHeader header;
  std::vector<std::uint8_t> payload;
  ASSERT_TRUE(peer.read_frame(header, payload));
  // Late, and saying the client is an observer now.
  kcpc::ControlReply control;
  control.role = kcpc::Role::kObserver;
  control.controller = 0;
  kcpc::Writer late;
  kcpc::write_status(late, Status::kOk);
  kcpc::write_control_reply(late, control);
  ASSERT_TRUE(peer.answer(header, header.opcode, late.data()));
  // The next request is answered to its own caller.
  Asked ping([&] { return client.ping(); });
  ASSERT_TRUE(peer.read_frame(header, payload));
  ASSERT_EQ(header.opcode, static_cast<std::uint16_t>(Opcode::kPing));
  ASSERT_TRUE(peer.answer(header, header.opcode, status_only(Status::kOk)));
  EXPECT_TRUE(ping.result().ok()) << ping.result().message;
  EXPECT_TRUE(client.is_controller());
  EXPECT_EQ(client.controller(), SilentPeer::kClientId);
}

// send() on a client that is not connected calls `done` with kClosed, once,
// before it returns 0.
TEST(KcpcClientSend, SendOnAClosedClientCallsDoneWithClosed) {
  kcpc::Client client;
  int calls = 0;
  kcpc::Reply seen;
  EXPECT_EQ(client.send(Opcode::kPing, {},
                        [&](const kcpc::Reply& r) {
                          ++calls;
                          seen = r;
                        }),
            0U);
  EXPECT_EQ(calls, 1);
  EXPECT_EQ(seen.outcome, Outcome::kClosed);
  EXPECT_EQ(seen.message, "not connected");
}

// -- the frame ring ----------------------------------------------------------

namespace {

constexpr std::uint32_t kRingWidth = 64;
constexpr std::uint32_t kRingHeight = 16;
constexpr std::uint32_t kRingStride = kRingWidth * 3;

std::uint32_t crc32(const std::vector<std::uint8_t>& data) {
  std::uint32_t crc = 0xFFFFFFFFU;
  for (std::uint8_t const byte : data) {
    crc ^= byte;
    for (int i = 0; i < 8; ++i) {
      crc = (crc >> 1) ^ (0xEDB88320U & (0U - (crc & 1U)));
    }
  }
  return ~crc;
}

std::vector<std::uint8_t> frame_pixels(std::uint64_t n) {
  std::vector<std::uint8_t> pixels(std::size_t{kRingStride} * kRingHeight);
  for (std::size_t i = 0; i < pixels.size(); ++i) {
    pixels[i] = static_cast<std::uint8_t>(i * 13 + n * 7);
  }
  return pixels;
}

// A ring of the test's own, under a name no core uses.
class FbRingReaderTest : public ::testing::Test {
 protected:
  void SetUp() override {
    base_ = "kcpc-fbr-" + std::to_string(startup_manifest_self_pid());
    std::string error;
    ASSERT_TRUE(region_.create(
        base_, kcpc::fb_ring_bytes(kRingStride, kRingHeight), error))
        << error;
    ASSERT_TRUE(writer_.init(region_.data(), region_.size(), kRingWidth,
                             kRingHeight, kRingStride, 99));
  }

  kcpc::FbRingHeader& header() {
    return *static_cast<kcpc::FbRingHeader*>(region_.data());
  }

  std::string base_;
  shm::Region region_;
  kcpc::FbRingWriter writer_;
};

}  // namespace

TEST_F(FbRingReaderTest, ReadsTheLatestFrameWhole) {
  kcpc::FbRingReader reader;
  std::string error;
  ASSERT_TRUE(reader.open(shm::os_name(base_), error)) << error;
  EXPECT_EQ(reader.width(), kRingWidth);
  EXPECT_EQ(reader.height(), kRingHeight);
  EXPECT_EQ(reader.stride(), kRingStride);
  EXPECT_EQ(reader.producer_pid(), 99U);
  std::vector<std::uint8_t> got;
  std::uint64_t seq = 0;
  EXPECT_EQ(reader.read_latest(got, seq), kcpc::FbReadStatus::kEmpty);

  for (std::uint64_t n = 1; n <= 6; ++n) {
    std::vector<std::uint8_t> const sent = frame_pixels(n);
    ASSERT_EQ(writer_.publish(sent.data()), n);
    ASSERT_EQ(reader.read_latest(got, seq), kcpc::FbReadStatus::kOk);
    EXPECT_EQ(seq, n);
    EXPECT_EQ(reader.latest_seq(), n);
    EXPECT_EQ(crc32(got), crc32(sent)) << "frame " << n;
  }
}

TEST_F(FbRingReaderTest, ATornSlotIsRetriedAndNeverAccepted) {
  kcpc::FbRingReader reader;
  std::string error;
  ASSERT_TRUE(reader.open(shm::os_name(base_), error)) << error;
  std::vector<std::uint8_t> const sent = frame_pixels(1);
  writer_.publish(sent.data());
  // As if the producer had started rewriting the latest slot: odd.
  auto const slot = header().latest_slot.load();
  std::uint64_t const whole = header().slot_seq[slot].load();
  header().slot_seq[slot].store(whole + 1);
  std::vector<std::uint8_t> got;
  std::uint64_t seq = 0;
  EXPECT_EQ(reader.read_latest(got, seq), kcpc::FbReadStatus::kTorn);
  header().slot_seq[slot].store(whole);
  ASSERT_EQ(reader.read_latest(got, seq), kcpc::FbReadStatus::kOk);
  EXPECT_EQ(crc32(got), crc32(sent));
}

TEST_F(FbRingReaderTest, AReadBesideTheProducerIsAlwaysOneWholeFrame) {
  kcpc::FbRingReader reader;
  std::string error;
  ASSERT_TRUE(reader.open(shm::os_name(base_), error)) << error;
  std::atomic<bool> done{false};
  std::thread producer([&] {
    std::vector<std::uint8_t> pixels(std::size_t{kRingStride} * kRingHeight);
    for (std::uint64_t n = 1; n <= 20000; ++n) {
      std::fill(pixels.begin(), pixels.end(), static_cast<std::uint8_t>(n));
      writer_.publish(pixels.data());
    }
    done = true;
  });
  std::vector<std::uint8_t> got;
  int whole = 0;
  // One read at least after the producer is done: the ring is quiet then,
  // so that read is whole whatever the two threads' timing was.
  for (bool last = false; !last;) {
    last = done.load();
    std::uint64_t seq = 0;
    kcpc::FbReadStatus const status = reader.read_latest(got, seq);
    if (last) ASSERT_EQ(status, kcpc::FbReadStatus::kOk);
    if (status != kcpc::FbReadStatus::kOk) continue;
    auto const want = static_cast<std::uint8_t>(seq);
    ASSERT_EQ(std::count(got.begin(), got.end(), want),
              static_cast<std::ptrdiff_t>(got.size()))
        << "frame " << seq << " was torn";
    ++whole;
  }
  producer.join();
  EXPECT_GT(whole, 0);
}

TEST(FbRingReader, NoRegionOrNoRingFailsToOpen) {
  kcpc::FbRingReader reader;
  std::string error;
  EXPECT_FALSE(reader.open("", error));
  EXPECT_FALSE(
      reader.open(shm::os_name("kcpc-fbr-none-" +
                               std::to_string(startup_manifest_self_pid())),
                  error));
  EXPECT_FALSE(reader.is_open());
  // A region whose magic was never stored is no ring (yet).
  shm::Region blank;
  std::string const base =
      "kcpc-fbz-" + std::to_string(startup_manifest_self_pid());
  ASSERT_TRUE(blank.create(base, 4096, error)) << error;
  EXPECT_FALSE(reader.open(shm::os_name(base), error));
  std::vector<std::uint8_t> got;
  std::uint64_t seq = 0;
  EXPECT_EQ(reader.read_latest(got, seq), kcpc::FbReadStatus::kBadHeader);
}

// A header the producer rewrites after the reader opened it (or a hostile
// one) must not turn into an allocation: the frame's size is the one the
// header had when it was validated, and a header that no longer agrees is
// kBadHeader.
TEST_F(FbRingReaderTest, AHeaderRewrittenToAHugeSlotIsRefusedNotAllocated) {
  kcpc::FbRingReader reader;
  std::string error;
  ASSERT_TRUE(reader.open(shm::os_name(base_), error)) << error;
  std::vector<std::uint8_t> const sent = frame_pixels(1);
  writer_.publish(sent.data());
  std::uint64_t const slot_bytes = header().slot_bytes;
  header().slot_bytes = std::uint64_t{1} << 62;
  std::vector<std::uint8_t> got;
  std::uint64_t seq = 0;
  EXPECT_EQ(reader.read_latest(got, seq), kcpc::FbReadStatus::kBadHeader);
  EXPECT_EQ(reader.frame_bytes(), slot_bytes);
  header().slot_bytes = slot_bytes;
  ASSERT_EQ(reader.read_latest(got, seq), kcpc::FbReadStatus::kOk);
  EXPECT_EQ(crc32(got), crc32(sent));
}

TEST_F(FbRingReaderTest, ARingClaimingSlotsBeyondTheRegionDoesNotOpen) {
  header().slot_bytes = std::uint64_t{1} << 62;
  header().slot_stride = std::uint64_t{1} << 62;
  header().height = 1U << 31;
  header().stride = 1U << 31;
  kcpc::FbRingReader reader;
  std::string error;
  EXPECT_FALSE(reader.open(shm::os_name(base_), error));
  EXPECT_EQ(reader.failure(), kcpc::FbOpenFailure::kBadHeader);
  EXPECT_FALSE(reader.is_open());
}

TEST_F(FbRingReaderTest, ARingOfAnotherVersionDoesNotOpen) {
  header().version = kcpc::kFbRingVersion + 1;
  kcpc::FbRingReader reader;
  std::string error;
  EXPECT_FALSE(reader.open(shm::os_name(base_), error));
  EXPECT_EQ(reader.failure(), kcpc::FbOpenFailure::kVersion);
  EXPECT_NE(error.find("version"), std::string::npos) << error;
  EXPECT_FALSE(reader.is_open());
  header().version = kcpc::kFbRingVersion;
  EXPECT_TRUE(reader.open(shm::os_name(base_), error)) << error;
  EXPECT_EQ(reader.failure(), kcpc::FbOpenFailure::kNone);
}

// FB_INFO carries the ring's OS name; the base name opens the same ring.
TEST_F(FbRingReaderTest, OpensByTheOsNameAndByTheBaseName) {
  kcpc::FbRingReader reader;
  std::string error;
  ASSERT_TRUE(reader.open(shm::os_name(base_), error)) << error;
  EXPECT_EQ(reader.producer_pid(), 99U);
  ASSERT_TRUE(reader.open(base_, error)) << error;
  EXPECT_EQ(reader.producer_pid(), 99U);
  EXPECT_EQ(shm::base_name(shm::os_name(base_)), base_);
  EXPECT_EQ(shm::base_name(base_), base_);
}

// A region big enough for a ring whose header is not laid out yet is "try
// again"; one too small for a header never will be.
TEST(FbRingReader, ARegionNotLaidOutYetIsTryAgainAndATinyOneIsTooSmall) {
  kcpc::FbRingReader reader;
  std::string error;
  EXPECT_FALSE(reader.open("", error));
  EXPECT_EQ(reader.failure(), kcpc::FbOpenFailure::kNoName);
  EXPECT_FALSE(
      reader.open(shm::os_name("kcpc-fbr-none-" +
                               std::to_string(startup_manifest_self_pid())),
                  error));
  EXPECT_EQ(reader.failure(), kcpc::FbOpenFailure::kNoRegion);

  shm::Region blank;
  std::string const base =
      "kcpc-fby-" + std::to_string(startup_manifest_self_pid());
  ASSERT_TRUE(
      blank.create(base, kcpc::fb_ring_bytes(kRingStride, kRingHeight), error))
      << error;
  EXPECT_FALSE(reader.open(shm::os_name(base), error));
  EXPECT_EQ(reader.failure(), kcpc::FbOpenFailure::kNotYet);
  EXPECT_NE(error.find("again"), std::string::npos) << error;
  // Laid out now: the same name opens.
  kcpc::FbRingWriter writer;
  ASSERT_TRUE(writer.init(blank.data(), blank.size(), kRingWidth, kRingHeight,
                          kRingStride, 7));
  EXPECT_TRUE(reader.open(shm::os_name(base), error)) << error;
  reader.close();

  // A region of 64 bytes: too small for a header where the OS maps what
  // was asked for (Linux), not laid out yet where it maps whole pages
  // (macOS rounds a shared memory object up to a page).
  shm::Region tiny;
  std::string const small =
      "kcpc-fbt-" + std::to_string(startup_manifest_self_pid());
  ASSERT_TRUE(tiny.create(small, 64, error)) << error;
  shm::Region probe;
  ASSERT_TRUE(probe.open_read(small, error)) << error;
  EXPECT_FALSE(reader.open(shm::os_name(small), error));
  if (probe.size() < sizeof(kcpc::FbRingHeader)) {
    EXPECT_EQ(reader.failure(), kcpc::FbOpenFailure::kTooSmall);
    EXPECT_NE(error.find("small"), std::string::npos) << error;
  } else {
    EXPECT_EQ(reader.failure(), kcpc::FbOpenFailure::kNotYet);
  }
}

// beads-gxih: a change of controller, its EVT_CONTROL_CHANGED and any reply
// that names the controller are ordered. A server hook holds one connection
// at a step of a change (ControlStep) while another changes control. The
// hold ends when the racer has made its change and been told of it (only
// possible without the fix: the race the test is about; its event has then
// been handed to every connection that joined before it) or when the racer
// is found waiting for the control lock (only possible with the fix). No
// timer.
struct ControlRace {
  std::mutex m;
  std::condition_variable cv;
  kcpc::ControlStep step = kcpc::ControlStep::kTaken;
  std::uint32_t held = 0;  // the connection held, once it is
  bool armed = true;
  bool contended = false;  // the racer waits for the control lock
  bool raced = false;      // the racer changed control and heard of it
  bool hung = false;       // the hold ran out: neither happened

  void on(kcpc::ControlStep at, std::uint32_t client) {
    std::unique_lock lock(m);
    if (at == kcpc::ControlStep::kContended) {
      contended = true;
      cv.notify_all();
      return;
    }
    if (!armed || at != step) return;
    armed = false;
    held = client;
    cv.notify_all();
    // Without the fix the racer's change lands here; with it, the racer
    // waits for this hook, and says so through kContended. Bounded: a
    // regression fails the test (hung) instead of hanging the runner.
    hung = !cv.wait_for(lock, std::chrono::seconds(10),
                        [&] { return contended || raced; });
  }
  bool wait_held() {
    std::unique_lock lock(m);
    return cv.wait_for(lock, std::chrono::seconds(5),
                       [&] { return held != 0; });
  }
  void racer_done() {
    std::scoped_lock const lock(m);
    raced = true;
    cv.notify_all();
  }
};

namespace {
// The controller the last EVT_CONTROL_CHANGED among the next `count` events
// names; 0 when fewer arrive.
bool last_controller(kcpc::Client& client, int count, std::uint32_t& last) {
  kcpc::ClientEvent event;
  int seen = 0;
  while (seen < count && client.next_event(event, 5000)) {
    if (event.event.opcode == Opcode::kEvtControlChanged) {
      last = event.event.controller;
      ++seen;
    }
  }
  return seen == count;
}
}  // namespace

// Client Q's HELLO takes free control and is held before its event is
// posted; F forces control meanwhile. Were they separate steps, every
// client's last event would name Q while F holds control.
TEST_F(KcpcClientTest, TheLastControlEventNamesTheController) {
  auto race = std::make_shared<ControlRace>();
  start_with([race](kcpc::ServerConfig& c) {
    c.control_hook = [race](kcpc::ControlStep s, std::uint32_t client) {
      race->on(s, client);
    };
  });
  auto observer = join(kcpc::Role::kObserver);
  auto forcer = join(kcpc::Role::kObserver);
  ASSERT_EQ(server_.controller(), 0U);

  std::unique_ptr<kcpc::Client> q;
  std::thread q_thread([&] { q = join(kcpc::Role::kController); });
  ASSERT_TRUE(race->wait_held());
  std::thread f_thread([&] {
    kcpc::ControlReply reply;
    EXPECT_TRUE(forcer->acquire_control(/*force=*/true, reply).ok());
    kcpc::ClientEvent own;
    EXPECT_TRUE(wait_control(*forcer, kcpc::kControlTaken, own));
    race->racer_done();
  });
  f_thread.join();
  q_thread.join();
  EXPECT_FALSE(race->hung) << "the server hook waited out its bound";
  ASSERT_NE(q, nullptr);
  ASSERT_EQ(server_.controller(), forcer->client_id());

  std::uint32_t last = 0;
  ASSERT_TRUE(last_controller(*observer, 2, last));
  EXPECT_EQ(last, forcer->client_id())
      << "the last EVT_CONTROL_CHANGED names client " << last << ", but "
      << forcer->client_id() << " holds control";
  EXPECT_TRUE(soon([&] { return !q->is_controller(); }))
      << "client " << q->client_id() << " still believes it holds control";
  EXPECT_TRUE(forcer->is_controller());
}

// A RUN_STATE reply read the controller (Q) and is held before it is sent;
// F forces control meanwhile. The reply must not reach the asker after F's
// event, or the asker ends believing Q holds control.
TEST_F(KcpcClientTest, ARunStateReplyIsOrderedWithControlEvents) {
  auto race = std::make_shared<ControlRace>();
  race->step = kcpc::ControlStep::kRead;
  race->armed = false;  // armed once the clients are in
  start_with([race](kcpc::ServerConfig& c) {
    c.control_hook = [race](kcpc::ControlStep s, std::uint32_t client) {
      race->on(s, client);
    };
  });
  auto q = join(kcpc::Role::kController);
  auto asker = join(kcpc::Role::kObserver);
  auto forcer = join(kcpc::Role::kObserver);
  ASSERT_EQ(server_.controller(), q->client_id());
  {
    std::scoped_lock const lock(race->m);
    race->armed = true;
  }
  std::thread ask([&] {
    kcpc::RunState state;
    EXPECT_TRUE(asker->run_state(state).ok());
  });
  ASSERT_TRUE(race->wait_held());
  ASSERT_EQ(race->held, asker->client_id());
  std::thread f_thread([&] {
    kcpc::ControlReply reply;
    EXPECT_TRUE(forcer->acquire_control(/*force=*/true, reply).ok());
    kcpc::ClientEvent own;
    EXPECT_TRUE(wait_control(*forcer, kcpc::kControlTaken, own));
    race->racer_done();
  });
  f_thread.join();
  ask.join();
  EXPECT_FALSE(race->hung) << "the server hook waited out its bound";
  ASSERT_EQ(server_.controller(), forcer->client_id());
  // Whatever arrived, in whatever order the server sent it, the asker's
  // word is F once F's event is in.
  EXPECT_TRUE(soon([&] { return asker->controller() == forcer->client_id(); }));
  kcpc::ClientEvent drained;
  while (asker->next_event(drained, 200)) {
  }
  EXPECT_EQ(asker->controller(), forcer->client_id())
      << "a RUN_STATE reply naming client " << q->client_id()
      << " overtook the event that took control from it";
}

// Q leaves while holding control and is held before "control is free" is
// posted; F takes the free control meanwhile. The last event must name F,
// not "nobody".
TEST_F(KcpcClientTest, ALeavingControllerAndATakeoverAreOrdered) {
  auto race = std::make_shared<ControlRace>();
  race->step = kcpc::ControlStep::kLeft;
  start_with([race](kcpc::ServerConfig& c) {
    c.control_hook = [race](kcpc::ControlStep s, std::uint32_t client) {
      race->on(s, client);
    };
  });
  auto observer = join(kcpc::Role::kObserver);
  auto taker = join(kcpc::Role::kObserver);
  auto q = join(kcpc::Role::kController);
  ASSERT_EQ(server_.controller(), q->client_id());
  kcpc::ClientEvent first;  // Q's own grant
  ASSERT_TRUE(wait_control(*observer, kcpc::kControlAcquired, first));
  std::thread leave([&] { q->close(); });
  ASSERT_TRUE(race->wait_held());
  std::thread t_thread([&] {
    kcpc::ControlReply reply;
    EXPECT_TRUE(taker->acquire_control(/*force=*/false, reply).ok());
    kcpc::ClientEvent own;
    EXPECT_TRUE(wait_control(*taker, kcpc::kControlAcquired, own));
    race->racer_done();
  });
  t_thread.join();
  leave.join();
  EXPECT_FALSE(race->hung) << "the server hook waited out its bound";
  ASSERT_TRUE(soon([&] { return server_.controller() == taker->client_id(); }));
  std::uint32_t last = 1;
  ASSERT_TRUE(last_controller(*observer, 2, last));
  EXPECT_EQ(last, taker->client_id())
      << "the last EVT_CONTROL_CHANGED names client " << last << ", but "
      << taker->client_id() << " holds control";
}
