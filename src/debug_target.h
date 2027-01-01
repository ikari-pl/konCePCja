#pragma once

// IDebugTarget: what the core DevTools windows (Registers, Disassembly,
// Memory Hex, Stack) and the step controls read and change (beads-3sp.6,
// phase 5 of beads-cv2), and the Breakpoints and Symbols windows
// (beads-3sp.7).
//
// Two implementations:
//   - the local target (debug_target_local.cpp) is the machine in this
//     process. In the threaded GUI the core windows share one snapshot
//     taken at a frame boundary or while the machine is stopped.
//   - the remote target (debug_target_remote.h) is a core reached over KCPC
//     by `koncepcja --connect`. Its windows draw from a cache the session
//     thread refreshes; a window never waits on the socket.
//
// Threads: every method is for the render thread (the thread that draws
// DevTools), unless it says otherwise.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "types.h"
#include "z80_disassembly.h"
#include "z80_view.h"

struct AudioScope;
struct HostTapeScope;

namespace dbg {

// The two ways the windows look at an address: what the Z80 would read now
// (ROMs where they are paged in), or the RAM behind it (where a Z80 write
// lands). KCPC spaces CPU and CPU_RAM.
enum class View : std::uint8_t { kCpu = 0, kCpuRam = 1 };
inline constexpr int kViewCount = 2;

// What a range a window shows is relative to. The remote cache resolves a
// PC- or SP-anchored range against the registers it fetched with it, so a
// window following PC sees the bytes at the PC of the same refresh.
enum class Anchor : std::uint8_t { kAbsolute, kPc, kSp };

// One of the three breakpoint lists (KCPC BP_* `kind` 0, 1, 2).
enum class BpList : std::uint8_t { kExec = 0, kWatch = 1, kIo = 2 };

// An edit a window sent (beads-3sp.7): 0 when it is done already (the local
// machine), else a ticket edit_outcome() follows until the machine answered.
using EditTicket = std::uint64_t;
enum class EditOutcome : std::uint8_t { kPending, kDone, kRefused };

// Whether `path` has a ".." component: the Symbols window's Load and Save,
// and the frontend's text IPC (`remote dbg sym load|save`), refuse it before
// anything else touches the path.
inline bool path_has_traversal(const std::string& path) {
  for (const auto& part : std::filesystem::path(path)) {
    if (part == "..") return true;
  }
  return false;
}

// A range a window shows this frame (visible rows only).
struct Interest {
  View view = View::kCpu;
  Anchor anchor = Anchor::kAbsolute;
  int offset = 0;         // the address, or the distance from PC / SP
  std::uint32_t len = 0;  // bytes; wraps at 64 KiB
  bool live = false;      // the window's "Live" toggle: refresh at 50 Hz
  // Derived from the content shown (the Stack's return-address context):
  // while the core runs it moves with every refresh, so lacking it never
  // starts a refresh early, it waits for the next one due.
  bool derived = false;
};

class IDebugTarget {
 public:
  IDebugTarget() = default;
  virtual ~IDebugTarget() = default;
  IDebugTarget(const IDebugTarget&) = delete;
  IDebugTarget& operator=(const IDebugTarget&) = delete;
  IDebugTarget(IDebugTarget&&) = delete;
  IDebugTarget& operator=(IDebugTarget&&) = delete;

  // -- capabilities: what the windows offer against this target ---------
  // The machine is in this process: every DevTools window can draw (the
  // ones beyond the core four read state the wire does not carry yet).
  virtual bool has_local_state() const = 0;
  // A connected core may predate SCOPE_READ.
  virtual bool scopes_unsupported() const { return false; }
  // Remote snapshots, requested only while a scope is on screen.
  virtual std::shared_ptr<const AudioScope> audio_scope() { return {}; }
  virtual std::shared_ptr<const HostTapeScope> tape_scope() { return {}; }
  // The instruction trace recorder (Registers ▸ Trace, Save).
  virtual bool has_trace() const = 0;
  // A cache refreshed on a schedule: the windows show a "Live" toggle.
  virtual bool has_live_refresh() const = 0;
  // Breakpoints can be added and removed (the Disassembly gutter); a remote
  // target also needs can_control().
  virtual bool can_edit_breakpoints() const = 0;
  // read() may not have a byte yet (known() can be false): the windows
  // show "--" / "..." instead of a value.
  virtual bool may_lack_bytes() const = 0;
  // Why what the windows show is out of date (a refresh failed), or null.
  virtual const char* stale_reason() const { return nullptr; }

