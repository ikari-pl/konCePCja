/* z80_view.cpp — the Z80 debug/view surface (Gate C Wave 1 —
 * replacement-ledger).
 *
 * The t_z80regs view struct the whole app reads (the bridge publishes Device
 * truth into it each frame), the breakpoint/watchpoint/IO-breakpoint editing
 * lists (the probe mirror's editing model), the debug hooks, the global
 * T-state counter, and the tool-facing memory accessors — all backed by the
 * sub-cycle machine's peeks. */

#include "z80_view.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "hw/memory.h"
#include "hw/probe.h"
#include "koncepcja.h"
#include "memory_bus.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"
#include "z80_disassembly.h"

extern t_CRTC CRTC;
extern t_GateArray GateArray;
extern t_PSG PSG;

extern t_z80regs z80;
t_z80regs z80;
std::atomic<bool> z80_stop_requested{false};
// breakpoints is referenced cross-TU (kon_cpc_ja.cpp loadBreakpoints); per-file
// check can't see the other TU.
// NOLINTNEXTLINE(misc-use-internal-linkage)
std::vector<Breakpoint> breakpoints;
namespace {
std::vector<Watchpoint> watchpoints;
}  // namespace
uint64_t g_tstate_counter = 0;

// Consulted by the legacy execution loop (extern there) until S3.
namespace {
BreakpointHitHook g_breakpoint_hit_hook = nullptr;
}  // namespace
namespace {
TxtOutputHook g_txt_output_hook = nullptr;
}  // namespace
namespace {
uint16_t g_txt_output_hook_addr = 0;
}  // namespace
namespace {
TxtOutputHook g_bdos_output_hook = nullptr;
}  // namespace
namespace {
BdosSerialOutHook g_bdos_serial_out_hook;
}  // namespace
namespace {
BdosSerialInHook g_bdos_serial_in_hook;
}  // namespace

// One firing site for the console output mirrors (telnet TXT_OUTPUT and the
// CP/M BDOS C_WRITE capture): the legacy execution loop and the engine=1
// bridge instr hook both call this, so the PC/register semantics live here
// only and cannot drift between the engines.
void z80_service_output_hooks(word pc, byte a, byte c, byte e) {
  if (g_txt_output_hook && pc == g_txt_output_hook_addr) g_txt_output_hook(a);
  if (g_bdos_output_hook && pc == 0x0005 && c == 2) g_bdos_output_hook(e);
}

void z80_set_breakpoint_hit_hook(BreakpointHitHook hook) {
  g_breakpoint_hit_hook = hook;
}

void z80_call_breakpoint_hit_hook(word pc, bool watchpoint,
                                  uint64_t arming_generation) {
  if (g_breakpoint_hit_hook)
    g_breakpoint_hit_hook(pc, watchpoint, arming_generation);
}

TxtOutputHook z80_get_txt_output_hook(uint16_t* address) {
  if (address != nullptr) *address = g_txt_output_hook_addr;
  return g_txt_output_hook;
}

TxtOutputHook z80_get_bdos_output_hook() { return g_bdos_output_hook; }

void z80_set_txt_output_hook(TxtOutputHook hook, uint16_t address) {
  g_txt_output_hook = hook;
  g_txt_output_hook_addr = address;
}

void z80_set_bdos_output_hook(TxtOutputHook hook) { g_bdos_output_hook = hook; }

void z80_set_bdos_serial_out_hook(BdosSerialOutHook hook) {
  g_bdos_serial_out_hook = hook;
}
void z80_set_bdos_serial_in_hook(BdosSerialInHook hook) {
  g_bdos_serial_in_hook = hook;
}

// --- konCePCja debug helpers ---
namespace {
// Atomic on purpose. The mutators below run on the IPC/UI threads while
// notify_breakpoint_hit() READS this from the emulation thread, and the
// `bp add`/`bp del`/`bp clear` handlers do NOT pause first (unlike `reg set`
// or `mem write`) -- so there is no pause discipline to lean on. Relaxed is
// enough: the value is only ever stamped and later compared for equality.
std::atomic<uint64_t> g_bp_generation{0};
std::atomic<bool> g_last_probe_hit_user_breakpoint{false};
std::atomic<BreakpointsChangedHook> g_breakpoints_changed_hook{nullptr};

// Bumped AFTER the list mutation it describes, never before: a hit that fires
// mid-mutation then carries the OLD generation and is dropped by
// consume_breakpoint_hit(), which is the conservative direction. Bumping first
// would let such a hit be reported as if it had fired under the new arming.
void bump_bp_generation() {
  uint64_t const now =
      g_bp_generation.fetch_add(1, std::memory_order_relaxed) + 1;
  if (BreakpointsChangedHook const hook =
          g_breakpoints_changed_hook.load(std::memory_order_acquire)) {
    hook(now);
  }
}
}  // namespace

void z80_set_breakpoints_changed_hook(BreakpointsChangedHook hook) {
  g_breakpoints_changed_hook.store(hook, std::memory_order_release);
}

uint64_t z80_breakpoint_generation() {
  return g_bp_generation.load(std::memory_order_relaxed);
}

void z80_add_breakpoint(word addr) {
  CpcStopCoordinationGuard const coordination;
  if (!std::any_of(breakpoints.begin(), breakpoints.end(), [&](const auto& b) {
        return b.address == addr && !b.condition && b.pass_count <= 0;
      })) {
    breakpoints.emplace_back(addr, NORMAL);
    bump_bp_generation();  // only when the arming actually changed
  }
}

// external API consumed by other translation units/tests; internal linkage
// would break the link.
// NOLINTNEXTLINE(misc-use-internal-linkage)
void z80_add_breakpoint_cond(word addr, std::unique_ptr<ExprNode> condition,
                             const std::string& cond_str, int pass_count) {
  CpcStopCoordinationGuard const coordination;
  Breakpoint bp(addr, NORMAL);
  bp.condition = std::move(condition);
  bp.condition_str = cond_str;
  bp.pass_count = pass_count;
  breakpoints.push_back(std::move(bp));
  bump_bp_generation();
}

void z80_del_breakpoint(word addr) {
  CpcStopCoordinationGuard const coordination;
  const auto before = breakpoints.size();
  breakpoints.erase(
      std::remove_if(breakpoints.begin(), breakpoints.end(),
                     [&](const auto& b) { return b.address == addr; }),
      breakpoints.end());
  // Mirror z80_add_breakpoint: only bump when the arming actually changed.
  // A no-op del must not invalidate an in-flight wait-bp / input-key hit.
  if (breakpoints.size() != before) bump_bp_generation();
}

void z80_clear_breakpoints() {
  CpcStopCoordinationGuard const coordination;
  breakpoints.clear();
  bump_bp_generation();
}

void z80_step_instruction() {
  if (subcycle::Machine* m = subcycle_bridge_machine()) {
    m->step_instruction();  // probe-blind: never re-trips the halt
    // Blind, but the probe is on the board and was ticked along: a fetch at
    // an address it has a comparator for (the next turn of a loop a
    // breakpoint sits in) closes its latch all the same. Nobody collects
    // that hit, and the next frame would report it as a breakpoint stop,
    // at an address the CPU has long left and even after the breakpoint was
    // deleted. A hit is collected in the frame that latched it, so whatever
    // is latched here came from this step.
    m->probe_resume();
    subcycle_bridge_sync_regs_view();
    subcycle_bridge_sync_chip_views();  // rom:LO etc. follow the step's OUTs
  }
}

