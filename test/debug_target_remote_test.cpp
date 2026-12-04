// konCePCja — the remote IDebugTarget (beads-3sp.6) against the real
// kcpc::Server with the fake machine of kcpc_fake_machine.h: what the cache
// fetches for the ranges the windows show, that a frame never waits for the
// socket, that a step ends in exactly one refresh, that edits and steps reach
// the core as this client's requests, and that the four core DevTools
// windows draw a remote core's state through it.

#include "debug_target_remote.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "devtools_ui.h"
#include "headless_imgui.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "kcpc/kcpc_client.h"
#include "kcpc/kcpc_events.h"
#include "kcpc/kcpc_proto.h"
#include "kcpc/kcpc_server.h"
#include "kcpc_fake_machine.h"
#include "remote_session.h"

namespace {

using kcpc::Opcode;
using kcpc::Status;

// Away from the other KCPC tests' ranges (kcpc_server_test 47545,
// kcpc_client_test 47645 and 47800, remote_session_test 48145).
constexpr int kTestBasePort = 48245;
constexpr int kTestProbeCount = 40;
constexpr int kWaitMs = 5000;

std::uint32_t unique_pid() {
  static std::atomic<std::uint32_t> next{std::random_device{}() | 1U};
  return next.fetch_add(2, std::memory_order_relaxed);
}

// Polls `done` every 2 ms for up to 5 s.
bool soon(const std::function<bool()>& done) {
  auto const deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!done()) {
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return true;
}

// A gate a server handler waits at until the test opens it.
class Gate {
 public:
  void close() {
    std::scoped_lock const lock(mutex_);
    open_ = false;
  }
  void open() {
    {
      std::scoped_lock const lock(mutex_);
      open_ = true;
    }
    cv_.notify_all();
  }
  void pass() {
    std::unique_lock lock(mutex_);
    waiting_ = true;
    cv_.notify_all();
    cv_.wait_for(lock, std::chrono::seconds(10), [this] { return open_; });
    waiting_ = false;
  }
  bool someone_waiting() {
    std::scoped_lock const lock(mutex_);
    return waiting_;
  }

 private:
  std::mutex mutex_;
  std::condition_variable cv_;
  bool open_ = true;
  bool waiting_ = false;
};

class DebugTargetRemoteTest : public ::testing::Test {
 protected:
  void SetUp() override { ASSERT_TRUE(start_server()); }

  void TearDown() override {
    gate_.open();
    session_.stop();
    server_.stop();
  }

  bool start_server() {
    kcpc::ServerConfig c;
    c.base_port = kTestBasePort;
    c.probe_count = kTestProbeCount;
    c.server_version = "v0.0.0-debug-target-test";
    c.pid = unique_pid();
    c.machine_info = [](kcpc::MachineInfo& info) {
      info = kcpc_fake::fake_machine();
      return Status::kOk;
    };
    reads_.attach(c);
    writes_.attach(c);
    run_.attach(c, server_);
    devtools_.attach(c, server_);
    input_.attach(c);
    breakpoints_.attach(c, server_);  // CAP_BREAKPOINTS: step over, out, to
    // REGS_GET waits at the gate when the test closes it: a core that is
    // slow to answer.
    auto regs_get = c.regs_get;
    c.regs_get = [this, regs_get](kcpc::Stamp& stamp, kcpc::Regs& out) {
      regs_gets_.fetch_add(1);
      gate_.pass();
      return regs_get(stamp, out);
    };
    return server_.start(c);
  }

  void start_session() {
    remote::Options o;
    o.port = server_.port();
    o.client_name = "debug_target_remote_test";
    o.service = &target_;
    session_.start(o);
    ASSERT_TRUE(session_.wait_link(remote::Link::kConnected, kWaitMs))
        << session_.status().why;
  }

  // One render frame of a window that shows `interests`.
  void frame(const std::vector<dbg::Interest>& interests) {
    target_.begin_frame();
    for (const dbg::Interest& i : interests) target_.want(i);
  }

