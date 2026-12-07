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
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "connect_mode.h"
#include "devtools_ui.h"
#include "devtools_windows.h"
#include "headless_imgui.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "kcpc/kcpc_client.h"
#include "kcpc/kcpc_events.h"
#include "kcpc/kcpc_proto.h"
#include "kcpc/kcpc_server.h"
#include "kcpc_fake_machine.h"
#include "remote_session.h"
#include "symfile.h"
#include "z80_view.h"

extern t_z80regs z80;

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
    list_gate_.open();
    add_gate_.open();
    del_gate_.open();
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
    // BP_LIST waits at its own gate when the test closes it, and answers a
    // refusal when the test sets one; SYM_LIST may be refused too.
    auto bp_list = c.bp_list;
    c.bp_list = [this, bp_list](std::uint64_t& generation,
                                std::vector<kcpc::BpEntry>& out) {
      list_gate_.pass();
      Status const refuse = bp_list_refuse_.load();
      if (refuse != Status::kOk) return refuse;
      return bp_list(generation, out);
    };
    // BP_ADD waits at a gate of its own when the test closes it.
    auto bp_add = c.bp_add;
    c.bp_add = [this, bp_add](const kcpc::Cause& cause,
                              const kcpc::BpEntry& entry,
                              std::uint64_t& generation, std::string& message) {
      add_gate_.pass();
      return bp_add(cause, entry, generation, message);
    };
    // BP_DEL likewise.
    auto bp_del = c.bp_del;
    c.bp_del = [this, bp_del](const kcpc::Cause& cause,
                              const kcpc::BpDelRequest& del,
                              std::uint64_t& generation) {
      del_gate_.pass();
      return bp_del(cause, del, generation);
    };
    auto sym_list = c.sym_list;
    c.sym_list = [this, sym_list](std::uint64_t& generation,
                                  std::vector<kcpc::Symbol>& out) {
      Status const refuse = sym_list_refuse_.load();
      if (refuse != Status::kOk) return refuse;
      return sym_list(generation, out);
    };
    // REGS_GET waits at the gate when the test closes it: a core that is
    // slow to answer.
    auto regs_get = c.regs_get;
    c.regs_get = [this, regs_get](kcpc::Stamp& stamp, kcpc::Regs& out) {
      regs_gets_.fetch_add(1);
      gate_.pass();
      pace();
      Status const st = regs_get(stamp, out);
      int const pc = pc_override_.load();
      if (pc >= 0) out.pc = static_cast<std::uint16_t>(pc);
      return st;
    };
    // Writes land in the memory the reads return, as on a core; a paced
    // core answers each read only at its next frame boundary.
    auto mem_write = c.mem_write;
    c.mem_write = [this, mem_write](const kcpc::MemWriteRequest& request,
                                    const std::uint8_t* data, std::size_t len,
                                    kcpc::Stamp& stamp) {
      Status const st = mem_write(request, data, len, stamp);
      if (st == Status::kOk) {
        for (std::size_t i = 0; i < len; ++i) {
          reads_.memory[(request.addr + i) & 0xFFFF] = data[i];
        }
      }
      return st;
    };
    auto mem_read = c.mem_read;
    c.mem_read = [this, mem_read](const kcpc::MemReadRequest& request,
                                  kcpc::Stamp& stamp, std::uint8_t* dst) {
      pace();
      return mem_read(request, stamp, dst);
    };
    auto mem_info = c.mem_info;
    c.mem_info = [this, mem_info](kcpc::MemInfo& info) {
      pace();
      return mem_info(info);
    };
    // A STEP can make the core post events before it answers (as the real
    // one does from under its lock): the test's step_hook_.
    auto step = c.step;
    c.step = [this, step](const kcpc::Cause& cause,
                          const kcpc::StepRequest& request) {
      Status const st = step(cause, request);
      if (step_hook_) step_hook_(cause);
      return st;
    };
    return server_.start(c);
  }

  // With paced_ms_ set, a read is answered at the next multiple of it, as
  // the core's gate answers at a frame boundary.
  void pace() const {
    int const ms = paced_ms_.load();
    if (ms <= 0) return;
    auto const now = std::chrono::steady_clock::now().time_since_epoch();
    auto const period = std::chrono::milliseconds(ms);
    std::this_thread::sleep_for(period - (now % period));
  }

  // Timings short enough for a test; each test may change them first.
  static remote::DebugTiming test_timing() {
    remote::DebugTiming t;
    t.paused_ms = 60000;  // no slow poll unless a test asks for it
    return t;
  }

  [[nodiscard]] bool start_session(
      const remote::DebugTiming& timing = test_timing()) {
    target_ = std::make_unique<remote::DebugTarget>(session_, timing);
    remote::Options o;
    o.port = server_.port();
    o.client_name = "debug_target_remote_test";
    o.service = target_.get();
    session_.start(o);
    return session_.wait_link(remote::Link::kConnected, kWaitMs);
  }

  // A stop event as the core posts it.
  void post_stop(kcpc::StopReason reason, std::uint32_t client = 0,
                 std::uint32_t request = 0) {
    kcpc::Event stop;
    stop.opcode = Opcode::kEvtStopped;
    stop.reason = static_cast<std::uint8_t>(reason);
    stop.cause_client = client;
    stop.cause_request = request;
    server_.post(stop);
  }

  // One render frame of a window that shows `interests`.
  void frame(const std::vector<dbg::Interest>& interests) {
    target_->begin_frame();
    for (const dbg::Interest& i : interests) target_->want(i);
  }

  // Frames until the target has fetched what `interests` ask for.
  bool frames_until_known(const std::vector<dbg::Interest>& interests) {
    return soon([&] {
      frame(interests);
      const char* why = nullptr;
      if (!target_->has_state(why)) return false;
      for (const dbg::Interest& i : interests) {
        if (i.anchor != dbg::Anchor::kAbsolute) continue;
        if (!target_->known(i.view, static_cast<word>(i.offset), i.len)) {
          return false;
        }
      }
      return true;
    });
  }

  // Two full turns of the session loop, then until no refresh is in flight:
  // whatever the service had pending when this was called has landed by the
  // time it returns true.
  [[nodiscard]] bool settle() {
    for (int i = 0; i < 2; ++i) {
      if (!session_.call(remote::Command::kKeysRelease, kWaitMs).ok()) {
        return false;
      }
    }
    return soon([&] { return target_->idle(); });
  }

  kcpc::Server server_;
  kcpc_fake::FakeReads reads_;
  kcpc_fake::FakeWrites writes_;
  kcpc_fake::FakeRun run_;
  kcpc_fake::FakeDevtools devtools_;
  kcpc_fake::FakeInput input_;
  kcpc_fake::FakeBreakpoints breakpoints_;
  Gate gate_;
  Gate list_gate_;
  Gate add_gate_;
  Gate del_gate_;
  std::atomic<Status> bp_list_refuse_{Status::kOk};
  std::atomic<Status> sym_list_refuse_{Status::kOk};
  std::atomic<int> regs_gets_{0};
  std::atomic<int> pc_override_{-1};
  std::atomic<int> paced_ms_{0};
  std::function<void(const kcpc::Cause&)> step_hook_;
  // Declared before the session: destroyed after it, which stops the
  // session thread that calls it.
  std::unique_ptr<remote::DebugTarget> target_;
  remote::Session session_;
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
  ASSERT_TRUE(start_session()) << session_.status().why;
  std::vector<dbg::Interest> const shown = {
      {dbg::View::kCpu, dbg::Anchor::kAbsolute, 0x4000, 32, false}};
  ASSERT_TRUE(frames_until_known(shown));
  for (int i = 0; i < 32; ++i) {
    EXPECT_EQ(target_->read(dbg::View::kCpu, static_cast<word>(0x4000 + i)),
              reads_.memory[0x4000 + i])
        << i;
  }
  EXPECT_FALSE(target_->known(dbg::View::kCpu, 0x3FFF, 1))
      << "a byte no window shows was fetched";
  EXPECT_EQ(reads_.last.space, static_cast<std::uint8_t>(kcpc::MemSpace::kCpu));
  EXPECT_EQ(reads_.last.addr, 0x4000u);
  EXPECT_EQ(reads_.last.len, 32u);
  // The registers and the slot flags of the same refresh.
  t_z80regs& regs = target_->regs();
  kcpc::Regs const want = kcpc_fake::FakeReads::regs();
  EXPECT_EQ(regs.PC.w.l, want.pc);
  EXPECT_EQ(regs.SP.w.l, want.sp);
  EXPECT_EQ(regs.HLx.w.l, want.hl_alt);
  EXPECT_EQ(regs.IM, want.im);
  // MEM_INFO rom_config 0x89: lower ROM on (bit 2 clear), upper off (bit 3).
  EXPECT_TRUE(target_->slot_in_rom(0));
  EXPECT_FALSE(target_->slot_in_rom(3));
  EXPECT_EQ(target_->ram_config(), 0xC4);
  EXPECT_EQ(target_->ram_bank(), 4);
  std::uint64_t ts = 1;
  EXPECT_FALSE(target_->tstates(ts));
}

TEST_F(DebugTargetRemoteTest, APcAnchoredRangeIsReadAtThePcOfItsRefresh) {
  ASSERT_TRUE(start_session()) << session_.status().why;
  kcpc::Regs const want = kcpc_fake::FakeReads::regs();
  std::vector<dbg::Interest> const shown = {
      {dbg::View::kCpu, dbg::Anchor::kPc, -16, 64, false}};
  ASSERT_TRUE(soon([&] {
    frame(shown);
    return target_->known(dbg::View::kCpu, static_cast<word>(want.pc - 16), 64);
  }));
  EXPECT_EQ(reads_.last.addr, static_cast<std::uint32_t>(want.pc - 16));
  EXPECT_EQ(target_->read(dbg::View::kCpu, want.pc), reads_.memory[want.pc]);
  DisassembledCode code;
  std::vector<dword> eps;
  DisassembledLine const line = target_->disassemble(want.pc, code, eps);
  EXPECT_EQ(line.address_, want.pc);
  EXPECT_GE(line.Size(), 1);
}

TEST_F(DebugTargetRemoteTest, AFrameNeverWaitsForTheCore) {
  ASSERT_TRUE(start_session()) << session_.status().why;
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
  // Frames go on with what the cache had: 50 of them complete while the
  // refresh's request is still held at the gate (a frame that waited for
  // the core could not finish before the gate opens).
  for (int i = 0; i < 50; ++i) {
    frame(shown);
    EXPECT_EQ(target_->read(dbg::View::kCpu, 0x8000), reads_.memory[0x8000]);
  }
  EXPECT_TRUE(gate_.someone_waiting()) << "the refresh was not held up";
  gate_.open();
}

TEST_F(DebugTargetRemoteTest, AStepEndsInExactlyOneRefresh) {
  run_.paused = true;  // the core is stopped from the start
  ASSERT_TRUE(start_session()) << session_.status().why;
  std::vector<dbg::Interest> const shown = {
      {dbg::View::kCpu, dbg::Anchor::kPc, 0, 4, false}};
  ASSERT_TRUE(soon([&] {
    frame(shown);
    const char* why = nullptr;
    return target_->has_state(why);
  }));
  frame(shown);
  ASSERT_TRUE(settle());
  std::uint64_t const before = target_->refreshes();
  frame(shown);
  ASSERT_TRUE(settle());
  ASSERT_EQ(target_->refreshes(), before)
      << "a stopped core is refreshed with nothing new";

  const char* why = nullptr;
  ASSERT_TRUE(target_->can_control(why)) << why;
  target_->step_over();
  EXPECT_TRUE(target_->step_running());
  ASSERT_TRUE(soon([&] { return run_.steps.load() == 1; }));
  EXPECT_EQ(run_.last_step.mode,
            static_cast<std::uint8_t>(kcpc::StepMode::kOver));
  EXPECT_EQ(run_.last_cause.client, session_.status().client_id);
  ASSERT_TRUE(settle());
  EXPECT_TRUE(target_->step_running()) << "the step ended before its stop";
  EXPECT_EQ(target_->refreshes(), before) << "refreshed before the step ended";

  // The step's one EVT_STOPPED, naming its request.
  kcpc::Event stop;
  stop.opcode = Opcode::kEvtStopped;
  stop.reason = static_cast<std::uint8_t>(kcpc::StopReason::kStepDone);
  stop.cause_client = run_.last_cause.client;
  stop.cause_request = run_.last_cause.request;
  server_.post(stop);
  std::string outcome = "?";
  ASSERT_TRUE(target_->wait_step_done(kWaitMs, outcome));
  EXPECT_EQ(outcome, "");
  ASSERT_TRUE(soon([&] { return target_->refreshes() == before + 1; }));
  frame(shown);
  ASSERT_TRUE(settle());
  EXPECT_EQ(target_->refreshes(), before + 1) << "one step, more refreshes";
}

TEST_F(DebugTargetRemoteTest, AStepThatTimesOutSaysSo) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  std::vector<std::string> notes;
  target_->set_notify([&notes](const std::string& n) { notes.push_back(n); });
  target_->step_out();
  ASSERT_TRUE(soon([&] { return run_.steps.load() == 1; }));
  ASSERT_TRUE(settle());
  kcpc::Event stop;
  stop.opcode = Opcode::kEvtStopped;
  stop.reason = static_cast<std::uint8_t>(kcpc::StopReason::kStepTimeout);
  stop.cause_client = run_.last_cause.client;
  stop.cause_request = run_.last_cause.request;
  server_.post(stop);
  std::string outcome;
  ASSERT_TRUE(target_->wait_step_done(kWaitMs, outcome));
  EXPECT_EQ(outcome, "Step Out timed out");
  target_->poll_step_outcome();
  ASSERT_EQ(notes.size(), 1u);
  EXPECT_EQ(notes[0], "Step Out timed out");
}

TEST_F(DebugTargetRemoteTest, ARefusedStepEndsAtOnceWithTheReason) {
  ASSERT_TRUE(start_session()) << session_.status().why;
  run_.refuse = Status::kBusy;
  target_->step_in();
  std::string outcome;
  ASSERT_TRUE(target_->wait_step_done(kWaitMs, outcome));
  EXPECT_EQ(outcome, "Step In: the core is busy (a step is under way)");
  EXPECT_FALSE(target_->step_running());
}