namespace {
// A step-out that can never converge must not hold the caller for the whole
// wall-clock deadline: the IPC server serves one connection at a time with
// handle_command() inline, so those seconds freeze every client — the caller
// cannot even send `pause`, because its next line is not read until the
// handler returns. Bound the walk by retired instructions as well as by time.
// There is deliberately NO instruction budget, and the deadline does NOT try
// to diagnose WHY it expired.
//
// A fixed instruction count is host-dependent guesswork against a fixed
// wall-clock deadline: the stepped path measures ~390k instr/s here, so 5s is
// ~1.9M instructions on this machine and something else on another. A budget
// tuned to fire inside the deadline on one host is dead code on a faster one
// and a false "never returns" on a slower one.
//
// Classifying the timeout as "spinning" vs "slow" was tried too and is worse:
// it cannot be done honestly. CPC interrupts fire every ~300us and push, so
// stack motion proves nothing; excluding interrupt churn then mis-scores the
// firmware's own frames and produced a false SUCCESS in testing. Deciding
// whether a frame will ever return is the halting problem wearing a hat.
//
// So Stalled means exactly one thing the code can actually know for certain:
// no sub-cycle machine is attached, so nothing can retire. Everything else
// that runs out of time is an honest Timeout.
// Sample the clock (and offer the CPU up) on this stride rather than once per
// retired instruction. This is tidiness, NOT a measured win: Machine::
// step_instruction() runs up to 4096 board_tick() calls, so it dominates and
// neither a steady_clock::now() nor a decode is the cost driver here. The
// budget above is what actually bounds a runaway; the clock is the backstop.
constexpr uint64_t kStepOutClockStride = 4096;
// Upper bound on waiting for the Z80 thread to leave z80_execute() after a
// callee skip. A frame is 20ms, so this is generous; the point is that it
// terminates rather than spinning inside a deadline-bounded walk forever.
constexpr int kIdleWaitMs = 1000;

// Does a user breakpoint armed at `pc` want to stop here?
//
// Deliberately NOT z80_probe_exec_should_break(): that is a post-filter for a
// hit the probe already latched, so it answers "honour this stop" and returns
// true on an empty list (the step machinery arms the probe without one). Here
// the question is the opposite — "is a user breakpoint sitting at this PC?" —
// and that rule would answer yes on every single stepped instruction. Ask the
// list directly, through the shared fire predicate so conditions and pass
// counts keep their one definition. z80.PC already equals `pc` (we just
// stepped onto it), so no publish/restore dance is needed.
bool user_breakpoint_fires_at(word pc) {
  for (auto& b : breakpoints) {
    if (b.type != NORMAL || b.address != pc) continue;
    if (z80_bp_should_fire(b, pc)) return true;
  }
  return false;
}

// Is a user breakpoint armed at `pc` at all? Asked before the fetch, so it
// must not judge: the shared predicate counts the hit.
bool user_breakpoint_listed_at(word pc) {
  for (const auto& b : breakpoints)
    if (b.type == NORMAL && b.address == pc) return true;
  return false;
}
}  // namespace

namespace {
// How often a walk looks again while a pause lease keeps it from running the
// machine. A lease is one operation long.
constexpr auto kLeaseRetry = std::chrono::microseconds(200);

Z80RunUntilResult run_until_ephemeral(
    word target, std::chrono::steady_clock::time_point deadline,
    const BreakpointHitConsumer& consume_hit,
    const Z80AbortPredicate& should_abort) {
  z80_add_breakpoint_ephemeral(target);

  // Drop a hit latched before we armed: it belongs to whatever ran last, and
  // mistaking it for our landing would end the command at the wrong PC.
  if (consume_hit) {
    uint16_t stale_pc = 0;
    bool stale_watch = false;
    consume_hit(stale_pc, stale_watch);
  }

  // Run the machine, and not with a bare cpc_resume(): that does nothing
  // while another actor holds a pause lease, and the walk then waited for a
  // machine nobody had started (beads-pja3). Wait the lease out instead.
  uint64_t run_epoch = 0;
  for (;;) {
    CpcWalkRun const run = cpc_walk_run(run_epoch);
    if (run == CpcWalkRun::Running) break;
    if (run == CpcWalkRun::Interrupted) {
      z80_remove_ephemeral_breakpoints();
      return Z80RunUntilResult::OtherBreak;
    }
    if (should_abort && should_abort()) {
      z80_remove_ephemeral_breakpoints();
      return Z80RunUntilResult::Aborted;
    }
    if (std::chrono::steady_clock::now() > deadline) {
      z80_remove_ephemeral_breakpoints();
      return Z80RunUntilResult::Timeout;
    }
    std::this_thread::sleep_for(kLeaseRetry);
  }
  bool landed = false;
  for (;;) {
    // A different epoch means someone else resumed the machine out from under
    // us; whatever happens next is not our run to interpret.
    if (cpc_resume_epoch() != run_epoch) {
      z80_remove_ephemeral_breakpoints();
      return Z80RunUntilResult::OtherBreak;
    }
    // Read before the hit is looked for: a breakpoint latches its hit before
    // its stop is announced, so a stop seen here has its hit found below. In
    // the other order a stop announced between the two reads was taken for
    // an arrival with no hit, and the caller could not tell it was its own
    // breakpoint at `target` (beads-1meo).
    bool const stopped = cpc_announced_stopped();
    if (consume_hit) {
      uint16_t hit_pc = 0;
      bool watch = false;
      if (consume_hit(hit_pc, watch)) {
        // A watchpoint that happens to fire at `target` is NOT our landing.
        if (!watch && hit_pc == target) {
          landed = true;
          break;
        }
        cpc_pause_if_epoch(run_epoch);
        z80_remove_ephemeral_breakpoints();
        return Z80RunUntilResult::OtherBreak;
      }
    }
    // Stopped, and not merely leased: g_emu_paused is also set while another
    // actor holds a pause lease (a memory write, a register edit), and
    // taking that for the stop ended the walk short of its target with the
    // machine about to run on (beads-pja3). The announced state is settled
    // only by a stop somebody asked for, once the frame runner has parked.
    if (stopped) {
      landed = z80.PC.w.l == target;
      break;
    }
    // A core that is quitting ends the walk without pausing anything.
    if (cpc_walk_interrupted()) {
      cpc_pause_if_epoch(run_epoch);
      z80_remove_ephemeral_breakpoints();
      return Z80RunUntilResult::OtherBreak;
    }
    // Polled with the deadline, not instead of it: a wait whose caller is
    // being torn down must end now, not when its own clock says so.
    if (should_abort && should_abort()) {
      cpc_pause_if_epoch(run_epoch);
      z80_remove_ephemeral_breakpoints();
      return Z80RunUntilResult::Aborted;
    }
    if (std::chrono::steady_clock::now() > deadline) {
      if (!cpc_pause_if_epoch(run_epoch)) {
        z80_remove_ephemeral_breakpoints();
        return Z80RunUntilResult::OtherBreak;
      }
      z80_remove_ephemeral_breakpoints();
      // The frame in flight runs on after the pause: a Timeout is a stop,
      // so answer once it has happened (beads-veb0).
      cpc_wait_announced_stopped(should_abort);
      return Z80RunUntilResult::Timeout;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }

  if (!g_emu_paused.load(std::memory_order_acquire) &&
      !cpc_pause_if_epoch(run_epoch)) {
    z80_remove_ephemeral_breakpoints();
    return Z80RunUntilResult::OtherBreak;
  }
  z80_remove_ephemeral_breakpoints();
  if (!landed) return Z80RunUntilResult::OtherBreak;
  // Landed on our address, but a user breakpoint armed there fired too — the
  // user's stop wins over our bookkeeping.
  if (z80_last_probe_hit_was_user_breakpoint())
    return Z80RunUntilResult::OtherBreak;
  // cpc_pause_if_epoch() flags the pause under the pause mutex but does not
  // wait for the Z80 thread to leave z80_execute(); that mutex guards
  // pause/resume transitions, not execution. Callers step the machine from
  // their own thread straight after this returns, so wait here — bounded, so a
  // Z80 thread that never goes idle cannot outlive this walk's own deadline.
  if (!cpc_wait_until_idle(kIdleWaitMs)) return Z80RunUntilResult::Timeout;
  return Z80RunUntilResult::Landed;
}

// What a walk that ended tells the run-state observer (CpcWalk).
void walk_verdict(Z80RunUntilResult result) {
  switch (result) {
    case Z80RunUntilResult::Landed:
      cpc_walk_verdict(CpcStopReason::StepDone);
      break;
    case Z80RunUntilResult::Timeout:
      cpc_walk_verdict(CpcStopReason::StepTimeout);
      break;
    case Z80RunUntilResult::Stalled:
      cpc_walk_verdict(CpcStopReason::StepStalled);
      break;
    case Z80RunUntilResult::OtherBreak:
    case Z80RunUntilResult::Aborted:
      cpc_walk_stopped_by_other();
      break;
  }
}

Z80StepOutResult step_out_until(std::chrono::steady_clock::time_point deadline,
                                const BreakpointHitConsumer& consume_hit,
                                bool& stepped_onto_breakpoint);
}  // namespace

Z80RunUntilResult z80_run_until_ephemeral(
    word target, std::chrono::steady_clock::time_point deadline,
    const BreakpointHitConsumer& consume_hit,
    const Z80AbortPredicate& should_abort) {
  // Asked before the machine check as well as inside the walk: a caller
  // that is already going away wants an answer now, and "nothing can run" is
  // not the reason it is being told to stop.
  if (should_abort && should_abort()) return Z80RunUntilResult::Aborted;
  // Nothing can reach `target` without a machine, so waiting for it is waiting
  // for the deadline. z80_step_out_finish() bails the same way; leaving this
  // one out meant `step to` and `step over` still burned the full 5s in the
  // unit-test binary.
  if (subcycle_bridge_machine() == nullptr) return Z80RunUntilResult::Stalled;
  CpcWalk const walk;
  Z80RunUntilResult const result =
      run_until_ephemeral(target, deadline, consume_hit, should_abort);
  walk_verdict(result);
  return result;
}

Z80StepOutResult z80_step_out_finish(int timeout_ms,
                                     const BreakpointHitConsumer& consume_hit) {
  return z80_step_out_until(
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms),
      consume_hit);
}