  // Frames until the target has fetched what `interests` ask for.
  bool frames_until_known(const std::vector<dbg::Interest>& interests) {
    return soon([&] {
      frame(interests);
      const char* why = nullptr;
      if (!target_.has_state(why)) return false;
      for (const dbg::Interest& i : interests) {
        if (i.anchor != dbg::Anchor::kAbsolute) continue;
        if (!target_.known(i.view, static_cast<word>(i.offset), i.len)) {
          return false;
        }
      }
      return true;
    });
  }

  // Two full turns of the session loop: whatever the service had pending
  // when this was called has been done by the time it returns.
  void settle() {
    for (int i = 0; i < 2; ++i) {
      ASSERT_TRUE(session_.call(remote::Command::kKeysRelease, kWaitMs).ok());
    }
  }

  kcpc::Server server_;
  kcpc_fake::FakeReads reads_;
  kcpc_fake::FakeWrites writes_;
  kcpc_fake::FakeRun run_;
  kcpc_fake::FakeDevtools devtools_;
  kcpc_fake::FakeInput input_;
  kcpc_fake::FakeBreakpoints breakpoints_;
  Gate gate_;
  std::atomic<int> regs_gets_{0};
  remote::Session session_;
  remote::DebugTarget target_{session_};
};

}  // namespace

TEST(DebugPlanRanges, MergesNeighboursSplitsTheWrapAndResolvesAnchors) {
  kcpc::Regs regs;
  regs.pc = 0xFFF8;
  regs.sp = 0x8000;
  std::vector<dbg::Interest> const in = {
      {dbg::View::kCpu, dbg::Anchor::kAbsolute, 0x4000, 16, false},
      {dbg::View::kCpu, dbg::Anchor::kAbsolute, 0x4020, 16, false},  // near
      {dbg::View::kCpu, dbg::Anchor::kPc, 0, 16, false},  // wraps at 64 KiB
      {dbg::View::kCpu, dbg::Anchor::kSp, -2, 4, false},
      {dbg::View::kCpuRam, dbg::Anchor::kAbsolute, 0x1AF1, 1, false},
  };
  std::vector<remote::DebugRange> const r =
      remote::debug_plan_ranges(in, regs, 64, 8);
  ASSERT_EQ(r.size(), 5u);
  EXPECT_EQ(r[0].addr, 0x0000u);  // the wrapped tail of PC's range
  EXPECT_EQ(r[0].len, 8u);
  EXPECT_EQ(r[1].addr, 0x4000u);  // two ranges 16 bytes apart: one read
  EXPECT_EQ(r[1].len, 0x30u);
  EXPECT_EQ(r[2].addr, 0x7FFEu);  // SP - 2
  EXPECT_EQ(r[2].len, 4u);
  EXPECT_EQ(r[3].addr, 0xFFF8u);
  EXPECT_EQ(r[3].len, 8u);
  EXPECT_EQ(r[4].view, dbg::View::kCpuRam);
  EXPECT_EQ(r[4].addr, 0x1AF1u);

  // More ranges than allowed: the closest neighbours are joined first.
  std::vector<dbg::Interest> many;
  for (int i = 0; i < 10; ++i) {
    many.push_back(
        {dbg::View::kCpu, dbg::Anchor::kAbsolute, i * 0x1000, 1, false});
  }
  many.push_back({dbg::View::kCpu, dbg::Anchor::kAbsolute, 0x0100, 1, false});
  std::vector<remote::DebugRange> const capped =
      remote::debug_plan_ranges(many, regs, 0, 4);
  ASSERT_EQ(capped.size(), 4u);
  EXPECT_EQ(capped[0].addr, 0u);
  std::uint32_t covered = 0;
  for (const auto& c : capped) covered += c.len;
  EXPECT_LT(covered, 0x10000u);
}