TEST_F(DebugTargetRemoteTest, EditsAreThisClientsRequestsAndRefetch) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  std::vector<dbg::Interest> const shown = {
      {dbg::View::kCpu, dbg::Anchor::kPc, 0, 1, false}};
  ASSERT_TRUE(soon([&] {
    frame(shown);
    return target_->regs_editable();
  }));
  // The Registers window edits HL in place, then commits.
  target_->regs().HL.w.l = 0xBEEF;
  std::uint64_t const before = target_->refreshes();
  target_->commit_regs();
  ASSERT_TRUE(soon([&] { return writes_.regs_sets.load() == 1; }));
  EXPECT_EQ(writes_.last_mask, 1U << 3) << "only HL is sent";
  EXPECT_EQ(writes_.last_regs.hl, 0xBEEF);
  ASSERT_TRUE(soon([&] { return target_->refreshes() > before; }))
      << "an edit is followed by a refetch";

  // The Memory Hex window's byte edit: RAM where a Z80 write lands.
  std::uint64_t const ticket = target_->submit_write(0x4000, 0x5A);
  std::string error = "?";
  ASSERT_TRUE(target_->wait_action(ticket, kWaitMs, error));
  EXPECT_EQ(error, "");
  EXPECT_EQ(writes_.last_write.space,
            static_cast<std::uint8_t>(kcpc::MemSpace::kCpuRam));
  EXPECT_EQ(writes_.last_write.addr, 0x4000u);
  EXPECT_EQ(writes_.written, std::vector<std::uint8_t>{0x5A});

  // Set PC here.
  target_->set_pc(0x1234);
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
  ASSERT_TRUE(start_session()) << session_.status().why;
  std::vector<dbg::Interest> const shown = {
      {dbg::View::kCpu, dbg::Anchor::kPc, 0, 1, false}};
  ASSERT_TRUE(soon([&] {
    frame(shown);
    const char* why = nullptr;
    return target_->has_state(why);
  }));
  const char* why = nullptr;
  EXPECT_FALSE(target_->can_control(why));
  ASSERT_NE(why, nullptr);
  EXPECT_NE(std::string(why).find("Another client controls"),
            std::string::npos);
  EXPECT_FALSE(target_->regs_editable()) << "paused, but not ours to edit";
  EXPECT_STREQ(target_->regs_locked_hint(),
               "(another client controls the core)");
  // A write sent anyway is refused by the core, and said so.
  std::uint64_t const ticket = target_->submit_write(0x4000, 1);
  std::string error;
  ASSERT_TRUE(target_->wait_action(ticket, kWaitMs, error));
  EXPECT_EQ(error, "another client controls the core");
  EXPECT_EQ(writes_.mem_writes.load(), 0);
}

TEST_F(DebugTargetRemoteTest, ABreakpointStopIsCountedAndRefetched) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  std::vector<dbg::Interest> const shown = {
      {dbg::View::kCpu, dbg::Anchor::kPc, 0, 1, false}};
  ASSERT_TRUE(soon([&] {
    frame(shown);
    const char* why = nullptr;
    return target_->has_state(why);
  }));
  frame(shown);
  ASSERT_TRUE(settle());
  std::uint64_t const before = target_->refreshes();
  EXPECT_EQ(target_->breakpoint_stops(), 0u);
  kcpc::Event stop;
  stop.opcode = Opcode::kEvtStopped;
  stop.reason = static_cast<std::uint8_t>(kcpc::StopReason::kBreakpoint);
  stop.pc = 0x0038;
  server_.post(stop);
  ASSERT_TRUE(soon([&] { return target_->breakpoint_stops() == 1; }));
  EXPECT_TRUE(soon([&] { return target_->refreshes() == before + 1; }));
}

TEST_F(DebugTargetRemoteTest, NothingIsFetchedWhileNoWindowShowsAnything) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  ASSERT_TRUE(settle());
  int const asked = regs_gets_.load();
  kcpc::Event stop;
  stop.opcode = Opcode::kEvtStopped;
  stop.reason = static_cast<std::uint8_t>(kcpc::StopReason::kPaused);
  server_.post(stop);
  ASSERT_TRUE(settle());
  EXPECT_EQ(regs_gets_.load(), asked);
  EXPECT_EQ(target_->refreshes(), 0u);
  // The text IPC's fetch asks for itself.
  std::shared_ptr<const remote::DebugSnapshot> snap;
  ASSERT_TRUE(target_->fetch(
      {{dbg::View::kCpuRam, dbg::Anchor::kAbsolute, 0x1AF1, 2, false}}, kWaitMs,
      snap));
  ASSERT_NE(snap, nullptr);
  EXPECT_TRUE(snap->have_regs);
  EXPECT_TRUE(snap->has(dbg::View::kCpuRam, 0x1AF1, 2));
}

TEST_F(DebugTargetRemoteTest, ALostCoreLeavesNothingToDraw) {
  ASSERT_TRUE(start_session()) << session_.status().why;
  std::vector<dbg::Interest> const shown = {
      {dbg::View::kCpu, dbg::Anchor::kPc, 0, 1, false}};
  ASSERT_TRUE(soon([&] {
    frame(shown);
    const char* why = nullptr;
    return target_->has_state(why);
  }));
  server_.stop();
  ASSERT_TRUE(soon([&] {
    frame(shown);
    const char* why = nullptr;
    return !target_->has_state(why) && why != nullptr;
  }));
  const char* why = nullptr;
  EXPECT_FALSE(target_->can_control(why));
  // A step asked for now ends at once.
  target_->step_in();
  std::string outcome;
  ASSERT_TRUE(target_->wait_step_done(kWaitMs, outcome));
  EXPECT_FALSE(outcome.empty());
}

// The four core windows drawn against the remote target: they draw the
// core's state, ask the cache only for what they show, and never read the
// machine of this process.
TEST_F(DebugTargetRemoteTest, TheCoreWindowsDrawTheRemoteCore) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  koncpc_test::HeadlessImGui gui;
  DevToolsUI dt;
  dt.set_debug_target(target_.get());
  for (const char* w : {"registers", "disassembly", "memory_hex", "stack"}) {
    dt.toggle_window(w);
  }
  dt.toggle_window("silicon_disc");  // not on the wire: never drawn
  int vtx = 0;
  ASSERT_TRUE(soon([&] {
    vtx = gui.frame([&dt] { dt.render(); });
    return target_->known(dbg::View::kCpuRam, 0, 16);
  })) << "Memory Hex's first row (RAM view by default) was never fetched";
  // This process's own register file says something else entirely: a
  // window that read it instead of the target would print it.
  t_z80regs const saved = z80;
  z80.PC.w.l = 0xDEAD;
  z80.SP.w.l = 0xBEEF;
  z80.IM = 0;
  z80.IFF1 = 0;
  gui.settled_frames([&dt] { dt.render(); });
  std::string text;
  vtx = gui.frame([&dt, &text] {
    // Every text the windows draw this frame, as ImGui's logging sees it.
    ImGui::LogToBuffer();
    dt.render();
    text = ImGui::GetCurrentContext()->LogBuffer.c_str();
    ImGui::LogFinish();
  });
  z80 = saved;
  EXPECT_GT(vtx, 0);
  EXPECT_NE(text.find("SP = 0D0E"), std::string::npos)
      << "the Stack window does not show the core's SP:\n"
      << text;
  EXPECT_NE(text.find("IFF1: 1  IFF2: 0  IM: 2  HALT: 1"), std::string::npos)
      << "the Registers window does not show the core's state";
  EXPECT_NE(text.find("0F10  "), std::string::npos)
      << "the Disassembly window has no line at the core's PC";
  EXPECT_EQ(text.find("DEAD"), std::string::npos)
      << "a window printed this process's PC";
  EXPECT_EQ(text.find("BEEF"), std::string::npos)
      << "a window printed this process's SP";
  EXPECT_FALSE(dt.window_drawn("silicon_disc"));
  // The stack (SP-anchored) and the disassembly (around PC) were fetched.
  kcpc::Regs const want = kcpc_fake::FakeReads::regs();
  EXPECT_TRUE(target_->known(dbg::View::kCpu, want.sp, 64));
  EXPECT_TRUE(
      target_->known(dbg::View::kCpu, static_cast<word>(want.pc - 16), 64));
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
  EXPECT_FALSE(target_->known(dbg::View::kCpu, static_cast<word>(unshown), 1))
      << "a range no window shows was fetched: &" << std::hex << unshown;
}

// -----------------------------------------------
// Review round (beads-3sp.6): refresh cost, paused polling, failures, step
// end conditions, the start-up order, the text IPC's error paths.
// -----------------------------------------------

namespace {

std::vector<dbg::Interest> pc_interest(bool live = false) {
  return {{dbg::View::kCpu, dbg::Anchor::kPc, 0, 1, live}};
}

}  // namespace

// While the core sits on a refresh's request, the session thread goes on
// with its own work (frames, commands): a refresh never blocks it.
TEST_F(DebugTargetRemoteTest, ARefreshInFlightDoesNotBlockTheSession) {
  // An observer's KEYS_RELEASE is answered by the session thread itself,
  // without a request: it measures the session thread, not the core.
  kcpc::Client other;
  kcpc::ClientOptions options;
  options.role = kcpc::Role::kController;
  kcpc::Result r;
  ASSERT_TRUE(other.connect(server_.port(), options, r)) << r.message;
  ASSERT_TRUE(start_session()) << session_.status().why;
  gate_.close();
  frame(pc_interest());
  ASSERT_TRUE(soon([&] {
    frame(pc_interest());
    return gate_.someone_waiting();
  }));
  // The session thread runs this command while the refresh's first reply is
  // still held at the gate: had it blocked on the refresh, the call would
  // time out (the gate holds for 10 s).
  ASSERT_TRUE(session_.call(remote::Command::kKeysRelease, kWaitMs).ok());
  EXPECT_TRUE(gate_.someone_waiting()) << "the refresh was not held up";
  gate_.open();
}

// A refresh is bounded in all: past the budget it is given up, said so, and
// retried later.
TEST_F(DebugTargetRemoteTest, ARefreshPastItsBudgetFailsWithTheReason) {
  remote::DebugTiming t = test_timing();
  t.refresh_budget_ms = 150;
  ASSERT_TRUE(start_session(t)) << session_.status().why;
  gate_.close();
  ASSERT_TRUE(soon([&] {
    frame(pc_interest());
    return target_->state().failures > 0;
  }));
  remote::DebugState const s = target_->state();
  EXPECT_NE(s.last_error.find("longer than 150 ms"), std::string::npos)
      << s.last_error;
  frame(pc_interest());
  const char* why = nullptr;
  EXPECT_FALSE(target_->has_state(why)) << "nothing fetched yet";
  ASSERT_NE(why, nullptr);
  EXPECT_NE(std::string(why).find("longer than 150 ms"), std::string::npos)
      << "the windows show why, not 'Reading the core...': " << why;
  gate_.open();
  ASSERT_TRUE(soon([&] {
    frame(pc_interest());
    return target_->state().failures == 0 && target_->state().have_regs;
  })) << "no retry after the core answered again";
}

// A refused refresh keeps the last snapshot on screen marked STALE, with
// the reason, until one lands again.
TEST_F(DebugTargetRemoteTest, AFailedRefreshIsShownAsStale) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  ASSERT_TRUE(soon([&] {
    frame(pc_interest());
    const char* why = nullptr;
    return target_->has_state(why);
  }));
  EXPECT_EQ(target_->stale_reason(), nullptr);
  reads_.refuse = Status::kBusy;
  post_stop(kcpc::StopReason::kPaused);  // a refresh after the stop
  ASSERT_TRUE(soon([&] {
    frame(pc_interest());
    return target_->stale_reason() != nullptr;
  }));
  EXPECT_NE(std::string(target_->stale_reason()).find("REGS_GET"),
            std::string::npos)
      << target_->stale_reason();
  const char* why = nullptr;
  EXPECT_TRUE(target_->has_state(why)) << "the old snapshot stays";
  reads_.refuse = Status::kOk;
  ASSERT_TRUE(soon([&] {
    frame(pc_interest());
    return target_->stale_reason() == nullptr;
  }));
}

// A refused edit does not go on showing the edited value as applied, even
// when the refresh after it fails too.
TEST_F(DebugTargetRemoteTest, ARefusedEditPutsTheFieldsBack) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  ASSERT_TRUE(soon([&] {
    frame(pc_interest());
    return target_->regs_editable();
  }));
  std::uint16_t const was = target_->regs().HL.w.l;
  writes_.refuse = Status::kBusy;
  reads_.refuse = Status::kBusy;
  target_->regs().HL.w.l = 0xBEEF;
  target_->commit_regs();
  ASSERT_TRUE(soon([&] { return writes_.regs_sets.load() == 1; }));
  ASSERT_TRUE(soon([&] {
    frame(pc_interest());
    return target_->regs().HL.w.l == was;
  })) << "the refused 0xBEEF stayed in the field";
  reads_.refuse = Status::kOk;
}

// Notes for the user are capped, and a repeat of the newest is dropped.
TEST_F(DebugTargetRemoteTest, NotesAreCappedAndNotRepeated) {
  ASSERT_TRUE(start_session()) << session_.status().why;
  writes_.refuse = Status::kBusy;
  std::vector<std::string> notes;
  target_->set_notify([&notes](const std::string& n) { notes.push_back(n); });
  for (int i = 0; i < 40; ++i) {
    std::string error;
    ASSERT_TRUE(
        target_->wait_action(target_->submit_write(0x4000, 1), kWaitMs, error));
    EXPECT_FALSE(error.empty());
  }
  target_->poll_step_outcome();
  EXPECT_EQ(notes.size(), 1u) << "forty equal refusals, one note";
  // A breakpoint the core's probe has no comparator for: the
  // LIMIT_REACHED refusal reaches the user, saying why.
  breakpoints_.refuse = Status::kLimitReached;
  kcpc::BpEntry entry;
  entry.addr = 0x4000;
  std::string error;
  ASSERT_TRUE(
      target_->wait_action(target_->submit_bp_add(entry), kWaitMs, error));
  EXPECT_NE(error.find("no comparator left"), std::string::npos) << error;
  target_->poll_step_outcome();
  ASSERT_EQ(notes.size(), 2u);
  EXPECT_EQ(notes.back().rfind("Breakpoint: ", 0), 0u) << notes.back();
  EXPECT_NE(notes.back().find("32 breakpoints"), std::string::npos)
      << notes.back();
}

// A paused core is polled slowly, so a change another client makes (which
// raises no event) reaches the windows' cache without anything asking.
TEST_F(DebugTargetRemoteTest, APausedCoreIsPolledForOthersChanges) {
  run_.paused = true;
  remote::DebugTiming t = test_timing();
  t.paused_ms = 100;
  ASSERT_TRUE(start_session(t)) << session_.status().why;
  std::vector<dbg::Interest> const shown = {
      {dbg::View::kCpu, dbg::Anchor::kAbsolute, 0x4000, 4, false},
      {dbg::View::kCpu, dbg::Anchor::kPc, 0, 1, false}};
  ASSERT_TRUE(frames_until_known(shown));
  std::uint8_t const was = target_->read(dbg::View::kCpu, 0x4000);
  // Another client's MEM_WRITE and REGS_SET: no event comes of either.
  reads_.memory[0x4000] = static_cast<std::uint8_t>(was ^ 0xFF);
  pc_override_ = 0x1234;
  ASSERT_TRUE(soon([&] {
    frame(shown);
    return target_->read(dbg::View::kCpu, 0x4000) == (was ^ 0xFF) &&
           target_->regs().PC.w.l == 0x1234;
  })) << "a paused core's change by another client never showed";
}

