#pragma once

// The remote IDebugTarget: a core reached over KCPC by `koncepcja --connect`
// (beads-3sp.6, phase 5 of beads-cv2).
//
// The windows draw from a cache. The session thread (remote::Session, which
// owns the one connection) refreshes it as a SessionService. A refresh sends
// its requests together and does not wait for them: REGS_GET, MEM_INFO and
// one MEM_READ per merged absolute range the open windows show go out at
// once; when the registers are back, one MEM_READ per merged range anchored
// to PC or SP (resolved against those registers). The core's gate answers a
// batch at one frame boundary, so a refresh costs about two frame periods,
// and the session thread keeps presenting frames meanwhile. One refresh is
// bounded by DebugTiming::refresh_budget_ms in all. The render thread never
// waits on the socket: begin_frame() takes the newest refresh by pointer.
//
// When the cache is refreshed (decision D-A on beads-cv2):
//   - after every stop (EVT_STOPPED), reset, change of control and edit, and
//     when a window shows a range the cache does not have (it scrolled, it
//     opened);
//   - every 100 ms while the core runs and a window is open;
//   - every second while the core is paused and a window is open, so a
//     change by another client or the core's own text IPC (which raise no
//     event) shows;
//   - every 20 ms, running or paused, while a window with its "Live" toggle
//     on is open.
// Nothing is fetched while no window shows anything. A refresh that fails
// is retried with backoff; the windows show STALE with the reason meanwhile.
//
// Edits and steps are requests the session thread sends (REGS_SET,
// MEM_WRITE, STEP); the cache is refetched once the core answered, or, for a
// step, once its EVT_STOPPED arrived. A frontend that does not hold control
// has them disabled, with the reason.
//
// The slot ROM flags come from MEM_INFO's mode register: the lower ROM over
// slot 0, the upper over slot 3. A 6128+ cartridge mapping that puts a ROM
// elsewhere is not on the wire, so it is not tinted.
//
// The breakpoint lists and the symbol table (beads-3sp.7) are copies of the
// core's, read with BP_LIST and SYM_LIST on the session thread, sent without
// waiting like a refresh. A copy is read again after EVT_BREAKPOINTS_CHANGED
// or EVT_SYMBOLS_CHANGED (the session subscribes to the DEBUG class), after
// this frontend's own edit, after a reconnect, and the breakpoints after
// every EVT_STOPPED (the hit counts move without an event): only while a
// window shows them (the Breakpoints and Symbols windows, the Disassembly's
// markers and labels, the Memory Hex's watchpoint tint, the Stack's labels),
// never on a timer. Edits are BP_ADD, BP_DEL, BP_CLEAR, SYM_ADD, SYM_DEL and
// SYM_LOAD requests, controller only; a refusal is a note for the user.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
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
  // Stores [addr, addr + data.size()) of `view` as read.
  void store(dbg::View view, std::uint32_t addr,
             const std::vector<std::uint8_t>& data);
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

// A copy of the core's breakpoint lists, as the windows show them.
struct DebugLists {
  // Moves with every copy this frontend makes (DevToolsUI re-copies when it
  // does): not the core's generation, which a reconnect can repeat.
  std::uint64_t generation = 0;
  std::uint64_t core_generation = 0;   // BP_LIST's
  bool known = false;                  // read from a core
  std::vector<kcpc::BpEntry> entries;  // as the core listed them
  std::vector<BreakpointSnapshot> bps;
  std::vector<WatchpointSnapshot> wps;
  std::vector<IOBreakpointSnapshot> iobps;
};
// The windows' lists from BP_LIST's entries (an entry of an unknown kind is
// left out).
void debug_lists_from(const std::vector<kcpc::BpEntry>& entries,
                      DebugLists& out);

// How many entries of `lists` the core names as `entry` (kind and address;
// an I/O entry by port and mask too): what a BP_ADD of it replaces and a
// BP_DEL of it removes.
int debug_bp_same_name(const DebugLists& lists, const kcpc::BpEntry& entry);

