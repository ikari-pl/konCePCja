#pragma once

// The remote IDebugTarget: a core reached over KCPC by `koncepcja --connect`
// (beads-3sp.6, phase 5 of beads-cv2).
//
// The windows draw from a cache. The session thread (remote::Session, which
// owns the one connection) refreshes it as a SessionService: REGS_GET,
// MEM_INFO, then one MEM_READ per merged range the open windows show. The
// render thread never waits on the socket: begin_frame() takes the newest
// refresh by pointer, and the windows read that.
//
// When the cache is refreshed (decision D-A on beads-cv2):
//   - after every stop (EVT_STOPPED), reset and edit, and when a window
//     shows a range the cache does not have (it scrolled, it opened);
//   - every 100 ms while the core runs and a window is open;
//   - every 20 ms while a window with its "Live" toggle on is open.
// Nothing is fetched while no window shows anything.
//
// One refresh is as near to one instant as the wire gives: the registers
// come first and the ranges anchored to PC or SP are resolved against them.
// While the core runs, the requests of one refresh can straddle a frame
// boundary; each reply's stamp says which.
//
// Edits and steps are requests the session thread sends (REGS_SET,
// MEM_WRITE, STEP); the cache is refetched once the core answered, or, for a
// step, once its EVT_STOPPED arrived. A frontend that does not hold control
// has them disabled, with the reason.
//
// The slot ROM flags come from MEM_INFO's mode register: the lower ROM over
// slot 0, the upper over slot 3. A 6128+ cartridge mapping that puts a ROM
// elsewhere is not on the wire, so it is not tinted.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "debug_target.h"
#include "kcpc/kcpc_client.h"
#include "remote_session.h"

namespace remote {

// What one refresh read from the core.
struct DebugSnapshot {
  std::uint64_t generation = 0;
  // The request counter this refresh answered (DebugTarget::fetch()).
  std::uint64_t answers = 0;
  bool have_regs = false;
  kcpc::Regs regs;
  kcpc::Stamp stamp;  // the registers'
  bool have_info = false;
  kcpc::MemInfo info;
  // Per view, the 64 KiB of the CPU address space and a bit per byte that
  // was read; empty when nothing of that view was.
  std::vector<std::uint8_t> bytes[dbg::kViewCount];
  std::vector<std::uint8_t> known[dbg::kViewCount];

  bool has(dbg::View view, std::uint16_t addr, std::uint32_t len) const;
  std::uint8_t at(dbg::View view, std::uint16_t addr) const;
  // Whether every interest's bytes are here (anchors resolved against regs).
  bool covers(const std::vector<dbg::Interest>& interests) const;
};

// A merged range one refresh reads: [addr, addr + len) of a view, never
// across the end of the address space.
struct DebugRange {
  dbg::View view = dbg::View::kCpu;
  std::uint32_t addr = 0;
  std::uint32_t len = 0;
};

// The ranges to read for `interests`, anchors resolved against `regs`:
// wrapped ranges split, those of one view merged when less than `gap` bytes
// apart, then merged further until at most `max_per_view` per view.
std::vector<DebugRange> debug_plan_ranges(
    const std::vector<dbg::Interest>& interests, const kcpc::Regs& regs,
    std::uint32_t gap, std::size_t max_per_view);

// One instruction from a snapshot's CPU view.
DisassembledLine debug_disassemble(const DebugSnapshot& snapshot, word addr);

class DebugTarget;
// The frontend's text IPC `remote dbg <args>`: what the DevTools windows
// read and do, through the same cache and the same calls, for scripts and
// tests (decision D-F). Not for the render thread: it waits for the core.
std::string debug_ipc(DebugTarget& target,
                      const std::vector<std::string>& args);

struct DebugTiming {
  int running_ms = 100;  // a refresh while the core runs (10 Hz)
  int live_ms = 20;      // with a "Live" window open (50 Hz)
  // A window's ranges count while they are this fresh: DevTools hidden,
  // nothing is fetched.
  int interest_ttl_ms = 500;
  // After a refresh that failed (not a lost connection), the next attempt.
  int retry_ms = 200;
  // A step whose EVT_STOPPED never came ends after its timeout plus this.
  int step_grace_ms = 3000;
};

class DebugTarget final : public dbg::IDebugTarget, public SessionService {
 public:
  explicit DebugTarget(Session& session, DebugTiming timing = {});
  ~DebugTarget() override = default;

  // How a refusal or a step's outcome reaches the user (a toast); called on
  // the render thread from poll_step_outcome(). May be empty.
  void set_notify(std::function<void(const std::string&)> notify);

  // -- IDebugTarget (render thread) --------------------------------------
  bool remote() const override { return true; }
  void begin_frame() override;
  bool has_state(const char*& why) const override;
  bool can_control(const char*& why) const override;
  t_z80regs& regs() override { return frame_regs_; }
  bool regs_editable() const override;
  const char* regs_locked_hint() const override;
  void commit_regs() override;
  void set_pc(word pc) override;
  bool tstates(std::uint64_t& out) const override;
  void want(const dbg::Interest& interest) override;
  byte read(dbg::View view, word addr) const override;
  bool known(dbg::View view, word addr, std::uint32_t len) const override;
  bool write(word addr, byte value) override;
  bool slot_in_rom(int slot) const override;
  byte ram_config() const override;
  byte rom_config() const override;
  byte ram_bank() const override;
  DisassembledLine disassemble(dword addr, DisassembledCode& code,
                               std::vector<dword>& entry_points) override;
  bool stopped() const override;
  bool step_running() const override;
  void poll_step_outcome() override;
  // The steps may be asked for from any thread (the text IPC does).
  void step_in() override;
  void step_over() override;
  void step_out() override;
  void run_to(word addr) override;
  void run_pause_toggle() override;
  void run() override;
  void pause() override;