// "Live" means 50 Hz, paused or not.
TEST_F(DebugTargetRemoteTest, ALiveWindowRefreshesWhilePaused) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;  // paused poll: 60 s
  ASSERT_TRUE(soon([&] {
    frame(pc_interest(true));
    const char* why = nullptr;
    return target_->has_state(why);
  }));
  std::uint64_t const before = target_->refreshes();
  EXPECT_TRUE(soon([&] {
    frame(pc_interest(true));
    return target_->refreshes() >= before + 5;
  })) << "a Live window on a paused core is not refreshed";
}

// Taking control refetches: edits go against fresh registers.
TEST_F(DebugTargetRemoteTest, AChangeOfControlRefetches) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  ASSERT_TRUE(soon([&] {
    frame(pc_interest());
    const char* why = nullptr;
    return target_->has_state(why);
  }));
  frame(pc_interest());
  ASSERT_TRUE(settle());
  std::uint64_t const before = target_->refreshes();
  kcpc::Event e;
  e.opcode = Opcode::kEvtControlChanged;
  e.reason = kcpc::kControlTaken;
  server_.post(e);
  EXPECT_TRUE(soon([&] {
    frame(pc_interest());
    return target_->refreshes() > before;
  }));
}

// A fetch whose caller gave up is not refreshed for any longer: the next
// refresh reads only what is still asked for.
TEST_F(DebugTargetRemoteTest, AnAbandonedFetchStopsBeingServed) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  reads_.refuse = Status::kBusy;  // the first fetch can only time out
  std::shared_ptr<const remote::DebugSnapshot> snap;
  EXPECT_FALSE(target_->fetch(
      {{dbg::View::kCpuRam, dbg::Anchor::kAbsolute, 0x9000, 2, false}}, 100,
      snap));
  reads_.refuse = Status::kOk;
  ASSERT_TRUE(target_->fetch(
      {{dbg::View::kCpu, dbg::Anchor::kAbsolute, 0x4000, 2, false}}, kWaitMs,
      snap));
  ASSERT_NE(snap, nullptr);
  EXPECT_TRUE(snap->has(dbg::View::kCpu, 0x4000, 2));
  EXPECT_FALSE(snap->has(dbg::View::kCpuRam, 0x9000, 1))
      << "the abandoned fetch's range was still read";
}

// Two fetches at once keep their own ranges: one timing out takes nothing
// from the other.
TEST_F(DebugTargetRemoteTest, ConcurrentFetchesKeepTheirOwnRanges) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  gate_.close();
  std::shared_ptr<const remote::DebugSnapshot> slow;
  bool slow_ok = false;
  std::thread waiter([&] {
    slow_ok = target_->fetch(
        {{dbg::View::kCpu, dbg::Anchor::kAbsolute, 0x5000, 4, false}}, kWaitMs,
        slow);
  });
  ASSERT_TRUE(soon([&] { return gate_.someone_waiting(); }));
  std::shared_ptr<const remote::DebugSnapshot> quick;
  EXPECT_FALSE(target_->fetch(
      {{dbg::View::kCpu, dbg::Anchor::kAbsolute, 0x6000, 4, false}}, 50,
      quick));
  gate_.open();
  waiter.join();
  ASSERT_TRUE(slow_ok) << "the other fetch's timeout took this one's forcing";
  ASSERT_NE(slow, nullptr);
  EXPECT_TRUE(slow->has(dbg::View::kCpu, 0x5000, 4))
      << "the other fetch's timeout took this one's ranges";
}

// With the Stack open on a running core, its return-address context (which
// moves with every refresh) does not make refreshes run back to back: they
// keep the 10 Hz pace.
TEST_F(DebugTargetRemoteTest, StackContextKeepsTheRunningPace) {
  run_.paused = false;
  ASSERT_TRUE(start_session()) << session_.status().why;
  // Every REGS_GET finds other values on the stack, as on a running core.
  std::atomic<int> turn{0};
  pc_override_ = -1;
  auto shown = [&] {
    kcpc::Regs const want = kcpc_fake::FakeReads::regs();
    std::vector<dbg::Interest> v = {
        {dbg::View::kCpu, dbg::Anchor::kSp, 0, 64, false}};
    // What the Stack derives from the shown values: three bytes before each.
    for (int i = 0; i < 8; ++i) {
      int const at = (want.sp + (i * 2)) & 0xFFFF;
      int const value =
          reads_.memory[at] | (reads_.memory[(at + 1) & 0xFFFF] << 8);
      v.push_back({dbg::View::kCpu, dbg::Anchor::kAbsolute,
                   (value + (turn.load() * 0x100)) & 0xFFFF, 3, false,
                   /*derived=*/true});
    }
    return v;
  };
  ASSERT_TRUE(soon([&] {
    frame(shown());
    const char* why = nullptr;
    return target_->has_state(why);
  }));
  std::uint64_t const before = target_->refreshes();
  auto const t0 = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - t0 <
         std::chrono::milliseconds(500)) {
    turn.fetch_add(1);  // the values move: last frame's context is not there
    frame(shown());
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  std::uint64_t const made = target_->refreshes() - before;
  EXPECT_GE(made, 2u) << "the running core was not refreshed at all";
  EXPECT_LE(made, 9u) << made << " refreshes in 0.5 s: back to back, not 10 Hz";
}

// -- How a step ends --------------------------------------------------------

// The core's own stop for the step, posted before its reply.
TEST_F(DebugTargetRemoteTest, AStepEndsOnItsStopPostedBeforeTheReply) {
  run_.paused = true;
  step_hook_ = [this](const kcpc::Cause& cause) {
    post_stop(kcpc::StopReason::kStepDone, cause.client, cause.request);
  };
  ASSERT_TRUE(start_session()) << session_.status().why;
  target_->step_in();
  std::string outcome = "?";
  ASSERT_TRUE(target_->wait_step_done(kWaitMs, outcome));
  EXPECT_EQ(outcome, "");
}

// Somebody else's pause ends a walk, also when its stop overtakes the
// step's reply on its way to the session thread.
TEST_F(DebugTargetRemoteTest, SomebodysPauseBeforeTheReplyEndsTheStep) {
  run_.paused = true;
  step_hook_ = [this](const kcpc::Cause&) {
    post_stop(kcpc::StopReason::kPaused, 99, 7);
  };
  ASSERT_TRUE(start_session()) << session_.status().why;
  target_->step_over();
  std::string outcome = "?";
  ASSERT_TRUE(target_->wait_step_done(2000, outcome))
      << "the pause was dropped and the step waits for its deadline";
}

TEST_F(DebugTargetRemoteTest, SomebodysPauseAfterTheReplyEndsTheStep) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  target_->step_out();
  ASSERT_TRUE(soon([&] { return run_.steps.load() == 1; }));
  ASSERT_TRUE(settle());
  ASSERT_TRUE(target_->step_running());
  post_stop(kcpc::StopReason::kPaused, 99, 7);
  std::string outcome;
  EXPECT_TRUE(target_->wait_step_done(2000, outcome));
}

// Our own pause, sent before the step, does not end it.
TEST_F(DebugTargetRemoteTest, OurEarlierPauseDoesNotEndTheStep) {
  run_.paused = true;
  step_hook_ = [this](const kcpc::Cause& cause) {
    post_stop(kcpc::StopReason::kPaused, cause.client, cause.request - 1);
  };
  ASSERT_TRUE(start_session()) << session_.status().why;
  target_->step_over();
  ASSERT_TRUE(soon([&] { return run_.steps.load() == 1; }));
  ASSERT_TRUE(settle());
  EXPECT_TRUE(target_->step_running())
      << "the stop of a pause sent before the step ended the step";
  post_stop(kcpc::StopReason::kStepDone, run_.last_cause.client,
            run_.last_cause.request);
  std::string outcome;
  EXPECT_TRUE(target_->wait_step_done(kWaitMs, outcome));
}

// Lost events may have held the step's stop.
TEST_F(DebugTargetRemoteTest, AnOverrunEndsTheStep) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  target_->step_over();
  ASSERT_TRUE(soon([&] { return run_.steps.load() == 1; }));
  ASSERT_TRUE(settle());
  ASSERT_TRUE(target_->step_running());
  kcpc::Event e;
  e.opcode = Opcode::kEvtOverrun;
  e.dropped = 3;
  server_.post(e);
  std::string outcome;
  EXPECT_TRUE(target_->wait_step_done(2000, outcome));
}

// A stop that never comes: the step is given up after its deadline.
TEST_F(DebugTargetRemoteTest, AStepWithoutAStopEndsAtItsDeadline) {
  run_.paused = true;
  remote::DebugTiming t = test_timing();
  t.step_timeout_ms = 50;
  t.step_grace_ms = 50;
  ASSERT_TRUE(start_session(t)) << session_.status().why;
  target_->step_over();
  ASSERT_TRUE(soon([&] { return run_.steps.load() == 1; }));
  EXPECT_EQ(run_.last_step.timeout_ms, 50u);
  std::string outcome;
  ASSERT_TRUE(target_->wait_step_done(2000, outcome));
  EXPECT_NE(outcome.find("never said"), std::string::npos) << outcome;
}

// -- The start-up order ---------------------------------------------------

namespace {

// A service whose on_connected() waits for the test.
class HeldService : public remote::SessionService {
 public:
  void on_connected(kcpc::Client&) override {
    entered = true;
    gate.pass();
  }
  void on_disconnected() override {}
  void on_event(const kcpc::ClientEvent&) override {}
  int service(kcpc::Client&) override { return -1; }
  Gate gate;
  std::atomic<bool> entered{false};
};

}  // namespace

// Whoever waits for the link to say connected may use the service at once:
// the service hears of the connection first.
TEST_F(DebugTargetRemoteTest, TheServiceKnowsOfTheConnectionBeforeTheLink) {
  HeldService held;
  held.gate.close();
  remote::Options o;
  o.port = server_.port();
  o.service = &held;
  session_.start(o);
  ASSERT_TRUE(soon([&] { return held.entered.load(); }));
  EXPECT_FALSE(session_.wait_link(remote::Link::kConnected, 200))
      << "the link said connected while the service was still being told";
  held.gate.open();
  EXPECT_TRUE(session_.wait_link(remote::Link::kConnected, kWaitMs));
  session_.stop();
}

// -- The text IPC's error paths -------------------------------------------

TEST_F(DebugTargetRemoteTest, TheTextIpcRefusesWhatItCannotDo) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  auto ipc = [this](std::vector<std::string> args) {
    return remote::debug_ipc(*target_, args);
  };
  EXPECT_EQ(ipc({"mem", "0x10000", "1"}).rfind("ERR 400 bad-range", 0), 0u);
  EXPECT_EQ(ipc({"mem", "0", "0x10001"}).rfind("ERR 400 bad-range", 0), 0u);
  EXPECT_EQ(ipc({"disasm", "0", "257"}).rfind("ERR 400 bad-range", 0), 0u);
  EXPECT_EQ(ipc({"poke", "0", "0x100"}).rfind("ERR 400 bad-args", 0), 0u);
  EXPECT_EQ(ipc({"reg", "set", "XY", "1"}).rfind("ERR 400 bad-reg", 0), 0u);
  EXPECT_EQ(ipc({"reg", "set", "I", "0x100"}).rfind("ERR 400 bad-args", 0), 0u);
  EXPECT_EQ(ipc({"step", "sideways"}).rfind("ERR 400 usage", 0), 0u);
  EXPECT_EQ(ipc({"step", "to"}).rfind("ERR 400 bad-args", 0), 0u);
  // A step while one is under way.
  target_->step_over();
  ASSERT_TRUE(soon([&] { return run_.steps.load() == 1; }));
  EXPECT_EQ(ipc({"step", "in"}).rfind("ERR 409 busy", 0), 0u);
  post_stop(kcpc::StopReason::kStepDone, run_.last_cause.client,
            run_.last_cause.request);
  std::string outcome;
  ASSERT_TRUE(target_->wait_step_done(kWaitMs, outcome));
  // reg set: what the window's commit sends; step to: Run to here.
  EXPECT_EQ(ipc({"reg", "set", "hl", "0xBEEF"}), "OK\n");
  EXPECT_EQ(writes_.last_mask, 1U << 3);
  EXPECT_EQ(writes_.last_regs.hl, 0xBEEF);
  EXPECT_EQ(ipc({"reg", "set", "PC", "&4000"}), "OK\n");
  EXPECT_EQ(writes_.last_mask, kcpc::kRegBitPc);
  step_hook_ = [this](const kcpc::Cause& cause) {
    post_stop(kcpc::StopReason::kStepDone, cause.client, cause.request);
  };
  EXPECT_EQ(ipc({"step", "to", "0x4004"}), "OK\n");
  EXPECT_EQ(run_.last_step.mode,
            static_cast<std::uint8_t>(kcpc::StepMode::kTo));
  EXPECT_EQ(run_.last_step.addr, 0x4004);
  std::string const state = ipc({"state"});
  EXPECT_NE(state.find(" control=1"), std::string::npos) << state;
  EXPECT_NE(state.find(" age_ms="), std::string::npos) << state;
  // A core that does not answer: the read times out.
  gate_.close();
  EXPECT_EQ(ipc({"regs"}).rfind("ERR 504 timeout", 0), 0u);
  gate_.open();
}