// A copy of the core's symbol table.
struct DebugSymbols {
  std::uint64_t generation = 0;  // as DebugLists::generation
  std::uint64_t core_generation = 0;
  bool known = false;
  std::map<word, std::string> by_addr;
  std::map<std::string, word> by_name;
};

// Writes `symbols` to a .sym file; false when it could not be written.
bool debug_save_symbols(const DebugSymbols& symbols, const std::string& path);

// The register-set request an edit of `base` into `edited` makes: the mask
// of every field that differs (the Registers window's commit).
kcpc::RegsSetRequest debug_regs_edit(const t_z80regs& edited,
                                     const kcpc::Regs& base);
// The register file of the windows from the wire's block.
void debug_copy_regs(const kcpc::Regs& from, t_z80regs& to);

class DebugTarget;
// The frontend's text IPC `remote dbg <args>` (debug_target_ipc.cpp): what
// the DevTools windows read and do, through the same cache and the same
// calls, for scripts and tests (decision D-F). Not for the render thread:
// it waits for the core.
std::string debug_ipc(DebugTarget& target,
                      const std::vector<std::string>& args);

struct DebugTiming {
  int running_ms = 100;  // a refresh while the core runs (10 Hz)
  int paused_ms = 1000;  // while it is paused (another client may write)
  int live_ms = 20;      // with a "Live" window open (50 Hz), either way
  // A window's ranges count while they are this fresh: DevTools hidden,
  // nothing is fetched.
  int interest_ttl_ms = 500;
  // After a refresh that failed (not a lost connection), the next attempt;
  // doubled per failure in a row, up to retry_max_ms.
  int retry_ms = 200;
  int retry_max_ms = 2000;
  // One refresh, all its requests, at most this long.
  int refresh_budget_ms = 2000;
  // The timeout a step over, out or to is sent with (0: the core's 5 s),
  // and how long after it a step whose EVT_STOPPED never came is given up.
  std::uint32_t step_timeout_ms = 0;
  int step_grace_ms = 3000;
  // MEM_READs per view and refresh phase: paused, and while the core runs
  // (each read is answered at a frame boundary; fewer, larger reads cost the
  // runner less).
  std::size_t max_ranges_paused = 8;
  std::size_t max_ranges_running = 2;
  // While the core runs, MEM_INFO (the banking, for the ROM tint) is read
  // every this many refreshes, not every one: the core's server answers one
  // read of a connection per frame boundary, so each request a refresh
  // leaves out is a frame period saved.
  int info_every_running = 5;
};

// The state line of `remote dbg state`.
struct DebugState {
  std::uint64_t generation = 0;
  bool have_regs = false;
  bool step_running = false;
  std::uint64_t refreshes = 0;
  std::uint64_t breakpoint_stops = 0;
  int failures = 0;
  std::string last_error;
  std::int64_t age_ms = -1;      // since the last refresh landed; -1: none
  std::int64_t refresh_ms = -1;  // how long the last refresh took
  int refresh_requests = 0;      // and how many requests it sent
  bool control = false;          // this frontend holds control
  std::string why;               // why it does not, when it does not
  // The copies of the core's lists (beads-3sp.7): BP_LIST and SYM_LIST
  // replies that landed, and the core generation of the newest copy.
  std::uint64_t list_reads = 0;
  std::uint64_t bp_generation = 0;
  std::uint64_t sym_generation = 0;
  // Each copy: ok, offline (not connected), unread (not read yet) or
  // failed (the last read failed: list_error says why).
  std::string bp_list = "unread";
  std::string sym_list = "unread";
  std::string list_error;
};

class DebugTarget final : public dbg::IDebugTarget, public SessionService {
 public:
  explicit DebugTarget(Session& session, DebugTiming timing = {});
  ~DebugTarget() override = default;

  // How a refusal or a step's outcome reaches the user (a toast); called on
  // the render thread from poll_step_outcome(). May be empty.
  void set_notify(std::function<void(const std::string&)> notify);