namespace {
void walk_verdict(Z80StepOutResult result, bool stepped_onto_breakpoint) {
  switch (result) {
    case Z80StepOutResult::Done:
      cpc_walk_verdict(CpcStopReason::StepDone);
      break;
    case Z80StepOutResult::Timeout:
      cpc_walk_verdict(CpcStopReason::StepTimeout);
      break;
    case Z80StepOutResult::Stalled:
      cpc_walk_verdict(CpcStopReason::StepStalled);
      break;
    case Z80StepOutResult::BreakpointHit:
      // A breakpoint the walk stepped onto has been given as the verdict
      // already; anything else that ended it is somebody else's stop.
      if (!stepped_onto_breakpoint) cpc_walk_stopped_by_other();
      break;
  }
}
}  // namespace

Z80StepOutResult z80_step_out_until(
    std::chrono::steady_clock::time_point deadline,
    const BreakpointHitConsumer& consume_hit) {
  // Without a machine nothing can retire: SP never moves and the walk below
  // would spin to the deadline for nothing. The unit-test binary never calls
  // subcycle_bridge_start(), so this is the difference between a 5s hot spin
  // on every suite run and an immediate, honest answer.
  if (subcycle_bridge_machine() == nullptr) return Z80StepOutResult::Stalled;
  CpcWalk const walk;
  bool stepped_onto_breakpoint = false;
  Z80StepOutResult const result =
      step_out_until(deadline, consume_hit, stepped_onto_breakpoint);
  walk_verdict(result, stepped_onto_breakpoint);
  return result;
}

Z80StepOutResult z80_step_over(uint32_t count,
                               std::chrono::steady_clock::time_point deadline) {
  if (subcycle_bridge_machine() == nullptr) return Z80StepOutResult::Stalled;
  CpcWalk const walk;
  uint64_t operation_epoch = cpc_resume_epoch();
  for (uint32_t i = 0; i < count; ++i) {
    word pc = 0;
    Z80StepClass cls;
    bool interrupted = false;
    {
      // As the step-out walk steps: under the lock every pause, resume and
      // list edit takes, and only while the machine is still stopped and
      // still ours.
      CpcStopCoordinationGuard const coordination;
      interrupted = coordination.resume_epoch() != operation_epoch ||
                    !g_emu_paused.load(std::memory_order_acquire) ||
                    cpc_walk_interrupted();
      if (!interrupted) {
        pc = z80.PC.w.l;
        cls = z80_classify_at(pc);
        // A CALL is run over below. An RST is stepped into, and the walk
        // below finishes the frame it opened. Anything else is the step.
        if (!cls.is_call) z80_step_instruction();
      }
    }
    if (interrupted) {
      cpc_walk_stopped_by_other();
      return Z80StepOutResult::BreakpointHit;
    }
    if (cls.is_call) {
      switch (z80_run_until_ephemeral(static_cast<word>(pc + cls.length),
                                      deadline)) {
        case Z80RunUntilResult::Landed:
          break;
        case Z80RunUntilResult::OtherBreak:
        case Z80RunUntilResult::Aborted:  // no predicate passed: unreachable
          return Z80StepOutResult::BreakpointHit;
        case Z80RunUntilResult::Timeout:
          return Z80StepOutResult::Timeout;
        case Z80RunUntilResult::Stalled:
          return Z80StepOutResult::Stalled;
      }
      operation_epoch = cpc_resume_epoch();
    } else if (cls.is_rst) {
      Z80StepOutResult const out = z80_step_out_until(deadline);
      if (out != Z80StepOutResult::Done) return out;
      operation_epoch = cpc_resume_epoch();
    }
    // The clock is looked at between instructions, on the stride the
    // step-out walk uses: a count of millions must not outlive the deadline.
    if (i + 1 < count && (i % kStepOutClockStride) == kStepOutClockStride - 1 &&
        std::chrono::steady_clock::now() > deadline) {
      cpc_walk_verdict(CpcStopReason::StepTimeout);
      return Z80StepOutResult::Timeout;
    }
  }
  cpc_walk_verdict(CpcStopReason::StepDone);
  return Z80StepOutResult::Done;
}