// Against a core that answers only at its 20 ms frame boundary, while it
// runs: a refresh costs a few boundaries (the core's server answers one
// read of a connection per boundary), never a timeout's worth, and the
// running cap keeps it to a handful of requests.
TEST_F(DebugTargetRemoteTest, ARefreshOfAPacedRunningCoreIsBounded) {
  run_.paused = false;
  paced_ms_ = 20;
  ASSERT_TRUE(start_session()) << session_.status().why;
  // The four windows' ranges: registers, Disassembly around PC, a Memory
  // Hex page, the Stack and its probes.
  std::vector<dbg::Interest> shown = {
      {dbg::View::kCpu, dbg::Anchor::kPc, 0, 1, false},
      {dbg::View::kCpu, dbg::Anchor::kPc, -16, 272, false},
      {dbg::View::kCpuRam, dbg::Anchor::kAbsolute, 0x0000, 512, false},
      {dbg::View::kCpu, dbg::Anchor::kSp, 0, 64, false}};
  for (int i = 0; i < 8; ++i) {
    shown.push_back(
        {dbg::View::kCpu, dbg::Anchor::kAbsolute, 0x1000 * (i + 1), 3, false});
  }
  std::uint64_t const before = target_->refreshes();
  ASSERT_TRUE(soon([&] {
    frame(shown);
    return target_->refreshes() >= before + 6;
  }));
  remote::DebugState const s = target_->state();
  // REGS_GET, MEM_INFO (every few refreshes), then at most two reads per
  // view per phase: CPU and RAM absolute, CPU anchored.
  EXPECT_LE(s.refresh_requests, 2 + (3 * 2)) << "the running cap did not hold";
  // A few boundaries per request (a hardened build on a shared CI runner
  // took 767 ms for seven), never the seconds a blocking path with per-call
  // timeouts would take, and clear of the 2 s budget that gives a refresh up.
  EXPECT_LE(s.refresh_ms, 1500)
      << s.refresh_requests << " requests took " << s.refresh_ms << " ms";
}

// An edit sent while a refresh is in flight drops that refresh: its replies
// read the core before the edit, and must never be shown after it.
TEST_F(DebugTargetRemoteTest, AnEditDropsTheRefreshInFlight) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  std::vector<dbg::Interest> const shown = {
      {dbg::View::kCpu, dbg::Anchor::kAbsolute, 0x4000, 4, false}};
  ASSERT_TRUE(frames_until_known(shown));
  std::uint8_t const was = target_->read(dbg::View::kCpu, 0x4000);
  frame(shown);
  ASSERT_TRUE(settle());
  gate_.close();
  post_stop(kcpc::StopReason::kPaused);  // a refresh, held at REGS_GET
  ASSERT_TRUE(soon([&] {
    frame(shown);
    return gate_.someone_waiting();
  }));
  std::uint64_t const before = target_->refreshes();
  std::uint64_t const ticket =
      target_->submit_write(0x4000, static_cast<byte>(was ^ 0xFF));
  // The session thread took the write (it dropped the held refresh, and
  // sits in the write's request behind it): idle again, with the refresh
  // still held. Opening the gate before that would let the old refresh
  // land first.
  ASSERT_TRUE(soon([&] { return target_->idle(); }));
  ASSERT_TRUE(gate_.someone_waiting());
  gate_.open();
  std::string error = "?";
  ASSERT_TRUE(target_->wait_action(ticket, kWaitMs, error));
  EXPECT_EQ(error, "");
  ASSERT_TRUE(soon([&] {
    frame(shown);
    return target_->read(dbg::View::kCpu, 0x4000) == (was ^ 0xFF);
  }));
  ASSERT_TRUE(settle());
  EXPECT_EQ(target_->refreshes(), before + 1)
      << "the refresh read before the edit was published after it";
}

// One list says which DevTools window a --connect frontend draws, and every
// consumer gives the same answer: the window table, DevToolsUI against a
// remote target (what it draws, what its menus offer), the menus' shared
// predicate and the frontend's `devtools show`.
TEST_F(DebugTargetRemoteTest, EveryConsumerAgreesWhichWindowsAreOnTheWire) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  koncpc_test::HeadlessImGui gui;
  DevToolsUI dt;
  dt.set_debug_target(target_.get());
  for (const DevToolsWindowInfo& w : kDevToolsWindows) dt.toggle_window(w.key);
  ASSERT_TRUE(soon([&] {
    gui.frame([&dt] { dt.render(); });
    const char* why = nullptr;
    return target_->has_state(why);
  }));
  gui.settled_frames([&dt] { dt.render(); });
  int const port = koncpc_connect_port();
  koncpc_connect_set_port(1);  // the menus' predicate asks the mode
  for (const DevToolsWindowInfo& w : kDevToolsWindows) {
    bool const wire = w.on_the_wire;
    EXPECT_EQ(koncpc_debug_window_on_the_wire(w.key), wire) << w.key;
    EXPECT_EQ(koncpc_debug_window_available(w.key), wire) << w.key;
    EXPECT_EQ(dt.window_available(w.key), wire) << w.key;
    EXPECT_EQ(dt.window_drawn(w.key), wire) << w.key;
    std::optional<std::string> const reply =
        koncpc_connect_ipc({"devtools", "show", w.key}, {});
    EXPECT_EQ(!reply.has_value(), wire) << w.key;
    if (reply) EXPECT_EQ(reply->rfind("ERR 409 not-on-the-wire", 0), 0u);
  }
  EXPECT_FALSE(koncpc_debug_window_available("$vkbd"));
  koncpc_connect_set_port(port);
  EXPECT_TRUE(koncpc_debug_window_available("breakpoints"))
      << "locally every window is offered";
}

// `reg set` sends the named register and nothing else, even when it already
// holds the value, so a register another client set meanwhile survives.
TEST_F(DebugTargetRemoteTest, RegSetSendsOnlyTheNamedRegister) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  std::shared_ptr<const remote::DebugSnapshot> snap;
  ASSERT_TRUE(target_->fetch(pc_interest(), kWaitMs, snap));
  EXPECT_EQ(remote::debug_ipc(
                *target_, {"reg", "set", "HL", std::to_string(snap->regs.hl)}),
            "OK\n");
  EXPECT_EQ(writes_.last_mask, 1U << 3) << "a value it already held";
  EXPECT_EQ(writes_.last_regs.hl, snap->regs.hl);
  EXPECT_EQ(remote::debug_ipc(*target_, {"reg", "set", "HL", "0"}), "OK\n");
  EXPECT_EQ(writes_.last_mask, 1U << 3)
      << "BC and the others must not be rewritten from a snapshot";
  EXPECT_EQ(writes_.last_regs.hl, 0);
  EXPECT_EQ(remote::debug_ipc(*target_, {"reg", "set", "R", "0x7F"}), "OK\n");
  EXPECT_EQ(writes_.last_mask, 1U << 13);
  EXPECT_EQ(writes_.last_regs.r, 0x7F);
}

// -----------------------------------------------
// The Breakpoints and Symbols windows over the wire (beads-3sp.7): copies of
// the core's lists, read while a window shows them, again after the core
// says they changed, edited by this client's requests.
// -----------------------------------------------

namespace {

// One render frame of windows that show the lists, as DevToolsUI reads them
// (the generation every frame, the lists when it moved).
struct ListFrame {
  std::uint64_t bp_generation = 0;
  std::uint64_t sym_generation = 0;
};

ListFrame list_frame(remote::DebugTarget& t, bool bps, bool syms) {
  t.begin_frame();
  ListFrame f;
  if (bps) f.bp_generation = t.breakpoint_generation();
  if (syms) f.sym_generation = t.symbol_generation();
  return f;
}

std::vector<BreakpointSnapshot> exec_breakpoints(remote::DebugTarget& t) {
  std::vector<BreakpointSnapshot> bps;
  std::vector<WatchpointSnapshot> wps;
  std::vector<IOBreakpointSnapshot> iobps;
  t.breakpoint_snapshots(bps, wps, iobps);
  return bps;
}

kcpc::BpEntry exec_entry(std::uint16_t addr) {
  kcpc::BpEntry e;
  e.kind = static_cast<std::uint8_t>(kcpc::BpKind::kExec);
  e.addr = addr;
  return e;
}

}  // namespace

TEST(DebugListsFrom, EveryKindLandsInItsListWithItsFields) {
  std::vector<kcpc::BpEntry> entries(4);
  entries[0] = exec_entry(0x0038);
  entries[0].pass_count = 3;
  entries[0].hit_count = 2;
  entries[0].condition = "a = 1";
  entries[1].kind = static_cast<std::uint8_t>(kcpc::BpKind::kWatch);
  entries[1].access = kcpc::kBpAccessWrite;
  entries[1].addr = 0xBE80;
  entries[1].len_or_mask = 2;
  entries[2].kind = static_cast<std::uint8_t>(kcpc::BpKind::kIo);
  entries[2].access = kcpc::kBpAccessRead;
  entries[2].addr = 0x7F00;
  entries[2].len_or_mask = 0xFF00;
  entries[2].hit_count = 9;
  entries[3].kind = 7;  // a kind this frontend does not know
  remote::DebugLists lists;
  remote::debug_lists_from(entries, lists);
  ASSERT_EQ(lists.bps.size(), 1u);
  EXPECT_EQ(lists.bps[0].address, 0x0038u);
  EXPECT_EQ(lists.bps[0].type, NORMAL);
  EXPECT_EQ(lists.bps[0].pass_count, 3);
  EXPECT_EQ(lists.bps[0].hit_count, 2);
  EXPECT_EQ(lists.bps[0].condition_str, "a = 1");
  ASSERT_EQ(lists.wps.size(), 1u);
  EXPECT_EQ(lists.wps[0].address, 0xBE80u);
  EXPECT_EQ(lists.wps[0].length, 2);
  EXPECT_EQ(lists.wps[0].type, WRITE);
  ASSERT_EQ(lists.iobps.size(), 1u);
  EXPECT_EQ(lists.iobps[0].port, 0x7F00);
  EXPECT_EQ(lists.iobps[0].mask, 0xFF00);
  EXPECT_EQ(lists.iobps[0].dir, IO_IN);
  EXPECT_EQ(lists.iobps[0].hit_count, 9);
  EXPECT_EQ(lists.entries.size(), 4u) << "the raw entries are kept";
}

namespace {

// Draws list windows for `ms` of wall time, a frame every 5 ms: long enough
// for any timer of the target's (the timings below) to have fired many times.
void list_frames_for(remote::DebugTarget& t, int ms) {
  auto const until =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  while (std::chrono::steady_clock::now() < until) {
    list_frame(t, true, true);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
}

// Short timers: a paused poll every 50 ms, a running one every 20 ms. The
// lists must ride none of them.
remote::DebugTiming fast_poll_timing() {
  remote::DebugTiming t;
  t.paused_ms = 50;
  t.running_ms = 20;
  return t;
}

}  // namespace

// The lists are read only while a window shows them, and not again until
// something says they changed: no poll, paused or running, however short
// the memory refresh's timers are.
TEST_F(DebugTargetRemoteTest, TheListsAreReadOnlyWhileAWindowShowsThem) {
  breakpoints_.entries = {exec_entry(0x0038)};
  {
    std::scoped_lock const lock(devtools_.mutex);
    devtools_.symbols = {{0x4000, "screen_base"}};
  }
  run_.paused = true;
  ASSERT_TRUE(start_session(fast_poll_timing())) << session_.status().why;
  for (int i = 0; i < 5; ++i) list_frame(*target_, false, false);
  ASSERT_TRUE(settle());
  EXPECT_EQ(breakpoints_.lists.load(), 0) << "no window shows breakpoints";
  {
    std::scoped_lock const lock(devtools_.mutex);
    EXPECT_EQ(devtools_.sym_lists, 0) << "no window shows symbols";
  }
  // A window opens.
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, true);
    return exec_breakpoints(*target_).size() == 1 &&
           target_->symbol_at(0x4000) == "screen_base";
  }));
  EXPECT_EQ(exec_breakpoints(*target_)[0].address, 0x0038u);
  word addr = 0;
  EXPECT_TRUE(target_->symbol_address("screen_base", addr));
  EXPECT_EQ(addr, 0x4000);
  ASSERT_TRUE(settle());
  int const lists = breakpoints_.lists.load();
  int sym_lists = 0;
  {
    std::scoped_lock const lock(devtools_.mutex);
    sym_lists = devtools_.sym_lists;
  }
  // Frames go on, with a memory range shown so the paused poll (every
  // 50 ms) really runs, until it has fired four times; nothing changes on
  // the core: the lists are not read again.
  std::uint64_t const polls = target_->refreshes() + 4;
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, true);
    target_->want({dbg::View::kCpu, dbg::Anchor::kPc, 0, 4, false});
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return target_->refreshes() >= polls;
  })) << "the paused poll never ran";
  ASSERT_TRUE(settle());
  EXPECT_EQ(breakpoints_.lists.load(), lists) << "the breakpoints were polled";
  std::scoped_lock const lock(devtools_.mutex);
  EXPECT_EQ(devtools_.sym_lists, sym_lists) << "the symbols were polled";
}

TEST_F(DebugTargetRemoteTest, TheListsOfARunningCoreAreNotPolledEither) {
  breakpoints_.entries = {exec_entry(0x0038)};
  run_.paused = false;
  ASSERT_TRUE(start_session(fast_poll_timing())) << session_.status().why;
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, true);
    return exec_breakpoints(*target_).size() == 1;
  }));
  ASSERT_TRUE(settle());
  int const lists = breakpoints_.lists.load();
  int sym_lists = 0;
  {
    std::scoped_lock const lock(devtools_.mutex);
    sym_lists = devtools_.sym_lists;
  }
  // A memory range shown too, so the running refresh (every 20 ms) runs,
  // until it has fired eight times.
  std::uint64_t const polls = target_->refreshes() + 8;
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, true);
    target_->want({dbg::View::kCpu, dbg::Anchor::kPc, 0, 4, false});
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return target_->refreshes() >= polls;
  })) << "the running refresh never ran";
  ASSERT_TRUE(settle());
  EXPECT_EQ(breakpoints_.lists.load(), lists) << "the breakpoints were polled";
  std::scoped_lock const lock(devtools_.mutex);
  EXPECT_EQ(devtools_.sym_lists, sym_lists) << "the symbols were polled";
}

// An edit made on the core by someone else (its text IPC, another client)
// reaches the windows through the event alone.
TEST_F(DebugTargetRemoteTest, AnEditOnTheCoreShowsUpThroughItsEvent) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, true);
    std::shared_ptr<const remote::DebugLists> const l =
        target_->breakpoint_list();
    std::shared_ptr<const remote::DebugSymbols> const s =
        target_->symbol_table();
    return l != nullptr && l->known && s != nullptr && s->known;
  }));
  ASSERT_TRUE(settle());
  EXPECT_TRUE(exec_breakpoints(*target_).empty());
  std::uint64_t const bp_gen = list_frame(*target_, true, true).bp_generation;

  // The core's `bp add 0x1234` (no request of this client's): the lists
  // change and the event says so.
  breakpoints_.entries.push_back(exec_entry(0x1234));
  kcpc::Cause none;
  std::uint64_t generation = 0;
  breakpoints_.changed(server_, none, generation);
  ASSERT_TRUE(soon([&] {
    return list_frame(*target_, true, true).bp_generation != bp_gen &&
           exec_breakpoints(*target_).size() == 1;
  })) << "a breakpoint set on the core never showed";
  EXPECT_EQ(exec_breakpoints(*target_)[0].address, 0x1234u);
  EXPECT_EQ(target_->state().bp_generation, generation);

  // The core's `sym add 0x8000 entry`.
  {
    std::scoped_lock const lock(devtools_.mutex);
    devtools_.symbols.push_back({0x8000, "entry"});
    devtools_.changed(server_, none);
  }
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, true);
    return target_->symbol_at(0x8000) == "entry";
  })) << "a symbol added on the core never showed";
}