  // -- IDebugTarget (render thread) --------------------------------------
  bool has_local_state() const override { return false; }
  bool has_trace() const override { return false; }
  bool has_live_refresh() const override { return true; }
  bool can_edit_breakpoints() const override { return true; }
  bool may_lack_bytes() const override { return true; }
  const char* stale_reason() const override;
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
  std::uint64_t breakpoint_generation() const override;
  void breakpoint_snapshots(std::vector<BreakpointSnapshot>& bps,
                            std::vector<WatchpointSnapshot>& wps,
                            std::vector<IOBreakpointSnapshot>& iobps) override;
  void add_breakpoint(word addr) override;
  void del_breakpoint(word addr) override;
  // The core parses the condition, and says so if it cannot. False here
  // when submit_bp_add_checked() refuses it (an entry of that name, or the
  // list not read yet).
  bool add_breakpoint_cond(word addr, const std::string& condition, int pass,
                           std::string& error,
                           dbg::EditTicket& ticket) override;
  bool add_watchpoint(word addr, word len, WatchpointType type,
                      std::string& error, dbg::EditTicket& ticket) override;
  void del_watchpoint(int index, const WatchpointSnapshot& entry) override;
  bool add_io_breakpoint(word port, word mask, IOBreakpointDir dir,
                         std::string& error, dbg::EditTicket& ticket) override;
  void del_io_breakpoint(int index, const IOBreakpointSnapshot& entry) override;
  void clear_breakpoints(dbg::BpList list) override;
  const char* breakpoints_status() const override;
  dbg::EditOutcome edit_outcome(dbg::EditTicket ticket) const override;
  std::uint64_t symbol_generation() const override;
  std::string symbol_at(word addr) const override;
  bool symbol_address(const std::string& name, word& addr) const override;
  std::vector<std::pair<word, std::string>> symbols(
      const std::string& filter) const override;
  dbg::EditTicket add_symbol(word addr, const std::string& name) override;
  void del_symbol(const std::string& name) override;
  // SYM_LOAD of the path made absolute here: the core's working directory
  // is not this process's.
  void load_symbols(const std::string& path) override;
  // Writes the copy of the core's table this frontend shows.
  bool save_symbols(const std::string& path) override;
  const char* symbols_status() const override;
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
  // The ranges the windows showed last frame.
  std::vector<dbg::Interest> window_interests() const;
  DebugState state() const;
  // Asks for a refresh that reads `interests` too and waits for it: true
  // with `out` the refresh, false on timeout (the request is then dropped)
  // or a lost connection.
  bool fetch(const std::vector<dbg::Interest>& interests, int timeout_ms,
             std::shared_ptr<const DebugSnapshot>& out);
  // A one-byte write of RAM where a Z80 write lands (what write() sends);
  // returns its ticket.
  std::uint64_t submit_write(word addr, byte value);
  // A register edit (what commit_regs() and set_pc() send).
  std::uint64_t submit_regs(const kcpc::RegsSetRequest& request);
  // The breakpoint and symbol edits the windows send (beads-3sp.7); each
  // returns its ticket for wait_action().
  std::uint64_t submit_bp_add(const kcpc::BpEntry& entry);
  // An add as the windows send it, decided and queued under one lock. 0,
  // with `error`, when the copy has not been read yet. Else whether that
  // name is there is the copy with this frontend's own known edits replayed
  // over it in order (answered ones a read has not covered yet, then queued
  // ones): not there, the add goes without a note; there, and somebody
  // else changed the list since (or its reads fail), it goes with a note
  // that it may have replaced the entry; there otherwise, it is refused
  // (kReplaceOnAdd false: delete it first). `watched`: a form follows the
  // ticket with edit_outcome(), which keeps its outcome until read.
  // `may_have_replaced`: the note's case, for the text IPC's reply.
  std::uint64_t submit_bp_add_checked(const kcpc::BpEntry& entry,
                                      std::string& error, bool watched = false,
                                      bool* may_have_replaced = nullptr);
  // With `lists`, a delete that removes more than one entry says so.
  std::uint64_t submit_bp_del(const kcpc::BpDelRequest& request,
                              const DebugLists* lists = nullptr);
  std::uint64_t submit_bp_clear(std::uint8_t kind);
  std::uint64_t submit_sym_add(word addr, const std::string& name);
  std::uint64_t submit_sym_del(const std::string& name);
  std::uint64_t submit_sym_load(const std::string& path);
  // The newest copies of the core's lists.
  std::shared_ptr<const DebugLists> breakpoint_list() const;
  std::shared_ptr<const DebugSymbols> symbol_table() const;
  // Reads the list again and waits for it: true with `out` the copy, false
  // (with `out` the copy there is, maybe stale) when that read failed, on
  // timeout or a lost connection.
  bool fetch_breakpoints(int timeout_ms,
                         std::shared_ptr<const DebugLists>& out);
  bool fetch_symbols(int timeout_ms, std::shared_ptr<const DebugSymbols>& out);
  // Why the last read of a list failed (empty once one worked).
  std::string list_error(bool symbols) const;
  // Waits for a write or register edit to be answered: true when it was,
  // with `error` empty when the core took it.
  bool wait_action(std::uint64_t ticket, int timeout_ms, std::string& error);
  // Waits until no step is under way; `outcome` is how the last one ended
  // ("" for a step that just finished).
  bool wait_step_done(int timeout_ms, std::string& outcome);
  // How long a step may take before it is given up (its timeout, the grace
  // after it), and a margin: what a caller waiting for one should allow.
  int step_wait_ms() const;
  // Breakpoint, watchpoint and I/O breakpoint stops seen, all connections:
  // the frontend opens DevTools when this moves, as a local stop does.
  std::uint64_t breakpoint_stops() const {
    return breakpoint_stops_.load(std::memory_order_acquire);
  }
  // Treat every window as having its "Live" box ticked (`remote dbg live`,
  // for scripts that measure the 50 Hz path). Any thread.
  void set_force_live(bool on) {
    force_live_.store(on, std::memory_order_release);
  }
  // No refresh in flight and no edit or step waiting to be sent (tests).
  bool idle() const;
  // Refreshes made, all connections (tests).
  std::uint64_t refreshes() const {
    return refreshes_.load(std::memory_order_acquire);
  }