namespace {
Z80StepOutResult step_out_until(std::chrono::steady_clock::time_point deadline,
                                const BreakpointHitConsumer& consume_hit,
                                bool& stepped_onto_breakpoint) {
  word const entry_sp = z80.SP.w.l;
  uint64_t operation_epoch = cpc_resume_epoch();
  uint64_t retired = 0;
  // Stack slots holding the return address of each frame this walk has entered
  // (a stepped-into RST, or an accepted interrupt).
  //
  // Deliberately slots, not a counter. A counter can only express "entered"
  // and "returned", and the CPC has restarts that do NEITHER: LOW JUMP (&08)
  // and FIRM JUMP (&28) push a return address, then the handler POPs it,
  // reads its inline operand and JUMPS away — the return never happens. A
  // counter is then inflated forever and the walk finishes a frame too high.
  // Tracking the slot says it exactly: an entry is gone once the stack has
  // risen past it, which covers a normal return AND a discarded one, with no
  // special case for either.
  std::vector<word> entered;
  // The word most recently popped off the stack, so a `POP rr : JP (rr)`
  // computed return can be told apart from an in-frame jump-table dispatch.
  word last_popped = 0;
  // Signed distance makes an FFFE→0000 stack wrap count as unwound. A
  // conjunct of the exit, never the test on its own.
  auto unwound = [&]() {
    return static_cast<int16_t>(entry_sp - z80.SP.w.l) < 0;
  };
  auto read_word = [](word addr) {
    return static_cast<word>(z80_read_mem(addr) |
                             (z80_read_mem(static_cast<word>(addr + 1)) << 8));
  };

  for (;;) {
    // Somebody ran the machine under the walk, or asked for it to stop. The
    // second cannot be seen from the run state: the walk single-steps a
    // machine that is stopped already.
    if (cpc_resume_epoch() != operation_epoch ||
        !g_emu_paused.load(std::memory_order_acquire) ||
        cpc_walk_interrupted()) {
      z80_remove_ephemeral_breakpoints();
      return Z80StepOutResult::BreakpointHit;
    }
    // Drop entries the stack has already risen past — returned from, or
    // discarded by a tail-jumping restart. Done here, before the exit tests
    // read `entered`, and using the CURRENT SP: an entry must still be live
    // while its own RET is being judged, or that RET would be mistaken for
    // this frame's.
    while (!entered.empty() &&
           static_cast<int16_t>(z80.SP.w.l - entered.back()) > 0)
      entered.pop_back();

    word const pc = z80.PC.w.l;
    bool took_step = false;
    // ONE decode per instruction, not three: is_call/is_ret/is_indirect_jump
    // each decode independently, and this loop needs all of them.
    Z80StepClass const cls = z80_classify_at(pc);
    // Only a real CALL puts its return address at pc+len. A CPC firmware RST
    // (08/10/18/28 — LOW JUMP, SIDE CALL, FAR CALL, FIRM JUMP) carries inline
    // operand bytes after the opcode and resumes past them, so an ephemeral
    // planted at pc+1 sits on data that is never fetched as an instruction: it
    // never fires and the machine free-runs to the deadline — precisely the
    // bug this walk exists to kill. RSTs are therefore stepped rather than
    // skipped. Slower through the firmware, but correct without hard-coding a
    // firmware ABI; nested CALLs inside the RST handler still skip at speed.
    if (cls.is_call) {
      word const next_pc = static_cast<word>(pc + cls.length);
      switch (z80_run_until_ephemeral(next_pc, deadline, consume_hit)) {
        case Z80RunUntilResult::OtherBreak:
          return Z80StepOutResult::BreakpointHit;
        case Z80RunUntilResult::Timeout:
          return Z80StepOutResult::Timeout;
        case Z80RunUntilResult::Stalled:
          return Z80StepOutResult::Stalled;
        case Z80RunUntilResult::Aborted:  // no predicate passed: unreachable
          return Z80StepOutResult::Stalled;
        case Z80RunUntilResult::Landed:
          break;
      }
      // The helper leaves us paused, so the epoch it resumed under is still
      // current; adopt it as ours for the foreign-pause check up top.
      operation_epoch = cpc_resume_epoch();
      // No backstop here, deliberately. There used to be a
      // `depth == 0 && unwound()` check for "a callee unwound OUR frame
      // itself". It was a false-finish generator: a plain `POP` earlier in the
      // frame lifts SP above entry_sp, so the very next CALL-skip ended the
      // walk mid-frame (reproduced: POP HL / CALL sub / RET stopped at the RET
      // with OK). That is the same bug class this walk was rewritten twice to
      // kill -- ANY exit that fires without observing a taken return is it.
      // A callee that really does destroy the stack now runs into the deadline
      // and reports an honest timeout, which beats OK at the wrong address.
    } else {
      word const sp_before = z80.SP.w.l;
      word const expected_next = static_cast<word>(pc + cls.length);
      bool interrupted = false;
      bool fires = false;
      {
        CpcStopCoordinationGuard const coordination;
        interrupted = coordination.resume_epoch() != operation_epoch ||
                      !g_emu_paused.load(std::memory_order_acquire) ||
                      cpc_walk_interrupted();
        if (!interrupted) z80_step_instruction();
      }
      if (interrupted) {
        z80_remove_ephemeral_breakpoints();
        return Z80StepOutResult::BreakpointHit;
      }
      took_step = true;

      // Frame accounting. The exit condition is a RETURN THAT WAS TAKEN at the
      // frame the walk started in — NOT "a RET-class opcode retired" AND "SP
      // is above where we began", which are two independent facts that an
      // untaken `RET cc` satisfies together the moment an earlier POP has
      // lifted SP. (Reproduced: `POP HL / RET NZ (not taken) / RET` stopped on
      // the RET NZ, still inside the frame.) Tracking entered frames by their
      // return slot is also what makes interrupts safe with no special case:
      // an accepted interrupt pushes and vectors away, and its slot retires
      // itself when the stack rises past it — however that happens.
      word const sp_after = z80.SP.w.l;
      word const pc_after = z80.PC.w.l;
      bool const pushed = static_cast<word>(sp_before - sp_after) == 2;
      bool const popped = static_cast<word>(sp_after - sp_before) == 2;

      if (cls.is_rst && pushed) {
        entered.push_back(sp_after);  // stepped into the restart handler
      } else if (pushed && pc_after != expected_next) {
        // Pushed two bytes AND vectored somewhere other than the next
        // instruction, without being a call: an interrupt was accepted. A
        // plain PUSH also drops SP by 2, but leaves PC at expected_next.
        entered.push_back(sp_after);
      } else if (cls.is_ret && popped) {
        // A taken return — an untaken `RET cc` moves no stack at all — with
        // no entered frame left to return from, and the stack above where the
        // walk began.
        //
        // `unwound()` is a conjunct, never the test on its own. Firmware
        // arrives places by JP and leaves by RET, so a taken RET can appear
        // with no entry of ours behind it; requiring the stack to have risen
        // past our starting level rejects those. No decrement here: pruning at
        // the top of the loop retires the entry once SP passes its slot.
        if (entered.empty() && unwound()) return Z80StepOutResult::Done;
      } else if (cls.is_indirect_jump && entered.empty() &&
                 pc_after == last_popped && unwound()) {
        // `POP HL : JP (HL)` — how hand-written Z80 returns to a computed
        // address. Only a jump to the word we just popped counts; a jump-table
        // `JP (HL)` inside the frame goes somewhere else entirely.
        return Z80StepOutResult::Done;
      }
      // A POP does not write memory, so the word it lifted is still sitting at
      // the pre-step SP.
      if (popped) last_popped = read_word(sp_before);

      // A breakpoint is met where a run meets it: on its opcode's fetch. Run
      // the machine through that fetch, and judge the breakpoint there, the
      // way the probe path does. Stopping at the boundary before it instead
      // left the fetch to the next run, which stopped at the same breakpoint
      // a second time and counted it twice (beads-w88g).
      //
      // Under the guard: `breakpoints` is shared with the DevTools editor on
      // the render thread, and every mutator (add/del/clear) takes this same
      // guard. Scanning it outside was a genuine data race — the IPC walk
      // releases its pause lease before starting, and the GUI walk runs on a
      // worker thread, so in both cases the render thread is free to add or
      // delete breakpoints mid-walk.
      {
        CpcStopCoordinationGuard const coordination;
        interrupted = coordination.resume_epoch() != operation_epoch ||
                      !g_emu_paused.load(std::memory_order_acquire) ||
                      cpc_walk_interrupted();
        if (!interrupted && user_breakpoint_listed_at(pc_after)) {
          if (subcycle_bridge_park_on_fetch(pc_after)) {
            fires = user_breakpoint_fires_at(pc_after);
          } else if (z80.PC.w.l != pc_after) {
            entered.push_back(z80.SP.w.l);  // an interrupt came first
          }
        }
      }
      if (interrupted) {
        z80_remove_ephemeral_breakpoints();
        return Z80StepOutResult::BreakpointHit;
      }

      // z80_step_instruction() is probe-blind, so without this a breakpoint
      // the user armed inside THIS frame is walked straight through, while the
      // identical breakpoint inside a skipped callee stops the command — an
      // asymmetry with no defensible explanation. Watchpoints stay unreported
      // on the stepped path: step_instruction() surfaces no memory-access
      // record to judge them against.
      if (fires) {
        z80_remove_ephemeral_breakpoints();
        // Publish it like the probe would, so `wait bp` and the DevTools
        // panel see a breakpoint stop rather than a silent pause.
        z80.breakpoint_reached = 1;
        z80.watchpoint_reached = 0;  // an exec stop, not a watchpoint
        z80_record_probe_hit_source(true);
        // And tell the run-state observer what the step ran into: nothing
        // committed this stop, so nobody else has noted it.
        CpcRunCause met;
        met.reason = CpcStopReason::Breakpoint;
        met.has_pc = true;
        met.pc = z80.PC.w.l;
        met.addr = z80.PC.w.l;
        cpc_walk_verdict(met);
        stepped_onto_breakpoint = true;
        return Z80StepOutResult::BreakpointHit;
      }
    }

    bool clock_due = true;
    if (took_step) {
      clock_due = (++retired % kStepOutClockStride) == 0;
      if (clock_due) std::this_thread::yield();
    }
    if (clock_due && std::chrono::steady_clock::now() > deadline) {
      // If the epoch moved, someone else owns the machine; do not claim this
      // walk timed out or stalled while it is still running.
      if (!cpc_pause_if_epoch(operation_epoch)) {
        z80_remove_ephemeral_breakpoints();
        return Z80StepOutResult::BreakpointHit;
      }
      z80_remove_ephemeral_breakpoints();
      return Z80StepOutResult::Timeout;
    }
  }
}
}  // namespace