// The hit counts move without an event: the breakpoints are read again
// after every stop.
TEST_F(DebugTargetRemoteTest, TheHitCountsAreReadAgainAfterAStop) {
  breakpoints_.entries = {exec_entry(0x0038)};
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, false);
    return exec_breakpoints(*target_).size() == 1;
  }));
  ASSERT_TRUE(settle());
  breakpoints_.entries[0].hit_count = 5;
  post_stop(kcpc::StopReason::kBreakpoint);
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, false);
    std::vector<BreakpointSnapshot> const bps = exec_breakpoints(*target_);
    return bps.size() == 1 && bps[0].hit_count == 5;
  })) << "the hit count of a stop never showed";
}

// The windows' edits are this client's requests, with the fields the
// windows gave, and the copy follows.
TEST_F(DebugTargetRemoteTest, BreakpointEditsAreThisClientsRequests) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  std::uint32_t const me = session_.status().client_id;
  auto wait_adds = [this](int n) {
    return soon([&] { return breakpoints_.adds.load() == n; });
  };
  // The window has read the core's (empty) list: an add is decided from it.
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, false);
    std::shared_ptr<const remote::DebugLists> const l =
        target_->breakpoint_list();
    return l != nullptr && l->known;
  }));
  target_->add_breakpoint(0x1234);
  ASSERT_TRUE(wait_adds(1));
  EXPECT_EQ(breakpoints_.last_cause.client, me);
  EXPECT_EQ(breakpoints_.last_entry.kind,
            static_cast<std::uint8_t>(kcpc::BpKind::kExec));
  EXPECT_EQ(breakpoints_.last_entry.addr, 0x1234);
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, false);
    std::vector<BreakpointSnapshot> const bps = exec_breakpoints(*target_);
    return bps.size() == 1 && bps[0].address == 0x1234u;
  })) << "the copy never showed the breakpoint this frontend added";

  std::string error = "?";
  dbg::EditTicket ticket = 0;
  EXPECT_TRUE(target_->add_breakpoint_cond(0x2000, "a = 1", 3, error, ticket));
  EXPECT_EQ(error, "");
  EXPECT_NE(ticket, 0u);
  ASSERT_TRUE(wait_adds(2));
  EXPECT_EQ(breakpoints_.last_entry.addr, 0x2000);
  EXPECT_EQ(breakpoints_.last_entry.condition, "a = 1");
  EXPECT_EQ(breakpoints_.last_entry.pass_count, 3u);

  ASSERT_TRUE(target_->add_watchpoint(0xBE80, 2, WRITE, error, ticket));
  ASSERT_TRUE(wait_adds(3));
  EXPECT_EQ(breakpoints_.last_entry.kind,
            static_cast<std::uint8_t>(kcpc::BpKind::kWatch));
  EXPECT_EQ(breakpoints_.last_entry.access, kcpc::kBpAccessWrite);
  EXPECT_EQ(breakpoints_.last_entry.len_or_mask, 2);

  ASSERT_TRUE(
      target_->add_io_breakpoint(0x7F00, 0xFF00, IO_OUT, error, ticket));
  ASSERT_TRUE(wait_adds(4));
  EXPECT_EQ(breakpoints_.last_entry.kind,
            static_cast<std::uint8_t>(kcpc::BpKind::kIo));
  EXPECT_EQ(breakpoints_.last_entry.access, kcpc::kBpAccessWrite);
  EXPECT_EQ(breakpoints_.last_entry.len_or_mask, 0xFF00);

  // Deletes name the entry by kind and address (and mask, for I/O), not by
  // its place in a list.
  WatchpointSnapshot wp{0xBE80, 2, WRITE, 0, 0, ""};
  target_->del_watchpoint(7, wp);
  ASSERT_TRUE(soon([&] { return breakpoints_.dels.load() == 1; }));
  EXPECT_EQ(breakpoints_.last_del.kind,
            static_cast<std::uint8_t>(kcpc::BpKind::kWatch));
  EXPECT_EQ(breakpoints_.last_del.addr, 0xBE80);
  IOBreakpointSnapshot io{0x7F00, 0xFF00, IO_OUT, "", 0, 0};
  target_->del_io_breakpoint(9, io);
  ASSERT_TRUE(soon([&] { return breakpoints_.dels.load() == 2; }));
  EXPECT_EQ(breakpoints_.last_del.kind,
            static_cast<std::uint8_t>(kcpc::BpKind::kIo));
  EXPECT_EQ(breakpoints_.last_del.len_or_mask, 0xFF00);
  target_->del_breakpoint(0x1234);
  ASSERT_TRUE(soon([&] { return breakpoints_.dels.load() == 3; }));
  EXPECT_EQ(breakpoints_.last_del.kind,
            static_cast<std::uint8_t>(kcpc::BpKind::kExec));
  target_->clear_breakpoints(dbg::BpList::kWatch);
  ASSERT_TRUE(soon([&] { return breakpoints_.clears.load() == 1; }));
  EXPECT_EQ(breakpoints_.last_clear_kind,
            static_cast<std::uint8_t>(kcpc::BpKind::kWatch));
  EXPECT_EQ(breakpoints_.last_cause.client, me);
}

TEST_F(DebugTargetRemoteTest, SymbolEditsAndLoadsGoToTheCore) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  std::string error = "?";
  ASSERT_TRUE(target_->wait_action(target_->submit_sym_add(0x8000, "entry"),
                                   kWaitMs, error));
  EXPECT_EQ(error, "");
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, false, true);
    return target_->symbol_at(0x8000) == "entry";
  }));
  // Load: the core reads the file, by a path made absolute here.
  target_->load_symbols("game.sym");
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, false, true);
    return target_->symbol_at(0xC000) == "rom_entry";
  }));
  {
    std::scoped_lock const lock(devtools_.mutex);
    EXPECT_TRUE(std::filesystem::path(devtools_.last_load_path).is_absolute())
        << devtools_.last_load_path;
  }
  std::vector<std::pair<word, std::string>> const listed =
      target_->symbols("rom");
  ASSERT_EQ(listed.size(), 2u);
  EXPECT_EQ(listed[0].second, "rom_entry");
  target_->del_symbol("entry");
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, false, true);
    return target_->symbol_at(0x8000).empty();
  }));
  // Save writes the copy this frontend shows.
  std::filesystem::path const file =
      std::filesystem::temp_directory_path() /
      ("debug_target_remote_test_" + std::to_string(unique_pid()) + ".sym");
  ASSERT_TRUE(target_->save_symbols(file.string()));
  Symfile const saved(file.string());
  EXPECT_EQ(saved.lookupAddr(0xC003), "rom_name");
  std::error_code ec;
  std::filesystem::remove(file, ec);
  // A refusal reaches the user.
  std::vector<std::string> notes;
  target_->set_notify([&notes](const std::string& n) { notes.push_back(n); });
  ASSERT_TRUE(target_->wait_action(target_->submit_sym_del("nonesuch"), kWaitMs,
                                   error));
  EXPECT_FALSE(error.empty());
  target_->poll_step_outcome();
  ASSERT_EQ(notes.size(), 1u);
  EXPECT_EQ(notes[0].rfind("Symbol: ", 0), 0u) << notes[0];
}

TEST_F(DebugTargetRemoteTest, AnObserverIsToldWhyItCannotEditTheLists) {
  kcpc::Client other;
  kcpc::ClientOptions options;
  options.role = kcpc::Role::kController;
  kcpc::Result r;
  ASSERT_TRUE(other.connect(server_.port(), options, r)) << r.message;
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  std::vector<std::string> notes;
  target_->set_notify([&notes](const std::string& n) { notes.push_back(n); });
  std::string error;
  ASSERT_TRUE(target_->wait_action(target_->submit_bp_add(exec_entry(0x38)),
                                   kWaitMs, error));
  EXPECT_EQ(error, "another client controls the core");
  ASSERT_TRUE(target_->wait_action(target_->submit_sym_add(0x38, "irq"),
                                   kWaitMs, error));
  EXPECT_EQ(error, "another client controls the core");
  EXPECT_EQ(breakpoints_.adds.load(), 0);
  target_->poll_step_outcome();
  ASSERT_EQ(notes.size(), 2u);
  EXPECT_EQ(notes[0], "Breakpoint: another client controls the core");
  // The lists still show: anyone may read them.
  breakpoints_.entries = {exec_entry(0x0038)};
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, false);
    return exec_breakpoints(*target_).size() == 1;
  }));
}

TEST_F(DebugTargetRemoteTest, ALostCoreLeavesNoListsToDraw) {
  breakpoints_.entries = {exec_entry(0x0038)};
  {
    std::scoped_lock const lock(devtools_.mutex);
    devtools_.symbols = {{0x4000, "screen_base"}};
  }
  ASSERT_TRUE(start_session()) << session_.status().why;
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, true);
    return exec_breakpoints(*target_).size() == 1 &&
           !target_->symbol_at(0x4000).empty();
  }));
  server_.stop();
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, true);
    return exec_breakpoints(*target_).empty() &&
           target_->symbol_at(0x4000).empty();
  })) << "a lost core's breakpoints and symbols were still shown";
}

