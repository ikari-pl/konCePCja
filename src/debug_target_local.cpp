// The local IDebugTarget: the machine in this process (beads-3sp.6).
//
// The GUI can still be drawing a breakpoint when a client resumes the
// machine. Give the four core windows a stable view for the entire draw.

#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "debug_target.h"
#include "expr_parser.h"
#include "imgui_ui.h"
#include "koncepcja.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"
#include "symfile.h"
#include "z80_view.h"

extern t_CPC CPC;
extern t_z80regs z80;
extern t_GateArray GateArray;
// Banking tables owned by the memory subsystem (kon_cpc_ja.cpp).
extern byte *membank_read[4], *membank_write[4];

namespace dbg {

bool change_local_machine_alone(const std::function<void()>& change) {
  constexpr int kAloneWaitMs = 250;
  CpcPauseLease lease;
  if (!imgui_lease_ready(lease)) return false;
  bool const changed = lease.change_alone(change, kAloneWaitMs);
  lease.restore_run_state();
  return changed;
}

namespace {

class LocalDebugTarget : public IDebugTarget {
 public:
  bool has_local_state() const override { return true; }
  bool has_trace() const override { return true; }
  bool has_live_refresh() const override { return false; }
  bool can_edit_breakpoints() const override { return true; }
  bool may_lack_bytes() const override { return false; }
  bool has_state(const char*& why) const override {
    why = nullptr;
    return true;
  }
  bool can_control(const char*& why) const override {
    why = nullptr;
    return true;
  }

  t_z80regs& regs() override { return z80; }
  // A temporary pause for an IPC read must not unlock the editors.
  bool regs_editable() const override { return stopped(); }
  const char* regs_locked_hint() const override {
    return "(pause to edit registers)";
  }
  void commit_regs() override {
    // Even after a stop has been requested the Z80 thread may still be
    // finishing its frame. The lease waits until it is idle.
    CpcPauseLease lease;
    if (imgui_lease_ready(lease)) {
      subcycle_bridge_regs_to_machine();
      lease.restore_run_state();
    }
  }
  void set_pc(word pc) override {
    CpcPauseLease lease;
    if (imgui_lease_ready(lease)) {
      z80.PC.w.l = pc;
      subcycle_bridge_regs_to_machine();
      lease.restore_run_state();  // running: keep running from there
    }
  }
  bool tstates(std::uint64_t& out) const override {
    out = g_tstate_counter;
    return true;
  }

  byte read(View view, word addr) const override {
    // z80_cpu_read_mem() is a plain alias for z80_read_mem(); the RAM view
    // is the write bank (devtools_ui.h, memhex_read()).
    if (view == View::kCpu) return z80_read_mem(addr);
    return z80_read_mem_via_write_bank(addr);
  }
  bool write(word addr, byte value) override {
    return change_local_machine_alone(
        [addr, value] { z80_write_mem(addr, value); });
  }
  bool slot_in_rom(int slot) const override {
    // ROM detection: when read and write banks differ for a slot, ROM is
    // overlaid.
    return membank_read[slot] != membank_write[slot];
  }
  byte ram_config() const override { return GateArray.RAM_config; }
  byte rom_config() const override { return GateArray.ROM_config; }
  byte ram_bank() const override { return GateArray.RAM_bank; }
  DisassembledLine disassemble(dword addr, DisassembledCode& code,
                               std::vector<dword>& entry_points) override {
    return disassemble_one(addr, code, entry_points);
  }