// ---- Tool-facing memory accessors (IPC, DevTools, expr parser) ----------
// All of these read/write the machine's CPU-visible view via peeks — no
// watchpoint hits, no IPC re-entrancy. When the machine is not up (unit
// tests, early startup) they fall back to the host bank tables so tools
// that plant bytes in membank_read/pbRAM keep working.

extern byte* pbRAM;
extern byte *membank_read[4], *membank_write[4];
extern t_CPC CPC;

byte z80_read_mem(word addr) {
  if (subcycle::Machine const* m = subcycle_bridge_machine())
    return m->peek_mem(addr);
  // No machine yet (unit tests, or the app's pre-init window where the IPC
  // server already listens): a null bank must read as open bus, not crash
  // (beads-nzhe). Unit-test fixtures plant their banks and keep working.
  // Load the bank pointer once and index the local: re-reading the table
  // mid-access (as g_memory_bus.read_raw does) could observe a different
  // value between the null check and the dereference while a rebuild frees
  // the banks (beads-nzhe review round 3).
  byte const* const bank = membank_read[addr >> 14];
  if (bank == nullptr) return 0xFF;
  return bank[addr & 0x3fff];
}

void z80_write_mem(word addr, byte val) {
  if (subcycle::Machine* m = subcycle_bridge_machine()) {
    m->poke_mem(addr, val);
    return;
  }
  // clang-tidy FP: the pointee must stay mutable, this path writes through
  // the bank.
  // NOLINTNEXTLINE(misc-const-correctness)
  byte* const bank = membank_write[addr >> 14];
  if (bank == nullptr) return;  // pre-init: nowhere to land (beads-nzhe)
  bank[addr & 0x3fff] = val;
}

byte z80_cpu_read_mem(word addr) { return z80_read_mem(addr); }

void z80_cpu_write_mem(word addr, byte val) { z80_write_mem(addr, val); }

byte z80_read_mem_via_write_bank(word addr) {
  // The banked RAM byte at addr, ignoring ROM overlays — what a CPU write
  // would land on (the "write bank" view of the memory hex window).
  //
  // mem_peek_ram, not mem_read_ram: the latter bypasses banking entirely and
  // only ever sees the base 64K, so it disagreed with the legacy core's
  // read_raw_via_write_bank for the banked 0x4000-0x7FFF window.
  if (subcycle::Machine const* m = subcycle_bridge_machine())
    return mem_peek_ram(m->mem(), addr);
  byte const* const bank = membank_write[addr >> 14];
  if (bank == nullptr) return 0xFF;  // pre-init (beads-nzhe)
  return bank[addr & 0x3fff];
}