 private:
  using Clock = std::chrono::steady_clock;

  enum class ActionKind : std::uint8_t {
    kStep,
    kRegsSet,
    kMemWrite,
    kBpAdd,
    kBpDel,
    kBpClear,
    kSymAdd,
    kSymDel,
    kSymLoad,
  };
  struct Action {
    ActionKind kind = ActionKind::kStep;
    std::uint64_t ticket = 0;
    kcpc::StepRequest step;
    kcpc::RegsSetRequest regs;
    word addr = 0;
    byte value = 0;  // MEM_WRITE's byte; BP_CLEAR's kind
    kcpc::BpEntry bp;
    kcpc::BpDelRequest bp_del;
    std::string text;       // a symbol's name, a file's path
    std::string done_note;  // for the user once the core took it
    bool watched = false;   // a form waits for it (edit_outcome())
  };
  // One of the two lists copied from the core (beads-3sp.7).
  enum class ListKind : std::uint8_t { kBreakpoints = 0, kSymbols = 1 };
  static constexpr int kListKinds = 2;
  struct ListState {
    // Moves whenever the core's list may have changed; a copy answers the
    // value it was asked at. Starts ahead: nothing read yet.
    std::uint64_t dirty = 1;
    std::uint64_t answered = 0;
    bool in_flight = false;
    int waiters = 0;                // fetch_breakpoints() / fetch_symbols()
    Clock::time_point used;         // last drawn by a window
    Clock::time_point retry_after;  // after a read that failed
    int failures = 0;
    std::string error;  // why the last read failed; empty once one worked
    // The core generation the copy, or the read this frontend's own edit
    // asked for, covers: an event of no newer generation costs no read.
    std::uint64_t covered = 0;
    // The newest `dirty` a read failed for: a fetch asked at or before it
    // gives up then, not at its timeout.
    std::uint64_t failed_at = 0;
    // The `dirty` when events were lost (EVT_OVERRUN): until a read asked
    // at or after it lands, the copy may miss what is there.
    std::uint64_t foreign = 0;
    // Generations announced by change events that no read and no reply of
    // an own edit has covered: somebody else's changes, until a read of at
    // least that generation lands.
    std::vector<std::uint64_t> foreign_gens;
  };
  // An own breakpoint edit the core took, and the generation its reply
  // carried: known until a read of that generation lands.
  struct Applied {
    std::uint64_t generation = 0;
    Action action;
  };
  // The render thread's view of one list's state.
  struct ListView {
    int state = -1;  // ListViewState, -1: not looked at yet
    std::string error;
    std::string text;  // what *_status() returns; empty: null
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
  // A refresh in flight: its requests' replies land here (reader thread).
  struct Refresh {
    Clock::time_point started;
    std::shared_ptr<DebugSnapshot> snap;
    std::vector<dbg::Interest> anchored;
    std::uint64_t answers = 0;
    std::size_t max_ranges = 8;
    int outstanding = 0;
    int requests = 0;  // sent in all
    bool regs_done = false;
    bool anchored_sent = false;
    std::string error;  // a request failed: why
  };