TEST_F(DebugTargetRemoteTest, AWindowsRangesAreFetchedAndNothingElse) {
  start_session();
  std::vector<dbg::Interest> const shown = {
      {dbg::View::kCpu, dbg::Anchor::kAbsolute, 0x4000, 32, false}};
  ASSERT_TRUE(frames_until_known(shown));
  for (int i = 0; i < 32; ++i) {
    EXPECT_EQ(target_.read(dbg::View::kCpu, static_cast<word>(0x4000 + i)),
              reads_.memory[0x4000 + i])
        << i;
  }
  EXPECT_FALSE(target_.known(dbg::View::kCpu, 0x3FFF, 1))
      << "a byte no window shows was fetched";
  EXPECT_EQ(reads_.last.space, static_cast<std::uint8_t>(kcpc::MemSpace::kCpu));
  EXPECT_EQ(reads_.last.addr, 0x4000u);
  EXPECT_EQ(reads_.last.len, 32u);
  // The registers and the slot flags of the same refresh.
  t_z80regs& regs = target_.regs();
  kcpc::Regs const want = kcpc_fake::FakeReads::regs();
  EXPECT_EQ(regs.PC.w.l, want.pc);
  EXPECT_EQ(regs.SP.w.l, want.sp);
  EXPECT_EQ(regs.HLx.w.l, want.hl_alt);
  EXPECT_EQ(regs.IM, want.im);
  // MEM_INFO rom_config 0x89: lower ROM on (bit 2 clear), upper off (bit 3).
  EXPECT_TRUE(target_.slot_in_rom(0));
  EXPECT_FALSE(target_.slot_in_rom(3));
  EXPECT_EQ(target_.ram_config(), 0xC4);
  EXPECT_EQ(target_.ram_bank(), 4);
  std::uint64_t ts = 1;
  EXPECT_FALSE(target_.tstates(ts));
}

TEST_F(DebugTargetRemoteTest, APcAnchoredRangeIsReadAtThePcOfItsRefresh) {
  start_session();
  kcpc::Regs const want = kcpc_fake::FakeReads::regs();
  std::vector<dbg::Interest> const shown = {
      {dbg::View::kCpu, dbg::Anchor::kPc, -16, 64, false}};
  ASSERT_TRUE(soon([&] {
    frame(shown);
    return target_.known(dbg::View::kCpu, static_cast<word>(want.pc - 16), 64);
  }));
  EXPECT_EQ(reads_.last.addr, static_cast<std::uint32_t>(want.pc - 16));
  EXPECT_EQ(target_.read(dbg::View::kCpu, want.pc), reads_.memory[want.pc]);
  DisassembledCode code;
  std::vector<dword> eps;
  DisassembledLine const line = target_.disassemble(want.pc, code, eps);
  EXPECT_EQ(line.address_, want.pc);
  EXPECT_GE(line.Size(), 1);
}

TEST_F(DebugTargetRemoteTest, AFrameNeverWaitsForTheCore) {
  start_session();
  std::vector<dbg::Interest> const shown = {
      {dbg::View::kCpu, dbg::Anchor::kAbsolute, 0x8000, 16, false}};
  ASSERT_TRUE(frames_until_known(shown));
  // The core stops answering in the middle of a refresh.
  gate_.close();
  run_.paused = true;  // a refresh after every stop
  kcpc::Event stop;
  stop.opcode = Opcode::kEvtStopped;
  stop.reason = static_cast<std::uint8_t>(kcpc::StopReason::kPaused);
  server_.post(stop);
  ASSERT_TRUE(soon([&] { return gate_.someone_waiting(); }));
  // Frames go on, at frame speed, with what the cache had.
  auto const t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < 50; ++i) {
    frame(shown);
    EXPECT_EQ(target_.read(dbg::View::kCpu, 0x8000), reads_.memory[0x8000]);
  }
  auto const took = std::chrono::steady_clock::now() - t0;
  EXPECT_LT(took, std::chrono::milliseconds(500))
      << "50 frames took "
      << std::chrono::duration_cast<std::chrono::milliseconds>(took).count()
      << " ms while the core sat on a request";
  EXPECT_TRUE(gate_.someone_waiting()) << "the refresh was not held up";
  gate_.open();
}