byte z80_read_mem_raw_bank(word addr, int bank) {
  // One physical 16K page (base 64K then expansion), independent of banking.
  const size_t phys = (static_cast<size_t>(bank) * 16384) + (addr % 16384);
  if (subcycle::Machine const* m = subcycle_bridge_machine())
    return phys < m->ram_size() ? m->ram_read(phys) : 0xFF;
  // Host fallback: an unvalidated --bank=N must not read past pbRAM. Bound it
  // by what was allocated, not CPC.ram_size (`config set ram_size` stages a
  // bigger size before any rebuild). The size is loaded before the pointer
  // (published first, cleared last), and pbRAM once into a local, so a
  // rebuild in between can only shrink the bound, never outgrow the buffer.
  const size_t ram_bytes = cpc_host_ram_bytes();
  byte const* const ram = pbRAM;
  if (ram == nullptr) return 0xFF;
  return phys < ram_bytes ? ram[phys] : 0xFF;
}

// The Multiface II STOP button (the hw/mf2 Device rides the bridge).
void z80_mf2stop() { subcycle_bridge_mf2_stop(); }

namespace {

bool eval_bp_condition(const Breakpoint& b, uint16_t addr) {
  if (!b.condition) return true;
  ExprContext ctx;
  ctx.z80 = &z80;
  ctx.crtc = &CRTC;
  ctx.ga = &GateArray;
  ctx.psg = &PSG;
  ctx.address = addr;
  return expr_eval(b.condition.get(), ctx) != 0;
}

bool eval_wp_condition(const Watchpoint& w, uint16_t addr, uint8_t val,
                       uint8_t old_val, bool is_write) {
  if (!w.condition) return true;
  ExprContext ctx;
  ctx.z80 = &z80;
  ctx.crtc = &CRTC;
  ctx.ga = &GateArray;
  ctx.psg = &PSG;
  ctx.address = addr;
  ctx.value = val;
  ctx.previous = old_val;
  ctx.mode = is_write ? 2 : 1;
  return expr_eval(w.condition.get(), ctx) != 0;
}

}  // namespace

// The one pair of fire predicates: condition eval + hit-count/pass-count
// bookkeeping. The legacy core's exec/read/write loops and the engine=1
// probe post-filters all funnel through these two, so conditional and
// pass-count semantics cannot drift between the engines.
bool z80_bp_should_fire(Breakpoint& b, word pc) {
  if (!eval_bp_condition(b, pc)) return false;
  b.hit_count++;
  return b.pass_count <= 0 || b.hit_count >= b.pass_count;
}

bool z80_wp_should_fire(Watchpoint& w, word addr, byte val, byte old_val,
                        bool is_write) {
  if (is_write && !(w.type & WRITE)) return false;
  if (!is_write && !(w.type & READ)) return false;
  if (addr < w.address || addr >= w.address + w.length) return false;
  if (!eval_wp_condition(w, addr, val, old_val, is_write)) return false;
  w.hit_count++;
  return w.pass_count <= 0 || w.hit_count >= w.pass_count;
}

bool z80_probe_exec_should_break(uint16_t pc, bool& user_breakpoint_fired) {
  user_breakpoint_fired = false;
  // The hit identity IS the PC for condition purposes. The machine parks
  // mid-fetch, so the synced view holds a PC already past the opcode —
  // evaluating `pc == <bp addr>` against that made a true condition false at
  // its own breakpoint (beads-tib2). Publish the hit PC for evaluation, then
  // restore the mid-fetch view when we resume (the ack path re-publishes on
  // a real pause).
  const word saved_pc = z80.PC.w.l;
  z80.PC.w.l = pc;
  if (breakpoints.empty()) return true;
  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  bool any = false;
  for (BreakpointType const type : {NORMAL, EPHEMERAL}) {
    for (auto& b : breakpoints) {
      if (b.address != pc || b.type != type) continue;
      any = true;
      if (z80_bp_should_fire(b, static_cast<word>(pc))) {
        user_breakpoint_fired = b.type == NORMAL;
        return true;
      }
    }
  }
  if (!any) return true;
  z80.PC.w.l = saved_pc;
  return false;
}

bool z80_probe_exec_should_break(uint16_t pc) {
  bool user_breakpoint_fired = false;
  return z80_probe_exec_should_break(pc, user_breakpoint_fired);
}

void z80_record_probe_hit_source(bool user_breakpoint) {
  g_last_probe_hit_user_breakpoint.store(user_breakpoint,
                                         std::memory_order_release);
}

bool z80_last_probe_hit_was_user_breakpoint() {
  return g_last_probe_hit_user_breakpoint.load(std::memory_order_acquire);
}

bool z80_probe_watch_should_break(uint16_t addr, uint8_t data, bool is_write,
                                  uint8_t old_val) {
  // Step-machinery parity with the exec filter: a probe armed with no host
  // list must keep breaking. Beyond that, judge the hit like the exec side —
  // per matching watchpoint, conditions and pass counts included. The
  // pre-fix body returned `watchpoints.empty()` verbatim: with ANY
  // watchpoint armed, every latched memory hit was silently resumed —
  // `wp add` armed cleanly and nothing ever fired (beads-tib2).
  if (watchpoints.empty()) return true;
  for (auto& w : watchpoints) {
    // z80_wp_should_fire owns kind, range, condition and pass-count — the
    // same predicate both engines' loops funnel through.
    if (z80_wp_should_fire(w, static_cast<word>(addr), data, old_val, is_write))
      return true;
  }
  // The hit matches no armed watchpoint (or its conditions refused it):
  // resume without pausing.
  return false;
}

void z80_remove_ephemeral_breakpoints() {
  CpcStopCoordinationGuard const coordination;
  z80_remove_ephemeral_breakpoints_while_coordinated();
}

void z80_remove_ephemeral_breakpoints_while_coordinated() {
  breakpoints.erase(
      std::remove_if(breakpoints.begin(), breakpoints.end(),
                     [](const Breakpoint& b) { return b.type == EPHEMERAL; }),
      breakpoints.end());
}

// external API consumed by other translation units/tests; internal linkage
// would break the link.
// NOLINTNEXTLINE(misc-use-internal-linkage)
const std::vector<Breakpoint>& z80_list_breakpoints_ref() {
  return breakpoints;
}

std::vector<BreakpointSnapshot> z80_breakpoints_snapshot() {
  CpcStopCoordinationGuard const coordination;
  std::vector<BreakpointSnapshot> result;
  result.reserve(breakpoints.size());
  for (const auto& bp : breakpoints) {
    result.push_back(
        {bp.address, bp.type, bp.pass_count, bp.hit_count, bp.condition_str});
  }
  return result;
}

// --- IO breakpoints ---
namespace {
std::vector<IOBreakpoint> io_breakpoints;
}  // namespace

bool z80_check_io_breakpoint(word port, IOBreakpointDir access, byte val) {
  if (io_breakpoints.empty()) return false;
  for (auto& bp : io_breakpoints) {
    if ((bp.dir & access) && ((port & bp.mask) == (bp.port & bp.mask))) {
      if (bp.condition) {
        ExprContext ctx;
        ctx.z80 = &z80;
        ctx.crtc = &CRTC;
        ctx.ga = &GateArray;
        ctx.psg = &PSG;
        ctx.address = port;
        ctx.value = val;
        if (expr_eval(bp.condition.get(), ctx) == 0) continue;
      }
      return true;
    }
  }
  return false;
}

