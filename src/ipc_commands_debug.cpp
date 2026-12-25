// The DEBUG commands of the text IPC server: registers, memory, breakpoints,
// stepping, waiting, disassembly, traces and events.
// Each handler sits above the registration that names it, at the end of the file.
#include "ipc_commands.h"

#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "asic_debug.h"
#include "data_areas.h"
#include "debug_timers.h"
#include "disasm_export.h"
#include "expr_parser.h"
#include "gfx_finder.h"
#include "hw/crtc.h"
#include "hw/gate_array.h"
#include "hw/memory.h"
#include "hw/psg.h"
#include "hw/z80.h"
#include "ipc_args_testable.h"
#include "iui_host.h"
#include "kcpc/kcpc_host.h"
#include "koncepcja.h"
#include "search_engine.h"
#include "slotshandler.h"
#include "stringutils.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"
#include "symfile.h"
#include "trace.h"
#include "trace_step_testable.h"
#include "video_plugin.h"
#include "z80_disassembly.h"
#include "z80_view.h"

extern t_z80regs z80;
extern t_CPC CPC;
extern t_CRTC CRTC;
extern t_GateArray GateArray;
extern t_PSG PSG;

namespace ipc_commands {
namespace {
// One listing line of the data area at `pos`, not past `last`. `bytes` gets
// what was read, `line_bytes` how much of it the line shows.
std::string data_area_line(const DataArea& area, word pos, word last,
                           std::vector<uint8_t>& bytes, int& line_bytes) {
  int const most = area.type == DataType::TEXT ? 64 : 8;
  int const count = std::min({area.end - pos + 1, most, last - pos + 1});
  bytes.resize(count);
  for (int i = 0; i < count; i++)
    bytes[i] = z80_read_mem(static_cast<word>(pos + i));
  return DataAreaManager::format_area(area, pos, bytes.data(), bytes.size(),
                                      line_bytes);
}

// Puts the symbol for the address `line` refers to into `instr` in place of
// the number. False when that address has none.
bool name_reference(std::string& instr, const DisassembledLine& line) {
  if (line.ref_address_string_.empty()) return false;
  std::string const sym = g_symfile.lookupAddr(line.ref_address_);
  if (sym.empty()) return false;
  auto const at = instr.find(line.ref_address_string_);
  if (at != std::string::npos)
    instr.replace(at, line.ref_address_string_.size(), sym);
  return true;
}

// Upper bound on waiting for the Z80 thread to go idle before a step command
// touches machine state. Generous (a frame is 20ms); the point is that a stuck
// Z80 thread cannot hang the single-connection IPC server indefinitely.
constexpr int kStepIdleWaitMs = 1000;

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

// Every way out of a step-style command (`step`, `trace <n>`) leaves the
// machine stopped (a refused argument included), and as a stop somebody asked
// for: another holder that found the machine running must not run it again
// behind the debugger. The paths that run the machine themselves let go
// earlier; this then does nothing.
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

// trace <n> — the step-trace. Bounded twice: by count (kTraceMaxCount) and by
// wall clock (kTraceBudget), because the server handles one connection at a
// time with handle_command() inline and holds the pause lease throughout.
// Worst case is ~65536 lines of ~130 bytes (~8.5 MB) and kTraceBudget of
// stepping; on expiry the lines traced so far come back with truncated=1.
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

// A word an `add` command has no meaning for: refused, not skipped, so a
// breakpoint is never armed as something other than what was typed.
std::string unknown_word(const std::string& word) {
  return "ERR 400 unknown-word '" + word + "'\n";
}

constexpr const char* kBadPassCount = "ERR 400 pass must be 0 or more\n";
constexpr const char* kEmptyCondition = "ERR 400 bad-expr: empty condition\n";

// The clauses `bp add` and `wp add` take after the address: "if <expr>" (the
// words up to "pass" or the end) and "pass <N>", in either order.
struct BpClauses {
  std::string condition;  // empty: always
  std::unique_ptr<ExprNode> ast;
  int pass_count = 0;