  // Once per frame, before the windows draw: the remote target takes the
  // newest refresh and hands the cache what the windows showed last frame.
  virtual void begin_frame() {}
  // Whether there is a machine state to draw; when not, `why` says why
  // (not connected, nothing fetched yet).
  virtual bool has_state(const char*& why) const = 0;
  // Whether this frontend may step and edit; when not, `why` says why
  // (another client controls the core).
  virtual bool can_control(const char*& why) const = 0;

  // -- registers --------------------------------------------------------
  // The register file the windows show and edit in place. Local: a copy in the
  // threaded GUI, the z80 view itself without a frame runner.
  virtual t_z80regs& regs() = 0;
  // Whether the register fields take edits (local: the machine is paused).
  virtual bool regs_editable() const = 0;
  // The grey line the Registers window shows while they do not.
  virtual const char* regs_locked_hint() const = 0;
  // The window changed regs(): send the change to the machine.
  virtual void commit_regs() = 0;
  virtual void set_pc(word pc) = 0;
  // The T-state counter, when the target has one.
  virtual bool tstates(std::uint64_t& out) const = 0;

  // -- memory -----------------------------------------------------------
  // A range a window shows this frame. Local: nothing to do.
  virtual void want(const Interest& interest) { (void)interest; }
  virtual byte read(View view, word addr) const = 0;
  // Whether read() has the real byte for all of [addr, addr + len)
  // (remote: fetched). Local: always.
  virtual bool known(View view, word addr, std::uint32_t len) const {
    (void)view, (void)addr, (void)len;
    return true;
  }
  // Writes one byte of RAM where a Z80 write to `addr` lands. False when
  // it was not done (or, remote, not sent).
  virtual bool write(word addr, byte value) = 0;
  // Whether a ROM is paged over 16 KiB slot `slot` (0-3).
  virtual bool slot_in_rom(int slot) const = 0;
  // The Gate Array's RAM banking register and its banking field, and its
  // mode register (bit 2: lower ROM off, bit 3: upper ROM off).
  virtual byte ram_config() const = 0;
  virtual byte rom_config() const = 0;
  virtual byte ram_bank() const = 0;
  // One instruction at `addr`, as disassemble_one() does it.
  virtual DisassembledLine disassemble(dword addr, DisassembledCode& code,
                                       std::vector<dword>& entry_points) = 0;