TEST_F(DebugTargetRemoteTest, AStepEndsInExactlyOneRefresh) {
  run_.paused = true;  // the core is stopped from the start
  start_session();
  std::vector<dbg::Interest> const shown = {
      {dbg::View::kCpu, dbg::Anchor::kPc, 0, 4, false}};
  ASSERT_TRUE(soon([&] {
    frame(shown);
    const char* why = nullptr;
    return target_.has_state(why);
  }));
  frame(shown);
  settle();
  std::uint64_t const before = target_.refreshes();
  frame(shown);
  settle();
  ASSERT_EQ(target_.refreshes(), before)
      << "a stopped core is refreshed with nothing new";

  const char* why = nullptr;
  ASSERT_TRUE(target_.can_control(why)) << why;
  target_.step_over();
  EXPECT_TRUE(target_.step_running());
  ASSERT_TRUE(soon([&] { return run_.steps.load() == 1; }));
  EXPECT_EQ(run_.last_step.mode,
            static_cast<std::uint8_t>(kcpc::StepMode::kOver));
  EXPECT_EQ(run_.last_cause.client, session_.status().client_id);
  settle();
  EXPECT_TRUE(target_.step_running()) << "the step ended before its stop";
  EXPECT_EQ(target_.refreshes(), before) << "refreshed before the step ended";

  // The step's one EVT_STOPPED, naming its request.
  kcpc::Event stop;
  stop.opcode = Opcode::kEvtStopped;
  stop.reason = static_cast<std::uint8_t>(kcpc::StopReason::kStepDone);
  stop.cause_client = run_.last_cause.client;
  stop.cause_request = run_.last_cause.request;
  server_.post(stop);
  std::string outcome = "?";
  ASSERT_TRUE(target_.wait_step_done(kWaitMs, outcome));
  EXPECT_EQ(outcome, "");
  ASSERT_TRUE(soon([&] { return target_.refreshes() == before + 1; }));
  frame(shown);
  settle();
  EXPECT_EQ(target_.refreshes(), before + 1) << "one step, more refreshes";
}

TEST_F(DebugTargetRemoteTest, AStepThatTimesOutSaysSo) {
  run_.paused = true;
  start_session();
  std::vector<std::string> notes;
  target_.set_notify([&notes](const std::string& n) { notes.push_back(n); });
  target_.step_out();
  ASSERT_TRUE(soon([&] { return run_.steps.load() == 1; }));
  settle();
  kcpc::Event stop;
  stop.opcode = Opcode::kEvtStopped;
  stop.reason = static_cast<std::uint8_t>(kcpc::StopReason::kStepTimeout);
  stop.cause_client = run_.last_cause.client;
  stop.cause_request = run_.last_cause.request;
  server_.post(stop);
  std::string outcome;
  ASSERT_TRUE(target_.wait_step_done(kWaitMs, outcome));
  EXPECT_EQ(outcome, "Step Out timed out");
  target_.poll_step_outcome();
  ASSERT_EQ(notes.size(), 1u);
  EXPECT_EQ(notes[0], "Step Out timed out");
}

TEST_F(DebugTargetRemoteTest, ARefusedStepEndsAtOnceWithTheReason) {
  start_session();
  run_.refuse = Status::kBusy;
  target_.step_in();
  std::string outcome;
  ASSERT_TRUE(target_.wait_step_done(kWaitMs, outcome));
  EXPECT_EQ(outcome, "Step In: the core is busy (a step is under way)");
  EXPECT_FALSE(target_.step_running());
}