  std::uint64_t breakpoint_generation() const override {
    return z80_breakpoint_generation();
  }
  void breakpoint_snapshots(std::vector<BreakpointSnapshot>& bps,
                            std::vector<WatchpointSnapshot>& wps,
                            std::vector<IOBreakpointSnapshot>& iobps) override {
    bps = z80_breakpoints_snapshot();
    wps = z80_watchpoints_snapshot();
    iobps = z80_io_breakpoints_snapshot();
  }
  void add_breakpoint(word addr) override { z80_add_breakpoint(addr); }
  void del_breakpoint(word addr) override { z80_del_breakpoint(addr); }
  bool add_breakpoint_cond(word addr, const std::string& condition, int pass,
                           std::string& error, EditTicket& ticket) override {
    ticket = 0;
    // The Breakpoints window's Add BP, as it was: a plain breakpoint when
    // there is neither, else the condition parsed here.
    if (condition.empty() && pass == 0) {
      z80_add_breakpoint(addr);
      return true;
    }
    std::unique_ptr<ExprNode> cond;
    if (!condition.empty()) {
      std::string why;
      cond = expr_parse(condition, why);
      if (!cond) {
        error = "Bad condition: " + why;
        return false;
      }
    }
    z80_add_breakpoint_cond(addr, std::move(cond), condition, pass);
    return true;
  }
  bool add_watchpoint(word addr, word len, WatchpointType type,
                      std::string& error, EditTicket& ticket) override {
    error.clear();
    ticket = 0;
    z80_add_watchpoint(addr, len, type);
    return true;
  }
  void del_watchpoint(int index, const WatchpointSnapshot& /*entry*/) override {
    z80_del_watchpoint(index);
  }
  bool add_io_breakpoint(word port, word mask, IOBreakpointDir dir,
                         std::string& error, EditTicket& ticket) override {
    error.clear();
    ticket = 0;
    z80_add_io_breakpoint(port, mask, dir);
    return true;
  }
  void del_io_breakpoint(int index,
                         const IOBreakpointSnapshot& /*entry*/) override {
    z80_del_io_breakpoint(index);
  }
  void clear_breakpoints(BpList list) override {
    switch (list) {
      case BpList::kExec:
        z80_clear_breakpoints();
        break;
      case BpList::kWatch:
        z80_clear_watchpoints();
        break;
      case BpList::kIo:
        z80_clear_io_breakpoints();
        break;
    }
  }

  std::uint64_t symbol_generation() const override {
    return g_symfile.generation();
  }
  std::string symbol_at(word addr) const override {
    return g_symfile.lookupAddr(addr);
  }
  bool symbol_address(const std::string& name, word& addr) const override {
    return g_symfile.lookupName(name, addr) == 0;
  }
  std::vector<std::pair<word, std::string>> symbols(
      const std::string& filter) const override {
    return g_symfile.listSymbols(filter);
  }
  EditTicket add_symbol(word addr, const std::string& name) override {
    g_symfile.addSymbol(addr, name);
    return 0;
  }
  void del_symbol(const std::string& name) override {
    g_symfile.delSymbol(name);
  }
  bool load_symbols(const std::string& path, std::string& result) override {
    Symfile const loaded(path);
    size_t const count = loaded.readable() ? g_symfile.addSymbols(loaded) : 0;
    if (!loaded.readable())
      result = "Cannot read " + path;
    else if (count == 0)
      result = "No symbols in " + path;
    else
      result = "Loaded " + std::to_string(count) + " symbol" +
               (count == 1 ? "" : "s") + " from " + path;
    return count > 0;
  }
  bool save_symbols(const std::string& path) override {
    return g_symfile.SaveTo(path);
  }

  bool stopped() const override { return dbg_machine_stopped(); }
  bool step_running() const override { return dbg_step_walk_running(); }
  void poll_step_outcome() override { dbg_step_walk_poll_outcome(); }
  void step_in() override { dbg_step_in(); }
  void step_over() override { dbg_step_over(); }
  void step_out() override { dbg_step_out(); }
  void run_to(word addr) override { dbg_run_to_address(addr); }
  void run_pause_toggle() override { dbg_run_pause_toggle(); }
  void run() override { cpc_run(); }
  void pause() override { cpc_pause(); }
};

// Both address spaces can be browsed anywhere, including disassembly
// following a branch. The machine copies whole mapped slots where possible.
struct DebugFrame {
  t_z80regs regs;
  uint64_t ticks = 0;
  std::array<byte, 65536> cpu{}, ram{};
  std::array<bool, 4> rom{};
  byte ram_config = 0, rom_config = 0, ram_bank = 0;
  uint64_t epoch = 0;