  // -- SessionService (session thread, reader thread) --------------------
  void on_connected(kcpc::Client& client) override;
  void on_disconnected() override;
  void on_event(const kcpc::ClientEvent& event) override;
  int service(kcpc::Client& client) override;

  // -- any thread but the render thread's draw ---------------------------
  // The newest refresh.
  std::shared_ptr<const DebugSnapshot> snapshot() const;
  // Asks for a refresh that reads `interests` too and waits for it: true
  // with `out` the refresh, false on timeout or a lost connection.
  bool fetch(const std::vector<dbg::Interest>& interests, int timeout_ms,
             std::shared_ptr<const DebugSnapshot>& out);
  // A one-byte write of RAM where a Z80 write lands; returns its ticket.
  std::uint64_t submit_write(word addr, byte value);
  // Waits for a write or register edit to be answered: true when it was,
  // with `error` empty when the core took it.
  bool wait_action(std::uint64_t ticket, int timeout_ms, std::string& error);
  // Waits until no step is under way; `outcome` is how the last one ended
  // ("" for a step that just finished).
  bool wait_step_done(int timeout_ms, std::string& outcome);
  // Breakpoint, watchpoint and I/O breakpoint stops seen, all connections:
  // the frontend opens DevTools when this moves, as a local stop does.
  std::uint64_t breakpoint_stops() const {
    return breakpoint_stops_.load(std::memory_order_acquire);
  }
  // Refreshes made, all connections (tests).
  std::uint64_t refreshes() const {
    return refreshes_.load(std::memory_order_acquire);
  }

 private:
  using Clock = std::chrono::steady_clock;

  enum class ActionKind : std::uint8_t { kStep, kRegsSet, kMemWrite };
  struct Action {
    ActionKind kind = ActionKind::kStep;
    std::uint64_t ticket = 0;
    kcpc::StepRequest step;
    kcpc::RegsSetRequest regs;
    word addr = 0;
    byte value = 0;
  };
  struct Done {
    std::uint64_t ticket = 0;
    std::string error;
  };
  // An EVT_STOPPED the session thread may not have matched to its step yet.
  struct Stop {
    std::uint32_t cause_client = 0;
    std::uint32_t cause_request = 0;
    std::uint8_t reason = 0;
  };

  std::uint64_t submit(Action action);
  void start_step(kcpc::StepMode mode, word addr, const char* what);
  void run_action(kcpc::Client& client, const Action& action);
  // mutex_ held: the step in flight ended with `reason` (a StopReason, or 0
  // when it ended without a stop: refused, connection lost).
  void finish_step_locked(std::uint8_t reason, const std::string& refusal);
  // The interests that count now (mutex_ held).
  std::vector<dbg::Interest> interests_locked(Clock::time_point now) const;
  bool refresh(kcpc::Client& client, const std::vector<dbg::Interest>& ask,
               std::uint64_t answers);
  void publish_empty();

  Session& session_;
  DebugTiming timing_;
  std::function<void(const std::string&)> notify_;

  // The render thread's own.
  std::shared_ptr<const DebugSnapshot> frame_snap_;
  std::uint64_t frame_gen_ = 0;
  t_z80regs frame_regs_;
  Status frame_status_;
  std::vector<dbg::Interest> frame_interests_;
  std::vector<dbg::Interest> scratch_interests_;

  std::atomic<bool> step_running_{false};
  std::atomic<std::uint64_t> breakpoint_stops_{0};
  std::atomic<std::uint64_t> refreshes_{0};

  mutable std::mutex mutex_;  // everything below
  mutable std::condition_variable cv_;
  std::shared_ptr<const DebugSnapshot> published_;
  std::uint64_t generation_ = 0;
  std::vector<dbg::Interest> window_interests_;
  Clock::time_point window_time_{};
  std::vector<dbg::Interest> ipc_interests_;
  Clock::time_point ipc_time_{};
  bool stale_ = true;        // a stop, reset or edit since the last refresh
  bool wanted_ = false;      // a window shows a range the cache lacks
  std::uint64_t asked_ = 0;  // fetch() requests made
  Clock::time_point last_refresh_{};
  Clock::time_point retry_after_{};
  bool connected_ = false;
  std::uint32_t client_id_ = 0;
  std::deque<Action> actions_;
  std::uint64_t tickets_ = 0;
  std::deque<Done> done_;
  // The step in flight: what it is called, its request once the core
  // answered (0 before), whether it was sent, when it is given up on, and
  // the stops seen since it was sent.
  const char* step_what_ = "Step";
  std::uint32_t step_request_ = 0;
  bool step_sent_ = false;
  Clock::time_point step_deadline_{};
  std::vector<Stop> stops_since_send_;
  std::string step_outcome_;
  std::deque<std::string> notes_;  // for the user, next poll_step_outcome()
};

}  // namespace remote