  std::uint64_t submit(Action action);
  void start_step(kcpc::StepMode mode, word addr, const char* what);
  void run_action(kcpc::Client& client, const Action& action);
  // mutex_ held: whether `stop` ends the step whose request is `request`.
  bool ends_step_locked(const Stop& stop, std::uint32_t request) const;
  // mutex_ held: the step in flight ended with `reason` (a StopReason, or 0
  // when it ended without a stop: refused, connection lost).
  void finish_step_locked(std::uint8_t reason, const std::string& refusal);
  void note_locked(const std::string& note);
  // The interests that count now (mutex_ held).
  std::vector<dbg::Interest> interests_locked(Clock::time_point now) const;
  bool forced_locked() const;
  // Sends `ranges` for refresh `r`; false when a send failed at once.
  bool send_reads(kcpc::Client& client, const std::shared_ptr<Refresh>& r,
                  const std::vector<DebugRange>& ranges);
  void start_refresh(kcpc::Client& client,
                     const std::vector<dbg::Interest>& ask,
                     std::uint64_t answers, bool paused);
  // The refresh in flight, moved on; returns how long until it needs looking
  // at again.
  int advance_refresh(kcpc::Client& client);
  void refresh_failed_locked(const std::string& why, Clock::time_point now);
  void publish_empty();
  // mutex_ held: an edit answered (or refused before it was sent).
  void push_done_locked(std::uint64_t ticket, const std::string& error,
                        bool watched = false);
  // An add from a window, as submit_bp_add_checked() decides it: refused (0)
  // with the reason in `error`.
  dbg::EditTicket add_from_window(const kcpc::BpEntry& entry,
                                  std::string& error);
  // The same, the reason of a refusal a note for the user.
  void add_or_note(const kcpc::BpEntry& entry);
  // mutex_ held: the render thread's line for list `k` (begin_frame()).
  void view_list_locked(int k, bool connected, bool known, ListView& view);
  // mutex_ held: the list may have changed on the core.
  void list_dirty_locked(ListKind kind);
  // Sends BP_LIST / SYM_LIST for the lists due; returns how long until one
  // needs looking at again, -1 for nothing until an event or a wake.
  int service_lists(kcpc::Client& client);
  // The memory refresh's part of service().
  int service_refresh(kcpc::Client& client);
  // mutex_ held: the empty copies a lost connection leaves.
  void publish_empty_lists_locked();
  std::uint64_t submit_named(Action action, const char* what);
  // mutex_ held: what submit_named() does but the wake.
  std::uint64_t queue_locked(Action action, const char* what);
  // mutex_ held: the snapshot shown again under a new generation, so the
  // windows drop what an edit left in their fields.
  void republish_locked();