void z80_add_io_breakpoint(word port, word mask, IOBreakpointDir dir) {
  CpcStopCoordinationGuard const coordination;
  IOBreakpoint bp;
  bp.port = port;
  bp.mask = mask;
  bp.dir = dir;
  io_breakpoints.push_back(std::move(bp));
  bump_bp_generation();
}

// external API consumed by other translation units/tests; internal linkage
// would break the link.
// NOLINTNEXTLINE(misc-use-internal-linkage)
void z80_add_io_breakpoint_cond(word port, word mask, IOBreakpointDir dir,
                                std::unique_ptr<ExprNode> condition,
                                const std::string& cond_str) {
  CpcStopCoordinationGuard const coordination;
  IOBreakpoint bp;
  bp.port = port;
  bp.mask = mask;
  bp.dir = dir;
  bp.condition = std::move(condition);
  bp.condition_str = cond_str;
  io_breakpoints.push_back(std::move(bp));
  bump_bp_generation();
}

void z80_del_io_breakpoint(int index) {
  CpcStopCoordinationGuard const coordination;
  if (index >= 0 && index < static_cast<int>(io_breakpoints.size())) {
    io_breakpoints.erase(io_breakpoints.begin() + index);
    bump_bp_generation();
  }
}

// IO breakpoints reach the SAME latch as exec/watch hits: an IO probe hit runs
// through process_probe_hit() -> z80_call_breakpoint_hit_hook() ->
// notify_breakpoint_hit(), and consume_breakpoint_hit() gates on the arming
// generation. Skipping the bump here left `wait bp` able to report a stale IO
// hit from a previous arming -- the same defect the stamp exists to close.
void z80_clear_io_breakpoints() {
  CpcStopCoordinationGuard const coordination;
  io_breakpoints.clear();
  bump_bp_generation();
}

// external API consumed by other translation units/tests; internal linkage
// would break the link.
// NOLINTNEXTLINE(misc-use-internal-linkage)
const std::vector<IOBreakpoint>& z80_list_io_breakpoints_ref() {
  return io_breakpoints;
}

std::vector<IOBreakpointSnapshot> z80_io_breakpoints_snapshot() {
  CpcStopCoordinationGuard const coordination;
  std::vector<IOBreakpointSnapshot> result;
  result.reserve(io_breakpoints.size());
  for (const auto& bp : io_breakpoints) {
    result.push_back({bp.port, bp.mask, bp.dir, bp.condition_str, bp.pass_count,
                      bp.hit_count});
  }
  return result;
}

// --- Watchpoints ---

void z80_add_watchpoint(word addr, word len, WatchpointType type) {
  CpcStopCoordinationGuard const coordination;
  Watchpoint wp(addr, type);
  wp.length = len;
  watchpoints.push_back(std::move(wp));
  bump_bp_generation();
}

// external API consumed by other translation units/tests; internal linkage
// would break the link.
// NOLINTNEXTLINE(misc-use-internal-linkage)
void z80_add_watchpoint_cond(word addr, word len, WatchpointType type,
                             std::unique_ptr<ExprNode> cond,
                             const std::string& cond_str, int pass_count) {
  CpcStopCoordinationGuard const coordination;
  Watchpoint wp(addr, type);
  wp.length = len;
  wp.condition = std::move(cond);
  wp.condition_str = cond_str;
  wp.pass_count = pass_count;
  watchpoints.push_back(std::move(wp));
  bump_bp_generation();
}

void z80_del_watchpoint(int index) {
  CpcStopCoordinationGuard const coordination;
  if (index >= 0 && index < static_cast<int>(watchpoints.size())) {
    watchpoints.erase(watchpoints.begin() + index);
    bump_bp_generation();
  }
}

void z80_clear_watchpoints() {
  CpcStopCoordinationGuard const coordination;
  watchpoints.clear();
  bump_bp_generation();
}

// external API consumed by other translation units/tests; internal linkage
// would break the link.
// NOLINTNEXTLINE(misc-use-internal-linkage)
const std::vector<Watchpoint>& z80_list_watchpoints_ref() {
  return watchpoints;
}

std::vector<WatchpointSnapshot> z80_watchpoints_snapshot() {
  CpcStopCoordinationGuard const coordination;
  std::vector<WatchpointSnapshot> result;
  result.reserve(watchpoints.size());
  for (const auto& wp : watchpoints) {
    result.push_back({wp.address, wp.length, wp.type, wp.pass_count,
                      wp.hit_count, wp.condition_str});
  }
  return result;
}

// --- Ephemeral breakpoints ---

void z80_add_breakpoint_ephemeral(word addr) {
  CpcStopCoordinationGuard const coordination;
  breakpoints.emplace_back(addr, EPHEMERAL);
}

// --- The three lists as one family (the KCPC BP_* requests) ---

bool z80_probe_io_should_break(uint16_t port, uint8_t data, bool is_write) {
  // Parity with the exec and watch filters: a probe armed with no host list
  // keeps breaking.
  if (io_breakpoints.empty()) return true;
  IOBreakpointDir const access = is_write ? IO_OUT : IO_IN;
  for (auto& bp : io_breakpoints) {
    if (!(bp.dir & access)) continue;
    if ((port & bp.mask) != (bp.port & bp.mask)) continue;
    if (bp.condition) {
      ExprContext ctx;
      ctx.z80 = &z80;
      ctx.crtc = &CRTC;
      ctx.ga = &GateArray;
      ctx.psg = &PSG;
      ctx.address = port;
      ctx.value = data;
      ctx.mode = is_write ? 2 : 1;
      if (expr_eval(bp.condition.get(), ctx) == 0) continue;
    }
    bp.hit_count++;
    if (bp.pass_count <= 0 || bp.hit_count >= bp.pass_count) return true;
  }
  // The comparator matched, and no entry that covers this access wants the
  // stop (its condition said no, or its pass count is not reached).
  return false;
}

namespace {

// How many of the probe's comparators the lists take, the way
// subcycle_bridge_sync_probe() fills them: one per distinct address for
// execution (every entry type, a walk's one-shot breakpoint included), one
// per distinct range for watches, one per distinct port and mask for I/O.
// `skip` leaves out the entries a put is about to replace.
template <typename List, typename Key, typename Skip>
std::vector<Key> comparators_used(const List& list,
                                  Key (*key)(const typename List::value_type&),
                                  Skip skip) {
  std::vector<Key> used;
  for (const auto& entry : list) {
    if (skip(entry)) continue;
    Key const k = key(entry);
    if (std::find(used.begin(), used.end(), k) == used.end()) used.push_back(k);
  }
  return used;
}

using WatchKey = std::pair<word, word>;  // address, length
using IoKey = std::pair<word, word>;     // port, mask

word exec_key(const Breakpoint& b) { return static_cast<word>(b.address); }
WatchKey watch_key(const Watchpoint& w) {
  return {static_cast<word>(w.address),
          static_cast<word>(w.length != 0 ? w.length : 1)};
}
IoKey io_key(const IOBreakpoint& b) { return {b.port, b.mask}; }

template <typename Key>
bool room_for(const std::vector<Key>& used, const Key& wanted, size_t limit) {
  return std::find(used.begin(), used.end(), wanted) != used.end() ||
         used.size() < limit;
}

}  // namespace