TEST_F(DebugTargetRemoteTest, EditsAreThisClientsRequestsAndRefetch) {
  run_.paused = true;
  start_session();
  std::vector<dbg::Interest> const shown = {
      {dbg::View::kCpu, dbg::Anchor::kPc, 0, 1, false}};
  ASSERT_TRUE(soon([&] {
    frame(shown);
    return target_.regs_editable();
  }));
  // The Registers window edits HL in place, then commits.
  target_.regs().HL.w.l = 0xBEEF;
  std::uint64_t const before = target_.refreshes();
  target_.commit_regs();
  ASSERT_TRUE(soon([&] { return writes_.regs_sets.load() == 1; }));
  EXPECT_EQ(writes_.last_mask, 1U << 3) << "only HL is sent";
  EXPECT_EQ(writes_.last_regs.hl, 0xBEEF);
  ASSERT_TRUE(soon([&] { return target_.refreshes() > before; }))
      << "an edit is followed by a refetch";

  // The Memory Hex window's byte edit: RAM where a Z80 write lands.
  std::uint64_t const ticket = target_.submit_write(0x4000, 0x5A);
  std::string error = "?";
  ASSERT_TRUE(target_.wait_action(ticket, kWaitMs, error));
  EXPECT_EQ(error, "");
  EXPECT_EQ(writes_.last_write.space,
            static_cast<std::uint8_t>(kcpc::MemSpace::kCpuRam));
  EXPECT_EQ(writes_.last_write.addr, 0x4000u);
  EXPECT_EQ(writes_.written, std::vector<std::uint8_t>{0x5A});

  // Set PC here.
  target_.set_pc(0x1234);
  ASSERT_TRUE(soon([&] { return writes_.regs_sets.load() == 2; }));
  EXPECT_EQ(writes_.last_mask, kcpc::kRegBitPc);
  EXPECT_EQ(writes_.last_regs.pc, 0x1234);
}

TEST_F(DebugTargetRemoteTest, AnObserverIsToldWhyItCannotEditOrStep) {
  kcpc::Client other;
  kcpc::ClientOptions options;
  options.role = kcpc::Role::kController;
  kcpc::Result r;
  ASSERT_TRUE(other.connect(server_.port(), options, r)) << r.message;
  run_.paused = true;
  start_session();
  std::vector<dbg::Interest> const shown = {
      {dbg::View::kCpu, dbg::Anchor::kPc, 0, 1, false}};
  ASSERT_TRUE(soon([&] {
    frame(shown);
    const char* why = nullptr;
    return target_.has_state(why);
  }));
  const char* why = nullptr;
  EXPECT_FALSE(target_.can_control(why));
  ASSERT_NE(why, nullptr);
  EXPECT_NE(std::string(why).find("Another client controls"),
            std::string::npos);
  EXPECT_FALSE(target_.regs_editable()) << "paused, but not ours to edit";
  EXPECT_STREQ(target_.regs_locked_hint(),
               "(another client controls the core)");
  // A write sent anyway is refused by the core, and said so.
  std::uint64_t const ticket = target_.submit_write(0x4000, 1);
  std::string error;
  ASSERT_TRUE(target_.wait_action(ticket, kWaitMs, error));
  EXPECT_EQ(error, "another client controls the core");
  EXPECT_EQ(writes_.mem_writes.load(), 0);
}

TEST_F(DebugTargetRemoteTest, ABreakpointStopIsCountedAndRefetched) {
  run_.paused = true;
  start_session();
  std::vector<dbg::Interest> const shown = {
      {dbg::View::kCpu, dbg::Anchor::kPc, 0, 1, false}};
  ASSERT_TRUE(soon([&] {
    frame(shown);
    const char* why = nullptr;
    return target_.has_state(why);
  }));
  frame(shown);
  settle();
  std::uint64_t const before = target_.refreshes();
  EXPECT_EQ(target_.breakpoint_stops(), 0u);
  kcpc::Event stop;
  stop.opcode = Opcode::kEvtStopped;
  stop.reason = static_cast<std::uint8_t>(kcpc::StopReason::kBreakpoint);
  stop.pc = 0x0038;
  server_.post(stop);
  ASSERT_TRUE(soon([&] { return target_.breakpoint_stops() == 1; }));
  EXPECT_TRUE(soon([&] { return target_.refreshes() == before + 1; }));
}