  Session& session_;
  DebugTiming timing_;
  std::function<void(const std::string&)> notify_;

  // The render thread's own.
  std::shared_ptr<const DebugSnapshot> frame_snap_;
  std::uint64_t frame_gen_ = 0;
  t_z80regs frame_regs_;
  Status frame_status_;
  std::string frame_error_;  // non-empty: the last refresh failed
  std::vector<dbg::Interest> frame_interests_;
  std::shared_ptr<const DebugLists> frame_bps_;
  std::shared_ptr<const DebugSymbols> frame_syms_;
  // Whether a window read the lists this frame (the accessors are const).
  mutable bool frame_bps_used_ = false;
  mutable bool frame_syms_used_ = false;
  ListView frame_list_views_[2];

  std::atomic<bool> step_running_{false};
  std::atomic<std::uint64_t> breakpoint_stops_{0};
  std::atomic<std::uint64_t> refreshes_{0};
  std::atomic<bool> force_live_{false};

  mutable std::mutex mutex_;  // everything below
  mutable std::condition_variable cv_;
  std::shared_ptr<const DebugSnapshot> published_;
  std::uint64_t generation_ = 0;
  std::vector<dbg::Interest> window_interests_;
  Clock::time_point window_time_;
  // The text IPC's fetches waiting, each with its own ranges, by request.
  std::map<std::uint64_t, std::vector<dbg::Interest>> ipc_asks_;
  bool stale_ = true;        // a stop, reset, control change or edit since
  bool wanted_ = false;      // a window shows a range the cache lacks
  std::uint64_t asked_ = 0;  // fetch() requests made
  std::shared_ptr<Refresh> refresh_;  // in flight, or null
  Clock::time_point last_refresh_;    // the last one started
  Clock::time_point landed_;          // the last one that landed
  bool have_landed_ = false;
  std::int64_t refresh_ms_ = -1;
  int since_info_ = 0;
  int refresh_requests_ = 0;  // running refreshes since MEM_INFO was last read
  Clock::time_point retry_after_;
  int failures_ = 0;
  std::string last_error_;
  bool connected_ = false;
  std::uint32_t client_id_ = 0;
  std::deque<Action> actions_;
  std::uint64_t tickets_ = 0;
  std::deque<Done> done_;
  // The step in flight: what it is called, its request once the core
  // answered (0 before), whether it was sent, when it is given up on, and
  // what arrived since it was sent.
  const char* step_what_ = "Step";
  std::uint32_t step_request_ = 0;
  bool step_sent_ = false;
  bool overrun_since_send_ = false;
  Clock::time_point step_deadline_;
  std::vector<Stop> stops_since_send_;
  std::string step_outcome_;
  std::deque<std::string> notes_;  // for the user, next poll_step_outcome()
  // The copies of the core's lists (beads-3sp.7).
  ListState lists_[kListKinds];
  std::shared_ptr<const DebugLists> published_bps_;
  std::shared_ptr<const DebugSymbols> published_syms_;
  std::uint64_t list_generation_ = 0;  // the copies' own counter
  std::uint64_t epoch_ = 0;            // moves with every (dis)connection
  std::uint64_t list_reads_ = 0;
  // Outcomes a form waits for, until edit_outcome() read them (never
  // dropped for other edits, as done_ entries are).
  mutable std::map<std::uint64_t, std::string> watched_;
  // Breakpoint edits queued or sent, not answered yet: while there are any,
  // the copy does not say what the core holds.
  std::vector<Action> bp_pending_;
  std::vector<Applied> bp_applied_;
};

}  // namespace remote