// The Breakpoints, Symbols and Disassembly windows drawn against the remote
// target: they list the core's entries, label the core's symbols, and the
// Disassembly gutter sets a breakpoint on the core.
TEST_F(DebugTargetRemoteTest, TheListWindowsDrawTheRemoteCore) {
  kcpc::Regs const regs = kcpc_fake::FakeReads::regs();
  breakpoints_.entries = {exec_entry(0x3A5C)};
  {
    std::scoped_lock const lock(devtools_.mutex);
    devtools_.symbols = {{0x3A5C, "core_only_symbol"},
                         {regs.pc, "core_pc_label"}};
  }
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  // This process's own lists say something else entirely.
  g_symfile.clear();
  g_symfile.addSymbol(0x3A5C, "local_symbol");
  z80_clear_breakpoints();
  z80_add_breakpoint(0x5A5A);
  koncpc_test::HeadlessImGui gui;
  DevToolsUI dt;
  dt.set_debug_target(target_.get());
  for (const char* w : {"breakpoints", "symbols", "disassembly"}) {
    dt.toggle_window(w);
  }
  std::string text;
  auto draw = [&] {
    return gui.frame([&dt, &text] {
      ImGui::LogToBuffer();
      dt.render();
      text = ImGui::GetCurrentContext()->LogBuffer.c_str();
      ImGui::LogFinish();
    });
  };
  ASSERT_TRUE(soon([&] {
    draw();
    return text.find("core_pc_label") != std::string::npos &&
           text.find("3A5C core_only_symbol") != std::string::npos;
  })) << text;
  EXPECT_TRUE(dt.window_drawn("breakpoints"));
  EXPECT_TRUE(dt.window_drawn("symbols"));
  EXPECT_EQ(text.find("local_symbol"), std::string::npos)
      << "a window printed this process's symbol";
  EXPECT_EQ(text.find("5A5A"), std::string::npos)
      << "a window printed this process's breakpoint";
  EXPECT_EQ(breakpoints_.adds.load(), 0);

  // A click down the Disassembly gutter sets a breakpoint on the core.
  ImGuiWindow* win = ImGui::FindWindowByName("Disassembly");
  ASSERT_NE(win, nullptr);
  auto click = [&](float x, float y) {
    ImGui::GetIO().AddMousePosEvent(x, y);
    draw();
    ImGui::GetIO().AddMouseButtonEvent(0, true);
    draw();
    ImGui::GetIO().AddMouseButtonEvent(0, false);
    draw();
  };
  float const x = win->WorkRect.Min.x + ImGui::GetStyle().WindowPadding.x +
                  (ImGui::GetFrameHeight() * 0.5f);
  bool hit = false;
  for (float y = win->InnerRect.Min.y + 40;
       !hit && y < win->InnerRect.Max.y - 4; y += 4) {
    click(x, y);
    // A click that landed queued the request before draw() returned; the
    // session thread sends it within a few turns.
    auto const until =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
    while (!hit && std::chrono::steady_clock::now() < until) {
      hit = breakpoints_.adds.load() > 0;
      if (!hit) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  }
  ASSERT_TRUE(hit) << "no click on the gutter sent a BP_ADD";
  EXPECT_EQ(breakpoints_.last_entry.kind,
            static_cast<std::uint8_t>(kcpc::BpKind::kExec));
  EXPECT_EQ(breakpoints_.last_cause.client, session_.status().client_id);
  EXPECT_EQ(z80_breakpoints_snapshot().size(), 1u)
      << "the click changed this process's own list";
  g_symfile.clear();
  z80_clear_breakpoints();
}

TEST_F(DebugTargetRemoteTest, TheTextIpcListsAndEditsTheLists) {
  breakpoints_.entries = {exec_entry(0x0038)};
  breakpoints_.entries[0].hit_count = 4;
  breakpoints_.entries[0].condition = "a = 1";
  {
    std::scoped_lock const lock(devtools_.mutex);
    devtools_.symbols = {{0x4000, "screen_base"}};
  }
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  auto ipc = [this](std::vector<std::string> args) {
    return remote::debug_ipc(*target_, args);
  };
  EXPECT_EQ(ipc({"bp", "list"}),
            "OK count=1 generation=40 edit=1 bp 0038 hits=4 pass=0 if a = 1\n");
  EXPECT_EQ(ipc({"bp", "add", "0x1234", "pass", "2", "if", "b", "=", "3"}),
            "OK\n");
  EXPECT_EQ(breakpoints_.last_entry.addr, 0x1234);
  EXPECT_EQ(breakpoints_.last_entry.pass_count, 2u);
  EXPECT_EQ(breakpoints_.last_entry.condition, "b = 3");
  std::string const listed = ipc({"bp", "list"});
  EXPECT_NE(listed.find("|bp 1234 hits=0 pass=2 if b = 3"), std::string::npos)
      << listed;
  EXPECT_EQ(ipc({"bp", "del", "&1234"}), "OK\n");
  EXPECT_EQ(breakpoints_.last_del.addr, 0x1234);
  EXPECT_EQ(ipc({"bp", "clear"}), "OK\n");  // as the core's: exec only
  EXPECT_EQ(breakpoints_.last_clear_kind,
            static_cast<std::uint8_t>(kcpc::BpKind::kExec));
  EXPECT_EQ(ipc({"bp", "clear", "all"}), "OK\n");
  EXPECT_EQ(breakpoints_.last_clear_kind, kcpc::kBpKindAll);
  EXPECT_EQ(ipc({"bp", "add", "0x10000"}).rfind("ERR 400 usage", 0), 0u);
  EXPECT_EQ(ipc({"bp", "add", "1", "sideways"}).rfind("ERR 400 bad-args", 0),
            0u);
  breakpoints_.refuse = Status::kLimitReached;
  EXPECT_EQ(ipc({"bp", "add", "0x38"}).rfind("ERR 409 the core's probe", 0),
            0u);
  breakpoints_.refuse = Status::kOk;

  EXPECT_EQ(ipc({"sym", "lookup", "0x4000"}), "OK screen_base\n");
  EXPECT_EQ(ipc({"sym", "lookup", "screen_base"}), "OK 4000\n");
  EXPECT_EQ(ipc({"sym", "lookup", "0x4001"}), "ERR 404 no-symbol\n");
  EXPECT_EQ(ipc({"sym", "add", "0x8000", "entry"}), "OK\n");
  EXPECT_EQ(ipc({"sym", "list"}),
            "OK count=2 generation=11 edit=1 4000 screen_base|8000 entry\n");
  EXPECT_EQ(ipc({"sym", "list", "ent"}),
            "OK count=1 generation=11 edit=1 8000 entry\n");
  // The Disassembly's labels, from the same copy.
  std::string const dis = ipc({"disasm", "0x8000", "2", "labels"});
  EXPECT_EQ(dis.rfind("OK 8000 entry: ", 0), 0u) << dis;
  EXPECT_EQ(ipc({"sym", "del", "entry"}), "OK\n");
  EXPECT_EQ(ipc({"sym", "del", "entry"}).rfind("ERR 409", 0), 0u);
  EXPECT_EQ(ipc({"sym", "load", "game.sym"}), "OK\n");
  EXPECT_EQ(ipc({"sym", "lookup", "rom_entry"}), "OK C000\n");
  std::string const state = ipc({"state"});
  EXPECT_NE(state.find(" sym_generation=13"), std::string::npos) << state;
}

// -----------------------------------------------
// Review round 1 on #202 (beads-3sp.7)
// -----------------------------------------------

namespace {

// Hovers the item `label` of window `window` (moving the mouse over it in
// steps), then clicks it. False when no position hovers it.
bool click_item(koncpc_test::HeadlessImGui& gui, DevToolsUI& dt,
                const char* window, const char* label) {
  auto const render = [&dt] { dt.render(); };
  gui.settled_frames(render);
  ImGuiWindow* win = ImGui::FindWindowByName(window);
  if (win == nullptr) return false;
  ImGuiID const id = ImHashStr(label, 0, win->ID);
  for (float y = win->Pos.y + 2.0f; y < win->Pos.y + win->Size.y; y += 4.0f) {
    for (float x = win->Pos.x + 2.0f; x < win->Pos.x + win->Size.x; x += 6.0f) {
      ImGui::GetIO().AddMousePosEvent(x, y);
      gui.frame(render);
      if (ImGui::GetCurrentContext()->HoveredId != id) continue;
      ImGui::GetIO().AddMouseButtonEvent(0, true);
      gui.frame(render);
      ImGui::GetIO().AddMouseButtonEvent(0, false);
      gui.frame(render);
      return true;
    }
  }
  return false;
}

void type_text(koncpc_test::HeadlessImGui& gui, DevToolsUI& dt,
               const char* text) {
  for (const char* c = text; *c != '\0'; ++c) {
    ImGui::GetIO().AddInputCharacter(static_cast<unsigned>(*c));
  }
  gui.frame([&dt] { dt.render(); });
}

constexpr const char* kBpWindow = "Breakpoints & Watchpoints & IO###BPWindow";

}  // namespace

// Item 1: the Add BP and Add symbol forms keep what was typed until the core
// took the edit: a refusal leaves the text to correct, a success clears it.
TEST_F(DebugTargetRemoteTest, TheAddFormsKeepTheirTextUntilTheCoreTookIt) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  koncpc_test::HeadlessImGui gui;
  DevToolsUI dt;
  dt.set_debug_target(target_.get());
  dt.toggle_window("breakpoints");
  auto const render = [&dt] { dt.render(); };
  ASSERT_TRUE(soon([&] {
    gui.frame(render);
    std::shared_ptr<const remote::DebugLists> const l =
        target_->breakpoint_list();
    return l != nullptr && l->known;
  }));
  ASSERT_TRUE(click_item(gui, dt, kBpWindow, "Addr##bp"));
  type_text(gui, dt, "1234");
  ASSERT_STREQ(dt.bp_form_addr(), "1234");
  // The core refuses it (a condition it cannot parse, say).
  breakpoints_.refuse = Status::kBadPayload;
  breakpoints_.refusal = "bad condition";
  ASSERT_TRUE(click_item(gui, dt, kBpWindow, "Add BP"));
  ASSERT_TRUE(soon([&] { return breakpoints_.adds.load() == 1; }));
  ASSERT_TRUE(settle());
  for (int i = 0; i < 5; ++i) gui.frame(render);
  EXPECT_STREQ(dt.bp_form_addr(), "1234")
      << "a refused add cleared what was typed";
  // Taken: the text goes.
  breakpoints_.refuse = Status::kOk;
  ASSERT_TRUE(click_item(gui, dt, kBpWindow, "Add BP"));
  ASSERT_TRUE(soon([&] {
    gui.frame(render);
    return dt.bp_form_addr()[0] == '\0';
  })) << "an add the core took left the text";
  EXPECT_EQ(breakpoints_.adds.load(), 2);
  EXPECT_EQ(breakpoints_.last_entry.addr, 0x1234);

  // The Symbols window's Add, refused, keeps the name.
  dt.toggle_window("breakpoints");
  dt.toggle_window("symbols");
  {
    std::scoped_lock const lock(devtools_.mutex);
    devtools_.sym_refuse = Status::kNotController;
  }
  const char* const sym_window = "Symbols (0)###SymbolTable";
  ASSERT_TRUE(click_item(gui, dt, sym_window, "Addr##addsym"));
  type_text(gui, dt, "8000");
  ASSERT_TRUE(click_item(gui, dt, sym_window, "Name##addsym"));
  type_text(gui, dt, "entry");
  ASSERT_STREQ(dt.sym_form_name(), "entry");
  ASSERT_TRUE(click_item(gui, dt, sym_window, "Add##addsym"));
  ASSERT_TRUE(settle());
  for (int i = 0; i < 5; ++i) gui.frame(render);
  EXPECT_STREQ(dt.sym_form_name(), "entry")
      << "a refused symbol add cleared the name";
}

// Item 2: an add over an entry the core holds at that name is refused in the
// frontend (the core's BP_ADD would replace it, condition and hits lost).
TEST_F(DebugTargetRemoteTest, AnAddOverAnEntryOfThatNameIsRefused) {
  breakpoints_.entries = {exec_entry(0x0038)};
  breakpoints_.entries[0].condition = "a = 1";
  breakpoints_.entries[0].pass_count = 3;
  kcpc::BpEntry wp;
  wp.kind = static_cast<std::uint8_t>(kcpc::BpKind::kWatch);
  wp.access = kcpc::kBpAccessWrite;
  wp.addr = 0xBE80;
  wp.len_or_mask = 2;
  kcpc::BpEntry io;
  io.kind = static_cast<std::uint8_t>(kcpc::BpKind::kIo);
  io.access = kcpc::kBpAccessWrite;
  io.addr = 0x7F00;
  io.len_or_mask = 0xFF00;
  breakpoints_.entries.push_back(wp);
  breakpoints_.entries.push_back(io);
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  std::vector<std::string> notes;
  target_->set_notify([&notes](const std::string& n) { notes.push_back(n); });
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, false);
    return exec_breakpoints(*target_).size() == 1;
  }));
  std::string error;
  dbg::EditTicket ticket = 1;
  EXPECT_FALSE(target_->add_breakpoint_cond(0x0038, "", 0, error, ticket));
  EXPECT_EQ(ticket, 0u);
  EXPECT_NE(error.find("delete it first"), std::string::npos) << error;
  target_->add_breakpoint(0x0038);  // the gutter: a note
  target_->poll_step_outcome();
  ASSERT_EQ(notes.size(), 1u);
  EXPECT_NE(notes[0].find("breakpoint at &0038"), std::string::npos)
      << notes[0];
  EXPECT_FALSE(target_->add_watchpoint(0xBE80, 1, READ, error, ticket));
  EXPECT_NE(error.find("watchpoint at &BE80"), std::string::npos) << error;
  EXPECT_FALSE(
      target_->add_io_breakpoint(0x7F00, 0xFF00, IO_IN, error, ticket));
  EXPECT_NE(error.find("I/O breakpoint at &7F00/&FF00"), std::string::npos)
      << error;
  // Another mask is another I/O entry: sent.
  ASSERT_TRUE(target_->add_io_breakpoint(0x7F00, 0xFFFF, IO_IN, error, ticket));
  ASSERT_TRUE(soon([&] { return breakpoints_.adds.load() == 1; }));
  EXPECT_EQ(breakpoints_.last_entry.len_or_mask, 0xFFFF);
  ASSERT_TRUE(settle());
  EXPECT_EQ(breakpoints_.adds.load(), 1) << "an add over an entry was sent";
  // The text IPC refuses it the same way.
  std::string const reply = remote::debug_ipc(*target_, {"bp", "add", "0x38"});
  EXPECT_EQ(reply.rfind("ERR 409 Breakpoint: the core already has", 0), 0u)
      << reply;
  EXPECT_EQ(breakpoints_.adds.load(), 1);
  // The core's entry kept its condition and pass count.
  EXPECT_EQ(breakpoints_.entries[0].condition, "a = 1");
}

// Item 3: KCPC names a watchpoint by its address, so deleting one row of two
// at that address deletes both: the note says so.
TEST_F(DebugTargetRemoteTest, DeletingOneOfTwoWatchpointsAtAnAddressSaysSo) {
  kcpc::BpEntry wp;
  wp.kind = static_cast<std::uint8_t>(kcpc::BpKind::kWatch);
  wp.access = kcpc::kBpAccessRead;
  wp.addr = 0xBE80;
  wp.len_or_mask = 1;
  breakpoints_.entries = {wp, wp};  // as the core's `wp add` twice
  breakpoints_.entries[1].len_or_mask = 2;
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  std::vector<std::string> notes;
  target_->set_notify([&notes](const std::string& n) { notes.push_back(n); });
  std::vector<WatchpointSnapshot> wps;
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, false);
    std::vector<BreakpointSnapshot> bps;
    std::vector<IOBreakpointSnapshot> iobps;
    target_->breakpoint_snapshots(bps, wps, iobps);
    return wps.size() == 2;
  }));
  target_->del_watchpoint(0, wps[0]);
  ASSERT_TRUE(soon([&] { return breakpoints_.dels.load() == 1; }));
  ASSERT_TRUE(settle());
  target_->poll_step_outcome();
  ASSERT_EQ(notes.size(), 1u);
  EXPECT_NE(notes[0].find("deleted all 2 watchpoints at &BE80"),
            std::string::npos)
      << notes[0];
  EXPECT_TRUE(breakpoints_.entries.empty());
}

// Item 4: the windows can tell "not read yet", "the read failed" and "the
// core has none" apart.
TEST_F(DebugTargetRemoteTest, TheListStatusSaysWhatTheCopyIs) {
  run_.paused = true;
  list_gate_.close();
  sym_list_refuse_ = Status::kBusy;  // the symbols never read
  ASSERT_TRUE(start_session()) << session_.status().why;
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, true);
    return list_gate_.someone_waiting();
  }));
  list_frame(*target_, true, true);
  ASSERT_NE(target_->breakpoints_status(), nullptr);
  EXPECT_STREQ(target_->breakpoints_status(),
               "Reading the core's breakpoints...");
  EXPECT_NE(remote::debug_ipc(*target_, {"state"}).find(" bp_list=unread"),
            std::string::npos);
  // (The core's server answers one request of a connection at a time: the
  // SYM_LIST waits behind the held BP_LIST.)
  list_gate_.open();
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, true);
    return target_->breakpoints_status() == nullptr;
  })) << "an empty list read from the core still says why it is empty";
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, true);
    const char* s = target_->symbols_status();
    return s != nullptr && std::string(s).rfind("Cannot read", 0) == 0;
  }));
  EXPECT_NE(remote::debug_ipc(*target_, {"state"}).find(" sym_list=failed"),
            std::string::npos);
  EXPECT_TRUE(exec_breakpoints(*target_).empty());

  // A read that fails after one worked: the old copy is STALE, and says so
  // for as long as the reads keep failing.
  bp_list_refuse_ = Status::kBusy;
  kcpc::Cause none;
  std::uint64_t generation = 0;
  breakpoints_.changed(server_, none, generation);
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, true);
    const char* s = target_->breakpoints_status();
    return s != nullptr && std::string(s).rfind("STALE: BP_LIST", 0) == 0;
  }));
  list_frames_for(*target_, 300);  // retries come and fail
  ASSERT_NE(target_->breakpoints_status(), nullptr)
      << "the failure line went away while the reads still fail";
  EXPECT_EQ(std::string(target_->breakpoints_status()).rfind("STALE", 0), 0u);
  // The core answers again.
  bp_list_refuse_ = Status::kOk;
  sym_list_refuse_ = Status::kOk;
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, true);
    return target_->breakpoints_status() == nullptr &&
           target_->symbols_status() == nullptr;
  })) << "the lines stayed after the core answered again";
}

// Item 15: an edit of this frontend's costs one read of the list, not one
// for its reply and another for the event it causes.
TEST_F(DebugTargetRemoteTest, AnOwnEditCostsOneRead) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, true);
    std::shared_ptr<const remote::DebugLists> const l =
        target_->breakpoint_list();
    std::shared_ptr<const remote::DebugSymbols> const sy =
        target_->symbol_table();
    return l != nullptr && l->known && sy != nullptr && sy->known;
  }));
  ASSERT_TRUE(settle());
  int const before = breakpoints_.lists.load();
  // The read the edit asks for is held at the core, and the edit's own
  // event (the generation its reply carried) arrives while it is in flight,
  // after the reply, as the core sends it.
  list_gate_.close();
  breakpoints_.post_events = false;
  target_->add_breakpoint(0x1234);
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, true);
    return list_gate_.someone_waiting();
  }));
  kcpc::Event changed;
  changed.opcode = Opcode::kEvtBreakpointsChanged;
  changed.generation = breakpoints_.generation;
  changed.cause_client = breakpoints_.last_cause.client;
  changed.cause_request = breakpoints_.last_cause.request;
  server_.post(changed);
  // Events arrive in order: once a later EVT_RESUMED has reached the
  // session (which counts it; the lists ignore it), the edit's event has
  // been seen.
  std::uint64_t const run_events = session_.status().run_events;
  kcpc::Event resumed;
  resumed.opcode = Opcode::kEvtResumed;
  server_.post(resumed);
  ASSERT_TRUE(soon([&] { return session_.status().run_events > run_events; }));
  list_gate_.open();
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, true);
    return exec_breakpoints(*target_).size() == 1;
  }));
  ASSERT_TRUE(settle());
  list_frame(*target_, true, true);
  ASSERT_TRUE(settle());
  EXPECT_EQ(breakpoints_.lists.load(), before + 1)
      << "the edit's own event cost a second read";
}