  // -- breakpoints (beads-3sp.7) ----------------------------------------
  // The execution breakpoints, watchpoints and I/O breakpoints the
  // Breakpoints window lists, the Disassembly gutter marks and the Memory
  // Hex tints. An edit needs can_control(); a remote target sends it to the
  // core, and a refusal reaches the user as a note (poll_step_outcome()).
  //
  // Names. The local lists keep every entry added, several at one address
  // included, and delete a watchpoint or I/O breakpoint by its row. A
  // remote core (KCPC BP_*) names an entry by kind and address (an I/O one
  // by port and mask): an add replaces every entry of that name, and a
  // delete removes every entry of that name. So the remote target's note
  // says what an add replaced (its copy is current and shows one), that it
  // may have replaced one (the copy is not current), or nothing; and a
  // delete of a row says when it removed more than that row.
  //
  // Moves when the lists change; the windows re-copy them only then.
  virtual std::uint64_t breakpoint_generation() const = 0;
  virtual void breakpoint_snapshots(
      std::vector<BreakpointSnapshot>& bps,
      std::vector<WatchpointSnapshot>& wps,
      std::vector<IOBreakpointSnapshot>& iobps) = 0;
  virtual void add_breakpoint(word addr) = 0;
  virtual void del_breakpoint(word addr) = 0;
  // A breakpoint with a condition (the text IPC's expression syntax; empty:
  // always) and a pass count (0: every hit). False, with `error` (the
  // message for the user), when it is refused before it is sent (local: the
  // condition does not parse). Else `ticket` follows it (edit_outcome()).
  virtual bool add_breakpoint_cond(word addr, const std::string& condition,
                                   int pass, std::string& error,
                                   EditTicket& ticket) = 0;
  // As add_breakpoint_cond(), without a condition.
  virtual bool add_watchpoint(word addr, word len, WatchpointType type,
                              std::string& error, EditTicket& ticket) = 0;
  // `index` is the entry's place in breakpoint_snapshots()' list, `entry`
  // the entry itself (a remote core names an entry by kind and address).
  virtual void del_watchpoint(int index, const WatchpointSnapshot& entry) = 0;
  virtual bool add_io_breakpoint(word port, word mask, IOBreakpointDir dir,
                                 std::string& error, EditTicket& ticket) = 0;
  virtual void del_io_breakpoint(int index,
                                 const IOBreakpointSnapshot& entry) = 0;
  virtual void clear_breakpoints(BpList list) = 0;
  // Why the lists shown are not (or no longer) the machine's: not read yet,
  // the last read failed (and why), not connected. Null when they are.
  virtual const char* breakpoints_status() const { return nullptr; }
  // How an edit with this ticket ended: kPending until the machine answered,
  // then kDone or kRefused, once (the outcome is let go of when read). Only
  // for tickets the add methods above hand out. Local: always done.
  virtual EditOutcome edit_outcome(EditTicket ticket) const {
    (void)ticket;
    return EditOutcome::kDone;
  }

  // -- symbols (beads-3sp.7) --------------------------------------------
  // The symbol table the Symbols window lists and the Disassembly, Stack
  // and Breakpoints windows label addresses with. Edits as above.
  //
  // Moves when the table changes.
  virtual std::uint64_t symbol_generation() const = 0;
  // The name at `addr`, or "".
  virtual std::string symbol_at(word addr) const = 0;
  // The address `name` stands for: false when there is none.
  virtual bool symbol_address(const std::string& name, word& addr) const = 0;
  // Every symbol whose name contains `filter`, in address order.
  virtual std::vector<std::pair<word, std::string>> symbols(
      const std::string& filter) const = 0;
  virtual EditTicket add_symbol(word addr, const std::string& name) = 0;
  virtual void del_symbol(const std::string& name) = 0;
  // Adds the symbols of a .sym file (a remote core reads the file: a path
  // on this machine, which is the core's, loopback only). `result` is what to
  // tell the user, empty when the target reports it itself (remote: a note
  // once the core answered). False when nothing was loaded, or sent.
  virtual bool load_symbols(const std::string& path, std::string& result) = 0;
  // Writes the table to a .sym file on this machine: false when it could
  // not be written.
  virtual bool save_symbols(const std::string& path) = 0;
  // As breakpoints_status(), for the symbol table.
  virtual const char* symbols_status() const { return nullptr; }

  // -- run control ------------------------------------------------------
  // The announced run state: stopped (paused, at a breakpoint, stepped).
  virtual bool stopped() const = 0;
  // A step (over, out, to) is under way: the step group stays disabled.
  virtual bool step_running() const = 0;
  // Reports how the last step ended, once (a toast).
  virtual void poll_step_outcome() = 0;
  virtual void step_in() = 0;
  virtual void step_over() = 0;
  virtual void step_out() = 0;
  virtual void run_to(word addr) = 0;
  virtual void run_pause_toggle() = 0;
  virtual void run() = 0;
  virtual void pause() = 0;
};

// The machine in this process (modern UI builds).
IDebugTarget& local_debug_target();
// Select the snapshot-backed target before starting the GUI frame runner.
// The runner then publishes at frame boundaries, only on demand.
IDebugTarget& threaded_debug_target();
void use_threaded_debug_target();
void publish_local_debug_frame();

// Runs change() with the local machine held still and alone (beads-mtfy):
// the way every DevTools window changes it. False, with a toast, when that
// could not be had and change() was not called.
bool change_local_machine_alone(const std::function<void()>& change);

}  // namespace dbg