  bool capture() {
    const auto* machine = subcycle_bridge_machine();
    if (!machine) return false;
    regs = z80;
    ticks = g_tstate_counter;
    machine->peek_mem_range(0, cpu.data(), cpu.size());
    machine->peek_ram_range(0, ram.data(), ram.size());
    for (int i = 0; i < 4; ++i) rom[i] = membank_read[i] != membank_write[i];
    ram_config = GateArray.RAM_config;
    rom_config = GateArray.ROM_config;
    ram_bank = GateArray.RAM_bank;
    epoch = cpc_resume_epoch();
    return true;
  }
};

std::atomic<bool> requested{false};
std::mutex frame_mutex;
DebugFrame published;
bool pending = false;
// Single-threaded fixtures can use the live view, with no GUI runner.
LocalDebugTarget direct;
IDebugTarget* selected = &direct;  // render thread only

class ThreadedDebugTarget final : public LocalDebugTarget {
  DebugFrame frame_;
  t_z80regs edits_;
  bool ready_ = false;
  bool editable_ = false;

 public:
  void begin_frame() override {
    // At a stop, edits have to show even though no more frames arrive.
    editable_ = false;
    if (stopped() && cpc_read_while_stopped([&] {
          ready_ = frame_.capture();
          editable_ = ready_;
        })) {
      std::scoped_lock const lock(frame_mutex);
      pending = false;
    } else {
      std::scoped_lock const lock(frame_mutex);
      if (pending) {
        frame_ = published;
        pending = false;
        ready_ = true;
      }
      requested.store(true);
    }
    edits_ = frame_.regs;
  }

  bool has_state(const char*& why) const override {
    why = ready_ ? nullptr : "Waiting for a frame";
    return ready_;
  }
  t_z80regs& regs() override { return edits_; }
  bool regs_editable() const override {
    return editable_ && stopped() && frame_.epoch == cpc_resume_epoch();
  }
  void commit_regs() override {
    if (!regs_editable()) return;
    change_local_machine_alone([&] {
      if (!regs_editable()) return;
      // An IPC edit may have landed since the draw began. Copy only fields
      // actually edited by the UI and never overwrite breakpoint metadata.
      // Each flag has its own checkbox. Merge just the changed flags so
      // an intervening edit to A (or another flag) survives.
      if (edits_.AF.b.h != frame_.regs.AF.b.h) z80.AF.b.h = edits_.AF.b.h;
      byte const flags = edits_.AF.b.l ^ frame_.regs.AF.b.l;
      z80.AF.b.l =
          static_cast<byte>((z80.AF.b.l & ~flags) | (edits_.AF.b.l & flags));
      for (auto const field : {
               &t_z80regs::BC,
               &t_z80regs::DE,
               &t_z80regs::HL,
               &t_z80regs::AFx,
               &t_z80regs::BCx,
               &t_z80regs::DEx,
               &t_z80regs::HLx,
               &t_z80regs::IX,
               &t_z80regs::IY,
               &t_z80regs::SP,
               &t_z80regs::PC,
           }) {
        if ((edits_.*field).w.l != (frame_.regs.*field).w.l)
          (z80.*field).w.l = (edits_.*field).w.l;
      }
      if (edits_.I != frame_.regs.I) z80.I = edits_.I;
      if (edits_.R != frame_.regs.R) z80.R = edits_.R;
      subcycle_bridge_regs_to_machine();
    });
  }
  bool tstates(std::uint64_t& out) const override {
    out = frame_.ticks;
    return ready_;
  }
  byte read(View view, word addr) const override {
    return view == View::kCpu ? frame_.cpu[addr] : frame_.ram[addr];
  }
  bool slot_in_rom(int slot) const override { return frame_.rom[slot]; }
  byte ram_config() const override { return frame_.ram_config; }
  byte rom_config() const override { return frame_.rom_config; }
  byte ram_bank() const override { return frame_.ram_bank; }
  DisassembledLine disassemble(dword addr, DisassembledCode& code,
                               std::vector<dword>& entry_points) override {
    return disassemble_one(
        addr, code, entry_points,
        [](const void* ctx, word a) {
          return static_cast<const DebugFrame*>(ctx)->cpu[a];
        },
        &frame_);
  }
};

}  // namespace

void publish_local_debug_frame() {
  if (!requested.exchange(false)) return;
  std::scoped_lock const lock(frame_mutex);
  pending = published.capture();
}

IDebugTarget& threaded_debug_target() {
  static ThreadedDebugTarget gui;
  return gui;
}

void use_threaded_debug_target() { selected = &threaded_debug_target(); }

IDebugTarget& local_debug_target() { return *selected; }

}  // namespace dbg