TEST_F(DebugTargetRemoteTest, NothingIsFetchedWhileNoWindowShowsAnything) {
  run_.paused = true;
  start_session();
  settle();
  int const asked = regs_gets_.load();
  kcpc::Event stop;
  stop.opcode = Opcode::kEvtStopped;
  stop.reason = static_cast<std::uint8_t>(kcpc::StopReason::kPaused);
  server_.post(stop);
  settle();
  EXPECT_EQ(regs_gets_.load(), asked);
  EXPECT_EQ(target_.refreshes(), 0u);
  // The text IPC's fetch asks for itself.
  std::shared_ptr<const remote::DebugSnapshot> snap;
  ASSERT_TRUE(target_.fetch(
      {{dbg::View::kCpuRam, dbg::Anchor::kAbsolute, 0x1AF1, 2, false}}, kWaitMs,
      snap));
  ASSERT_NE(snap, nullptr);
  EXPECT_TRUE(snap->have_regs);
  EXPECT_TRUE(snap->has(dbg::View::kCpuRam, 0x1AF1, 2));
}

TEST_F(DebugTargetRemoteTest, ALostCoreLeavesNothingToDraw) {
  start_session();
  std::vector<dbg::Interest> const shown = {
      {dbg::View::kCpu, dbg::Anchor::kPc, 0, 1, false}};
  ASSERT_TRUE(soon([&] {
    frame(shown);
    const char* why = nullptr;
    return target_.has_state(why);
  }));
  server_.stop();
  ASSERT_TRUE(soon([&] {
    frame(shown);
    const char* why = nullptr;
    return !target_.has_state(why) && why != nullptr;
  }));
  const char* why = nullptr;
  EXPECT_FALSE(target_.can_control(why));
  // A step asked for now ends at once.
  target_.step_in();
  std::string outcome;
  ASSERT_TRUE(target_.wait_step_done(kWaitMs, outcome));
  EXPECT_FALSE(outcome.empty());
}

// The four core windows drawn against the remote target: they draw the
// core's state, ask the cache only for what they show, and never read the
// machine of this process.
TEST_F(DebugTargetRemoteTest, TheCoreWindowsDrawTheRemoteCore) {
  run_.paused = true;
  start_session();
  koncpc_test::HeadlessImGui gui;
  DevToolsUI dt;
  dt.set_debug_target(&target_);
  for (const char* w : {"registers", "disassembly", "memory_hex", "stack"}) {
    dt.toggle_window(w);
  }
  dt.toggle_window("breakpoints");  // not on the wire: never drawn
  int vtx = 0;
  ASSERT_TRUE(soon([&] {
    vtx = gui.frame([&dt] { dt.render(); });
    return target_.known(dbg::View::kCpuRam, 0, 16);
  })) << "Memory Hex's first row (RAM view by default) was never fetched";
  vtx = gui.settled_frames([&dt] { dt.render(); });
  EXPECT_GT(vtx, 0);
  EXPECT_EQ(
      ImGui::FindWindowByName("Breakpoints & Watchpoints & IO###BPWindow"),
      nullptr);
  // The stack (SP-anchored) and the disassembly (around PC) were fetched.
  kcpc::Regs const want = kcpc_fake::FakeReads::regs();
  EXPECT_TRUE(target_.known(dbg::View::kCpu, want.sp, 64));
  EXPECT_TRUE(
      target_.known(dbg::View::kCpu, static_cast<word>(want.pc - 16), 64));
  EXPECT_EQ(dt.debug_target().regs().PC.w.l, want.pc);
  // An address no window shows: away from PC, SP, the first rows of Memory
  // Hex and the three bytes before each of the Stack's 32 return addresses
  // (which hold whatever the fake memory says), so it depends on no layout.
  auto shown_by_stack = [&](std::uint32_t a) {
    for (int i = 0; i < 32; ++i) {
      std::uint32_t const at = (want.sp + (i * 2)) & 0xFFFFU;
      std::uint32_t const value =
          reads_.memory[at] | (reads_.memory[(at + 1) & 0xFFFFU] << 8);
      if (a + 64 >= value && a <= value + 64) return true;
    }
    return false;
  };
  std::uint32_t unshown = 0x2000;
  while (shown_by_stack(unshown)) unshown += 0x100;
  ASSERT_LT(unshown, 0xC000u);
  EXPECT_FALSE(target_.known(dbg::View::kCpu, static_cast<word>(unshown), 1))
      << "a range no window shows was fetched: &" << std::hex << unshown;
}