Z80BpEdit z80_bp_put(const Z80BpSpec& spec, std::string& error,
                     uint64_t& generation) {
  // Parsed before the lock is taken: nothing waits for a parser.
  std::unique_ptr<ExprNode> condition;
  if (!spec.condition.empty()) {
    condition = expr_parse(spec.condition, error);
    if (!condition) {
      generation = z80_breakpoint_generation();
      return Z80BpEdit::BadCondition;
    }
  }
  CpcStopCoordinationGuard const coordination;
  Z80BpEdit result = Z80BpEdit::Ok;
  switch (spec.kind) {
    case Z80BpKind::Exec: {
      auto same = [&](const Breakpoint& b) {
        return b.type == NORMAL && b.address == spec.addr;
      };
      if (!room_for(comparators_used(breakpoints, &exec_key, same), spec.addr,
                    PROBE_MAX_EXEC)) {
        result = Z80BpEdit::LimitReached;
        break;
      }
      breakpoints.erase(
          std::remove_if(breakpoints.begin(), breakpoints.end(), same),
          breakpoints.end());
      Breakpoint bp(spec.addr, NORMAL);
      bp.condition = std::move(condition);
      bp.condition_str = spec.condition;
      bp.pass_count = spec.pass_count;
      breakpoints.push_back(std::move(bp));
      break;
    }
    case Z80BpKind::Watch: {
      auto same = [&](const Watchpoint& w) { return w.address == spec.addr; };
      if (!room_for(comparators_used(watchpoints, &watch_key, same),
                    WatchKey{spec.addr, spec.len_or_mask}, PROBE_MAX_WATCH)) {
        result = Z80BpEdit::LimitReached;
        break;
      }
      watchpoints.erase(
          std::remove_if(watchpoints.begin(), watchpoints.end(), same),
          watchpoints.end());
      Watchpoint wp(spec.addr, static_cast<WatchpointType>(spec.access));
      wp.length = spec.len_or_mask;
      wp.condition = std::move(condition);
      wp.condition_str = spec.condition;
      wp.pass_count = spec.pass_count;
      watchpoints.push_back(std::move(wp));
      break;
    }
    case Z80BpKind::Io: {
      auto same = [&](const IOBreakpoint& b) {
        return b.port == spec.addr && b.mask == spec.len_or_mask;
      };
      if (!room_for(comparators_used(io_breakpoints, &io_key, same),
                    IoKey{spec.addr, spec.len_or_mask}, PROBE_MAX_IO)) {
        result = Z80BpEdit::LimitReached;
        break;
      }
      io_breakpoints.erase(
          std::remove_if(io_breakpoints.begin(), io_breakpoints.end(), same),
          io_breakpoints.end());
      IOBreakpoint bp;
      bp.port = spec.addr;
      bp.mask = spec.len_or_mask;
      bp.dir = static_cast<IOBreakpointDir>(spec.access);
      bp.condition = std::move(condition);
      bp.condition_str = spec.condition;
      bp.pass_count = spec.pass_count;
      io_breakpoints.push_back(std::move(bp));
      break;
    }
  }
  if (result == Z80BpEdit::Ok) bump_bp_generation();
  generation = z80_breakpoint_generation();
  return result;
}

Z80BpEdit z80_bp_remove(Z80BpKind kind, word addr, word mask,
                        uint64_t& generation) {
  CpcStopCoordinationGuard const coordination;
  bool removed = false;
  // Erases what `same` names from `list`; true when anything went.
  auto erase = [&removed](auto& list, auto same) {
    auto const first = std::remove_if(list.begin(), list.end(), same);
    removed = first != list.end();
    list.erase(first, list.end());
  };
  switch (kind) {
    case Z80BpKind::Exec:
      erase(breakpoints, [&](const Breakpoint& b) {
        return b.type == NORMAL && b.address == addr;
      });
      break;
    case Z80BpKind::Watch:
      erase(watchpoints,
            [&](const Watchpoint& w) { return w.address == addr; });
      break;
    case Z80BpKind::Io:
      erase(io_breakpoints, [&](const IOBreakpoint& b) {
        return b.port == addr && b.mask == mask;
      });
      break;
  }
  if (removed) bump_bp_generation();
  generation = z80_breakpoint_generation();
  return removed ? Z80BpEdit::Ok : Z80BpEdit::NotFound;
}

void z80_bp_clear(bool exec, bool watch, bool io, uint64_t& generation) {
  CpcStopCoordinationGuard const coordination;
  if (exec) {
    // A walk's one-shot breakpoint is the walk's, not an entry to clear.
    breakpoints.erase(
        std::remove_if(breakpoints.begin(), breakpoints.end(),
                       [](const Breakpoint& b) { return b.type == NORMAL; }),
        breakpoints.end());
  }
  if (watch) watchpoints.clear();
  if (io) io_breakpoints.clear();
  // Bumped although nothing may have gone, as the clears of each list do: a
  // hit latched under the old arming must not be reported under the new.
  bump_bp_generation();
  generation = z80_breakpoint_generation();
}

std::vector<Z80BpSpec> z80_bp_list(uint64_t& generation) {
  CpcStopCoordinationGuard const coordination;
  std::vector<Z80BpSpec> out;
  out.reserve(breakpoints.size() + watchpoints.size() + io_breakpoints.size());
  for (const auto& bp : breakpoints) {
    if (bp.type != NORMAL) continue;
    Z80BpSpec spec;
    spec.kind = Z80BpKind::Exec;
    spec.addr = static_cast<word>(bp.address);
    spec.pass_count = bp.pass_count;
    spec.hit_count = bp.hit_count;
    spec.condition = bp.condition_str;
    out.push_back(std::move(spec));
  }
  for (const auto& wp : watchpoints) {
    Z80BpSpec spec;
    spec.kind = Z80BpKind::Watch;
    spec.access = wp.type;
    spec.addr = static_cast<word>(wp.address);
    spec.len_or_mask = wp.length != 0 ? wp.length : 1;
    spec.pass_count = wp.pass_count;
    spec.hit_count = wp.hit_count;
    spec.condition = wp.condition_str;
    out.push_back(std::move(spec));
  }
  for (const auto& bp : io_breakpoints) {
    Z80BpSpec spec;
    spec.kind = Z80BpKind::Io;
    spec.access = bp.dir;
    spec.addr = bp.port;
    spec.len_or_mask = bp.mask;
    spec.pass_count = bp.pass_count;
    spec.hit_count = bp.hit_count;
    spec.condition = bp.condition_str;
    out.push_back(std::move(spec));
  }
  generation = z80_breakpoint_generation();
  return out;
}

bool z80_exec_comparator_free() {
  CpcStopCoordinationGuard const coordination;
  return comparators_used(breakpoints, &exec_key, [](const Breakpoint&) {
           return false;
         }).size() < PROBE_MAX_EXEC;
}