// Items 5, 6, 8, 12: the text IPC's grammar is the core's.
TEST_F(DebugTargetRemoteTest, TheTextIpcSpeaksTheCoresGrammar) {
  {
    std::scoped_lock const lock(devtools_.mutex);
    devtools_.symbols = {{0xBEEF, "x"}, {0x1000, "beef"}};
  }
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  auto ipc = [this](std::vector<std::string> args) {
    return remote::debug_ipc(*target_, args);
  };
  // bp add: `if` and `pass` in either order, keywords in any case.
  EXPECT_EQ(ipc({"bp", "add", "0x1234", "if", "b", "=", "3", "pass", "2"}),
            "OK\n");
  EXPECT_EQ(breakpoints_.last_entry.condition, "b = 3");
  EXPECT_EQ(breakpoints_.last_entry.pass_count, 2u);
  EXPECT_EQ(ipc({"bp", "add", "0x2000", "PASS", "4", "IF", "a", "=", "1"}),
            "OK\n");
  EXPECT_EQ(breakpoints_.last_entry.condition, "a = 1");
  EXPECT_EQ(breakpoints_.last_entry.pass_count, 4u);
  EXPECT_EQ(ipc({"bp", "add", "0x2100", "pass", "x"}), "ERR 400 bad-args\n");

  // sym lookup: an address first, as the core does ("beef" is &BEEF).
  EXPECT_EQ(ipc({"sym", "lookup", "beef"}), "OK x\n");
  EXPECT_EQ(ipc({"sym", "lookup", "x"}), "OK BEEF\n");

  // Paths with ".." are refused before anything else, load and save.
  EXPECT_EQ(ipc({"sym", "load", "../game.sym"}),
            "ERR 403 path-traversal-blocked\n");
  EXPECT_EQ(ipc({"sym", "save", "dir/../x.sym"}),
            "ERR 403 path-traversal-blocked\n");
  target_->load_symbols("../game.sym");  // the window's call
  ASSERT_TRUE(settle());
  {
    std::scoped_lock const lock(devtools_.mutex);
    EXPECT_TRUE(devtools_.last_load_path.empty())
        << "a .. path reached the core: " << devtools_.last_load_path;
  }
  // sym save writes the copy.
  std::filesystem::path const file =
      std::filesystem::temp_directory_path() /
      ("debug_target_ipc_save_" + std::to_string(unique_pid()) + ".sym");
  EXPECT_EQ(ipc({"sym", "save", file.string()}), "OK saved=2\n");
  {
    Symfile const saved(file.string());
    EXPECT_EQ(saved.lookupAddr(0xBEEF), "x");
  }
  std::error_code ec;
  std::filesystem::remove(file, ec);

  // Watchpoints and I/O breakpoints, in the core's grammar.
  EXPECT_EQ(ipc({"wp", "add", "0xBE80", "2", "w"}), "OK\n");
  EXPECT_EQ(breakpoints_.last_entry.kind,
            static_cast<std::uint8_t>(kcpc::BpKind::kWatch));
  EXPECT_EQ(breakpoints_.last_entry.len_or_mask, 2);
  EXPECT_EQ(breakpoints_.last_entry.access, kcpc::kBpAccessWrite);
  EXPECT_EQ(ipc({"wp", "add", "0xC000", "if", "a", "=", "1", "pass", "3"}),
            "OK\n");
  EXPECT_EQ(breakpoints_.last_entry.access, kcpc::kBpAccessBoth);
  EXPECT_EQ(breakpoints_.last_entry.len_or_mask, 1);
  EXPECT_EQ(breakpoints_.last_entry.condition, "a = 1");
  EXPECT_EQ(breakpoints_.last_entry.pass_count, 3u);
  EXPECT_EQ(ipc({"iobp", "add", "BCXX", "out"}), "OK\n");
  EXPECT_EQ(breakpoints_.last_entry.kind,
            static_cast<std::uint8_t>(kcpc::BpKind::kIo));
  EXPECT_EQ(breakpoints_.last_entry.addr, 0xBC00);
  EXPECT_EQ(breakpoints_.last_entry.len_or_mask, 0xFF00);
  EXPECT_EQ(breakpoints_.last_entry.access, kcpc::kBpAccessWrite);
  EXPECT_EQ(ipc({"iobp", "add", "0xF400", "0xFF00", "in", "if", "a", "=", "1"}),
            "OK\n");
  EXPECT_EQ(breakpoints_.last_entry.access, kcpc::kBpAccessRead);
  EXPECT_EQ(breakpoints_.last_entry.condition, "a = 1");
  std::string const listed = ipc({"bp", "list"});
  EXPECT_NE(listed.find("|wp BE80 len=2 w "), std::string::npos) << listed;
  EXPECT_NE(listed.find("|io BC00 mask=FF00 w "), std::string::npos) << listed;
  EXPECT_EQ(ipc({"wp", "del", "0xBE80"}), "OK\n");
  EXPECT_EQ(breakpoints_.last_del.kind,
            static_cast<std::uint8_t>(kcpc::BpKind::kWatch));
  EXPECT_EQ(ipc({"iobp", "del", "BCXX"}), "OK\n");
  EXPECT_EQ(breakpoints_.last_del.len_or_mask, 0xFF00);
  EXPECT_EQ(ipc({"iobp", "del", "0xF400", "0xFF00"}), "OK\n");
  EXPECT_EQ(breakpoints_.last_del.addr, 0xF400);
  EXPECT_EQ(ipc({"wp", "clear"}), "OK\n");
  EXPECT_EQ(breakpoints_.last_clear_kind,
            static_cast<std::uint8_t>(kcpc::BpKind::kWatch));
  EXPECT_EQ(ipc({"iobp", "clear"}), "OK\n");
  EXPECT_EQ(breakpoints_.last_clear_kind,
            static_cast<std::uint8_t>(kcpc::BpKind::kIo));
  std::string const state = ipc({"state"});
  EXPECT_NE(state.find(" bp_list=ok sym_list=ok"), std::string::npos) << state;
}

// -----------------------------------------------
// Review round 2 on #202 (beads-3sp.7)
// -----------------------------------------------

namespace {

bool bps_known(remote::DebugTarget& t) {
  list_frame(t, true, false);
  std::shared_ptr<const remote::DebugLists> const l = t.breakpoint_list();
  return l != nullptr && l->known;
}

}  // namespace

// A: an add is never decided from a copy that was not read: refused, so
// the core cannot silently replace an entry nobody saw.
TEST_F(DebugTargetRemoteTest, AnAddBeforeTheListWasReadIsRefused) {
  breakpoints_.entries = {exec_entry(0x0038)};
  breakpoints_.entries[0].condition = "a = 1";
  run_.paused = true;
  list_gate_.close();  // the first read never lands
  ASSERT_TRUE(start_session()) << session_.status().why;
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, false);
    return list_gate_.someone_waiting();
  }));
  std::string error;
  dbg::EditTicket ticket = 1;
  EXPECT_FALSE(target_->add_breakpoint_cond(0x0038, "", 0, error, ticket));
  EXPECT_NE(error.find("have not been read yet"), std::string::npos) << error;
  target_->add_breakpoint(0x0038);  // the gutter: refused, with a note
  list_gate_.open();
  ASSERT_TRUE(settle());
  EXPECT_EQ(breakpoints_.adds.load(), 0) << "an add was sent blind";
  EXPECT_EQ(breakpoints_.entries[0].condition, "a = 1");
}

// A: a copy whose reads fail decides nothing: the add goes, and the note
// says it may have replaced the entry that copy shows.
TEST_F(DebugTargetRemoteTest, AnAddOverAFailingCopyGoesWithANote) {
  breakpoints_.entries = {exec_entry(0x0038)};
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  std::vector<std::string> notes;
  target_->set_notify([&notes](const std::string& n) { notes.push_back(n); });
  ASSERT_TRUE(soon([&] { return bps_known(*target_); }));
  bp_list_refuse_ = Status::kBusy;
  kcpc::Cause none;
  std::uint64_t generation = 0;
  breakpoints_.changed(server_, none, generation);
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, false);
    const char* st = target_->breakpoints_status();
    return st != nullptr && std::string(st).rfind("STALE", 0) == 0;
  }));
  std::string error;
  dbg::EditTicket ticket = 0;
  ASSERT_TRUE(target_->add_breakpoint_cond(0x0038, "", 0, error, ticket))
      << error;
  ASSERT_TRUE(soon([&] { return breakpoints_.adds.load() == 1; }));
  ASSERT_TRUE(settle());
  target_->poll_step_outcome();
  bool said = false;
  for (const std::string& n : notes) {
    said = said || n.find("this replaced it") != std::string::npos;
  }
  EXPECT_TRUE(said) << "no note that the add may have replaced one";
}

// A: deleting an entry and adding it again at once is not refused from the
// copy the delete just made stale.
TEST_F(DebugTargetRemoteTest, AnOwnDeleteThenReAddIsSent) {
  breakpoints_.entries = {exec_entry(0x0038)};
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  ASSERT_TRUE(soon([&] { return bps_known(*target_); }));
  ASSERT_TRUE(settle());
  target_->del_breakpoint(0x0038);
  std::string error;
  dbg::EditTicket ticket = 0;
  ASSERT_TRUE(target_->add_breakpoint_cond(0x0038, "b = 2", 0, error, ticket))
      << error;
  ASSERT_TRUE(soon([&] { return breakpoints_.adds.load() == 1; }));
  ASSERT_TRUE(soon([&] {
    return target_->edit_outcome(ticket) == dbg::EditOutcome::kDone;
  }));
  EXPECT_EQ(breakpoints_.dels.load(), 1);
  ASSERT_EQ(breakpoints_.entries.size(), 1u);
  EXPECT_EQ(breakpoints_.entries[0].condition, "b = 2");
}

// B: a form's outcome is kept until it read it, however many other edits
// are answered meanwhile (nobody may look at the form for a while: its
// window closed, DevTools hidden).
TEST_F(DebugTargetRemoteTest, AFormsOutcomeOutlivesOtherEdits) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  ASSERT_TRUE(soon([&] { return bps_known(*target_); }));
  breakpoints_.refuse = Status::kBadPayload;
  breakpoints_.refusal = "bad condition";
  std::string error;
  dbg::EditTicket ticket = 0;
  ASSERT_TRUE(target_->add_breakpoint_cond(0x4000, "?", 0, error, ticket));
  ASSERT_TRUE(soon([&] { return breakpoints_.adds.load() == 1; }));
  // Seventy edits nobody waits for (their answers stay in the shared
  // queue, which holds 64), then the last one waited for.
  std::uint64_t last = 0;
  for (int i = 0; i < 70; ++i) {
    last = target_->submit_write(static_cast<word>(0x8000 + i), 1);
  }
  std::string e;
  ASSERT_TRUE(target_->wait_action(last, kWaitMs, e));
  EXPECT_EQ(writes_.mem_writes.load(), 70);
  EXPECT_EQ(target_->edit_outcome(ticket), dbg::EditOutcome::kRefused)
      << "a refused add read as accepted after other edits";
}

// B: a load the guard refuses takes no ticket and answers nothing, so a
// form's edit still queued is not taken for answered.
TEST_F(DebugTargetRemoteTest, ARefusedLoadTakesNoTicket) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  ASSERT_TRUE(soon([&] { return bps_known(*target_); }));
  add_gate_.close();  // the core sits on the add
  std::string error;
  dbg::EditTicket ticket = 0;
  ASSERT_TRUE(target_->add_breakpoint_cond(0x4000, "", 0, error, ticket));
  ASSERT_TRUE(soon([&] { return add_gate_.someone_waiting(); }));
  EXPECT_EQ(target_->submit_sym_load("../x.sym"), 0u);
  EXPECT_EQ(target_->edit_outcome(ticket), dbg::EditOutcome::kPending);
  add_gate_.open();
  ASSERT_TRUE(soon([&] {
    return target_->edit_outcome(ticket) == dbg::EditOutcome::kDone;
  }));
}

// K: deleting an entry the core does not hold is NOT_FOUND: a note in the
// window, ERR 409 over the text IPC, and no new generation.
TEST_F(DebugTargetRemoteTest, DeletingAnAbsentEntryIsNotFound) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  std::vector<std::string> notes;
  target_->set_notify([&notes](const std::string& n) { notes.push_back(n); });
  std::uint64_t const generation = breakpoints_.generation;
  target_->del_breakpoint(0x1234);
  ASSERT_TRUE(soon([&] { return breakpoints_.dels.load() == 1; }));
  ASSERT_TRUE(settle());
  target_->poll_step_outcome();
  ASSERT_EQ(notes.size(), 1u);
  EXPECT_EQ(notes[0], "Breakpoint: no such breakpoint");
  EXPECT_EQ(remote::debug_ipc(*target_, {"bp", "del", "0x1234"}),
            "ERR 409 no such breakpoint\n");
  EXPECT_EQ(breakpoints_.generation, generation);
}