  bool any() const { return ast != nullptr || pass_count > 0; }
};

// Reads parts[3] onwards. A word outside the clauses goes to `other_word`,
// which returns "" or the reply that refuses it. Returns "" or such a reply.
template <typename OtherWord>
std::string parse_bp_clauses(const std::vector<std::string>& parts,
                             BpClauses& out, OtherWord other_word) {
  ipc_args::AddClauses clauses =
      ipc_args::split_add_clauses(parts, 3, /*has_pass=*/true);
  for (const std::string& word : clauses.words) {
    std::string lower = word;
    for (auto& c : lower)
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    std::string refusal = other_word(word, lower);
    if (!refusal.empty()) return refusal;
  }
  if (clauses.pass) out.pass_count = parse_int(*clauses.pass);
  if (out.pass_count < 0) return kBadPassCount;
  if (clauses.has_if && clauses.condition.empty()) return kEmptyCondition;
  out.condition = std::move(clauses.condition);
  if (!out.condition.empty()) {
    std::string err;
    out.ast = expr_parse(out.condition, err);
    if (!out.ast) return "ERR 400 bad-expr: " + err + "\n";
  }
  return "";
}

std::string cmd_hash(const Words& parts, const std::string& /*line*/) {
  if (parts.size() < 2) return unknown_command(parts[0]);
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

std::string cmd_repaint(const Words& parts, const std::string& /*line*/) {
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

// What `reg` and `regs` have in common, or nothing when parts[1] is none of it.
std::optional<std::string> register_group(const Words& parts) {
  if (parts.size() < 2) return std::nullopt;
  if (parts[1] == "set") {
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
  if (parts[1] == "get") {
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
  if (parts[1] == "crtc") {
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
  if (parts[1] == "ga") {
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
    // VSYNC.
    snprintf(buf, sizeof(buf),
             " ROM_CFG=%02X RAM_CFG=%02X SL=%02X INT_DELAY=%02X",
             view.ga.ROM_config, view.ga.RAM_config, view.ga.sl_count,
             view.ga.hs_count & 0xFFU);
    resp << buf << "\n";
    return resp.str();
  }
  if (parts[1] == "psg") {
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
  if (parts[1] == "asic") {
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
  return std::nullopt;
}

std::string cmd_reg(const Words& parts, const std::string& /*line*/) {
  if (auto const reply = register_group(parts)) return *reply;
  return "ERR 400 usage: reg (get|set|crtc|ga|psg|asic) ...\n";
}

std::string cmd_regs(const Words& parts, const std::string& /*line*/) {
  if (auto const reply = register_group(parts)) return *reply;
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

std::string cmd_mem(const Words& parts, const std::string& /*line*/) {
  if (parts.size() >= 4 && parts[1] == "read") {
    // mem read <addr> <len> [--view=read|write] [--bank=N] [ascii]
    unsigned int const addr = parse_number(parts[2]);
    unsigned int const len = parse_number(parts[3]);
    // Addresses wrap at 64K, so a huge len only means a huge reply: cap it
    // (4 MiB keeps the multi-MB streaming reply working but bounds the
    // single-threaded server).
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
  if (parts.size() >= 4 && parts[1] == "write") {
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
  if (parts.size() >= 5 && parts[1] == "fill") {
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
  if (parts.size() >= 5 && parts[1] == "compare") {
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
  if (parts.size() >= 4 && parts[1] == "cpu-read") {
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
  if (parts.size() >= 4 && parts[1] == "cpu-write") {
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
  // --- Memory search ---
  if (parts.size() >= 5 && parts[1] == "find") {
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
      std::string const lower_pattern = stringutils::lower(pattern);
      std::ostringstream resp;
      resp << "OK";
      int found = 0;
      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      DisassembledCode dummy;
      std::vector<dword> dummy_eps;
      for (unsigned int addr = start; addr <= end && found < 32;) {
        auto line = disassemble_one(addr, dummy, dummy_eps);
        std::string const lower_instr = stringutils::lower(line.instruction_);
        bool const match =
            lower_pattern.find('*') != std::string::npos
                ? glob_match(lower_pattern, lower_instr)
                : lower_instr.find(lower_pattern) != std::string::npos;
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
  return "ERR 400 usage: mem "
         "(read|write|fill|compare|cpu-read|cpu-write|find) ...\n";
}

std::string cmd_disasm(const Words& parts, const std::string& /*line*/) {
  if (parts.size() < 2) return unknown_command(parts[0]);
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

    DisasmSymbolAt symbol_at;
    if (with_symbols)
      symbol_at = [](word addr) { return g_symfile.lookupAddr(addr); };
    std::string const result = disasm_export_source(
        static_cast<word>(start_addr), static_cast<word>(end_addr),
        symbol_at, /*with_bytes=*/true);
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
      char buf[32];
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
    // Capped like mem fill/compare: every other client waits for this one
    // reply.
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
        std::vector<uint8_t> membuf;
        int line_bytes = 0;
        std::string const formatted =
            data_area_line(*da, pos, 0xFFFF, membuf, line_bytes);
        resp << std::setfill('0') << std::setw(4) << std::hex << pos
             << ":          " << formatted << "\n";
        if (line_bytes == 0) line_bytes = 1;
        pos = static_cast<word>(pos + line_bytes);
      } else {
        auto line = disassemble_one(pos, code, entry_points);
        code.lines.insert(line);
        std::string instr = line.instruction_;
        if (with_symbols && name_reference(instr, line)) {
          resp << std::setfill('0') << std::setw(4) << std::hex
               << line.address_ << ": ";
          resp << std::setfill(' ') << std::setw(8) << line.opcode_ << " "
               << instr << "\n";
        } else {
          resp << line << "\n";
        }
        pos = static_cast<word>(pos + line.Size());
      }
    }
    return resp.str();
  }
  return unknown_command(parts[0]);
}

std::string cmd_bp(const Words& parts, const std::string& /*line*/) {
  if (parts.size() < 2)
    return "ERR 400 usage: bp (add <addr> [if <expr>] [pass <N>] | del "
           "<addr> | list | clear)\n";
  if (parts[1] == "add" && parts.size() >= 3) {
    unsigned int const addr = parse_number(parts[2]);
    BpClauses clauses;
    std::string refusal = parse_bp_clauses(
        parts, clauses,
        [](const std::string& word, const std::string& /*lower*/) {
          return unknown_word(word);
        });
    if (!refusal.empty()) return refusal;
    if (clauses.any()) {
      z80_add_breakpoint_cond(static_cast<word>(addr),
                              std::move(clauses.ast), clauses.condition,
                              clauses.pass_count);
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

std::string cmd_iobp(const Words& parts, const std::string& /*line*/) {
  if (parts.size() < 2) return "ERR 400 usage: iobp (add|del|clear|list)\n";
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
    // Everything after "if" is the expression.
    ipc_args::AddClauses const clauses =
        ipc_args::split_add_clauses(parts, 3, /*has_pass=*/false);
    for (const std::string& arg : clauses.words) {
      std::string argl = arg;
      for (auto& c : argl)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      if (argl == "in") {
        dir = IO_IN;
      } else if (argl == "out") {
        dir = IO_OUT;
      } else if (argl == "both") {
        dir = IO_BOTH;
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
    if (clauses.has_if && clauses.condition.empty()) return kEmptyCondition;
    const std::string& cond_str = clauses.condition;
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

std::string cmd_step(const Words& parts, const std::string& /*line*/) {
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
std::string cmd_trace(const Words& parts, const std::string& /*line*/) {
  if (parts.size() < 2) return "ERR 400 usage: trace (on|off|dump|on_crash|status|<n>)\n";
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
    try {
      if (!g_trace.is_active()) g_trace.enable(g_trace_default_size);
    } catch (const std::bad_alloc&) {
      lease.restore_run_state();
      return "ERR 500 out-of-memory\n";
    }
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

std::string cmd_wait(const Words& parts, const std::string& /*line*/) {
  if (parts.size() < 2) return "ERR 400 usage: wait (pc|mem|bp|vbl) ...\n";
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
  return "ERR 400 usage: wait (pc|mem|bp|vbl) ...\n";
}

// Event system: event on <trigger> <command>, event off <id>, event list
std::string cmd_event(const Words& parts, const std::string& line) {
  if (parts.size() < 2) return unknown_command(parts[0]);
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

std::string cmd_timer(const Words& parts, const std::string& /*line*/) {
  if (parts.size() < 2) return unknown_command(parts[0]);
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
std::string cmd_wp(const Words& parts, const std::string& /*line*/) {
  if (parts.size() < 2) return "ERR 400 usage: wp (add|del|clear|list)\n";
  if (parts[1] == "add" && parts.size() >= 3) {
    unsigned int const addr = parse_number(parts[2]);
    word len = 1;
    WatchpointType wtype = READWRITE;
    auto const type_or_length = [&](const std::string& arg,
                                    const std::string& lower) {
      if (lower == "r") {
        wtype = READ;
      } else if (lower == "w") {
        wtype = WRITE;
      } else if (lower == "rw") {
        wtype = READWRITE;
      } else {
        // Anything else is the length.
        unsigned long v = 0;
        try {
          v = parse_number(arg);
        } catch (const std::invalid_argument&) {
          return unknown_word(arg);
        }
        if (v < 1 || v > 0xFFFF)
          return std::string("ERR 400 length must be 1-65535\n");
        len = static_cast<word>(v);
      }
      return std::string();
    };
    BpClauses clauses;
    std::string refusal = parse_bp_clauses(parts, clauses, type_or_length);
    if (!refusal.empty()) return refusal;
    if (clauses.any()) {
      z80_add_watchpoint_cond(static_cast<word>(addr), len, wtype,
                              std::move(clauses.ast), clauses.condition,
                              clauses.pass_count);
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

// --- Symbol commands ---
std::string cmd_sym(const Words& parts, const std::string& /*line*/) {
  if (parts.size() < 2) return "ERR 400 usage: sym (load|add|del|list|lookup)\n";
  if (parts[1] == "load" && parts.size() >= 3) {
    if (!is_safe_path(parts[2])) return "ERR 403 path-traversal-blocked\n";
    if (parts.size() > 3) return kSurplusWords;
    if (const char* why = ipc_symbol_file_refusal(parts[2]))
      return std::string("ERR 400 ") + why + "\n";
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
    // Any case will do, as in `sym lookup`.
    word addr = 0;
    if (!g_symfile.delSymbol(parts[2]) &&
        g_symfile.lookupName(parts[2], addr) == 0)
      g_symfile.delSymbol(g_symfile.lookupAddr(addr));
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

// --- Stack command ---
std::string cmd_stack(const Words& parts, const std::string& /*line*/) {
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

std::string cmd_data(const Words& parts, const std::string& /*line*/) {
  if (parts.size() < 2) return unknown_command(parts[0]);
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
std::string cmd_gfx(const Words& parts, const std::string& /*line*/) {
  if (parts.size() < 2) return unknown_command(parts[0]);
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
        gfx_get_palette_rgba(gfx_read_plus_palette(), palette, 16);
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
      gfx_get_palette_rgba(gfx_read_plus_palette(), palette, 16);
      lease.restore_run_state();
    } else {
      gfx_get_palette_rgba(gfx_read_plus_palette(), palette, 16);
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

}  // namespace

void register_debug_commands() {
  register_command("regs", "DEBUG", "regs [get|set|crtc|ga|psg|asic] ...",
                   "Get all Z80 and core hardware registers",
                   "Returns a comprehensive list of all Z80 registers (AF, BC, "
                   "HL, etc.), alternate registers, "
                   "and core hardware states (Gate Array, CRTC, PSG). Data is "
                   "returned in space-separated key=val pairs.",
                   cmd_regs);

  register_command("reg", "DEBUG", "reg (get|set|crtc|ga|psg|asic) ...",
                   "Read, write or inspect CPU and hardware registers",
                   "Alias-oriented register access. Use 'reg get <R>' or 'reg "
                   "set <R> <V>'; hardware groups are crtc, ga, psg and asic.",
                   cmd_reg);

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
      "  ascii: also return a printable rendering.",
      cmd_mem);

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
                   "are refused at arm time.",
                   cmd_bp);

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
      "are refused at arm time.",
      cmd_wp);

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
      "Unknown names are refused at arm time.",
      cmd_iobp);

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
      "out at 5s.",
      cmd_wait);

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
      "ERR 409 frame-step-busy while another frame step runs.",
      cmd_step);

  register_command(
      "repaint", "DEBUG", "repaint [--screenshot PATH]",
      "Force screen render from current RAM state (no CPU advancement)",
      "Re-renders the CPC display from the current CRTC registers and video "
      "RAM "
      "contents without advancing the Z80 CPU. Useful when the CPU is paused "
      "and "
      "the display surface may not reflect the latest writes to screen "
      "memory.\n"
      "  --screenshot PATH  Save the repainted frame as a PNG file.",
      cmd_repaint);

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
      "  export:         Export address range as Z80 assembly source file.",
      cmd_disasm);

  register_command("sym", "DEBUG",
                   "sym load <path> | sym add <addr> <name> | sym del <name> | "
                   "sym list [filter] | sym lookup <addr_or_name>",
                   "Manage symbol table",
                   "Load .sym files, add/delete symbols, list with optional "
                   "filter, or look up by address or name.",
                   cmd_sym);

  register_command("data", "DEBUG",
                   "data mark <start> <end> <bytes|words|text> [label] | data "
                   "clear <addr|all> | data list",
                   "Mark memory regions as data for disassembly",
                   "Marks address ranges so the disassembler formats them as "
                   "data (bytes, words or text) instead of code.",
                   cmd_data);

  register_command("stack", "DEBUG", "stack [depth]", "Walk call stack",
                   "Heuristic stack walk from SP upward. Shows return "
                   "addresses with [call] markers and symbol names.\n"
                   "  Default depth: 16, max: 128.",
                   cmd_stack);

  register_command(
      "trace", "DEBUG",
      "trace on [buffer_size] | trace off | trace dump <path> | trace on_crash "
      "<path> | trace status | trace <n>",
      "Z80 instruction trace",
      "Ring-buffer execution trace (default 65536 entries). Records every\n"
      "retired instruction (PC + A/F/BC/DE/HL/SP + opcode).\n"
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
      "            0x1E3). Below 1 is bad-count.",
      cmd_trace);

  register_command("timer", "DEBUG", "timer list | timer clear", "Debug timers",
                   "List debug timers with hit count, last/min/max/average "
                   "elapsed times. Clear all timers.",
                   cmd_timer);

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
                   "  list: Show all registered events.",
                   cmd_event);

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
                   "Useful for deterministic regression testing.",
                   cmd_hash);

  register_command(
      "gfx", "DEBUG",
      "gfx view <addr> <w> <h> <mode> [path] | gfx decode <hex> <mode> | gfx "
      "paint <addr> <w> <h> <mode> <x> <y> <color> | gfx palette",
      "Graphics finder and pixel tools",
      "Decode CPC pixel data at any address in Mode 0/1/2.\n"
      "  view:    Render pixel block, optionally export to BMP.\n"
      "  decode:  Decode a hex byte into pixel values for a given mode.\n"
      "  paint:   Write a pixel value at (x,y) in a pixel block.\n"
      "  palette: Show current 16-colour palette as RGBA hex.",
      cmd_gfx);
}
}  // namespace ipc_commands
