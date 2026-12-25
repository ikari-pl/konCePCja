#include "koncepcja_ipc_server.h"

#include "autotype.h"
#include "connect_mode.h"
#include "errors.h"
#include "gfx_finder.h"
#include "host_state.h"
#include "hw/crtc.h"
#include "hw/gate_array.h"
#include "hw/memory.h"
#include "hw/psg.h"
#include "hw/tape.h"
#include "hw/z80.h"
#include "hw_views.h"
#include "log.h"
#include "search_engine.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"
#include "tape_line_in.h"
#include "trace_step_testable.h"
// `video.h` (defining video_plugin_list) is already included via the
// project-internal include block below.

#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

#include "amx_mouse.h"
#include "asic_debug.h"
#include "asm_source.h"
#include "avi_recorder.h"
#include "config_profile.h"
#include "cpc_key_tables.h"
#include "crtc_types.h"
#include "data_areas.h"
#include "debug_timers.h"
#include "disk_file_editor.h"
#include "disk_format.h"
#include "disk_sector_editor.h"
#include "drive_status.h"
#include "expr_parser.h"
#include "flux_save.h"
#include "gif_recorder.h"
#include "host_surface.h"
#include "http_guard.h"
#include "imgui_ui_testable.h"
#include "ipc_args_testable.h"
#include "ipc_config_save_testable.h"
#include "ipc_mru.h"
#include "iui_host.h"
#include "kcpc/kcpc_host.h"
#include "keyboard.h"
#include "koncepcja.h"
#include "m4board.h"
#include "m4board_http.h"
#include "main_thread_request.h"
#include "net_socket.h"
#include "phazer_type.h"
#include "plotter.h"
#include "plotter_view.h"
#include "pokes.h"
#include "serial_interface.h"
#include "session_recording.h"
#include "silicon_disc.h"
#include "slotshandler.h"
#include "symbiface.h"
#include "symfile.h"
#include "telnet_console.h"
#include "trace.h"
#include "updater.h"
#ifdef KONCPC_SDL
#include "video_host.h"
#endif
#include "video_plugin.h"
#include "wav_recorder.h"
#include "ym_recorder.h"
#include "z80_assembler.h"
#include "z80_disassembly.h"
#include "z80_view.h"
#include "zip_archive.h"

extern t_z80regs z80;
extern t_CPC CPC;
extern t_CRTC CRTC;
extern t_GateArray GateArray;
extern t_PSG PSG;
extern byte* pbRAM;
extern byte* pbROMlo;  // pbROM has internal linkage; pbROMlo == pbROM

extern t_drive driveA;
extern t_drive driveB;
extern t_FDC FDC;
extern byte* memmap_ROM[256];
extern byte* pbExpansionROM;
extern byte* pbROMhi;

// Key tables are in cpc_key_tables.h (shared with autotype.cpp)
// g_headless (declared in koncepcja.h) is true when running without a window
// (offscreen/dummy SDL or --headless); the 'gui' IPC command reports it.

extern byte bit_values[];

// Parse a number from an IPC argument string.
// Accepts CPC-style hex prefixes ($, &, #), C-style 0x, bare decimal,
// and bare hex as fallback (e.g. "C004" → 0xC004). The whole string must be the
// number: "$BB5Q" is a typing mistake, not $BB5.
// Throws std::invalid_argument with the original string on failure.
namespace {
template <typename T, T (*Conv)(const std::string&, size_t*, int)>
T parse_num_impl(const std::string& s) {
  if (s.empty()) throw std::invalid_argument("empty string");
  if (s[0] == '$' || s[0] == '&' || s[0] == '#') {
    try {
      size_t pos = 0;
      T v = Conv(s.substr(1), &pos, 16);
      if (pos == s.size() - 1) return v;
    } catch (const std::logic_error&) {
    }
    throw std::invalid_argument(s);
  }
  // Try base-0 auto-detect first (handles 0x, 0, decimal)
  try {
    size_t pos = 0;
    T v = Conv(s, &pos, 0);
    if (pos == s.size()) return v;
  } catch (const std::logic_error&) {
  }
  // Fallback: try as bare hex (e.g. "C004", "FF")
  try {
    size_t pos = 0;
    T v = Conv(s, &pos, 16);
    if (pos == s.size()) return v;
  } catch (const std::logic_error&) {
  }
  throw std::invalid_argument(s);
}
}  // namespace

namespace {
unsigned long parse_number(const std::string& s) {
  return parse_num_impl<unsigned long, std::stoul>(s);
}
}  // namespace

namespace {
int parse_int(const std::string& s) {
  return parse_num_impl<int, std::stoi>(s);
}
}  // namespace

// Helper to prevent path traversal via IPC.
namespace {
bool is_safe_path(const std::string& path_str) {
  if (path_str.empty()) return false;
  std::filesystem::path p;
  try {
    p = path_str;
  } catch (const std::system_error&) {
    return false;  // Windows only: the name is not UTF-8
  }
  // Normalize the path to collapse "." and ".." components.
  std::filesystem::path const normalized = p.lexically_normal();

  // Reject any path that contains a ".." component after normalization.
  for (const auto& comp : normalized) {
    if (comp == "..") {
      return false;
    }
  }

  return true;
}
}  // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): the KCPC binary server calls it
bool ipc_is_safe_path(const std::string& path) { return is_safe_path(path); }

// Build a compact debug context string for IPC response trailers.
// All fields are O(1) struct reads — safe for every response.
namespace {
std::string build_debug_context() {
  char buf[256];
  // ROM config: bit2=lower ROM disable, bit3=upper ROM disable
  bool const lo_rom = !(GateArray.ROM_config & 0x04);
  bool const hi_rom = !(GateArray.ROM_config & 0x08);
  std::string rom_str;
  if (lo_rom && hi_rom)
    rom_str = "LO," + std::to_string(GateArray.upper_ROM);
  else if (lo_rom)
    rom_str = "LO,--";
  else if (hi_rom)
    rom_str = "--," + std::to_string(GateArray.upper_ROM);
  else
    rom_str = "--,--";

  auto const bps = z80_breakpoints_snapshot();
  auto const wps = z80_watchpoints_snapshot();
  auto const ios = z80_io_breakpoints_snapshot();

  // Infer the runtime environment (CP/M vs BASIC) from the screen mode + RAM
  // bank, so a reader doesn't have to memorize the encoding — during the
  // plotter e2e a bare 'reg get PC' (which carries no context) was misread as
  // BASIC while still in CP/M (beads-7hqp). This is a heuristic, not a
  // guarantee (a BASIC program can MODE 2), so ambiguous combinations
  // report '?' rather than guess.
  const char* env = "?";
  const unsigned ram_bank = GateArray.RAM_config & 7;
  if (GateArray.scr_mode == 2 && ram_bank == 1)
    env = "CP/M";
  else if (GateArray.scr_mode == 1 && ram_bank == 0)
    env = "BASIC";

  int const n = snprintf(
      buf, sizeof(buf),
      "[PC=%04X "
      "SP=%04X|%s|mode=%u|rom:%s|ram:%u/%uK|env:%s|bp:%zu,wp:%zu,io:%zu",
      z80.PC.w.l, z80.SP.w.l, CPC.paused ? "paused" : "running",
      GateArray.scr_mode, rom_str.c_str(), GateArray.RAM_config & 7,
      static_cast<unsigned>(cpc_host_ram_bytes() / 1024), env, bps.size(),
      wps.size(), ios.size());

  // Clamp to buffer size in case of truncation; n<0 would indicate encoding
  // error
  size_t const len =
      (n < 0) ? 0 : std::min(static_cast<size_t>(n), sizeof(buf) - 1);
  std::string result(buf, len);
  if (z80.HALT) result += "|HALT";
  if (!z80.IFF1) result += "|DI";
  result += ']';
  return result;
}
}  // namespace

// Append debug context trailer to an OK response.
namespace {
std::string ok_with_context(const std::string& body = "") {
  if (body.empty()) return "OK " + build_debug_context() + "\n";
  return "OK " + body + " " + build_debug_context() + "\n";
}
}  // namespace

namespace {
bool ipc_server_stopping();  // defined with the server instance below
}  // namespace

// Upper bound on waiting for the Z80 thread to go idle before a step command
// touches machine state. Generous (a frame is 20ms); the point is that a stuck
// Z80 thread cannot hang the single-connection IPC server indefinitely.
namespace {
constexpr int kStepIdleWaitMs = 1000;
}  // namespace

// Body for a step command that stopped on a breakpoint/watchpoint rather than
// finishing. Without the WATCH/WP_* detail an agent knows WHERE it stopped
// (the context trailer carries PC) but not WHY -- and `wait bp` has reported
// exactly that detail for the same underlying event all along. The fields are
// still valid here: the bridge sets them on the hit and only clears them on a
// failed commit.
//
// An I/O breakpoint is not a watchpoint: it says IO=1, the port, the direction
// and, for an OUT, the byte written (an IN has no byte yet when the probe
// latches). Reported as WATCH=1 with the port as WP_ADDR, it named a
// watchpoint nobody set (beads-llnn).
namespace {
std::string stop_detail(bool watch) {
  if (!watch || z80.watchpoint_reached == 0) return "WATCH=0";
  char buf[96];
  if (z80.watchpoint_io == 1) {
    snprintf(buf, sizeof(buf), "WATCH=0 IO=1 PORT=%04X DIR=IN",
             z80.watchpoint_addr);
  } else if (z80.watchpoint_io == 2) {
    snprintf(buf, sizeof(buf), "WATCH=0 IO=1 PORT=%04X DIR=OUT VAL=%02X",
             z80.watchpoint_addr, z80.watchpoint_value);
  } else {
    snprintf(buf, sizeof(buf), "WATCH=1 WP_ADDR=%04X WP_VAL=%02X WP_OLD=%02X",
             z80.watchpoint_addr, z80.watchpoint_value, z80.watchpoint_old);
  }
  return {buf};
}

std::string breakpoint_hit_body() {
  return "breakpoint-hit " + stop_detail(true);
}
}  // namespace

// Append debug context trailer to an ERR response.
namespace {
std::string err_with_context(int code, const std::string& msg) {
  return "ERR " + std::to_string(code) + " " + msg + " " +
         build_debug_context() + "\n";
}
}  // namespace

// Why a copy of the machine's frame (kcpc_host_frame_copy()) was refused, as
// the `ERR 503` replies name it, or nullptr when it was taken.
namespace {
const char* frame_copy_refusal(kcpc::Status status) {
  switch (status) {
    case kcpc::Status::kOk:
      return nullptr;
    case kcpc::Status::kNotPresent:
      return "no-machine";
    case kcpc::Status::kShuttingDown:
      return "shutting-down";
    default:
      return "busy";
  }
}

// The CPU's registers and the chips below are taken off the running machine
// between two frames, or from the stopped one, never out of the middle of a
// frame. Each function returns why it could not, or nullptr. With
// no machine built (the first moments of a run, the unit tests) the host's
// own view is all there is.

const char* shown_registers(t_z80regs& cpu) {
  kcpc::Regs r;
  kcpc::Stamp stamp;
  kcpc::Status const got = kcpc_host_regs_get(stamp, r);
  cpu = {};
  if (got == kcpc::Status::kInternal) {
    cpu = z80;
    return nullptr;
  }
  if (const char* why = frame_copy_refusal(got)) return why;
  cpu.AF.w.l = r.af;
  cpu.BC.w.l = r.bc;
  cpu.DE.w.l = r.de;
  cpu.HL.w.l = r.hl;
  cpu.IX.w.l = r.ix;
  cpu.IY.w.l = r.iy;
  cpu.SP.w.l = r.sp;
  cpu.PC.w.l = r.pc;
  cpu.AFx.w.l = r.af_alt;
  cpu.BCx.w.l = r.bc_alt;
  cpu.DEx.w.l = r.de_alt;
  cpu.HLx.w.l = r.hl_alt;
  cpu.I = r.i;
  cpu.R = r.r;
  cpu.IM = r.im;
  cpu.HALT = r.halt;
  cpu.IFF1 = r.iff1;
  cpu.IFF2 = r.iff2;
  return nullptr;
}

struct ChipViews {
  t_CRTC crtc;
  t_GateArray ga;
  t_PSG psg;
};

const char* shown_chips(ChipViews& view) {
  CrtcRegs cr{};
  GateArrayRegs ga{};
  PsgRegs ps{};
  kcpc::Status const got =
      kcpc_host_read_machine(sizeof(cr) + sizeof(ga) + sizeof(ps),
                             [&](const subcycle::Machine& machine) {
                               crtc_peek(machine.crtc(), &cr);
                               ga_peek(machine.gate_array(), &ga);
                               psg_peek(machine.psg(), &ps);
                             });
  view = {};
  if (got == kcpc::Status::kInternal) {
    view.crtc = CRTC;
    view.ga = GateArray;
    view.psg = PSG;
    return nullptr;
  }
  if (const char* why = frame_copy_refusal(got)) return why;
  static_assert(sizeof(view.crtc.registers) == sizeof(cr.reg));
  std::memcpy(view.crtc.registers, cr.reg, sizeof(cr.reg));
  view.crtc.char_count = cr.hcc;
  view.crtc.line_count = cr.vcc;
  view.crtc.raster_count = cr.ra;
  view.crtc.hsw_count = cr.hsw;
  view.crtc.vsw_count = cr.vsw;
  view.crtc.addr = cr.ma;
  view.crtc.sl_count = static_cast<unsigned char>(cr.scanline);
  view.ga.scr_mode = ga.mode;
  view.ga.pen = ga.pen;
  static_assert(sizeof(view.ga.ink_values) == sizeof(ga.ink));
  std::memcpy(view.ga.ink_values, ga.ink, sizeof(ga.ink));
  view.ga.ROM_config = ga.rom_config;
  view.ga.RAM_config = ga.ram_config;
  view.ga.sl_count = ga.sl_count;
  view.ga.hs_count = ga.hs_count;
  static_assert(sizeof(view.psg.RegisterAY.Index) == sizeof(ps.reg));
  std::memcpy(view.psg.RegisterAY.Index, ps.reg, sizeof(ps.reg));
  view.psg.reg_select = ps.sel;
  return nullptr;
}

// Both drives empty when no machine is built: at startup the main thread is
// still filling the host's view. The names come from media_state(), whose lock
// also covers a load on the main thread.
const char* shown_drives(DriveViews& views) {
  views = {};
  kcpc::Status const got = kcpc_host_read_machine(
      sizeof(views),
      [&](const subcycle::Machine& /*machine*/) { views = drive_views(); });
  if (got != kcpc::Status::kInternal) {
    if (const char* why = frame_copy_refusal(got)) return why;
  }
  views[0].path = media_state(MediaSlot::DriveA).path;
  views[1].path = media_state(MediaSlot::DriveB).path;
  return nullptr;
}

}  // namespace

// A pause lease whose bounded wait timed out: the Z80 thread is stuck inside a
// frame, so the command must not touch machine state. Give the machine back
// in the run state the lease found it in and say why.
namespace {
std::string z80_not_idle(CpcPauseLease& lease) {
  lease.restore_run_state();
  return err_with_context(409, "z80-not-idle");
}
}  // namespace

// Every way out of a step-style command (`step`, `trace <n>`) leaves the
// machine stopped (a refused argument included), and as a stop somebody asked
// for: another holder that found the machine running must not run it again
// behind the debugger. The paths that run the machine themselves let go
// earlier; this then does nothing.
namespace {
struct StopOnExit {
  CpcPauseLease& lease;
  ~StopOnExit() { lease.release_stopped(); }
};

// A step that finished: announced as one even though a paused machine stays
// paused, so that a frontend watching the run state re-reads what the step
// moved.
void release_step_done(CpcPauseLease& lease) {
  CpcRunCause stepped;
  stepped.reason = CpcStopReason::StepDone;
  stepped.step = true;
  lease.release_stopped(stepped);
}

// A dump of the ASIC view, which the frame runner rewrites every frame: made
// while the machine is held, from the Device's state.
std::string asic_reply(const std::function<std::string()>& dump) {
  CpcPauseLease lease;
  if (!lease.idle()) return z80_not_idle(lease);
  subcycle_bridge_refresh_asic_view();
  std::string const text = dump();
  lease.restore_run_state();
  return "OK\n" + text + "\n";
}

// `step in N` and `step N` run on this thread, so like the step-trace below
// they are bounded by the clock and give up when the server is stopping. One
// `step over` may itself run for 5 s, so a run of them has longer.
constexpr auto kStepBudget = std::chrono::seconds(5);
constexpr auto kStepOverBudget = std::chrono::seconds(30);
constexpr int kStepClockStride = 256;

std::string steps_timed_out(int ran, int count) {
  return err_with_context(408, "timeout steps=" + std::to_string(ran) + " of " +
                                   std::to_string(count));
}

std::string step_instructions(CpcPauseLease& lease, int count) {
  if (count < 1) return "ERR 400 bad-count\n";
  auto const give_up = std::chrono::steady_clock::now() + kStepBudget;
  for (int i = 0; i < count; i++) {
    if (i > 0 && i % kStepClockStride == 0) {
      if (ipc_server_stopping()) return "ERR 503 shutting-down\n";
      if (std::chrono::steady_clock::now() > give_up) {
        release_step_done(lease);
        return steps_timed_out(i, count);
      }
    }
    z80_step_instruction();
  }
  release_step_done(lease);
  return ok_with_context();
}
}  // namespace

// trace <n> — the step-trace. Bounded twice: by count (kTraceMaxCount) and by
// wall clock (kTraceBudget), because the server handles one connection at a
// time with handle_command() inline and holds the pause lease throughout.
// Worst case is ~65536 lines of ~130 bytes (~8.5 MB) and kTraceBudget of
// stepping; on expiry the lines traced so far come back with truncated=1.
namespace {
constexpr int kTraceMaxCount = 65536;
// `trace on <size>`: the bound the configured default size has too.
constexpr int kTraceMaxEntries = 16777216;
constexpr auto kTraceBudget = std::chrono::seconds(5);
constexpr int kTraceClockStride = 256;

// One 16K slot's label, from the memory Device's own read decode.
std::string slot_label(MemSlotSource src) {
  switch (src.kind) {
    case MEM_SLOT_LOWER_ROM:
      return "ROMlo";
    case MEM_SLOT_UPPER_ROM:
      // The built-in upper ROM, or an expansion ROM by its number.
      return src.number == 0 ? "ROMup" : "ROM" + std::to_string(src.number);
    case MEM_SLOT_CART:
      return "CART" + std::to_string(src.number);
    case MEM_SLOT_ASIC:
      return "ASIC";
    default:
      return "RAM" + std::to_string(src.number);
  }
}

// Pause, execute `count` instructions one at a time, and dump one line per
// retired instruction: PC, raw bytes, disassembly, the post-step registers
// (SP annotated with its delta) and the 16K-slot bank map. An interrupt
// accepted mid-trace is its own line (<INT IMn> / <NMI>). Leaves the machine
// stopped, like step.
std::string trace_step(int count) {
  CpcPauseLease lease(CpcPauseLeaseMode::PauseOnly, kStepIdleWaitMs);
  if (!lease.wait()) return z80_not_idle(lease);
  StopOnExit const stop_on_exit{lease};
  const subcycle::Machine* const mach = subcycle_bridge_machine();
  if (mach == nullptr) return "ERR 503 no-machine\n";
  const Device* mem = mach->mem();
  const Device* cpu = mach->z80();
  // Copy raw per-instruction records under the lease, format the reply after
  // releasing it (the pause mutex must not be held while building a
  // potentially 65536-line response).
  std::vector<TraceRec> recs;
  recs.reserve(static_cast<size_t>(count));
  DisassembledCode dummy;
  std::vector<dword> called;
  bool truncated = false;
  auto const deadline = std::chrono::steady_clock::now() + kTraceBudget;
  for (int i = 0; i < count; i++) {
    if (i > 0 && (i % kTraceClockStride) == 0 &&
        std::chrono::steady_clock::now() > deadline) {
      truncated = true;
      break;
    }
    Z80Regs before{};
    z80_peek(cpu, &before);
    TraceRec r{};
    r.pc = before.pc;
    int const size = z80_instruction_length(r.pc);
    r.nbytes = static_cast<uint8_t>(size < 4 ? size : 4);
    for (int j = 0; j < r.nbytes; j++)
      r.bytes[j] = z80_read_mem(static_cast<word>(r.pc + j));
    called.clear();  // per-instruction, not cumulative across the trace
    r.mnemonic = disassemble_one(r.pc, dummy, called).instruction_;
    z80_step_instruction();
    Z80Regs after{};
    z80_peek(cpu, &after);
    if (const char* marker = trace_interrupt_marker(
            before, after,
            [mem](uint16_t addr) { return mem_peek_ram(mem, addr); })) {
      r.nbytes = 0;
      r.mnemonic = marker;
    }
    r.sp = after.sp;
    // Signed 16-bit delta: a PUSH at SP=0x0001 wraps to 0xFFFF and is still
    // (-2), not (+65534).
    r.sp_delta = static_cast<int16_t>(after.sp - before.sp);
    r.a = static_cast<uint8_t>(after.af >> 8);
    r.f = static_cast<uint8_t>(after.af & 0xFF);
    r.bc = after.bc;
    r.de = after.de;
    r.hl = after.hl;
    r.ix = after.ix;
    r.iy = after.iy;
    for (uint8_t slot = 0; slot < 4; slot++)
      std::snprintf(r.banks[slot], sizeof(r.banks[slot]), "%s",
                    slot_label(mem_slot_source(mem, slot)).c_str());
    recs.push_back(std::move(r));
  }
  release_step_done(lease);
  return format_trace(recs, truncated);
}
}  // namespace

// Mouse input staging.  IPC commands run on the server thread, but the mouse
// devices (AMX, Symbiface PS/2) keep non-atomic accumulators that the main
// thread reads.  So instead of poking them directly, IPC accumulates relative
// deltas + the current button mask here, and ipc_drain_input() (called once per
// frame on the main thread) flushes them through the same amx_mouse_update() /
// symbiface_mouse_update() entry points SDL uses.  Mirrors the deferral pattern
// used by g_m4_http.drain_pending() and g_repaint_pending.
namespace {
// Machine-rebuild staging. koncpc_rebuild_machine() tears down and reallocates
// the board (pbRAMbuffer/pbROM/pbGPBuffer) and the Bridge. Running that from
// the IPC server thread was unsafe twice over:
//   * in HEADLESS mode a pause-lease wait is a no-op -- g_z80_idle is
//     only toggled inside z80_thread_main(), which is spawned only when
//     !g_headless -- so the IPC thread could free memory the main thread was
//     still executing a frame out of;
//   * it is non-reentrant, and the pre-existing callers in imgui_ui.cpp run on
//     the render thread, so an agent's `config apply` could race a human
//     clicking Apply through the same free/realloc teardown.
// Both go away by doing the rebuild where every other caller already does it:
// the main thread, drained once per frame by ipc_drain_input(). The requesting
// connection blocks until the main loop reports the result, so `config apply`
// stays synchronous from the client's point of view. The result is
// koncpc_rebuild_machine()'s error code.
MainThreadRequest<int> g_rebuild_request;

// `config save` staging. The save swaps CPC.printer / CPC.scr_window for the
// captured intent, reads the MRU lists and asks SDL for the window geometry —
// all main-thread state a menu toggle or a file open changes under it. So,
// like `config apply`, the socket thread only asks; ipc_drain_config_save()
// runs the save on the main thread (no pause lease: nothing here touches the
// board). The result is whether the save succeeded.
MainThreadRequest<bool> g_config_save_request;

// The thread ipc_drain_input() runs on (the main thread), recorded by every
// drain. A request/wait command issued on that thread would wait on a drain
// only it can run, so there the work runs inline instead.
std::atomic<std::thread::id> g_ipc_drain_thread{};

// True while execute_event_command() runs an `event` command. That is the
// frame runner, mid-frame: the Z80 thread in the GUI build (the render loop
// waits for the frame it has not finished, so it never reaches the drain),
// the main thread itself under -H. A command that waits for
// ipc_drain_input() (`config save`, `config apply`, `profile load`) must
// refuse there instead of freezing the machine for its whole timeout, through
// refuse_event_command().
thread_local bool t_in_event_command = false;

constexpr const char* kNotFromEvent = "ERR 409 not-from-event\n";

// Whether a command waits for the machine to run frames, for the main loop to
// draw one or to drain a request, or steps the machine itself. The frame
// runner holds all of that up while it runs an event command, so such a
// command would stop the machine for its whole timeout, or for good.
bool waits_for_the_machine(const std::vector<std::string>& parts) {
  if (parts.empty()) return false;
  const std::string& cmd = parts[0];
  std::string const sub = parts.size() >= 2 ? parts[1] : "";
  if (cmd == "step" || cmd == "wait" || cmd == "repaint") return true;
  if (cmd == "input") return sub == "key" || sub == "chord";
  if (cmd == "frames") return sub == "dump";
  if (cmd == "screenshot") return sub == "window";
  if (cmd == "config") return sub == "save" || sub == "apply";
  if (cmd == "profile") return sub == "load";
  // `trace <n>` steps; `trace on` and the other words do not.
  if (cmd == "trace")
    return !sub.empty() && !std::isalpha(static_cast<unsigned char>(sub[0]));
  return false;
}

// The refusal of a command that may not run as an `event` command. Nobody
// reads an event command's reply, so it is logged here as well.
std::string refuse_event_command(const std::string& line) {
  std::string reply = kNotFromEvent;
  fprintf(stderr, "IPC event command '%s' refused: %s", line.c_str(),
          reply.c_str());
  return reply;
}

// Model staged by `config set model`, committed into CPC.model only by the
// rebuild itself. Writing CPC.model directly made "(apply required)" a lie:
// the running board reads that field, so a 6128 would fit the Plus ASIC on the
// next frame, `config get model` reported a machine that was not running, and
// a `snapshot save` taken in between recorded the wrong model. -1 = nothing
// staged.
std::atomic<int> g_pending_model{-1};
}  // namespace

namespace {
struct IpcMousePending {
  std::mutex mutex;  // guards the dx/dy/buttons group as one snapshot
  int32_t dx{0};
  int32_t dy{0};
  uint32_t buttons{0};  // SDL button mask (Left=1, Middle=2, Right=4)
  std::atomic<bool> dirty{false};  // fast-path: skip the lock when idle
  // Published by the main thread each frame so the IPC thread can gate the
  // "no mouse device" error without reading the peripherals' plain-bool enabled
  // flags cross-thread (those flags are written on the main thread).
  std::atomic<bool> device_active{false};
};
IpcMousePending g_ipc_mouse;
}  // namespace

// Light-gun input staging — the same deferral as the mouse above.  The IPC
// thread accumulates an absolute window-pixel aim and the trigger level here;
// ipc_drain_input() flushes them on the main thread through the same
// CPC.phazer_* entry points SDL uses (cpc_aim_light_gun()'s window→frame
// mapping, and the Trojan FIRE1 pulse).  CPC.phazer_x/y/pressed are plain
// (non-atomic) main-thread state, so the IPC thread never writes them directly.
namespace {
struct IpcGunPending {
  std::mutex mutex;  // guards the x/y/trigger group as one snapshot
  // std::optional over a -1 sentinel: negative window px (a left/top monitor in
  // a multi-monitor setup) is a valid aim and must not read as "untouched".
  std::optional<int32_t> x;  // staged window px (motion.x equivalent)
  std::optional<int32_t> y;
  // x/y are already frame pixels (CPC.phazer_x/y's own units: KCPC's GUN),
  // not window pixels to map through the video plugin.
  bool aim_in_frame = false;
  std::optional<int> trigger;  // 0 = released, 1 = pressed; nullopt = untouched
  std::atomic<bool> dirty{false};  // fast-path: skip the lock when idle
  // Published by the main thread each frame (phazer_emulation != None) so the
  // IPC thread can gate the "no gun" error without reading CPC.phazer_emulation
  // cross-thread.
  std::atomic<bool> device_active{false};
};
IpcGunPending g_ipc_gun;
}  // namespace

// Host keymap staging — the same deferral again. `config set kbd_layout` runs
// on the IPC thread, but CPC.kbd_layout and the live InputMapper are read by
// the main thread's key-event handler, so the switch is applied by
// ipc_drain_input() through koncpc_reload_host_keymap(), exactly as the
// Settings ▸ Input combo does it.
//
// The IPC thread never reads CPC.kbd_layout or CPC.resources_path either:
// they are std::strings the main thread reassigns (the combo, Settings ▸
// Cancel's whole-struct restore, the drain below), so `config get` answers
// from `live`/`resources_path`, a mirror the main thread publishes under the
// mutex every time it (re)loads the mapper.  Empty until the first load: the
// server starts before the config is read.
namespace {
struct IpcKeymapPending {
  std::mutex mutex;
  std::optional<std::string> name;  // staged layout file; nullopt = none
  std::string live;                 // the map in use, as last published
  std::string resources_path;       // where the *.map files live
};
IpcKeymapPending g_ipc_keymap;
}  // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): external API consumed by other
// translation units/tests; internal linkage would break the link
void ipc_publish_host_keymap(const std::string& layout,
                             const std::string& resources_path) {
  std::scoped_lock const lock(g_ipc_keymap.mutex);
  g_ipc_keymap.live = layout;
  g_ipc_keymap.resources_path = resources_path;
}

// Window state — the main window's live geometry, published by the drain
// every frame so `config get window|fullscreen` can answer without touching
// SDL or CPC.* from the IPC thread — and the fullscreen staging: a `config
// set fullscreen` is applied by the drain through ui_host().request_fullscreen,
// the same deferral the menu item and the Options checkbox use (a fullscreen
// transition tears down video and ImGui, so only the main loop may perform it,
// between frames).

namespace {
struct IpcWindowPending {
  enum class State : uint8_t { Absent, Starting, Ready };
  std::mutex mutex;
  std::condition_variable published;
  State state = State::Absent;
  std::optional<int> fullscreen;  // staged: 1 = go fullscreen, 0 = windowed
  int w = 0;
  int h = 0;
  unsigned int scale = 0;
  bool is_fullscreen = false;

  // Called with mutex held. Only the first publication can have waiters.
  void publish(bool present) {
    bool const starting = state == State::Starting;
    state = present ? State::Ready : State::Absent;
    if (starting) published.notify_all();
  }

  bool ready(std::unique_lock<std::mutex>& lock, bool may_wait = true) {
    // Never hold up the frame runner or a KCPC mutation under its lease.
    if (state == State::Starting && may_wait && !t_in_event_command) {
      published.wait_for(lock, std::chrono::seconds(3),
                         [this] { return state != State::Starting; });
    }
    return state == State::Ready;
  }
};
IpcWindowPending g_ipc_window;

bool is_window_key(const std::string& key) {
  return key == "window" || key == "fullscreen";
}
}  // namespace

namespace {
std::atomic<bool> g_commands_held{false};
std::atomic<std::chrono::milliseconds> g_commands_patience{kIpcStartPatience};
}  // namespace

void ipc_hold_commands(std::chrono::milliseconds patience) {
  g_commands_patience.store(patience, std::memory_order_relaxed);
  g_commands_held.store(true, std::memory_order_release);
}

void ipc_release_commands() {
  g_commands_held.store(false, std::memory_order_release);
}

void ipc_expect_window() {
  std::scoped_lock const lock(g_ipc_window.mutex);
  g_ipc_window.state = IpcWindowPending::State::Starting;
}

// NOLINTNEXTLINE(misc-use-internal-linkage): external API consumed by other
// translation units/tests; internal linkage would break the link
void ipc_publish_window_state() {
  std::optional<bool> const fullscreen = koncpc_main_window_is_fullscreen();
  std::scoped_lock const lock(g_ipc_window.mutex);
  if (fullscreen.has_value()) {
    koncpc_main_window_size(g_ipc_window.w, g_ipc_window.h);
    g_ipc_window.scale = CPC.scr_scale;
    g_ipc_window.is_fullscreen = *fullscreen;
  }
  g_ipc_window.publish(fullscreen.has_value());
}

namespace {
struct IpcConfigFile {
  std::mutex mutex;
  std::string path;
};
IpcConfigFile g_ipc_config_file;
}  // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): external API consumed by other
// translation units/tests; internal linkage would break the link
void ipc_publish_config_file(const std::string& path) {
  std::scoped_lock const lock(g_ipc_config_file.mutex);
  g_ipc_config_file.path = path;
}

namespace {
// One 50Hz frame of emulated time. `wait vbl` counts real frames, so this only
// sizes its default deadline: a machine held to real time needs this long per
// blank (an unpaced one needs less).
constexpr int kWaitVblMsPerBlank = 20;
constexpr int kWaitDefaultTimeoutMs = 5000;
// How often a frame-step wait looks at its stop conditions.
constexpr int kFrameStepPollMs = 10;

// Pause the machine and return once the stop has happened, not just been
// asked for (cpc_wait_announced_stopped(), beads-wrkg).
void pause_until_announced() {
  cpc_pause();
  cpc_wait_announced_stopped(ipc_server_stopping);
}
}  // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): external API consumed by other
// translation units/tests; internal linkage would break the link
std::chrono::milliseconds ipc_wait_vbl_default_timeout(int count) {
  // The shared 5000ms default expired before any count above 250 could
  // complete — 'ERR 408 timeout' for a wait that was merely long
  // (beads-mtak). The nominal length of the wait plus the usual slack.
  long long const blanks = count > 0 ? count : 0;
  return std::chrono::milliseconds(kWaitDefaultTimeoutMs +
                                   (blanks * kWaitVblMsPerBlank));
}

// Drained once per frame on the main thread.  Safe no-op when no input is
// pending and no input device is enabled.  Each lock is held only to copy that
// device's staged group into a local snapshot and reset it, so a field can
// never come from a different update than its siblings (no shearing); the
// device updates run unlocked.
// Runs the machine rebuild requested by `config apply` on the MAIN thread.
// Called from ipc_drain_input(), which every main-loop flavour (GUI render
// path, emulation loop, headless loop) already ticks once per frame.
static void ipc_drain_rebuild() {
  g_rebuild_request.drain([] {
    // Commit the staged model only for this attempt. On failure, restore both
    // CPC.model and g_pending_model so `config get model` still shows
    // pending=<n> and a bare `config apply` retries the same change.
    const int staged = g_pending_model.exchange(-1);
    const unsigned int previous_model = CPC.model;
    if (staged >= 0) CPC.model = static_cast<unsigned int>(staged);
    const int err = koncpc_rebuild_machine();  // main thread: same as the GUI
    if (err != 0 && staged >= 0) {
      CPC.model = previous_model;
      g_pending_model.store(staged);
    }
    return err;
  });
}

// Runs the save requested by `config save` on the MAIN thread. Called from
// ipc_drain_input() once per frame, paused or not, in every main loop.
namespace {
void ipc_drain_config_save() {
  g_config_save_request.drain(
      [] { return koncpc_save_configuration_preserving_intent(); });
}

enum class IpcConfigSaveResult : uint8_t {
  Ok,
  Failed,
  NotDrained,
  StillRunning
};

// Hand a configuration save to the main thread and wait for the drain.
IpcConfigSaveResult ipc_request_config_save_and_wait() {
  bool ok = false;
  switch (g_config_save_request.request_and_wait(ok)) {
    case MainThreadWait::NotDrained:
      return IpcConfigSaveResult::NotDrained;
    case MainThreadWait::StillRunning:
      return IpcConfigSaveResult::StillRunning;
    case MainThreadWait::Done:
      break;
  }
  return ok ? IpcConfigSaveResult::Ok : IpcConfigSaveResult::Failed;
}
}  // namespace

// Hand a machine rebuild to the main thread and wait for the drain.
// Never call koncpc_rebuild_machine() from a server thread (see
// g_rebuild_request).
// NOLINTNEXTLINE(misc-use-internal-linkage): the KCPC binary server calls it
IpcRebuildResult ipc_config_apply(int& code) {
  code = 0;
  switch (g_rebuild_request.request_and_wait(code)) {
    case MainThreadWait::NotDrained:
      return IpcRebuildResult::NotDrained;
    case MainThreadWait::StillRunning:
      return IpcRebuildResult::StillRunning;
    case MainThreadWait::Done:
      break;
  }
  // Refused before anything was torn down: same condition, same answer as
  // every other lease holder.
  if (code == ERR_Z80_NOT_IDLE) return IpcRebuildResult::NotIdle;
  return code != 0 ? IpcRebuildResult::Failed : IpcRebuildResult::Ok;
}

// The text IPC's answer to a rebuild: an empty string on success, otherwise
// a full `ERR …\n` response ready to send to the client.
static std::string ipc_request_rebuild_and_wait() {
  int code = 0;
  switch (ipc_config_apply(code)) {
    case IpcRebuildResult::Ok:
      break;
    case IpcRebuildResult::NotDrained:
      return "ERR 504 rebuild-not-drained (main loop did not run)\n";
    case IpcRebuildResult::StillRunning:
      return "ERR 504 rebuild-still-running\n";
    case IpcRebuildResult::NotIdle:
      return err_with_context(409, "z80-not-idle");
    case IpcRebuildResult::Failed:
      return "ERR 500 rebuild-failed code=" + std::to_string(code) + "\n";
  }
  return {};
}

// The configuration keys: one table for the text IPC and the binary server.
// NOLINTNEXTLINE(misc-use-internal-linkage): the KCPC binary server calls it
IpcConfigMachine ipc_config_machine() {
  IpcConfigMachine m;
  m.model = CPC.model;
  m.crtc_type = CRTC.crtc_type;
  m.ram_size = CPC.ram_size;
  m.ram_built = static_cast<unsigned int>(cpc_host_ram_bytes() / 1024);
  m.silicon_disc = g_silicon_disc.enabled;
  m.m4board = g_m4board.enabled;
  m.m4_rom_slot = g_m4board.rom_slot;
  std::string const sd_path = g_m4board.sd_root_path;
  m.m4_sd_path_len = std::min(sd_path.size(), m.m4_sd_path.size());
  std::memcpy(m.m4_sd_path.data(), sd_path.data(), m.m4_sd_path_len);
  return m;
}

// NOLINTNEXTLINE(misc-use-internal-linkage): the KCPC binary server calls it
IpcConfigStatus ipc_config_get(const std::string& key,
                               const IpcConfigMachine& machine,
                               IpcConfigValue& out) {
  out = IpcConfigValue{};
  if (key == "model") {
    // The live board's model, plus the staged one when they differ, so a
    // client can see that a rebuild is still owed.
    out.value = std::to_string(machine.model);
    const int staged = g_pending_model.load();
    if (staged >= 0 && static_cast<unsigned int>(staged) != machine.model) {
      out.has_pending = true;
      out.pending = std::to_string(staged);
    }
    return IpcConfigStatus::Ok;
  }
  if (key == "crtc_type") {
    out.value = std::to_string(machine.crtc_type);
    return IpcConfigStatus::Ok;
  }
  if (key == "crtc_info") {
    char buf[128];
    snprintf(buf, sizeof(buf), "type=%d chip=%s manufacturer=%s",
             machine.crtc_type, crtc_type_chip_name(machine.crtc_type),
             crtc_type_manufacturer(machine.crtc_type));
    out.value = buf;
    return IpcConfigStatus::Ok;
  }
  if (key == "ram_size") {
    // As `model`: what the machine was built with, and the staged size when
    // it differs. With no machine built the staged one is all there is.
    if (machine.ram_built != 0 && machine.ram_built != machine.ram_size) {
      out.value = std::to_string(machine.ram_built);
      out.has_pending = true;
      out.pending = std::to_string(machine.ram_size);
    } else {
      out.value = std::to_string(machine.ram_size);
    }
    return IpcConfigStatus::Ok;
  }
  if (key == "silicon_disc") {
    out.value = machine.silicon_disc ? "1" : "0";
    return IpcConfigStatus::Ok;
  }
  if (key == "m4board") {
    out.value = machine.m4board ? "1" : "0";
    return IpcConfigStatus::Ok;
  }
  if (key == "m4_sd_path") {
    out.value.assign(machine.m4_sd_path.data(), machine.m4_sd_path_len);
    return IpcConfigStatus::Ok;
  }
  if (key == "m4_rom_slot") {
    out.value = std::to_string(machine.m4_rom_slot);
    return IpcConfigStatus::Ok;
  }
  if (key == "kbd_layout") {
    // The live map, plus the staged one while a `set` awaits the drain.
    std::scoped_lock const lock(g_ipc_keymap.mutex);
    if (g_ipc_keymap.live.empty()) return IpcConfigStatus::NotReady;
    out.value = g_ipc_keymap.live;
    if (g_ipc_keymap.name) {
      out.has_pending = true;
      out.pending = *g_ipc_keymap.name;
    }
    return IpcConfigStatus::Ok;
  }
  if (key == "kbd_layouts") {
    std::string resources_path;
    {
      std::scoped_lock const lock(g_ipc_keymap.mutex);
      if (g_ipc_keymap.live.empty()) return IpcConfigStatus::NotReady;
      resources_path = g_ipc_keymap.resources_path;
    }
    for (const auto& f : InputMapper::host_layout_files(resources_path)) {
      if (!out.value.empty()) out.value += "\n";
      out.value += f;
    }
    return IpcConfigStatus::Ok;
  }
  if (is_window_key(key)) {
    std::unique_lock lock(g_ipc_window.mutex);
    if (!g_ipc_window.ready(lock)) return IpcConfigStatus::NoWindow;
    if (key == "fullscreen") {
      out.value = g_ipc_window.is_fullscreen ? "1" : "0";
      if (g_ipc_window.fullscreen) {
        out.has_pending = true;
        out.pending = std::to_string(*g_ipc_window.fullscreen);
      }
      return IpcConfigStatus::Ok;
    }
    out.value = "w=" + std::to_string(g_ipc_window.w) +
                " h=" + std::to_string(g_ipc_window.h) +
                " scale=" + std::to_string(g_ipc_window.scale) +
                " fullscreen=" + (g_ipc_window.is_fullscreen ? "1" : "0");
    return IpcConfigStatus::Ok;
  }
  if (key == "file") {
    std::scoped_lock const lock(g_ipc_config_file.mutex);
    if (g_ipc_config_file.path.empty()) return IpcConfigStatus::NotReady;
    out.value = g_ipc_config_file.path;
    return IpcConfigStatus::Ok;
  }
  return IpcConfigStatus::UnknownKey;
}

namespace {
// A number for a configuration key. False for text that is not one.
bool config_number(const std::string& text, int& out) {
  try {
    out = parse_int(text);
    return true;
  } catch (const std::invalid_argument&) {
    return false;
  } catch (const std::out_of_range&) {
    return false;
  }
}

// Runs change() with the machine held still as `hold` says: nothing clocking
// it and no other lease holder beside it (the main thread rebuilds the
// machine under a lease of its own). False when that could not be had, and
// change() was not called; the run state is put back either way.
bool config_change_machine(IpcConfigHold hold,
                           const std::function<void()>& change) {
  if (hold == IpcConfigHold::Caller) {
    change();
    return true;
  }
  // How long to wait for other holders: they hold the machine for one
  // operation each (the KCPC server waits as long for its writes).
  constexpr int kAloneWaitMs = 250;
  CpcPauseLease lease;
  bool const changed = lease.change_alone(change, kAloneWaitMs);
  lease.restore_run_state();
  return changed;
}
}  // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): the KCPC binary server calls it
IpcConfigStatus ipc_config_set(const std::string& key, const std::string& value,
                               IpcConfigEffect& effect, std::string& note,
                               IpcConfigHold hold) {
  effect = IpcConfigEffect::Now;
  note.clear();
  if (key == "model") {
    int model = 0;
    if (!config_number(value, model) || model < 0 || model > 3) {
      note = "model must be 0-3";
      return IpcConfigStatus::BadValue;
    }
    g_pending_model.store(model);  // staged; `config apply` commits it
    effect = IpcConfigEffect::Staged;
    note = "apply required";
    return IpcConfigStatus::Ok;
  }
  if (key == "crtc_type") {
    int t = 0;
    if (!config_number(value, t) || t < 0 || t > 3) {
      note = "crtc_type must be 0-3";
      return IpcConfigStatus::BadValue;
    }
    bool const changed = config_change_machine(hold, [t] {
      CRTC.crtc_type = static_cast<unsigned char>(t);
      if (subcycle::Machine* m = subcycle_bridge_machine())
        m->set_crtc_type(static_cast<uint8_t>(t));
    });
    return changed ? IpcConfigStatus::Ok : IpcConfigStatus::NotIdle;
  }
  if (key == "ram_size") {
    int sz = 0;
    if (!config_number(value, sz) ||
        !is_valid_ram_size(static_cast<unsigned int>(sz))) {
      note = "invalid ram_size";
      return IpcConfigStatus::BadValue;
    }
    CPC.ram_size = static_cast<unsigned int>(sz);
    effect = IpcConfigEffect::Staged;
    note = "apply required";
    return IpcConfigStatus::Ok;
  }
  if (key == "silicon_disc") {
    int v = 0;
    if (!config_number(value, v)) {
      note = "bad-value";
      return IpcConfigStatus::BadValue;
    }
    bool const changed = config_change_machine(hold, [v] {
      subcycle_bridge_silicon_disc_fit(v != 0);
      ga_memory_manager();
    });
    return changed ? IpcConfigStatus::Ok : IpcConfigStatus::NotIdle;
  }
  if (key == "m4board") {
    int v = 0;
    if (!config_number(value, v)) {
      note = "bad-value";
      return IpcConfigStatus::BadValue;
    }
    g_m4board.enabled = (v != 0);
    effect = IpcConfigEffect::Staged;
    note = "apply required";
    return IpcConfigStatus::Ok;
  }
  if (key == "m4_sd_path") {
    g_m4board.sd_root_path = value;
    return IpcConfigStatus::Ok;
  }
  if (key == "kbd_layout") {
    std::string resources_path;
    {
      std::scoped_lock const lock(g_ipc_keymap.mutex);
      if (g_ipc_keymap.live.empty()) return IpcConfigStatus::NotReady;
      resources_path = g_ipc_keymap.resources_path;
    }
    const auto files = InputMapper::host_layout_files(resources_path);
    if (std::find(files.begin(), files.end(), value) == files.end()) {
      note = "unknown-kbd-layout (see config get kbd_layouts)";
      return IpcConfigStatus::BadValue;
    }
    {
      std::scoped_lock const lock(g_ipc_keymap.mutex);
      g_ipc_keymap.name = value;
    }
    effect = IpcConfigEffect::NextFrame;
    note = "applied on next frame";
    return IpcConfigStatus::Ok;
  }
  if (key == "fullscreen") {
    if (value != "0" && value != "1") {
      note = "fullscreen must be 0 or 1";
      return IpcConfigStatus::BadValue;
    }
    std::unique_lock lock(g_ipc_window.mutex);
    if (!g_ipc_window.ready(lock, hold == IpcConfigHold::Lease))
      return IpcConfigStatus::NoWindow;
    g_ipc_window.fullscreen = value == "1" ? 1 : 0;
    effect = IpcConfigEffect::NextFrame;
    note = "applied on next frame";
    return IpcConfigStatus::Ok;
  }
  return IpcConfigStatus::UnknownKey;
}

void ipc_publish_device_gates(bool mouse_fitted, bool gun_fitted) {
  g_ipc_mouse.device_active.store(mouse_fitted, std::memory_order_relaxed);
  g_ipc_gun.device_active.store(gun_fitted, std::memory_order_relaxed);
}

bool ipc_mouse_gate_open() {
  return g_ipc_mouse.device_active.load(std::memory_order_relaxed);
}

bool ipc_gun_gate_open() {
  return g_ipc_gun.device_active.load(std::memory_order_relaxed);
}

bool ipc_stage_gun(std::optional<IpcGunAim> frame_aim,
                   std::optional<bool> pulled) {
  if (!ipc_gun_gate_open()) return false;
  std::scoped_lock const lock(g_ipc_gun.mutex);
  if (frame_aim) {
    g_ipc_gun.x = frame_aim->x;
    g_ipc_gun.y = frame_aim->y;
    g_ipc_gun.aim_in_frame = true;
  }
  if (pulled) g_ipc_gun.trigger = *pulled ? 1 : 0;
  g_ipc_gun.dirty.store(true, std::memory_order_release);
  return true;
}

bool ipc_stage_mouse(int dx, int dy, std::optional<uint32_t> buttons) {
  if (!ipc_mouse_gate_open()) return false;
  std::scoped_lock const lock(g_ipc_mouse.mutex);
  g_ipc_mouse.dx += dx;
  g_ipc_mouse.dy += dy;
  if (buttons) g_ipc_mouse.buttons = *buttons;
  g_ipc_mouse.dirty.store(true, std::memory_order_release);
  return true;
}

namespace {
// A path as a quoted field of a line-oriented reply: what would break out of
// it is escaped.
std::string quoted_path(const std::string& path) {
  static const char* hex = "0123456789abcdef";
  std::string quoted = "\"";
  for (char const c : path) {
    if (c == '"' || c == '\\') {
      quoted += '\\';
      quoted += c;
    } else if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) {
      quoted += "\\x";
      quoted += hex[(static_cast<unsigned char>(c) >> 4) & 0xF];
      quoted += hex[static_cast<unsigned char>(c) & 0xF];
    } else {
      quoted += c;
    }
  }
  return quoted + '"';
}
}  // namespace

void ipc_drain_input() {
  g_ipc_drain_thread.store(std::this_thread::get_id(),
                           std::memory_order_relaxed);
  ipc_drain_rebuild();
  {
    std::optional<std::string> name;
    {
      std::scoped_lock const lock(g_ipc_keymap.mutex);
      name.swap(g_ipc_keymap.name);
    }
    if (name) {
      CPC.kbd_layout = *name;
      koncpc_reload_host_keymap();
      // Settings ▸ Cancel restores the CPC snapshot taken when the dialog
      // opened.  A switch applied while it is open must become part of that
      // baseline, or Cancel silently undoes it after the client was told OK.
      ui_host().settings_baseline_set_kbd_layout(*name);
    }
  }
  {
    std::optional<int> fullscreen;
    // A request the menu, F2 or the Options checkbox posted this frame is
    // applied first; the staged IPC value waits for the next drain rather
    // than overwriting it (last-writer-wins would swallow the user's click).
    if (!ui_host().fullscreen_request_pending()) {
      std::scoped_lock const lock(g_ipc_window.mutex);
      fullscreen.swap(g_ipc_window.fullscreen);
    }
    if (fullscreen && koncpc_main_window_is_fullscreen().has_value()) {
      // scr_window is 1 for windowed; the main loop compares the request
      // against the window's real flags and toggles only on a difference.
      CPC.scr_window = *fullscreen ? 0u : 1u;
      ui_host().request_fullscreen(CPC.scr_window);
      // Settings ▸ Cancel restores the snapshot taken when the dialog opened
      // and re-posts its scr_window; fold the switch into that snapshot or
      // Cancel silently undoes it (as for kbd_layout above).
      ui_host().settings_baseline_set_scr_window(CPC.scr_window);
    }
    ipc_publish_window_state();
  }
  // Publish device-enabled state for the IPC thread's gates (read of the plain
  // bool flags is safe here — this runs on the main thread that writes them).
  ipc_publish_device_gates(g_amx_mouse.enabled || g_symbiface.enabled,
                           static_cast<bool>(CPC.phazer_emulation));
  // A headless run is automation (CI, an agent's scratch session): its loads
  // go on the Recent list but never rewrite the user's config file.
  ipc_mru_apply_staged(!g_headless);
  subcycle_bridge_apply_disc_renames();

  if (g_ipc_mouse.dirty.load(std::memory_order_acquire)) {
    int32_t dx = 0;
    int32_t dy = 0;
    uint32_t buttons = 0;
    {
      std::scoped_lock const lock(g_ipc_mouse.mutex);
      if (g_ipc_mouse.dirty.load(std::memory_order_relaxed)) {
        dx = g_ipc_mouse.dx;
        dy = g_ipc_mouse.dy;
        buttons = g_ipc_mouse.buttons;
        g_ipc_mouse.dx = 0;
        g_ipc_mouse.dy = 0;
        g_ipc_mouse.dirty.store(false, std::memory_order_relaxed);
      }
    }
    auto f_dx = static_cast<float>(dx);
    auto f_dy = static_cast<float>(dy);
    // Feed whichever device(s) are active; SDL feeds both the same way.
    if (g_amx_mouse.enabled) amx_mouse_update(f_dx, f_dy, buttons);
    if (g_symbiface.enabled) symbiface_mouse_update(f_dx, f_dy, buttons);
  }

  if (g_ipc_gun.dirty.load(std::memory_order_acquire)) {
    std::optional<int32_t> gx, gy;
    std::optional<int> trig;
    bool in_frame = false;
    {
      std::scoped_lock const lock(g_ipc_gun.mutex);
      if (g_ipc_gun.dirty.load(std::memory_order_relaxed)) {
        gx = g_ipc_gun.x;
        gy = g_ipc_gun.y;
        trig = g_ipc_gun.trigger;
        in_frame = g_ipc_gun.aim_in_frame;
        g_ipc_gun.x.reset();
        g_ipc_gun.y.reset();
        g_ipc_gun.trigger.reset();
        g_ipc_gun.dirty.store(false, std::memory_order_relaxed);
      }
    }
    if (CPC.phazer_emulation) {
      if (in_frame) {
        // Frame pixels, which the KCPC server has checked against the frame:
        // there is no window to map them through.
        if (gx) CPC.phazer_x = static_cast<unsigned int>(std::max(0, *gx));
        if (gy) CPC.phazer_y = static_cast<unsigned int>(std::max(0, *gy));
      } else {
        cpc_aim_light_gun(gx, gy);
      }
      if (trig) {
        // Trojan wires the trigger to joystick Fire 1 (see the SDL button
        // path).
        if (CPC.phazer_emulation == PhazerType::TrojanLightPhazer &&
            CPC.InputMapper != nullptr) {
          auto scancode = CPC.InputMapper->CPCscancodeFromCPCkey(CPC_J0_FIRE1);
          applyKeypressDirect(scancode, keyboard_matrix, *trig == 1);
        }
        CPC.phazer_pressed = (*trig == 1);
      }
    }
  }
  // Last, so a `config save` sent after a `config set` that applies on the
  // next frame (kbd_layout) writes the applied value.
  ipc_drain_config_save();
}

namespace {
bool has_path_traversal(const std::string& path) {
  for (const auto& comp : std::filesystem::path(path)) {
    if (comp == "..") return true;
  }
  return false;
}
}  // namespace

namespace {
constexpr int kBasePort = 6543;
constexpr int kMaxPortAttempts = 10;  // try 6543..6552
KoncepcjaIpcServer* g_ipc_instance = nullptr;

// The server handles commands on its one thread and stop() joins it, so every
// bounded wait must give up when the server is stopping or process exit hangs
// for the rest of that wait's deadline. One definition, shared by the polling
// waits and by the run-to-address walks they hand to z80_run_until_ephemeral().
bool ipc_server_stopping() {
  return g_ipc_instance != nullptr && !g_ipc_instance->is_running();
}

// What stopped a z80_run_until_ephemeral() walk, remembered on the way past.
// The walk consumes the hit itself, so the handler that has to describe the
// stop can only learn of it here.
//
// `step to` and `wait pc` both need the same distinction: a user breakpoint
// armed at the very address being run to is a LANDING (run_until reports it as
// OtherBreak because the user's stop wins over its own bookkeeping), while a
// breakpoint or watchpoint anywhere else is a stop somewhere else.
struct RunUntilStop {
  bool hit_seen = false;
  uint16_t last_pc = 0;
  bool last_watch = false;
  int consumes = 0;

  void reset() {
    hit_seen = false;
    last_pc = 0;
    last_watch = false;
    consumes = 0;
  }

  // run_until's first call only drains a hit latched before it armed; that
  // stale hit belongs to whatever ran last, not to this walk.
  BreakpointHitConsumer consumer() {
    return [this](uint16_t& pc, bool& watch) {
      bool const hit = g_ipc_instance->consume_breakpoint_hit(pc, watch);
      if (consumes++ > 0 && hit) {
        hit_seen = true;
        last_pc = pc;
        last_watch = watch;
      }
      return hit;
    };
  }

  bool landed_at(word target) const {
    return hit_seen && !last_watch && last_pc == target;
  }
};

struct IpcCommand {
  std::string name;
  std::string category;
  std::string usage;
  std::string description;
  std::string man_page;
  std::function<std::string(const std::vector<std::string>&,
                            const std::string&)>
      handler;
};

std::map<std::string, IpcCommand> g_ipc_commands;
std::once_flag g_ipc_init_once;

void register_command(const std::string& name, const std::string& category,
                      const std::string& usage, const std::string& description,
                      const std::string& man_page = "",
                      std::function<std::string(const std::vector<std::string>&,
                                                const std::string&)>
                          handler = nullptr) {
  g_ipc_commands[name] = {name,        category, usage,
                          description, man_page, handler};
}

namespace {

// One balanced pair of surrounding quotes is stripped from injected text.
// `input type` has always done this; `autotype` did not, even though the two
// are documented as the same path -- so the natural shell-like form
// `autotype 'cat~RETURN~'` typed a literal apostrophe, and a leading ' is the
// COMMENT marker in Amstrad BASIC, making the whole line a silent no-op
// (beads-qgxr burned three sessions on exactly that). Only a MATCHED pair is
// stripped, so an unbalanced leading apostrophe -- a real BASIC comment the
// user means to type -- still goes through verbatim.
std::string strip_wrapping_quotes(std::string text) {
  if (text.size() >= 2 && ((text.front() == '"' && text.back() == '"') ||
                           (text.front() == '\'' && text.back() == '\''))) {
    return text.substr(1, text.size() - 2);
  }
  return text;
}

}  // namespace

void init_command_registry() {
  if (!g_ipc_commands.empty()) return;

  register_command("ping", "CORE", "ping", "Check if server is alive",
                   "Pings the IPC server. The server will respond with 'OK "
                   "pong' if it is operational.",
                   [](const auto&, const auto&) { return "OK pong\n"; });

  register_command(
      "version", "CORE", "version", "Get emulator and protocol version",
      "Returns the emulator version string and the active IPC port number.",
      [](const auto&, const auto&) {
        int const p = g_ipc_instance ? g_ipc_instance->port() : 0;
        return "OK koncepcja-" VERSION_STRING " port=" + std::to_string(p) +
               " gui=" + (g_headless ? "0" : "1") + "\n";
      });

  register_command(
      "update", "CORE", "update status|check",
      "Update check: report its state, or check now",
      "update status answers 'OK enabled=<0|1> current=<X.Y.Z> "
      "consent=<-1|0|1> state=<idle|checking|uptodate|offer|couldnotcheck> "
      "latest=<X.Y.Z|-> last_check=<unix seconds>'. enabled=0 when this "
      "build has no updater or this launch turned it off (-H, --connect, "
      "a scripted exit, KONCPC_NO_DIALOGS, KONCPC_NO_UPDATE_CHECK). consent "
      "is the [updates] check setting (-1 not asked). latest is the release "
      "on offer, or '-'. update check starts a background check (it opens no "
      "window unless an update is found; then Sparkle shows its own alert, as "
      "for a scheduled check), "
      "sets state=checking and answers OK at once; poll update status until "
      "state leaves checking. With updates off it answers "
      "'ERR 409 updates-off'.",
      [](const auto& parts, const auto&) {
        const char* const usage = "ERR 400 usage: update status|check\n";
        if (parts.size() != 2) return std::string(usage);
        if (parts[1] == "check") {
          if (!updater_enabled()) return std::string("ERR 409 updates-off\n");
          updater_check_now_background();
          return std::string("OK\n");
        }
        if (parts[1] != "status") return std::string(usage);
        const UpdaterView v = updater_view();
        return "OK enabled=" + std::string(v.enabled ? "1" : "0") +
               " current=" + updater_running_version().to_string() +
               " consent=" + std::to_string(update::consent_to_int(v.consent)) +
               " state=" + updater_state_name(v.state) + " latest=" +
               (v.offered_version.empty() ? "-" : v.offered_version) +
               " last_check=" + std::to_string(v.last_check) + "\n";
      });

  register_command(
      "gui", "CORE", "gui", "Report whether this instance has a GUI window",
      "Returns 'gui=1' for a windowed instance, 'gui=0' for a headless one\n"
      "(started with --headless, or a video init that fell back to the\n"
      "headless loop). SDL's dummy driver still runs the GUI build: gui=1.\n"
      "Lets a client discover, before driving an instance, whether it can see\n"
      "the screen — useful when several emulators share the host and a tool\n"
      "must pick the windowed one.",
      [](const auto&, const auto&) {
        return std::string("OK gui=") + (g_headless ? "0" : "1") + "\n";
      });

  register_command(
      "metrics", "CORE", "metrics", "Get current performance / timing metrics",
      "Returns the timing counters the render thread updates once per second:\n"
      "  frame_time_avg_us   — full frame wall-clock (Z80 + render)\n"
      "  display_time_avg_us — Phase A wall-clock (framebuffer upload + ImGui "
      "render)\n"
      "  z80_time_avg_us     — Z80 execution wall-clock\n"
      "  sleep_time_avg_us   — idle sleep between frames\n"
      "  audio_queue_avg_ms  — avg SDL audio queue depth over the last second\n"
      "  audio_queue_min_ms  — min SDL audio queue depth (underrun indicator)\n"
      "  audio_underruns     — actual underrun count since last sample\n"
      "  audio_near_underruns — near-underrun count (queue < 1 buffer)\n"
      "Used by Phase 8 perf verification to compare GPU vs GL plugin timing.",
      [](const auto&, const auto&) {
        // Snapshot under the lock, format outside — avoids holding the
        // mutex during string formatting and keeps the render thread
        // unblocked.
        HostFrameMetrics const m = host_frame_metrics();
        char buf[512];
        std::snprintf(buf, sizeof(buf),
                      "OK frame_time_avg_us=%.1f display_time_avg_us=%.1f "
                      "z80_time_avg_us=%.1f sleep_time_avg_us=%.1f "
                      "audio_queue_avg_ms=%.1f audio_queue_min_ms=%.1f "
                      "audio_underruns=%d audio_near_underruns=%d\n",
                      m.frame_time_avg_us, m.display_time_avg_us,
                      m.z80_time_avg_us, m.sleep_time_avg_us,
                      m.audio_queue_avg_ms, m.audio_queue_min_ms,
                      m.audio_underruns, m.audio_near_underruns);
        return std::string(buf);
      });

  register_command(
      "plugins", "CORE", "plugins",
      "List available video plugins (one per line: idx=I name=...)",
      "Returns the current video-plugin table — the same data the CLI -L flag\n"
      "prints — over IPC for tools and scripts that need it programmatically.\n"
      "Useful when an automation needs to map a config's scr_style value to\n"
      "a human-readable plugin name, e.g. after a Phase-7-style index shift.\n"
      "Format:\n"
      "    OK count=N\n"
      "    idx=I name=...    (× N)",
      [](const auto&, const auto&) {
        // Stack buffer keyed off plugin-list size: 28 plugins × ~64 bytes per
        // line is ~1.8 KiB, so 4 KiB has ample headroom for any realistic
        // plugin-table growth.  snprintf return-value handling treats any
        // negative or truncating result as "stop appending" so the buffer
        // stays nul-terminated.
        char buf[4096];
        size_t pos = 0;
        const size_t cap = sizeof(buf);
        int n =
            std::snprintf(buf, cap, "OK count=%zu\n", video_plugin_list.size());
        if (n > 0 && static_cast<size_t>(n) < cap) pos = static_cast<size_t>(n);
        for (size_t i = 0; i < video_plugin_list.size() && pos + 1 < cap; ++i) {
          n = std::snprintf(buf + pos, cap - pos, "idx=%zu name=%s\n", i,
                            video_plugin_list[i].name);
          if (n <= 0 || static_cast<size_t>(n) >= cap - pos) break;
          pos += static_cast<size_t>(n);
        }
        return std::string(buf, pos);
      });

  register_command("quit", "CORE", "quit [code]",
                   "Exit the emulator with optional exit code",
                   "Terminates the emulator process immediately. An optional "
                   "integer exit code can be provided.");

  register_command("disconnect", "CORE", "disconnect",
                   "Close the current IPC connection",
                   "Closes the current persistent IPC connection. The client "
                   "socket is closed and the server "
                   "returns to listening for new connections. Note: 'quit' "
                   "always terminates the emulator "
                   "(with optional exit code); use 'disconnect' to close only "
                   "the connection.");

  register_command("pause", "CORE", "pause", "Pause emulation",
                   "Stops the Z80 CPU and machine timers. The UI remains "
                   "responsive and can still be used to inspect state.");

  register_command("run", "CORE", "run", "Resume emulation",
                   "Resumes the machine from a paused state. Returns "
                   "`ERR 409 pause-lease-held` when a pause lease still owns "
                   "the machine (disk/profile/reset critical sections) so a "
                   "successful `run` always means emulation is running.");

  register_command("reset", "CORE", "reset [--no-resume]",
                   "Reset the machine and resume (unless --no-resume is used)",
                   "Performs a hardware reset of the CPC. By default, "
                   "emulation resumes immediately after reset. "
                   "Use --no-resume to keep the machine paused (useful for "
                   "setting breakpoints before BIOS startup).");

  register_command(
      "tape", "MEDIA",
      "tape play|stop|rewind|eject|status | tape seek <block> | "
      "tape volume [0-100] | tape linein on [left|right|mix] | tape linein off",
      "Cassette deck control",
      "play/stop drive the PLAY button (the firmware owns the motor relay). "
      "status reports deck state (sub-cycle engine adds block/pos/level). "
      "linein routes the microphone through the host Schmitt stage into the "
      "deck; 'tape lineout on [left|right] [rdata|wdata]' renders the deck "
      "(or the CPC's SAVE) + the 19 kHz motor-REMOTE carrier to the jack — "
      "opt-in, soft-ramped, auto-disarmed on device change (sub-cycle only).");

  register_command(
      "cart", "MEDIA", "cart status", "Report the Plus cartridge in the port",
      "status: OK present=<0|1> block=<n> banks=<n> file=\"<path>\". block is "
      "the PicoGX .xpr block the cartridge banks index (0-2; always 0 for a "
      ".cpr or with no cartridge), banks the 16K pages the loaded image was "
      "allocated with (32 for a .cpr or a one-block .xpr, 96 for a larger one, "
      "0 when none; with no machine built, block/banks read 0). "
      "block/banks are read off the memory device under the same pause lease "
      "as present/file, which are what the host last put in the port. In the "
      "quoted file= field \\\" and \\\\ are backslash-escaped; bytes below "
      "0x20, and 0x7F itself, are \\xNN.");
  register_command(
      "tier", "CORE",
      "tier [get|status] | tier set auto|fast|wake|soldered|faithful",
      "Get or set the sub-cycle engine's run-tier policy",
      "Policies: auto (Fast; Wake while the debugger is engaged — the "
      "default), fast, wake, soldered, faithful. Reports the effective tier "
      "and whether a KONCPC_TIER/KONCPC_WAKE environment pin overrides the "
      "policy.",
      [](const auto& parts, const auto&) {
        if (!subcycle_bridge_active()) return std::string("ERR 503 no-board\n");
        if (parts.size() >= 2 && parts[1] == "set") {
          if (parts.size() < 3)
            return std::string(
                "ERR 400 usage: tier set "
                "auto|fast|wake|soldered|faithful\n");
          BridgeTierPolicy policy;
          if (parts[2] == "auto")
            policy = BridgeTierPolicy::Auto;
          else if (parts[2] == "fast")
            policy = BridgeTierPolicy::Fast;
          else if (parts[2] == "wake")
            policy = BridgeTierPolicy::Wake;
          else if (parts[2] == "soldered")
            policy = BridgeTierPolicy::Soldered;
          else if (parts[2] == "faithful")
            policy = BridgeTierPolicy::Faithful;
          else
            return std::string(
                "ERR 400 usage: tier set "
                "auto|fast|wake|soldered|faithful\n");
          if (subcycle_bridge_tier_env_pinned())
            return std::string(
                "ERR 409 pinned-by-KONCPC_TIER-or-KONCPC_WAKE\n");
          subcycle_bridge_set_tier_policy(policy);
        } else if (parts.size() >= 2 && parts[1] != "get" &&
                   parts[1] != "status") {
          return std::string(
              "ERR 400 usage: tier [get|status] | tier set "
              "auto|fast|wake|soldered|faithful\n");
        }
        return std::string("OK policy=") +
               subcycle_bridge_tier_policy_name(subcycle_bridge_tier_policy()) +
               " effective=" + subcycle_bridge_effective_tier_name() +
               " pinned=" + (subcycle_bridge_tier_env_pinned() ? "1\n" : "0\n");
      });
  register_command(
      "load", "CORE", "load <file>", "Load a disk, tape, snapshot or cartridge",
      "Loads a media or state file; the type is determined by the "
      "extension.\n"
      "  Disks   (.dsk .ipf .raw) and flux images (.scp .hfe .a2r) load into "
      "Drive A.\n"
      "          Flux formats are Drive A only — the FDC's flux capture is "
      "side-0/drive-A.\n"
      "  Tapes   (.cdt .voc), snapshots (.sna), cartridges (.cpr .xpr), raw "
      "binaries (.bin at 0x6000).\n"
      "  Archives (.zip) load their first supported media member, matching the "
      "CLI and drag/drop paths.");

  register_command("regs", "DEBUG", "regs [get|set|crtc|ga|psg|asic] ...",
                   "Get all Z80 and core hardware registers",
                   "Returns a comprehensive list of all Z80 registers (AF, BC, "
                   "HL, etc.), alternate registers, "
                   "and core hardware states (Gate Array, CRTC, PSG). Data is "
                   "returned in space-separated key=val pairs.");
  register_command("reg", "DEBUG", "reg (get|set|crtc|ga|psg|asic) ...",
                   "Read, write or inspect CPU and hardware registers",
                   "Alias-oriented register access. Use 'reg get <R>' or 'reg "
                   "set <R> <V>'; hardware groups are crtc, ga, psg and asic.");

  register_command(
      "mem", "DEBUG",
      "mem read|cpu-read <addr> <len> [--view=read|ram] [--bank=N] [ascii] | "
      "mem write|cpu-write <addr> <hex> | mem fill <addr> <len> <hex> | mem "
      "compare <a> <b> <len> [--view=read|ram] | mem find hex|text|asm "
      "<start> <end> <pattern> [--view=read|ram]",
      "Access emulated memory",
      "Allows direct manipulation of the 64K/128K RAM space.\n"
      "  read: Returns <len> bytes starting at <addr> as a hex string.\n"
      "  Hex data is two digits per byte (C30040, C3 00 40 or 0xC3).\n"
      "  write: Writes the provided <hex> string into memory starting at "
      "<addr>. ALWAYS the banked RAM byte, never a paged-in ROM -- like a\n"
      "         real mreq write, and unlike read/disasm, which show the ROM\n"
      "         overlay. Writing under a mapped ROM (0000-3FFF, or C000-FFFF\n"
      "         with upper ROM paged in) returns OK and changes nothing the\n"
      "         CPU will execute; check with disasm at the same address.\n"
      "  compare / find hex|text: honour --view= the same way as read "
      "(find asm\n"
      "    always uses the CPU view, since it disassembles code).\n"
      "  --view=read (default): what the Z80 would read now, ROM overlays "
      "included.\n"
      "  --view=ram: the banked RAM byte, ROM overlays ignored. USE THIS to "
      "poll\n"
      "    a game variable: an address under a paged-in ROM otherwise returns "
      "the\n"
      "    firmware byte and appears to flicker as the OS banks ROM in and "
      "out.\n"
      "  --bank=N: one physical 16K page, independent of banking.\n"
      "  ascii: also return a printable rendering.");

  register_command("bp", "DEBUG",
                   "bp list | bp add <addr> [if <expr>] [pass <N>] | bp del "
                   "<addr> | bp clear",
                   "Manage execution breakpoints",
                   "Controls execution breakpoints.\n"
                   "  list:  Shows all active breakpoints with their addresses "
                   "and conditions.\n"
                   "  add:   Adds a new breakpoint at <addr>. Optional "
                   "condition and pass count.\n"
                   "  del:   Removes the breakpoint at the specified address.\n"
                   "  clear: Removes all breakpoints.\n"
                   "Conditions: registers (a f b c .. af bc hl ix pc sp), "
                   "flags (carry zero sign parity overflow halfcarry "
                   "nsub), address/value/previous/mode, functions peek() "
                   "byte() hibyte() word() hiword() ay() crtc() "
                   "timer_start() timer_stop(). Numbers: decimal, "
                   "0x/&/$/# hex, % binary. Operators: + - * / mod, "
                   "comparisons, and/or/xor/not ('&'/'%' after an operand "
                   "mean and/mod). NOTE 'and' binds looser than "
                   "comparisons: write (f & 0xFF) >= 0. 'pc' in a bp "
                   "condition is the bp's own address. Unknown names "
                   "are refused at arm time.");

  register_command(
      "wp", "DEBUG",
      "wp add <addr> [len] [r|w|rw] [if <expr>] [pass <N>] | wp del <index> | "
      "wp list | wp clear",
      "Manage memory watchpoints",
      "Controls memory access watchpoints (break on read/write).\n"
      "  add:   Adds a watchpoint at <addr>. Default length=1, type=rw.\n"
      "  del:   Removes watchpoint by index.\n"
      "  list:  Shows all watchpoints with index, address, range, type and "
      "conditions.\n"
      "  clear: Removes all watchpoints.\n"
      "When a watchpoint triggers, 'wait bp' returns: OK PC=XXXX WATCH=1 "
      "WP_ADDR=XXXX WP_VAL=XX WP_OLD=XX\n"
      "Conditions: registers (a f b c .. af bc hl ix pc sp), "
      "flags (carry zero sign parity overflow halfcarry "
      "nsub), address/value/previous/mode (hit-time access), functions "
      "peek() byte() hibyte() word() hiword() ay() crtc() "
      "timer_start() timer_stop(). Numbers: decimal, "
      "0x/&/$/# hex, % binary. Operators: + - * / mod, "
      "comparisons, and/or/xor/not ('&'/'%' after an operand "
      "mean and/mod). NOTE 'and' binds looser than "
      "comparisons: write (f & 0xFF) >= 0. Unknown names "
      "are refused at arm time.");

  register_command(
      "iobp", "DEBUG",
      "iobp add <port> [mask] [in|out|both] [if <expr>] | iobp del <index> | "
      "iobp list | iobp clear",
      "Manage IO breakpoints",
      "Controls I/O port breakpoints (break on IN/OUT instructions).\n"
      "  add:   Adds an IO breakpoint. Port can use BCXX shorthand (X=wildcard "
      "nibble).\n"
      "  del:   Removes IO breakpoint by index.\n"
      "  list:  Shows all IO breakpoints with index, port, mask, direction and "
      "conditions.\n"
      "  clear: Removes all IO breakpoints.\n"
      "When an IO breakpoint triggers, 'wait bp' returns: OK PC=XXXX WATCH=0 "
      "IO=1 PORT=XXXX DIR=IN|OUT [VAL=XX] (VAL, the byte written, for an "
      "OUT only)\n"
      "Conditions: same dialect as 'help bp' (registers, flags, "
      "address/value/previous/mode, peek()/…, 0x/&/$/#/% literals, "
      "and/or/xor/not; '&'/'%' after an operand mean and/mod). "
      "Unknown names are refused at arm time.");

  register_command(
      "wait", "DEBUG",
      "wait pc <addr> [timeout] | wait mem <addr> <val> [mask] [timeout] | "
      "wait bp [timeout] | wait vbl <N> [timeout]",
      "Wait for a condition before returning",
      "Blocks until a condition is met or timeout (default 5000ms).\n"
      "  pc:  Resumes and waits until PC equals <addr>, stopping on it "
      "exactly with a one-shot breakpoint. A breakpoint of your own AT <addr> "
      "is an arrival (OK breakpoint-hit); one that fires earlier is ERR 409 "
      "stopped-elsewhere. A server shutdown mid-wait answers ERR 503 "
      "shutting-down rather than holding exit for the rest of the timeout.\n"
      "  mem: Resumes and waits until memory at <addr> equals <val> (with "
      "optional mask).\n"
      "  bp:  Waits for a committed breakpoint or watchpoint stop. Only "
      "reports hits from the CURRENT arming — a hit left uncollected from a "
      "previous bp/wp/IO-bp change is dropped (timeout), and so is the hit "
      "of a stop the machine has since been run out of. Watchpoint hits "
      "include WP_ADDR/WP_VAL/WP_OLD; an I/O breakpoint stop is WATCH=0 "
      "IO=1 PORT=XXXX DIR=IN|OUT (VAL=XX for an OUT). PC is where the CPU "
      "is: for a watch or I/O hit, just past the instruction that made the "
      "access. Further accesses the same instruction makes are part of that "
      "one stop and do not count toward pass counts.\n"
      "  vbl: Resumes, runs until N vertical blanks (frames of emulation, "
      "not wall time) have passed, then pauses -- from a paused machine the "
      "same N frames `step frame N` runs. A breakpoint stopping it first is "
      "ERR 409 stopped-elsewhere. Without an explicit timeout the deadline "
      "is N x 20ms plus 5000ms, so a long count completes instead of timing "
      "out at 5s.");

  register_command(
      "step", "DEBUG",
      "step in [N] | step over [N] | step out | step to <addr> | "
      "step frame [N]",
      "Step the CPU or emulation frame",
      "Executes code and pauses again.\n"
      "  in [N]:    Steps into exactly N instructions (default 1). Traces "
      "inside subroutines.\n"
      "  over [N]:  Steps over a CALL via an ephemeral breakpoint at pc+len. "
      "An RST is stepped INTO and its frame finished instead — CPC firmware "
      "restarts carry inline operands, so they do not resume at pc+1. Not a "
      "call: a single step.\n"
      "  out:       Finishes the current stack frame — runs until a TAKEN "
      "return (RET/RETI/RETN, or a POP+JP (rr) computed return) fires at the "
      "depth the walk started from. Counting frame depth is what makes a POP "
      "before the RET, an untaken RET cc, and an interrupt mid-walk all safe. "
      "ERR 409 no-progress only if no machine is attached; a frame that never "
      "returns is ERR 408 timeout.\n"
      "  to <addr>: Run-to-cursor via an ephemeral breakpoint. A breakpoint "
      "of your own AT <addr> is an arrival (OK breakpoint-hit); any other "
      "breakpoint or watchpoint firing first is ERR 409 stopped-elsewhere, "
      "the same polarity wait pc uses.\n"
      "  frame [N]: Steps exactly N video frames (1/50th of a second). "
      "ERR 409 frame-step-busy while another frame step runs.");

  register_command(
      "input", "INPUT",
      "input keydown|keyup|key <name> [hold=N] | input chord <M+K> [hold=N] | "
      "input type <text> | input joy <0|1> <dir> | "
      "input mouse <move|button|buttons> | input gun <move|trigger> ...",
      "Simulate user input",
      "Injects keyboard/joystick/mouse/light-gun events directly into the "
      "emulated hardware.\n"
      "  <name> is a friendly key name (RETURN, SPACE, ESC, F1, UP, ...) or a "
      "single character (a, A, 1). See the cpc_key_names table.\n"
      "  keydown: Presses and holds <name> (matrix bit stays set).\n"
      "  keyup:   Releases <name>.\n"
      "  key:     Taps <name> (press, hold, release). Optional hold=<frames> "
      "overrides the default 2-frame hold. The hold counts frames that began "
      "with the key down, so the firmware's keyboard scan sees it that many "
      "times.\n"
      "  chord:   Atomic modified tap, e.g. 'chord CTRL+SHIFT+ESC'. Leading "
      "modifier tokens (CTRL|SHIFT) then one base key; all rows go down in one "
      "atomic write. Optional hold=<frames>.\n"
      "  type:    Types a string through the AutoTypeQueue (the same path as "
      "'autotype'), so WinAPE ~KEY~ tokens and newlines work. Typing is queued "
      "and drains over the next keyboard scans (see 'autotype status'). A "
      "literal ';' cannot appear in the text (the IPC line parser splits on "
      "it for command chaining before this command sees it) -- use "
      "~SEMICOLON~ instead.\n"
      "  joy:     Sets joystick <0|1> direction <dir> (U/D/L/R/F1/F2, or 0 to "
      "release all). Prefix <dir> with '-' to release a single direction.\n"
      "  mouse:   Drives the AMX/Symbiface mouse. 'move <dx> <dy>' feeds "
      "relative motion; 'button <L|M|R> <down|up>' sets one button; "
      "'buttons <mask>' sets the whole SDL button mask. Requires a mouse "
      "device to be enabled.\n"
      "  gun:     Drives the light gun (phazer). 'move <x> <y>' sets the "
      "absolute aim in pixels of the window that shows the CPC screen; "
      "'trigger <down|up>' sets the trigger "
      "(Trojan also pulses joystick Fire 1). Requires a phazer type to be "
      "enabled.\n"
      "  state:   Reads back which keys are currently held. 'input state' "
      "lists "
      "every held key by name; 'input state <row 0-9>' reports one row's raw "
      "matrix byte (active-low) plus its held key names.");

  register_command(
      "disk", "HARDWARE",
      "disk formats | format <A|B> <format> | new <path> [format] "
      "[sector|flux] [--force] | status|eject <A|B> | save <A|B> <path> "
      "[dsk|scp|hfe] | "
      "ls|info <A|B> | cat|rm <A|B> <file> | get <A|B> <file> <path> | put "
      "<A|B> <path> [file] [auto|basic|binary|ascii] | sector ...",
      "Manage emulated floppy disks",
      "`new` keeps a file that is already there unless --force is given.\n"
      "High-level disk management. Mutations (format/put/rm/sector write) "
      "push to the live FDC; a failed push rolls the host view back so "
      "`disk ls` cannot show the rejected edit. Save writes the live FDC "
      "medium (never a stale host t_drive when the board is running).\n"
      "  status: Presence and save caps (present, backing, can_dsk/scp/hfe).\n"
      "  save: Persist drive A/B to a host path. Default format dsk. scp/hfe "
      "require flux backing on A; otherwise ERR 409. ERR 404 for dsk on an "
      "empty drive. ERR 500 on a genuine write failure. Traversal "
      "rejected.\n"
      "  eject: Unmount the drive (no GUI confirm). Dirty media follows the "
      "same flush-on-eject path as the File menu. Replies OK "
      "saved=\"<path>\" when the writes went to another file than the disc's "
      "own, OK unsaved=1 when no file took them (kept in memory and tried "
      "again).\n"
      "  ls: Lists files on the disk currently in the specified drive.\n"
      "  put: Copies a file from the host machine onto the emulated disk. "
      "The optional last word picks how: basic (AMSDOS header type 0, a "
      "tokenised program), binary (header type 2, load/exec 0), ascii (no "
      "header, as SAVE\"x\",A writes it: bare LF becomes CR LF and the "
      "text ends at the first ^Z, so RUN\" tokenises it). Without it (auto): "
      "a file that already has an AMSDOS header is written unchanged; "
      ".txt/.asc are ascii; a .bas is basic when it holds a 0x00 byte (it is "
      "tokenised) and ascii otherwise; anything else is binary. The host "
      "extension decides, or the CPC name's when the host one is none of "
      "these.");

  register_command(
      "repaint", "DEBUG", "repaint [--screenshot PATH]",
      "Force screen render from current RAM state (no CPU advancement)",
      "Re-renders the CPC display from the current CRTC registers and video "
      "RAM "
      "contents without advancing the Z80 CPU. Useful when the CPU is paused "
      "and "
      "the display surface may not reflect the latest writes to screen "
      "memory.\n"
      "  --screenshot PATH  Save the repainted frame as a PNG file.");

  register_command(
      "screenshot", "MEDIA", "screenshot [<path> | window <path>]",
      "Capture emulator window to PNG",
      "Saves a PNG file of the emulator window on the next rendered frame. "
      "Note: Currently captures the emulated CPC display only; ImGui overlays "
      "are omitted for simplicity across all rendering modes.");

  register_command(
      "snapshot", "MEDIA", "snapshot save <path> | snapshot load <path>",
      "Manage machine snapshots",
      "Saves or loads the entire state of the emulated CPC into a .SNA file.");

  register_command(
      "record", "MEDIA",
      "record wav|ym start <path> | record avi start <path> [quality] | "
      "record wav|ym|avi stop|status",
      "Record audio or video",
      "Records the machine's output on any core (GUI, -H, UI-free).\n"
      "  wav:  the board's audio, every frame, to a WAV file.\n"
      "  ym:   the PSG registers once a frame, to a YM5 file (written at "
      "stop).\n"
      "  avi:  the machine's frame (768x544, rows doubled) as MJPEG at 50 fps "
      "with the audio; quality 1-100, default 85. Needs libjpeg.\n"
      "Replies: start -> OK | ERR <why>. stop -> OK <path> <bytes|frames>, "
      "with ' truncated=size-limit' added when the file ended at its 4 GB "
      "limit; ERR 500 write-failed: <why> (<path>) when it could not be "
      "written in full (the recording is stopped and the file left on disk "
      "either way); ERR not-recording. status -> OK idle | OK recording <path> "
      "<bytes|frames> (avi: frames=N bytes=N), with ' truncated=size-limit' "
      "or ' write-failed' once the file has stopped growing.");

  register_command(
      "frames", "MEDIA", "frames dump <pattern> <count>",
      "Dump series of frames",
      "Dumps a sequence of frames to an animated GIF (if pattern ends in .gif) "
      "or a series of PNG files. Pattern can include %d or %04d for frame "
      "numbering.");

  register_command(
      "devtools", "TOOLS", "devtools <on|off|show|hide> [name]",
      "Manage developer tools",
      "Toggles the developer tool overlay or individual debug windows.");

  register_command(
      "profile", "TOOLS",
      "profile list|current | profile load|delete <name> | "
      "profile save <name> [description]",
      "Manage configuration profiles",
      "Lists available profiles or switches the emulator to a different "
      "configuration.\n"
      "  load: applies the profile under a pause lease. When model or "
      "ram_size changes, rebuilds the machine on the main thread (same "
      "idle path as `config apply`) so mid-run switches cannot race the "
      "Z80 thread. Failed load/rebuild resumes the caller; "
      "`ERR 504 rebuild-still-running` leaves the machine paused. Refused "
      "as an `event` command: ERR 409 not-from-event.");

  register_command(
      "config", "TOOLS",
      "config get <key> | config set <key> <val> | config apply | config save",
      "Access emulator settings",
      "Reads or modifies internal emulator configuration variables.\n"
      "  Keys include model (0-3), crtc_type, ram_size, silicon_disc, "
      "kbd_layout (host keymap file; `config get kbd_layouts` lists the "
      "choices; `set` applies on the next frame, like the Settings combo), "
      "fullscreen (0|1; `set` applies on the next frame, like the View menu), "
      "window (read-only: w=<px> h=<px> scale=<idx> fullscreen=<0|1>), "
      "file (read-only: the configuration file this session loaded).\n"
      "  `set model` STAGES the change and answers 'OK (apply required)': it "
      "needs `config apply`, not the plain `reset` command -- reset resets the "
      "board and will not reload the model's ROMs. Until apply, `config get "
      "model` reports the live model plus `pending=<n>`.\n"
      "  apply: rebuild the machine with the staged settings (main-thread, "
      "drained once per frame). Refused as an `event` command:\n"
      "         ERR 409 not-from-event.\n"
      "  save:  Write the configuration to the loaded config file (see\n"
      "         `config get file`) via the autosave-on-exit path: printer/\n"
      "         scr_window/serial come from the captured intent. Runs on the\n"
      "         main thread; works in --headless too, where nothing saves\n"
      "         on its own. A staged `config set model` is NOT saved until\n"
      "         `config apply`; ram_size/m4board (apply required) are.\n"
      "         OK saved to <path> | ERR 404 no-config-file |\n"
      "         ERR 403 config-not-writable <path> |\n"
      "         ERR 500 config-save-failed <path> | ERR 504 |\n"
      "         ERR 409 not-from-event (as an `event` command).");

  register_command(
      "search", "TOOLS",
      "search hex <pattern> [--view=read|ram] | search text <string> "
      "[--view=read|ram] | search asm <instruction>",
      "Search memory",
      "Searches the 64KB address space for byte sequences or strings.\n"
      "  hex|text: honour --view=ram like mem read (ROM overlays ignored).\n"
      "  asm: always uses the CPU view (disassembles fetched instructions).");

  register_command("rom", "HARDWARE",
                   "rom list | rom load <slot> <path> | rom unload <slot> | "
                   "rom info <slot>",
                   "Manage expansion ROMs",
                   "Lists currently mapped ROMs or loads a new ROM image into "
                   "a specific slot (0-31). A ROM is up to 16K.");

  register_command(
      "asm", "TOOLS",
      "asm text <source> | asm load <path> | asm assemble | asm "
      "errors|symbols|source",
      "Z80 Assembler",
      "Enters Z80 assembly source code and assembles it into emulated memory.");

  register_command(
      "telnet", "TOOLS", "telnet status", "Text console for CPC I/O",
      "A telnet interface runs on port IPC+1 (default 6544) that captures all "
      "CPC text output "
      "(TXT_OUTPUT calls) and allows text input. Connecting returns a banner "
      "line followed by "
      "'---', then all accumulated text output since the last read.\n"
      "  The buffer drains on each read — reconnecting returns only new text "
      "since the previous connection.\n"
      "  Input bytes sent to the telnet port are fed into the CPC keyboard "
      "buffer (AutoTypeQueue).\n"
      "  ANSI escape sequences are converted to CPC special keys (arrows, DEL, "
      "ESC, TAB).\n"
      "  Preferred over screenshots for automated regression testing of "
      "text-based programs -- but assert on what the program PRINTS. This "
      "mirrors firmware OUTPUT only: injected keystrokes are never echoed "
      "back here (the line editor does not route through TXT_OUTPUT), so "
      "searching this stream for text you typed always fails no matter how "
      "well typing works.\n"
      "  Example:  nc -w 1 localhost 6544 < /dev/null",
      [](const auto& parts, const auto&) {
        if (parts.size() != 2 || parts[1] != "status")
          return std::string("ERR 400 usage: telnet status\n");
        return std::string("OK port=") + std::to_string(g_telnet.port()) +
               " client=" + (g_telnet.has_client() ? "1\n" : "0\n");
      });

  register_command(
      "serial", "HARDWARE",
      "serial status | serial send <byte> | serial send_string <text> | "
      "serial config get | serial config set <key> <value>",
      "Inspect and control the Amstrad serial interface",
      "Reports card/backend state, sends bytes or text, and reads or changes "
      "serial settings.");

  register_command(
      "disasm", "DEBUG",
      "disasm <addr> <count> [--symbols] | disasm follow <addr> | disasm refs "
      "<addr> | disasm export <start> <end> [path] [--symbols]",
      "Disassemble Z80 code",
      "Disassemble instructions, follow code flow, find cross-references, or "
      "export to .asm source.\n"
      "  <addr> <count>: Disassemble N instructions from address.\n"
      "  follow <addr>:  Recursively follow jumps/calls from entry point.\n"
      "  refs <addr>:    Find all CALL/JP/JR instructions targeting address.\n"
      "  export:         Export address range as Z80 assembly source file.");

  register_command("sym", "DEBUG",
                   "sym load <path> | sym add <addr> <name> | sym del <name> | "
                   "sym list [filter] | sym lookup <addr_or_name>",
                   "Manage symbol table",
                   "Load .sym files, add/delete symbols, list with optional "
                   "filter, or look up by address or name.");

  register_command("data", "DEBUG",
                   "data mark <start> <end> <bytes|words|text> [label] | data "
                   "clear <addr|all> | data list",
                   "Mark memory regions as data for disassembly",
                   "Marks address ranges so the disassembler formats them as "
                   "data (bytes, words or text) instead of code.");

  register_command("stack", "DEBUG", "stack [depth]", "Walk call stack",
                   "Heuristic stack walk from SP upward. Shows return "
                   "addresses with [call] markers and symbol names.\n"
                   "  Default depth: 16, max: 128.");

  register_command(
      "trace", "DEBUG",
      "trace on [buffer_size] | trace off | trace dump <path> | trace on_crash "
      "<path> | trace status | trace <n>",
      "Z80 instruction trace",
      "Ring-buffer execution trace (default 65536 entries). Records every\n"
      "retired instruction (PC + A/F/BC/DE/HL/SP + opcode) under BOTH the\n"
      "legacy core and the sub-cycle engine (engine=1).\n"
      "  on:       Enable tracing.\n"
      "  off:      Disable tracing.\n"
      "  dump:     Write trace buffer to text file.\n"
      "  on_crash: Auto-dump to file on breakpoint/watchpoint hit.\n"
      "  status:   Show active state and entry count.\n"
      "  <n>:      Step-trace (max 65536): pause, execute N instructions one\n"
      "            at a time, print one line per retired instruction — PC,\n"
      "            raw bytes, disassembly, the post-step registers with the\n"
      "            SP delta, and the 16K-slot bank map (ROMlo, ROMup, ROM<n>,\n"
      "            CART<n>, ASIC, RAM<page> = PAL page 0-7, expansion\n"
      "            bank not shown; Multiface/M4 overlays not shown). An\n"
      "            interrupt taken mid-trace is its own line: <INT IMn> or\n"
      "            <NMI>. Replies OK count=<lines>, plus truncated=1 when the\n"
      "            5 s budget ran out first. Leaves the machine stopped.\n"
      "            Breakpoints are NOT honored mid-trace (same as step in).\n"
      "            Does not touch the trace ring buffer.\n"
      "            <n> must start with a digit, + or -, or a $/#/& prefix\n"
      "            (hex after it). Otherwise 0x is hex, a leading 0 is octal\n"
      "            (010 is 8), else decimal; if that leaves characters over,\n"
      "            the whole token is re-read as bare hex (1A is 26, 1e3 is\n"
      "            0x1E3). Below 1 is bad-count.");

  register_command("timer", "DEBUG", "timer list | timer clear", "Debug timers",
                   "List debug timers with hit count, last/min/max/average "
                   "elapsed times. Clear all timers.");

  register_command("event", "DEBUG",
                   "event on <trigger> <command> | event once <trigger> "
                   "<command> | event off <id> | event list",
                   "Fire IPC commands on triggers",
                   "Register commands to auto-execute on PC match (pc=ADDR), "
                   "memory write (mem=ADDR[:VAL]), or VBL interval (vbl=N).\n"
                   "A command that waits for frames (step, wait, input key, "
                   "frames dump, config apply, ...) is refused.\n"
                   "  on:   Register persistent event.\n"
                   "  once: Register one-shot event (deleted after firing).\n"
                   "  off:  Remove event by ID.\n"
                   "  list: Show all registered events.");

  register_command("hash", "DEBUG",
                   "hash frame | hash vram | hash mem <addr> <len> | hash regs",
                   "CRC32 hashes for CI assertions",
                   "Compute CRC32 of the machine's frame, a memory range, or "
                   "packed register state.\n"
                   "frame: the canonical frame (RGB24 768x272, stride 2304), "
                   "the bytes FB_INFO\n"
                   "describes, copied between two frames; the reply names the "
                   "frame it was taken\n"
                   "after. vram: the same hash, in the one-field reply.\n"
                   "Useful for deterministic regression testing.");

  register_command(
      "autotype", "INPUT", "autotype <text> | autotype status | autotype clear",
      "Queue text for keyboard injection",
      "Types text into the CPC using AutoTypeQueue. Supports "
      "WinAPE ~KEY~ syntax (e.g. ~ENTER~, ~CLR~).\n"
      "  Everything after 'autotype ' is typed verbatim, except that ONE "
      "balanced pair of surrounding quotes or apostrophes is stripped, so "
      "`autotype |cpm~RETURN~` and `autotype '|cpm~RETURN~'` are equivalent "
      "(same rule as `input type`). An UNBALANCED leading apostrophe is kept "
      "-- that is a real BASIC comment. A literal ';' cannot appear in the "
      "text -- the IPC line parser splits on ';' for command chaining "
      "before this command ever sees it -- use ~SEMICOLON~ instead.\n"
      "  status: Show pending queue length.\n"
      "  clear:  Cancel pending input.");

  register_command(
      "status", "CORE", "status | status drives", "Emulator status summary",
      "Shows CPU state, clock speed, frame count, and paused status.\n"
      "  drives: Detailed drive info (loaded image, track position, format).");

  register_command(
      "gfx", "DEBUG",
      "gfx view <addr> <w> <h> <mode> [path] | gfx decode <hex> <mode> | gfx "
      "paint <addr> <w> <h> <mode> <x> <y> <color> | gfx palette",
      "Graphics finder and pixel tools",
      "Decode CPC pixel data at any address in Mode 0/1/2.\n"
      "  view:    Render pixel block, optionally export to BMP.\n"
      "  decode:  Decode a hex byte into pixel values for a given mode.\n"
      "  paint:   Write a pixel value at (x,y) in a pixel block.\n"
      "  palette: Show current 16-colour palette as RGBA hex.");

  register_command(
      "asic", "HARDWARE",
      "asic sprite <0-15> | asic palette | asic dma [<0-2>]",
      "Read 6128+ ASIC hardware state",
      "Query Plus Range hardware registers.\n"
      "  sprite:  Position, magnification and visibility for sprite 0-15.\n"
      "  palette: 32-colour ASIC RGB palette.\n"
      "  dma:     DMA channel transfer registers (0-2, or all).");

  register_command(
      "sdisc", "HARDWARE",
      "sdisc status | sdisc clear | sdisc save <path> | sdisc load <path>",
      "Silicon Disc (256 KB RAM disc)",
      "Manage the 256 KB battery-backed Silicon Disc in banks 4-7 (6128+ "
      "only).\n"
      "  status: Show enabled/disabled and allocation.\n"
      "  clear:  Zero all contents.\n"
      "  save/load: Persist to/from file.");

  register_command(
      "plotter", "HARDWARE",
      "plotter status | plotter export [path] | plotter clear",
      "HP-GL plotter emulation",
      "Query and control the HP 7470A plotter emulation.\n"
      "  status: Show pen position, pen up/down, selected pen, segment count.\n"
      "  export: Export current drawing to SVG (default: plotter_output.svg).\n"
      "          On failure: ERR 500 export-failed "
      "<cannot-open|write-error|machine-busy> <reason>.\n"
      "  clear:  Clear all drawn segments.");

  register_command(
      "m4", "HARDWARE",
      "m4 status | m4 ls | m4 cd <path> | m4 reset | m4 wifi [0|1] | m4 http "
      "[start|stop|status] | m4 ports | m4 port set/del <cpc> [host]",
      "M4 Board virtual filesystem & HTTP server",
      "Manage M4 Board virtual SD card backed by a host directory.\n"
      "  status: Show enabled state, open files, command count.\n"
      "  ls:     List files in current directory.\n"
      "  cd:     Change directory (path traversal protected).\n"
      "  reset:  Reset board state.\n"
      "  wifi:   Toggle network enable.");

  register_command(
      "poke", "TOOLS",
      "poke load <path> | poke list | poke apply <game> <poke|all> [value] | "
      "poke unapply <game> <poke> | poke write <addr> <val>",
      "Game cheats (.pok files)",
      "Load, apply and manage game cheats in .pok format.\n"
      "  load:    Load a .pok cheat file.\n"
      "  list:    List games and pokes with application status.\n"
      "  apply:   Apply a single poke or all pokes for a game. A poke that\n"
      "           `poke list` marks [value-required] needs a value (0-255),\n"
      "           and `all` skips it.\n"
      "  unapply: Revert a previously applied poke.\n"
      "  write:   Direct single-byte write to memory.");

  register_command(
      "session", "TOOLS",
      "session record <path> | session play <path> | session stop | session "
      "status",
      "Session recording and replay",
      "Record full emulator sessions (input + state) and play them back.\n"
      "  record: Start recording to file.\n"
      "  play:   Play back a recorded session.\n"
      "  stop:   Stop recording or playback.\n"
      "  status: Show state (idle/recording/playing), frame and event counts.");
}

void breakpoint_hit_hook(word pc, bool watchpoint, uint64_t arming_generation) {
  if (g_ipc_instance) {
    g_ipc_instance->notify_breakpoint_hit(pc, watchpoint, arming_generation);
  }
}

// Split a line on semicolons for command chaining (e.g. "pause; bp add $4000;
// run"). Trims leading/trailing whitespace from each segment. Skips empty
// segments. A ';' inside a double-quoted word does not split.
std::vector<std::string> split_semicolons(const std::string& s) {
  std::vector<std::string> out;
  size_t start = 0;
  while (start < s.size()) {
    // Trim leading whitespace from the segment -- harmless, and needed for
    // a consistent command-keyword match just below.
    size_t seg_start = start;
    while (seg_start < s.size() && ipc_args::is_blank(s[seg_start]))
      seg_start++;
    // `input type <text>` and `autotype <text>` consume the REST OF THE
    // LINE verbatim as their text argument (see their handlers: they find
    // the first space and take everything after it, with no further
    // tokenization) -- unlike every other command, whose arguments are
    // later re-split on whitespace by split_ws(), which already treats
    // trailing whitespace as insignificant. Trimming a trailing space/tab
    // here silently eats the last character of THEIR argument whenever it
    // happens to be one: `input type "hi "` loses the space before ever
    // reaching AutoTypeQueue::enqueue(), deterministically, on every call
    // (not a race -- confirmed via direct single-call repro, beads-u00m).
    bool const is_raw_text_command =
        s.compare(seg_start, 11, "input type ") == 0 ||
        s.compare(seg_start, 9, "autotype ") == 0 ||
        // A --connect frontend's own (connect_mode.cpp).
        s.compare(seg_start, 12, "remote type ") == 0;
    size_t const pos = ipc_args::command_end(s, seg_start, is_raw_text_command);
    size_t seg_end = pos;
    if (!is_raw_text_command) {
      while (seg_end > seg_start &&
             (s[seg_end - 1] == ' ' || s[seg_end - 1] == '\t'))
        seg_end--;
    }
    if (seg_end > seg_start)
      out.push_back(s.substr(seg_start, seg_end - seg_start));
    start = pos + 1;
  }
  return out;
}

std::vector<std::string> split_ws(const std::string& s) {
  return ipc_args::split_words(s);
}

// Why a command that takes a path refuses words it has no use for: a path with
// a space in it used to be cut there, and the command wrote to the wrong file.
constexpr const char* kSurplusWords =
    "ERR 400 too-many-words (put a path that has spaces in double quotes)\n";

// A word an `add` command has no meaning for: refused, not skipped, so a
// breakpoint is never armed as something other than what was typed.
std::string unknown_word(const std::string& word) {
  return "ERR 400 unknown-word '" + word + "'\n";
}
constexpr const char* kBadPassCount = "ERR 400 pass must be 0 or more\n";
constexpr const char* kEmptyCondition = "ERR 400 bad-expr: empty condition\n";

// A sector id as the disc tools print it: hex, with or without a prefix.
std::optional<uint8_t> parse_sector_id(const std::string& word) {
  std::string const digits = word.size() == 1 ? "0" + word : word;
  auto const byte_value = ipc_args::parse_hex_bytes({digits}, 0);
  if (!byte_value || byte_value->size() != 1) return std::nullopt;
  return static_cast<uint8_t>(byte_value->front());
}

// Reads the rest of `in`. False on a read error; the stream's iterators would
// throw it instead (libstdc++, for one, opens a directory and then fails).
template <typename Bytes>
bool read_rest(std::ifstream& in, Bytes& out) {
  char chunk[4096];
  while (in) {
    in.read(chunk, sizeof(chunk));
    out.insert(out.end(), chunk, chunk + in.gcount());
  }
  return !in.bad();
}

constexpr const char* kDiskNewUsage =
    "ERR 400 usage: disk new <path> [format] [sector|flux] [--force]\n";

constexpr const char* kBadHex =
    "ERR 400 bad-hex (two hex digits per byte, e.g. C3 0040 or 0xC3)\n";
constexpr const char* kBadHexPattern =
    "ERR 400 bad-hex (two hex digits per byte, ?? for any byte)\n";

std::string handle_command(const std::string& line) {
  std::call_once(g_ipc_init_once, init_command_registry);
  if (line.empty()) return "OK\n";
  auto parts = split_ws(line);
  if (parts.empty()) return "OK\n";

  try {
    const auto& cmd = parts[0];

    // A --connect frontend has no machine: it answers its own few commands
    // and refuses the rest, before anything here reaches for one.
    if (koncpc_connect_mode()) {
      if (auto reply = koncpc_connect_ipc(parts, line)) return *reply;
    }

    if (t_in_event_command && waits_for_the_machine(parts))
      return refuse_event_command(line);

    // Dispatch to registered handler if available
    auto cmd_it = g_ipc_commands.find(cmd);
    if (cmd_it != g_ipc_commands.end() && cmd_it->second.handler) {
      return cmd_it->second.handler(parts, line);
    }

    if (cmd == "help") {
      if (parts.size() > 1) {
        auto it = g_ipc_commands.find(parts[1]);
        if (it != g_ipc_commands.end()) {
          std::ostringstream oss;
          oss << "OK usage: " << it->second.usage << "\n";
          oss << "DESCRIPTION: " << it->second.description << "\n";
          if (!it->second.man_page.empty()) {
            oss << "\n" << it->second.man_page << "\n";
          }
          return oss.str();
        }
        return "ERR 404 no specific help for '" + parts[1] +
               "'. Try 'help' for the list.\n";
      }

      std::map<std::string, std::vector<std::string>> categories;
      for (const auto& [name, info] : g_ipc_commands) {
        categories[info.category].push_back(info.usage);
      }

      std::ostringstream oss;
      oss << "OK available commands (usage: help <command>):\n"
          << "  Protocol: persistent connections, ';' chains commands, "
             "'disconnect' closes.\n"
          << "  Numbers: 0x, $, &, # hex prefixes accepted (e.g. $C000, &4000, "
             "#BB5A).\n"
          << "  Paths with spaces: in double quotes (load \"My "
             "Games/a.dsk\").\n";
      static const std::vector<std::string> order = {
          "CORE", "DEBUG", "HARDWARE", "INPUT", "MEDIA", "TOOLS"};
      for (const auto& cat : order) {
        if (categories.find(cat) == categories.end()) continue;
        oss << "  " << std::setw(10) << std::left << (cat + ":") << " ";
        const auto& cmds = categories[cat];
        for (size_t i = 0; i < cmds.size(); i++) {
          oss << cmds[i] << (i == cmds.size() - 1 ? "" : ", ");
        }
        oss << "\n";
      }
      return oss.str();
    }

    if (cmd == "commands") {
      std::string resp = "OK\n";
      for (const auto& [name, info] : g_ipc_commands) {
        resp += name + "\n";
      }
      return resp;
    }

    if (cmd == "quit") {
      int code = 0;
      if (parts.size() >= 2) {
        try {
          code = parse_int(parts[1]);
        } catch (const std::exception&) {
          return "ERR 400 bad-exit-code\n";
        }
      }
      cleanExit(code, false);
      return "OK\n";  // unreachable, but satisfies return type
    }
    if (cmd == "hash" && parts.size() >= 2) {
      char buf[64];
      if (parts[1] == "frame" || parts[1] == "vram") {
        // The machine's own frame, copied between two frames (beads-0ir.1):
        // never the host surface the runner blits it into, which is scaled
        // to the window and written beside this thread.
        std::vector<uint8_t> rgb;
        kcpc::Stamp stamp;
        if (const char* why =
                frame_copy_refusal(kcpc_host_frame_copy(rgb, stamp))) {
          return std::string("ERR 503 ") + why + "\n";
        }
        uLong crc = crc32(0L, nullptr, 0);
        crc = crc32(crc, rgb.data(), static_cast<uInt>(rgb.size()));
        if (parts[1] == "vram") {
          snprintf(buf, sizeof(buf), "OK crc32=%08lX\n", crc);
          return {buf};
        }
        char reply[160];
        snprintf(reply, sizeof(reply),
                 "OK crc32=%08lX frame=%llu paused=%d width=%d height=%d "
                 "stride=%d format=rgb24\n",
                 crc, static_cast<unsigned long long>(stamp.frame),
                 stamp.paused ? 1 : 0, subcycle::kFbWidth, subcycle::kFbHeight,
                 subcycle::kFbWidth * 3);
        return {reply};
      }
      if (parts[1] == "mem" && parts.size() >= 4) {
        unsigned int addr, len;
        try {
          addr = parse_number(parts[2]);
          len = parse_number(parts[3]);
        } catch (const std::exception&) {
          return "ERR 400 bad-number\n";
        }
        len =
            std::min<unsigned int>(len, 65536);  // Clamp to full address space
        uLong crc = crc32(0L, nullptr, 0);
        // Read through direct Z80 memory (SmartWatch only, no watchpoints)
        const unsigned int CHUNK_SIZE = 4096;
        std::vector<byte> tmp(CHUNK_SIZE);
        unsigned int remaining = len;
        unsigned int current_addr = addr;

        while (remaining > 0) {
          unsigned int const chunk =
              (remaining > CHUNK_SIZE) ? CHUNK_SIZE : remaining;
          for (unsigned int i = 0; i < chunk; i++) {
            tmp[i] = z80_read_mem(static_cast<word>(current_addr + i));
          }
          crc = crc32(crc, tmp.data(), static_cast<uInt>(chunk));
          remaining -= chunk;
          current_addr += chunk;
        }

        snprintf(buf, sizeof(buf), "OK crc32=%08lX\n", crc);
        return {buf};
      }
      if (parts[1] == "regs") {
        // Pack register state and hash it
        PACK_BEGIN struct
#ifndef _MSC_VER
            __attribute__((packed))
#endif
        {
          word AF, BC, DE, HL, IX, IY, SP, PC;
          word AFx, BCx, DEx, HLx;
          byte I, R, IM, IFF1, IFF2;
        } PACK_END packed;
        t_z80regs cpu;
        if (const char* why = shown_registers(cpu))
          return std::string("ERR 503 ") + why + "\n";
        packed.AF = cpu.AF.w.l;
        packed.BC = cpu.BC.w.l;
        packed.DE = cpu.DE.w.l;
        packed.HL = cpu.HL.w.l;
        packed.IX = cpu.IX.w.l;
        packed.IY = cpu.IY.w.l;
        packed.SP = cpu.SP.w.l;
        packed.PC = cpu.PC.w.l;
        packed.AFx = cpu.AFx.w.l;
        packed.BCx = cpu.BCx.w.l;
        packed.DEx = cpu.DEx.w.l;
        packed.HLx = cpu.HLx.w.l;
        packed.I = cpu.I;
        packed.R = cpu.R;
        packed.IM = cpu.IM;
        packed.IFF1 = cpu.IFF1;
        packed.IFF2 = cpu.IFF2;
        uLong crc = crc32(0L, nullptr, 0);
        crc =
            crc32(crc, reinterpret_cast<const Bytef*>(&packed), sizeof(packed));
        snprintf(buf, sizeof(buf), "OK crc32=%08lX\n", crc);
        return {buf};
      }
      return "ERR 400 bad-args (hash frame|vram|mem|regs)\n";
    }

    if (cmd == "pause") {
      pause_until_announced();
      return ok_with_context();
    }
    if (cmd == "run") {
      if (!cpc_resume_applied()) return "ERR 409 pause-lease-held\n";
      return ok_with_context();
    }
    if (cmd == "reset") {
      // No client gets here before the machine is built (dispatch()). One
      // that is being rebuilt has up to 1 s before the reset is refused. The
      // wait holds no lease (the rebuild needs none of ours), and the check
      // under the lease below stays the one that decides.
      auto const ready_by =
          std::chrono::steady_clock::now() + std::chrono::seconds(1);
      while (!cpc_machine_ready() && !ipc_server_stopping() &&
             std::chrono::steady_clock::now() < ready_by) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      if (ipc_server_stopping()) return "ERR 503 shutting-down\n";
      CpcPauseLease lease;
      if (!lease.idle()) return z80_not_idle(lease);
      if (!cpc_machine_ready()) {
        // Still not built after the wait: nothing to reset (beads-nzhe).
        lease.restore_run_state();
        return err_with_context(409, "machine-not-ready");
      }
      emulator_reset();
      bool no_resume = false;
      for (size_t i = 1; i < parts.size(); i++) {
        if (parts[i] == "--no-resume") no_resume = true;
      }
      // `reset` promises a running machine and `reset --no-resume` a stopped
      // one, whichever it was before.
      if (no_resume) {
        lease.release_stopped();
      } else {
        lease.release_running();
      }
      return ok_with_context();
    }
    if (cmd == "repaint") {
      std::string shot_path;
      for (size_t i = 1; i < parts.size(); i++) {
        if (parts[i] == "--screenshot" && i + 1 < parts.size()) {
          if (parts.size() > i + 2) return kSurplusWords;
          shot_path = parts[i + 1];
          if (!is_safe_path(shot_path))
            return "ERR 403 path-traversal-blocked\n";
          break;
        }
      }

      {
        std::scoped_lock const lock(g_repaint_mutex);
        g_repaint_screenshot_path = shot_path;
        g_repaint_error.clear();
        g_repaint_done.store(false);
        g_repaint_pending.store(true);
      }

      // Wait for completion (with 5s timeout)
      auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (!g_repaint_done.load()) {
        if (std::chrono::steady_clock::now() > deadline) {
          return "ERR 408 timeout\n";
        }
        if (ipc_server_stopping()) return "ERR 503 shutting-down\n";
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }

      {
        std::scoped_lock const lock(g_repaint_mutex);
        if (!g_repaint_error.empty()) {
          return "ERR 500 " + g_repaint_error + "\n";
        }
      }

      return "OK\n";
    }

    if (cmd == "load") {
      if (parts.size() < 2) return "ERR 400 bad-args\n";
      const std::string& path = parts[1];
      if (parts.size() > 2) return kSurplusWords;
      if (!is_safe_path(path)) return "ERR 403 path-traversal-blocked\n";
      std::string lower = path;
      for (auto& c : lower)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      auto dot = lower.find_last_of('.');
      if (dot == std::string::npos) return "ERR 415 unsupported\n";
      std::string ext = lower.substr(dot);
      if (ext == ".zip") {
        zip::t_zip_info zip_info;
        zip_info.filename = path;
        zip_info.extensions = zip::kAllSupportedZipMediaExtensions;
        if (zip::dir(&zip_info) || zip_info.filesOffsets.empty())
          return "ERR 415 no-supported-media-in-zip\n";
        std::string inner = zip_info.filesOffsets.front().first;
        if (inner.size() < 4) return "ERR 415 no-supported-media-in-zip\n";
        ext = inner.substr(inner.size() - 4);
        for (auto& c : ext)
          c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      }
      // Every drive-A disk format, from the one list slotshandler exports:
      // .dsk/.ipf/.raw plus the flux containers .scp/.hfe/.a2r. This arm used
      // to hard-code ".dsk" alone, so `load game.hfe` returned ERR 415 even
      // though the loader handles it — the same front-door drift the drop
      // handler had.
      if (extension_in_dotted_list(drive_extensions(DRIVE::DSK_A), ext)) {
        // Hold the machine still for the load, like the .sna arm below: the
        // render thread's Disc Tools pull takes the same lease, so a load
        // interleaved with it would be listed as the outgoing disc while the
        // new one is still only queued. Fail closed like every other lease
        // holder: a lease that timed out means the Z80 thread is stuck inside
        // a frame, and swapping the medium under it would corrupt the drive.
        CpcPauseLease lease;
        if (!lease.idle()) return z80_not_idle(lease);
        int const rc = disc_insert(CPC.driveA, path);
        lease.restore_run_state();
        if (rc != 0) return "ERR 500 load-disk\n";
        // Only a load that actually happened goes on the Recent list, and it
        // goes on after the lease has restored the run state -- staging is
        // just a queue for the main thread, so it must not sit inside the
        // window where the machine is still held still.
        ipc_mru_stage(&t_CPC::mru_disks, path);
        return ok_with_context();
      }
      if (ext == ".sna") {
        CpcPauseLease lease;
        if (!lease.idle()) return z80_not_idle(lease);
        const t_slot previous = CPC.snapshot;
        CPC.snapshot.file = path;
        CPC.snapshot.zip_index = 0;
        int const rc = file_load(CPC.snapshot);
        if (rc != 0) CPC.snapshot = previous;
        lease.restore_run_state();
        if (rc != 0) return "ERR 500 load-sna\n";
        ipc_mru_stage(&t_CPC::mru_snaps, path);
        return ok_with_context();
      }
      if (ext == ".cdt" || ext == ".voc") {
        CpcPauseLease lease;
        if (!lease.idle()) return z80_not_idle(lease);
        int const rc = tape_deck_insert(CPC.tape, path);
        if (rc == 0) {
          // The loader queued the deck's half for the next frame. Give the
          // deck the tape now, so it and the block table change together.
          subcycle_bridge_apply_pending_media();
          tape_scan_blocks();
        }
        lease.restore_run_state();
        if (rc != 0) return "ERR 500 load-tape\n";
        ipc_mru_stage(&t_CPC::mru_tapes, path);
        return ok_with_context();
      }
      if (ext == ".cpr" || ext == ".xpr") {
        // Through the one function that swaps a cartridge under a built
        // machine: it holds the machine, points the board at the new image
        // and resets, as the menu and a dropped file do.
        int const rc = cpc_cartridge_insert(path);
        if (rc == ERR_Z80_NOT_IDLE) {
          return err_with_context(409, "z80-not-idle");
        }
        if (rc != 0) return "ERR 500 load-cpr\n";
        ipc_mru_stage(&t_CPC::mru_carts, path);
        return ok_with_context();
      }
      if (ext == ".bin") {
        switch (bin_load(path, 0x6000)) {
          case BinLoadResult::Ok:
            return ok_with_context();
          case BinLoadResult::NotIdle:
            return err_with_context(409, "z80-not-idle");
          case BinLoadResult::FileError:
            break;
        }
        return "ERR 500 load-bin\n";
      }
      return "ERR 415 unsupported\n";
    }
    if ((cmd == "reg" || cmd == "regs") && parts.size() >= 2 &&
        parts[1] == "set") {
      if (parts.size() < 4) return "ERR 400 bad-args\n";
      std::string reg = parts[2];
      for (auto& c : reg)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
      unsigned int value = parse_number(parts[3]);

      byte* target8 = nullptr;
      word* target16 = nullptr;
      if (reg == "A")
        target8 = &z80.AF.b.h;
      else if (reg == "F")
        target8 = &z80.AF.b.l;
      else if (reg == "B")
        target8 = &z80.BC.b.h;
      else if (reg == "C")
        target8 = &z80.BC.b.l;
      else if (reg == "D")
        target8 = &z80.DE.b.h;
      else if (reg == "E")
        target8 = &z80.DE.b.l;
      else if (reg == "H")
        target8 = &z80.HL.b.h;
      else if (reg == "L")
        target8 = &z80.HL.b.l;
      else if (reg == "I")
        target8 = &z80.I;
      else if (reg == "R")
        target8 = &z80.R;
      else if (reg == "IM")
        target8 = &z80.IM;
      else if (reg == "HALT")
        // Whether the CPU is halted is where it is in an instruction, not a
        // register: nothing carries an edit of it to the machine, so this
        // used to answer OK and change nothing (beads-gpx7). KCPC's REGS_SET
        // refuses it too (BAD_PAYLOAD).
        return "ERR 400 reg-read-only\n";
      else if (reg == "IFF1")
        target8 = &z80.IFF1;
      else if (reg == "IFF2")
        target8 = &z80.IFF2;
      else if (reg == "AF")
        target16 = &z80.AF.w.l;
      else if (reg == "BC")
        target16 = &z80.BC.w.l;
      else if (reg == "DE")
        target16 = &z80.DE.w.l;
      else if (reg == "HL")
        target16 = &z80.HL.w.l;
      else if (reg == "IX")
        target16 = &z80.IX.w.l;
      else if (reg == "IY")
        target16 = &z80.IY.w.l;
      else if (reg == "SP")
        target16 = &z80.SP.w.l;
      else if (reg == "PC")
        target16 = &z80.PC.w.l;
      else if (reg == "AF'" || reg == "AFX")
        target16 = &z80.AFx.w.l;
      else if (reg == "BC'" || reg == "BCX")
        target16 = &z80.BCx.w.l;
      else if (reg == "DE'" || reg == "DEX")
        target16 = &z80.DEx.w.l;
      else if (reg == "HL'" || reg == "HLX")
        target16 = &z80.HLx.w.l;
      else
        return "ERR 400 bad-reg\n";

      // The machine is the truth (Wave-1), so the edit goes into it -- with
      // the Z80 thread idle, not racing a frame in progress (beads-3yl2).
      CpcPauseLease lease;
      if (!lease.idle()) return z80_not_idle(lease);
      if (target8 != nullptr)
        *target8 = static_cast<byte>(value);
      else
        *target16 = static_cast<word>(value);
      subcycle_bridge_regs_to_machine();
      lease.restore_run_state();
      return ok_with_context();
    }
    if ((cmd == "reg" || cmd == "regs") && parts.size() >= 2 &&
        parts[1] == "get") {
      if (parts.size() < 3) return "ERR 400 bad-args\n";
      std::string reg = parts[2];
      for (auto& c : reg)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));

      auto out8 = [&](byte v) {
        char buf[8];
        snprintf(buf, sizeof(buf), "OK %02X\n", v);
        return std::string(buf);
      };
      auto out16 = [&](word v) {
        char buf[16];
        snprintf(buf, sizeof(buf), "OK %04X\n", v);
        return std::string(buf);
      };

      t_z80regs cpu;
      if (const char* why = shown_registers(cpu))
        return std::string("ERR 503 ") + why + "\n";
      if (reg == "A") return out8(cpu.AF.b.h);
      if (reg == "F") return out8(cpu.AF.b.l);
      if (reg == "B") return out8(cpu.BC.b.h);
      if (reg == "C") return out8(cpu.BC.b.l);
      if (reg == "D") return out8(cpu.DE.b.h);
      if (reg == "E") return out8(cpu.DE.b.l);
      if (reg == "H") return out8(cpu.HL.b.h);
      if (reg == "L") return out8(cpu.HL.b.l);
      if (reg == "I") return out8(cpu.I);
      if (reg == "R") return out8(cpu.R);
      if (reg == "IM") return out8(cpu.IM);
      if (reg == "HALT") return out8(cpu.HALT);
      if (reg == "IFF1") return out8(cpu.IFF1);
      if (reg == "IFF2") return out8(cpu.IFF2);
      if (reg == "AF") return out16(cpu.AF.w.l);
      if (reg == "BC") return out16(cpu.BC.w.l);
      if (reg == "DE") return out16(cpu.DE.w.l);
      if (reg == "HL") return out16(cpu.HL.w.l);
      if (reg == "IX") return out16(cpu.IX.w.l);
      if (reg == "IY") return out16(cpu.IY.w.l);
      if (reg == "SP") return out16(cpu.SP.w.l);
      if (reg == "PC") return out16(cpu.PC.w.l);
      if (reg == "AF'" || reg == "AFX") return out16(cpu.AFx.w.l);
      if (reg == "BC'" || reg == "BCX") return out16(cpu.BCx.w.l);
      if (reg == "DE'" || reg == "DEX") return out16(cpu.DEx.w.l);
      if (reg == "HL'" || reg == "HLX") return out16(cpu.HLx.w.l);

      return "ERR 400 bad-reg\n";
    }
    if ((cmd == "reg" || cmd == "regs") && parts.size() >= 2 &&
        parts[1] == "crtc") {
      // regs crtc → CRTC 6845 registers + internal counters
      ChipViews view;
      if (const char* why = shown_chips(view))
        return std::string("ERR 503 ") + why + "\n";
      std::ostringstream resp;
      resp << "OK";
      for (int i = 0; i < 18; i++) {
        char buf[16];
        snprintf(buf, sizeof(buf), " R%d=%02X", i, view.crtc.registers[i]);
        resp << buf;
      }
      char buf[128];
      // R52 is the Gate Array's 6-bit HSYNC line counter (gate_array.h), the
      // one a raster effect is timed against.  It used to report CRTC.reg5 --
      // the vertical-adjust register, already printed above as R5 -- so the
      // field a rupture is debugged with named one register and showed
      // another.  SL stays CRTC.sl_count, the frame scanline.
      snprintf(buf, sizeof(buf),
               " VCC=%02X VLC=%02X HCC=%02X HSC=%02X VSC=%02X VMA=%04X "
               "R52=%02X SL=%02X",
               view.crtc.line_count, view.crtc.raster_count,
               view.crtc.char_count, view.crtc.hsw_count, view.crtc.vsw_count,
               view.crtc.addr, view.ga.sl_count, view.crtc.sl_count);
      resp << buf << "\n";
      return resp.str();
    }
    if ((cmd == "reg" || cmd == "regs") && parts.size() >= 2 &&
        parts[1] == "ga") {
      // regs ga → Gate Array state
      ChipViews view;
      if (const char* why = shown_chips(view))
        return std::string("ERR 503 ") + why + "\n";
      std::ostringstream resp;
      resp << "OK";
      char buf[64];
      snprintf(buf, sizeof(buf), " MODE=%u PEN=%02X", view.ga.scr_mode,
               view.ga.pen);
      resp << buf;
      for (int i = 0; i < 17; i++) {
        snprintf(buf, sizeof(buf), " INK%d=%02X", i, view.ga.ink_values[i]);
        resp << buf;
      }
      // INT_DELAY is the Gate Array's hs_count, the HSYNC countdown after a
      // VSYNC. It used to print GateArray.int_delay, a field nothing has
      // written since the Devices took over: always 00.
      snprintf(buf, sizeof(buf),
               " ROM_CFG=%02X RAM_CFG=%02X SL=%02X INT_DELAY=%02X",
               view.ga.ROM_config, view.ga.RAM_config, view.ga.sl_count,
               view.ga.hs_count & 0xFFU);
      resp << buf << "\n";
      return resp.str();
    }
    if ((cmd == "reg" || cmd == "regs") && parts.size() >= 2 &&
        parts[1] == "psg") {
      // regs psg → AY-3-8912 registers
      ChipViews view;
      if (const char* why = shown_chips(view))
        return std::string("ERR 503 ") + why + "\n";
      std::ostringstream resp;
      resp << "OK";
      char buf[32];
      for (int i = 0; i < 16; i++) {
        snprintf(buf, sizeof(buf), " R%d=%02X", i,
                 view.psg.RegisterAY.Index[i]);
        resp << buf;
      }
      snprintf(buf, sizeof(buf), " SELECT=%02X CONTROL=%02X",
               view.psg.reg_select, view.psg.control);
      resp << buf << "\n";
      return resp.str();
    }
    if ((cmd == "reg" || cmd == "regs") && parts.size() >= 2 &&
        parts[1] == "asic") {
      if (parts.size() >= 3 && parts[2] == "dma") {
        return asic_reply(asic_dump_dma);
      }
      if (parts.size() >= 3 && parts[2] == "sprites") {
        return asic_reply(asic_dump_sprites);
      }
      if (parts.size() >= 3 && parts[2] == "interrupts") {
        return asic_reply(asic_dump_interrupts);
      }
      if (parts.size() >= 3 && parts[2] == "palette") {
        return asic_reply(asic_dump_palette);
      }
      // regs asic → full ASIC state dump
      return asic_reply(asic_dump_all);
    }
    if (cmd == "reg")
      return "ERR 400 usage: reg (get|set|crtc|ga|psg|asic) ...\n";
    // Top-level "asic" commands for detailed views
    if (cmd == "asic" && parts.size() >= 2) {
      if (parts[1] == "sprite") {
        if (parts.size() < 3) return "ERR 400 bad-args (asic sprite <0-15>)\n";
        int idx = 0;
        try {
          idx = parse_int(parts[2]);
        } catch (const std::exception&) {
          return "ERR 400 bad-args (asic sprite <0-15>)\n";
        }
        if (idx < 0 || idx > 15)
          return "ERR 400 sprite index out of range (0-15)\n";
        return asic_reply([idx] { return asic_dump_sprite(idx); });
      }
      if (parts[1] == "palette") {
        return asic_reply(asic_dump_palette);
      }
      if (parts[1] == "dma") {
        if (parts.size() >= 3) {
          int ch = 0;
          try {
            ch = parse_int(parts[2]);
          } catch (const std::exception&) {
            return "ERR 400 bad-args (asic dma <0-2>)\n";
          }
          if (ch < 0 || ch > 2)
            return "ERR 400 DMA channel out of range (0-2)\n";
          return asic_reply([ch] { return asic_dump_dma_channel(ch); });
        }
        return asic_reply(asic_dump_dma);
      }
      return "ERR 400 bad-args (asic sprite|palette|dma)\n";
    }
    if (cmd == "regs") {
      t_z80regs cpu;
      if (const char* why = shown_registers(cpu))
        return std::string("ERR 503 ") + why + "\n";
      char out[256];
      snprintf(out, sizeof(out),
               "OK A=%02X F=%02X B=%02X C=%02X D=%02X E=%02X H=%02X L=%02X "
               "IX=%04X IY=%04X SP=%04X PC=%04X IM=%u HALT=%u\n",
               cpu.AF.b.h, cpu.AF.b.l, cpu.BC.b.h, cpu.BC.b.l, cpu.DE.b.h,
               cpu.DE.b.l, cpu.HL.b.h, cpu.HL.b.l, cpu.IX.w.l, cpu.IY.w.l,
               cpu.SP.w.l, cpu.PC.w.l, cpu.IM, cpu.HALT);
      return {out};
    }
    if (cmd == "screenshot") {
      if (parts.size() >= 3 && parts[1] == "window") {
#ifndef KONCPC_SDL
        // The SDL-free build has no window to photograph; `screenshot <path>`
        // writes the CPC frame.
        return "ERR 503 no-window\n";
#else
        if (parts.size() > 3) return kSurplusWords;
        const std::string& path = parts[2];
        if (g_headless) return "ERR 503 no-window\n";
        // Force z80_execute to return so the main loop can render a frame.
        // Under a lease: the machine is borrowed, not stopped, and goes back
        // to what it was even with another actor's lease overlapping.
        z80_stop_requested.store(true, std::memory_order_relaxed);
        CpcPauseLease lease(CpcPauseLeaseMode::PauseOnly);
        std::uint64_t const before = video_window_screenshots_taken();
        video_request_window_screenshot(path);
        // Wait (up to 5 seconds) for the render thread to have served it. The
        // file alone says nothing: it may be an earlier one, or half written.
        auto const deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(5);
        std::string reply = "ERR 504 timeout\n";
        while (std::chrono::steady_clock::now() < deadline) {
          if (video_window_screenshots_taken() != before) {
            reply = video_window_screenshot_written()
                        ? "OK\n"
                        : "ERR 500 write-failed\n";
            break;
          }
          if (ipc_server_stopping()) {
            reply = "ERR 503 shutting-down\n";
            break;
          }
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        lease.restore_run_state();
        return reply;
#endif
      }
      if (parts.size() >= 2) {
        if (parts.size() > 2) return kSurplusWords;
        kcpc::Status const saved = dumpScreenTo(parts[1]);
        if (saved == kcpc::Status::kInternal) return "ERR 500 write-failed\n";
        if (const char* why = frame_copy_refusal(saved)) {
          return std::string("ERR 503 ") + why + "\n";
        }
        return "OK\n";
      }
      dumpScreen();
      return "OK\n";
    }
    if (cmd == "cart") {
      if (parts.size() != 2 || parts[1] != "status")
        return "ERR 400 bad-args\n";
      // Both halves of the reply under one lease, so no frame — and no
      // cartridge load, which takes a lease of its own — runs while they are
      // read and the pair cannot mix. Copy under the lease, format after it
      // lets go.
      CpcPauseLease lease;
      if (!lease.idle()) return z80_not_idle(lease);
      int block = 0;
      int banks = 0;
      if (const subcycle::Machine* mach = subcycle_bridge_machine()) {
        const Device* mem = mach->memory();
        block = mem_cart_block(mem);
        banks = mem_cart_banks(mem);
      }
      // What the host last put in the port: a leaf lock, taken in the same
      // lease-then-notes order the loaders take.
      MediaState const held = media_state(MediaSlot::Cartridge);
      lease.restore_run_state();
      // The wire field is a u8; the loaders cap the image at 96 pages, but
      // mem_load_cartridge is public and computes bytes/16K unbounded.
      banks = banks > 255 ? 255 : banks;
      std::ostringstream os;
      os << "OK present=" << (held.present ? 1 : 0) << " block=" << block
         << " banks=" << banks << " file=" << quoted_path(held.path) << "\n";
      return os.str();
    }
    if (cmd == "tape") {
      if (parts.size() < 2) return "ERR 400 bad-args\n";
      subcycle::Machine* mach = subcycle_bridge_machine();
      if (parts[1] == "play") {
        CPC.tape_play_button = 0x10;
        return ok_with_context();
      }
      if (parts[1] == "stop") {
        CPC.tape_play_button = 0;
        return ok_with_context();
      }
      if (parts[1] == "rewind") {
        // The deck is live wiring: moved only while nothing clocks it.
        CpcPauseLease lease;
        if (!lease.idle()) return z80_not_idle(lease);
        if (mach) mach->tape_rewind_deck();
        lease.restore_run_state();
        return ok_with_context();
      }
      if (parts[1] == "eject") {
        // Through the loader's eject, like the File menu: the host's copy of
        // the tape goes with the deck's, and the change is announced. It
        // only queues the deck's half for the next frame; apply it now, with
        // the Z80 idle, as `disk eject` does.
        CpcPauseLease lease;
        if (!lease.idle()) return z80_not_idle(lease);
        tape_eject();
        subcycle_bridge_apply_pending_media();
        CPC.tape.file = "";
        lease.restore_run_state();
        return ok_with_context();
      }
      if (parts[1] == "seek" && parts.size() >= 3) {
        // tape seek <block> — jump the deck to the Nth scanned block
        // (engine=1); the deck walks its own cdt to the ordinal. Applied on the
        // Z80 thread at the frame boundary. Range-checked against the host
        // block table.
        if (!mach) return "ERR 409 subcycle-engine-only\n";
        if (g_host_tape.block_offsets.empty()) return "ERR 409 no-tape\n";
        try {
          const int blk = std::stoi(parts[2]);
          const int nblk = static_cast<int>(g_host_tape.block_offsets.size());
          if (blk < 0 || blk >= nblk) return "ERR 400 block-out-of-range\n";
          subcycle_bridge_request_tape_seek(static_cast<uint32_t>(blk));
          return ok_with_context();
        } catch (const std::invalid_argument&) {
          return "ERR 400 bad-args\n";
        } catch (const std::out_of_range&) {
          return "ERR 400 bad-args\n";
        }
      }
      if (parts[1] == "status") {
        std::ostringstream os;
        os << "OK play=" << (CPC.tape_play_button ? 1 : 0);
        if (mach) {
          TapeRegs tr{};
          tape_peek(mach->tape(), &tr);
          os << " attached=" << static_cast<int>(tr.attached)
             << " motor=" << static_cast<int>(tr.motor)
             << " level=" << static_cast<int>(tr.level) << " block=" << tr.block
             << " pos=" << tr.pos
             << " linein=" << static_cast<int>(tr.line_mode)
             << " lineout=" << (tape_line_out_active() ? 1 : 0)
             << " error=" << static_cast<int>(tr.error);
        }
        // Loaded cassette path (CPC.tape.file). Printed outside the `mach`
        // gate so it reports under either engine. Trailing field: existing
        // parsers keyed to the front of the line are unaffected.
        os << " file=\"" << CPC.tape.file << "\"";
        os << "\n";
        return os.str();
      }
      if (parts[1] == "volume") {
        // tape volume [<0-100>] — level of the tape data monitor ("screech");
        // no arg reports. Persists via [sound] tape_data_volume.
        if (parts.size() >= 3) {
          try {
            int vol = std::stoi(parts[2]);
            // NOLINTNEXTLINE(readability-avoid-nested-conditional-operator):
            // nested conditional kept intentionally; no clang-tidy auto-fix
            vol = vol < 0 ? 0 : (vol > 100 ? 100 : vol);
            tape_line_out_set_volume(vol / 100.0f);
          } catch (const std::invalid_argument&) {
            return "ERR 400 bad-args\n";
          } catch (const std::out_of_range&) {
            return "ERR 400 bad-args\n";
          }
        }
        std::ostringstream os;
        os << "OK volume="
           << static_cast<int>((tape_line_out_volume() * 100.0f) + 0.5f)
           << "\n";
        return os.str();
      }
      // The frame runner feeds both streams at the end of every frame, so they
      // are opened and closed only while it is idle.
      if (parts[1] == "lineout" && parts.size() >= 3) {
        if (!mach) return "ERR 409 subcycle-engine-only\n";
        if (parts[2] == "off") {
          CpcPauseLease lease;
          if (!lease.idle()) return z80_not_idle(lease);
          tape_line_out_disarm(*mach);
          lease.restore_run_state();
          return "OK\n";
        }
        if (parts[2] == "on") {
          // tape lineout on [left|right] [rdata|wdata] — opt-in, soft-ramped,
          // auto-disarmed on any audio device change (cable-swap guard).
          int ch = 0;
          bool src_rdata = true;
          for (size_t i = 3; i < parts.size(); i++) {
            if (parts[i] == "right")
              ch = 1;
            else if (parts[i] == "left")
              ch = 0;
            else if (parts[i] == "wdata")
              src_rdata = false;
            else if (parts[i] == "rdata")
              src_rdata = true;
          }
          CpcPauseLease lease;
          if (!lease.idle()) return z80_not_idle(lease);
          bool const armed = tape_line_out_arm(*mach, ch, src_rdata);
          lease.restore_run_state();
          return armed ? "OK ramping\n" : "ERR 503 no-playback-device\n";
        }
      }
      if (parts[1] == "linein" && parts.size() >= 3) {
        if (!mach) return "ERR 409 subcycle-engine-only\n";
        if (parts[2] == "off") {
          CpcPauseLease lease;
          if (!lease.idle()) return z80_not_idle(lease);
          tape_line_in_stop();
          mach->tape_line_in(false);
          lease.restore_run_state();
          return "OK\n";
        }
        if (parts[2] == "on") {
          int ch = 0;
          if (parts.size() >= 4)
            // NOLINTNEXTLINE(readability-avoid-nested-conditional-operator):
            // nested conditional kept intentionally; no clang-tidy auto-fix
            ch = parts[3] == "right" ? 1 : parts[3] == "mix" ? 2 : 0;
          CpcPauseLease lease;
          if (!lease.idle()) return z80_not_idle(lease);
          bool const started = tape_line_in_start(ch);
          if (started) mach->tape_line_in(true);
          lease.restore_run_state();
          return started ? "OK\n" : "ERR 503 no-recording-device\n";
        }
      }
      return "ERR 400 bad-args\n";
    }
    if (cmd == "devtools") {
      IUiHost& ui = ui_host();
      // A build or run without the debugger UI says so rather than
      // answering OK for a window nobody will ever see.
      if (!ui.has_debugger_ui()) return "ERR 503 no-ui\n";
      if (parts.size() == 1) {
        ui.set_debugger_visible(true);
        return "OK\n";
      }
      if (parts.size() == 2 && (parts[1] == "on" || parts[1] == "off")) {
        ui.set_debugger_visible(parts[1] == "on");
        return "OK\n";
      }
      if (parts.size() >= 3 && (parts[1] == "show" || parts[1] == "hide")) {
        if (!ui.set_debugger_window_open(parts[2], parts[1] == "show")) {
          return "ERR 404 unknown window\n";
        }
        return "OK\n";
      }
      return "ERR 400 usage: devtools (on|off|show|hide) [name]\n";
    }
    if (cmd == "snapshot" && parts.size() >= 2) {
      if (parts[1] == "save") {
        if (parts.size() < 3) return "ERR 400 bad-args\n";
        if (parts.size() > 3) return kSurplusWords;
        if (!is_safe_path(parts[2])) return "ERR 403 path-traversal-blocked\n";
        CpcPauseLease lease;
        if (!lease.idle()) return z80_not_idle(lease);
        int const rc = snapshot_save(parts[2]);
        lease.restore_run_state();
        return rc == 0 ? ok_with_context() : "ERR 500 snapshot-save\n";
      }
      if (parts[1] == "load") {
        if (parts.size() < 3) return "ERR 400 bad-args\n";
        if (parts.size() > 3) return kSurplusWords;
        if (!is_safe_path(parts[2])) return "ERR 403 path-traversal-blocked\n";
        CpcPauseLease lease;
        if (!lease.idle()) return z80_not_idle(lease);
        int const rc = snapshot_load(parts[2]);
        lease.restore_run_state();
        if (rc != 0) return "ERR 500 snapshot-load\n";
        ipc_mru_stage(&t_CPC::mru_snaps, parts[2]);
        return ok_with_context();
      }
    }
    if (cmd == "snapshot")
      return "ERR 400 usage: snapshot (save|load) <path>\n";
    if (cmd == "mem" && parts.size() >= 4 && parts[1] == "read") {
      // mem read <addr> <len> [--view=read|write] [--bank=N] [ascii]
      unsigned int const addr = parse_number(parts[2]);
      unsigned int const len = parse_number(parts[3]);
      // Addresses wrap at 64K, so a huge len only means a huge reply: cap it
      // (4 MiB keeps the multi-MB streaming reply working but bounds the
      // single-threaded server) — 0xFFFFFFFF used to ask for a ~12 GB
      // ostringstream (beads-nzhe review r3 DoS).
      if (len > 0x400000) return "ERR 400 len exceeds 4M\n";
      bool with_ascii = false;
      int view_mode = 0;  // 0=read(default), 1=write
      int raw_bank = -1;  // -1=not set
      for (size_t pi = 4; pi < parts.size(); pi++) {
        if (parts[pi] == "ascii") {
          with_ascii = true;
        } else if (parts[pi].rfind("--view=", 0) == 0) {
          std::string const v = parts[pi].substr(7);
          // "ram" is the honest name for the write-bank view: the banked RAM
          // byte with ROM overlays ignored. Anyone peeking a game variable
          // wants this — the default "read" view returns the firmware byte
          // whenever a ROM is paged over the address, so a variable under the
          // lower ROM appears to flicker as the OS banks ROM in and out.
          if (v == "write" || v == "ram")
            view_mode = 1;
          else if (v != "read")
            return "ERR 400 bad-view (read|ram)\n";
        } else if (parts[pi].rfind("--bank=", 0) == 0) {
          raw_bank = parse_int(parts[pi].substr(7));
        }
      }
      std::ostringstream resp;
      resp << "OK ";
      std::string ascii_str;
      for (unsigned int i = 0; i < len; i++) {
        byte v;
        if (raw_bank >= 0) {
          v = z80_read_mem_raw_bank(static_cast<word>(addr + i), raw_bank);
        } else if (view_mode == 1) {
          v = z80_read_mem_via_write_bank(static_cast<word>(addr + i));
        } else {
          v = z80_read_mem(static_cast<word>(addr + i));
        }
        resp << std::hex << std::uppercase << std::setfill('0') << std::setw(2)
             << static_cast<int>(v);
        if (with_ascii) {
          char const c = (v >= 32 && v <= 126) ? static_cast<char>(v) : '.';
          ascii_str.push_back(c);
          if ((i + 1) % 16 == 0) {
            resp << " |" << ascii_str << "| ";
            ascii_str.clear();
          }
        }
      }
      if (!ascii_str.empty()) {
        resp << " |" << ascii_str << "|";
      }
      resp << "\n";
      return resp.str();
    }
    if (cmd == "mem" && parts.size() >= 4 && parts[1] == "write") {
      // mem write <addr> <hexbytes...>
      unsigned int const addr = parse_number(parts[2]);
      auto const hex = ipc_args::parse_hex_bytes(parts, 3);
      if (!hex) return kBadHex;
      std::vector<byte> const bytes(hex->begin(), hex->end());
      // One change, never beside a running frame or a rebuild (beads-nlho).
      if (!kcpc_host_write_machine(bytes.size(), [&] {
            for (size_t i = 0; i < bytes.size(); i++)
              z80_write_mem(static_cast<word>(addr + i), bytes[i]);
          }))
        return err_with_context(409, "z80-not-idle");
      ui_host().debugger_memory_changed();
      return ok_with_context();
    }
    if (cmd == "mem" && parts.size() >= 5 && parts[1] == "fill") {
      // mem fill <addr> <len> <hex-pattern>
      unsigned int const addr = parse_number(parts[2]);
      unsigned int const len = parse_number(parts[3]);
      if (len > 0x10000) return "ERR 400 len exceeds 64K\n";
      auto const hex = ipc_args::parse_hex_bytes(parts, 4);
      if (!hex) return kBadHex;
      std::vector<byte> const pattern(hex->begin(), hex->end());
      if (!kcpc_host_write_machine(len, [&] {
            for (unsigned int i = 0; i < len; i++)
              z80_write_mem(static_cast<word>(addr + i),
                            pattern[i % pattern.size()]);
          }))
        return err_with_context(409, "z80-not-idle");
      ui_host().debugger_memory_changed();
      return ok_with_context();
    }
    if (cmd == "mem" && parts.size() >= 5 && parts[1] == "compare") {
      // mem compare <addr1> <addr2> <len> [--view=read|ram]
      // Same ROM-overlay hazard as mem read / search: comparing a game
      // variable under a paged-in ROM against a reference buffer must use
      // --view=ram or both sides read firmware bytes.
      unsigned int const addr1 = parse_number(parts[2]);
      unsigned int const addr2 = parse_number(parts[3]);
      unsigned int const len = parse_number(parts[4]);
      if (len > 0x10000) return "ERR 400 len exceeds 64K\n";
      bool compare_ram_view = false;
      for (size_t pi = 5; pi < parts.size(); pi++) {
        if (parts[pi].rfind("--view=", 0) == 0) {
          std::string const v = parts[pi].substr(7);
          if (v == "write" || v == "ram")
            compare_ram_view = true;
          else if (v != "read")
            return "ERR 400 bad-view (read|ram)\n";
        } else {
          return "ERR 400 usage: mem compare <addr1> <addr2> <len> "
                 "[--view=read|ram]\n";
        }
      }
      int diff_count = 0;
      std::string diffs;
      auto const peek = [compare_ram_view](word a) {
        return compare_ram_view ? z80_read_mem_via_write_bank(a)
                                : z80_read_mem(a);
      };
      for (unsigned int i = 0; i < len; i++) {
        byte const v1 = peek(static_cast<word>(addr1 + i));
        byte const v2 = peek(static_cast<word>(addr2 + i));
        if (v1 != v2) {
          diff_count++;
          if (diff_count <= 64) {
            char buf[32];
            snprintf(buf, sizeof(buf), " %04X:%02X:%02X", (addr1 + i), v1, v2);
            diffs += buf;
          }
        }
      }
      return "OK diffs=" + std::to_string(diff_count) + diffs + "\n";
    }
    if (cmd == "mem" && parts.size() >= 4 && parts[1] == "cpu-read") {
      // mem cpu-read <addr> <len> — reads through CPU memory map
      // (SmartWatch/ROM banking) but does NOT trigger watchpoints or IPC
      // events.
      try {
        unsigned int const addr = parse_number(parts[2]);
        unsigned int const len = parse_number(parts[3]);
        if (len > 0x10000) return "ERR 400 len exceeds 64K\n";
        std::ostringstream resp;
        resp << "OK ";
        for (unsigned int i = 0; i < len; i++) {
          byte const v = z80_cpu_read_mem(static_cast<word>(addr + i));
          resp << std::hex << std::uppercase << std::setfill('0')
               << std::setw(2) << static_cast<int>(v);
        }
        resp << "\n";
        return resp.str();
      } catch (const std::exception&) {
        return "ERR 400 bad-number\n";
      }
    }
    if (cmd == "mem" && parts.size() >= 4 && parts[1] == "cpu-write") {
      // mem cpu-write <addr> <hexbytes...> — writes through CPU memory map
      // but does NOT trigger watchpoints or IPC mem-write events.
      try {
        unsigned int const addr = parse_number(parts[2]);
        auto const hex = ipc_args::parse_hex_bytes(parts, 3);
        if (!hex) return kBadHex;
        if (hex->size() > 0x10000) return "ERR 400 len exceeds 64K\n";
        std::vector<byte> const bytes(hex->begin(), hex->end());
        if (!kcpc_host_write_machine(bytes.size(), [&] {
              for (size_t i = 0; i < bytes.size(); i++)
                z80_cpu_write_mem(static_cast<word>(addr + i), bytes[i]);
            }))
          return err_with_context(409, "z80-not-idle");
        return "OK\n";
      } catch (const std::exception&) {
        return "ERR 400 bad-number\n";
      }
    }
    if (cmd == "disasm" && parts.size() >= 2) {
      // disasm follow <addr> — recursive disassembly following jumps
      if (parts[1] == "follow" && parts.size() >= 3) {
        // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
        // mutated (out-param/compound-assign/loop/reference)
        unsigned int addr = parse_number(parts[2]);
        std::vector<word> const eps = {static_cast<word>(addr)};
        DisassembledCode const code = disassemble(eps);
        std::ostringstream resp;
        resp << "OK count=" << code.lines.size() << "\n";
        for (const auto& line : code.lines) {
          std::string const sym = g_symfile.lookupAddr(line.address_);
          if (!sym.empty()) resp << sym << ":\n";
          resp << line << "\n";
        }
        return resp.str();
      }
      // disasm refs <addr> — cross-reference search
      if (parts[1] == "refs" && parts.size() >= 3) {
        unsigned int const target = parse_number(parts[2]);
        std::ostringstream resp;
        resp << "OK";
        int found = 0;
        // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
        // mutated (out-param/compound-assign/loop/reference)
        DisassembledCode dummy;
        std::vector<dword> dummy_eps;
        for (unsigned int addr = 0; addr <= 0xFFFF && found < 100;) {
          auto line = disassemble_one(addr, dummy, dummy_eps);
          if (line.ref_address_ == static_cast<word>(target) &&
              !line.ref_address_string_.empty()) {
            char buf[8];
            snprintf(buf, sizeof(buf), " %04X", addr);
            resp << buf;
            found++;
          }
          addr += line.Size();
        }
        resp << "\n";
        return resp.str();
      }
      // disasm export <start> <end> [path] [--symbols]
      // Exports memory range as assembler source (.asm)
      if (parts[1] == "export" && parts.size() >= 4) {
        unsigned int start_addr, end_addr;
        try {
          start_addr = parse_number(parts[2]);
          end_addr = parse_number(parts[3]);
        } catch (const std::exception&) {
          return "ERR 400 bad-address\n";
        }
        if (start_addr > 0xFFFF || end_addr > 0xFFFF || start_addr > end_addr)
          return "ERR 400 bad-range\n";

        std::string path;
        bool with_symbols = false;
        for (size_t pi = 4; pi < parts.size(); pi++) {
          if (parts[pi] == "--symbols")
            with_symbols = true;
          else if (path.empty())
            path = parts[pi];
          else
            return kSurplusWords;
        }

        std::ostringstream oss;
        char buf[32];
        snprintf(buf, sizeof(buf), "$%04X", start_addr);
        oss << "; Disassembly export from konCePCja\n";
        oss << "org " << buf << "\n\n";

        // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
        // mutated (out-param/compound-assign/loop/reference)
        DisassembledCode code;
        std::vector<dword> entry_points;
        word pos = static_cast<word>(start_addr);
        word const end_pos = static_cast<word>(end_addr);

        while (pos <= end_pos) {
          // Emit symbol label if present
          if (with_symbols) {
            std::string const sym = g_symfile.lookupAddr(pos);
            if (!sym.empty()) oss << sym << ":\n";
          }

          // Check data areas first
          std::optional<DataArea> const da = g_data_areas.find(pos);
          if (da) {
            int const remaining =
                static_cast<int>(da->end) - static_cast<int>(pos) + 1;
            int const max_bytes = (da->type == DataType::TEXT) ? 64 : 8;
            int buf_len = std::min(remaining, max_bytes);
            // Don't exceed end of export range
            if (pos + buf_len - 1 > end_pos) buf_len = end_pos - pos + 1;
            std::vector<uint8_t> membuf(buf_len);
            for (int mi = 0; mi < buf_len; mi++) {
              membuf[mi] = z80_read_mem(static_cast<word>(pos + mi));
            }
            int line_bytes = 0;
            std::string const formatted = DataAreaManager::format_area(
                *da, pos, membuf.data(), membuf.size(), &line_bytes);
            oss << "  " << formatted;
            // Add hex comment
            oss << "  ; ";
            snprintf(buf, sizeof(buf), "%04X:", static_cast<unsigned>(pos));
            oss << buf;
            for (int mi = 0; mi < line_bytes && mi < 8; mi++) {
              snprintf(buf, sizeof(buf), " %02X", membuf[mi]);
              oss << buf;
            }
            oss << "\n";
            if (line_bytes == 0) line_bytes = 1;
            // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable
            // is mutated (out-param/compound-assign/loop/reference)
            unsigned int next = static_cast<unsigned int>(pos) + line_bytes;
            if (next > 0xFFFF || next > end_addr + 1u) break;
            pos = static_cast<word>(next);
          } else {
            auto line = disassemble_one(pos, code, entry_points);
            code.lines.insert(line);
            std::string instr = disassembled_source(line);
            // Replace hex refs with symbol names if requested
            if (with_symbols && !line.ref_address_string_.empty()) {
              std::string const sym = g_symfile.lookupAddr(line.ref_address_);
              if (!sym.empty()) {
                auto ref_pos = instr.find(line.ref_address_string_);
                if (ref_pos != std::string::npos) {
                  instr.replace(ref_pos, line.ref_address_string_.size(), sym);
                }
              }
            }
            oss << "  " << instr;
            // Add hex byte comment
            oss << "  ; ";
            snprintf(buf, sizeof(buf), "%04X:", static_cast<unsigned>(pos));
            oss << buf;
            int const sz = line.Size();
            for (int bi = 0; bi < sz; bi++) {
              snprintf(buf, sizeof(buf), " %02X",
                       z80_read_mem(static_cast<word>(pos + bi)));
              oss << buf;
            }
            oss << "\n";
            unsigned int const next =
                static_cast<unsigned int>(pos) + line.Size();
            if (next > 0xFFFF || next > end_addr + 1u) break;
            pos = static_cast<word>(next);
          }
        }

        std::string const result = oss.str();
        if (!path.empty()) {
          // Reject path traversal
          for (const auto& comp : std::filesystem::path(path)) {
            if (comp == "..") return "ERR 403 path-traversal\n";
          }
          std::ofstream f(path);
          if (!f) return "ERR 500 cannot-write " + path + "\n";
          f << result;
          f.close();
          if (!f) return "ERR 500 write-failed " + path + "\n";
          snprintf(buf, sizeof(buf), "%u",
                   static_cast<unsigned>(result.size()));
          return std::string("OK written ") + buf + " bytes to " + path + "\n";
        }
        return "OK\n" + result;
      }
      // disasm <addr> <count> [--symbols]
      if (parts.size() >= 3) {
        unsigned int addr;
        int count;
        try {
          addr = parse_number(parts[1]);
          count = parse_int(parts[2]);
        } catch (const std::exception&) {
          return "ERR 400 bad-address\n";
        }
        if (count < 0) return "ERR 400 bad-args\n";
        // Cap like mem fill/compare: one line used to be able to make the
        // single-threaded server disassemble ~2^31 instructions into one
        // ostringstream (hang/OOM; beads-nzhe review r4).
        if (count > 0x10000) return "ERR 400 count exceeds 64K\n";
        bool with_symbols = false;
        for (size_t pi = 3; pi < parts.size(); pi++) {
          if (parts[pi] == "--symbols") with_symbols = true;
        }
        std::ostringstream resp;
        resp << "OK\n";
        // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
        // mutated (out-param/compound-assign/loop/reference)
        DisassembledCode code;
        std::vector<dword> entry_points;
        word pos = static_cast<word>(addr);
        for (int i = 0; i < count; i++) {
          if (with_symbols) {
            std::string const sym = g_symfile.lookupAddr(pos);
            if (!sym.empty()) resp << sym << ":\n";
          }
          // Check if this address is in a data area
          std::optional<DataArea> const da = g_data_areas.find(pos);
          if (da) {
            // Read only the bytes needed for this line from emulated memory
            int const remaining =
                static_cast<int>(da->end) - static_cast<int>(pos) + 1;
            int const max_bytes = (da->type == DataType::TEXT) ? 64 : 8;
            int const buf_len = std::min(remaining, max_bytes);
            std::vector<uint8_t> membuf(buf_len);
            for (int mi = 0; mi < buf_len; mi++) {
              membuf[mi] = z80_read_mem(static_cast<word>(pos + mi));
            }
            int line_bytes = 0;
            std::string const formatted = DataAreaManager::format_area(
                *da, pos, membuf.data(), membuf.size(), &line_bytes);
            resp << std::setfill('0') << std::setw(4) << std::hex << pos
                 << ":          " << formatted << "\n";
            if (line_bytes == 0) line_bytes = 1;
            pos = static_cast<word>(pos + line_bytes);
          } else {
            auto line = disassemble_one(pos, code, entry_points);
            code.lines.insert(line);
            if (with_symbols && !line.ref_address_string_.empty()) {
              // Try to replace hex reference with symbol name
              std::string const sym = g_symfile.lookupAddr(line.ref_address_);
              if (!sym.empty()) {
                std::string instr = line.instruction_;
                auto ref_pos = instr.find(line.ref_address_string_);
                if (ref_pos != std::string::npos) {
                  instr.replace(ref_pos, line.ref_address_string_.size(), sym);
                }
                resp << std::setfill('0') << std::setw(4) << std::hex
                     << line.address_ << ": ";
                resp << std::setfill(' ') << std::setw(8) << line.opcode_ << " "
                     << instr << "\n";
              } else {
                resp << line << "\n";
              }
            } else {
              resp << line << "\n";
            }
            pos = static_cast<word>(pos + line.Size());
          }
        }
        return resp.str();
      }
    }
    if (cmd == "bp" && parts.size() >= 2) {
      if (parts[1] == "add" && parts.size() >= 3) {
        unsigned int const addr = parse_number(parts[2]);
        // Parse optional "if <expr>" and "pass <N>" in a single pass.
        // Tokens after "if" up to "pass" (or end) form the expression.
        std::string cond_str;
        int pass_count = 0;
        bool in_expr = false;
        for (size_t pi = 3; pi < parts.size(); pi++) {
          const std::string& kw = parts[pi];
          std::string kwl = kw;
          for (auto& c : kwl)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
          if (kwl == "if") {
            in_expr = true;
            continue;
          }
          if (kwl == "pass" && pi + 1 < parts.size()) {
            in_expr = false;
            pass_count = parse_int(parts[pi + 1]);
            if (pass_count < 0) return kBadPassCount;
            pi++;  // skip the value
            continue;
          }
          if (!in_expr) return unknown_word(kw);
          if (!cond_str.empty()) cond_str += " ";
          cond_str += kw;
        }
        if (in_expr && cond_str.empty()) return kEmptyCondition;
        if (!cond_str.empty() || pass_count > 0) {
          // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
          // mutated (out-param/compound-assign/loop/reference)
          std::string err;
          // No condition is "always": the pass count alone decides then.
          std::unique_ptr<ExprNode> ast;
          if (!cond_str.empty()) {
            ast = expr_parse(cond_str, err);
            if (!ast) return "ERR 400 bad-expr: " + err + "\n";
          }
          z80_add_breakpoint_cond(static_cast<word>(addr), std::move(ast),
                                  cond_str, pass_count);
        } else {
          z80_add_breakpoint(static_cast<word>(addr));
        }
        return ok_with_context();
      }
      if (parts[1] == "del" && parts.size() >= 3) {
        unsigned int const addr = parse_number(parts[2]);
        z80_del_breakpoint(static_cast<word>(addr));
        return ok_with_context();
      }
      if (parts[1] == "clear") {
        z80_clear_breakpoints();
        return ok_with_context();
      }
      if (parts[1] == "list") {
        const auto bps = z80_breakpoints_snapshot();
        std::ostringstream resp;
        resp << "OK count=" << bps.size();
        for (const auto& b : bps) {
          resp << " " << std::hex << std::uppercase << std::setfill('0')
               << std::setw(4) << static_cast<unsigned int>(b.address);
          if (!b.condition_str.empty()) {
            resp << "[if " << b.condition_str << "]";
          }
          if (b.pass_count > 0) {
            resp << "[pass " << std::dec << b.pass_count << "]";
          }
        }
        resp << "\n";
        return resp.str();
      }
      return "ERR 400 usage: bp (add <addr> [if <expr>] [pass <N>] | del "
             "<addr> | list | clear)\n";
    }
    if (cmd == "bp")
      return "ERR 400 usage: bp (add <addr> [if <expr>] [pass <N>] | del "
             "<addr> | list | clear)\n";
    if (cmd == "iobp" && parts.size() >= 2) {
      if (parts[1] == "add" && parts.size() >= 3) {
        // iobp add <port> [mask] [in|out|both]
        // Port can be shorthand like "BCXX" where X=wildcard nibble
        const std::string& port_str = parts[2];
        word port_val = 0, mask_val = 0xFFFF;
        if (port_str.size() == 4 && (port_str.find('X') != std::string::npos ||
                                     port_str.find('x') != std::string::npos)) {
          // Shorthand: BCXX → port=0xBC00, mask=0xFF00
          port_val = 0;
          mask_val = 0;
          for (int ni = 0; ni < 4; ni++) {
            char const ch = port_str[ni];
            int const shift = (3 - ni) * 4;
            if (ch == 'X' || ch == 'x') {
              // wildcard nibble: port bits = 0, mask bits = 0
            } else {
              int const nibble = ipc_args::hex_digit(ch);
              if (nibble < 0)
                return "ERR 400 bad-port (four hex digits, X for any)\n";
              port_val |= static_cast<word>(nibble << shift);
              mask_val |= static_cast<word>(0xF << shift);
            }
          }
        } else {
          port_val = static_cast<word>(parse_number(port_str));
        }
        // Parse optional mask, direction, and condition
        IOBreakpointDir dir = IO_BOTH;
        std::string cond_str;
        for (size_t pi = 3; pi < parts.size(); pi++) {
          const std::string& arg = parts[pi];
          std::string argl = arg;
          for (auto& c : argl)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
          if (argl == "in") {
            dir = IO_IN;
          } else if (argl == "out") {
            dir = IO_OUT;
          } else if (argl == "both") {
            dir = IO_BOTH;
          } else if (argl == "if") {
            // Everything after "if" is the expression
            std::string expr;
            for (size_t ei = pi + 1; ei < parts.size(); ei++) {
              if (!expr.empty()) expr += " ";
              expr += parts[ei];
            }
            if (expr.empty()) return kEmptyCondition;
            cond_str = expr;
            break;
          } else {
            // Anything else is the mask, bare hex ("FF00") included.
            unsigned long mask = 0;
            try {
              mask = parse_number(arg);
            } catch (const std::invalid_argument&) {
              return unknown_word(arg);
            }
            if (mask > 0xFFFF) return "ERR 400 mask must be 0-FFFF\n";
            mask_val = static_cast<word>(mask);
          }
        }
        if (!cond_str.empty()) {
          // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
          // mutated (out-param/compound-assign/loop/reference)
          std::string err;
          auto ast = expr_parse(cond_str, err);
          if (!ast) return "ERR 400 bad-expr: " + err + "\n";
          z80_add_io_breakpoint_cond(port_val, mask_val, dir, std::move(ast),
                                     cond_str);
        } else {
          z80_add_io_breakpoint(port_val, mask_val, dir);
        }
        return ok_with_context();
      }
      if (parts[1] == "del" && parts.size() >= 3) {
        int const idx = parse_int(parts[2]);
        z80_del_io_breakpoint(idx);
        return ok_with_context();
      }
      if (parts[1] == "clear") {
        z80_clear_io_breakpoints();
        return ok_with_context();
      }
      if (parts[1] == "list") {
        const auto bps = z80_io_breakpoints_snapshot();
        std::ostringstream resp;
        resp << "OK count=" << bps.size();
        for (size_t i = 0; i < bps.size(); i++) {
          const char* dir_str = "both";
          if (bps[i].dir == IO_IN)
            dir_str = "in";
          else if (bps[i].dir == IO_OUT)
            dir_str = "out";
          resp << " " << i << ":" << std::hex << std::uppercase
               << std::setfill('0') << std::setw(4)
               << static_cast<unsigned>(bps[i].port) << "/" << std::setw(4)
               << static_cast<unsigned>(bps[i].mask) << "/" << dir_str;
          if (!bps[i].condition_str.empty()) {
            resp << "[if " << bps[i].condition_str << "]";
          }
        }
        resp << "\n";
        return resp.str();
      }
      return "ERR 400 bad-iobp-cmd (add|del|clear|list)\n";
    }
    if (cmd == "iobp") return "ERR 400 usage: iobp (add|del|clear|list)\n";
    if (cmd == "step") {
      // Pause and own the machine through the destructive step work — but
      // wait for the Z80 thread to go idle with a SHORT bound. A plain lease
      // waits up to kCpcIdleTimeoutMs, and this server handles one
      // connection at a time with
      // handle_command() inline: a Z80 thread stuck for any reason would hang
      // the entire IPC surface here, before any per-step deadline had even
      // started, with no way for the caller to send `pause` or anything else.
      CpcPauseLease lease(CpcPauseLeaseMode::PauseOnly, kStepIdleWaitMs);
      if (!lease.wait()) return z80_not_idle(lease);
      // Every way out of `step` leaves the machine stopped (StopOnExit).
      StopOnExit const stop_on_exit{lease};
      // "step in [N]" or "step [N]" — single-step instructions
      if (parts.size() == 1 ||
          (parts.size() >= 2 &&
           (parts[1] == "in" ||
            std::isdigit(static_cast<unsigned char>(parts[1][0]))))) {
        int count = 1;
        if (parts.size() >= 2) {
          if (parts[1] != "in")
            count = parse_int(parts[1]);
          else if (parts.size() >= 3)
            count = parse_int(parts[2]);
        }
        return step_instructions(lease, count);
      }
      // "step frame [N]" — advance N complete frames, then pause
      if (parts.size() >= 2 && parts[1] == "frame") {
        int n = 1;
        if (parts.size() >= 3) n = parse_int(parts[2]);
        if (n < 1) return "ERR 400 bad-args\n";
        uint64_t const ticket = g_ipc_instance->arm_frame_step(n);
        if (ticket == 0) {
          lease.restore_run_state();
          return err_with_context(409, "frame-step-busy");
        }
        // Not release-then-cpc_resume(): that does nothing while another
        // lease is held, and the step then never ran.
        lease.release_running();
        g_ipc_instance->wait_frame_step_done(ticket);
        if (ipc_server_stopping()) return "ERR 503 shutting-down\n";
        return ok_with_context();
      }
      // "step over [N]" — step over CALL/RST (or single-step if not a call)
      if (parts.size() >= 2 && parts[1] == "over") {
        int count = 1;
        if (parts.size() >= 3) count = parse_int(parts[2]);
        if (count < 1) return "ERR 400 bad-count\n";
        auto consume_hit = [](uint16_t& pc, bool& watch) {
          return g_ipc_instance->consume_breakpoint_hit(pc, watch);
        };
        auto const give_up = std::chrono::steady_clock::now() + kStepOverBudget;
        for (int i = 0; i < count; i++) {
          if (ipc_server_stopping()) return "ERR 503 shutting-down\n";
          if (i > 0 && std::chrono::steady_clock::now() > give_up)
            return steps_timed_out(i, count);
          word const pc = z80.PC.w.l;
          auto const deadline =
              std::chrono::steady_clock::now() + std::chrono::seconds(5);
          if (z80_is_call(pc)) {
            word const next_pc =
                static_cast<word>(pc + z80_instruction_length(pc));
            lease.release_stopped();
            switch (z80_run_until_ephemeral(next_pc, deadline, consume_hit,
                                            ipc_server_stopping)) {
              case Z80RunUntilResult::Landed:
                break;
              case Z80RunUntilResult::OtherBreak:
                return ok_with_context(breakpoint_hit_body());
              case Z80RunUntilResult::Timeout:
                return err_with_context(408, "timeout");
              case Z80RunUntilResult::Aborted:
                return "ERR 503 shutting-down\n";
              case Z80RunUntilResult::Stalled:
                return err_with_context(409, "no-progress");
            }
          } else if (z80_is_rst(pc)) {
            // A CPC firmware RST (08/10/18/28) carries inline operands and
            // does NOT resume at pc+1, so the old ephemeral-at-pc+len skip
            // planted a breakpoint on a data byte: it never fired and the
            // machine free-ran to the deadline. Step into the vector instead
            // and finish the frame it opened — that lands after the operands
            // wherever the handler decides they end, with no firmware ABI
            // hard-coded here. Nested CALLs inside the handler still skip at
            // full speed.
            z80_step_instruction();
            lease.release_stopped();
            switch (z80_step_out_finish(5000, consume_hit)) {
              case Z80StepOutResult::Done:
                break;
              case Z80StepOutResult::BreakpointHit:
                return ok_with_context(breakpoint_hit_body());
              case Z80StepOutResult::Timeout:
                return err_with_context(408, "timeout");
              case Z80StepOutResult::Stalled:
                return err_with_context(409, "no-progress");
            }
          } else {
            z80_step_instruction();
          }
        }
        return ok_with_context();
      }
      // "step out" — run until the CURRENT function returns.
      //
      // The walk itself lives in z80_step_out_finish() (z80_view.cpp) so the
      // DevTools button runs exactly the same code; see the commentary there
      // for why the exit is gated on a RET rather than on SP alone, and why
      // RSTs are stepped rather than skipped. Everything this handler owns is
      // the 5s budget, the hit consumer, and the mapping to wire replies.
      if (parts.size() >= 2 && parts[1] == "out") {
        auto consume_hit = [](uint16_t& pc, bool& watch) {
          return g_ipc_instance->consume_breakpoint_hit(pc, watch);
        };
        // Stopped, as far as anyone else is concerned: z80_step_out_finish
        // resumes under its own control.
        lease.release_stopped();
        switch (z80_step_out_finish(5000, consume_hit)) {
          case Z80StepOutResult::Done:
            return ok_with_context();
          case Z80StepOutResult::BreakpointHit:
            return ok_with_context(breakpoint_hit_body());
          case Z80StepOutResult::Timeout:
            return err_with_context(408, "timeout");
          case Z80StepOutResult::Stalled:
            // Nothing can retire: no sub-cycle machine is attached. Distinct
            // from 408, which means the walk was running and ran out of time.
            return err_with_context(409, "no-progress");
        }
      }
      // "step to <addr>" — run-to-cursor (ephemeral breakpoint)
      if (parts.size() >= 3 && parts[1] == "to") {
        unsigned int const addr = parse_number(parts[2]);
        RunUntilStop stop;
        auto const deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(5);
        lease.release_stopped();
        switch (z80_run_until_ephemeral(static_cast<word>(addr), deadline,
                                        stop.consumer(), ipc_server_stopping)) {
          case Z80RunUntilResult::Landed:
            return ok_with_context();
          case Z80RunUntilResult::OtherBreak:
            // A user breakpoint armed at `addr` fired as we arrived: the CPU
            // is standing where the caller asked, so this is a landing.
            if (stop.landed_at(static_cast<word>(addr)))
              return ok_with_context(breakpoint_hit_body());
            // Anything else stopped us short of `addr`. Reported as an error,
            // not `OK breakpoint-hit`: a client whose success test is "the
            // reply starts with OK" would otherwise believe it reached the
            // address. Same polarity as `wait pc`, which shares this walk.
            return err_with_context(
                409, "stopped-elsewhere " + breakpoint_hit_body());
          case Z80RunUntilResult::Timeout:
            return err_with_context(408, "timeout");
          case Z80RunUntilResult::Aborted:
            return "ERR 503 shutting-down\n";
          case Z80RunUntilResult::Stalled:
            return err_with_context(409, "no-progress");
        }
      }
      // "step [N]" — single-step N instructions
      return step_instructions(lease, parse_int(parts[1]));
    }

    // Trace commands: trace on [size], trace off, trace dump <path>, trace
    // on_crash <path>, trace <n> (step-trace)
    if (cmd == "trace" && parts.size() >= 2) {
      // trace <n> — step-trace (trace_step). A count must start with a
      // digit, a sign or a $/#/& hex prefix, so a keyword made of hex letters
      // (`add`) is never read as a number.
      auto const c0 = static_cast<unsigned char>(parts[1][0]);
      if (std::isdigit(c0) || c0 == '$' || c0 == '#' || c0 == '&' ||
          c0 == '-' || c0 == '+') {
        if (parts.size() != 2) return "ERR 400 usage: trace <n>\n";
        int count = 0;
        try {
          count = parse_int(parts[1]);
        } catch (const std::exception&) {
          return "ERR 400 bad-count\n";
        }
        if (count < 1) return "ERR 400 bad-count\n";
        if (count > kTraceMaxCount) return "ERR 400 too-many (max 65536)\n";
        return trace_step(count);
      }
      if (parts[1] == "on") {
        int size = g_trace_default_size;
        if (parts.size() >= 3) size = parse_int(parts[2]);
        if (size < 1 || size > kTraceMaxEntries)
          return "ERR 400 bad-size (1-" + std::to_string(kTraceMaxEntries) +
                 " entries)\n";
        CpcPauseLease lease;
        if (!lease.idle()) return z80_not_idle(lease);
        try {
          g_trace.enable(size);
        } catch (const std::bad_alloc&) {
          lease.restore_run_state();
          return "ERR 500 out-of-memory\n";
        }
        subcycle_bridge_set_instr_trace(true);  // engine=1 feed (no-op legacy)
        lease.restore_run_state();
        return "OK\n";
      }
      if (parts[1] == "off") {
        CpcPauseLease lease;
        if (!lease.idle()) return z80_not_idle(lease);
        subcycle_bridge_set_instr_trace(false);
        g_trace.disable();
        lease.restore_run_state();
        return "OK\n";
      }
      if (parts[1] == "dump" && parts.size() >= 3) {
        if (parts.size() > 3) return kSurplusWords;
        std::vector<TraceEntry> entries;
        {
          CpcPauseLease lease;
          if (!lease.idle()) return z80_not_idle(lease);
          g_trace.snapshot(entries);
          lease.restore_run_state();
        }
        if (TraceRecorder::write_entries(entries, parts[2])) {
          char buf[64];
          snprintf(buf, sizeof(buf), "OK entries=%zu\n", entries.size());
          return {buf};
        }
        return "ERR 500 trace-dump-failed\n";
      }
      if (parts[1] == "on_crash" && parts.size() >= 3) {
        if (parts.size() > 3) return kSurplusWords;
        CpcPauseLease lease;
        if (!lease.idle()) return z80_not_idle(lease);
        g_trace.set_crash_path(parts[2]);
        if (!g_trace.is_active()) g_trace.enable(g_trace_default_size);
        subcycle_bridge_set_instr_trace(true);  // engine=1 feed (no-op legacy)
        lease.restore_run_state();
        return "OK\n";
      }
      if (parts[1] == "status") {
        char buf[64];
        snprintf(buf, sizeof(buf), "OK active=%d entries=%d\n",
                 g_trace.is_active() ? 1 : 0, g_trace.entry_count());
        return {buf};
      }
      return "ERR 400 bad-trace-cmd (on|off|dump|on_crash|status|<n>)\n";
    }
    if (cmd == "trace")
      return "ERR 400 usage: trace (on|off|dump|on_crash|status|<n>)\n";

    // Frame dumps: frames dump <path_pattern> <count> [delay_cs]
    // If path ends in .gif → animated GIF; otherwise → PNG series
    if (cmd == "frames" && parts.size() >= 4 && parts[1] == "dump") {
      const std::string& pattern = parts[2];
      if (!is_safe_path(pattern)) return "ERR 403 path-traversal-blocked\n";
      if (parts.size() > 5) return kSurplusWords;
      int const frame_count = parse_int(parts[3]);
      if (frame_count < 1 || frame_count > 10000) return "ERR 400 bad-count\n";

      // Check if output is GIF
      std::string lower_pattern = pattern;
      for (auto& c : lower_pattern)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      bool const is_gif =
          (lower_pattern.size() >= 4 &&
           lower_pattern.substr(lower_pattern.size() - 4) == ".gif");

      // Advance one frame. False when a breakpoint stopped the machine
      // mid-step: the frame never completes, and the old unbounded spin on
      // frame_step_active wedged this connection for good. The recording
      // ends there with what it has; the stop is the caller's `wait bp`.
      auto step_one_frame = [&]() -> bool {
        if (!g_ipc_instance) return true;
        uint64_t const ticket = g_ipc_instance->arm_frame_step(1);
        // Another actor's frame step: the recording ends here, as at a stop.
        if (ticket == 0) return false;
        // cpc_run(), not cpc_resume(): the latter is dropped while another
        // actor holds a pause lease, and the frame then never came
        // (beads-pja3).
        cpc_run();
        g_ipc_instance->wait_frame_step_done(ticket);
        return !g_ipc_instance->breakpoint_hit_pending() &&
               !ipc_server_stopping();
      };
      if (g_ipc_instance && g_ipc_instance->frame_step_active.load()) {
        return err_with_context(409, "frame-step-busy");
      }
      if (is_gif) {
        // Animated GIF of the machine's own frame, each row shown twice so
        // the picture keeps its shape (768x544), copied once the step has
        // stopped the machine (beads-0ir.1). Not the host surface: that is
        // the window's size, and the runner has moved on to its next buffer.
        int delay_cs = 2;  // default: 50fps (matches CPC VBL rate)
        if (parts.size() >= 5) delay_cs = parse_int(parts[4]);
        int const gif_w = subcycle::kFbWidth;
        int const gif_h = subcycle::kFbHeight * 2;
        std::vector<uint8_t> rgb;
        std::vector<uint8_t> rgba(static_cast<size_t>(gif_w) * gif_h * 4);
        kcpc::Stamp stamp;
        if (const char* why =
                frame_copy_refusal(kcpc_host_frame_copy(rgb, stamp))) {
          return std::string("ERR 503 ") + why + "\n";
        }
        GifRecorder gif;
        if (!gif.begin(gif_w, gif_h, delay_cs)) {
          return "ERR 500 gif-begin-failed\n";
        }
        int recorded = 0;
        for (int i = 0; i < frame_count; i++) {
          if (!step_one_frame()) break;
          // A frame that could not be copied is not a short recording: the
          // GIF is dropped and the reply says how far it got.
          if (const char* why =
                  frame_copy_refusal(kcpc_host_frame_copy(rgb, stamp))) {
            gif.abort();
            char buf[96];
            snprintf(buf, sizeof(buf), "ERR 503 %s frames=%d of %d\n", why,
                     recorded, frame_count);
            return {buf};
          }
          host_blit_rgb24_to_rgba32_nearest(
              rgb.data(), subcycle::kFbWidth, subcycle::kFbWidth * 3, 0,
              subcycle::kFbHeight, rgba.data(), gif_w, gif_h, gif_w * 4);
          gif.add_frame(rgba.data(), gif_w * 4);
          ++recorded;
        }
        if (gif.end(pattern)) {
          char buf[64];
          snprintf(buf, sizeof(buf), "OK frames=%d\n", recorded);
          return {buf};
        }
        return "ERR 500 gif-write-failed\n";
      }

      // PNG series output
      int saved = 0;
      for (int i = 0; i < frame_count; i++) {
        if (!step_one_frame()) break;
        std::string fname = pattern;
        char number[16];
        snprintf(number, sizeof(number), "%04d", i);
        if (pattern.find('%') != std::string::npos) {
          // Safe replacement for common patterns
          size_t p;
          if ((p = fname.find("%04d")) != std::string::npos) {
            fname.replace(p, 4, number);
          } else if ((p = fname.find("%d")) != std::string::npos) {
            fname.replace(p, 2, std::to_string(i));
          } else {
            return "ERR 400 bad-format (only %d or %04d supported)\n";
          }
        } else {
          fname += std::string("_") + number + ".png";
        }
        // A frame that could not be copied or written ends the series, as
        // for the GIF: the files after it would fail the same way.
        kcpc::Status const status = dumpScreenTo(fname);
        if (status == kcpc::Status::kOk) {
          ++saved;
        } else if (status == kcpc::Status::kInternal) {
          return "ERR 500 write-failed saved=" + std::to_string(saved) +
                 " of " + std::to_string(frame_count) + "\n";
        } else {
          char buf[96];
          snprintf(buf, sizeof(buf), "ERR 503 %s frames=%d of %d\n",
                   frame_copy_refusal(status), saved, frame_count);
          return {buf};
        }
      }
      char buf[64];
      snprintf(buf, sizeof(buf), "OK saved=%d\n", saved);
      return {buf};
    }

    // Input replay commands
    if (cmd == "input" && parts.size() >= 2) {
      // Key/joystick injection resolves key names through CPC.InputMapper,
      // which koncpc_main constructs AFTER the IPC server starts accepting
      // (g_ipc->start() at kon_cpc_ja.cpp:3664 < CPC.InputMapper at :3752). A
      // key/joy command arriving in that window would dereference a null
      // InputMapper (SIGSEGV at 0x48), so reject it as not-ready instead.
      // 'state' and the mouse/gun device paths have their own guards; 'type'
      // only queues text and needs none.
      if ((parts[1] == "keydown" || parts[1] == "keyup" || parts[1] == "key" ||
           parts[1] == "chord" || parts[1] == "joy") &&
          !CPC.InputMapper) {
        return "ERR 503 emulator-not-ready\n";
      }
      // Helper: resolve a key name to CPC scancode
      auto resolve_key =
          [](const std::string& name) -> std::pair<bool, CPCScancode> {
        // Try friendly short names first (case-insensitive)
        // NOLINTNEXTLINE(misc-const-correctness,performance-unnecessary-copy-initialization):
        // clang-tidy FP — variable is mutated
        // (out-param/compound-assign/loop/reference)
        std::string upper = name;
        for (auto& c : upper)
          c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        auto it = cpc_key_names().find(upper);
        if (it != cpc_key_names().end()) {
          return {true, CPC.InputMapper->CPCscancodeFromCPCkey(it->second)};
        }
        // Single char shortcut: "A" → CPC_A, "a" → CPC_a, "1" → CPC_1
        if (name.size() == 1) {
          auto charIt = cpc_char_to_key().find(name[0]);
          if (charIt != cpc_char_to_key().end()) {
            return {true,
                    CPC.InputMapper->CPCscancodeFromCPCkey(charIt->second)};
          }
        }
        return {false, 0};
      };

      // Tap a scancode: press it (the modifier flags in its high byte set their
      // matrix rows atomically in the same locked applyKeypressDirect call),
      // hold hold_frames frames via the frame-step counter so the CPC firmware
      // scans the chord, then release every row it set.
      // False, with nothing pressed, while another actor's frame step holds
      // the counter the hold is measured on.
      auto tap_scancode = [&](CPCScancode scancode, int hold_frames) -> bool {
        if (g_ipc_instance && g_ipc_instance->frame_step_active.load()) {
          return false;
        }
        // A tap must not change whether the emulator is running. The frame
        // step it rides on ends with cpc_pause() (kon_cpc_ja.cpp, "IPC frame
        // step"), so without this the machine is left STOPPED even when the
        // caller had it running — the key lands in the matrix and the firmware
        // then never scans it. That is why `input key a; wait bp` could not
        // see a carry-true hit: nothing was executing (beads-7983).
        bool const was_paused = CPC.paused;
        applyKeypressDirect(scancode, keyboard_matrix, true);
        if (g_ipc_instance) {
          // Count the hold from the first keyboard snapshot published after
          // the press, not from whatever frame happens to be running: that
          // frame began with the old matrix, so counting it let the release
          // land before the firmware ever scanned the key (beads-cjej). The
          // serial is read AFTER the press — a publish racing in between
          // only makes the hold one frame longer, never shorter.
          uint64_t const ticket = g_ipc_instance->arm_frame_step(
              hold_frames,
              g_kbd_publish_serial.load(std::memory_order_acquire));
          if (ticket == 0) {
            applyKeypressDirect(scancode, keyboard_matrix, false);
            return false;
          }
          // A run that is not lost to another actor's pause lease
          // (beads-pja3): the hold needs its frames.
          cpc_run();
          // Block on the frame-step condvar until the hold completes — no
          // busy-wait.
          g_ipc_instance->wait_frame_step_done(ticket);
        }
        applyKeypressDirect(scancode, keyboard_matrix, false);
        // Resume only if the tap itself stopped us. If a breakpoint fired
        // during the hold, that pause is the user's and resuming would drive
        // straight through it.
        if (!was_paused && g_ipc_instance != nullptr &&
            !g_ipc_instance->breakpoint_hit_pending()) {
          cpc_run();
        }
        return true;
      };

      // Parse optional trailing "hold=<frames>" args (start = index of the
      // first arg after the key/chord name). Returns the frame count (>=1), or
      // a negative sentinel for a malformed/unknown extra arg.
      auto parse_hold_args = [&](size_t start, int default_hold) -> int {
        int hold = default_hold;
        for (size_t i = start; i < parts.size(); ++i) {
          const std::string& a = parts[i];
          if (a.rfind("hold=", 0) != 0) return -1;  // unexpected extra arg
          int v = -1;
          try {
            v = parse_int(a.substr(5));
          } catch (const std::exception&) {
            return -1;
          }
          if (v < 1) return -1;  // a tap must hold at least one frame
          hold = v;
        }
        return hold;
      };

      // Reverse map: matrix position (row<<4 | bit) -> a canonical short key
      // name, for 'input state' readback. Built lazily from the shared key
      // tables, deferred until CPC.InputMapper is non-null (the IPC server can
      // be queried before koncpc_main constructs it, so a static-on-first-call
      // map would deref null — and stay permanently empty). Among the aliases
      // mapping to one position, the SHORTEST name wins (CTRL over CONTROL,
      // SHIFT over LSHIFT, ESC over ESCAPE).
      auto scancode_to_name = []() -> const std::map<uint16_t, std::string>& {
        static std::map<uint16_t, std::string> tbl;
        static bool initialized = false;
        if (!initialized && CPC.InputMapper) {
          auto add = [](std::map<uint16_t, std::string>& m,
                        const std::string& name, CPC_KEYS key) {
            const uint16_t pos = static_cast<uint16_t>(
                CPC.InputMapper->CPCscancodeFromCPCkey(key) & 0xFF);
            auto it = m.find(pos);
            if (it == m.end() || name.size() < it->second.size()) m[pos] = name;
          };
          for (const auto& [name, key] : cpc_key_names()) add(tbl, name, key);
          for (const auto& [ch, key] : cpc_char_to_key()) {
            // Only GRAPHIC characters make usable readback names. The char
            // table also carries ' ' -> CPC_SPACE and '\n'/'\r' -> CPC_RETURN,
            // and being one character long those beat every alias under the
            // shortest-name rule above: 'input state' then reported SPACE as an
            // invisible blank and RETURN as a literal newline, which truncated
            // the response mid-line and read as "no key is held" (beads-fiy4).
            if (std::isgraph(static_cast<unsigned char>(ch)) == 0) continue;
            add(tbl, std::string(1, ch), key);
          }
          initialized = true;
        }
        return tbl;
      };

      // Report held keys in one matrix row as "<name>,<name>,..." (empty if
      // none). The matrix is active-LOW: a clear bit is a held key.
      auto row_held_names = [&](int row) -> std::string {
        const auto& names = scancode_to_name();
        const byte cur = keyboard_matrix[row].load(std::memory_order_relaxed);
        std::string out;
        for (int b = 0; b < 8; ++b) {
          if (cur & bit_values[b]) continue;  // bit set = released
          const auto it = names.find(static_cast<uint16_t>((row << 4) | b));
          if (it == names.end()) continue;
          if (!out.empty()) out += ",";
          out += it->second;
        }
        return out;
      };

      if (parts[1] == "keydown" && parts.size() >= 3) {
        auto [found, scancode] = resolve_key(parts[2]);
        if (!found) return "ERR 400 unknown-key\n";
        applyKeypressDirect(scancode, keyboard_matrix, true);
        return "OK\n";
      }
      if (parts[1] == "keyup" && parts.size() >= 3) {
        auto [found, scancode] = resolve_key(parts[2]);
        if (!found) return "ERR 400 unknown-key\n";
        applyKeypressDirect(scancode, keyboard_matrix, false);
        return "OK\n";
      }
      if (parts[1] == "key" && parts.size() >= 3) {
        // Tap: press, hold `hold` frames (default 2), release.
        auto [found, scancode] = resolve_key(parts[2]);
        if (!found) return "ERR 400 unknown-key\n";
        const int hold = parse_hold_args(3, 2);
        if (hold < 0)
          return "ERR 400 bad-hold (usage: input key <name> "
                 "[hold=<frames>=1+])\n";
        if (!tap_scancode(scancode, hold)) {
          return err_with_context(409, "frame-step-busy");
        }
        return "OK\n";
      }
      if (parts[1] == "chord" && parts.size() >= 3) {
        // Chord: leading modifier tokens then one base key — "CTRL+SHIFT+ESC".
        // The modifier flags ride in the scancode's high byte, so the press
        // sets the key AND its modifiers in one atomic applyKeypressDirect call
        // (an interleaved SHIFT-then-ESC would let the firmware see ESC alone).
        const auto tokens = cpc_chord_tokens(parts[2]);
        CPCScancode mods = 0;
        std::string base;
        for (size_t i = 0; i < tokens.size(); ++i) {
          if (tokens[i].empty()) return "ERR 400 bad-chord (empty token)\n";
          const CPCScancode flag = cpc_modifier_flag(tokens[i]);
          if (i + 1 < tokens.size()) {
            if (flag == 0)
              return "ERR 400 unknown-modifier (expected CTRL|SHIFT)\n";
            mods |= flag;
          } else {
            if (flag != 0)
              return "ERR 400 chord-needs-key (ends in a modifier)\n";
            base = tokens[i];
          }
        }
        if (base.empty())
          return "ERR 400 bad-chord (usage: input chord MOD+KEY)\n";
        auto [found, scancode] = resolve_key(base);
        if (!found) return "ERR 400 unknown-key\n";
        const int hold = parse_hold_args(3, 2);
        if (hold < 0)
          return "ERR 400 bad-hold (usage: input chord <MOD+KEY> "
                 "[hold=<frames>=1+])\n";
        if (!tap_scancode(static_cast<CPCScancode>(scancode | mods), hold)) {
          return err_with_context(409, "frame-step-busy");
        }
        return "OK\n";
      }
      if (parts[1] == "type") {
        // Route through the AutoTypeQueue — the SAME path as 'autotype' — so
        // WinAPE ~KEY~ tokens and newlines work identically (one typing path,
        // not two). The queue's parser types plain chars via cpc_char_to_key
        // (the map is the char fallback) and expands ~KEY~ tokens; typing then
        // drains asynchronously over the next keyboard scans (see 'autotype
        // status'), unlike the old synchronous per-char loop.
        size_t const pos = line.find("type ");
        if (pos == std::string::npos) return "ERR 400 bad-args\n";
        // Same helper as `autotype` -- one quoting rule for the one typing
        // path, so the two commands really do behave identically.
        std::string const text = strip_wrapping_quotes(line.substr(pos + 5));
        auto err = g_autotype_queue.enqueue(text);
        if (!err.empty()) return "ERR 400 " + err + "\n";
        return "OK\n";
      }
      if (parts[1] == "joy" && parts.size() >= 4) {
        int const joy_num = parse_int(parts[2]);
        std::string dir = parts[3];
        for (auto& c : dir)
          c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        bool const release = (dir[0] == '-');
        if (release) dir = dir.substr(1);
        CPC_KEYS key;
        if (dir == "U" || dir == "UP") {
          key = (joy_num == 0) ? CPC_J0_UP : CPC_J1_UP;
        } else if (dir == "D" || dir == "DOWN") {
          key = (joy_num == 0) ? CPC_J0_DOWN : CPC_J1_DOWN;
        } else if (dir == "L" || dir == "LEFT") {
          key = (joy_num == 0) ? CPC_J0_LEFT : CPC_J1_LEFT;
        } else if (dir == "R" || dir == "RIGHT") {
          key = (joy_num == 0) ? CPC_J0_RIGHT : CPC_J1_RIGHT;
        } else if (dir == "F" || dir == "F1" || dir == "FIRE1") {
          key = (joy_num == 0) ? CPC_J0_FIRE1 : CPC_J1_FIRE1;
        } else if (dir == "F2" || dir == "FIRE2") {
          key = (joy_num == 0) ? CPC_J0_FIRE2 : CPC_J1_FIRE2;
        } else if (dir == "0") {
          // Release all directions
          for (auto k : {CPC_J0_UP, CPC_J0_DOWN, CPC_J0_LEFT, CPC_J0_RIGHT,
                         CPC_J0_FIRE1, CPC_J0_FIRE2}) {
            CPC_KEYS const jk =
                (joy_num == 0)
                    ? k
                    : static_cast<CPC_KEYS>(k + (CPC_J1_UP - CPC_J0_UP));
            applyKeypressDirect(CPC.InputMapper->CPCscancodeFromCPCkey(jk),
                                keyboard_matrix, false);
          }
          return "OK\n";
        } else {
          return "ERR 400 bad-dir\n";
        }
        CPCScancode const scancode =
            CPC.InputMapper->CPCscancodeFromCPCkey(key);
        applyKeypressDirect(scancode, keyboard_matrix, !release);
        return "OK\n";
      }
      if (parts[1] == "mouse" && parts.size() >= 3) {
        // Mouse input is staged here and flushed on the main thread by
        // ipc_drain_input() — see the IpcMousePending comment above.
        if (!ipc_mouse_gate_open())
          return "ERR 409 no-mouse-device (enable AMX or Symbiface mouse)\n";
        if (parts[2] == "move" && parts.size() >= 5) {
          int const dx = parse_int(parts[3]);
          int const dy = parse_int(parts[4]);
          ipc_stage_mouse(dx, dy, std::nullopt);
          return "OK\n";
        }
        if (parts[2] == "button" && parts.size() >= 5) {
          std::string btn = parts[3];
          for (auto& c : btn)
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
          uint32_t bit = 0;
          if (btn == "L" || btn == "LEFT")
            bit = 1u;  // SDL_BUTTON_LMASK
          else if (btn == "M" || btn == "MIDDLE")
            bit = 2u;  // SDL_BUTTON_MMASK
          else if (btn == "R" || btn == "RIGHT")
            bit = 4u;  // SDL_BUTTON_RMASK
          else
            return "ERR 400 bad-button (L|M|R)\n";
          {
            std::scoped_lock const lock(g_ipc_mouse.mutex);
            if (parts[4] == "down")
              g_ipc_mouse.buttons |= bit;
            else if (parts[4] == "up")
              g_ipc_mouse.buttons &= ~bit;
            else
              return "ERR 400 bad-button-state (down|up)\n";
            g_ipc_mouse.dirty.store(true, std::memory_order_release);
          }
          return "OK\n";
        }
        if (parts[2] == "buttons" && parts.size() >= 4) {
          auto const mask = static_cast<uint32_t>(parse_int(parts[3]));
          ipc_stage_mouse(0, 0, mask);
          return "OK\n";
        }
        return "ERR 400 bad-mouse-cmd (move <dx> <dy> | button <L|M|R> "
               "<down|up> | buttons <mask>)\n";
      }
      if (parts[1] == "gun" && parts.size() >= 3) {
        // Light-gun (phazer) input is staged here and flushed on the main
        // thread by ipc_drain_input() — see the IpcGunPending comment above.
        if (!ipc_gun_gate_open())
          return "ERR 409 no-light-gun (enable a phazer type)\n";
        if (parts[2] == "move" && parts.size() >= 5) {
          std::scoped_lock const lock(g_ipc_gun.mutex);
          g_ipc_gun.x = parse_int(parts[3]);
          g_ipc_gun.y = parse_int(parts[4]);
          g_ipc_gun.aim_in_frame = false;
          g_ipc_gun.dirty.store(true, std::memory_order_release);
          return "OK\n";
        }
        if (parts[2] == "trigger" && parts.size() >= 4) {
          int trig = -1;
          if (parts[3] == "down")
            trig = 1;
          else if (parts[3] == "up")
            trig = 0;
          else
            return "ERR 400 bad-trigger-state (down|up)\n";
          {
            std::scoped_lock const lock(g_ipc_gun.mutex);
            g_ipc_gun.trigger = trig;
            g_ipc_gun.dirty.store(true, std::memory_order_release);
          }
          return "OK\n";
        }
        return "ERR 400 bad-gun-cmd (move <x> <y> | trigger <down|up>)\n";
      }
      if (parts[1] == "state") {
        // The key-name reverse map needs CPC.InputMapper; it is constructed in
        // koncpc_main after the IPC server starts, so a query during early
        // startup must not deref it (gemini-code-assist on PR #11).
        if (!CPC.InputMapper) return "ERR 503 emulator-not-ready\n";
        // Input-state readback (Phase 5): report which keys are currently held
        // from keyboard_matrix[] (active-LOW). 'input state' lists every held
        // key by name; 'input state <row>' reports one row's raw byte + names.
        if (parts.size() >= 3) {
          int row = -1;
          try {
            row = parse_int(parts[2]);
          } catch (const std::exception&) {
            return "ERR 400 bad-row\n";
          }
          if (row < 0 || row > 9) return "ERR 400 bad-row (0-9)\n";
          const byte cur = keyboard_matrix[row].load(std::memory_order_relaxed);
          std::string const names = row_held_names(row);
          char buf[256];  // fits a full row of long key names
          snprintf(buf, sizeof(buf), "OK row%d=0x%02X held=%s\n", row, cur,
                   names.empty() ? "(none)" : names.c_str());
          return buf;
        }
        // All rows: collect held key names; report "(none)" if the matrix is
        // fully released.
        std::string all;
        for (int row = 0; row <= 9; ++row) {
          std::string const names = row_held_names(row);
          if (names.empty()) continue;
          if (!all.empty()) all += ",";
          all += names;
        }
        return "OK held=" + (all.empty() ? std::string("(none)") : all) + "\n";
      }
      return "ERR 400 bad-input-cmd "
             "(keydown|keyup|key|chord|type|joy|mouse|gun|state)\n";
    }
    if (cmd == "input")
      return "ERR 400 usage: input "
             "(keydown|keyup|key|chord|type|joy|mouse|gun|state)\n";

    if (cmd == "wait" && parts.size() >= 2) {
      auto timeout_ms = std::chrono::milliseconds(kWaitDefaultTimeoutMs);
      auto deadline = std::chrono::steady_clock::now() + timeout_ms;
      // A wait must give up when the server is stopping, or exit hangs for
      // the rest of the deadline (up to n x 20ms + 5s for `wait vbl`).
      auto const server_stopping = []() { return ipc_server_stopping(); };

      if (parts[1] == "pc") {
        if (parts.size() < 3)
          return "ERR 400 usage: wait pc <addr> [timeout]\n";
        unsigned int const addr = parse_number(parts[2]);
        if (parts.size() >= 4)
          deadline = std::chrono::steady_clock::now() +
                     std::chrono::milliseconds(parse_int(parts[3]));
        // Exact, not sampled. The host register view is published once per
        // frame, so polling z80.PC only ever saw the PC a frame happened to
        // end on: code that passes through `addr` but spends its time
        // elsewhere (a loop around a firmware call) was caught by luck, and a
        // slow host that fit fewer frames into the deadline missed it
        // outright. Stop there with a one-shot probe breakpoint instead, as
        // `step to` does.
        RunUntilStop stop;
        bool stalled = false;
        while (!stalled) {
          stop.reset();
          switch (z80_run_until_ephemeral(static_cast<word>(addr), deadline,
                                          stop.consumer(), server_stopping)) {
            case Z80RunUntilResult::Landed:
              return ok_with_context();
            case Z80RunUntilResult::Timeout:
              return err_with_context(408, "timeout");
            case Z80RunUntilResult::Aborted:
              // The server is being torn down while we waited. Answering now
              // is the difference between a clean exit and one that hangs for
              // the rest of this deadline -- harnesses use 15-30s ones.
              return "ERR 503 shutting-down\n";
            case Z80RunUntilResult::Stalled:
              stalled = true;  // no machine: only the register view to watch
              break;
            case Z80RunUntilResult::OtherBreak:
              // A user breakpoint sitting AT `addr` is a landing, not a stop
              // somewhere else: the machine is standing exactly where the
              // caller asked. `step to` reports it the same way.
              if (stop.landed_at(static_cast<word>(addr)))
                return ok_with_context(breakpoint_hit_body());
              // A breakpoint or watchpoint stopped the machine before `addr`:
              // report it (the hit was consumed here, so this is the only
              // place its detail can go).
              if (stop.hit_seen) {
                return err_with_context(
                    409, "stopped-elsewhere " + breakpoint_hit_body());
              }
              // Someone else paused and resumed the machine under us -- the
              // -i injection does, to rewrite the registers. Keep waiting once
              // it runs again; a pause that stays (a client's `pause`) is not
              // ours to undo, so that runs out the deadline as before -- but
              // if that pause left us standing on `addr`, the wait is over.
              while (CPC.paused) {
                if (z80.PC.w.l == addr) return ok_with_context();
                if (server_stopping()) return "ERR 503 shutting-down\n";
                if (std::chrono::steady_clock::now() > deadline)
                  return err_with_context(408, "timeout");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
              }
              break;
          }
        }
        // Test-only fallback. Stalled means no machine is attached, which
        // outside the unit-test binary cannot happen; there the register view
        // is all there is, so sample it rather than answer no-progress and
        // lose the coverage `wait pc` has in that binary.
        cpc_resume();
        while (z80.PC.w.l != addr) {
          if (server_stopping()) {
            cpc_pause();
            return "ERR 503 shutting-down\n";
          }
          if (std::chrono::steady_clock::now() > deadline) {
            cpc_pause();
            return err_with_context(408, "timeout");
          }
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        cpc_pause();
        return ok_with_context();
      }
      if (parts[1] == "mem" && parts.size() >= 4) {
        unsigned int const addr = parse_number(parts[2]);
        unsigned int const val = parse_number(parts[3]);
        unsigned int mask = 0xFF;
        if (parts.size() >= 5) {
          if (parts[4].rfind("mask=", 0) == 0) {
            mask = parse_number(parts[4].substr(5));
            if (parts.size() >= 6) {
              deadline = std::chrono::steady_clock::now() +
                         std::chrono::milliseconds(parse_int(parts[5]));
            }
          } else if (parts.size() >= 6) {
            mask = parse_number(parts[4]);
            deadline = std::chrono::steady_clock::now() +
                       std::chrono::milliseconds(parse_int(parts[5]));
          } else {
            deadline = std::chrono::steady_clock::now() +
                       std::chrono::milliseconds(parse_int(parts[4]));
          }
        }
        cpc_run();  // not lost to another actor's pause lease (beads-pja3)
        while (true) {
          byte const memv = z80_read_mem(static_cast<word>(addr));
          if ((memv & static_cast<byte>(mask)) ==
              (static_cast<byte>(val) & static_cast<byte>(mask)))
            break;
          if (server_stopping()) {
            cpc_pause();
            return "ERR 503 shutting-down\n";
          }
          if (std::chrono::steady_clock::now() > deadline) {
            cpc_pause();
            return err_with_context(408, "timeout");
          }
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        cpc_pause();
        return ok_with_context();
      }
      if (parts[1] == "bp") {
        if (parts.size() >= 3)
          deadline = std::chrono::steady_clock::now() +
                     std::chrono::milliseconds(parse_int(parts[2]));
        while (true) {
          if (g_ipc_instance) {
            uint16_t pc = 0;
            bool watch = false;
            if (g_ipc_instance->consume_breakpoint_hit(pc, watch)) {
              // Publication happens inside the epoch-validated pause
              // transaction, so consuming a hit proves the machine stopped
              // before this response became observable.
              char resp[16];
              snprintf(resp, sizeof(resp), "OK PC=%04X ", pc);
              return resp + stop_detail(watch) + "\n";
            }
          }
          if (server_stopping()) return "ERR 503 shutting-down\n";
          if (std::chrono::steady_clock::now() > deadline) {
            return err_with_context(408, "timeout");
          }
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
      }
      if (parts[1] == "vbl") {
        if (parts.size() < 3) return "ERR 400 usage: wait vbl <N> [timeout]\n";
        int const count = parse_int(parts[2]);
        if (count < 1) return "ERR 400 bad-args\n";
        deadline =
            std::chrono::steady_clock::now() +
            (parts.size() >= 4 ? std::chrono::milliseconds(parse_int(parts[3]))
                               : ipc_wait_vbl_default_timeout(count));
        if (!g_ipc_instance) return "ERR 503 no-server\n";
        // Count real frames, the way `step frame` does: the emulation loop
        // ticks the frame step at every completed frame and pauses the machine
        // on the last one. This used to sleep 20ms per blank with the machine
        // running, so the frame count was whatever the host fit in -- 143-182
        // frames for `wait vbl 50` on an unpaced machine (beads-71pg). The
        // frame in flight when this arms counts: its end is the next blank.
        //
        // Drop a hit latched before we armed (as `wait pc` does): it belongs
        // to whatever ran last and would read as a stop during this wait.
        uint16_t stale_pc = 0;
        bool stale_watch = false;
        g_ipc_instance->consume_breakpoint_hit(stale_pc, stale_watch);
        // Resume only a paused machine. A running one can finish the counted
        // frames -- and pause itself -- before this thread gets to a resume,
        // which would then set it running again behind an OK (seen in the
        // unpaced -H loop, ~1800 frames/s). A paused one can still complete
        // the frame it was in when the pause landed, so check afterwards too.
        bool const was_paused = CPC.paused;
        uint64_t const ticket = g_ipc_instance->arm_frame_step(count);
        if (ticket == 0) return err_with_context(409, "frame-step-busy");
        if (was_paused) {
          // cpc_run(): with a bare resume the frames never came when another
          // actor held a pause lease at this instant, and the wait timed out
          // on a machine nobody had started (beads-pja3).
          cpc_run();
          if (!g_ipc_instance->frame_step_running(ticket)) cpc_pause();
        }
        switch (g_ipc_instance->wait_frame_step_until(ticket, deadline,
                                                      server_stopping)) {
          case KoncepcjaIpcServer::FrameStepWait::Done:
            return ok_with_context();
          case KoncepcjaIpcServer::FrameStepWait::Breakpoint:
            // The machine is already stopped there; the hit stays latched
            // for `wait bp`, as a stopped `step frame` leaves it.
            return err_with_context(
                409, "stopped-elsewhere " + breakpoint_hit_body());
          case KoncepcjaIpcServer::FrameStepWait::Timeout:
            pause_until_announced();
            return err_with_context(408, "timeout");
          case KoncepcjaIpcServer::FrameStepWait::Aborted:
            cpc_pause();
            return "ERR 503 shutting-down\n";
        }
        return "ERR 500 internal\n";
      }
    }
    if (cmd == "wait") return "ERR 400 usage: wait (pc|mem|bp|vbl) ...\n";

    // Event system: event on <trigger> <command>, event off <id>, event list
    if (cmd == "event" && parts.size() >= 2) {
      if ((parts[1] == "on" || parts[1] == "once") && parts.size() >= 4) {
        // Parse trigger: pc=0xADDR, mem=0xADDR[:VAL], vbl=N
        const std::string& trigger_str = parts[2];
        // Command is everything after the trigger
        size_t cmd_start = line.find(parts[2]) + parts[2].size();
        while (cmd_start < line.size() && line[cmd_start] == ' ') cmd_start++;
        std::string const event_cmd = line.substr(cmd_start);
        // Refused here, where the client reads the reply, and not only when
        // the event fires.
        if (waits_for_the_machine(split_ws(event_cmd))) return kNotFromEvent;

        IpcEvent ev{};
        ev.one_shot = parts[1] == "once";  // removed after its first fire

        if (trigger_str.rfind("pc=", 0) == 0) {
          ev.trigger = EventTrigger::PC;
          ev.address =
              static_cast<uint16_t>(parse_number(trigger_str.substr(3)));
        } else if (trigger_str.rfind("mem=", 0) == 0) {
          ev.trigger = EventTrigger::MEM_WRITE;
          std::string const addr_val = trigger_str.substr(4);
          auto colon = addr_val.find(':');
          if (colon != std::string::npos) {
            ev.address =
                static_cast<uint16_t>(parse_number(addr_val.substr(0, colon)));
            ev.value =
                static_cast<uint8_t>(parse_number(addr_val.substr(colon + 1)));
            ev.match_value = true;
          } else {
            ev.address = static_cast<uint16_t>(parse_number(addr_val));
            ev.match_value = false;
          }
        } else if (trigger_str.rfind("vbl=", 0) == 0) {
          ev.trigger = EventTrigger::VBL;
          ev.vbl_interval = parse_int(trigger_str.substr(4));
          if (ev.vbl_interval < 1)
            return "ERR 400 bad-trigger (vbl=N needs N of 1 or more)\n";
          ev.vbl_counter = ev.vbl_interval;
        } else {
          return "ERR 400 bad-trigger (pc=ADDR|mem=ADDR[:VAL]|vbl=N)\n";
        }

        ev.command = event_cmd;
        int const id = g_ipc_instance->add_event(ev);
        char buf[32];
        snprintf(buf, sizeof(buf), "OK id=%d\n", id);
        return {buf};
      }
      if (parts[1] == "off" && parts.size() >= 3) {
        int const id = parse_int(parts[2]);
        if (g_ipc_instance->remove_event(id)) return "OK\n";
        return "ERR 404 event-not-found\n";
      }
      if (parts[1] == "list") {
        auto evts = g_ipc_instance->list_events();
        std::ostringstream resp;
        resp << "OK count=" << evts.size() << "\n";
        for (const auto& e : evts) {
          const char* trig_name = "?";
          if (e.trigger == EventTrigger::PC)
            trig_name = "pc";
          else if (e.trigger == EventTrigger::MEM_WRITE)
            trig_name = "mem";
          else if (e.trigger == EventTrigger::VBL)
            trig_name = "vbl";
          resp << "  id=" << e.id << " trigger=" << trig_name << "=";
          if (e.trigger == EventTrigger::VBL) {
            resp << std::dec << e.vbl_interval;
          } else {
            resp << "0x" << std::hex << std::uppercase << std::setfill('0')
                 << std::setw(4) << e.address;
          }
          if (e.one_shot) resp << " once";
          resp << " cmd=" << e.command << "\n";
        }
        return resp.str();
      }
      return "ERR 400 bad-event-cmd (on|once|off|list)\n";
    }

    if (cmd == "timer" && parts.size() >= 2) {
      if (parts[1] == "list") {
        const auto& timers = g_debug_timers.timers();
        std::ostringstream resp;
        resp << "OK count=" << timers.size();
        for (const auto& [id, t] : timers) {
          uint32_t const avg =
              t.count > 0 ? static_cast<uint32_t>(t.total_us / t.count) : 0;
          resp << " id=" << id << " count=" << t.count << " last=" << t.last_us
               << " min=" << (t.min_us == UINT32_MAX ? 0 : t.min_us)
               << " max=" << t.max_us << " avg=" << avg;
        }
        resp << "\n";
        return resp.str();
      }
      if (parts[1] == "clear") {
        g_debug_timers.clear();
        return "OK\n";
      }
      return "ERR 400 bad-timer-cmd (list|clear)\n";
    }

    // --- Watchpoint commands ---
    if (cmd == "wp" && parts.size() >= 2) {
      if (parts[1] == "add" && parts.size() >= 3) {
        unsigned int const addr = parse_number(parts[2]);
        word len = 1;
        WatchpointType wtype = READWRITE;
        std::string cond_str;
        int pass_count = 0;
        bool in_expr = false;
        for (size_t pi = 3; pi < parts.size(); pi++) {
          const std::string& kw = parts[pi];
          std::string kwl = kw;
          for (auto& c : kwl)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
          if (kwl == "if") {
            in_expr = true;
            continue;
          }
          if (kwl == "pass" && pi + 1 < parts.size()) {
            in_expr = false;
            pass_count = parse_int(parts[pi + 1]);
            if (pass_count < 0) return kBadPassCount;
            pi++;
            continue;
          }
          if (in_expr) {
            if (!cond_str.empty()) cond_str += " ";
            cond_str += kw;
            continue;
          }
          if (kwl == "r") {
            wtype = READ;
          } else if (kwl == "w") {
            wtype = WRITE;
          } else if (kwl == "rw") {
            wtype = READWRITE;
          } else {
            // Anything else is the length.
            unsigned long v = 0;
            try {
              v = parse_number(kw);
            } catch (const std::invalid_argument&) {
              return unknown_word(kw);
            }
            if (v < 1 || v > 0xFFFF) return "ERR 400 length must be 1-65535\n";
            len = static_cast<word>(v);
          }
        }
        if (in_expr && cond_str.empty()) return kEmptyCondition;
        if (!cond_str.empty() || pass_count > 0) {
          // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
          // mutated (out-param/compound-assign/loop/reference)
          std::string err;
          // No condition is "always": the pass count alone decides then.
          std::unique_ptr<ExprNode> ast;
          if (!cond_str.empty()) {
            ast = expr_parse(cond_str, err);
            if (!ast) return "ERR 400 bad-expr: " + err + "\n";
          }
          z80_add_watchpoint_cond(static_cast<word>(addr), len, wtype,
                                  std::move(ast), cond_str, pass_count);
        } else {
          z80_add_watchpoint(static_cast<word>(addr), len, wtype);
        }
        return ok_with_context();
      }
      if (parts[1] == "del" && parts.size() >= 3) {
        int const idx = parse_int(parts[2]);
        z80_del_watchpoint(idx);
        return ok_with_context();
      }
      if (parts[1] == "clear") {
        z80_clear_watchpoints();
        return ok_with_context();
      }
      if (parts[1] == "list") {
        const auto wps = z80_watchpoints_snapshot();
        std::ostringstream resp;
        resp << "OK count=" << wps.size();
        for (size_t i = 0; i < wps.size(); i++) {
          const auto& w = wps[i];
          const char* type_str = "rw";
          if (w.type == READ)
            type_str = "r";
          else if (w.type == WRITE)
            type_str = "w";
          resp << " " << i << ":" << std::hex << std::uppercase
               << std::setfill('0') << std::setw(4)
               << static_cast<unsigned>(w.address) << "+" << std::dec
               << static_cast<unsigned>(w.length) << "/" << type_str;
          if (!w.condition_str.empty()) {
            resp << "[if " << w.condition_str << "]";
          }
          if (w.pass_count > 0) {
            resp << "[pass " << std::dec << w.pass_count << "]";
          }
        }
        resp << "\n";
        return resp.str();
      }
      return "ERR 400 bad-wp-cmd (add|del|clear|list)\n";
    }
    if (cmd == "wp") return "ERR 400 usage: wp (add|del|clear|list)\n";

    // --- Symbol commands ---
    if (cmd == "sym" && parts.size() >= 2) {
      if (parts[1] == "load" && parts.size() >= 3) {
        if (!is_safe_path(parts[2])) return "ERR 403 path-traversal-blocked\n";
        if (parts.size() > 3) return kSurplusWords;
        Symfile const loaded(parts[2]);
        // One change of the table, however many symbols the file holds.
        int const count = static_cast<int>(g_symfile.addSymbols(loaded));
        ui_host().debugger_symbols_changed();
        char buf[32];
        snprintf(buf, sizeof(buf), "OK loaded=%d\n", count);
        return {buf};
      }
      if (parts[1] == "add" && parts.size() >= 4) {
        unsigned int const addr = parse_number(parts[2]);
        g_symfile.addSymbol(static_cast<word>(addr), parts[3]);
        ui_host().debugger_symbols_changed();
        return "OK\n";
      }
      if (parts[1] == "del" && parts.size() >= 3) {
        g_symfile.delSymbol(parts[2]);
        ui_host().debugger_symbols_changed();
        return "OK\n";
      }
      if (parts[1] == "list") {
        std::string filter;
        if (parts.size() >= 3) filter = parts[2];
        auto syms = g_symfile.listSymbols(filter);
        std::ostringstream resp;
        resp << "OK count=" << syms.size() << "\n";
        for (const auto& [addr, name] : syms) {
          resp << "  " << std::hex << std::uppercase << std::setfill('0')
               << std::setw(4) << static_cast<unsigned>(addr) << " " << name
               << "\n";
        }
        return resp.str();
      }
      if (parts[1] == "lookup" && parts.size() >= 3) {
        // Try as address first
        try {
          unsigned int const addr = parse_number(parts[2]);
          std::string const name =
              g_symfile.lookupAddr(static_cast<word>(addr));
          if (!name.empty()) {
            return "OK " + name + "\n";
          }
        } catch (const std::exception&) {
        }
        // Try as name
        word addr = 0;
        if (g_symfile.lookupName(parts[2], addr) == 0) {
          char buf[16];
          snprintf(buf, sizeof(buf), "OK %04X\n", static_cast<unsigned>(addr));
          return {buf};
        }
        return "ERR 404 not-found\n";
      }
      return "ERR 400 bad-sym-cmd (load|add|del|list|lookup)\n";
    }
    if (cmd == "sym") return "ERR 400 usage: sym (load|add|del|list|lookup)\n";

    // --- Memory search ---
    if (cmd == "mem" && parts.size() >= 5 && parts[1] == "find") {
      // mem find hex|text|asm <start> <end> <pattern> [--view=read|ram]
      // Hex/text scan DATA, so they honour --view=ram like mem read / search.
      // Asm disassembles the CPU-visible stream and always uses that view.
      bool find_ram_view = false;
      std::vector<std::string> args;
      for (size_t pi = 2; pi < parts.size(); pi++) {
        if (parts[pi].rfind("--view=", 0) == 0) {
          std::string const v = parts[pi].substr(7);
          if (v == "write" || v == "ram")
            find_ram_view = true;
          else if (v != "read")
            return "ERR 400 bad-view (read|ram)\n";
          continue;
        }
        args.push_back(parts[pi]);
      }
      if (args.size() < 4)
        return "ERR 400 usage: mem find (hex|text|asm) <start> <end> "
               "<pattern> [--view=read|ram]\n";

      const std::string& find_mode = args[0];
      unsigned int const start = parse_number(args[1]);
      unsigned int end = parse_number(args[2]);
      end = std::min<unsigned int>(end, 0xFFFF);
      auto const peek = [find_ram_view](word a) {
        return find_ram_view ? z80_read_mem_via_write_bank(a) : z80_read_mem(a);
      };

      if (find_mode == "hex") {
        // Parse hex pattern with ?? wildcards
        // -1 = wildcard, else byte value
        auto const parsed =
            ipc_args::parse_hex_bytes(args, 3, /*wildcards=*/true);
        if (!parsed) return kBadHexPattern;
        const std::vector<int>& pattern = *parsed;
        std::ostringstream resp;
        resp << "OK";
        int found = 0;
        for (unsigned int addr = start;
             addr + pattern.size() - 1 <= end && found < 32; addr++) {
          bool match = true;
          for (size_t j = 0; j < pattern.size(); j++) {
            if (pattern[j] < 0) continue;
            if (peek(static_cast<word>(addr + j)) !=
                static_cast<byte>(pattern[j])) {
              match = false;
              break;
            }
          }
          if (match) {
            resp << " " << std::hex << std::uppercase << std::setfill('0')
                 << std::setw(4) << addr;
            found++;
          }
        }
        resp << "\n";
        return resp.str();
      }
      if (find_mode == "text") {
        // Collect text from remaining parts (may have spaces)
        std::string text;
        for (size_t pi = 3; pi < args.size(); pi++) {
          if (!text.empty()) text += " ";
          text += args[pi];
        }
        // Strip surrounding quotes
        if (text.size() >= 2 && text.front() == '"' && text.back() == '"') {
          text = text.substr(1, text.size() - 2);
        }
        if (text.empty()) return "ERR 400 empty-pattern\n";
        std::ostringstream resp;
        resp << "OK";
        int found = 0;
        for (unsigned int addr = start;
             addr + text.size() - 1 <= end && found < 32; addr++) {
          bool match = true;
          for (size_t j = 0; j < text.size(); j++) {
            if (peek(static_cast<word>(addr + j)) !=
                static_cast<byte>(text[j])) {
              match = false;
              break;
            }
          }
          if (match) {
            resp << " " << std::hex << std::uppercase << std::setfill('0')
                 << std::setw(4) << addr;
            found++;
          }
        }
        resp << "\n";
        return resp.str();
      }
      if (find_mode == "asm") {
        // Collect asm pattern from remaining parts. Always CPU view —
        // disassembly is of the instruction stream the Z80 would fetch.
        (void)find_ram_view;
        std::string pattern;
        for (size_t pi = 3; pi < args.size(); pi++) {
          if (!pattern.empty()) pattern += " ";
          pattern += args[pi];
        }
        // Lowercase pattern for case-insensitive matching
        // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
        // mutated (out-param/compound-assign/loop/reference)
        std::string lower_pattern = pattern;
        for (auto& c : lower_pattern)
          c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        std::ostringstream resp;
        resp << "OK";
        int found = 0;
        // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
        // mutated (out-param/compound-assign/loop/reference)
        DisassembledCode dummy;
        std::vector<dword> dummy_eps;
        for (unsigned int addr = start; addr <= end && found < 32;) {
          auto line = disassemble_one(addr, dummy, dummy_eps);
          std::string lower_instr = line.instruction_;
          for (auto& c : lower_instr)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
          // Match: * = any substring in operand position
          bool match = false;
          if (lower_pattern.find('*') != std::string::npos) {
            // Split pattern at *, check prefix and suffix
            auto star = lower_pattern.find('*');
            std::string const prefix = lower_pattern.substr(0, star);
            std::string const suffix = lower_pattern.substr(star + 1);
            match = (lower_instr.rfind(prefix, 0) == 0);
            if (match && !suffix.empty()) {
              match = (lower_instr.size() >= suffix.size() &&
                       lower_instr.substr(lower_instr.size() - suffix.size()) ==
                           suffix);
            }
          } else {
            match = (lower_instr.find(lower_pattern) != std::string::npos);
          }
          if (match) {
            resp << " " << std::hex << std::uppercase << std::setfill('0')
                 << std::setw(4) << addr;
            found++;
          }
          addr += line.Size();
        }
        resp << "\n";
        return resp.str();
      }
      return "ERR 400 bad-find-type (hex|text|asm)\n";
    }
    if (cmd == "mem")
      return "ERR 400 usage: mem "
             "(read|write|fill|compare|cpu-read|cpu-write|find) ...\n";

    // --- Stack command ---
    if (cmd == "stack") {
      int depth = 16;
      if (parts.size() >= 2) depth = parse_int(parts[1]);
      depth = std::max(depth, 1);
      depth = std::min(depth, 128);
      t_z80regs cpu;
      if (const char* why = shown_registers(cpu))
        return std::string("ERR 503 ") + why + "\n";
      word const sp = cpu.SP.w.l;
      std::ostringstream resp;
      resp << "OK depth=" << depth << "\n";
      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      DisassembledCode dummy;
      std::vector<dword> dummy_eps;
      for (int i = 0; i < depth; i++) {
        word const addr = static_cast<word>(sp + (i * 2));
        byte const lo = z80_read_mem(addr);
        byte const hi = z80_read_mem(static_cast<word>(addr + 1));
        word const val = static_cast<word>((hi << 8) | lo);
        char buf[64];
        snprintf(buf, sizeof(buf), "  SP+%d: %04X", i * 2,
                 static_cast<unsigned>(val));
        resp << buf;
        // Heuristic: check if instruction before val is a CALL or RST
        if (val >= 1) {
          // Check 3, 2, 1 bytes back for CALL/RST
          bool is_ret_addr = false;
          for (int back = 3; back >= 1; back--) {
            // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable
            // is mutated (out-param/compound-assign/loop/reference)
            word check_addr = static_cast<word>(val - back);
            auto dline = disassemble_one(check_addr, dummy, dummy_eps);
            if (dline.Size() == back &&
                (dline.instruction_.rfind("call", 0) == 0 ||
                 dline.instruction_.rfind("rst", 0) == 0)) {
              is_ret_addr = true;
              break;
            }
          }
          if (is_ret_addr) resp << " [call]";
        }
        // Include symbol name if known
        std::string const sym = g_symfile.lookupAddr(val);
        if (!sym.empty()) resp << " " << sym;
        resp << "\n";
      }
      return resp.str();
    }

    // Auto-type command: queue text/key sequences for injection
    if (cmd == "autotype") {
      if (parts.size() >= 2 && parts[1] == "status") {
        if (g_autotype_queue.is_active()) {
          return "OK active: " + std::to_string(g_autotype_queue.remaining()) +
                 " actions remaining\n";
        }
        return "OK idle\n";
      }
      if (parts.size() >= 2 && parts[1] == "clear") {
        g_autotype_queue.clear();
        return "OK\n";
      }
      // Everything after "autotype " is the text to type
      size_t const pos = line.find(' ');
      if (pos == std::string::npos || pos + 1 >= line.size()) {
        return "ERR 400 bad-args (autotype TEXT|status|clear)\n";
      }
      std::string const text = strip_wrapping_quotes(line.substr(pos + 1));
      auto err = g_autotype_queue.enqueue(text);
      if (!err.empty()) {
        return "ERR 400 " + err + "\n";
      }
      return "OK\n";
    }

    // --- Disk management commands ---
    if (cmd == "disk") {
      if (parts.size() < 2)
        return "ERR 400 missing subcommand "
               "(formats|format|new|status|save|eject|ls|cat|get|put|rm|info|"
               "sector)\n";
      if (parts[1] == "formats") {
        auto names = disk_format_names();
        std::ostringstream resp;
        resp << "OK";
        for (const auto& n : names) resp << " " << n;
        resp << "\n";
        return resp.str();
      }
      if (parts[1] == "format") {
        if (parts.size() < 4)
          return "ERR 400 usage: disk format <A|B> <format_name>\n";
        // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
        // mutated (out-param/compound-assign/loop/reference)
        char drive = parts[2][0];
        CpcPauseLease lease;  // idle before replacing the live medium
        if (!lease.idle()) return z80_not_idle(lease);
        std::string const err = disk_format_drive(drive, parts[3]);
        lease.restore_run_state();
        if (!err.empty()) return "ERR " + err + "\n";
        return "OK\n";
      }
      if (parts[1] == "new") {
        if (parts.size() < 3) return kDiskNewUsage;
        std::vector<std::string> args(parts.begin() + 2, parts.end());
        auto const forced = std::remove(args.begin(), args.end(), "--force");
        bool const force = forced != args.end();
        args.erase(forced, args.end());
        if (args.empty()) return kDiskNewUsage;
        if (args.size() > 3) return kSurplusWords;
        const std::string& path = args[0];
        if (!is_safe_path(path)) return "ERR 403 path-traversal-blocked\n";
        std::string const fmt = (args.size() >= 2) ? args[1] : "data";
        DiskBacking backing = DiskBacking::Sector;
        if (args.size() >= 3) {
          if (args[2] == "flux")
            backing = DiskBacking::Flux;
          else if (args[2] != "sector")
            return "ERR 400 backing must be sector or flux\n";
        }
        // A blank disc over somebody's image cannot be undone.
        std::error_code ec;
        if (!force && std::filesystem::exists(path, ec))
          return "ERR 409 file-exists (add --force to replace it)\n";
        std::string const err = disk_create_new(path, fmt, backing);
        if (!err.empty()) return "ERR " + err + "\n";
        return "OK\n";
      }
      // Helper: resolve drive letter to unit (0=A, 1=B) or -1.
      auto resolve_unit = [&](const std::string& letter) -> int {
        if (letter.empty()) return -1;
        char const c = static_cast<char>(
            std::toupper(static_cast<unsigned char>(letter[0])));
        if (c == 'A') return 0;
        if (c == 'B') return 1;
        return -1;
      };
      auto disk_caps = [&](int unit) -> FluxSaveCaps {
        if (subcycle_bridge_active()) return flux_save_caps(unit);
        FluxSaveCaps caps;
        const t_drive& d = unit == 0 ? driveA : driveB;
        if (d.tracks > 0) {
          caps.present = true;
          caps.can_dsk = true;
        }
        return caps;
      };
      // Machine medium is authoritative (beads-lly6): pull into the host view
      // before tools read/edit; push after mutations. Lease owns pause through
      // the critical section (zx8h).
      auto with_synced_drive =
          [&](const std::string& letter, bool commit,
              const std::function<std::string(t_drive*)>& body) -> std::string {
        const int unit = resolve_unit(letter);
        if (unit < 0) return "ERR 400 invalid drive letter\n";
        t_drive* drv = unit == 0 ? &driveA : &driveB;
        CpcPauseLease lease;
        if (!lease.idle()) return z80_not_idle(lease);
        // Also when body() throws: the machine must not stay paused then.
        struct PutBack {
          CpcPauseLease& lease;
          ~PutBack() { lease.restore_run_state(); }
        } const put_back{lease};
        if (subcycle_bridge_active()) {
          subcycle_bridge_pull_drive_view(static_cast<uint8_t>(unit));
        }
        std::vector<uint8_t> snapshot;
        if (commit && subcycle_bridge_active() && drv->tracks > 0) {
          (void)dsk_to_bytes(drv, snapshot);
        }
        std::string result = body(drv);
        if (commit && result.rfind("OK", 0) == 0 && subcycle_bridge_active()) {
          if (!subcycle_bridge_push_drive_view(static_cast<uint8_t>(unit))) {
            subcycle_bridge_rollback_host_view(static_cast<uint8_t>(unit),
                                               snapshot);
            result = "ERR failed to update live FDC medium\n";
          }
        }
        return result;
      };

      if (parts[1] == "ls") {
        if (parts.size() < 3) return "ERR 400 usage: disk ls <A|B>\n";
        return with_synced_drive(
            parts[2], false, [&](t_drive* drv) -> std::string {
              // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP —
              // variable is mutated (out-param/compound-assign/loop/reference)
              std::string err;
              auto files = disk_list_files(drv, err);
              if (!err.empty()) return "ERR " + err + "\n";
              std::ostringstream resp;
              resp << "OK\n";
              for (const auto& f : files) {
                resp << f.display_name << " " << f.size_bytes;
                if (f.read_only) resp << " R/O";
                if (f.system) resp << " SYS";
                resp << "\n";
              }
              return resp.str();
            });
      }
      if (parts[1] == "cat") {
        if (parts.size() < 4)
          return "ERR 400 usage: disk cat <A|B> <filename>\n";
        return with_synced_drive(
            parts[2], false, [&](t_drive* drv) -> std::string {
              // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP —
              // variable is mutated (out-param/compound-assign/loop/reference)
              std::string err;
              auto raw = disk_read_file(drv, parts[3], err);
              if (!err.empty()) return "ERR " + err + "\n";
              // Check for AMSDOS header -- if present, skip it and report
              // actual length
              auto hdr_info = disk_parse_amsdos_header(raw);
              size_t offset = 0;
              size_t reported_size = raw.size();
              if (hdr_info.valid && raw.size() >= 128) {
                offset = 128;
                reported_size = hdr_info.file_length;
              }
              std::ostringstream resp;
              resp << "OK size=" << reported_size << "\n";
              resp << std::hex << std::uppercase << std::setfill('0');
              for (size_t i = offset;
                   i < raw.size() && (i - offset) < reported_size; i++) {
                if (i > offset) resp << ' ';
                resp << std::setw(2) << static_cast<unsigned>(raw[i]);
              }
              resp << "\n";
              return resp.str();
            });
      }
      if (parts[1] == "get") {
        if (parts.size() < 5)
          return "ERR 400 usage: disk get <A|B> <filename> <local_path>\n";
        if (parts.size() > 5) return kSurplusWords;
        return with_synced_drive(
            parts[2], false, [&](t_drive* drv) -> std::string {
              // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP —
              // variable is mutated (out-param/compound-assign/loop/reference)
              std::string err;
              auto raw = disk_read_file(drv, parts[3], err);
              if (!err.empty()) return "ERR " + err + "\n";
              // Strip AMSDOS header if present
              auto hdr_info = disk_parse_amsdos_header(raw);
              size_t offset = 0;
              size_t length = raw.size();
              if (hdr_info.valid && raw.size() >= 128) {
                offset = 128;
                length = hdr_info.file_length;
              }
              if (offset + length > raw.size()) length = raw.size() - offset;
              std::ofstream out(parts[4], std::ios::binary);
              if (!out) return "ERR failed to open " + parts[4] + "\n";
              out.write(reinterpret_cast<const char*>(raw.data() + offset),
                        static_cast<std::streamsize>(length));
              out.close();
              // Only the close says whether the last buffer reached the disk.
              if (!out) return "ERR 500 write-failed " + parts[4] + "\n";
              return "OK bytes=" + std::to_string(length) + "\n";
            });
      }
      if (parts[1] == "put") {
        static const char* const kPutUsage =
            "ERR 400 usage: disk put <A|B> <local_path> [cpc_filename] "
            "[auto|basic|binary|ascii]\n";
        if (parts.size() < 4 || parts.size() > 6) return kPutUsage;
        // The trailing type word is optional and so is the name before it:
        // `disk put A prog.bas ascii` names the type, not a file "ASCII".
        DiskPutMode mode = DiskPutMode::AUTO;
        size_t name_args = parts.size() - 4;
        if (name_args > 0 && disk_parse_put_mode(parts.back(), mode)) {
          --name_args;
        } else if (name_args > 1) {
          return kPutUsage;  // two extra words, the last not a type
        }
        // Made before the machine is held: on Windows this throws on a name
        // that is not UTF-8, and a lease left that way keeps it paused.
        std::filesystem::path const local_file(parts[3]);
        return with_synced_drive(
            parts[2], true, [&](t_drive* drv) -> std::string {
              const std::string& local_path = parts[3];
              std::string cpc_name;
              if (name_args == 1) {
                cpc_name = parts[4];
                // Uppercase it
                for (auto& c : cpc_name)
                  c = static_cast<char>(
                      std::toupper(static_cast<unsigned char>(c)));
              } else {
                cpc_name = disk_to_cpc_filename(local_path);
                if (cpc_name.empty())
                  return "ERR cannot derive CPC filename from path\n";
              }
              // A directory opens as a stream on POSIX and reads as empty, so
              // it used to land on the disc as an empty file with an OK.
              std::error_code ec;
              if (!std::filesystem::is_regular_file(local_file, ec))
                return "ERR cannot open " + local_path + "\n";
              // Read after a size check, not before: the biggest thing that
              // can fit on a CPC disc is ~200K, so a mistyped path pointing at
              // a DVD image should be refused, not pulled into memory first.
              constexpr uintmax_t kMaxPutBytes = 1024u * 1024u;
              auto const size = std::filesystem::file_size(local_file, ec);
              if (!ec && size > kMaxPutBytes)
                return "ERR file too large (" + std::to_string(size) +
                       " bytes, max " + std::to_string(kMaxPutBytes) + ")\n";
              std::ifstream in(local_path, std::ios::binary);
              if (!in) return "ERR cannot open " + local_path + "\n";
              std::vector<uint8_t> data;
              if (!read_rest(in, data))
                return "ERR cannot read " + local_path + "\n";
              in.close();
              std::string const err =
                  disk_put_file(drv, cpc_name, local_path, data, mode);
              if (!err.empty()) return "ERR " + err + "\n";
              return "OK\n";
            });
      }
      if (parts[1] == "rm") {
        if (parts.size() < 4)
          return "ERR 400 usage: disk rm <A|B> <filename>\n";
        return with_synced_drive(
            parts[2], true, [&](t_drive* drv) -> std::string {
              std::string const err = disk_delete_file(drv, parts[3]);
              if (!err.empty()) return "ERR " + err + "\n";
              return "OK\n";
            });
      }
      if (parts[1] == "info") {
        if (parts.size() < 4)
          return "ERR 400 usage: disk info <A|B> <filename>\n";
        return with_synced_drive(
            parts[2], false, [&](t_drive* drv) -> std::string {
              // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP —
              // variable is mutated (out-param/compound-assign/loop/reference)
              std::string err;
              auto raw = disk_read_file(drv, parts[3], err);
              if (!err.empty()) return "ERR " + err + "\n";
              auto info = disk_parse_amsdos_header(raw);
              if (!info.valid) return "ERR no valid AMSDOS header\n";
              char buf[256];
              const char* type_str = "unknown";
              switch (info.type) {
                case AmsdosFileType::BASIC:
                  type_str = "basic";
                  break;
                case AmsdosFileType::PROTECTED:
                  type_str = "protected";
                  break;
                case AmsdosFileType::BINARY:
                  type_str = "binary";
                  break;
                default:
                  break;
              }
              std::snprintf(
                  buf, sizeof(buf), "OK type=%s load=%04X exec=%04X size=%u\n",
                  type_str, info.load_addr, info.exec_addr, info.file_length);
              return std::string{buf};
            });
      }
      if (parts[1] == "sector") {
        if (parts.size() < 3)
          return "ERR 400 usage: disk sector (read|write|info) ...\n";

        if (parts[2] == "read") {
          // disk sector read <drive> <track> <side> <sector_id>
          if (parts.size() < 7)
            return "ERR 400 usage: disk sector read <drive> <track> <side> "
                   "<sector_id>\n";
          // Read before the machine is held.
          auto const trk = static_cast<unsigned int>(parse_number(parts[4]));
          auto const side = static_cast<unsigned int>(parse_number(parts[5]));
          std::optional<uint8_t> const id = parse_sector_id(parts[6]);
          if (!id) return "ERR 400 bad-sector-id (hex, e.g. C1)\n";
          uint8_t const sector_id = *id;
          return with_synced_drive(
              parts[3], false, [&](t_drive* drv) -> std::string {
                // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP —
                // variable is mutated
                // (out-param/compound-assign/loop/reference)
                std::string err;
                auto data = disk_sector_read(drv, trk, side, sector_id, err);
                if (!err.empty()) return "ERR " + err + "\n";
                std::ostringstream resp;
                resp << "OK size=" << data.size() << "\n";
                resp << std::hex << std::uppercase << std::setfill('0');
                for (size_t i = 0; i < data.size(); i++) {
                  if (i > 0) resp << ' ';
                  resp << std::setw(2) << static_cast<unsigned>(data[i]);
                }
                resp << "\n";
                return resp.str();
              });
        }
        if (parts[2] == "write") {
          // disk sector write <drive> <track> <side> <sector_id> <hex_data>
          if (parts.size() < 8)
            return "ERR 400 usage: disk sector write <drive> <track> <side> "
                   "<sector_id> <hex_data>\n";
          // Read before the machine is held.
          auto const trk = static_cast<unsigned int>(parse_number(parts[4]));
          auto const side = static_cast<unsigned int>(parse_number(parts[5]));
          std::optional<uint8_t> const id = parse_sector_id(parts[6]);
          if (!id) return "ERR 400 bad-sector-id (hex, e.g. C1)\n";
          uint8_t const sector_id = *id;
          auto const hex = ipc_args::parse_hex_bytes(parts, 7);
          if (!hex) return kBadHex;
          std::vector<uint8_t> const data(hex->begin(), hex->end());
          return with_synced_drive(
              parts[3], true, [&](t_drive* drv) -> std::string {
                // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP —
                // variable is mutated
                // (out-param/compound-assign/loop/reference)
                std::string err =
                    disk_sector_write(drv, trk, side, sector_id, data);
                if (!err.empty()) return "ERR " + err + "\n";
                return "OK\n";
              });
        }
        if (parts[2] == "info") {
          // disk sector info <drive> <track> <side>
          if (parts.size() < 6)
            return "ERR 400 usage: disk sector info <drive> <track> <side>\n";
          // Read before the machine is held.
          auto const trk = static_cast<unsigned int>(parse_number(parts[4]));
          auto const side = static_cast<unsigned int>(parse_number(parts[5]));
          return with_synced_drive(
              parts[3], false, [&](t_drive* drv) -> std::string {
                // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP —
                // variable is mutated
                // (out-param/compound-assign/loop/reference)
                std::string err;
                auto sectors = disk_sector_info(drv, trk, side, err);
                if (!err.empty()) return "ERR " + err + "\n";
                std::ostringstream resp;
                resp << "OK sectors=" << sectors.size() << "\n";
                resp << std::hex << std::uppercase << std::setfill('0');
                for (const auto& s : sectors) {
                  resp << "C=" << std::setw(2) << static_cast<unsigned>(s.C)
                       << " H=" << std::setw(2) << static_cast<unsigned>(s.H)
                       << " R=" << std::setw(2) << static_cast<unsigned>(s.R)
                       << " N=" << std::setw(2) << static_cast<unsigned>(s.N)
                       << " size=" << std::dec << s.size << "\n";
                  resp << std::hex;  // reset for next iteration
                }
                return resp.str();
              });
        }
        return "ERR 400 unknown sector subcommand (read|write|info)\n";
      }
      if (parts[1] == "status") {
        if (parts.size() < 3) return "ERR 400 usage: disk status <A|B>\n";
        const int unit = resolve_unit(parts[2]);
        if (unit < 0) return "ERR 400 invalid drive letter\n";
        CpcPauseLease lease;
        if (!lease.idle()) return z80_not_idle(lease);
        // A just-issued `load` only queues the FDC insert. Apply it while
        // idle so caps match the disc the agent thinks is mounted.
        subcycle_bridge_apply_pending_media();
        const FluxSaveCaps caps = disk_caps(unit);
        lease.restore_run_state();
        const char* backing = "empty";
        if (caps.present) backing = caps.can_scp ? "flux" : "sector";
        std::ostringstream resp;
        resp << "OK present=" << (caps.present ? 1 : 0)
             << " backing=" << backing << " can_dsk=" << (caps.can_dsk ? 1 : 0)
             << " can_scp=" << (caps.can_scp ? 1 : 0)
             << " can_hfe=" << (caps.can_hfe ? 1 : 0) << "\n";
        return resp.str();
      }
      if (parts[1] == "save") {
        if (parts.size() < 4)
          return "ERR 400 usage: disk save <A|B> <path> [dsk|scp|hfe]\n";
        if (parts.size() > 5) return kSurplusWords;
        const int unit = resolve_unit(parts[2]);
        if (unit < 0) return "ERR 400 invalid drive letter\n";
        const std::string& path = parts[3];
        if (!is_safe_path(path)) return "ERR 403 path-traversal-blocked\n";
        std::string fmt_name = parts.size() >= 5 ? parts[4] : "dsk";
        for (auto& c : fmt_name)
          c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        SaveFormat fmt = SaveFormat::Dsk;
        if (fmt_name == "dsk") {
          fmt = SaveFormat::Dsk;
        } else if (fmt_name == "scp") {
          fmt = SaveFormat::Scp;
        } else if (fmt_name == "hfe") {
          fmt = SaveFormat::Hfe;
        } else {
          return "ERR 400 format must be dsk, scp, or hfe\n";
        }
        CpcPauseLease lease;
        if (!lease.idle()) return z80_not_idle(lease);
        subcycle_bridge_apply_pending_media();
        const FluxSaveCaps caps = disk_caps(unit);
        const bool allowed = (fmt == SaveFormat::Dsk && caps.can_dsk) ||
                             (fmt == SaveFormat::Scp && caps.can_scp) ||
                             (fmt == SaveFormat::Hfe && caps.can_hfe);
        if (!allowed) {
          lease.restore_run_state();
          if (!caps.present && fmt == SaveFormat::Dsk)
            return "ERR 404 empty-drive\n";
          return "ERR 409 save-format-unavailable\n";
        }
        std::string err;
        bool ok = false;
        if (subcycle_bridge_active()) {
          ok = flux_save_to_file(unit, fmt, path, err);
        } else {
          ok = dsk_save(path, unit == 0 ? &driveA : &driveB) == 0;
          if (!ok) err = "write error";
        }
        lease.restore_run_state();
        if (!ok) return "ERR 500 " + err + "\n";
        return "OK\n";
      }
      if (parts[1] == "eject") {
        if (parts.size() < 3) return "ERR 400 usage: disk eject <A|B>\n";
        const int unit = resolve_unit(parts[2]);
        if (unit < 0) return "ERR 400 invalid drive letter\n";
        CpcPauseLease lease;
        if (!lease.idle()) return z80_not_idle(lease);
        dsk_eject(unit == 0 ? &driveA : &driveB);
        // dsk_eject only queues FDC unmount for the next frame. Apply now
        // while the Z80 is idle so the next IPC command cannot pull
        // the disc back into the host view. This must run BEFORE clearing
        // CPC.driveA/B.file below: the deferred apply flushes any dirty
        // sectors back to that path (flush_dirty_media_unit), so clearing
        // it first would make the flush a silent no-op and drop the writes.
        subcycle_bridge_apply_pending_media();
        slot_clear(unit == 0 ? CPC.driveA : CPC.driveB);
        DiscWritesWent const went =
            subcycle_bridge_disc_writes_went(static_cast<uint8_t>(unit));
        lease.restore_run_state();
        if (went.unsaved) return "OK unsaved=1\n";
        if (!went.saved_as.empty())
          return "OK saved=" + quoted_path(went.saved_as) + "\n";
        return "OK\n";
      }
      return "ERR 400 unknown disk subcommand\n";
    }

    // --- WAV audio recording ---
    if (cmd == "record" && parts.size() >= 2) {
      if (parts[1] == "wav") {
        if (parts.size() < 3)
          return "ERR 400 missing-action (start|stop|status)\n";
        if (parts[2] == "start") {
          if (parts.size() < 4) return "ERR 400 missing-path\n";
          if (parts.size() > 4) return kSurplusWords;
          // Clamped like DevTools' Recording Controls: the index is a
          // config value.
          uint32_t const rate =
              SAMPLE_RATES[CPC.snd_playback_rate < SAMPLE_RATE_COUNT
                               ? CPC.snd_playback_rate
                               : 2];
          uint16_t const bits = CPC.snd_bits ? 16 : 8;
          uint16_t const channels = CPC.snd_stereo ? 2 : 1;
          auto err = g_wav_recorder.start(parts[3], rate, bits, channels);
          if (err.empty()) return "OK\n";
          return "ERR " + err + "\n";
        }
        if (parts[2] == "stop") {
          return record_stop_reply(g_wav_recorder.stop_and_report());
        }
        if (parts[2] == "status") {
          if (g_wav_recorder.is_recording()) {
            return "OK recording " + g_wav_recorder.current_path() + " " +
                   std::to_string(g_wav_recorder.bytes_written()) +
                   record_status_note(g_wav_recorder.truncated(),
                                      g_wav_recorder.error()) +
                   "\n";
          }
          return "OK idle\n";
        }
        return "ERR 400 bad-wav-cmd (start|stop|status)\n";
      }
      if (parts[1] == "ym") {
        if (parts.size() < 3)
          return "ERR 400 missing-action (start|stop|status)\n";
        if (parts[2] == "start") {
          if (parts.size() < 4) return "ERR 400 missing-path\n";
          if (parts.size() > 4) return kSurplusWords;
          auto err = g_ym_recorder.start(parts[3]);
          if (err.empty()) return "OK\n";
          return "ERR " + err + "\n";
        }
        if (parts[2] == "stop") {
          return record_stop_reply(g_ym_recorder.stop_and_report());
        }
        if (parts[2] == "status") {
          if (g_ym_recorder.is_recording()) {
            return "OK recording " + g_ym_recorder.current_path() + " " +
                   std::to_string(g_ym_recorder.frame_count()) + "\n";
          }
          return "OK idle\n";
        }
        return "ERR 400 bad-ym-cmd (start|stop|status)\n";
      }
      if (parts[1] == "avi") {
        if (parts.size() < 3)
          return "ERR 400 missing-action (start|stop|status)\n";
        if (parts[2] == "start") {
          if (parts.size() < 4) return "ERR 400 missing-path\n";
          if (parts.size() > 5) return kSurplusWords;
          int quality = 85;
          if (parts.size() == 5) {
            try {
              quality = parse_int(parts[4]);
            } catch (const std::exception&) {
              return kSurplusWords;  // most likely the rest of a path
            }
            if (quality < 1 || quality > 100)
              return "ERR 400 quality must be 1-100\n";
          }
          // Clamped like DevTools' Recording Controls: the index is a
          // config value.
          uint32_t const rate =
              SAMPLE_RATES[CPC.snd_playback_rate < SAMPLE_RATE_COUNT
                               ? CPC.snd_playback_rate
                               : 2];
          uint16_t const bits = CPC.snd_bits ? 16 : 8;
          uint16_t const channels = CPC.snd_stereo ? 2 : 1;
          auto err =
              g_avi_recorder.start(parts[3], quality, rate, channels, bits);
          if (err.empty()) return "OK\n";
          return "ERR " + err + "\n";
        }
        if (parts[2] == "stop") {
          return record_stop_reply(g_avi_recorder.stop_and_report());
        }
        if (parts[2] == "status") {
          if (g_avi_recorder.is_recording()) {
            return "OK recording " + g_avi_recorder.current_path() +
                   " frames=" + std::to_string(g_avi_recorder.frame_count()) +
                   " bytes=" + std::to_string(g_avi_recorder.bytes_written()) +
                   record_status_note(g_avi_recorder.truncated(),
                                      g_avi_recorder.error()) +
                   "\n";
          }
          return "OK idle\n";
        }
        return "ERR 400 bad-avi-cmd (start|stop|status)\n";
      }
      return "ERR 400 bad-record-cmd (wav|ym|avi)\n";
    }
    if (cmd == "record")
      return "ERR 400 usage: record (wav|ym|avi) (start|stop|status) [path]\n";

    // --- Poke commands ---
    if (cmd == "poke" && parts.size() >= 2) {
      if (parts[1] == "load" && parts.size() >= 3) {
        // Reconstruct path (may contain spaces if quoted, but split_ws breaks
        // on space) For simplicity, take everything after "poke load "
        size_t const pos = line.find("load ");
        if (pos == std::string::npos) return "ERR 400 bad-args\n";
        std::string path = line.substr(pos + 5);
        // Strip surrounding quotes if present
        if (path.size() >= 2 && path.front() == '"' && path.back() == '"') {
          path = path.substr(1, path.size() - 2);
        }
        auto err = g_poke_manager.load(path);
        if (err.empty()) {
          return "OK loaded " + std::to_string(g_poke_manager.games().size()) +
                 " games\n";
        }
        return "ERR " + err + "\n";
      }
      if (parts[1] == "list") {
        const auto& games = g_poke_manager.games();
        if (games.empty()) return "OK (no games loaded)\n";
        std::ostringstream resp;
        resp << "OK\n";
        for (const auto& game : games) {
          resp << game.title << "\n";
          for (const auto& poke : game.pokes) {
            resp << "  Poke: " << poke.description;
            resp << " [" << poke.values.size() << " value";
            if (poke.values.size() != 1) resp << "s";
            resp << "]";
            if (poke.needs_input()) resp << " [value-required]";
            if (poke.applied) resp << " [applied]";
            resp << "\n";
          }
        }
        return resp.str();
      }
      if (parts[1] == "apply" && parts.size() >= 3) {
        size_t game_idx;
        try {
          game_idx = static_cast<size_t>(parse_number(parts[2]));
        } catch (const std::invalid_argument&) {
          return "ERR 400 invalid game index\n";
        } catch (const std::out_of_range&) {
          return "ERR 400 game index out of range\n";
        }
        if (parts.size() >= 4 && parts[3] == "all") {
          int total_vals = 0;
          int needing_value = 0;
          int n = 0;
          // Under a lease alone, like every write (beads-nlho).
          if (!config_change_machine(IpcConfigHold::Lease, [&] {
                n = g_poke_manager.apply_all(
                    game_idx,
                    [](uint16_t a, uint8_t v) {
                      z80_write_mem(static_cast<word>(a), v);
                    },
                    [](uint16_t a) -> uint8_t {
                      return z80_read_mem_via_write_bank(static_cast<word>(a));
                    },
                    &total_vals, &needing_value);
              }))
            return err_with_context(409, "z80-not-idle");
          if (n < 0) return "ERR invalid game index\n";
          std::string reply = "OK applied " + std::to_string(n) + " pokes (" +
                              std::to_string(total_vals) + " values total)";
          if (needing_value > 0) {
            reply += ", " + std::to_string(needing_value) +
                     " skipped (value-required)";
          }
          return reply + "\n";
        }
        if (parts.size() >= 4) {
          size_t poke_idx;
          try {
            poke_idx = static_cast<size_t>(parse_number(parts[3]));
          } catch (const std::invalid_argument&) {
            return "ERR 400 invalid poke index\n";
          } catch (const std::out_of_range&) {
            return "ERR 400 poke index out of range\n";
          }
          std::optional<uint8_t> user_value;
          if (parts.size() >= 5) {
            unsigned int value = 256;
            try {
              value = parse_number(parts[4]);
            } catch (const std::exception&) {
              // Reported below, as a value out of range is.
            }
            if (value > 255) return "ERR 400 value must be 0-255\n";
            const auto& games = g_poke_manager.games();
            if (game_idx < games.size() &&
                poke_idx < games[game_idx].pokes.size() &&
                !games[game_idx].pokes[poke_idx].needs_input())
              return "ERR 400 this poke takes no value\n";
            user_value = static_cast<uint8_t>(value);
          }
          int n = 0;
          if (!config_change_machine(IpcConfigHold::Lease, [&] {
                n = g_poke_manager.apply(
                    game_idx, poke_idx,
                    [](uint16_t a, uint8_t v) {
                      z80_write_mem(static_cast<word>(a), v);
                    },
                    [](uint16_t a) -> uint8_t {
                      return z80_read_mem_via_write_bank(static_cast<word>(a));
                    },
                    user_value);
              }))
            return err_with_context(409, "z80-not-idle");
          if (n == PokeManager::kNeedsValue)
            return "ERR 400 value-required (poke apply <game> <poke> "
                   "<value>)\n";
          if (n < 0) return "ERR invalid index\n";
          return "OK applied " + std::to_string(n) + " values\n";
        }
        return "ERR 400 bad-args (poke apply <game> <poke|all> [value])\n";
      }
      if (parts[1] == "unapply" && parts.size() >= 4) {
        size_t game_idx, poke_idx;
        try {
          game_idx = static_cast<size_t>(parse_number(parts[2]));
          poke_idx = static_cast<size_t>(parse_number(parts[3]));
        } catch (const std::invalid_argument&) {
          return "ERR 400 invalid index\n";
        } catch (const std::out_of_range&) {
          return "ERR 400 index out of range\n";
        }
        int n = 0;
        if (!config_change_machine(IpcConfigHold::Lease, [&] {
              n = g_poke_manager.unapply(
                  game_idx, poke_idx, [](uint16_t a, uint8_t v) {
                    z80_write_mem(static_cast<word>(a), v);
                  });
            }))
          return err_with_context(409, "z80-not-idle");
        if (n < 0) return "ERR unapply failed (not applied or invalid index)\n";
        return "OK restored " + std::to_string(n) + " values\n";
      }
      if (parts[1] == "write" && parts.size() >= 4) {
        unsigned int addr;
        unsigned int val;
        try {
          addr = parse_number(parts[2]);
          val = parse_number(parts[3]);
        } catch (const std::invalid_argument&) {
          return "ERR 400 bad-args (poke write <addr> <value>)\n";
        } catch (const std::out_of_range&) {
          return "ERR 400 bad-args (poke write <addr> <value>)\n";
        }
        if (val > 255) return "ERR 400 value must be 0-255\n";
        if (!kcpc_host_write_machine(1, [addr, val] {
              z80_write_mem(static_cast<word>(addr), static_cast<byte>(val));
            }))
          return err_with_context(409, "z80-not-idle");
        return "OK\n";
      }
      return "ERR 400 bad-poke-cmd (load|list|apply|unapply|write)\n";
    }

    // --- Profile commands ---
    if (cmd == "profile") {
      if (parts.size() < 2)
        return "ERR 400 missing subcommand (list|current|load|save|delete)\n";
      if (parts[1] == "list") {
        auto names = g_profile_manager.list();
        std::string const cur = g_profile_manager.current();
        std::ostringstream resp;
        resp << "OK\n";
        for (const auto& n : names) {
          if (n == cur)
            resp << "* ";
          else
            resp << "  ";
          resp << n << "\n";
        }
        return resp.str();
      }
      if (parts[1] == "current") {
        std::string const cur = g_profile_manager.current();
        if (cur.empty()) return "OK (default)\n";
        return "OK " + cur + "\n";
      }
      if (parts[1] == "load") {
        if (parts.size() < 3) return "ERR 400 missing profile name\n";
        // ConfigProfileManager::load() is pure state application — it writes
        // CPC.model/ram_size/etc with no idle and no rebuild. At runtime
        // that races the Z80 thread and leaves banks/ASIC/ROMs on the old
        // machine (beads-x3ka). Hold a pause lease across the apply; when
        // the machine identity actually changed, rebuild on the main thread
        // like `config apply` / Options Apply.
        CpcPauseLease lease;
        if (!lease.idle()) return z80_not_idle(lease);
        unsigned int const old_model = CPC.model;
        unsigned int const old_ram = CPC.ram_size;

        auto err = g_profile_manager.load(parts[2]);
        if (!err.empty()) {
          lease.restore_run_state();
          return "ERR " + err + "\n";
        }

        bool const needs_rebuild =
            CPC.model != old_model || CPC.ram_size != old_ram;
        if (needs_rebuild) {
          // Drop any staged `config set model` — the profile already wrote
          // the live CPC.model, and ipc_drain_rebuild would otherwise
          // overwrite it with a stale pending value.
          g_pending_model.store(-1);
          // The rebuild takes a lease of its own on the main thread, which
          // would wait for this one to let go of the machine (beads-nhfy).
          std::string rebuild_err;
          bool const held_again =
              lease.lend([&] { rebuild_err = ipc_request_rebuild_and_wait(); });
          if (!rebuild_err.empty()) {
            // An in-flight rebuild may still finish after 504
            // rebuild-still-running. Leave the target identity in CPC.*
            // and stay paused so we do not lie about a machine the drain
            // is still building. Restore identity only when the rebuild
            // completed as a failure.
            const bool in_flight =
                rebuild_err.find("rebuild-still-running") != std::string::npos;
            if (!in_flight) {
              // Not while another holder has the machine: the board reads
              // CPC.model.
              if (held_again) {
                CPC.model = old_model;
                CPC.ram_size = old_ram;
              }
              lease.restore_run_state();
            }
            return rebuild_err;
          }
        } else {
          update_cpc_speed();
          if (CPC.InputMapper) CPC.InputMapper->set_joystick_emulation();
        }

        // Inner rebuild saw us already paused (outer lease), so it left the
        // machine stopped. Soft loads also stay paused under the lease.
        // Restore the caller's run state explicitly.
        lease.restore_run_state();
        return "OK\n";
      }
      if (parts[1] == "save") {
        if (parts.size() < 3) return "ERR 400 missing profile name\n";
        auto err = g_profile_manager.save(parts[2]);
        if (!err.empty()) return "ERR " + err + "\n";
        return "OK\n";
      }
      if (parts[1] == "delete") {
        if (parts.size() < 3) return "ERR 400 missing profile name\n";
        auto err = g_profile_manager.remove(parts[2]);
        if (!err.empty()) return "ERR " + err + "\n";
        return "OK\n";
      }
      return "ERR 400 unknown profile subcommand "
             "(list|current|load|save|delete)\n";
    }

    // --- Status command ---
    if (cmd == "status") {
      DriveViews drives;
      if (const char* why = shown_drives(drives))
        return std::string("ERR 503 ") + why + "\n";
      if (parts.size() >= 2 && parts[1] == "drives") {
        return "OK " + drive_status_detailed(drives) + "\n";
      }
      return "OK " + emulator_status_summary() +
             " gui=" + (g_headless ? "0" : "1") + "\n" +
             drive_status_summary(drives) + "\n";
    }

    // --- Config commands ---
    if (cmd == "config" && parts.size() >= 2) {
      if (parts[1] == "apply") {
        std::string const rebuild_err = ipc_request_rebuild_and_wait();
        if (!rebuild_err.empty()) return rebuild_err;
        return "OK\n";
      }
      if (parts[1] == "get" && parts.size() >= 3) {
        // The window mirror needs no machine fields. At startup the main
        // thread can still be writing them as it loads the configuration.
        auto const machine =
            is_window_key(parts[2]) ? IpcConfigMachine{} : ipc_config_machine();
        IpcConfigValue got;
        switch (ipc_config_get(parts[2], machine, got)) {
          case IpcConfigStatus::Ok:
            break;
          case IpcConfigStatus::NotReady:
            return "ERR 503 not-ready\n";
          case IpcConfigStatus::NoWindow:
            return "ERR 503 no-window\n";
          case IpcConfigStatus::UnknownKey:
          case IpcConfigStatus::BadValue:
          case IpcConfigStatus::NotIdle:  // set only
            return "ERR 400 unknown-config-key\n";
        }
        if (parts[2] == "kbd_layouts") {
          // One file per line, after the OK.
          return got.value.empty() ? "OK\n" : "OK\n" + got.value + "\n";
        }
        std::string resp = "OK " + got.value;
        if (got.has_pending) resp += " pending=" + got.pending;
        return resp + "\n";
      }
      if (parts[1] == "set" && parts.size() >= 4) {
        std::string value = parts[3];
        if (parts[2] == "m4_sd_path") {
          // The rest of the line, as a path may hold blanks; one word may be
          // in quotes, which are not part of it.
          size_t const pos = line.find("m4_sd_path ");
          if (pos == std::string::npos) return "ERR 400 bad-args\n";
          if (parts.size() > 4) value = line.substr(pos + 11);
        }
        IpcConfigEffect effect = IpcConfigEffect::Now;
        std::string note;
        switch (ipc_config_set(parts[2], value, effect, note,
                               IpcConfigHold::Lease)) {
          case IpcConfigStatus::Ok:
            break;
          case IpcConfigStatus::NotIdle:
            return err_with_context(409, "z80-not-idle");
          case IpcConfigStatus::NotReady:
            return "ERR 503 not-ready\n";
          case IpcConfigStatus::NoWindow:
            return "ERR 503 no-window\n";
          case IpcConfigStatus::BadValue:
            return "ERR 400 " + note + "\n";
          case IpcConfigStatus::UnknownKey:
            return "ERR 400 unknown-config-key\n";
        }
        return note.empty() ? "OK\n" : "OK (" + note + ")\n";
      }
      if (parts[1] == "save") {
        // Persist the configuration via the autosave-on-exit write-back
        // (printer/scr_window/serial from the captured intent). The target is
        // the file this session loaded, read from the copy published for this
        // thread (as `config get file` does). The save itself runs on the
        // main thread — see g_config_save_request.
        std::string path;
        {
          std::scoped_lock const lock(g_ipc_config_file.mutex);
          path = g_ipc_config_file.path;
        }
        // On macOS a config read from inside the app bundle is saved to the
        // profile config (koncpc_config_save_target), whose directories the
        // save creates: check that file, not the bundle's.
        const std::string target =
            path.empty() ? path : koncpc_config_save_target(path);
        switch (config_save_preflight(
            target,
            [](const std::string& p) { return access(p.c_str(), F_OK) == 0; },
            [](const std::string& p) { return access(p.c_str(), W_OK) == 0; },
            target != path)) {
          case ConfigSavePreflight::Ok:
            break;
          case ConfigSavePreflight::NoConfigFile:
            return "ERR 404 no-config-file\n";
          case ConfigSavePreflight::NotWritable:
            return "ERR 403 config-not-writable " + target + "\n";
        }
        path = target;
        // On the main thread (no caller today, but the wait would then be on
        // this very thread) save inline; anywhere else ask the drain.
        IpcConfigSaveResult result = IpcConfigSaveResult::Failed;
        if (std::this_thread::get_id() ==
            g_ipc_drain_thread.load(std::memory_order_relaxed)) {
          result = koncpc_save_configuration_preserving_intent()
                       ? IpcConfigSaveResult::Ok
                       : IpcConfigSaveResult::Failed;
        } else {
          result = ipc_request_config_save_and_wait();
        }
        switch (result) {
          case IpcConfigSaveResult::Ok: {
            // A config read from the macOS app bundle is saved to the
            // profile config (koncpc_config_write_path), which republishes
            // the file: name the one written.
            std::scoped_lock const lock(g_ipc_config_file.mutex);
            return "OK saved to " + g_ipc_config_file.path + "\n";
          }
          case IpcConfigSaveResult::Failed:
            return "ERR 500 config-save-failed " + path + "\n";
          case IpcConfigSaveResult::NotDrained:
            return "ERR 504 config-save-not-drained (main loop did not run)\n";
          case IpcConfigSaveResult::StillRunning:
            return "ERR 504 config-save-still-running\n";
        }
        return "ERR 500 config-save-failed " + path + "\n";
      }
      return "ERR 400 bad-config-cmd (get|set|apply|save)\n";
    }

    // --- Silicon Disc commands ---
    if (cmd == "sdisc" && parts.size() >= 2) {
      if (parts[1] == "status") {
        std::string const status =
            g_silicon_disc.enabled ? "enabled" : "disabled";
        std::string const allocated =
            g_silicon_disc.data ? "allocated" : "not-allocated";
        return "OK " + status + " " + allocated + " size=256K banks=4-7\n";
      }
      if (parts[1] == "clear") {
        if (!g_silicon_disc.enabled)
          return "ERR 400 silicon-disc-not-enabled\n";
        // The disc the CPC sees, not only the copy the next build loads
        // (beads-mtfy): the board's, changed with the machine held still.
        if (!config_change_machine(IpcConfigHold::Lease, [] {
              subcycle_bridge_silicon_disc_copy_in(nullptr);
            }))
          return err_with_context(409, "z80-not-idle");
        return "OK cleared 256K\n";
      }
      if (parts[1] == "save" && parts.size() >= 3) {
        if (!g_silicon_disc.enabled || !g_silicon_disc.data)
          return "ERR 400 silicon-disc-not-enabled\n";
        if (parts.size() > 3) return kSurplusWords;
        // Reject path traversal
        for (const auto& comp : std::filesystem::path(parts[2])) {
          if (comp == "..") return "ERR 403 path-traversal\n";
        }
        SiliconDisc image;  // copied out under the lease, written after it
        silicon_disc_init(image);
        bool saved = config_change_machine(IpcConfigHold::Lease, [&image] {
          subcycle_bridge_silicon_disc_copy_out(image.data);
        });
        if (!saved) {
          silicon_disc_free(image);
          return err_with_context(409, "z80-not-idle");
        }
        saved = silicon_disc_save(image, parts[2]);
        silicon_disc_free(image);
        if (saved) return "OK saved to " + parts[2] + "\n";
        return "ERR 500 save-failed\n";
      }
      if (parts[1] == "load" && parts.size() >= 3) {
        if (parts.size() > 3) return kSurplusWords;
        // Reject path traversal
        for (const auto& comp : std::filesystem::path(parts[2])) {
          if (comp == "..") return "ERR 403 path-traversal\n";
        }
        SiliconDisc image;  // read before the lease, copied in under it
        if (!silicon_disc_load(image, parts[2])) {
          silicon_disc_free(image);
          return "ERR 500 load-failed\n";
        }
        bool const loaded =
            config_change_machine(IpcConfigHold::Lease, [&image] {
              subcycle_bridge_silicon_disc_fit(true);  // a disabled disc too
              subcycle_bridge_silicon_disc_copy_in(image.data);
              ga_memory_manager();
            });
        silicon_disc_free(image);
        if (!loaded) return err_with_context(409, "z80-not-idle");
        return "OK loaded from " + parts[2] + "\n";
      }
      return "ERR 400 usage: sdisc (status|clear|save|load) [path]\n";
    }

    // --- Serial Interface commands ---
    if (cmd == "serial") {
      if (parts.size() < 2) {
        return "ERR 400 usage: serial (status|send|send_string|config)\n";
      }
      if (parts[1] == "status") {
        auto cfg = g_serial_interface.get_config();
        std::stringstream ss;
        // The card's own registers, read off the board (the `tape status`
        // precedent): what the CPC sees at $FADD, not a host-side model.
        Rs232Regs card{};
        card.rr0 = 0x04;  // no board yet: nothing in flight, nothing received
        if (subcycle::Machine* mach = subcycle_bridge_machine())
          rs232_peek(mach->rs232_card(), &card);
        ss << "OK enabled=" << (cfg.enabled ? 1 : 0)
           << " backend=" << static_cast<int>(cfg.backend_type)
           << " tx_empty=" << ((card.rr0 & 0x04) ? 1 : 0)
           << " rx_available=" << ((card.rr0 & 0x01) ? 1 : 0)
           << " rx_fifo=" << static_cast<int>(card.fifo_depth)
           << " rx_pending=" << g_serial_interface.rx_pending()
           << " rx_overrun=" << ((card.rr1 & 0x10) ? 1 : 0)
           << " baud=" << cfg.baud_rate;
        ss << " tx_dropped=" << g_serial_interface.tx_dropped();
        if (const auto backend = g_serial_interface.backend()) {
          ss << " backend_name=" << backend->name();
          ss << " backend_connected=" << (backend->connected() ? 1 : 0);
          ss << " backend_status=" << backend->status();
        }
        ss << "\n";
        return ss.str();
      }
      if ((parts[1] == "send" || parts[1] == "send_string") &&
          parts.size() >= 3) {
        // Queued for the card's RX FIFO; the bridge feeds it as the FIFO
        // has room.
        if (!g_serial_interface.host_wired())
          return "ERR 409 serial-card-not-on-host-wire\n";
        std::string bytes;
        if (parts[1] == "send") {
          int byte = 0;
          try {
            byte = parse_int(parts[2]);
          } catch (const std::invalid_argument&) {
            return "ERR 400 bad-byte\n";
          } catch (const std::out_of_range&) {
            return "ERR 400 bad-byte\n";
          }
          if (byte < 0 || byte > 255) return "ERR 400 byte must be 0-255\n";
          bytes.push_back(static_cast<char>(byte));
        } else {
          size_t const pos = line.find("send_string ");
          if (pos == std::string::npos) return "ERR 400 bad-args\n";
          bytes = line.substr(pos + 12);
        }
        size_t const queued = g_serial_interface.queue_rx(
            reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
        if (queued < bytes.size())
          return "ERR 507 rx-queue-full queued=" + std::to_string(queued) +
                 "\n";
        if (parts[1] == "send") return "OK sent byte " + parts[2] + "\n";
        return "OK sent " + std::to_string(bytes.size()) + " bytes\n";
      }
      if (parts[1] == "config") {
        if (parts.size() == 3 && parts[2] == "get") {
          auto cfg = g_serial_interface.get_config();
          std::stringstream ss;
          ss << "OK enabled=" << (cfg.enabled ? 1 : 0)
             << " backend=" << static_cast<int>(cfg.backend_type)
             << " device=" << cfg.device_path << " tcp_host=" << cfg.tcp_host
             << " tcp_port=" << cfg.tcp_port << " baud=" << cfg.baud_rate
             << "\n";
          return ss.str();
        }
        if (parts.size() >= 5 && parts[2] == "set") {
          if (parts[3] == "enabled") {
            auto cfg = g_serial_interface.get_config();
            cfg.enabled = (parse_int(parts[4]) != 0);
            g_serial_interface.set_config(cfg);
            g_serial_interface.apply_config();
            return "OK\n";
          }
          if (parts[3] == "backend") {
            auto cfg = g_serial_interface.get_config();
            cfg.backend_type =
                static_cast<SerialBackendType>(parse_int(parts[4]));
            g_serial_interface.set_config(cfg);
            g_serial_interface.apply_config();
            return "OK (reset to apply backend change)\n";
          }
          if (parts[3] == "baud") {
            auto cfg = g_serial_interface.get_config();
            cfg.baud_rate = parse_int(parts[4]);
            g_serial_interface.set_config(cfg);
            g_serial_interface.apply_config();
            return "OK\n";
          }
          return "ERR 400 unknown serial config key\n";
        }
        return "ERR 400 usage: serial config (get|set key value)\n";
      }
      return "ERR 400 usage: serial (status|send|send_string|config)\n";
    }

    // --- Plotter commands ---
    if (cmd == "plotter") {
      if (parts.size() < 2) {
        return "ERR 400 usage: plotter (status|export [path]|clear)\n";
      }
      if (parts[1] == "status") {
        // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
        // mutated (out-param/compound-assign/loop/reference)
        std::stringstream ss;
        PlotterViewStatus pv;
        if (!plotter_view_status(pv))
          return err_with_context(409, "z80-not-idle");
        ss << "OK pen=" << pv.pen << " pen_down=" << (pv.pen_down ? 1 : 0)
           << " x=" << pv.x << " y=" << pv.y << " segments=" << pv.segments
           << "\n";
        return ss.str();
      }
      if (parts[1] == "export") {
        if (parts.size() > 3) return kSurplusWords;
        std::string const path =
            (parts.size() >= 3) ? parts[2] : "plotter_output.svg";
        // Reject path traversal and absolute paths
        if (std::filesystem::path(path).is_absolute() ||
            path.find("..") != std::string::npos) {
          return "ERR 403 path-traversal-blocked\n";
        }
        PlotExportError err;
        if (plotter_view_export_svg(path, err)) {
          return "OK exported to " + path + "\n";
        }
        return std::string("ERR 500 export-failed ") + err.token() + " " +
               err.reason + "\n";
      }
      if (parts[1] == "clear") {
        if (!plotter_view_clear()) return err_with_context(409, "z80-not-idle");
        return "OK\n";
      }
      return "ERR 400 usage: plotter (status|export [path]|clear)\n";
    }

    // --- Enhanced search command (with wildcard support) ---
    if (cmd == "search" && parts.size() >= 3) {
      const std::string& submode = parts[1];
      // Collect pattern from remaining parts. --view= is a flag, not pattern
      // text: hex/text search scans DATA, so it needs the same RAM view
      // `mem read --view=ram` offers. Without it a search for a game variable's
      // value scans the firmware bytes of any paged-in ROM instead -- the exact
      // wrong-value class the RAM view exists to fix.
      bool search_ram_view = false;
      std::string pattern;
      for (size_t pi = 2; pi < parts.size(); pi++) {
        if (parts[pi].rfind("--view=", 0) == 0) {
          std::string const v = parts[pi].substr(7);
          if (v == "ram" || v == "write")
            search_ram_view = true;
          else if (v != "read")
            return "ERR 400 bad-view (read|ram)\n";
          continue;
        }
        if (!pattern.empty()) pattern += " ";
        pattern += parts[pi];
      }
      // Strip surrounding quotes
      if (pattern.size() >= 2 && pattern.front() == '"' &&
          pattern.back() == '"') {
        pattern = pattern.substr(1, pattern.size() - 2);
      }
      if (pattern.empty()) return "ERR 400 empty-pattern\n";

      SearchMode mode;
      if (submode == "hex")
        mode = SearchMode::HEX;
      else if (submode == "text")
        mode = SearchMode::TEXT;
      else if (submode == "asm")
        mode = SearchMode::ASM;
      else
        return "ERR 400 bad-search-mode (hex|text|asm)\n";

      if (mode == SearchMode::ASM) {
        // ASM mode uses disassembly infrastructure directly
        // NOLINTNEXTLINE(performance-unnecessary-copy-initialization): copy is
        // mutated after initialization (clang-tidy FP)
        std::string lower_pattern = pattern;
        for (auto& c : lower_pattern)
          c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        std::ostringstream resp;
        resp << "OK";
        int found = 0;
        // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
        // mutated (out-param/compound-assign/loop/reference)
        DisassembledCode dummy;
        std::vector<dword> dummy_eps;
        for (unsigned int addr = 0; addr <= 0xFFFF && found < 256;) {
          auto line = disassemble_one(addr, dummy, dummy_eps);
          std::string lower_instr = line.instruction_;
          for (auto& c : lower_instr)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
          bool match = false;
          // Glob match with ? for single char and * for any sequence
          size_t gpi = 0, gti = 0;
          size_t const plen = lower_pattern.size();
          size_t const tlen = lower_instr.size();
          size_t star_p = std::string::npos, star_t = 0;
          while (gti < tlen) {
            if (gpi < plen && (lower_pattern[gpi] == lower_instr[gti] ||
                               lower_pattern[gpi] == '?')) {
              gpi++;
              gti++;
            } else if (gpi < plen && lower_pattern[gpi] == '*') {
              star_p = gpi++;
              star_t = gti;
            } else if (star_p != std::string::npos) {
              gpi = star_p + 1;
              gti = ++star_t;
            } else {
              break;
            }
          }
          while (gpi < plen && lower_pattern[gpi] == '*') gpi++;
          match = (gpi == plen && gti == tlen);
          if (match) {
            resp << " " << std::hex << std::uppercase << std::setfill('0')
                 << std::setw(4) << addr << " " << line.instruction_;
            found++;
          }
          int sz = line.Size();
          sz = std::max(sz, 1);
          addr += static_cast<unsigned int>(sz);
        }
        resp << "\n";
        return resp.str();
      }

      if (mode == SearchMode::HEX) {
        // The engine skips what it cannot read; here that is a mistake to
        // report. `*` and a lone `?` are its own wildcards.
        std::string checked;
        for (const std::string& word : split_ws(pattern)) {
          if (word == "*" || word == "?") {
            checked += word + " ";
            continue;
          }
          auto const bytes =
              ipc_args::parse_hex_bytes({word}, 0, /*wildcards=*/true);
          if (!bytes) return kBadHexPattern;
          for (int const b : *bytes) {
            char buf[8];
            snprintf(buf, sizeof(buf), b < 0 ? "?? " : "%02X ", b & 0xFF);
            checked += buf;
          }
        }
        pattern = checked;
      }

      // HEX / TEXT mode: read full 64K into buffer
      std::vector<uint8_t> membuf(65536);
      for (size_t i = 0; i < 65536; i++) {
        membuf[i] = search_ram_view
                        ? z80_read_mem_via_write_bank(static_cast<word>(i))
                        : z80_read_mem(static_cast<word>(i));
      }
      auto results =
          search_memory(membuf.data(), membuf.size(), pattern, mode, 256);
      std::ostringstream resp;
      resp << "OK";
      for (const auto& r : results) {
        resp << " " << std::hex << std::uppercase << std::setfill('0')
             << std::setw(4) << r.address;
      }
      resp << "\n";
      return resp.str();
    }

    // --- ROM slot management ---
    if (cmd == "rom" && parts.size() >= 2) {
      if (parts[1] == "list") {
        // rom_file is written by rom load/unload and the rebuild under a
        // lease; snapshot it under the same lease (beads-nzhe review r4).
        CpcPauseLease lease;
        if (!lease.idle()) return z80_not_idle(lease);
        std::ostringstream oss;
        oss << "OK";
        for (int i = 0; i < MAX_ROM_SLOTS; i++) {
          oss << " " << i << "=";
          if (CPC.rom_file[i].empty()) {
            oss << "(empty)";
          } else {
            oss << CPC.rom_file[i];
          }
        }
        oss << "\n";
        lease.restore_run_state();
        return oss.str();
      }
      if (parts[1] == "load" && parts.size() >= 4) {
        int slot = -1;
        try {
          slot = parse_int(parts[2]);
        } catch (const std::exception&) {
        }
        if (slot < 0 || slot >= MAX_ROM_SLOTS)
          return "ERR 400 slot must be 0-31\n";
        std::string path;
        for (size_t pi = 3; pi < parts.size(); pi++) {
          if (!path.empty()) path += " ";
          path += parts[pi];
        }
        // Strip surrounding quotes
        if (path.size() >= 2 && path.front() == '"' && path.back() == '"') {
          path = path.substr(1, path.size() - 2);
        }
        if (path.empty()) return "ERR 400 missing-path\n";
        if (!is_safe_path(path)) return "ERR 403 path-traversal-blocked\n";
        // Resolve relative paths against rom_path
        if (path[0] != '/' && path[0] != '\\' &&
            (path.size() < 2 || path[1] != ':')) {
          path = CPC.rom_path + "/" + path;
        }
        // Read outside the lease, by the reader the boot path uses.
        RomImageError why = RomImageError::None;
        auto image = read_expansion_rom(path, why);
        switch (why) {
          case RomImageError::None:
            break;
          case RomImageError::Missing:
            return "ERR 404 file-not-found\n";
          case RomImageError::TooShort:
            return "ERR 400 file-too-small\n";
          case RomImageError::TooBig:
            return "ERR 400 rom-too-big (max 16K)\n";
          case RomImageError::NotARom:
            return "ERR 400 not-a-valid-rom\n";
          case RomImageError::ReadError:
            return "ERR 400 rom-read-error\n";
        }
        // Mutate the live ROM table under a pause lease: a concurrent machine
        // rebuild (release_previous_machine) frees memmap_ROM, and a double
        // free here is the same crash class as beads-nzhe.
        CpcPauseLease lease;
        if (!lease.idle()) return z80_not_idle(lease);
        fit_expansion_rom(slot, std::move(image));
        CPC.rom_file[slot] = path;
        lease.restore_run_state();
        return "OK\n";
      }
      if (parts[1] == "unload" && parts.size() >= 3) {
        int slot = -1;
        try {
          slot = parse_int(parts[2]);
        } catch (const std::exception&) {
        }
        if (slot < 0 || slot >= MAX_ROM_SLOTS)
          return "ERR 400 slot must be 0-31\n";
        if (slot < 2) return "ERR 400 cannot-unload-system-rom\n";
        // Same lease as `rom load`: free under the pause so a rebuild cannot
        // free the same image concurrently (beads-nzhe).
        CpcPauseLease lease;
        if (!lease.idle()) return z80_not_idle(lease);
        // If this was the active upper ROM, repoint the bank at BASIC BEFORE
        // freeing the image: lock-free mem readers must never see
        // membank_read[3] dangling (beads-nzhe review r3).
        if (GateArray.upper_ROM == static_cast<unsigned char>(slot)) {
          pbExpansionROM = pbROMhi;
          if (!(GateArray.ROM_config & 0x08)) {
            memory_set_read_bank(3, pbExpansionROM);
          }
        }
        subcycle_bridge_attach_rom_slot(slot, nullptr);  // unfit it next:
        // the board must stop reading the image before it is released.
        byte* const old = memmap_ROM[slot];
        if (old != nullptr) {
          // Deferred free, not delete[]: a lock-free reader may still hold
          // this pointer (freed at the next build / shutdown).
          cpc_defer_free(old);
          memmap_ROM[slot] = nullptr;
        }
        CPC.rom_file[slot] = "";
        lease.restore_run_state();
        return "OK\n";
      }
      if (parts[1] == "info" && parts.size() >= 3) {
        int slot = -1;
        try {
          slot = parse_int(parts[2]);
        } catch (const std::exception&) {
        }
        if (slot < 0 || slot >= MAX_ROM_SLOTS)
          return "ERR 400 slot must be 0-31\n";
        // Read the image under a pause lease: `rom load/unload` frees it, and
        // a crc32 over a freed 16K is the same UAF class as beads-nzhe.
        CpcPauseLease lease;
        if (!lease.idle()) return z80_not_idle(lease);
        // Load the pointer once: `rom unload` replaces it under its own lease.
        byte const* const img = memmap_ROM[slot];
        if (img == nullptr) {
          lease.restore_run_state();
          return "OK slot=" + std::to_string(slot) + " loaded=false\n";
        }
        // Compute CRC32 of ROM data
        uLong crc = crc32(0L, nullptr, 0);
        crc = crc32(crc, img, 16384);
        std::string const path = CPC.rom_file[slot];
        lease.restore_run_state();
        char buf[64];
        snprintf(buf, sizeof(buf),
                 "OK slot=%d loaded=true size=16384 crc=%08lX", slot,
                 static_cast<unsigned long>(crc));
        return std::string(buf) + " path=" + path + "\n";
      }
      return "ERR 400 bad-rom-cmd (list|load|unload|info)\n";
    }

    if (cmd == "data" && parts.size() >= 2) {
      if (parts[1] == "mark" && parts.size() >= 5) {
        unsigned int const start = parse_number(parts[2]);
        unsigned int const end = parse_number(parts[3]);
        if (start > 0xFFFF || end > 0xFFFF || start > end)
          return "ERR 400 bad-range\n";
        DataType dtype;
        if (parts[4] == "bytes")
          dtype = DataType::BYTES;
        else if (parts[4] == "words")
          dtype = DataType::WORDS;
        else if (parts[4] == "text")
          dtype = DataType::TEXT;
        else
          return "ERR 400 bad-type (bytes|words|text)\n";
        std::string label;
        if (parts.size() >= 6) {
          for (size_t i = 5; i < parts.size(); i++) {
            if (!label.empty()) label += " ";
            label += parts[i];
          }
        }
        g_data_areas.mark(static_cast<uint16_t>(start),
                          static_cast<uint16_t>(end), dtype, label);
        return "OK\n";
      }
      if (parts[1] == "clear") {
        if (parts.size() < 3) return "ERR 400 usage: data clear <addr|all>\n";
        if (parts[2] == "all") {
          g_data_areas.clear_all();
        } else {
          unsigned int const start = parse_number(parts[2]);
          g_data_areas.clear(static_cast<uint16_t>(start));
        }
        return "OK\n";
      }
      if (parts[1] == "list") {
        auto areas = g_data_areas.list();
        std::ostringstream resp;
        resp << "OK count=" << areas.size() << "\n";
        for (const auto& a : areas) {
          char buf[64];
          const char* type_str = "bytes";
          if (a.type == DataType::WORDS)
            type_str = "words";
          else if (a.type == DataType::TEXT)
            type_str = "text";
          snprintf(buf, sizeof(buf), "%04X %04X %s", a.start, a.end, type_str);
          resp << buf;
          if (!a.label.empty()) resp << " " << a.label;
          resp << "\n";
        }
        return resp.str();
      }
      return "ERR 400 bad-data-cmd (mark|clear|list)\n";
    }

    // --- Graphics Finder commands ---
    if (cmd == "gfx" && parts.size() >= 2) {
      // Only view/paint need a machine: they show and change the RAM the CPU
      // has banked in at addr, ROMs ignored (`mem read --view=ram`, `mem
      // write`). decode/palette stay available before it is built.
      // gfx view <addr> <w> <h> <mode> <path> writes a BMP to path: same
      // traversal rule as every other file-writing command. Checked first, as
      // it needs no machine.
      if (parts[1] == "view" && parts.size() >= 7 && !is_safe_path(parts[6]))
        return "ERR 403 path-traversal-blocked\n";
      bool const needs_machine = parts[1] == "view" || parts[1] == "paint";
      if (needs_machine && !cpc_machine_ready())
        return err_with_context(409, "machine-not-ready");  // (beads-nzhe)
      auto const read_banked_ram = [](unsigned int addr, int len) {
        std::vector<uint8_t> bytes(static_cast<size_t>(len));
        for (int i = 0; i < len; i++)
          bytes[i] = z80_read_mem_via_write_bank(static_cast<word>(addr + i));
        return bytes;
      };

      if (parts[1] == "view" && parts.size() >= 6) {
        // gfx view <addr> <width_bytes> <height> <mode> [path]
        try {
          unsigned int const addr = parse_number(parts[2]);
          int const w = parse_int(parts[3]);
          int const h = parse_int(parts[4]);
          int const mode = parse_int(parts[5]);
          if (mode < 0 || mode > 2) return "ERR 400 mode must be 0-2\n";
          if (w <= 0 || w > 256) return "ERR 400 width must be 1-256 bytes\n";
          if (h <= 0 || h > 256) return "ERR 400 height must be 1-256 rows\n";

          GfxViewParams params;
          params.address = 0;  // the bytes read start at addr
          params.width = w;
          params.height = h;
          params.mode = mode;

          uint32_t palette[16];
          // Read under a pause lease: a concurrent rebuild frees the machine
          // and the gate above is check-then-use without it (beads-nzhe r4).
          std::vector<uint8_t> bytes;
          {
            CpcPauseLease lease;
            if (!lease.idle()) return z80_not_idle(lease);
            if (!cpc_machine_ready()) {
              lease.restore_run_state();
              return err_with_context(409, "machine-not-ready");
            }
            bytes = read_banked_ram(addr, w * h);
            gfx_get_palette_rgba(palette, 16);
            lease.restore_run_state();
          }
          std::vector<uint32_t> pixels;
          int const pixel_width =
              gfx_decode(bytes.data(), bytes.size(), params, palette, pixels);
          if (pixel_width == 0) return "ERR 500 decode failed\n";

          if (parts.size() >= 7) {
            // Export to BMP (file I/O stays outside the lease)
            if (!gfx_export_bmp(parts[6], pixels.data(), pixel_width, h)) {
              return "ERR 500 export failed\n";
            }
            char buf[128];
            snprintf(buf, sizeof(buf), "OK exported %dx%d to %s\n", pixel_width,
                     h, parts[6].c_str());
            return {buf};
          }

          // Return hex dump of first row as preview
          std::ostringstream resp;
          resp << "OK " << pixel_width << "x" << h << " mode=" << mode << "\n";
          return resp.str();
        } catch (const std::exception& e) {
          return std::string("ERR 400 ") + e.what() + "\n";
        }
      }
      if (parts[1] == "decode" && parts.size() >= 4) {
        // gfx decode <byte_hex> <mode> — decode a single byte
        try {
          unsigned int const byte_val = std::stoul(parts[2], nullptr, 16);
          int const mode = parse_int(parts[3]);
          uint8_t indices[8];
          int const count =
              gfx_decode_byte(static_cast<uint8_t>(byte_val), mode, indices);
          if (count == 0) return "ERR 400 invalid mode\n";
          std::ostringstream resp;
          resp << "OK";
          for (int i = 0; i < count; i++) {
            resp << " " << static_cast<int>(indices[i]);
          }
          resp << "\n";
          return resp.str();
        } catch (const std::exception& e) {
          return std::string("ERR 400 ") + e.what() + "\n";
        }
      }
      if (parts[1] == "paint" && parts.size() >= 8) {
        // gfx paint <addr> <width_bytes> <height> <mode> <x> <y> <color>
        // Note: parts indices are paint=1, addr=2, w=3, h=4, mode=5, x=6, y=7,
        // color=8 We need 9 parts total for the paint command
        if (parts.size() < 9)
          return "ERR 400 usage: gfx paint <addr> <w> <h> <mode> <x> <y> "
                 "<color>\n";
        try {
          unsigned int const addr = parse_number(parts[2]);
          int const w = parse_int(parts[3]);
          int const h = parse_int(parts[4]);
          int const mode = parse_int(parts[5]);
          int const x = parse_int(parts[6]);
          int const y = parse_int(parts[7]);
          int const color = parse_int(parts[8]);
          if (w <= 0 || w > 256) return "ERR 400 width must be 1-256 bytes\n";
          if (h <= 0 || h > 256) return "ERR 400 height must be 1-256 rows\n";

          GfxViewParams params;
          params.address = 0;  // the bytes read start at addr
          params.width = w;
          params.height = h;
          params.mode = mode;

          // Under a pause lease like gfx view (beads-nzhe r4).
          {
            CpcPauseLease lease;
            if (!lease.idle()) return z80_not_idle(lease);
            if (!cpc_machine_ready()) {
              lease.restore_run_state();
              return err_with_context(409, "machine-not-ready");
            }
            std::vector<uint8_t> const was = read_banked_ram(addr, w * h);
            std::vector<uint8_t> bytes = was;
            if (!gfx_paint(bytes.data(), bytes.size(), params, x, y,
                           static_cast<uint8_t>(color))) {
              lease.restore_run_state();
              return "ERR 400 paint failed (out of bounds?)\n";
            }
            for (size_t i = 0; i < bytes.size(); i++) {
              if (bytes[i] != was[i])
                z80_write_mem(static_cast<word>(addr + i), bytes[i]);
            }
            lease.restore_run_state();
          }
          return "OK\n";
        } catch (const std::exception& e) {
          return std::string("ERR 400 ") + e.what() + "\n";
        }
      }
      if (parts[1] == "palette") {
        // gfx palette — show current palette as #RRGGBBAA hex.
        // gfx_get_palette_rgba() packs each colour little-endian as
        // (r | g<<8 | b<<16 | a<<24), which is correct for the SDL RGBA32
        // surface used by `gfx decode`. Printing that uint32 with %08X,
        // however, emits it big-end-first (#AABBGGRR), transposing the red and
        // blue channels in the text. Unpack the bytes and print them in true
        // R,G,B,A order so the hex matches what the screen actually renders.
        uint32_t palette[16];
        if (cpc_machine_ready()) {
          // A Plus's colours are read from its ASIC: hold the machine.
          CpcPauseLease lease;
          if (!lease.idle()) return z80_not_idle(lease);
          gfx_get_palette_rgba(palette, 16);
          lease.restore_run_state();
        } else {
          gfx_get_palette_rgba(palette, 16);
        }
        std::ostringstream resp;
        resp << "OK\n";
        for (int i = 0; i < 16; i++) {
          uint32_t const c = palette[i];
          unsigned const r = c & 0xFF;
          unsigned const g = (c >> 8) & 0xFF;
          unsigned const b = (c >> 16) & 0xFF;
          unsigned const a = (c >> 24) & 0xFF;
          char buf[32];
          snprintf(buf, sizeof(buf), "%2d: #%02X%02X%02X%02X\n", i, r, g, b, a);
          resp << buf;
        }
        return resp.str();
      }
      return "ERR 400 bad-gfx-cmd (view|decode|paint|palette)\n";
    }

    // --- Session recording/playback ---
    if (cmd == "session" && parts.size() >= 2) {
      if (parts[1] == "record" && parts.size() >= 3) {
        if (parts.size() > 3) return kSurplusWords;
        if (!is_safe_path(parts[2])) return "ERR 403 path-traversal-blocked\n";
        if (g_session.state() != SessionState::IDLE)
          return "ERR 400 session-already-active\n";
        // Saves a snapshot first, then starts recording
        switch (session_start_recording(parts[2])) {
          case SessionStart::Ok:
            return "OK recording to " + parts[2] + "\n";
          case SessionStart::NotIdle:
            return err_with_context(409, "z80-not-idle");
          case SessionStart::SnapshotFailed:
            return "ERR 500 snapshot-save-failed\n";
          case SessionStart::SessionFailed:
            return "ERR 500 record-start-failed\n";
        }
      }
      if (parts[1] == "play" && parts.size() >= 3) {
        if (parts.size() > 3) return kSurplusWords;
        if (!is_safe_path(parts[2])) return "ERR 403 path-traversal-blocked\n";
        if (g_session.state() != SessionState::IDLE)
          return "ERR 400 session-already-active\n";
        // Loads the embedded snapshot, then starts the replay
        switch (session_start_playback(parts[2])) {
          case SessionStart::Ok:
            return "OK playing from " + parts[2] +
                   " frames=" + std::to_string(g_session.total_frames()) + "\n";
          case SessionStart::NotIdle:
            return err_with_context(409, "z80-not-idle");
          case SessionStart::SnapshotFailed:
            return "ERR 500 snapshot-load-failed\n";
          case SessionStart::SessionFailed:
            return "ERR 500 playback-start-failed\n";
        }
      }
      if (parts[1] == "stop") {
        SessionState const was = g_session.state();
        if (was == SessionState::IDLE) return "ERR 400 no-active-session\n";
        if (!session_stop()) return err_with_context(409, "z80-not-idle");
        if (was == SessionState::RECORDING && !g_session.error().empty())
          return "ERR 500 write-failed " + g_session.error() + "\n";
        // Nothing counts any more, so these are the recording's totals.
        if (was == SessionState::RECORDING)
          return "OK stopped recording (frames=" +
                 std::to_string(g_session.frame_count()) +
                 " events=" + std::to_string(g_session.event_count()) + ")\n";
        return "OK stopped playback\n";
      }
      if (parts[1] == "status") {
        // The frame runner counts frames and events as it runs them, and a
        // stop closes the file: copied while the machine is held.
        CpcPauseLease lease;
        if (!lease.idle()) return z80_not_idle(lease);
        SessionState const state = g_session.state();
        auto const frames = g_session.frame_count();
        auto const events = g_session.event_count();
        // A copy: a stop would change it as soon as the machine is let go.
        // NOLINTNEXTLINE(performance-unnecessary-copy-initialization)
        std::string const path = g_session.path();
        lease.restore_run_state();
        const char* state_str = "idle";
        if (state == SessionState::RECORDING)
          state_str = "recording";
        else if (state == SessionState::PLAYING)
          state_str = "playing";
        return std::string("OK state=") + state_str +
               " frames=" + std::to_string(frames) +
               " events=" + std::to_string(events) +
               " path=" + (path.empty() ? "(none)" : path) + "\n";
      }
      return "ERR 400 usage: session (record|play|stop|status) [path]\n";
    }

    // ── asm ──
    if (cmd == "asm" && parts.size() >= 2) {
      if (parts[1] == "text" && parts.size() >= 3) {
        // "asm text <source>" — set assembler source (rest of line after "asm
        // text ")
        size_t const offset = line.find("text ");
        if (offset == std::string::npos) return "ERR 400 bad-args\n";
        g_asm_source.set(line.substr(offset + 5));
        return "OK\n";
      }
      if (parts[1] == "load" && parts.size() >= 3) {
        if (parts.size() > 3) return kSurplusWords;
        const std::string& path = parts[2];
        if (has_path_traversal(path)) return "ERR 403 path-traversal\n";
        std::ifstream f(path);
        if (!f.good()) return "ERR 404 file-not-found\n";
        std::string content;
        if (!read_rest(f, content)) return "ERR 500 read-failed\n";
        g_asm_source.set(std::move(content));
        return "OK\n";
      }
      if (parts[1] == "assemble") {
        // One change, never beside a running frame or a rebuild (beads-tddf).
        AsmResult r =
            g_assembler.assemble(g_asm_source.text(), kcpc_host_write_machine);
        if (r.machine_busy) return err_with_context(409, "z80-not-idle");
        if (r.success) {
          char buf[128];
          int const len =
              snprintf(buf, sizeof(buf), "OK bytes=%d start=%04X end=%04X",
                       r.bytes_written, r.start_addr, r.end_addr);
          if (!r.warnings.empty()) {
            snprintf(buf + len, sizeof(buf) - len, " warnings=%zu",
                     r.warnings.size());
          }
          // Export symbols
          std::vector<std::pair<word, std::string>> exported;
          exported.reserve(r.symbols.size());
          for (auto& [name, addr] : r.symbols) {
            exported.emplace_back(addr, name);
          }
          g_symfile.addSymbols(exported);
          return std::string(buf) + "\n";
        }
        char buf[64];
        snprintf(buf, sizeof(buf), "ERR asm %d errors\n",
                 static_cast<int>(r.errors.size()));
        return {buf};
      }
      if (parts[1] == "errors") {
        // Run check without writing and report errors
        AsmResult const r = g_assembler.check(g_asm_source.text());
        std::string resp = "OK";
        for (auto& e : r.errors) {
          resp += " line=" + std::to_string(e.line) + " " + e.message + "\n";
        }
        if (r.errors.empty()) resp += " no-errors";
        for (auto& w : r.warnings) {
          resp += "\n line=" + std::to_string(w.line) + " " + w.message;
        }
        return resp + "\n";
      }
      if (parts[1] == "symbols") {
        AsmResult r = g_assembler.check(g_asm_source.text());
        std::string resp = "OK";
        for (auto& [name, addr] : r.symbols) {
          char buf[8];
          snprintf(buf, sizeof(buf), "=%04X", static_cast<unsigned>(addr));
          resp += " " + name + buf;
        }
        return resp + "\n";
      }
      if (parts[1] == "source") {
        return "OK " + g_asm_source.text() + "\n";
      }
      return "ERR 400 usage: asm (text|load|assemble|errors|symbols|source)\n";
    }

    // ── m4 ──
    if (cmd == "m4" && parts.size() >= 2) {
      if (parts[1] == "status") {
        int open_files = 0;
        for (auto& open_file : g_m4board.open_files) {
          if (open_file) open_files++;
        }
        std::string const sd_path = g_m4board.sd_root_path;
        std::ostringstream oss;
        oss << "OK enabled=" << (g_m4board.enabled ? 1 : 0)
            << " sd_path=" << (sd_path.empty() ? "(none)" : sd_path)
            << " dir=" << g_m4board.current_dir.get() << " files=" << open_files
            << "/" << M4Board::MAX_FILES - 1  // 0 is no descriptor
            << " cmds=" << g_m4board.cmd_count << "\n";
        return oss.str();
      }
      if (parts[1] == "ls") {
        if (g_m4board.sd_root_path.empty()) return "ERR 400 no-sd-path\n";
        // Inside a DSK container — list files from the disk image, not the host
        // FS
        if (g_m4board.container_type != M4Board::ContainerType::NONE &&
            g_m4board.container_drive) {
          // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
          // mutated (out-param/compound-assign/loop/reference)
          std::string err;
          std::vector<DiskFileEntry> files;
          if (cpc_with_machine_held([&] {
                if (g_m4board.container_drive)
                  files = disk_list_files(g_m4board.container_drive, err);
                return 0;
              }) != 0)
            return "ERR 409 z80-not-idle\n";
          if (!err.empty()) return "ERR 500 " + err + "\n";
          std::string resp = "OK\n";
          for (const auto& f : files) resp += f.display_name + "\n";
          return resp;
        }
        try {
          auto const dir = m4_sd_resolve(g_m4board.current_dir);
          if (!dir) return "ERR 403 path-traversal\n";
          std::string resp = "OK\n";
          for (const auto& entry :
               std::filesystem::directory_iterator(dir->host)) {
            std::string const name = m4_host_name(entry.path());
            if (name.empty() || name[0] == '.') continue;
            if (entry.is_directory())
              resp += ">" + name + "\n";
            else
              resp += name + "\n";
          }
          return resp;
        } catch (const std::system_error& e) {
          return "ERR 500 " + std::string(e.what()) + "\n";
        }
      }
      if (parts[1] == "cd" && parts.size() >= 3) {
        if (parts.size() > 3) return kSurplusWords;
        // Between two frames: the CPC's own M4 commands use the directory and
        // the disc image it may be in.
        M4CdResult result = M4CdResult::HostError;
        std::string error;
        if (cpc_with_machine_held([&] {
              result = m4board_change_dir(parts[2], error);
              return 0;
            }) != 0)
          return "ERR 409 z80-not-idle\n";
        switch (result) {
          case M4CdResult::Ok:
            return "OK " + g_m4board.current_dir.get() + "\n";
          case M4CdResult::NoSdPath:
            return "ERR 400 no-sd-path\n";
          case M4CdResult::Outside:
            return "ERR 403 path-traversal\n";
          case M4CdResult::InImage:
            return "ERR 400 cannot-cd-inside-container\n";
          case M4CdResult::NotADirectory:
            return "ERR 404 not-a-directory\n";
          case M4CdResult::BadImage:
            return "ERR 500 cannot-open-dsk\n";
          case M4CdResult::HostError:
            break;
        }
        return "ERR 500 " + error + "\n";
      }
      if (parts[1] == "reset") {
        if (!CPC.paused) return "ERR 400 pause-first\n";
        m4board_cleanup();
        m4board_reset();
        return "OK\n";
      }
      if (parts[1] == "wifi") {
        if (parts.size() < 3) {
          return std::string("OK ") + (g_m4board.network_enabled ? "1" : "0") +
                 "\n";
        }
        g_m4board.network_enabled = (parts[2] != "0");
        return "OK\n";
      }
      if (parts[1] == "http") {
        if (parts.size() < 3 || parts[2] == "status") {
          std::ostringstream oss;
          oss << "OK running=" << (g_m4_http.is_running() ? 1 : 0)
              << " port=" << g_m4_http.port() << " bind=" << g_m4_http.bind_ip()
              << "\n";
          return oss.str();
        }
        if (parts[2] == "start") {
          if (g_m4_http.is_running()) return "OK already-running\n";
          if (!g_m4_http.start(CPC.m4_http_port, CPC.m4_bind_ip))
            return "ERR 500 no-free-port\n";
          return "OK started\n";
        }
        if (parts[2] == "stop") {
          g_m4_http.stop();
          return "OK stopped\n";
        }
        return "ERR 400 usage: m4 http [start|stop|status]\n";
      }
      if (parts[1] == "ports") {
        auto mappings = g_m4_http.get_port_mappings_snapshot();
        if (mappings.empty()) return "OK count=0\n";
        std::ostringstream oss;
        oss << "OK count=" << mappings.size();
        for (const auto& m : mappings) {
          oss << " " << m.cpc_port << ":" << m.host_port
              << (m.user_override ? ":user" : ":auto")
              << (m.active ? ":active" : ":idle");
        }
        oss << "\n";
        return oss.str();
      }
      if (parts[1] == "port" && parts.size() >= 3) {
        if (parts[2] == "set" && parts.size() >= 5) {
          try {
            unsigned long const cpc_val = std::stoul(parts[3]);
            unsigned long const host_val = std::stoul(parts[4]);
            if (cpc_val < 1 || cpc_val > 65535)
              return "ERR 400 cpc port out of range (1-65535)\n";
            if (host_val < 1 || host_val > 65535)
              return "ERR 400 host port out of range (1-65535)\n";
            g_m4_http.set_port_mapping(static_cast<uint16_t>(cpc_val),
                                       static_cast<uint16_t>(host_val), true);
            return "OK\n";
          } catch (const std::exception& e) {
            return std::string("ERR 400 ") + e.what() + "\n";
          }
        }
        if (parts[2] == "del" && parts.size() >= 4) {
          try {
            unsigned long const cpc_val = std::stoul(parts[3]);
            if (cpc_val < 1 || cpc_val > 65535)
              return "ERR 400 port out of range (1-65535)\n";
            g_m4_http.remove_port_mapping(static_cast<uint16_t>(cpc_val));
            return "OK\n";
          } catch (const std::exception& e) {
            return std::string("ERR 400 ") + e.what() + "\n";
          }
        }
        return "ERR 400 usage: m4 port set <cpc> <host> | m4 port del <cpc>\n";
      }
      return "ERR 400 usage: m4 (status|ls|cd|reset|wifi|http|ports|port)\n";
    }

    // Unknown command — find closest match for "did you mean?" suggestion
    {
      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      std::string suggestion;
      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      size_t best_dist = SIZE_MAX;
      // Stack-based Levenshtein — command names are short (<20 chars)
      static constexpr size_t MAX_CMD_LEN = 32;
      size_t prev[MAX_CMD_LEN + 1], curr[MAX_CMD_LEN + 1];
      for (const auto& kv : g_ipc_commands) {
        const std::string& name = kv.first;
        size_t const n = cmd.size();
        size_t const m = name.size();
        if (n > MAX_CMD_LEN || m > MAX_CMD_LEN) continue;
        for (size_t j = 0; j <= m; j++) prev[j] = j;
        for (size_t i = 1; i <= n; i++) {
          curr[0] = i;
          for (size_t j = 1; j <= m; j++) {
            size_t const cost = (cmd[i - 1] == name[j - 1]) ? 0 : 1;
            size_t const del = prev[j] + 1;
            size_t const ins = curr[j - 1] + 1, sub = prev[j - 1] + cost;
            curr[j] =
                // NOLINTNEXTLINE(readability-avoid-nested-conditional-operator):
                // compact min() selection kept intentionally
                del < ins ? (del < sub ? del : sub) : (ins < sub ? ins : sub);
          }
          for (size_t j = 0; j <= m; j++) prev[j] = curr[j];
        }
        size_t const dist = prev[m];
        if (dist < best_dist && dist <= 3) {
          best_dist = dist;
          suggestion = name;
        }
      }
      std::string msg = "unknown-command: '" + cmd + "' is not recognized";
      if (!suggestion.empty()) msg += ". Did you mean '" + suggestion + "'?";
      msg += " (Type 'help' for a list of commands)";
      return "ERR 404 " + msg + "\n";
    }

  } catch (const std::invalid_argument& e) {
    std::string const val = e.what();
    std::string msg = "bad-number";
    if (!val.empty() && val != "stoi" && val != "stoul")
      msg += ": '" + val + "' is not a valid number";
    msg += " (accepted: 0x, $, &, # prefixes, decimal, or bare hex)";
    return err_with_context(400, msg);
  } catch (const std::out_of_range&) {
    return err_with_context(
        400, "number-out-of-range (value too large for target type)");
  } catch (const std::system_error& e) {
    // std::filesystem's: on Windows it throws on a path that is not UTF-8.
    return err_with_context(400, std::string("bad-path: ") + e.what());
  } catch (const std::exception& e) {
    // The last resort: an exception that left the server thread would end the
    // whole program.
    LOG_ERROR("IPC: '" << line << "' failed: " << e.what());
    return err_with_context(500, std::string("internal: ") + e.what());
  }
}
}  // namespace

KoncepcjaIpcServer::~KoncepcjaIpcServer() { stop(); }

void KoncepcjaIpcServer::start() {
  if (running.load()) return;
  running.store(true);
  g_ipc_instance = this;
  z80_set_breakpoint_hit_hook(&breakpoint_hit_hook);
  server_thread = std::thread(&KoncepcjaIpcServer::run, this);
}

void KoncepcjaIpcServer::stop() {
  running.store(false);
  if (g_ipc_instance == this) {
    // Video setup may have aborted before the first publication.
    std::scoped_lock const lock(g_ipc_window.mutex);
    g_ipc_window.publish(false);
  }
  if (server_thread.joinable()) server_thread.join();
  if (g_ipc_instance == this) {
    g_ipc_instance = nullptr;
    z80_set_breakpoint_hit_hook(nullptr);
  }
}

void KoncepcjaIpcServer::notify_breakpoint_hit(uint16_t pc, bool watchpoint,
                                               uint64_t arming_generation) {
  breakpoint_pc.store(pc);
  breakpoint_watchpoint.store(watchpoint);
  breakpoint_hit_generation.store(arming_generation);
  // Called from cpc_commit_breakpoint_stop(), under the pause mutex and after
  // the stop was checked against this epoch: no run can slip in between.
  breakpoint_hit_epoch.store(cpc_resume_epoch());
  breakpoint_hit.store(true);
}

bool KoncepcjaIpcServer::latched_hit_is_current() const {
  return breakpoint_hit_generation.load() == z80_breakpoint_generation() &&
         breakpoint_hit_epoch.load() == cpc_resume_epoch();
}

bool KoncepcjaIpcServer::breakpoint_hit_pending() const {
  // Agrees with consume_breakpoint_hit() on purpose: a hit stamped under a
  // previous arming is one the consumer would drop, so it must not count as
  // "a breakpoint is pending" and suppress `input key`'s resume.
  return breakpoint_hit.load() && latched_hit_is_current();
}

bool KoncepcjaIpcServer::consume_breakpoint_hit(uint16_t& pc,
                                                bool& watchpoint) {
  if (!breakpoint_hit.load()) return false;
  if (!latched_hit_is_current()) {
    // Fired under a breakpoint set that has since changed. Reporting it would
    // answer "did the breakpoint I just armed fire?" with someone else's hit,
    // which is how test_conditional_debug_matrix's carry step could pass while
    // measuring nothing (beads-6561). Or the machine was run out of the stop
    // it made, and an OK would be for a machine that is running (beads-1ew8).
    // Drop it and say no.
    breakpoint_hit.store(false);
    return false;
  }
  pc = breakpoint_pc.load();
  watchpoint = breakpoint_watchpoint.load();
  breakpoint_hit.store(false);
  return true;
}

// --- Frame step synchronization ---

uint64_t KoncepcjaIpcServer::arm_frame_step(int n, uint64_t after_serial) {
  std::lock_guard<std::mutex> const owner(frame_step_owner_mutex);
  if (frame_step_active.load()) return 0;
  frame_step_after_serial.store(after_serial);
  frame_step_remaining.store(n);
  uint64_t const ticket = frame_step_ticket.load() + 1;
  frame_step_ticket.store(ticket);
  // Last: the frame runner counts nothing until the step is whole.
  frame_step_active.store(true);
  return ticket;
}

bool KoncepcjaIpcServer::frame_step_running(uint64_t ticket) const {
  std::lock_guard<std::mutex> const owner(frame_step_owner_mutex);
  return frame_step_active.load() && frame_step_ticket.load() == ticket;
}

void KoncepcjaIpcServer::cancel_frame_step(uint64_t ticket) {
  std::lock_guard<std::mutex> const owner(frame_step_owner_mutex);
  if (frame_step_ticket.load() != ticket) return;
  frame_step_active.store(false);
  frame_step_remaining.store(0);
}

bool KoncepcjaIpcServer::frame_step_tick(uint64_t frame_kbd_serial) {
  if (!frame_step_active.load()) return false;
  // A frame that was already running when the step was armed began with an
  // older snapshot; it does not count (see frame_step_after_serial).
  if (frame_kbd_serial <= frame_step_after_serial.load()) return false;
  return frame_step_remaining.fetch_sub(1) - 1 <= 0;
}

void KoncepcjaIpcServer::notify_frame_step_done() {
  frame_step_active.store(false);
  frame_step_cv.notify_all();
}

void KoncepcjaIpcServer::wait_frame_step_done(uint64_t ticket) {
  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  std::unique_lock<std::mutex> lock(frame_step_mutex);
  // Bounded on purpose. The main loop only clears frame_step_active when the
  // hold counts down, and it stops counting the moment anything else pauses
  // the machine -- a breakpoint landing mid-hold is the common case. An
  // unbounded wait here therefore blocked the IPC connection FOREVER: `input
  // key a` with a breakpoint armed at a hot address (0x1BD9, the BASIC idle
  // poll) wedged the socket and every later command on it (beads-7983).
  // Poll instead, and abandon the step if the machine stopped under us; the
  // breakpoint's own pause is the caller's to observe via `wait bp`.
  auto const done = [this, ticket] { return !frame_step_running(ticket); };
  while (!done()) {
    if (frame_step_cv.wait_for(lock, std::chrono::milliseconds(50), done)) {
      return;
    }
    // cpc_stopped(), not CPC.paused: a pause lease held by another client
    // (a KCPC request, a UI action) pauses the machine for a moment and then
    // lets it run on. Taking that for a stop abandoned the step after a few
    // frames and left the machine running (beads-3o1.1).
    if (cpc_stopped()) {
      cancel_frame_step(ticket);
      return;
    }
    // stop() joins this thread: a long step must not hold the exit up.
    if (!running.load()) {
      cancel_frame_step(ticket);
      return;
    }
  }
}

KoncepcjaIpcServer::FrameStepWait KoncepcjaIpcServer::wait_frame_step_until(
    uint64_t ticket, std::chrono::steady_clock::time_point deadline,
    const std::function<bool()>& should_abort) {
  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  std::unique_lock<std::mutex> lock(frame_step_mutex);
  auto const done = [this, ticket] { return !frame_step_running(ticket); };
  for (;;) {
    // Sliced: notify_frame_step_done() signals without the mutex, so a wakeup
    // can be missed, and the stop conditions below are not signalled at all.
    auto const slice =
        std::min(deadline, std::chrono::steady_clock::now() +
                               std::chrono::milliseconds(kFrameStepPollMs));
    if (frame_step_cv.wait_until(lock, slice, done)) return FrameStepWait::Done;
    FrameStepWait why = FrameStepWait::Done;
    if (CPC.paused && breakpoint_hit_pending()) {
      why = FrameStepWait::Breakpoint;
    } else if (should_abort && should_abort()) {
      why = FrameStepWait::Aborted;
    } else if (std::chrono::steady_clock::now() >= deadline) {
      why = FrameStepWait::Timeout;
    } else {
      continue;
    }
    cancel_frame_step(ticket);
    return why;
  }
}

// --- Event system ---

void KoncepcjaIpcServer::update_event_flags() {
  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is mutated
  bool pc = false;
  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is mutated
  bool mem = false;
  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is mutated
  bool vbl = false;
  for (const auto& e : events) {
    if (e.trigger == EventTrigger::PC)
      pc = true;
    else if (e.trigger == EventTrigger::MEM_WRITE)
      mem = true;
    else if (e.trigger == EventTrigger::VBL)
      vbl = true;
  }
  has_pc_events.store(pc);
  has_mem_events.store(mem);
  has_vbl_events.store(vbl);
}

int KoncepcjaIpcServer::add_event(const IpcEvent& ev) {
  std::scoped_lock const lock(events_mutex);
  IpcEvent e = ev;
  e.id = next_event_id++;
  events.push_back(e);
  update_event_flags();
  return e.id;
}

bool KoncepcjaIpcServer::remove_event(int id) {
  std::scoped_lock const lock(events_mutex);
  for (auto it = events.begin(); it != events.end(); ++it) {
    if (it->id == id) {
      events.erase(it);
      update_event_flags();
      return true;
    }
  }
  return false;
}

std::vector<IpcEvent> KoncepcjaIpcServer::list_events() const {
  std::scoped_lock const lock(events_mutex);
  return events;
}

void KoncepcjaIpcServer::execute_event_command(const std::string& cmd) const {
  // Guard against infinite recursion (e.g. event triggers command that
  // re-triggers the same event: "event on mem=0xC000 mem write 0xC000 1")
  static thread_local int recursion_depth = 0;
  if (recursion_depth >= 4) {
    fprintf(stderr, "IPC event recursion limit reached, dropping: %s\n",
            cmd.c_str());
    return;
  }
  recursion_depth++;
  {
    // Restored however handle_command() leaves (refusals log themselves:
    // see refuse_event_command()).
    struct InEventCommand {
      bool const outer = t_in_event_command;
      InEventCommand() { t_in_event_command = true; }
      ~InEventCommand() { t_in_event_command = outer; }
      InEventCommand(const InEventCommand&) = delete;
      InEventCommand& operator=(const InEventCommand&) = delete;
    } const in_event;
    handle_command(cmd);
  }
  recursion_depth--;
}

// The three checks below share one shape: decide under events_mutex which
// commands are due (and drop the one-shots), then run them with the lock
// released. A command runs through handle_command(), and holding the lock
// across it deadlocked any command that edits the list, `event off` first.
void KoncepcjaIpcServer::check_pc_events(uint16_t pc) {
  if (!has_pc_events.load(std::memory_order_relaxed)) return;
  std::vector<std::string> due;
  {
    std::scoped_lock const lock(events_mutex);
    bool removed = false;
    for (auto it = events.begin(); it != events.end();) {
      if (it->trigger == EventTrigger::PC && it->address == pc) {
        due.push_back(it->command);
        if (it->one_shot) {
          it = events.erase(it);
          removed = true;
          continue;
        }
      }
      ++it;
    }
    if (removed) update_event_flags();
  }
  for (const auto& cmd : due) execute_event_command(cmd);
}

void KoncepcjaIpcServer::check_mem_write_events(uint16_t addr, uint8_t val) {
  if (!has_mem_events.load(std::memory_order_relaxed)) return;
  std::vector<std::string> due;
  {
    std::scoped_lock const lock(events_mutex);
    bool removed = false;
    for (auto it = events.begin(); it != events.end();) {
      if (it->trigger == EventTrigger::MEM_WRITE && it->address == addr &&
          (!it->match_value || it->value == val)) {
        due.push_back(it->command);
        if (it->one_shot) {
          it = events.erase(it);
          removed = true;
          continue;
        }
      }
      ++it;
    }
    if (removed) update_event_flags();
  }
  for (const auto& cmd : due) execute_event_command(cmd);
}

void KoncepcjaIpcServer::check_vbl_events() {
  if (!has_vbl_events.load(std::memory_order_relaxed)) return;
  std::vector<std::string> due;
  {
    std::scoped_lock const lock(events_mutex);
    bool removed = false;
    for (auto it = events.begin(); it != events.end();) {
      if (it->trigger == EventTrigger::VBL) {
        it->vbl_counter--;
        if (it->vbl_counter <= 0) {
          due.push_back(it->command);
          if (it->one_shot) {
            it = events.erase(it);
            removed = true;
            continue;
          }
          it->vbl_counter = it->vbl_interval;  // reset for next fire
        }
      }
      ++it;
    }
    if (removed) update_event_flags();
  }
  for (const auto& cmd : due) execute_event_command(cmd);
}

int KoncepcjaIpcServer::event_addresses(EventTrigger trigger, uint16_t* out,
                                        int max) const {
  const std::atomic<bool>& armed =
      trigger == EventTrigger::PC ? has_pc_events : has_mem_events;
  if (!armed.load(std::memory_order_relaxed)) return 0;
  std::scoped_lock const lock(events_mutex);
  int n = 0;
  for (const auto& e : events) {
    if (e.trigger != trigger || n >= max) continue;
    if (std::find(out, out + n, e.address) == out + n) out[n++] = e.address;
  }
  return n;
}

// Free functions for z80.cpp / main loop
void ipc_check_pc_events(uint16_t pc) {
  if (g_ipc_instance) g_ipc_instance->check_pc_events(pc);
}
void ipc_check_mem_write_events(uint16_t addr, uint8_t val) {
  if (g_ipc_instance) g_ipc_instance->check_mem_write_events(addr, val);
}
void ipc_check_vbl_events() {
  if (g_ipc_instance) g_ipc_instance->check_vbl_events();
}
int ipc_event_pc_addresses(uint16_t* out, int max) {
  return g_ipc_instance
             ? g_ipc_instance->event_addresses(EventTrigger::PC, out, max)
             : 0;
}
int ipc_event_mem_addresses(uint16_t* out, int max) {
  return g_ipc_instance ? g_ipc_instance->event_addresses(
                              EventTrigger::MEM_WRITE, out, max)
                        : 0;
}

namespace {
// The commands that touch neither the configuration nor the machine.
bool answers_during_start(const std::string& line) {
  auto const words = split_ws(line);
  if (words.empty()) return true;
  const std::string& cmd = words[0];
  return cmd == "ping" || cmd == "version" || cmd == "help" ||
         cmd == "commands";
}
}  // namespace

std::string KoncepcjaIpcServer::dispatch(const std::string& line) const {
  auto const held = [] {
    return g_commands_held.load(std::memory_order_acquire);
  };
  if (held() && !answers_during_start(line)) {
    // No lease and no lock: the start waits for nothing of ours.
    auto const give_up = std::chrono::steady_clock::now() +
                         g_commands_patience.load(std::memory_order_relaxed);
    while (held()) {
      if (!running.load()) return "ERR 503 shutting-down\n";
      if (std::chrono::steady_clock::now() >= give_up)
        return "ERR 409 machine-not-ready\n";
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  }
  return handle_command(line);
}

namespace {
// How long a wait on a socket lasts before the server looks at its stop flag.
constexpr int kStopCheckMs = 200;
// A client that sends nothing for this long is dropped.
constexpr auto kClientIdleTimeout = std::chrono::seconds(60);
// Connections the kernel holds while the server serves another.
constexpr int kListenBacklog = 16;

// Sends all of `reply`. The client socket is non-blocking, so a reply larger
// than what the socket buffers hold goes out in pieces as the client reads.
// False when the connection failed or the server is stopping.
bool send_reply(net::Socket s, const std::string& reply,
                const std::atomic<bool>& running) {
  auto const* p = reinterpret_cast<const std::uint8_t*>(reply.data());
  std::size_t left = reply.size();
  while (left > 0) {
    net::IoResult const r = net::send_some(s, p, left);
    if (r.status == net::IoStatus::kOk) {
      p += r.bytes;
      left -= r.bytes;
    } else if (r.status == net::IoStatus::kWouldBlock) {
      if (!running.load()) return false;
      net::wait_writable(s, kStopCheckMs);
    } else {
      return false;
    }
  }
  return true;
}

// The answer to a web browser: said once, and the connection is closed.
constexpr const char* kHttpRefused = "ERR 400 http-not-supported\n";
}  // namespace

void KoncepcjaIpcServer::run() {
  if (!net::startup()) return;

  net::Socket listener = net::kInvalidSocket;
  int bound_port = 0;
  for (int p = kBasePort; p < kBasePort + kMaxPortAttempts; p++) {
    // Room for a few connections waiting their turn: the server serves one at
    // a time, and with a backlog of 1 macOS reset a client's connection after
    // accepting its handshake whenever a second one was already waiting
    // (beads-x7ar).
    listener = net::listen_loopback(p, kListenBacklog);
    if (listener != net::kInvalidSocket) {
      bound_port = p;
      break;
    }
  }
  if (bound_port == 0) {
    LOG_ERROR("IPC: could not bind to any port in range "
              << kBasePort << "-" << (kBasePort + kMaxPortAttempts - 1));
    net::cleanup();
    return;
  }

  actual_port.store(bound_port);
  LOG_INFO("IPC: listening on port " << bound_port);

  while (running.load()) {
    if (!net::wait_readable(listener, kStopCheckMs)) continue;
    net::Socket const client = net::accept_client(listener);
    if (client == net::kInvalidSocket) continue;

    // Persistent connection: read lines until client disconnects, sends
    // "disconnect", or idle timeout.
    std::string buffer;
    // Set when a line outgrew the cap: its remaining bytes, through the next
    // newline, are dropped rather than run as a command of their own.
    bool discarding_line = false;
    std::uint8_t buf[1024];
    // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
    // mutated (out-param/compound-assign/loop/reference)
    bool client_quit = false;
    auto idle_deadline = std::chrono::steady_clock::now() + kClientIdleTimeout;
    while (running.load() && !client_quit) {
      // Waits in short slices, so stop() is not held up by a quiet client.
      if (!net::wait_readable(client, kStopCheckMs)) {
        if (std::chrono::steady_clock::now() >= idle_deadline) break;
        continue;
      }
      net::IoResult const r = net::recv_some(client, buf, sizeof(buf));
      if (r.status == net::IoStatus::kWouldBlock) continue;
      if (r.status != net::IoStatus::kOk) break;  // disconnected or error
      idle_deadline = std::chrono::steady_clock::now() + kClientIdleTimeout;
      buffer.append(reinterpret_cast<const char*>(buf), r.bytes);
      if (discarding_line) {
        size_t const nl = buffer.find('\n');
        if (nl == std::string::npos) {
          buffer.clear();
          continue;
        }
        buffer.erase(0, nl + 1);
        discarding_line = false;
      }
      // A line is capped at 4 MiB, so a client that never sends a newline
      // cannot grow this without bound on the single-threaded server. The
      // line is measured, not the buffer: its newline may already be here.
      constexpr size_t kMaxLineBytes = 4 * 1024 * 1024;
      size_t const first_nl = buffer.find('\n');
      if ((first_nl == std::string::npos ? buffer.size() : first_nl) >
          kMaxLineBytes) {
        if (http_guard::is_foreign_to_ipc(
                std::string_view(buffer).substr(0, first_nl))) {
          (void)send_reply(client, kHttpRefused, running);
          client_quit = true;
          break;
        }
        (void)send_reply(client, "ERR 400 line-too-long\n", running);
        if (first_nl == std::string::npos) {
          buffer.clear();
          discarding_line = true;
          continue;
        }
        buffer.erase(0, first_nl + 1);
      }

      // Extract and dispatch complete lines
      size_t pos;
      while ((pos = buffer.find('\n')) != std::string::npos) {
        std::string raw_line = buffer.substr(0, pos);
        buffer.erase(0, pos + 1);
        if (!raw_line.empty() && raw_line.back() == '\r') raw_line.pop_back();

        // Before the split: a request's path may hold semicolons.
        if (http_guard::is_foreign_to_ipc(raw_line)) {
          (void)send_reply(client, kHttpRefused, running);
          client_quit = true;
          break;
        }

        // Split on semicolons for command chaining
        auto cmds = split_semicolons(raw_line);
        for (const auto& cmd : cmds) {
          if (cmd == "disconnect") {
            client_quit = true;
            break;
          }
          auto reply = dispatch(cmd);
          (void)send_reply(client, reply, running);
        }
        if (client_quit) break;
      }
    }
    // Dispatch any trailing data without newline (for single-shot clients like
    // echo|nc)
    if (!client_quit && !buffer.empty() &&
        !http_guard::is_foreign_to_ipc(buffer)) {
      if (!buffer.empty() && buffer.back() == '\r') buffer.pop_back();
      auto cmds = split_semicolons(buffer);
      for (const auto& cmd : cmds) {
        if (cmd == "disconnect") break;
        auto reply = dispatch(cmd);
        (void)send_reply(client, reply, running);
      }
    }
    net::close_socket(client);
  }

  net::close_socket(listener);
  net::cleanup();
}