// H, I, J, L: one number syntax, strict words, a parseable state line, and
// the grammar's edges.
TEST_F(DebugTargetRemoteTest, TheTextIpcGrammarEdges) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  auto ipc = [this](std::vector<std::string> args) {
    return remote::debug_ipc(*target_, args);
  };
  // H: the core's number syntax everywhere: bare hex, a leading 0 octal.
  EXPECT_EQ(ipc({"sym", "add", "beef", "x"}), "OK\n");
  EXPECT_EQ(ipc({"sym", "lookup", "x"}), "OK BEEF\n");
  EXPECT_EQ(ipc({"poke", "010", "1"}), "OK\n");
  EXPECT_EQ(writes_.last_write.addr, 8u) << "010 is octal, as in the core";
  // I: a word after `clear` that is not `all` is a mistake.
  EXPECT_EQ(ipc({"bp", "clear", "al"}).rfind("ERR 400 usage", 0), 0u);
  EXPECT_EQ(ipc({"wp", "clear", "all"}).rfind("ERR 400 usage", 0), 0u);
  EXPECT_EQ(breakpoints_.clears.load(), 0);
  // L: the edges of `if` and `pass`.
  EXPECT_EQ(ipc({"bp", "add", "0x100", "if", "pass", "3"}), "OK\n");
  EXPECT_EQ(breakpoints_.last_entry.condition, "");
  EXPECT_EQ(breakpoints_.last_entry.pass_count, 3u);
  EXPECT_EQ(ipc({"bp", "add", "0x101", "if"}), "OK\n");  // empty: plain
  EXPECT_EQ(breakpoints_.last_entry.condition, "");
  EXPECT_EQ(ipc({"bp", "add", "0x102", "if", "a", "=", "pass"}), "OK\n");
  EXPECT_EQ(breakpoints_.last_entry.condition, "a = pass")
      << "a last `pass` without a number is the expression's";
  EXPECT_EQ(ipc({"bp", "add", "0x103", "if", "a", "=", "1", "if", "b"}),
            "OK\n");
  EXPECT_EQ(breakpoints_.last_entry.condition, "a = 1 b");
  EXPECT_EQ(ipc({"bp", "add", "0x104", "pass"}), "ERR 400 bad-args\n")
      << "stricter than the core: a word it would ignore";
  EXPECT_EQ(ipc({"bp", "add", "0x105", "pass", "2147483648"}),
            "ERR 400 bad-args\n");
  EXPECT_EQ(ipc({"bp", "add", "0x10000"}).rfind("ERR 400 usage", 0), 0u);
  EXPECT_EQ(ipc({"iobp", "add", "0x10000"}).rfind("ERR 400 usage", 0), 0u);
  EXPECT_EQ(ipc({"iobp", "add", "0x7F00", "0x10000"}), "ERR 400 bad-args\n");
  EXPECT_EQ(ipc({"wp", "add", "0x4000", "0"}), "ERR 400 bad-args\n");
  EXPECT_EQ(ipc({"wp", "add", "0x4000", "0x10000"}), "ERR 400 bad-args\n");
  // J: free text is quoted, last.
  std::string const state = ipc({"state"});
  EXPECT_EQ(state.find("why="), std::string::npos) << state;  // controller
  EXPECT_NE(state.find(" bp_list="), std::string::npos) << state;
}

TEST_F(DebugTargetRemoteTest, TheStateLineQuotesItsFreeText) {
  kcpc::Client other;
  kcpc::ClientOptions options;
  options.role = kcpc::Role::kController;
  kcpc::Result r;
  ASSERT_TRUE(other.connect(server_.port(), options, r)) << r.message;
  run_.paused = true;
  sym_list_refuse_ = Status::kBusy;
  ASSERT_TRUE(start_session()) << session_.status().why;
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, true);
    return target_->symbols_status() != nullptr &&
           std::string(target_->symbols_status()).rfind("Cannot", 0) == 0;
  }));
  std::string const state = remote::debug_ipc(*target_, {"state"});
  EXPECT_NE(state.find(" list_error=\"SYM_LIST: "), std::string::npos) << state;
  EXPECT_NE(state.find(" why=\"another client controls the core\"\n"),
            std::string::npos)
      << state;
}

// -----------------------------------------------
// Review round 3 on #202 (beads-3sp.7)
// -----------------------------------------------

// 2, 5: the text IPC says when an add went over a copy that may have shown
// an entry the core held there; not after an own delete of that name.
TEST_F(DebugTargetRemoteTest, TheTextIpcSaysWhenAnAddMayHaveReplaced) {
  breakpoints_.entries = {exec_entry(0x0038)};
  kcpc::BpEntry wp;
  wp.kind = static_cast<std::uint8_t>(kcpc::BpKind::kWatch);
  wp.access = kcpc::kBpAccessRead;
  wp.addr = 0xBE80;
  wp.len_or_mask = 1;
  breakpoints_.entries.push_back(wp);
  run_.paused = true;
  // Failed reads are retried within 200 ms, not the default 2 s backoff:
  // each fetch below waits for one.
  remote::DebugTiming timing = test_timing();
  timing.retry_max_ms = 200;
  ASSERT_TRUE(start_session(timing)) << session_.status().why;
  auto ipc = [this](std::vector<std::string> args) {
    return remote::debug_ipc(*target_, args);
  };
  ASSERT_TRUE(soon([&] { return bps_known(*target_); }));
  EXPECT_EQ(ipc({"bp", "add", "0x4000"}), "OK\n") << "a clean add";
  // Every read of the list fails from now on: the copy is STALE, and an
  // add over what it shows goes, hedged.
  bp_list_refuse_ = Status::kBusy;
  kcpc::Cause none;
  std::uint64_t generation = 0;
  breakpoints_.changed(server_, none, generation);
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, false);
    const char* st = target_->breakpoints_status();
    return st != nullptr && std::string(st).rfind("STALE", 0) == 0;
  }));
  // The IPC's own fresh read fails (at once, not at its timeout), so the
  // add is decided from the stale copy: sent, hedged.
  auto const t0 = std::chrono::steady_clock::now();
  EXPECT_EQ(ipc({"bp", "add", "0x38"}), "OK may-have-replaced=1\n");
  EXPECT_EQ(ipc({"wp", "add", "0xBE80"}), "OK may-have-replaced=1\n");
  EXPECT_EQ(ipc({"bp", "add", "0x6000"}), "OK\n")
      << "nothing of that name in the copy: a plain OK";
  EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(7))
      << "a failing read was waited for to its timeout";
  bp_list_refuse_ = Status::kOk;
}

// 5: an own delete of that name pending, then an add: nothing to hedge.
TEST_F(DebugTargetRemoteTest, AnAddAfterAnOwnDeleteOfThatNameSaysNothing) {
  breakpoints_.entries = {exec_entry(0x0038)};
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  ASSERT_TRUE(soon([&] { return bps_known(*target_); }));
  ASSERT_TRUE(settle());
  std::vector<std::string> notes;
  target_->set_notify([&notes](const std::string& n) { notes.push_back(n); });
  add_gate_.close();  // the add will sit at the core after the delete ran
  target_->del_breakpoint(0x0038);
  std::string error;
  bool hedged = true;
  std::uint64_t const ticket =
      target_->submit_bp_add_checked(exec_entry(0x0038), error, false, &hedged);
  EXPECT_NE(ticket, 0u) << error;
  EXPECT_FALSE(hedged) << "an own delete of that name explains the copy";
  add_gate_.open();
  ASSERT_TRUE(target_->wait_action(ticket, kWaitMs, error));
  ASSERT_TRUE(settle());
  target_->poll_step_outcome();
  for (const std::string& n : notes) {
    EXPECT_EQ(n.find("this replaced it"), std::string::npos) << n;
  }
}

// 4: when every read of the list has failed, the refusal says why.
TEST_F(DebugTargetRemoteTest, AnAddRefusedForAnUnreadListSaysWhy) {
  run_.paused = true;
  bp_list_refuse_ = Status::kBusy;
  ASSERT_TRUE(start_session()) << session_.status().why;
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, false);
    const char* st = target_->breakpoints_status();
    return st != nullptr && std::string(st).rfind("Cannot", 0) == 0;
  }));
  std::string error;
  dbg::EditTicket ticket = 0;
  EXPECT_FALSE(target_->add_breakpoint_cond(0x4000, "", 0, error, ticket));
  EXPECT_NE(error.find("have not been read yet (BP_LIST: "), std::string::npos)
      << error;
  bp_list_refuse_ = Status::kOk;
}

// -----------------------------------------------
// Review round 4 on #202 (beads-3sp.7): whether a name is there is the copy
// with this frontend's own known edits replayed over it, in order.
// -----------------------------------------------

namespace {

// An add as the window sends it: its ticket (0: refused, `error` says why)
// and whether it was hedged.
struct AddResult {
  std::uint64_t ticket = 0;
  bool hedged = false;
  std::string error;
};

AddResult add_exec(remote::DebugTarget& t, std::uint16_t addr,
                   const char* condition = "") {
  AddResult r;
  kcpc::BpEntry e = exec_entry(addr);
  e.condition = condition;
  r.ticket = t.submit_bp_add_checked(e, r.error, false, &r.hedged);
  return r;
}

}  // namespace

TEST_F(DebugTargetRemoteTest, ASecondAddOfANameOnItsWayIsRefused) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  ASSERT_TRUE(soon([&] { return bps_known(*target_); }));
  ASSERT_TRUE(settle());
  // The copy is current and shows nothing at &4000; an add of it is held
  // at the core.
  add_gate_.close();
  AddResult const first = add_exec(*target_, 0x4000, "a = 1");
  ASSERT_NE(first.ticket, 0u) << first.error;
  EXPECT_FALSE(first.hedged);
  ASSERT_TRUE(soon([&] { return add_gate_.someone_waiting(); }));
  AddResult const second = add_exec(*target_, 0x4000, "b = 2");
  EXPECT_EQ(second.ticket, 0u) << "a second add would replace the first";
  EXPECT_NE(second.error.find("delete it first"), std::string::npos)
      << second.error;
  add_gate_.open();
  std::string e;
  ASSERT_TRUE(target_->wait_action(first.ticket, kWaitMs, e));
  ASSERT_TRUE(settle());
  EXPECT_EQ(breakpoints_.adds.load(), 1);
}

TEST_F(DebugTargetRemoteTest, AnAddAfterOwnDeleteAndReAddIsRefused) {
  breakpoints_.entries = {exec_entry(0x0038)};
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  ASSERT_TRUE(soon([&] { return bps_known(*target_); }));
  ASSERT_TRUE(settle());
  del_gate_.close();  // [del X, add X] both still on their way
  target_->del_breakpoint(0x0038);
  ASSERT_TRUE(soon([&] { return del_gate_.someone_waiting(); }));
  AddResult const readd = add_exec(*target_, 0x0038, "a = 1");
  ASSERT_NE(readd.ticket, 0u) << readd.error;
  EXPECT_FALSE(readd.hedged);
  AddResult const third = add_exec(*target_, 0x0038, "b = 2");
  EXPECT_EQ(third.ticket, 0u) << "it would replace the re-add";
  del_gate_.open();
  std::string e;
  ASSERT_TRUE(target_->wait_action(readd.ticket, kWaitMs, e));
  ASSERT_TRUE(settle());
  ASSERT_EQ(breakpoints_.entries.size(), 1u);
  EXPECT_EQ(breakpoints_.entries[0].condition, "a = 1");
}

TEST_F(DebugTargetRemoteTest, AnAddAfterOwnClearAndAddIsRefused) {
  breakpoints_.entries = {exec_entry(0x0038)};
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  ASSERT_TRUE(soon([&] { return bps_known(*target_); }));
  ASSERT_TRUE(settle());
  add_gate_.close();  // the clear is answered, the add held
  target_->clear_breakpoints(dbg::BpList::kExec);
  AddResult const add = add_exec(*target_, 0x0038);
  ASSERT_NE(add.ticket, 0u) << add.error;
  EXPECT_FALSE(add.hedged) << "the clear took the old one away";
  ASSERT_TRUE(soon([&] { return add_gate_.someone_waiting(); }));
  AddResult const again = add_exec(*target_, 0x0038);
  EXPECT_EQ(again.ticket, 0u) << "it would replace the add on its way";
  add_gate_.open();
}

TEST_F(DebugTargetRemoteTest, AnAddAfterOwnAddAndDeleteGoesClean) {
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  ASSERT_TRUE(soon([&] { return bps_known(*target_); }));
  ASSERT_TRUE(settle());
  add_gate_.close();  // [add X, del X] both on their way
  AddResult const add = add_exec(*target_, 0x4000);
  ASSERT_NE(add.ticket, 0u) << add.error;
  ASSERT_TRUE(soon([&] { return add_gate_.someone_waiting(); }));
  target_->del_breakpoint(0x4000);
  AddResult const again = add_exec(*target_, 0x4000, "c = 3");
  ASSERT_NE(again.ticket, 0u) << again.error;
  EXPECT_FALSE(again.hedged);
  add_gate_.open();
  std::string e;
  ASSERT_TRUE(target_->wait_action(again.ticket, kWaitMs, e));
  EXPECT_EQ(e, "");
}

// Item 2: an own delete, then a re-add, goes without a note whether the
// delete is still on its way or answered with the re-read not landed yet.
TEST_F(DebugTargetRemoteTest, AReAddAfterADeleteOnItsWayIsClean) {
  breakpoints_.entries = {exec_entry(0x0038)};
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  ASSERT_TRUE(soon([&] { return bps_known(*target_); }));
  ASSERT_TRUE(settle());
  del_gate_.close();
  target_->del_breakpoint(0x0038);
  ASSERT_TRUE(soon([&] { return del_gate_.someone_waiting(); }));
  AddResult const readd = add_exec(*target_, 0x0038);
  EXPECT_NE(readd.ticket, 0u) << readd.error;
  EXPECT_FALSE(readd.hedged);
  del_gate_.open();
}

TEST_F(DebugTargetRemoteTest,
       AReAddAfterAnAnsweredDeleteBeforeTheReReadIsClean) {
  breakpoints_.entries = {exec_entry(0x0038)};
  run_.paused = true;
  ASSERT_TRUE(start_session()) << session_.status().why;
  ASSERT_TRUE(soon([&] { return bps_known(*target_); }));
  ASSERT_TRUE(settle());
  list_gate_.close();  // the delete's re-read is held at the core
  target_->del_breakpoint(0x0038);
  ASSERT_TRUE(soon([&] {
    list_frame(*target_, true, false);
    return breakpoints_.dels.load() == 1 && list_gate_.someone_waiting();
  }));
  std::shared_ptr<const remote::DebugLists> const copy =
      target_->breakpoint_list();
  ASSERT_EQ(copy->entries.size(), 1u) << "the copy still shows it";
  AddResult const readd = add_exec(*target_, 0x0038);
  EXPECT_NE(readd.ticket, 0u) << readd.error;
  EXPECT_FALSE(readd.hedged) << "the answered delete is a known effect";
  list_gate_.open();
}

// Item 3: a list read that fails is reported with its reason, at once.
TEST_F(DebugTargetRemoteTest, AFailedListReadIsReportedWithItsReason) {
  run_.paused = true;
  bp_list_refuse_ = Status::kBusy;
  ASSERT_TRUE(start_session()) << session_.status().why;
  auto const t0 = std::chrono::steady_clock::now();
  std::string const reply = remote::debug_ipc(*target_, {"bp", "list"});
  EXPECT_EQ(reply.rfind("ERR 503 list-read-failed BP_LIST: ", 0), 0u) << reply;
  EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(4));
  EXPECT_EQ(reply.find('\n'), reply.size() - 1) << "one line";
  bp_list_refuse_ = Status::kOk;
}
