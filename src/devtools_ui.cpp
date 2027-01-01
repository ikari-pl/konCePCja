#include "devtools_ui.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "SDL3/SDL.h"
#include "TextEditor.h"
#include "asic_debug.h"
#include "asm_source.h"
#include "avi_recorder.h"
#include "chip_view.h"
#include "connect_mode.h"
#include "data_areas.h"
#include "devtools_windows.h"
#include "disasm_export.h"
#include "disk_file_editor.h"
#include "disk_format.h"
#include "disk_sector_editor.h"
#include "drive_sounds.h"
#include "drive_status.h"
#include "fileutils.h"
#include "gfx_finder.h"
#include "hw_views.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_ui.h"
#include "imgui_ui_testable.h"
#include "koncepcja.h"
#include "portable-file-dialogs.h"
#include "session_recording.h"
#include "silicon_disc.h"
#include "slotshandler.h"
#include "subcycle/psg_output.h"
#include "subcycle_bridge.h"
#include "symfile.h"
#include "trace.h"
#include "user_export_dir.h"
#include "wav_recorder.h"
#include "ym_recorder.h"
#include "z80_assembler.h"
#include "z80_disassembly.h"
#include "z80_opcode_table.h"
#include "z80_view.h"

extern SDL_Window* mainSDLWindow;
extern t_z80regs z80;
extern byte* pbRAM;
extern t_drive driveA;
extern t_drive driveB;
extern double colours_rgb[32][3];

// Reject paths containing ".." to prevent path traversal
namespace {
bool has_path_traversal(const char* path) {
  return dbg::path_has_traversal(path);
}

// A form's add the target answers later (a remote core): true once it was
// taken, so the form clears its fields; false while it waits, and after a
// refusal (the text stays to correct). Locally the ticket is always 0.
bool form_add_taken(dbg::IDebugTarget& t, dbg::EditTicket& ticket) {
  if (ticket == 0) return false;
  dbg::EditOutcome const outcome = t.edit_outcome(ticket);
  if (outcome == dbg::EditOutcome::kPending) return false;
  ticket = 0;
  return outcome == dbg::EditOutcome::kDone;
}

// The line a window that lists a target's breakpoints or symbols draws when
// the list shown is not the machine's (not read yet, a failed read, no
// connection): `status` is the target's, null when the list is.
void render_list_status(const char* status) {
  if (status == nullptr) return;
  if (std::strncmp(status, "STALE", 5) == 0) {
    ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.2f, 1.0f), "%s", status);
  } else {
    ImGui::TextDisabled("%s", status);
  }
}
}  // namespace

// Runs change() with the machine held still and alone (beads-mtfy): the way
// every DevTools window changes the machine, a write to memory included
// (beads-tddf). False, with a toast, when that could not be had and change()
// was not called.
namespace {
bool change_machine_alone(const std::function<void()>& change) {
  return dbg::change_local_machine_alone(change);
}
}  // namespace

// Consistent link color for all navigable addresses
namespace {
constexpr ImVec4 kLinkColor(0.4f, 0.8f, 1.0f, 1.0f);
}  // namespace

// Small colored chip showing whether the emulated machine is running or
// paused. Rendered at the top of detachable debug windows so a user with a
// floating window can tell at a glance if the machine is live. (beads-rj4)
namespace {
void render_run_state_chip(const dbg::IDebugTarget& target) {
  if (!target.stopped()) {
    ImGui::TextColored(ImVec4(0.3f, 0.85f, 0.3f, 1.0f), "RUNNING");
  } else {
    ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.2f, 1.0f), "PAUSED");
  }
}
}  // namespace

DevToolsUI g_devtools_ui;

// Constructor and destructor defined here where TextEditor and the
// breakpoint/watchpoint/IO-breakpoint snapshot types are complete.
DevToolsUI::DevToolsUI() = default;
DevToolsUI::~DevToolsUI() = default;

// -----------------------------------------------
// Name-to-pointer mapping helpers
// -----------------------------------------------

byte DevToolsUI::memhex_read(word addr) const {
  // See the contract on the declaration in devtools_ui.h. Note that
  // z80_cpu_read_mem() is NOT the other half of this choice — it is a plain
  // alias for z80_read_mem(), so the toggle used to select between two
  // identical reads and had no observable effect at all.
  return t_->read(memhex_cpu_view_ ? dbg::View::kCpu : dbg::View::kCpuRam,
                  addr);
}

dbg::IDebugTarget& DevToolsUI::debug_target() const {
  if (target_override_ != nullptr) return *target_override_;
  if (koncpc_connect_mode()) return koncpc_connect_debug_target();
  return dbg::local_debug_target();
}

bool DevToolsUI::window_available(const std::string& name) const {
  int const i = devtools_window_index(name.c_str());
  return i >= 0 &&
         (debug_target().has_local_state() || kDevToolsWindows[i].on_the_wire);
}

bool DevToolsUI::render_no_state() {
  const char* why = nullptr;
  if (t_->has_state(why)) {
    // A refresh failed: what is shown is older than it looks.
    if (const char* stale = t_->stale_reason()) {
      ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.2f, 1.0f), "STALE: %s", stale);
    }
    return false;
  }
  ImGui::TextDisabled("%s", why != nullptr ? why : "No machine state yet");
  // A window waiting for state asks for it: the registers, at least, so
  // the first refresh happens with nothing else shown yet.
  t_->want({dbg::View::kCpu, dbg::Anchor::kPc, 0, 1, false});
  return true;
}

// Remote only: the window's "Live" toggle (decision D-A). Off, the cache is
// refreshed after every stop or edit and ten times a second while the core
// runs; on, fifty times a second while this window is open.
void DevToolsUI::render_live_toggle(bool& live) {
  ImGui::SameLine();
  ImGui::Checkbox("Live", &live);
  if (ImGui::IsItemHovered()) {
    ImGui::SetTooltip(
        "Refresh from the core 50 times a second while it runs.\n"
        "Off: after every stop or edit, and 10 times a second.");
  }
}

// Each window of kDevToolsWindows (devtools_windows.h), in that order: its
// open flag and what draws it.
const DevToolsUI::Slot* DevToolsUI::slots() {
  static const Slot table[] = {
      {&DevToolsUI::show_registers_, &DevToolsUI::render_registers},
      {&DevToolsUI::show_disassembly_, &DevToolsUI::render_disassembly},
      {&DevToolsUI::show_memory_hex_, &DevToolsUI::render_memory_hex},
      {&DevToolsUI::show_stack_, &DevToolsUI::render_stack},
      {&DevToolsUI::show_breakpoints_, &DevToolsUI::render_breakpoints},
      {&DevToolsUI::show_symbols_, &DevToolsUI::render_symbols},
      {&DevToolsUI::show_silicon_disc_, &DevToolsUI::render_silicon_disc},
      {&DevToolsUI::show_asic_, &DevToolsUI::render_asic},
      {&DevToolsUI::show_disc_tools_, &DevToolsUI::render_disc_tools},
      {&DevToolsUI::show_data_areas_, &DevToolsUI::render_data_areas},
      {&DevToolsUI::show_disasm_export_, &DevToolsUI::render_disasm_export},
      {&DevToolsUI::show_session_recording_,
       &DevToolsUI::render_session_recording},
      {&DevToolsUI::show_gfx_finder_, &DevToolsUI::render_gfx_finder},
      {&DevToolsUI::show_video_state_, &DevToolsUI::render_video_state},
      {&DevToolsUI::show_audio_state_, &DevToolsUI::render_audio_state},
      {&DevToolsUI::show_recording_controls_,
       &DevToolsUI::render_recording_controls},
      {&DevToolsUI::show_assembler_, &DevToolsUI::render_assembler},
      {&DevToolsUI::show_drive_sound_lab_, &DevToolsUI::render_drive_sound_lab},
  };
  static_assert(sizeof(table) / sizeof(table[0]) == kDevToolsWindowCount,
                "one slot per kDevToolsWindows entry");
  return table;
}

bool* DevToolsUI::window_ptr(const std::string& name) {
  int const i = devtools_window_index(name.c_str());
  return i < 0 ? nullptr : &(this->*slots()[i].shown);
}

void DevToolsUI::toggle_window(const std::string& name) {
  bool* p = window_ptr(name);
  if (!p) return;
  *p = !*p;
  // Pre-fill disasm export address range from current disassembly view
  if (name == "disasm_export" && *p) dex_prefill_pending_ = true;
}

bool DevToolsUI::is_window_open(const std::string& name) const {
  int const i = devtools_window_index(name.c_str());
  return i >= 0 && this->*slots()[i].shown;
}

bool DevToolsUI::any_window_open() const {
  for (int i = 0; i < kDevToolsWindowCount; ++i) {
    if (this->*slots()[i].shown) return true;
  }
  return false;
}

void DevToolsUI::close_all_windows() {
  for (int i = 0; i < kDevToolsWindowCount; ++i)
    this->*slots()[i].shown = false;
  hidden_windows_.store(0);
}

void DevToolsUI::hide_windows() {
  static_assert(kDevToolsWindowCount <= 32, "one bit per window");
  std::uint32_t open = 0;
  for (int i = 0; i < kDevToolsWindowCount; ++i) {
    if (this->*slots()[i].shown) open |= 1U << i;
    this->*slots()[i].shown = false;
  }
  // Hidden twice in a row: the first set stays.
  if (open != 0) hidden_windows_.store(open);
}

void DevToolsUI::forget_hidden_windows() { hidden_windows_.store(0); }

void DevToolsUI::reopen_hidden_windows() {
  std::uint32_t const open = hidden_windows_.exchange(0);
  for (int i = 0; i < kDevToolsWindowCount; ++i)
    if ((open & (1U << i)) != 0) this->*slots()[i].shown = true;
}

bool DevToolsUI::window_drawn(const std::string& name) const {
  int const i = devtools_window_index(name.c_str());
  return i >= 0 && drawn_[i];
}

const char* const* DevToolsUI::all_window_keys(int* count) {
  static const auto keys = [] {
    std::array<const char*, kDevToolsWindowCount> k{};
    for (int i = 0; i < kDevToolsWindowCount; ++i) {
      k[i] = kDevToolsWindows[i].key;
    }
    return k;
  }();
  *count = kDevToolsWindowCount;
  return keys.data();
}

void DevToolsUI::navigate_disassembly(word addr) {
  show_disassembly_ = true;
  disasm_follow_pc_ = false;
  disasm_goto_value_ = addr;
  disasm_scroll_pending_ = true;
  disasm_scroll_ratio_ = 0.3f;
  snprintf(disasm_goto_addr_, sizeof(disasm_goto_addr_), "%04X", addr);
}

void DevToolsUI::navigate_to(word addr, NavTarget target) {
  switch (target) {
    case NavTarget::DISASM:
      navigate_disassembly(addr);
      break;
    case NavTarget::MEMORY:
      navigate_memory(addr);
      break;
    case NavTarget::GFX:
      show_gfx_finder_ = true;
      snprintf(gfx_addr_, sizeof(gfx_addr_), "%04X", addr);
      break;
  }
}

void DevToolsUI::navigate_memory(word addr) {
  show_memory_hex_ = true;
  memhex_goto_value_ = addr;
  snprintf(memhex_goto_addr_, sizeof(memhex_goto_addr_), "%04X", addr);
  memhex_highlight_addr_ = addr;
  memhex_highlight_frames_ = 90;  // ~1.5 seconds at 60fps
}

// -----------------------------------------------
// Default window layout (beads-a34 / beads-pv7)
// -----------------------------------------------

// The windows the Debug workspace preset docks. The first F12 opens three of
// them (imgui_render_devtools()).
const char* const* DevToolsUI::core_debug_window_keys() {
  static const char* const keys[] = {"registers",   "disassembly", "stack",
                                     "breakpoints", "memory_hex",  nullptr};
  return keys;
}

void DevToolsUI::open_core_debug_windows() {
  for (const char* const* k = core_debug_window_keys(); *k; ++k) {
    if (!is_window_open(*k)) toggle_window(*k);
  }
}

void DevToolsUI::apply_default_window_layout(int stagger, float w, float h) {
  // Stagger windows in a few columns so they don't cascade onto one origin
  // and don't march off the bottom-right edge with 17 windows.  They start
  // below the bars: the viewport's work area leaves out only the main menu
  // bar, not the topbar and the DevTools bar under it.
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  const int kCols = 4;
  int const col = stagger % kCols;
  int const row = stagger / kCols;
  float x = 20.0f + (col * 230.0f) + (row * 60.0f);
  float y = 20.0f + (row * 36.0f) + (col * 36.0f);
  // Registers, Disassembly and Stack, which the first F12 opens, stand side by
  // side.
  if (stagger == 0 || stagger == 1 || stagger == 3) y = 20.0f;
  if (stagger == 1) x = 370.0f;
  if (stagger == 3) x = 820.0f;
  w = ui_dpi_px(w);
  h = ui_dpi_px(h);
  float const top = std::max(vp->WorkPos.y, imgui_bars_bottom());
  ImVec2 pos(vp->WorkPos.x + ui_dpi_px(x), top + ui_dpi_px(y));
  // A window that cannot leave the main one starts where it can be reached.
  // NewFrame() clears this flag when either back end lacks viewports.
  if ((ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable) == 0) {
    pos.x = std::max(vp->WorkPos.x,
                     std::min(pos.x, vp->WorkPos.x + vp->WorkSize.x - w));
    pos.y = std::max(top, std::min(pos.y, vp->WorkPos.y + vp->WorkSize.y - h));
  }

  // Latch the reset per-window: clear this window's slot as it lays out, so a
  // window that was closed when the reset was requested still resets when it
  // is next opened (a single global flag would be cleared by the frame's end
  // before the closed window ever ran its layout pass).
  bool reset_this = false;
  if (stagger >= 0 && stagger < NUM_WINDOWS) {
    reset_this = reset_positions_pending_[stagger];
    reset_positions_pending_[stagger] = false;
  }
  ImGuiCond const cond = reset_this ? ImGuiCond_Always : ImGuiCond_FirstUseEver;
  ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_FirstUseEver);
  ImGui::SetNextWindowPos(pos, cond);
}

// -----------------------------------------------
// Main render dispatch
// -----------------------------------------------

void DevToolsUI::render() {
  t_ = &debug_target();
  // Only the four core windows need a local CPU and RAM snapshot. The
  // remote target also services other windows and pending edits here.
  if (!t_->has_local_state() || show_registers_ || show_disassembly_ ||
      show_memory_hex_ || show_stack_)
    t_->begin_frame();
  memhex_takes_digits_ = false;
  // Without the machine in this process only the windows whose data comes
  // over the wire are drawn (kDevToolsWindows): the others read state the
  // wire does not carry yet (beads-3sp.7 to .9), whatever a saved layout left
  // open.
  bool const all = t_->has_local_state();

  // Detect disasm_export opening via MenuItem (bypasses toggle_window)
  static bool prev_disasm_export = false;
  if (show_disasm_export_ && !prev_disasm_export) dex_prefill_pending_ = true;
  prev_disasm_export = show_disasm_export_;

  static const uint64_t freq = SDL_GetPerformanceFrequency();
  auto time_window = [&](int idx, const char* name, bool shown, auto fn) {
    window_timings_[idx].name = name;
    if (shown) {
      uint64_t const t0 = SDL_GetPerformanceCounter();
      fn();
      window_timings_[idx].last_us = static_cast<float>(
          (SDL_GetPerformanceCounter() - t0) * 1000000.0 / freq);
    } else {
      window_timings_[idx].last_us = 0.0f;
    }
  };

  static_assert(kDevToolsWindowCount == NUM_WINDOWS, "one timing per window");
  const Slot* const slot = slots();
  ImGuiContext const& g = *ImGui::GetCurrentContext();
  int const first_begun = g.WindowsActiveCount;
  for (int i = 0; i < kDevToolsWindowCount; ++i) {
    drawn_[i] =
        this->*slot[i].shown && (all || kDevToolsWindows[i].on_the_wire);
    time_window(i, kDevToolsWindows[i].timing_name, drawn_[i],
                [&] { (this->*slot[i].render)(); });
  }

  // Every window begun by the loop is one of ours, children and popups too.
  ImGuiWindow const* const focused = g.NavWindow;
  has_keyboard_focus_ = focused != nullptr &&
                        focused->LastFrameActive == g.FrameCount &&
                        focused->BeginOrderWithinContext >= first_begun;

  // Per-window reset latches are cleared inside apply_default_window_layout()
  // as each window lays out, so no global clear is needed here — closed
  // windows keep their pending reset until they are next opened (beads-pv7).
}

// -----------------------------------------------
// Debug Window 1: Registers
// -----------------------------------------------

void DevToolsUI::render_registers() {
  apply_default_window_layout(0, 340, 420);

  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  bool open = true;
  if (!ImGui::Begin("Registers", &open)) {
    if (!open) show_registers_ = false;
    ImGui::End();
    return;
  }
  if (render_no_state()) {
    if (!open) show_registers_ = false;
    ImGui::End();
    return;
  }

  render_run_state_chip(*t_);  // beads-rj4
  ImGui::SameLine();
  if (t_->has_live_refresh()) render_live_toggle(live_registers_);
  t_->want({dbg::View::kCpu, dbg::Anchor::kPc, 0, 1, live_registers_});
  if (!t_->has_trace()) {
    // The trace recorder is the local machine's; KCPC has no opcode for it.
    // ImGui takes it by pointer.
    // NOLINTNEXTLINE(misc-const-correctness)
    bool trace_off = false;
    ImGui::BeginDisabled();
    ImGui::Checkbox("Trace", &trace_off);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip(
          "The instruction trace records on the core's own machine:\n"
          "use the core's text IPC ('trace on', 'trace dump <path>').");
    }
  } else {
    bool trace_on = g_trace.is_active();
    if (ImGui::Checkbox("Trace", &trace_on)) {
      // enable() resizes the buffer and disable() frees it, while the Z80
      // thread may be inside record(): take the machine idle for the change.
      CpcPauseLease lease;
      if (imgui_lease_ready(lease)) {
        if (trace_on) {
          g_trace.enable(g_trace_default_size);
          subcycle_bridge_set_instr_trace(true);
        } else {
          subcycle_bridge_set_instr_trace(false);
          g_trace.disable();
        }
        lease.restore_run_state();
      }
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          "Record every executed instruction (PC, opcode, A, F, BC, DE, HL, "
          "SP)\n"
          "into a ring buffer; the oldest entries are overwritten when full.\n"
          "Same as the IPC commands 'trace on' / 'trace off'. Unticking frees\n"
          "the buffer. Size: [devtools] trace_buffer_size in the config.\n"
          "Save writes it to a file; so does the IPC command\n"
          "'trace dump <path>'.");
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!trace_on);
    if (ImGui::SmallButton("Save")) {
      // Copy the ring while the machine is idle, then release the lease before
      // formatting and writing the file so large buffers never stall emulation.
      std::vector<TraceEntry> entries;
      bool ready = false;
      {
        CpcPauseLease lease;
        if (imgui_lease_ready(lease)) {
          g_trace.snapshot(entries);
          lease.restore_run_state();
          ready = true;
        }
      }
      if (!ready) {
        imgui_toast_error("Cannot save the trace: the machine is busy");
      } else if (entries.empty()) {
        imgui_toast_error("Trace is empty: nothing recorded yet");
      } else {
        char stamp[32];
        std::time_t now = std::time(nullptr);
        std::strftime(stamp, sizeof(stamp), "%Y-%m-%d_%H-%M-%S",
                      std::localtime(&now));
        std::filesystem::path const dir = koncpc_user_export_dir();
        std::filesystem::path const path =
            dir / (std::string("trace ") + stamp + ".txt");
        if (dir.empty()) {
          imgui_toast_error("Cannot save the trace: no folder can be written");
        } else if (TraceRecorder::write_entries(entries, path.string())) {
          imgui_toast_success("Trace saved: " + path.string());
        } else {
          imgui_toast_error("Cannot write trace: " + path.string());
        }
      }
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip(
          "Write the trace buffer to 'trace <date time>.txt' in the folder\n"
          "for screenshots and other saved files. Tracing keeps running.\n"
          "Enabled only while Trace is on.");
    }
  }
  ImGui::Separator();

  t_z80regs& regs = t_->regs();
  bool locked = !t_->regs_editable();
  // Set by a real edit below. Only an edit is pushed to the machine. Pushing
  // every rendered frame once restarted the CPU at a fresh instruction
  // boundary each time, and a pause parks the board mid-instruction -- a
  // half-done PUSH BC in the firmware kernel then lost its saved Gate Array
  // port, the next ROM-switch OUT landed on the PPI control register and the
  // keyboard read all keys down (beads-vwwq). regs_to_machine() now writes
  // only changed fields and keeps the instruction in flight (beads-3yl2).
  bool edited = false;
  ImGuiInputTextFlags hex_flags = ImGuiInputTextFlags_CharsHexadecimal |
                                  (locked ? ImGuiInputTextFlags_ReadOnly : 0);

  // beads-pra: make the disabled state visible while running.
  if (locked) {
    ImGui::TextDisabled("%s", t_->regs_locked_hint());
  }
  ImGui::BeginDisabled(locked);

  // beads-9a9: right-click context menu on a 16-bit register field to jump to
  // its current value in the Memory or Disassembly view.
  auto RegContextMenu = [&](const char* id, word value) {
    if (ImGui::BeginPopupContextItem(id)) {
      if (ImGui::MenuItem("View in Memory"))
        navigate_to(value, NavTarget::MEMORY);
      if (ImGui::MenuItem("View in Disassembly"))
        navigate_to(value, NavTarget::DISASM);
      ImGui::EndPopup();
    }
  };

  auto RegField16 = [&](const char* label, reg_pair& rp) {
    // clang-tidy FP — variable is mutated
    // (out-param/compound-assign/loop/reference)
    // NOLINTNEXTLINE(misc-const-correctness)
    unsigned short val = rp.w.l;
    // The register NAME goes on the LEFT: ImGui renders an InputScalar's own
    // label to the right of the item, so a full-width (-FLT_MIN) field leaves
    // it zero pixels — the names silently vanished when the stretch table
    // landed (beads-083). Hide ImGui's label ("##...") and draw our own.
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::SameLine();
    char id[16];
    snprintf(id, sizeof(id), "##%s", label);
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::InputScalar(id, ImGuiDataType_U16, &val, nullptr, nullptr,
                           "%04X", hex_flags)) {
      if (!locked && rp.w.l != val) {
        rp.w.l = val;
        edited = true;
      }
    }
    // Context menu uses the live register value (rp.w.l), so it stays correct
    // even while the field is disabled and editing is blocked.
    RegContextMenu(label, rp.w.l);
  };

  auto RegField8 = [&](const char* label, byte& val) {
    ImGui::SetNextItemWidth(ui_dpi_px(40));
    // clang-tidy FP — variable is mutated
    // (out-param/compound-assign/loop/reference)
    // NOLINTNEXTLINE(misc-const-correctness)
    unsigned char v = val;
    if (ImGui::InputScalar(label, ImGuiDataType_U8, &v, nullptr, nullptr,
                           "%02X", hex_flags)) {
      if (!locked && val != v) {
        val = v;
        edited = true;
      }
    }
  };

  // beads-083: main / shadow register pairs in a stretch table so the grid
  // reflows when the window is widened. Equal columns, not StretchProp: the
  // fields fill their column and have no width of their own to share it by.
  if (ImGui::BeginTable("regs", 2, ImGuiTableFlags_SizingStretchSame)) {
    auto reg_row = [&](const char* main_label, reg_pair& main_rp,
                       const char* shadow_label, reg_pair& shadow_rp) {
      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      RegField16(main_label, main_rp);
      ImGui::TableSetColumnIndex(1);
      RegField16(shadow_label, shadow_rp);
    };
    // Main vs shadow (AF/AF' ...) pairs.
    reg_row("AF", regs.AF, "AF'", regs.AFx);
    reg_row("BC", regs.BC, "BC'", regs.BCx);
    reg_row("DE", regs.DE, "DE'", regs.DEx);
    reg_row("HL", regs.HL, "HL'", regs.HLx);
    ImGui::EndTable();
  }

  ImGui::Spacing();
  // Index / stack / program registers (no shadow counterparts).
  if (ImGui::BeginTable("regs_idx", 2, ImGuiTableFlags_SizingStretchSame)) {
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    RegField16("IX", regs.IX);
    ImGui::TableSetColumnIndex(1);
    RegField16("IY", regs.IY);
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    RegField16("SP", regs.SP);
    ImGui::TableSetColumnIndex(1);
    RegField16("PC", regs.PC);
    ImGui::EndTable();
  }

  ImGui::Spacing();
  RegField8("I", regs.I);
  ImGui::SameLine();
  RegField8("R", regs.R);

  ImGui::EndDisabled();  // beads-pra: re-enable read-only info below

  // Interrupt state
  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Text("IFF1: %d  IFF2: %d  IM: %d  HALT: %d", regs.IFF1, regs.IFF2,
              regs.IM, regs.HALT);
  if (std::uint64_t tstates = 0; t_->tstates(tstates)) {
    ImGui::Text("T-states: %llu", static_cast<unsigned long long>(tstates));
  } else {
    ImGui::TextDisabled("T-states: (not on the wire)");
  }

  // Flags
  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Text("Flags");
  byte const f = regs.AF.b.l;
  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is mutated
  bool s = f & Sflag;
  // clang-tidy FP — &var passed to ImGui as a mutable in/out pointer.
  // NOLINTNEXTLINE(misc-const-correctness)
  bool zf = f & Zflag, h = f & Hflag, pv = f & Pflag, n = f & Nflag,
       cf = f & Cflag;
  ImGui::BeginDisabled(locked);  // beads-pra: flags editable only when paused
  ImGui::Checkbox("S", &s);
  ImGui::SameLine();
  ImGui::Checkbox("Z", &zf);
  ImGui::SameLine();
  ImGui::Checkbox("H", &h);
  ImGui::SameLine();
  ImGui::Checkbox("P/V", &pv);
  ImGui::SameLine();
  ImGui::Checkbox("N", &n);
  ImGui::SameLine();
  ImGui::Checkbox("C", &cf);
  ImGui::EndDisabled();
  if (!locked) {
    byte new_f = 0;
    if (s) new_f |= Sflag;
    if (zf) new_f |= Zflag;
    if (h) new_f |= Hflag;
    if (pv) new_f |= Pflag;
    if (n) new_f |= Nflag;
    if (cf) new_f |= Cflag;
    new_f |= f & Xflags;
    if (new_f != f) {
      regs.AF.b.l = new_f;
      edited = true;
    }
  }
  if (edited) t_->commit_regs();

  if (!open) show_registers_ = false;
  ImGui::End();
}

// -----------------------------------------------
// Debug Window 2: Disassembly
// -----------------------------------------------

void DevToolsUI::disasm_cache_record_pc() {
  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  word const pc = t_->regs().PC.w.l;

  // Push into PC history ring buffer (always, even if instruction is cached)
  // Skip if same as last entry (avoid filling the buffer with repeated PCs when
  // paused)
  int const prev_idx = (disasm_pc_history_head_ - 1 + DISASM_PC_HISTORY_SIZE) %
                       DISASM_PC_HISTORY_SIZE;
  if (disasm_pc_history_count_ == 0 || disasm_pc_history_[prev_idx] != pc) {
    disasm_pc_history_[disasm_pc_history_head_] = pc;
    disasm_pc_history_head_ =
        (disasm_pc_history_head_ + 1) % DISASM_PC_HISTORY_SIZE;
    if (disasm_pc_history_count_ < DISASM_PC_HISTORY_SIZE)
      disasm_pc_history_count_++;
  }

  // Cache the disassembled instruction at PC. A remote core's PC is
  // recorded as each refresh brings it (after every stop, and while it
  // runs), from the bytes fetched with it: never from bytes not fetched yet.
  if (disasm_cached(pc) != nullptr) return;
  if (!t_->known(dbg::View::kCpu, pc, 4)) return;
  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  DisassembledCode dc;
  std::vector<dword> eps;
  auto line = t_->disassemble(pc, dc, eps);
  int len = line.Size();
  if (len <= 0) len = 1;
  CachedInsn insn{line.instruction_, static_cast<uint8_t>(len), {}};
  for (size_t i = 0; i < insn.bytes.size(); i++)
    insn.bytes[i] = t_->read(dbg::View::kCpu, static_cast<word>(pc + i));
  disasm_cache_[pc] = std::move(insn);
}

const DevToolsUI::CachedInsn* DevToolsUI::disasm_cached(word addr) {
  auto const it = disasm_cache_.find(addr);
  if (it == disasm_cache_.end()) return nullptr;
  CachedInsn const& insn = it->second;
  size_t const len = std::min<size_t>(insn.length, insn.bytes.size());
  // Bytes a remote core has not sent again yet do not contradict it.
  if (t_->known(dbg::View::kCpu, addr, static_cast<std::uint32_t>(len))) {
    for (size_t i = 0; i < len; i++) {
      if (t_->read(dbg::View::kCpu, static_cast<word>(addr + i)) !=
          insn.bytes[i]) {
        disasm_cache_.erase(it);
        return nullptr;
      }
    }
  }
  return &insn;
}

word DevToolsUI::disassembly_anchor() {
  if (!disasm_follow_pc_ && disasm_goto_value_ >= 0)
    return static_cast<word>(disasm_goto_value_);
  return t_->regs().PC.w.l;
}

void DevToolsUI::disasm_show(word addr, float ratio) {
  disasm_goto_value_ = addr;
  disasm_follow_pc_ = false;
  disasm_scroll_pending_ = true;
  disasm_scroll_ratio_ = ratio;
}

std::vector<DevToolsUI::DisasmLine> DevToolsUI::disassembly_lines(word anchor,
                                                                  int count) {
  dbg::IDebugTarget& t = *t_;
  bool const lacks = t.may_lack_bytes();
  std::vector<DisasmLine> lines;
  lines.reserve(count);
  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  DisassembledCode dc;
  std::vector<dword> eps;
  // Start a few instructions early, so that the anchor is not the top line.
  int before = 16;  // bytes left to the anchor; 0 from there on
  word addr = static_cast<word>(anchor - before);

  for (int i = 0; i < count; i++) {
    DisasmLine entry;
    entry.addr = addr;
    entry.label = t.symbol_at(addr);
    int len = 1;
    std::optional<DataArea> const da = g_data_areas.find(addr);
    if (da && lacks && !t.known(dbg::View::kCpu, addr, 1)) {
      // Not fetched from the core yet (the window just moved).
      entry.text = "...";
    } else if (da) {
      entry.is_data_area = true;
      int const remaining =
          static_cast<int>(da->end) - static_cast<int>(addr) + 1;
      int buf_len = std::min(remaining, (da->type == DataType::TEXT) ? 64 : 8);
      if (before > 0) buf_len = std::min(buf_len, before);
      uint8_t membuf[64];
      for (int mi = 0; mi < buf_len; mi++)
        membuf[mi] = t.read(dbg::View::kCpu, static_cast<word>(addr + mi));
      len = 0;
      entry.text =
          DataAreaManager::format_area(*da, addr, membuf, buf_len, len);
    } else if (const CachedInsn* const insn = disasm_cached(addr)) {
      entry.text = insn->text;
      len = insn->length;
    } else if (lacks && !t.known(dbg::View::kCpu, addr, 4)) {
      entry.text = "...";
    } else {
      // Not cached: only the addresses PC has visited are.
      auto const line = t.disassemble(addr, dc, eps);
      entry.text = line.instruction_;
      len = line.Size();
    }
    len = std::max(len, 1);
    if (before > 0 && len > before) {
      len = before;
      uint8_t bytes[16];
      for (int bi = 0; bi < len; bi++)
        bytes[bi] = t.read(dbg::View::kCpu, static_cast<word>(addr + bi));
      DataArea const rest{addr, static_cast<uint16_t>(addr + len - 1),
                          DataType::BYTES, ""};
      int covered = 0;
      entry.text =
          DataAreaManager::format_area(rest, addr, bytes, len, covered);
    }
    before = std::max(before - len, 0);
    addr = static_cast<word>(addr + len);
    lines.push_back(std::move(entry));
  }
  return lines;
}

void DevToolsUI::refresh_breakpoint_snapshots() {
  uint64_t const generation = t_->breakpoint_generation();
  if (generation == bp_snapshot_generation_) return;
  t_->breakpoint_snapshots(bp_snapshot_cache_, wp_snapshot_cache_,
                           iobp_snapshot_cache_);
  bp_snapshot_generation_ = generation;
}

// In / Over / Out / Run-Pause, in the Disassembly menu bar where the eyes are
// while stepping (beads-4i4). Same helpers and the same enable rule as the
// DevTools toolbar, so the two groups cannot drift apart.
void DevToolsUI::render_disasm_step_controls() {
  dbg::IDebugTarget& t = *t_;
  bool const paused = t.stopped();
  bool const walking = t.step_running();
  t.poll_step_outcome();
  DebugStepControls const ctl = debug_step_controls(paused, walking, true);
  // A remote core another client controls: no step, no run or pause.
  const char* refused = nullptr;
  bool const control = t.can_control(refused);
  if (!control) ImGui::BeginDisabled();
  if (!ctl.step_enabled) ImGui::BeginDisabled();
  if (ImGui::SmallButton(ctl.step_in_label)) t.step_in();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip("%s", control ? ctl.step_in_tooltip : refused);
  if (ImGui::SmallButton(ctl.step_over_label)) t.step_over();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip("%s", control ? ctl.step_over_tooltip : refused);
  if (ImGui::SmallButton(ctl.step_out_label)) t.step_out();
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip("%s", control ? ctl.step_out_tooltip : refused);
  if (!ctl.step_enabled) ImGui::EndDisabled();
  if (ImGui::SmallButton(ctl.run_pause_label)) t.run_pause_toggle();
  if (ImGui::IsItemHovered(control ? ImGuiHoveredFlags_None
                                   : ImGuiHoveredFlags_AllowWhenDisabled))
    ImGui::SetTooltip("%s", control ? ctl.run_pause_tooltip : refused);
  if (!control) ImGui::EndDisabled();
}

void DevToolsUI::render_disassembly() {
  apply_default_window_layout(1, 440, 500);

  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  bool open = true;
  if (!ImGui::Begin("Disassembly", &open, ImGuiWindowFlags_MenuBar)) {
    if (!open) show_disassembly_ = false;
    ImGui::End();
    return;
  }
  dbg::IDebugTarget& t = *t_;
  // Editing breakpoints needs control of a remote core; locally always.
  const char* bp_refused = nullptr;
  bool const edit_bps = t.can_edit_breakpoints() && t.can_control(bp_refused);

  // Toolbar
  if (ImGui::BeginMenuBar()) {
    ImGui::Checkbox("Follow PC", &disasm_follow_pc_);
    ImGui::Separator();
    ImGui::SetNextItemWidth(ui_dpi_px(60));
    if (ImGui::InputText("Goto", disasm_goto_addr_, sizeof(disasm_goto_addr_),
                         ImGuiInputTextFlags_CharsHexadecimal |
                             ImGuiInputTextFlags_EnterReturnsTrue)) {
      unsigned long addr;
      if (parse_hex(disasm_goto_addr_, &addr, 0xFFFF)) {
        disasm_show(static_cast<word>(addr), 0.3f);
      }
    }
    ImGui::Separator();
    render_disasm_step_controls();
    ImGui::Separator();
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(
          "Click a line to select it. Click left of the address, or "
          "Ctrl+click\n"
          "the line, to toggle a breakpoint. Right-click for more options.");
    ImGui::EndMenuBar();
  }

  if (render_no_state()) {
    if (!open) show_disassembly_ = false;
    ImGui::End();
    return;
  }
  render_run_state_chip(*t_);  // beads-rj4
  if (t.has_live_refresh()) render_live_toggle(live_disassembly_);
  ImGui::SameLine();
  ImGui::TextDisabled("|");
  ImGui::SameLine();

  // Determine the center address
  word const center_pc = disassembly_anchor();
  bool const follow = disasm_follow_pc_ || disasm_goto_value_ < 0;
  float const line_h = ImGui::GetTextLineHeightWithSpacing();
  // Always more than fits: up to 16 lines above the centre, a view full, and
  // some to scroll down to.
  int const line_count = std::max(
      48, static_cast<int>(ImGui::GetContentRegionAvail().y / line_h) + 22);
  {
    // What a cached target fetches (a no-op locally): the lines from 16 bytes
    // before the centre, at most 4 bytes each, and a text data area reads
    // 64. Following PC, the range moves with the PC of the refresh; the
    // bytes at PC feed the execution-trace cache.
    std::uint32_t const shown_bytes =
        16 + (static_cast<std::uint32_t>(line_count) * 4) + 64;
    if (follow) {
      t.want({dbg::View::kCpu, dbg::Anchor::kPc, -16, shown_bytes,
              live_disassembly_});
    } else {
      t.want({dbg::View::kCpu, dbg::Anchor::kAbsolute,
              static_cast<int>(static_cast<word>(center_pc - 16)), shown_bytes,
              live_disassembly_});
      t.want({dbg::View::kCpu, dbg::Anchor::kPc, 0, 4, live_disassembly_});
    }
  }

  // Drain deferred cache invalidation (set from IPC/HTTP threads)
  if (disasm_cache_pending_clear_.load()) {
    disasm_cache_clear();
  }
  // Invalidate cache on banking change (track each config separately to avoid
  // XOR collisions)

  if (t.ram_config() != disasm_cache_ram_config_ ||
      t.rom_config() != disasm_cache_rom_config_) {
    disasm_cache_.clear();
    disasm_cache_ram_config_ = t.ram_config();
    disasm_cache_rom_config_ = t.rom_config();
  }

  // Record current PC into the execution-trace cache
  disasm_cache_record_pc();

  std::vector<DisasmLine> const lines =
      disassembly_lines(center_pc, line_count);

  // The target's lists: this process's, or a remote core's copy.
  refresh_breakpoint_snapshots();
  const auto& breakpoints = bp_snapshot_cache_;

  // ROM detection: when read and write banks differ for a slot, ROM is overlaid

  // Sticky bank header: shows what's mapped at the current PC slot.
  // Displayed above the scrolling list so it's always visible.
  {
    word const pc_slot = (center_pc >> 14) & 3;
    bool const pc_in_rom = t.slot_in_rom(pc_slot);
    char bank_hdr[64];
    if (pc_in_rom) {
      const char* rom_name =
          (pc_slot == 0) ? "Lower ROM"
          // nested conditional kept intentionally; no clang-tidy auto-fix.
          // NOLINTNEXTLINE(readability-avoid-nested-conditional-operator)
          : (pc_slot == 3) ? "Upper ROM"
                           : "ROM";  // expansion ROM in unusual slot
      snprintf(bank_hdr, sizeof(bank_hdr), "%04X-%04X: %s", pc_slot * 0x4000,
               (pc_slot * 0x4000) + 0x3FFF, rom_name);
    } else if (pc_slot == 1 && t.ram_bank() > 0) {
      snprintf(bank_hdr, sizeof(bank_hdr), "%04X-%04X: RAM (expansion bank %d)",
               pc_slot * 0x4000, (pc_slot * 0x4000) + 0x3FFF, t.ram_bank());
    } else {
      snprintf(bank_hdr, sizeof(bank_hdr), "%04X-%04X: RAM (bank %d)",
               pc_slot * 0x4000, (pc_slot * 0x4000) + 0x3FFF, pc_slot);
    }
    ImGui::PushStyleColor(ImGuiCol_Text, pc_in_rom
                                             ? ImVec4(0.7f, 0.5f, 0.8f, 1.0f)
                                             : ImVec4(0.5f, 0.5f, 0.5f, 1.0f));
    ImGui::TextUnformatted(bank_hdr);
    ImGui::PopStyleColor();
  }

  // beads-5nd: track which line is selected (selection is separate from
  // breakpoint toggling). Plain left-click on a line selects it; the leading
  // gutter toggles a breakpoint. Persisted across frames via static.
  static int disasm_selected_addr = -1;

  if (disasm_scroll_pending_) {
    int rows = 0;  // above the target; a label has a row of its own
    for (const DisasmLine& line : lines) {
      if (line.addr == center_pc) break;
      rows += line.label.empty() ? 1 : 2;
    }
    ImGui::SetNextWindowScroll(
        ImVec2(-1, std::max(0.0f, (static_cast<float>(rows) * line_h) -
                                      (ImGui::GetContentRegionAvail().y *
                                       disasm_scroll_ratio_))));
  }

  if (ImGui::BeginChild("##disasm_scroll", ImVec2(0, 0),
                        ImGuiChildFlags_Borders)) {
    // The first frame of the child has no height to scroll in yet.
    if (ImGui::GetScrollMaxY() > 0) disasm_scroll_pending_ = false;
    int top_idx = 0;  // the first line not scrolled off the top

    // Fixed-width gutter so rows never reflow whether or not a BP marker shows.
    const float gutter_w = ImGui::GetFrameHeight();

    word const pc_now = t.regs().PC.w.l;
    for (int i = 0; i < static_cast<int>(lines.size()); i++) {
      const auto& entry = lines[i];
      if (ImGui::GetCursorPosY() - ImGui::GetStyle().WindowPadding.y <
          ImGui::GetScrollY() - 1.0f)
        top_idx = std::min(i + 1, static_cast<int>(lines.size()) - 1);
      bool const is_pc = (entry.addr == pc_now);
      // clang-tidy FP — variable is mutated
      // (out-param/compound-assign/loop/reference)
      // NOLINTNEXTLINE(misc-const-correctness)
      bool is_bp = false;
      for (const auto& bp : breakpoints) {
        if (bp.address == entry.addr && bp.type != EPHEMERAL) {
          is_bp = true;
          break;
        }
      }

      // --- ROM background tint (dark purple, matching memory hex viewer) ---
      int const slot = (entry.addr >> 14) & 3;
      bool const in_rom = t.slot_in_rom(slot);
      if (in_rom) {
        ImVec2 const rpos = ImGui::GetCursorScreenPos();
        float const row_h = ImGui::GetTextLineHeightWithSpacing();
        float const row_w = ImGui::GetContentRegionAvail().x;
        ImGui::GetWindowDrawList()->AddRectFilled(
            rpos, ImVec2(rpos.x + row_w, rpos.y + row_h),
            IM_COL32(60, 20, 60, 80));
      }

      // Symbol label above the instruction
      if (!entry.label.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.6f, 0.8f, 1.0f, 1.0f));
        ImGui::Text("  %s:", entry.label.c_str());
        ImGui::PopStyleColor();
      }

      // Build display text (the breakpoint marker lives in the gutter column,
      // so the main label is reflow-free regardless of BP state).
      static constexpr const char* kBreakpointMarker =
          "\xe2\x97\x8f";  // Unicode ●
      char label[256];
      snprintf(label, sizeof(label), "%04X  %s", entry.addr,
               entry.text.c_str());

      // --- Breakpoint gutter (beads-5nd) ---
      // A narrow leading Selectable. Clicking it toggles a breakpoint without
      // selecting the line. Only meaningful for code (not data areas).
      ImGui::PushID(i);
      ImVec2 const gutter_pos = ImGui::GetCursorScreenPos();
      bool const gutter_clicked =
          ImGui::Selectable("##bpgutter", false, ImGuiSelectableFlags_None,
                            ImVec2(gutter_w, ImGui::GetTextLineHeight()));
      if (!edit_bps) {
        // A remote core another client controls (or not connected).
        if (ImGui::IsItemHovered() && bp_refused != nullptr) {
          ImGui::SetTooltip("%s", bp_refused);
        }
      } else if (!entry.is_data_area && ImGui::IsItemHovered()) {
        ImGui::SetTooltip(is_bp ? "Click: remove breakpoint"
                                : "Click: add breakpoint");
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      }
      if (gutter_clicked && !entry.is_data_area && edit_bps) {
        if (is_bp)
          t.del_breakpoint(entry.addr);
        else
          t.add_breakpoint(entry.addr);
      }
      if (is_bp) {
        ImVec2 const tsz = ImGui::CalcTextSize(kBreakpointMarker);
        ImGui::GetWindowDrawList()->AddText(
            ImVec2(gutter_pos.x + ((gutter_w - tsz.x) * 0.5f), gutter_pos.y),
            IM_COL32(255, 77, 77, 255), kBreakpointMarker);
      }
      ImGui::PopID();
      ImGui::SameLine(0.0f, 4.0f);

      // Color: green for PC, red for breakpoint, amber for data area, purple
      // for ROM
      int style_colors_pushed = 0;
      if (entry.is_data_area && !is_pc && !is_bp) {
        // Subtle amber background for data area lines
        ImGui::PushStyleColor(ImGuiCol_Header,
                              ImVec4(0.25f, 0.20f, 0.05f, 0.5f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.85f, 0.75f, 0.45f, 1.0f));
        style_colors_pushed = 2;
      } else if (is_pc) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.2f, 1.0f, 0.2f, 1.0f));
        style_colors_pushed = 1;
      } else if (is_bp) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.3f, 0.3f, 1.0f));
        style_colors_pushed = 1;
      } else if (in_rom) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.7f, 0.5f, 0.8f, 1.0f));
        style_colors_pushed = 1;
      }

      bool const is_selected =
          (static_cast<int>(entry.addr) == disasm_selected_addr);
      if (ImGui::Selectable(label,
                            is_pc || entry.is_data_area || is_selected)) {
        // beads-5nd: plain left-click only selects the line. Ctrl-click is a
        // convenience shortcut that also toggles the breakpoint (mirrors the
        // gutter).
        disasm_selected_addr = static_cast<int>(entry.addr);
        if (!entry.is_data_area && ImGui::GetIO().KeyCtrl && edit_bps) {
          if (is_bp)
            t.del_breakpoint(entry.addr);
          else
            t.add_breakpoint(entry.addr);
        }
      }
      if (ImGui::IsItemHovered()) {
        if (entry.is_data_area)
          ImGui::SetTooltip("Data area | Right-click: edit/remove");
        else
          ImGui::SetTooltip(
              "Click: select | Gutter / Ctrl+click: toggle breakpoint | "
              "Right-click: more options");
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      }

      // Right-click context menu
      if (ImGui::BeginPopupContextItem()) {
        std::optional<DataArea> const ctx_da = g_data_areas.find(entry.addr);
        if (!entry.is_data_area) {
          const char* refused = nullptr;
          bool const control = t.can_control(refused);
          if (ImGui::MenuItem("Run to here", nullptr, false, control)) {
            // Shares the bounded, off-render-thread walk the step commands
            // use. The old arm-and-resume had no deadline, no stale-hit drain
            // and no way to report that it never arrived.
            t.run_to(static_cast<word>(entry.addr));
          }
          if (ImGui::MenuItem("Set PC here", nullptr, false, control)) {
            t.set_pc(static_cast<word>(entry.addr));
          }
        }
        if (ImGui::MenuItem("Goto this address")) {
          disasm_show(entry.addr, 0.3f);
          snprintf(disasm_goto_addr_, sizeof(disasm_goto_addr_), "%04X",
                   entry.addr);
        }
        if (ImGui::MenuItem("View in Memory")) {
          navigate_to(entry.addr, NavTarget::MEMORY);
        }
        ImGui::Separator();
        if (ctx_da) {
          if (ImGui::MenuItem("Edit data area")) {
            // Pre-fill the Data Areas mark form and open the window
            snprintf(da_start_, sizeof(da_start_), "%04X", ctx_da->start);
            snprintf(da_end_, sizeof(da_end_), "%04X", ctx_da->end);
            da_type_ =
                (ctx_da->type == DataType::BYTES) ? 0
                // nested conditional kept intentionally; no clang-tidy
                // auto-fix.
                // NOLINTNEXTLINE(readability-avoid-nested-conditional-operator)
                : (ctx_da->type == DataType::WORDS) ? 1
                                                    : 2;
            if (!ctx_da->label.empty())
              snprintf(da_label_, sizeof(da_label_), "%s",
                       ctx_da->label.c_str());
            else
              da_label_[0] = '\0';
            show_data_areas_ = true;
          }
          if (ImGui::MenuItem("Remove data area")) {
            g_data_areas.clear(ctx_da->start);
          }
        } else {
          if (ImGui::MenuItem("Mark as bytes")) {
            g_data_areas.mark(entry.addr, entry.addr, DataType::BYTES);
          }
          if (ImGui::MenuItem("Mark as words")) {
            g_data_areas.mark(entry.addr, entry.addr + 1, DataType::WORDS);
          }
          if (ImGui::MenuItem("Mark as text")) {
            g_data_areas.mark(entry.addr, entry.addr, DataType::TEXT);
          }
        }
        ImGui::EndPopup();
      }

      if (style_colors_pushed > 0) ImGui::PopStyleColor(style_colors_pushed);

      // Follow PC: scroll to keep PC visible
      if (is_pc && disasm_follow_pc_) {
        ImGui::SetScrollHereY(0.3f);
      }
    }

    // The list is a stretch of memory around one address. Scrolled past either
    // end of it, or by the page keys, that address moves.
    int const page =
        std::max(1, static_cast<int>(ImGui::GetWindowHeight() / line_h) - 2);
    bool const past_top = ImGui::GetScrollY() <= 0;
    bool const past_end = ImGui::GetScrollY() >= ImGui::GetScrollMaxY();
    float const wheel = ImGui::IsWindowHovered() && !ImGui::GetIO().KeyCtrl
                            ? ImGui::GetIO().MouseWheel
                            : 0.0f;
    if (disasm_scroll_pending_) {
      // Not where it was sent yet.
    } else if ((wheel < 0 && (past_end || disasm_follow_pc_)) ||
               (wheel > 0 && !past_top && disasm_follow_pc_)) {
      disasm_show(lines[top_idx].addr, 0.0f);
    } else if (wheel > 0 && past_top) {
      disasm_show(lines[0].addr, 0.0f);
    } else if (ImGui::Shortcut(ImGuiKey_PageDown, ImGuiInputFlags_Repeat)) {
      int const last = static_cast<int>(lines.size()) - 1;
      disasm_show(lines[std::min(top_idx + page, last)].addr, 0.0f);
    } else if (ImGui::Shortcut(ImGuiKey_PageUp, ImGuiInputFlags_Repeat)) {
      // Above the list nothing is decoded: two bytes a line come close.
      int const above = std::max(page - top_idx, 0);
      disasm_show(static_cast<word>(lines[std::max(top_idx - page, 0)].addr -
                                    (above * 2)),
                  0.0f);
    }
  }
  ImGui::EndChild();

  if (!open) show_disassembly_ = false;
  ImGui::End();
}

// -----------------------------------------------
// Debug Window 3: Memory Hex Dump
// -----------------------------------------------

void DevToolsUI::memhex_run_search(const std::vector<byte>& pattern) {
  // Linear scan
  memhex_matches_.clear();
  memhex_match_idx_ = -1;
  if (pattern.empty()) return;
  int const plen = static_cast<int>(pattern.size());
  for (int addr = 0; addr <= 0xFFFF - plen + 1; addr++) {
    bool match = true;
    for (int j = 0; j < plen; j++) {
      word const sa = static_cast<word>(addr + j);
      byte const m = memhex_read(sa);
      if (m != pattern[j]) {
        match = false;
        break;
      }
    }
    if (match) memhex_matches_.push_back(static_cast<word>(addr));
  }
  if (memhex_matches_.empty()) {
    imgui_toast_info("Not found in memory: " + std::string(memhex_search_));
    return;
  }
  memhex_match_idx_ = 0;
  memhex_goto_value_ = memhex_matches_[0];
}

void DevToolsUI::memhex_begin_edit(word addr, char digit) {
  const char* refused = nullptr;
  if (!t_->can_control(refused)) {
    imgui_toast_error(refused != nullptr ? refused : "Memory is read-only");
    return;
  }
  if (memhex_cpu_view_ && t_->slot_in_rom(addr >> 14)) {
    char msg[96];
    snprintf(msg, sizeof(msg),
             "%04X shows ROM. Turn CPU view off to edit the RAM under it.",
             addr);
    imgui_toast_error(msg);
    return;
  }
  memhex_sel_addr_ = addr;
  memhex_edit_addr_ = addr;
  memhex_edit_focus_ = true;
  memhex_edit_to_end_ = digit != 0;
  if (digit != 0)
    snprintf(memhex_edit_buf_, sizeof(memhex_edit_buf_), "%c", digit);
  else
    snprintf(memhex_edit_buf_, sizeof(memhex_edit_buf_), "%02X",
             memhex_read(addr));
}

void DevToolsUI::memhex_end_edit() {
  memhex_edit_addr_ = -1;
  memhex_sel_addr_ = -1;
  memhex_edit_buf_[0] = '\0';
}

void DevToolsUI::render_memory_hex() {
  apply_default_window_layout(2, 520, 400);

  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  bool open = true;
  if (!ImGui::Begin("Memory Hex", &open, ImGuiWindowFlags_MenuBar)) {
    if (!open) show_memory_hex_ = false;
    ImGui::End();
    return;
  }
  dbg::IDebugTarget& t = *t_;
  bool const lacks = t.may_lack_bytes();
  dbg::View const view =
      memhex_cpu_view_ ? dbg::View::kCpu : dbg::View::kCpuRam;

  // Toolbar
  if (ImGui::BeginMenuBar()) {
    ImGui::SetNextItemWidth(ui_dpi_px(60));
    if (ImGui::InputText("Goto##memhex", memhex_goto_addr_,
                         sizeof(memhex_goto_addr_),
                         ImGuiInputTextFlags_CharsHexadecimal |
                             ImGuiInputTextFlags_EnterReturnsTrue)) {
      unsigned long addr;
      if (parse_hex(memhex_goto_addr_, &addr, 0xFFFF)) {
        memhex_goto_value_ = static_cast<int>(addr);
      }
    }
    ImGui::Separator();
    ImGui::Text("W:");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ui_dpi_px(40));
    // clang-tidy FP — variable is mutated
    // (out-param/compound-assign/loop/reference)
    // NOLINTNEXTLINE(misc-const-correctness)
    int bpr = memhex_bytes_per_row_;
    if (ImGui::InputInt("##bpr", &bpr, 0, 0)) {
      if (bpr >= 4 && bpr <= 32) memhex_bytes_per_row_ = bpr;
    }
    ImGui::Separator();
    ImGui::Checkbox("CPU view", &memhex_cpu_view_);
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          "ON: show what the Z80 would read right now, including ROM "
          "overlays.\n"
          "OFF (default): show the banked RAM byte, ignoring ROM overlays.\n\n"
          "Addresses under a paged-in ROM differ. A variable at &1AF1 reads as "
          "&3E\n"
          "in CPU view whenever the OS has the lower ROM banked in, so the "
          "cell\n"
          "appears to flicker; RAM view shows the value the program stored.");
    }
    ImGui::Separator();
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(
          "Right-click a byte for navigation options.\n"
          "Double-click a byte to edit it, or select it and type.\n"
          "With CPU view off the RAM under a ROM can be edited too.");
    if (t.has_live_refresh()) {
      ImGui::Separator();
      render_live_toggle(live_memory_hex_);
    }
    ImGui::EndMenuBar();
  }
  if (render_no_state()) {
    // A Find waiting for a core that went away must not run on the next.
    memhex_search_pending_ = false;
    if (!open) show_memory_hex_ = false;
    ImGui::End();
    return;
  }

  // ── Search bar ──
  {
    ImGui::SetNextItemWidth(ui_dpi_px(120));
    bool do_search =
        ImGui::InputText("Find##mh", memhex_search_, sizeof(memhex_search_),
                         ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if (ImGui::SmallButton(memhex_search_hex_ ? "Hex" : "ASCII")) {
      memhex_search_hex_ = !memhex_search_hex_;
      memhex_matches_.clear();
      memhex_match_idx_ = -1;
    }
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Toggle Hex/ASCII search mode");
    ImGui::SameLine();
    do_search |= ImGui::SmallButton("Go##mhsearch");
    ImGui::SameLine();
    if (ImGui::SmallButton("<##mhprev") && !memhex_matches_.empty()) {
      memhex_match_idx_ =
          (memhex_match_idx_ - 1 + static_cast<int>(memhex_matches_.size())) %
          static_cast<int>(memhex_matches_.size());
      memhex_goto_value_ = memhex_matches_[memhex_match_idx_];
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(">##mhnext") && !memhex_matches_.empty()) {
      memhex_match_idx_ =
          (memhex_match_idx_ + 1) % static_cast<int>(memhex_matches_.size());
      memhex_goto_value_ = memhex_matches_[memhex_match_idx_];
    }
    if (!memhex_matches_.empty()) {
      ImGui::SameLine();
      ImGui::Text("%d/%d", memhex_match_idx_ + 1,
                  static_cast<int>(memhex_matches_.size()));
    }

    if (do_search && memhex_search_[0]) {
      // Parse search pattern
      std::vector<byte> pattern;
      if (memhex_search_hex_) {
        // Parse space-separated hex bytes: "C3 00 40"
        const char* p = memhex_search_;
        while (*p) {
          while (*p == ' ') p++;
          if (!*p) break;
          char* end;
          unsigned long const v = strtoul(p, &end, 16);
          if (end == p) {
            pattern.clear();
            imgui_toast_error("Not hex bytes: " + std::string(memhex_search_));
            break;
          }
          if (v > 0xFF) {
            pattern.clear();
            imgui_toast_error("Hex byte > FF");
            break;
          }
          pattern.push_back(static_cast<byte>(v));
          p = end;
        }
      } else {
        // ASCII: use raw bytes
        for (const char* p = memhex_search_; *p; p++)
          pattern.push_back(static_cast<byte>(*p));
      }
      if (lacks) {
        // The scan needs all 64 KiB of the view: it runs when they are here.
        memhex_matches_.clear();
        memhex_match_idx_ = -1;
        memhex_pending_pattern_ = std::move(pattern);
        memhex_search_pending_ = !memhex_pending_pattern_.empty();
      } else {
        memhex_run_search(pattern);
      }
    } else if (do_search) {
      imgui_toast_info("Enter bytes or text to find");
    }
    if (memhex_search_pending_) {
      t.want({view, dbg::Anchor::kAbsolute, 0, 0x10000, false});
      if (t.known(view, 0, 0x10000)) {
        memhex_search_pending_ = false;
        memhex_run_search(memhex_pending_pattern_);
      } else {
        ImGui::SameLine();
        ImGui::TextDisabled("(reading the core's memory)");
      }
    }
  }

  int const bytes_per_row = memhex_bytes_per_row_;
  int const total_rows = (0x10000 + bytes_per_row - 1) / bytes_per_row;

  // Collect watchpoint ranges for highlighting (the target's lists).
  refresh_breakpoint_snapshots();
  const auto& watchpoints = wp_snapshot_cache_;

  // Pre-compute search pattern length (avoids reparse per byte in render loop)
  int search_plen = 0;
  if (!memhex_matches_.empty() && memhex_search_[0]) {
    if (memhex_search_hex_) {
      for (const char* sp = memhex_search_; *sp;) {
        while (*sp == ' ') sp++;
        if (!*sp) break;
        char* se;
        strtoul(sp, &se, 16);
        if (se == sp) break;
        search_plen++;
        sp = se;
      }
    } else {
      search_plen = static_cast<int>(strlen(memhex_search_));
    }
  }

  if (ImGui::BeginChild("##hexview", ImVec2(0, 0), ImGuiChildFlags_Borders)) {
    // Use clipper for efficient scrolling over all 64K
    ImGuiListClipper clipper;
    clipper.Begin(total_rows);

    // Handle goto
    if (memhex_goto_value_ >= 0) {
      int const target_row = memhex_goto_value_ / bytes_per_row;
      float const item_height = ImGui::GetTextLineHeightWithSpacing();
      ImGui::SetScrollY(target_row * item_height);
      memhex_goto_value_ = -1;
    }

    // The context menu opens when the button is let go.
    bool const opens_menu =
        ImGui::IsMouseReleased(1) && ImGui::IsWindowHovered();
    if (opens_menu) memhex_ctx_addr_ = -1;
    ImVec2 const mouse = ImGui::GetMousePos();
    float const char_w = ImGui::CalcTextSize("0").x;

    // ROM detection: when read and write banks differ for a slot, ROM is
    // overlaid

    while (clipper.Step()) {
      // Only the rows on screen are asked of a remote core.
      t.want({view, dbg::Anchor::kAbsolute,
              clipper.DisplayStart * bytes_per_row,
              static_cast<std::uint32_t>(
                  (clipper.DisplayEnd - clipper.DisplayStart) * bytes_per_row),
              live_memory_hex_});
      for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; row++) {
        unsigned int const base_addr = row * bytes_per_row;

        // Check if this row overlaps any ROM-overlaid 16K slot
        int const slot = (base_addr >> 14) & 3;
        bool const in_rom = t.slot_in_rom(slot);

        // ROM row background tint (dark purple)
        if (in_rom) {
          ImVec2 const rpos = ImGui::GetCursorScreenPos();
          float const row_h = ImGui::GetTextLineHeightWithSpacing();
          float const row_w = ImGui::GetContentRegionAvail().x;
          ImGui::GetWindowDrawList()->AddRectFilled(
              rpos, ImVec2(rpos.x + row_w, rpos.y + row_h),
              IM_COL32(60, 20, 60, 80));
        }

        // Address
        if (in_rom) {
          ImGui::TextColored(ImVec4(0.7f, 0.5f, 0.8f, 1.0f),
                             "%04X:", base_addr & 0xFFFF);
        } else {
          ImGui::Text("%04X:", base_addr & 0xFFFF);
        }

        // Hex bytes with watchpoint highlighting
        for (int col = 0; col < bytes_per_row; col++) {
          word const a = (base_addr + col) & 0xFFFF;
          byte const val = memhex_read(a);

          ImGui::SameLine();

          // Check watchpoint highlighting
          //
          // clang-tidy FP — variable is mutated.
          // NOLINTNEXTLINE(misc-const-correctness)
          bool wp_r = false;
          // clang-tidy FP — variable is mutated.
          // NOLINTNEXTLINE(misc-const-correctness)
          bool wp_w = false;
          for (const auto& wp : watchpoints) {
            if (wp.length > 0 && a >= wp.address &&
                a < wp.address + wp.length) {
              if (wp.type == READ || wp.type == READWRITE) wp_r = true;
              if (wp.type == WRITE || wp.type == READWRITE) wp_w = true;
            }
          }

          bool const colored = wp_r || wp_w;
          if (wp_r && wp_w) {
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  ImVec4(1.0f, 1.0f, 0.2f, 1.0f));
          } else if (wp_w) {
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  ImVec4(1.0f, 0.3f, 0.3f, 1.0f));
          } else if (wp_r) {
            ImGui::PushStyleColor(ImGuiCol_Text,
                                  ImVec4(0.3f, 1.0f, 0.3f, 1.0f));
          }

          // Inline editing or display
          {
            bool const is_editing = (memhex_edit_addr_ == static_cast<int>(a));
            bool const is_selected = (memhex_sel_addr_ == static_cast<int>(a));
            char hex_label[8];
            snprintf(hex_label, sizeof(hex_label), "%02X", val);
            if (lacks && !t.known(view, a, 1)) {
              snprintf(hex_label, sizeof(hex_label), "--");
            }

            if (is_editing) {
              // Compact inline edit — fixed width matching "FF"
              ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                                  ImVec2(ui_dpi_px(0), ui_dpi_px(0)));
              ImGui::SetNextItemWidth(ImGui::CalcTextSize("FF").x);
              if (memhex_edit_focus_) {
                ImGui::SetKeyboardFocusHere();
                // Don't clear yet — give InputText one frame to activate
              }
              ImGuiInputTextFlags const eflags =
                  ImGuiInputTextFlags_CharsHexadecimal |
                  ImGuiInputTextFlags_EnterReturnsTrue |
                  ImGuiInputTextFlags_AutoSelectAll |
                  ImGuiInputTextFlags_CallbackAlways;
              // Taking the focus selects the text, so the second digit typed
              // would replace the first.
              auto const to_end = [](ImGuiInputTextCallbackData* data) {
                bool& pending = *static_cast<bool*>(data->UserData);
                if (pending) {
                  data->CursorPos = data->BufTextLen;
                  data->SelectionStart = data->SelectionEnd = data->CursorPos;
                }
                pending = false;
                return 0;
              };
              bool const committed = ImGui::InputText(
                  "##mhedit", memhex_edit_buf_, sizeof(memhex_edit_buf_),
                  eflags, to_end, &memhex_edit_to_end_);
              memhex_takes_digits_ |= ImGui::IsWindowFocused();
              ImGui::PopStyleVar();

              // Clear the focus request AFTER InputText has had a chance to use
              // it
              memhex_edit_focus_ = false;

              if (committed) {
                unsigned long nv;
                if (parse_hex(memhex_edit_buf_, &nv, 0xFF)) {
                  t.write(a, static_cast<byte>(nv));
                }
                memhex_end_edit();
              } else if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                memhex_end_edit();
              }
            } else {
              // Normal display — clickable
              if (is_selected) {
                // Draw selection highlight — bright blue
                ImVec2 const tpos = ImGui::GetCursorScreenPos();
                ImVec2 const tsz = ImGui::CalcTextSize(hex_label);
                ImGui::GetWindowDrawList()->AddRectFilled(
                    tpos, ImVec2(tpos.x + tsz.x, tpos.y + tsz.y),
                    IM_COL32(40, 80, 220, 180));
              }
              ImGui::Text("%s", hex_label);

              if (ImGui::IsItemClicked(0)) {
                memhex_sel_addr_ = static_cast<int>(a);
              }
              // Start editing: double-click OR type while selected
              if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0))
                memhex_begin_edit(a, 0);
              // The selection outlives the focus: a digit typed into another
              // field, or into the CPC, is not for this byte.
              ImGuiIO const& io = ImGui::GetIO();
              if (is_selected && ImGui::IsWindowFocused() &&
                  !io.WantTextInput) {
                memhex_takes_digits_ = true;
                bool const chord = io.KeyCtrl || io.KeyAlt || io.KeySuper;
                for (int digit = 0; digit < 16 && !chord; digit++) {
                  auto const key = static_cast<ImGuiKey>(
                      digit < 10 ? ImGuiKey_0 + digit
                                 : ImGuiKey_A + (digit - 10));
                  if (ImGui::IsKeyPressed(key, false)) {
                    memhex_begin_edit(a, "0123456789ABCDEF"[digit]);
                    break;
                  }
                }
              }
            }
          }
          if (opens_menu) {
            // Its cell, with half of the gap to either side.
            float const gap = ImGui::GetStyle().ItemSpacing.x / 2;
            if (mouse.x >= ImGui::GetItemRectMin().x - gap &&
                mouse.x < ImGui::GetItemRectMax().x + gap &&
                mouse.y >= ImGui::GetItemRectMin().y &&
                mouse.y < ImGui::GetItemRectMin().y +
                              ImGui::GetTextLineHeightWithSpacing())
              memhex_ctx_addr_ = a;
          }

          // Flash-highlight the navigation target byte
          if (memhex_highlight_frames_ > 0 &&
              a == static_cast<word>(memhex_highlight_addr_)) {
            float const alpha =
                static_cast<float>(memhex_highlight_frames_) / 90.0f;
            ImVec2 const rmin = ImGui::GetItemRectMin();
            ImVec2 const rmax = ImGui::GetItemRectMax();
            ImGui::GetWindowDrawList()->AddRectFilled(
                rmin, rmax,
                ImGui::ColorConvertFloat4ToU32(
                    ImVec4(1.0f, 0.8f, 0.0f, 0.5f * alpha)));
          }

          // Search match highlighting (yellow background, O(log N) via sorted
          // matches)
          if (search_plen > 0 && !memhex_matches_.empty()) {
            // Find first match whose start + plen > a (i.e. could contain a)
            word const range_start = (a >= static_cast<word>(search_plen - 1))
                                         ? a - (search_plen - 1)
                                         : 0;
            auto it = std::lower_bound(memhex_matches_.begin(),
                                       memhex_matches_.end(), range_start);
            if (it != memhex_matches_.end() && a >= *it &&
                a < *it + search_plen) {
              ImVec2 const rmin = ImGui::GetItemRectMin();
              ImVec2 const rmax = ImGui::GetItemRectMax();
              bool const is_current =
                  (memhex_match_idx_ >= 0 &&
                   memhex_matches_[memhex_match_idx_] == *it);
              ImU32 const hcol = is_current ? IM_COL32(255, 200, 0, 100)
                                            : IM_COL32(200, 200, 0, 60);
              ImGui::GetWindowDrawList()->AddRectFilled(rmin, rmax, hcol);
            }
          }

          if (colored) ImGui::PopStyleColor();
        }

        // ASCII column
        ImGui::SameLine();
        char ascii[33];
        int const asc_len = bytes_per_row < 32 ? bytes_per_row : 32;
        for (int col = 0; col < asc_len; col++) {
          byte const b = memhex_read((base_addr + col) & 0xFFFF);
          ascii[col] = (b >= 32 && b < 127) ? static_cast<char>(b) : '.';
        }
        ascii[asc_len] = '\0';
        ImGui::Text("|%s|", ascii);
        if (opens_menu && mouse.y >= ImGui::GetItemRectMin().y &&
            mouse.y < ImGui::GetItemRectMin().y +
                          ImGui::GetTextLineHeightWithSpacing()) {
          float const col =
              ((mouse.x - ImGui::GetItemRectMin().x) / char_w) - 1;
          if (col >= 0 && col < static_cast<float>(asc_len))
            memhex_ctx_addr_ = static_cast<int>(
                (base_addr + static_cast<unsigned int>(col)) & 0xFFFF);
        }
      }
    }
    clipper.End();

    // Right-click context menu for the whole hex view
    if (ImGui::BeginPopupContextWindow("##memhex_ctx")) {
      // The byte right-clicked, or the row's first beside the bytes
      float const item_height = ImGui::GetTextLineHeightWithSpacing();
      ImVec2 const click_pos = ImGui::GetMousePosOnOpeningCurrentPopup();
      ImVec2 const win_pos = ImGui::GetWindowPos();
      ImVec2 const content_min = ImGui::GetWindowContentRegionMin();
      float const scroll = ImGui::GetScrollY();
      int row = static_cast<int>(
          (click_pos.y - win_pos.y - content_min.y + scroll) / item_height);
      row = std::max(row, 0);
      if (row >= total_rows) row = total_rows - 1;
      word const ctx_addr =
          memhex_ctx_addr_ >= 0
              ? static_cast<word>(memhex_ctx_addr_)
              : static_cast<word>((row * bytes_per_row) & 0xFFFF);

      ImGui::TextDisabled("%04X", ctx_addr);
      ImGui::Separator();
      if (ImGui::MenuItem("Edit byte")) {
        memhex_begin_edit(ctx_addr, 0);
      }
      if (ImGui::MenuItem("Disassemble here")) {
        navigate_to(ctx_addr, NavTarget::DISASM);
      }
      if (ImGui::MenuItem("View as graphics")) {
        navigate_to(ctx_addr, NavTarget::GFX);
      }
      ImGui::EndPopup();
    }
  }
  ImGui::EndChild();

  if (memhex_highlight_frames_ > 0) memhex_highlight_frames_--;

  if (!open) show_memory_hex_ = false;
  ImGui::End();
}

// -----------------------------------------------
// Debug Window 4: Stack
// -----------------------------------------------

void DevToolsUI::render_stack() {
  apply_default_window_layout(3, 260, 400);

  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  bool open = true;
  if (!ImGui::Begin("Stack", &open)) {
    if (!open) show_stack_ = false;
    ImGui::End();
    return;
  }
  if (render_no_state()) {
    if (!open) show_stack_ = false;
    ImGui::End();
    return;
  }
  dbg::IDebugTarget& t = *t_;
  render_run_state_chip(*t_);  // beads-rj4
  if (t.has_live_refresh()) render_live_toggle(live_stack_);
  ImGui::SameLine();
  word const sp = t.regs().SP.w.l;
  ImGui::Text("| SP = %04X", sp);
  ImGui::Separator();

  if (ImGui::BeginChild("##stack_entries", ImVec2(0, 0),
                        ImGuiChildFlags_Borders)) {
    constexpr int MAX_DEPTH = 32;
    // A cached target fetches the slots, and the three bytes before the
    // first kProbedSlots values (the likely return addresses): asking for
    // all 32 sprayed up to ~30 KB of arbitrary ranges over each refresh.
    constexpr int kProbedSlots = 8;
    t.want({dbg::View::kCpu, dbg::Anchor::kSp, 0, MAX_DEPTH * 2, live_stack_});
    for (int i = 0; i < MAX_DEPTH; i++) {
      word const addr = (sp + (i * 2)) & 0xFFFF;
      byte const lo = t.read(dbg::View::kCpu, addr);
      byte const hi = t.read(dbg::View::kCpu, (addr + 1) & 0xFFFF);
      word const value = (hi << 8) | lo;

      // Heuristic: check if the instruction before `value` is a CALL or RST.
      // A remote core is asked for those three bytes too; the marker shows
      // once they are here.
      if (i < kProbedSlots && value >= 1) {
        word const from = value >= 3 ? value - 3 : 0;
        t.want({dbg::View::kCpu, dbg::Anchor::kAbsolute, from,
                static_cast<std::uint32_t>(value - from), live_stack_,
                /*derived=*/true});
      }
      bool is_ret_addr = false;
      if (value >= 3) {
        byte const op3 = t.read(dbg::View::kCpu, (value - 3) & 0xFFFF);
        if (op3 == 0xCD || (op3 & 0xC7) == 0xC4) is_ret_addr = true;
      }
      if (value >= 1 && !is_ret_addr) {
        byte const op1 = t.read(dbg::View::kCpu, (value - 1) & 0xFFFF);
        if ((op1 & 0xC7) == 0xC7) is_ret_addr = true;
      }

      // Look up symbol
      std::string const sym = t.symbol_at(value);

      if (is_ret_addr) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.5f, 1.0f, 0.5f, 1.0f));
      }

      std::string line;
      if (!sym.empty()) {
        char prefix[32];
        snprintf(prefix, sizeof(prefix), "SP+%02X: %04X %s", i * 2, value,
                 is_ret_addr ? "[call] " : "");
        line = std::string(prefix) + sym;
      } else {
        char buf[48];
        snprintf(buf, sizeof(buf), "SP+%02X: %04X%s", i * 2, value,
                 is_ret_addr ? "  [call]" : "");
        line = buf;
      }

      // Double-click navigates disassembly
      if (ImGui::Selectable(line.c_str(), false,
                            ImGuiSelectableFlags_AllowDoubleClick)) {
        if (ImGui::IsMouseDoubleClicked(0)) {
          navigate_disassembly(value);
        }
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Double-click to view in Disassembly");
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      }

      if (is_ret_addr) ImGui::PopStyleColor();
    }
  }
  ImGui::EndChild();

  if (!open) show_stack_ = false;
  ImGui::End();
}

// -----------------------------------------------
// Debug Window 5: Breakpoint / Watchpoint List
// -----------------------------------------------

void DevToolsUI::render_breakpoints() {
  apply_default_window_layout(4, 500, 300);

  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  bool open = true;
  if (!ImGui::Begin("Breakpoints & Watchpoints & IO###BPWindow", &open)) {
    if (!open) show_breakpoints_ = false;
    ImGui::End();
    return;
  }

  dbg::IDebugTarget& t = *t_;
  // A remote core another client controls: the lists show, the edits are
  // disabled with the reason. Locally always allowed.
  const char* refused = nullptr;
  bool const control = t.can_control(refused);
  render_list_status(t.breakpoints_status());
  // The forms' adds a remote core has answered since the last frame, read
  // whether or not their headers are open.
  if (form_add_taken(t, quick_add_ticket_)) quick_bp_addr_[0] = '\0';
  if (form_add_taken(t, bp_add_ticket_)) {
    bp_addr_[0] = bp_cond_[0] = bp_pass_[0] = '\0';
  }
  if (form_add_taken(t, wp_add_ticket_)) wp_addr_[0] = '\0';
  if (form_add_taken(t, iobp_add_ticket_)) iobp_port_[0] = '\0';
  if (!control) {
    ImGui::TextDisabled("%s", refused != nullptr ? refused : "");
    ImGui::BeginDisabled();
  }
  // Clear all buttons
  if (ImGui::Button("Clear All BPs")) t.clear_breakpoints(dbg::BpList::kExec);
  ImGui::SameLine();
  if (ImGui::Button("Clear All WPs")) t.clear_breakpoints(dbg::BpList::kWatch);
  ImGui::SameLine();
  if (ImGui::Button("Clear All IOBPs")) t.clear_breakpoints(dbg::BpList::kIo);

  // beads-w38: quick inline "add breakpoint by address" row. Accepts a hex
  // address or a known symbol name (resolved via the symbol file).
  {
    auto add_quick_bp = [&]() {
      if (quick_bp_addr_[0] == '\0') return;
      unsigned long addr;
      // clang-tidy FP — variable is mutated
      // (out-param/compound-assign/loop/reference)
      // NOLINTNEXTLINE(misc-const-correctness)
      word sym_addr = 0;
      bool resolved = false;
      if (parse_hex(quick_bp_addr_, &addr, 0xFFFF)) {
        sym_addr = static_cast<word>(addr);
        resolved = true;
      } else if (t.symbol_address(quick_bp_addr_, sym_addr)) {
        resolved = true;  // a symbol name resolved to an address
      }
      if (!resolved) {
        imgui_toast_error("Bad breakpoint address/symbol");
        return;
      }
      // A plain breakpoint (locally z80_add_breakpoint, as before); the text
      // stays until a remote core took it.
      std::string err;
      dbg::EditTicket ticket = 0;
      if (!t.add_breakpoint_cond(sym_addr, "", 0, err, ticket)) {
        imgui_toast_error(err);
      } else if (ticket == 0) {
        quick_bp_addr_[0] = '\0';
      } else {
        quick_add_ticket_ = ticket;
      }
    };
    bool const waiting = quick_add_ticket_ != 0;
    if (waiting) ImGui::BeginDisabled();
    ImGui::SetNextItemWidth(ui_dpi_px(90));
    if (ImGui::InputText("##quickbp", quick_bp_addr_, sizeof(quick_bp_addr_),
                         ImGuiInputTextFlags_EnterReturnsTrue))
      add_quick_bp();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Hex address or symbol name");
    ImGui::SameLine();
    if (ImGui::Button("Add BP##quick")) add_quick_bp();
    if (waiting) ImGui::EndDisabled();
  }
  if (!control) ImGui::EndDisabled();

  refresh_breakpoint_snapshots();
  const auto& bps = bp_snapshot_cache_;
  const auto& wps = wp_snapshot_cache_;
  const auto& iobps = iobp_snapshot_cache_;

  // Count visible (non-ephemeral) breakpoints
  //
  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  int bp_visible = 0;
  for (const auto& bp : bps) {
    if (bp.type != EPHEMERAL) bp_visible++;
  }
  ImGui::Text("BP: %d  |  WP: %zu  |  IO: %zu", bp_visible, wps.size(),
              iobps.size());
  ImGui::Separator();

  if (ImGui::BeginTable("bpwp_table", 5,
                        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_Resizable)) {
    ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 50);
    ImGui::TableSetupColumn("Address/Port", ImGuiTableColumnFlags_WidthFixed,
                            100);
    ImGui::TableSetupColumn("Condition", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Hits", ImGuiTableColumnFlags_WidthFixed, 40);
    ImGui::TableSetupColumn("##del", ImGuiTableColumnFlags_WidthFixed, 20);
    ImGui::TableHeadersRow();

    // Breakpoints
    for (size_t i = 0; i < bps.size(); i++) {
      const auto& bp = bps[i];
      if (bp.type == EPHEMERAL) continue;

      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::Text("BP");
      ImGui::TableSetColumnIndex(1);
      ImGui::PushID(static_cast<int>(i));
      {
        std::string const sym = t.symbol_at(static_cast<word>(bp.address));
        ImGui::PushStyleColor(ImGuiCol_Text, kLinkColor);
        char bp_label[80];
        if (!sym.empty())
          snprintf(bp_label, sizeof(bp_label), "%04X %s", bp.address,
                   sym.c_str());
        else
          snprintf(bp_label, sizeof(bp_label), "%04X", bp.address);
        if (ImGui::Selectable(bp_label, false,
                              ImGuiSelectableFlags_DontClosePopups))
          navigate_to(bp.address, NavTarget::DISASM);
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip("Click to show in Disassembly");
          ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
        ImGui::PopStyleColor();
      }
      ImGui::TableSetColumnIndex(2);
      if (!bp.condition_str.empty())
        ImGui::TextUnformatted(bp.condition_str.c_str());
      ImGui::TableSetColumnIndex(3);
      ImGui::Text("%d", bp.hit_count);
      ImGui::TableSetColumnIndex(4);
      if (!control) ImGui::BeginDisabled();
      if (ImGui::SmallButton("X")) {
        t.del_breakpoint(static_cast<word>(bp.address));
      }
      if (!control) ImGui::EndDisabled();
      ImGui::PopID();
    }

    // Watchpoints
    for (size_t i = 0; i < wps.size(); i++) {
      const auto& wp = wps[i];
      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      const char* wp_type =
          (wp.type == READ) ? "WP/R"
          // nested conditional kept intentionally; no clang-tidy auto-fix.
          // NOLINTNEXTLINE(readability-avoid-nested-conditional-operator)
          : (wp.type == WRITE) ? "WP/W"
                               : "WP/RW";
      ImGui::Text("%s", wp_type);
      ImGui::TableSetColumnIndex(1);
      ImGui::PushID(1000 + static_cast<int>(i));
      {
        ImGui::PushStyleColor(ImGuiCol_Text, kLinkColor);
        char wp_label[32];
        if (wp.length > 1)
          snprintf(wp_label, sizeof(wp_label), "%04X+%d",
                   static_cast<word>(wp.address), wp.length);
        else
          snprintf(wp_label, sizeof(wp_label), "%04X",
                   static_cast<word>(wp.address));
        if (ImGui::Selectable(wp_label, false,
                              ImGuiSelectableFlags_DontClosePopups))
          navigate_to(static_cast<word>(wp.address), NavTarget::MEMORY);
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip("Click to show in Memory Hex");
          ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
        ImGui::PopStyleColor();
      }
      ImGui::TableSetColumnIndex(2);
      if (!wp.condition_str.empty())
        ImGui::TextUnformatted(wp.condition_str.c_str());
      ImGui::TableSetColumnIndex(3);
      ImGui::Text("%d", wp.hit_count);
      ImGui::TableSetColumnIndex(4);
      if (!control) ImGui::BeginDisabled();
      if (ImGui::SmallButton("X")) {
        t.del_watchpoint(static_cast<int>(i), wp);
      }
      if (!control) ImGui::EndDisabled();
      ImGui::PopID();
    }

    // IO Breakpoints
    for (size_t i = 0; i < iobps.size(); i++) {
      const auto& iobp = iobps[i];
      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      const char* dir_str =
          (iobp.dir == IO_IN) ? "IO/IN"
          // nested conditional kept intentionally; no clang-tidy auto-fix.
          // NOLINTNEXTLINE(readability-avoid-nested-conditional-operator)
          : (iobp.dir == IO_OUT) ? "IO/OUT"
                                 : "IO/RW";
      ImGui::Text("%s", dir_str);
      ImGui::TableSetColumnIndex(1);
      ImGui::Text("%04X/%04X", iobp.port, iobp.mask);
      ImGui::TableSetColumnIndex(2);
      if (!iobp.condition_str.empty())
        ImGui::TextUnformatted(iobp.condition_str.c_str());
      ImGui::TableSetColumnIndex(3);
      ImGui::Text("-");
      ImGui::TableSetColumnIndex(4);
      ImGui::PushID(2000 + static_cast<int>(i));
      if (!control) ImGui::BeginDisabled();
      if (ImGui::SmallButton("X")) {
        t.del_io_breakpoint(static_cast<int>(i), iobp);
      }
      if (!control) ImGui::EndDisabled();
      ImGui::PopID();
    }

    ImGui::EndTable();
  }

  // Add Breakpoint form
  ImGui::Spacing();
  if (!control) ImGui::BeginDisabled();
  if (ImGui::CollapsingHeader("Add Breakpoint",
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    // A remote core answers later: the fields stay, and take no typing,
    // until it took the breakpoint, so a refusal (a condition it cannot
    // parse, no comparator left) leaves the text to correct.
    bool const waiting = bp_add_ticket_ != 0;
    if (waiting) ImGui::BeginDisabled();
    ImGui::SetNextItemWidth(ui_dpi_px(60));
    ImGui::InputText("Addr##bp", bp_addr_, sizeof(bp_addr_),
                     ImGuiInputTextFlags_CharsHexadecimal);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ui_dpi_px(180));
    ImGui::InputText("Condition##bp", bp_cond_, sizeof(bp_cond_));
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip(
          "e.g. A==0x42, (HL)>0x100, BC==DE\nLeave empty for unconditional");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ui_dpi_px(40));
    ImGui::InputText("Pass##bp", bp_pass_, sizeof(bp_pass_),
                     ImGuiInputTextFlags_CharsDecimal);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Break after N hits (0 = every hit)");
    ImGui::SameLine();
    if (ImGui::Button("Add BP")) {
      unsigned long addr;
      if (parse_hex(bp_addr_, &addr, 0xFFFF)) {
        // clang-tidy FP — variable is mutated
        // (out-param/compound-assign/loop/reference)
        // NOLINTNEXTLINE(misc-const-correctness)
        std::string const cond_str(bp_cond_);
        int pass = (bp_pass_[0] != '\0') ? std::atoi(bp_pass_) : 0;
        pass = std::max(pass, 0);
        // The target parses the condition (locally) or the core does.
        std::string err;
        dbg::EditTicket ticket = 0;
        if (!t.add_breakpoint_cond(static_cast<word>(addr), cond_str, pass, err,
                                   ticket)) {
          imgui_toast_error(err);
        } else if (ticket == 0) {
          bp_addr_[0] = bp_cond_[0] = bp_pass_[0] = '\0';
        } else {
          bp_add_ticket_ = ticket;
        }
      } else {
        imgui_toast_error("Bad breakpoint address (0-FFFF)");
      }
    }
    if (waiting) ImGui::EndDisabled();
  }

  // Add Watchpoint form
  if (ImGui::CollapsingHeader("Add Watchpoint")) {
    bool const waiting = wp_add_ticket_ != 0;  // as the Add BP form
    if (waiting) ImGui::BeginDisabled();
    ImGui::SetNextItemWidth(ui_dpi_px(60));
    ImGui::InputText("Addr##wp", wp_addr_, sizeof(wp_addr_),
                     ImGuiInputTextFlags_CharsHexadecimal);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ui_dpi_px(40));
    ImGui::InputText("Len##wp", wp_len_, sizeof(wp_len_),
                     ImGuiInputTextFlags_CharsDecimal);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ui_dpi_px(80));
    const char* const wp_types[] = {"Read", "Write", "R/W"};
    ImGui::Combo("Type##wp", &wp_type_, wp_types, 3);
    ImGui::SameLine();
    if (ImGui::Button("Add WP")) {
      unsigned long addr;
      if (parse_hex(wp_addr_, &addr, 0xFFFF)) {
        long const len_val = std::strtol(wp_len_, nullptr, 10);
        int const len =
            (len_val > 0 && len_val <= 0xFFFF) ? static_cast<int>(len_val) : 1;
        WatchpointType const wt =
            (wp_type_ == 0) ? READ
            // nested conditional kept intentionally; no clang-tidy auto-fix.
            // NOLINTNEXTLINE(readability-avoid-nested-conditional-operator)
            : (wp_type_ == 1) ? WRITE
                              : READWRITE;
        std::string err;
        dbg::EditTicket ticket = 0;
        if (!t.add_watchpoint(static_cast<word>(addr), static_cast<word>(len),
                              wt, err, ticket)) {
          imgui_toast_error(err);
        } else if (ticket == 0) {
          wp_addr_[0] = '\0';
        } else {
          wp_add_ticket_ = ticket;
        }
      } else {
        imgui_toast_error("Bad watchpoint address (0-FFFF)");
      }
    }
    if (waiting) ImGui::EndDisabled();
  }

  // Add IO Breakpoint form
  if (ImGui::CollapsingHeader("Add IO Breakpoint")) {
    bool const waiting = iobp_add_ticket_ != 0;  // as the Add BP form
    if (waiting) ImGui::BeginDisabled();
    ImGui::SetNextItemWidth(ui_dpi_px(60));
    ImGui::InputText("Port##iobp", iobp_port_, sizeof(iobp_port_),
                     ImGuiInputTextFlags_CharsHexadecimal);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ui_dpi_px(60));
    ImGui::InputText("Mask##iobp", iobp_mask_, sizeof(iobp_mask_),
                     ImGuiInputTextFlags_CharsHexadecimal);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ui_dpi_px(80));
    const char* const iobp_dirs[] = {"IN", "OUT", "Both"};
    ImGui::Combo("Dir##iobp", &iobp_dir_, iobp_dirs, 3);
    ImGui::SameLine();
    if (ImGui::Button("Add IOBP")) {
      unsigned long port, mask;
      if (parse_hex(iobp_port_, &port, 0xFFFF) &&
          parse_hex(iobp_mask_, &mask, 0xFFFF)) {
        IOBreakpointDir const dir =
            (iobp_dir_ == 0) ? IO_IN
            // nested conditional kept intentionally; no clang-tidy auto-fix.
            // NOLINTNEXTLINE(readability-avoid-nested-conditional-operator)
            : (iobp_dir_ == 1) ? IO_OUT
                               : IO_BOTH;
        std::string err;
        dbg::EditTicket ticket = 0;
        if (!t.add_io_breakpoint(static_cast<word>(port),
                                 static_cast<word>(mask), dir, err, ticket)) {
          imgui_toast_error(err);
        } else if (ticket == 0) {
          iobp_port_[0] = '\0';
        } else {
          iobp_add_ticket_ = ticket;
        }
      } else {
        imgui_toast_error("Bad I/O port or mask (0-FFFF)");
      }
    }
    if (waiting) ImGui::EndDisabled();
  }
  if (!control) ImGui::EndDisabled();

  if (!open) show_breakpoints_ = false;
  ImGui::End();
}

// -----------------------------------------------
// Debug Window 6: Symbol Table Viewer
// -----------------------------------------------

void DevToolsUI::render_symbols() {
  // clang-tidy FP — add_symbol(), del_symbol() and load_symbols() change it
  // NOLINTNEXTLINE(misc-const-correctness)
  dbg::IDebugTarget& t = *t_;
  // Cache the filtered symbol list — only rebuild when the filter changes,
  // the table changes (whoever changed it: the text IPC, another client of
  // a remote core) or it is marked dirty.
  std::string const current_filter(symtable_filter_);
  std::uint64_t const generation = t.symbol_generation();
  if (symtable_dirty_ || current_filter != symtable_filter_cached_ ||
      generation != symtable_generation_) {
    symtable_cached_ = t.symbols(current_filter);
    symtable_filter_cached_ = current_filter;
    symtable_generation_ = generation;
    symtable_dirty_ = false;
  }
  const auto& syms = symtable_cached_;

  char title[64];
  snprintf(title, sizeof(title), "Symbols (%d)###SymbolTable",
           static_cast<int>(syms.size()));

  apply_default_window_layout(5, 340, 400);

  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  bool open = true;
  if (!ImGui::Begin(title, &open)) {
    if (!open) show_symbols_ = false;
    ImGui::End();
    return;
  }

  // A remote core another client controls: Load and the edits are
  // disabled with the reason (Save writes what this window shows).
  const char* refused = nullptr;
  bool const control = t.can_control(refused);
  render_list_status(t.symbols_status());
  if (!control) ImGui::TextDisabled("%s", refused != nullptr ? refused : "");

  // Load / Save buttons
  if (!control) ImGui::BeginDisabled();
  auto const path_ok = [this] {
    if (sym_path_[0] == '\0')
      imgui_toast_error("Enter the symbol file's path first");
    else if (has_path_traversal(sym_path_))
      imgui_toast_error("The path may not contain ..");
    else
      return true;
    return false;
  };
  if (ImGui::Button("Load .sym") && path_ok()) {
    std::string result;
    bool const loaded = t.load_symbols(sym_path_, result);
    if (loaded && !result.empty())
      imgui_toast_success(result);
    else if (!result.empty())
      imgui_toast_error(result);
    symtable_dirty_ = true;
  }
  if (!control) ImGui::EndDisabled();
  ImGui::SameLine();
  if (ImGui::Button("Save .sym") && path_ok()) {
    if (t.save_symbols(sym_path_))
      imgui_toast_success("Saved the symbols to " + std::string(sym_path_));
    else if (t.has_local_state())  // a remote target notes why itself
      imgui_toast_error("Cannot write " + std::string(sym_path_));
  }
  ImGui::SameLine();
  ImGui::SetNextItemWidth(-1);
  ImGui::InputTextWithHint("##sympath", "Symbol file path...", sym_path_,
                           sizeof(sym_path_));

  // Add Symbol form. As the Add BP form: the fields stay, and take no
  // typing, until a remote core took it.
  if (form_add_taken(t, sym_add_ticket_)) {
    sym_addr_[0] = '\0';
    sym_name_[0] = '\0';
  }
  bool const waiting = sym_add_ticket_ != 0;
  if (!control) ImGui::BeginDisabled();
  if (waiting) ImGui::BeginDisabled();
  ImGui::SetNextItemWidth(ui_dpi_px(60));
  ImGui::InputText("Addr##addsym", sym_addr_, sizeof(sym_addr_),
                   ImGuiInputTextFlags_CharsHexadecimal);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(ui_dpi_px(150));
  ImGui::InputText("Name##addsym", sym_name_, sizeof(sym_name_));
  ImGui::SameLine();
  if (ImGui::Button("Add##addsym")) {
    unsigned long addr;
    if (parse_hex(sym_addr_, &addr, 0xFFFF) && sym_name_[0] != '\0') {
      dbg::EditTicket const ticket =
          t.add_symbol(static_cast<word>(addr), sym_name_);
      symtable_dirty_ = true;
      if (ticket == 0) {
        sym_addr_[0] = '\0';
        sym_name_[0] = '\0';
      } else {
        sym_add_ticket_ = ticket;
      }
    } else {
      imgui_toast_error("A symbol needs an address (0-FFFF) and a name");
    }
  }
  if (waiting) ImGui::EndDisabled();
  if (!control) ImGui::EndDisabled();

  ImGui::Separator();
  ImGui::SetNextItemWidth(-1);
  ImGui::InputTextWithHint("##symfilter", "Filter...", symtable_filter_,
                           sizeof(symtable_filter_));
  ImGui::Separator();

  if (ImGui::BeginTable("sym_table", 3,
                        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_Resizable |
                            ImGuiTableFlags_ScrollY)) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthFixed, 60);
    ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("##del", ImGuiTableColumnFlags_WidthFixed, 20);
    ImGui::TableHeadersRow();

    // Only the visible rows: a table of thousands draws a screenful.
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(syms.size()));
    while (clipper.Step()) {
      for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
        const auto& [addr, name] = syms[static_cast<std::size_t>(row)];
        ImGui::PushID(static_cast<int>(addr));
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        // Invisible full-row hit target; the address text is drawn after it
        // with SameLine(). The label must be non-null — Selectable hashes it
        // for the item ID and measures it — so use a "##" label that renders
        // nothing.
        if (ImGui::Selectable("##symrow", false,
                              ImGuiSelectableFlags_SpanAllColumns)) {
          // Navigate disassembly to this address
          navigate_disassembly(addr);
        }
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip("Click to view in Disassembly");
          ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
        ImGui::SameLine();
        ImGui::Text("%04X", addr);
        ImGui::TableSetColumnIndex(1);
        ImGui::TextUnformatted(name.c_str());
        ImGui::TableSetColumnIndex(2);
        if (!control) ImGui::BeginDisabled();
        if (ImGui::SmallButton("X")) {
          t.del_symbol(name);
          symtable_dirty_ = true;
        }
        if (!control) ImGui::EndDisabled();
        ImGui::PopID();
      }
    }

    ImGui::EndTable();
  }

  if (!open) show_symbols_ = false;
  ImGui::End();
}

// -----------------------------------------------
// Debug Window 7: Silicon Disc
// -----------------------------------------------

void DevToolsUI::render_silicon_disc() {
  apply_default_window_layout(6, 380, 280);

  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  bool open = true;
  if (!ImGui::Begin("Silicon Disc", &open)) {
    if (!open) show_silicon_disc_ = false;
    ImGui::End();
    return;
  }

  // Fitted on, or taken off, the running board (beads-t9vs)
  bool fitted = g_silicon_disc.enabled;
  if (ImGui::Checkbox("Enabled", &fitted)) {
    change_machine_alone([fitted] {
      subcycle_bridge_silicon_disc_fit(fitted);
      ga_memory_manager();
    });
    sd_usage_dirty_ = true;
  }
  ImGui::Separator();

  // Bank usage bars (% non-zero bytes per 64K bank) — cached to avoid 256K scan
  // every frame
  if (g_silicon_disc.data) {
    if (sd_usage_dirty_) {
      // What the CPC sees, read off the board (beads-mtfy)
      SiliconDisc seen;
      silicon_disc_init(seen);
      bool const read = change_machine_alone(
          [&seen] { subcycle_bridge_silicon_disc_copy_out(seen.data); });
      for (int bank = 0; read && bank < SILICON_DISC_BANKS; bank++) {
        const uint8_t* ptr = seen.bank_ptr(bank);
        int used = 0;
        for (size_t i = 0; i < SILICON_DISC_BANK_SIZE; i++) {
          if (ptr[i] != 0) used++;
        }
        sd_bank_usage_[bank] =
            static_cast<float>(used) / SILICON_DISC_BANK_SIZE;
      }
      silicon_disc_free(seen);
      sd_usage_dirty_ = false;  // once: Refresh Usage tries again
    }
    for (int bank = 0; bank < SILICON_DISC_BANKS; bank++) {
      char overlay[32];
      snprintf(overlay, sizeof(overlay), "Bank %d: %d%% used",
               bank + SILICON_DISC_FIRST_BANK,
               static_cast<int>(sd_bank_usage_[bank] * 100));
      ImGui::ProgressBar(sd_bank_usage_[bank], ImVec2(-1, 0), overlay);
    }
    if (ImGui::SmallButton("Refresh Usage")) sd_usage_dirty_ = true;
  } else {
    ImGui::TextDisabled("Not initialized (enable to allocate)");
  }

  ImGui::Separator();
  ImGui::SetNextItemWidth(-1);
  ImGui::InputTextWithHint("##sdpath", "File path for save/load...", sd_path_,
                           sizeof(sd_path_));

  // Save, Load and Clear act on the disc the CPC sees (beads-mtfy), copied
  // out of or into the board with the machine held still; the file is read
  // and written outside the lease.
  auto const can_use_file = [this] {
    if (g_silicon_disc.data == nullptr)
      imgui_toast_error("Enable the Silicon Disc first");
    else if (sd_path_[0] == '\0')
      imgui_toast_error("Enter the file's path first");
    else
      return true;
    return false;
  };
  if (ImGui::Button("Save") && can_use_file()) {
    SiliconDisc image;
    silicon_disc_init(image);
    if (change_machine_alone(
            [&image] { subcycle_bridge_silicon_disc_copy_out(image.data); })) {
      if (silicon_disc_save(image, sd_path_))
        imgui_toast_success("Saved the Silicon Disc to " +
                            std::string(sd_path_));
      else
        imgui_toast_error("Cannot write " + std::string(sd_path_));
    }
    silicon_disc_free(image);
  }
  ImGui::SameLine();
  if (ImGui::Button("Load") && can_use_file()) {
    SiliconDisc image;
    if (!silicon_disc_load(image, sd_path_))
      imgui_toast_error("Not a Silicon Disc image: " + std::string(sd_path_));
    else if (change_machine_alone([&image] {
               subcycle_bridge_silicon_disc_copy_in(image.data);
             }))
      imgui_toast_success("Loaded the Silicon Disc from " +
                          std::string(sd_path_));
    silicon_disc_free(image);
    sd_usage_dirty_ = true;
  }
  ImGui::SameLine();
  if (ImGui::Button("Clear") && g_silicon_disc.data) {
    change_machine_alone([] { subcycle_bridge_silicon_disc_copy_in(nullptr); });
    sd_usage_dirty_ = true;
  }

  if (!open) show_silicon_disc_ = false;
  ImGui::End();
}

// -----------------------------------------------
// Debug Window 8: ASIC Register Viewer
// -----------------------------------------------

void DevToolsUI::render_asic() {
  apply_default_window_layout(7, 520, 500);

  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  bool open = true;
  if (!ImGui::Begin("ASIC Registers", &open)) {
    if (!open) show_asic_ = false;
    ImGui::End();
    return;
  }

  // Window-open only: the frame runner copies the ASIC Device's state.
  asic_t const view = asic_view();

  ImGui::Text("Lock state: %s (pos %d)", view.locked ? "Locked" : "Unlocked",
              view.lockSeqPos);
  ImGui::Separator();

  // Sprites
  if (ImGui::CollapsingHeader("Sprites", ImGuiTreeNodeFlags_DefaultOpen)) {
    if (ImGui::BeginTable("asic_sprites", 5,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                              ImGuiTableFlags_SizingFixedFit)) {
      ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 20);
      ImGui::TableSetupColumn("X", ImGuiTableColumnFlags_WidthFixed, 50);
      ImGui::TableSetupColumn("Y", ImGuiTableColumnFlags_WidthFixed, 50);
      ImGui::TableSetupColumn("Mag", ImGuiTableColumnFlags_WidthFixed, 60);
      ImGui::TableSetupColumn("Visible", ImGuiTableColumnFlags_WidthFixed, 50);
      ImGui::TableHeadersRow();

      for (int i = 0; i < 16; i++) {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::Text("%d", i);
        ImGui::TableSetColumnIndex(1);
        ImGui::Text("%d", view.sprites_x[i]);
        ImGui::TableSetColumnIndex(2);
        ImGui::Text("%d", view.sprites_y[i]);
        ImGui::TableSetColumnIndex(3);
        ImGui::Text("%dx%d", view.sprites_mag_x[i], view.sprites_mag_y[i]);
        ImGui::TableSetColumnIndex(4);
        bool const visible =
            asic_sprite_drawn(view.sprites_mag_x[i], view.sprites_mag_y[i]);
        ImGui::Text("%s", visible ? "Yes" : "No");
      }
      ImGui::EndTable();
    }
  }

  // DMA Channels
  if (ImGui::CollapsingHeader("DMA Channels", ImGuiTreeNodeFlags_DefaultOpen)) {
    // loop index is used in the body; range-for would drop it (clang-tidy FP)
    // NOLINTNEXTLINE(modernize-loop-convert)
    for (int ch = 0; ch < NB_DMA_CHANNELS; ch++) {
      const auto& dma_ch = view.dma.ch[ch];
      ImGui::PushID(ch);
      ImGui::Text("Channel %d:", ch);
      ImGui::SameLine();
      ImGui::TextColored(dma_ch.enabled ? ImVec4(0.2f, 1.0f, 0.2f, 1.0f)
                                        : ImVec4(1.0f, 0.3f, 0.3f, 1.0f),
                         "%s", dma_ch.enabled ? "ENABLED" : "disabled");
      ImGui::Text(
          "  Addr: %04X  Loop: %04X  Prescaler: %d  Pause: %d  Loops: %d",
          dma_ch.source_address, dma_ch.loop_address, dma_ch.prescaler,
          dma_ch.pause_ticks, dma_ch.loops);
      ImGui::Text("  IRQ: %s  Tick cycles: %d", dma_ch.interrupt ? "yes" : "no",
                  dma_ch.tick_cycles);
      ImGui::PopID();
    }
  }

  // Palette
  if (ImGui::CollapsingHeader("Palette")) {
    float const sz = 20.0f;
    // A Plus has colours of its own, for the pens, the border and the sprites.
    GfxPlusPalette const colours = gfx_plus_palette_view();
    bool const plus = colours.plus;
    int const entries = plus ? 32 : 17;
    for (int i = 0; i < entries; i++) {
      uint16_t rgb = 0;
      ImVec4 col(0, 0, 0, 1.0f);
      char value[24] = "not set";
      if (colours.colour(i, rgb)) {
        col = ImVec4(static_cast<float>((rgb >> 8) & 0x0F) / 15.0f,
                     static_cast<float>((rgb >> 4) & 0x0F) / 15.0f,
                     static_cast<float>(rgb & 0x0F) / 15.0f, 1.0f);
        snprintf(value, sizeof(value), "RGB &%03X", rgb);
      } else if (i < 17) {
        int const hw_color = colours.ink[i];
        col = ImVec4(static_cast<float>(colours_rgb[hw_color][0]),
                     static_cast<float>(colours_rgb[hw_color][1]),
                     static_cast<float>(colours_rgb[hw_color][2]), 1.0f);
        snprintf(value, sizeof(value), "hardware colour %d", hw_color);
      }
      ImGui::PushID(i);
      ImGui::ColorButton("##ink", col, ImGuiColorEditFlags_NoTooltip,
                         ImVec2(sz, sz));
      if (ImGui::IsItemHovered()) {
        if (i < 16)
          ImGui::SetTooltip("Pen %d: %s", i, value);
        else if (i == 16)
          ImGui::SetTooltip("Border: %s", value);
        else
          ImGui::SetTooltip("Sprite colour %d: %s", i - 16, value);
      }
      ImGui::PopID();
      if (i != entries - 1 && (!plus || i != 15)) ImGui::SameLine();
    }
    if (plus)
      ImGui::Text("Pens 0-15, then the border and sprite colours 1-15");
    else
      ImGui::Text("Ink 0-15 + Border");
  }

  // Interrupts & scroll
  if (ImGui::CollapsingHeader("Interrupts & Scroll")) {
    ImGui::Text("Raster interrupt: %s",
                view.raster_interrupt ? "enabled" : "disabled");
    ImGui::Text("Interrupt vector: %02X", view.interrupt_vector);
    ImGui::Text("H-Scroll: %d  V-Scroll: %d", view.hscroll, view.vscroll);
    ImGui::Text("Extend border: %s", view.extend_border ? "yes" : "no");

    ImGui::Text("DMA IRQ flags:");
    for (int ch = 0; ch < NB_DMA_CHANNELS; ch++) {
      ImGui::SameLine();
      ImGui::Text("CH%d:%s", ch, view.dma.ch[ch].interrupt ? "IRQ" : "---");
    }
  }

  if (!open) show_asic_ = false;
  ImGui::End();
}

// -----------------------------------------------
// Debug Window 9: Disc Tools
// -----------------------------------------------

void DevToolsUI::render_disc_confirm(
    const std::function<void(DiscConfirm)>& act) {
  if (!ImGui::BeginPopupModal("Change the disc?", nullptr,
                              ImGuiWindowFlags_AlwaysAutoResize))
    return;
  std::string const path = (dt_drive_ == 0) ? CPC.driveA.file : CPC.driveB.file;
  std::string const name =
      path.empty() ? "the disc"
                   : std::filesystem::path(path).filename().string();
  char const letter = (dt_drive_ == 0) ? 'A' : 'B';
  bool const format = dt_confirm_ == DiscConfirm::Format;
  if (format)
    ImGui::Text("Format %s in drive %c? Everything on it will be lost.",
                name.c_str(), letter);
  else
    ImGui::Text("Delete %s from %s in drive %c?", dt_confirm_display_.c_str(),
                name.c_str(), letter);
  ImGui::Spacing();
  ImVec2 const size(ui_dpi_px(100), ui_dpi_px(0));
  bool close = ImGui::Button("Cancel", size);
  ImGui::SetItemDefaultFocus();
  ImGui::SameLine();
  if (ImGui::Button(format ? "Format it" : "Delete it", size)) {
    // Held from the check to the change: no other disc comes in between.
    CpcPauseLease lease;
    if (imgui_lease_ready(lease)) {
      DiscToolsMediaKey const now{
          dt_drive_,
          dsk_media_generation(static_cast<uint8_t>(dt_drive_ == 0 ? 0 : 1))};
      if (disc_tools_listing_stale(dt_confirm_media_, now))
        imgui_toast_error("Another disc is in the drive now: nothing was done");
      else
        act(dt_confirm_);
      lease.restore_run_state();
    }
    close = true;
  }
  if (close || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
    dt_confirm_ = DiscConfirm::None;
    ImGui::CloseCurrentPopup();
  }
  ImGui::EndPopup();
}

void DevToolsUI::render_disc_tools() {
  apply_default_window_layout(8, 520, 500);

  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  bool open = true;
  if (!ImGui::Begin("Disc Tools", &open)) {
    if (!open) show_disc_tools_ = false;
    ImGui::End();
    return;
  }

  // Drive selector
  const char* const drives[] = {"Drive A", "Drive B"};
  ImGui::SetNextItemWidth(ui_dpi_px(100));
  if (ImGui::Combo("Drive", &dt_drive_, drives, 2)) {
    dt_files_dirty_ = true;
  }
  const uint8_t dt_unit = static_cast<uint8_t>(dt_drive_ == 0 ? 0 : 1);
  // beads-lly6: refresh the host sector view from the live FDC medium before
  // any Disc Tools read so listings match what the CPC sees.
  // Returns false when the pull could not happen because the pause lease timed
  // out (the Z80 thread is stuck inside a frame). Callers that cache what the
  // pull produced must not mark that cache fresh in that case.
  auto sync_pull = [&]() -> bool {
    if (!subcycle_bridge_active()) return true;
    CpcPauseLease lease;
    if (!imgui_lease_ready(lease)) return false;
    subcycle_bridge_pull_drive_view(dt_unit);
    lease.restore_run_state();
    return true;
  };
  // Mutating helpers: pause, pull, run body, push. False, with the user told,
  // when the change was not made or not kept.
  auto with_disk_mutation = [&](const std::function<void(t_drive*)>& body) {
    CpcPauseLease lease;
    if (!imgui_lease_ready(lease)) return false;
    if (subcycle_bridge_active()) {
      subcycle_bridge_pull_drive_view(dt_unit);
    }
    t_drive* d = (dt_drive_ == 0) ? &driveA : &driveB;
    std::vector<uint8_t> snapshot;
    if (subcycle_bridge_active() && d->tracks > 0) {
      (void)dsk_to_bytes(d, snapshot);
    }
    body(d);
    bool const kept =
        !subcycle_bridge_active() || subcycle_bridge_push_drive_view(dt_unit);
    if (!kept) {
      subcycle_bridge_rollback_host_view(dt_unit, snapshot);
      imgui_toast_error("Could not update live FDC medium");
    }
    lease.restore_run_state();
    return kept;
  };
  t_drive* drv = (dt_drive_ == 0) ? &driveA : &driveB;

  ImGui::Separator();

  auto const format_drive = [this] {
    auto const formats = disk_format_names();
    if (dt_format_ < 0 || dt_format_ >= static_cast<int>(formats.size()))
      return;
    char const letter = (dt_drive_ == 0) ? 'A' : 'B';
    CpcPauseLease lease;
    if (!imgui_lease_ready(lease)) return;
    std::string const err = disk_format_drive(letter, formats[dt_format_]);
    lease.restore_run_state();
    dt_files_dirty_ = true;
    if (err.empty())
      imgui_toast_success(std::string("Formatted drive ") + letter + " as " +
                          formats[dt_format_]);
    else
      imgui_toast_error("Format failed: " + err);
  };
  bool ask_confirm = false;

  // Format section
  if (ImGui::CollapsingHeader("Format Disc")) {
    // Cache format names and combo string (they don't change at runtime)
    if (dt_format_combo_dirty_) {
      auto formats = disk_format_names();
      dt_format_combo_.clear();
      for (const auto& f : formats) {
        dt_format_combo_ += f;
        dt_format_combo_ += '\0';
      }
      dt_format_combo_ += '\0';
      dt_format_combo_dirty_ = false;
    }
    if (!dt_format_combo_.empty()) {
      ImGui::SetNextItemWidth(ui_dpi_px(120));
      ImGui::Combo("Format##dt", &dt_format_, dt_format_combo_.c_str());
      ImGui::SameLine();
      // Pulled first: the host view stays empty after a flux disc is loaded,
      // and a load made while the machine is paused is still queued.
      if (ImGui::Button("Format") && sync_pull()) {
        if (drv->tracks > 0 || drive_medium(dt_unit).present) {
          dt_confirm_ = DiscConfirm::Format;
          dt_confirm_media_ = {dt_drive_, dsk_media_generation(dt_unit)};
          ask_confirm = true;
        } else {
          format_drive();
        }
      }
    }
  }

  // File browser
  if (ImGui::CollapsingHeader("Files", ImGuiTreeNodeFlags_DefaultOpen)) {
    // Two atomic loads a frame: cheap enough to ask every time whether the
    // drive now holds a different medium than the listing was built from
    // (beads-p5t: a swapped or ejected disc used to keep its old listing).
    DiscToolsMediaKey const live_media{dt_drive_,
                                       dsk_media_generation(dt_unit)};
    if (disc_tools_listing_stale(dt_listed_media_, live_media)) {
      dt_files_dirty_ = true;
    }
    // A failed pull leaves the host view showing the outgoing medium: keep the
    // listing dirty rather than caching that and calling it current.
    if (dt_files_dirty_ && sync_pull()) {
      drv = (dt_drive_ == 0) ? &driveA : &driveB;
      dt_file_cache_ = disk_list_files(drv, dt_file_error_);
      dt_files_dirty_ = false;
      // Re-read the generation AFTER the pull: the pull applies a swap queued
      // while paused, which bumps it again. Keying on the pre-pull value left
      // the listing stale on the very next frame, so every swap rebuilt twice
      // and took two pause/resume cycles of a running machine.
      dt_listed_media_ =
          DiscToolsMediaKey{dt_drive_, dsk_media_generation(dt_unit)};
      ++dt_listing_rebuilds_;
    }
    if (ImGui::Button("Refresh##files")) dt_files_dirty_ = true;
    ImGui::SameLine();

    // Import button
    if (ImGui::Button("Import File...")) {
      dt_dialog_drive_ = dt_drive_;  // capture drive at dialog-open time
      static const SDL_DialogFileFilter filters[] = {{"All files", "*"}};
      SDL_ShowOpenFileDialog(
          [](void* ud, const char* const* filelist, int) {
            auto* self = static_cast<DevToolsUI*>(ud);
            imgui_dialog_closed(filelist, [self](const std::string& host_path) {
              const uint8_t unit =
                  static_cast<uint8_t>(self->dt_dialog_drive_ == 0 ? 0 : 1);

              // Read host file
              std::string content;
              if (!file_read_all(host_path, content)) {
                imgui_toast_error("Cannot read: " + host_path);
                return;
              }
              std::vector<uint8_t> const data(content.begin(), content.end());

              // Convert filename to CPC 8.3
              auto fname = std::filesystem::path(host_path).filename().string();
              // clang-tidy FP — variable is mutated
              // (out-param/compound-assign/loop/reference)
              // NOLINTNEXTLINE(misc-const-correctness)
              std::string const cpc_name = disk_to_cpc_filename(fname);
              if (cpc_name.empty()) {
                imgui_toast_error("Cannot convert filename: " + fname);
                return;
              }

              CpcPauseLease lease;
              if (!imgui_lease_ready(lease)) return;
              if (subcycle_bridge_active()) {
                subcycle_bridge_pull_drive_view(unit);
              }
              t_drive* d = (self->dt_dialog_drive_ == 0) ? &driveA : &driveB;
              std::vector<uint8_t> snapshot;
              if (subcycle_bridge_active() && d->tracks > 0) {
                (void)dsk_to_bytes(d, snapshot);
              }
              // clang-tidy FP — variable is mutated
              // (out-param/compound-assign/loop/reference)
              // NOLINTNEXTLINE(misc-const-correctness)
              std::string err = disk_write_file(d, cpc_name, data, false);
              if (err.empty() && subcycle_bridge_active() &&
                  !subcycle_bridge_push_drive_view(unit)) {
                subcycle_bridge_rollback_host_view(unit, snapshot);
                err = "could not update live FDC medium";
              }
              lease.restore_run_state();
              if (err.empty()) {
                imgui_toast_success("Imported: " + fname);
                self->dt_files_dirty_ = true;
              } else {
                imgui_toast_error("Import failed: " + err);
              }
            });
          },
          this, mainSDLWindow, filters, 1, nullptr, false);
    }

    if (!dt_file_error_.empty()) {
      ImGui::TextColored(ImVec4(1, 0.3f, 0.3f, 1), "%s",
                         dt_file_error_.c_str());
    }

    if (ImGui::BeginTable("dt_files", 5,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                              ImGuiTableFlags_ScrollY,
                          ImVec2(0, 200))) {
      ImGui::TableSetupScrollFreeze(0, 1);
      ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, 60);
      ImGui::TableSetupColumn("User", ImGuiTableColumnFlags_WidthFixed, 30);
      ImGui::TableSetupColumn("##export", ImGuiTableColumnFlags_WidthFixed, 42);
      ImGui::TableSetupColumn("##del", ImGuiTableColumnFlags_WidthFixed, 20);
      ImGui::TableHeadersRow();

      for (size_t i = 0; i < dt_file_cache_.size(); i++) {
        const auto& fe = dt_file_cache_[i];
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::TextUnformatted(fe.display_name.c_str());
        ImGui::TableSetColumnIndex(1);
        ImGui::Text("%u", fe.size_bytes);
        ImGui::TableSetColumnIndex(2);
        ImGui::Text("%d", fe.user);
        ImGui::TableSetColumnIndex(3);
        ImGui::PushID(static_cast<int>(i) + 3000);
        if (ImGui::SmallButton("Save")) {
          // Export: read file from disc, save to host
          dt_export_filename_ = fe.filename;
          dt_export_display_ = fe.display_name;
          dt_dialog_drive_ = dt_drive_;  // capture drive at dialog-open time
          // Show save dialog
          static const SDL_DialogFileFilter ef[] = {{"All files", "*"}};
          SDL_ShowSaveFileDialog(
              [](void* ud, const char* const* filelist, int) {
                auto* self = static_cast<DevToolsUI*>(ud);
                imgui_dialog_closed(filelist, [self](const std::string& path) {
                  const uint8_t unit =
                      static_cast<uint8_t>(self->dt_dialog_drive_ == 0 ? 0 : 1);
                  CpcPauseLease lease;
                  if (!imgui_lease_ready(lease)) return;
                  if (subcycle_bridge_active()) {
                    subcycle_bridge_pull_drive_view(unit);
                  }
                  // clang-tidy FP — variable is mutated
                  // (out-param/compound-assign/loop/reference)
                  // NOLINTNEXTLINE(misc-const-correctness)
                  t_drive* d =
                      (self->dt_dialog_drive_ == 0) ? &driveA : &driveB;
                  // clang-tidy FP — variable is mutated
                  // (out-param/compound-assign/loop/reference)
                  // NOLINTNEXTLINE(misc-const-correctness)
                  std::string err;
                  auto data = disk_read_file(d, self->dt_export_filename_, err);
                  lease.restore_run_state();
                  if (!err.empty()) {
                    imgui_toast_error("Export failed: " + err);
                    return;
                  }
                  std::ofstream f(path, std::ios::binary);
                  if (!f) {
                    imgui_toast_error("Cannot write: " + path);
                    return;
                  }
                  f.write(reinterpret_cast<const char*>(data.data()),
                          static_cast<std::streamsize>(data.size()));
                  f.close();
                  if (!f) {
                    imgui_toast_error("Could not write all of: " + path);
                    return;
                  }
                  imgui_toast_success("Exported: " + self->dt_export_display_);
                });
              },
              this, mainSDLWindow, ef, 1, fe.display_name.c_str());
        }
        ImGui::PopID();
        ImGui::TableSetColumnIndex(4);
        ImGui::PushID(static_cast<int>(i));
        if (ImGui::SmallButton("X")) {
          dt_confirm_ = DiscConfirm::Delete;
          dt_confirm_media_ = dt_listed_media_;
          dt_confirm_file_ = fe.filename;
          dt_confirm_display_ = fe.display_name;
          ask_confirm = true;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Delete this file");
        ImGui::PopID();
      }
      ImGui::EndTable();
    }
  }

  if (ask_confirm) ImGui::OpenPopup("Change the disc?");
  render_disc_confirm([&](DiscConfirm what) {
    if (what == DiscConfirm::Format) {
      format_drive();
      return;
    }
    std::string err;
    bool const kept = with_disk_mutation(
        [&](t_drive* d) { err = disk_delete_file(d, dt_confirm_file_); });
    dt_files_dirty_ = true;
    if (!err.empty())
      imgui_toast_error("Delete failed: " + err);
    else if (kept)
      imgui_toast_success("Deleted " + dt_confirm_display_);
  });

  // Sector browser
  if (ImGui::CollapsingHeader("Sector Browser")) {
    // Wide enough for the number beside the two step buttons.
    ImGui::SetNextItemWidth(ui_dpi_px(100));
    ImGui::InputInt("Track##sec", &dt_track_, 1, 1);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ui_dpi_px(100));
    ImGui::InputInt("Side##sec", &dt_side_, 1, 1);
    dt_track_ = std::max(dt_track_, 0);
    dt_side_ = std::max(dt_side_, 0);

    ImGui::SameLine();
    if (ImGui::Button("List Sectors")) {
      sync_pull();
      drv = (dt_drive_ == 0) ? &driveA : &driveB;
      dt_sector_cache_ =
          disk_sector_info(drv, static_cast<unsigned>(dt_track_),
                           static_cast<unsigned>(dt_side_), dt_sector_error_);
    }

    if (!dt_sector_error_.empty()) {
      ImGui::TextColored(ImVec4(1, 0.3f, 0.3f, 1), "%s",
                         dt_sector_error_.c_str());
    }

    if (!dt_sector_cache_.empty()) {
      if (ImGui::BeginTable("dt_sectors", 5,
                            ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("C", ImGuiTableColumnFlags_WidthFixed, 25);
        ImGui::TableSetupColumn("H", ImGuiTableColumnFlags_WidthFixed, 25);
        ImGui::TableSetupColumn("R", ImGuiTableColumnFlags_WidthFixed, 30);
        ImGui::TableSetupColumn("N", ImGuiTableColumnFlags_WidthFixed, 25);
        ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, 50);
        ImGui::TableHeadersRow();

        for (const auto& si : dt_sector_cache_) {
          ImGui::TableNextRow();
          ImGui::TableSetColumnIndex(0);
          ImGui::Text("%02X", si.C);
          ImGui::TableSetColumnIndex(1);
          ImGui::Text("%02X", si.H);
          ImGui::TableSetColumnIndex(2);
          ImGui::Text("%02X", si.R);
          ImGui::TableSetColumnIndex(3);
          ImGui::Text("%02X", si.N);
          ImGui::TableSetColumnIndex(4);
          ImGui::Text("%u", si.size);
        }
        ImGui::EndTable();
      }
    }

    // Read a specific sector
    ImGui::SetNextItemWidth(ui_dpi_px(40));
    ImGui::InputText("Sector ID##read", dt_sector_id_, sizeof(dt_sector_id_),
                     ImGuiInputTextFlags_CharsHexadecimal);
    ImGui::SameLine();
    if (ImGui::Button("Read Sector")) {
      unsigned long sid;
      if (parse_hex(dt_sector_id_, &sid, 0xFF)) {
        sync_pull();
        drv = (dt_drive_ == 0) ? &driveA : &driveB;
        dt_sector_data_ =
            disk_sector_read(drv, static_cast<unsigned>(dt_track_),
                             static_cast<unsigned>(dt_side_),
                             static_cast<uint8_t>(sid), dt_sector_read_error_);
      }
    }

    if (!dt_sector_read_error_.empty()) {
      ImGui::TextColored(ImVec4(1, 0.3f, 0.3f, 1), "%s",
                         dt_sector_read_error_.c_str());
    }

    // Hex dump of read sector
    if (!dt_sector_data_.empty()) {
      ImGui::Text("Sector data (%zu bytes):", dt_sector_data_.size());
      if (ImGui::BeginChild("##secdata", ImVec2(0, 150),
                            ImGuiChildFlags_Borders)) {
        for (size_t off = 0; off < dt_sector_data_.size(); off += 16) {
          ImGui::Text("%04X:", static_cast<unsigned>(off));
          ImGui::SameLine();
          for (size_t col = 0; col < 16 && off + col < dt_sector_data_.size();
               col++) {
            ImGui::SameLine();
            ImGui::Text("%02X", dt_sector_data_[off + col]);
          }
          // ASCII
          ImGui::SameLine();
          char ascii[17] = {};
          for (size_t col = 0; col < 16 && off + col < dt_sector_data_.size();
               col++) {
            uint8_t const b = dt_sector_data_[off + col];
            ascii[col] = (b >= 32 && b < 127) ? static_cast<char>(b) : '.';
          }
          ImGui::Text("|%s|", ascii);
        }
      }
      ImGui::EndChild();
    }
  }

  if (!open) show_disc_tools_ = false;
  ImGui::End();
}

// -----------------------------------------------
// Debug Window 10: Data Areas
// -----------------------------------------------

void DevToolsUI::render_data_areas() {
  apply_default_window_layout(9, 560, 350);

  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  bool open = true;
  if (!ImGui::Begin("Data Areas", &open)) {
    if (!open) show_data_areas_ = false;
    ImGui::End();
    return;
  }

  if (ImGui::Button("Clear All")) g_data_areas.clear_all();
  ImGui::SameLine();
  ImGui::TextDisabled("(?)");
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Marked regions appear as db/dw/text in Disasm Export");
  ImGui::SameLine();
  if (ImGui::SmallButton("Open Disasm Export")) show_disasm_export_ = true;
  ImGui::SameLine();
  {
    auto areas_tmp = g_data_areas.list();
    bool const has_areas = !areas_tmp.empty();
    if (!has_areas) ImGui::BeginDisabled();
    if (ImGui::SmallButton("Export Marked Range")) {
      // clang-tidy FP — variable is mutated.
      // NOLINTNEXTLINE(misc-const-correctness)
      uint16_t lo = 0xFFFF;
      // clang-tidy FP — variable is mutated.
      // NOLINTNEXTLINE(misc-const-correctness)
      uint16_t hi = 0x0000;
      for (const auto& a : areas_tmp) {
        lo = std::min(a.start, lo);
        hi = std::max(a.end, hi);
      }
      snprintf(dex_start_, sizeof(dex_start_), "%04X", lo);
      snprintf(dex_end_, sizeof(dex_end_), "%04X", hi);
      dex_prefill_pending_ = false;
      show_disasm_export_ = true;
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
      ImGui::SetTooltip(
          "Open Disasm Export pre-filled with the bounding range of all data "
          "areas");
    if (!has_areas) ImGui::EndDisabled();
  }
  ImGui::Separator();

  // Mark form
  ImGui::SetNextItemWidth(ui_dpi_px(60));
  ImGui::InputText("Start##da", da_start_, sizeof(da_start_),
                   ImGuiInputTextFlags_CharsHexadecimal);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(ui_dpi_px(60));
  ImGui::InputText("End##da", da_end_, sizeof(da_end_),
                   ImGuiInputTextFlags_CharsHexadecimal);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(ui_dpi_px(80));
  const char* const da_types[] = {"Bytes", "Words", "Text"};
  ImGui::Combo("Type##da", &da_type_, da_types, 3);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(ui_dpi_px(100));
  ImGui::InputText("Label##da", da_label_, sizeof(da_label_));
  ImGui::SameLine();
  if (ImGui::Button("Mark")) {
    unsigned long s, e;
    if (parse_hex(da_start_, &s, 0xFFFF) && parse_hex(da_end_, &e, 0xFFFF) &&
        s <= e) {
      DataType const dt =
          (da_type_ == 0) ? DataType::BYTES
          // nested conditional kept intentionally; no clang-tidy auto-fix.
          // NOLINTNEXTLINE(readability-avoid-nested-conditional-operator)
          : (da_type_ == 1) ? DataType::WORDS
                            : DataType::TEXT;
      g_data_areas.mark(static_cast<uint16_t>(s), static_cast<uint16_t>(e), dt,
                        da_label_[0] ? da_label_ : "");
      da_start_[0] = '\0';
      da_end_[0] = '\0';
      da_label_[0] = '\0';
    } else {
      imgui_toast_error("Bad range: start and end are 0-FFFF, start first");
    }
  }
  ImGui::Separator();

  // List data areas in a table
  auto areas = g_data_areas.list();
  if (ImGui::BeginTable("da_table", 5,
                        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_ScrollY)) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Start", ImGuiTableColumnFlags_WidthFixed, 50);
    ImGui::TableSetupColumn("End", ImGuiTableColumnFlags_WidthFixed, 50);
    ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 50);
    ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("##del", ImGuiTableColumnFlags_WidthFixed, 20);
    ImGui::TableHeadersRow();

    for (const auto& da : areas) {
      ImGui::PushID(static_cast<int>(da.start));
      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      {
        ImGui::PushStyleColor(ImGuiCol_Text, kLinkColor);
        char da_label_id[8];
        snprintf(da_label_id, sizeof(da_label_id), "%04X", da.start);
        if (ImGui::Selectable(da_label_id, false,
                              ImGuiSelectableFlags_DontClosePopups))
          navigate_to(da.start, NavTarget::DISASM);
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip("Click to show in Disassembly");
          ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
        ImGui::PopStyleColor();
      }
      ImGui::TableSetColumnIndex(1);
      ImGui::Text("%04X", da.end);
      ImGui::TableSetColumnIndex(2);
      const char* type_str = "Text";
      if (da.type == DataType::BYTES)
        type_str = "Bytes";
      else if (da.type == DataType::WORDS)
        type_str = "Words";
      ImGui::Text("%s", type_str);
      ImGui::TableSetColumnIndex(3);
      if (!da.label.empty()) ImGui::TextUnformatted(da.label.c_str());
      ImGui::TableSetColumnIndex(4);
      if (ImGui::SmallButton("X")) {
        g_data_areas.clear(da.start);
      }
      ImGui::PopID();
    }
    ImGui::EndTable();
  }

  ImGui::Spacing();
  ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.6f, 0.6f, 0.6f, 1.0f));
  ImGui::TextWrapped(
      "These markers affect Disasm Export output (db/dw/text directives) "
      "and appear with distinct highlighting in the Disassembly view.");
  ImGui::PopStyleColor();

  if (!open) show_data_areas_ = false;
  ImGui::End();
}

// -----------------------------------------------
// Debug Window 11: Disassembly Export
// -----------------------------------------------

void DevToolsUI::render_disasm_export() {
  // Pre-fill address range from current disassembly view on first open
  if (dex_prefill_pending_) {
    word const start =
        disasm_follow_pc_
            ? z80.PC.w.l
            // nested conditional kept intentionally; no clang-tidy auto-fix.
            // NOLINTNEXTLINE(readability-avoid-nested-conditional-operator)
            : (disasm_goto_value_ >= 0 ? static_cast<word>(disasm_goto_value_)
                                       : z80.PC.w.l);
    word const end = start + 0xFF;
    snprintf(dex_start_, sizeof(dex_start_), "%04X", start);
    snprintf(dex_end_, sizeof(dex_end_), "%04X", end);
    dex_prefill_pending_ = false;
  }

  apply_default_window_layout(10, 420, 450);

  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  bool open = true;
  if (!ImGui::Begin("Disassembly Export", &open)) {
    if (!open) show_disasm_export_ = false;
    ImGui::End();
    return;
  }

  ImGui::SetNextItemWidth(ui_dpi_px(60));
  ImGui::InputText("Start##dex", dex_start_, sizeof(dex_start_),
                   ImGuiInputTextFlags_CharsHexadecimal);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(ui_dpi_px(60));
  ImGui::InputText("End##dex", dex_end_, sizeof(dex_end_),
                   ImGuiInputTextFlags_CharsHexadecimal);
  ImGui::SameLine();
  // The labels come from the target's table (symbol_at()); when this window
  // comes on the wire, show t_->symbols_status() here too.
  ImGui::Checkbox("Symbols", &dex_symbols_);
  DisasmSymbolAt symbol_at;
  if (dex_symbols_)
    symbol_at = [this](word addr) { return t_->symbol_at(addr); };

  // Data areas summary within selected range
  {
    unsigned long s_addr, e_addr;
    if (parse_hex(dex_start_, &s_addr, 0xFFFF) &&
        parse_hex(dex_end_, &e_addr, 0xFFFF) && s_addr <= e_addr) {
      auto all_areas = g_data_areas.list();
      // clang-tidy FP — variable is mutated.
      // NOLINTNEXTLINE(misc-const-correctness)
      int byte_count = 0;
      // clang-tidy FP — variable is mutated.
      // NOLINTNEXTLINE(misc-const-correctness)
      int word_count = 0;
      // clang-tidy FP — variable is mutated.
      // NOLINTNEXTLINE(misc-const-correctness)
      int text_count = 0;
      for (const auto& a : all_areas) {
        if (a.end >= s_addr && a.start <= e_addr) {
          switch (a.type) {
            case DataType::BYTES:
              byte_count++;
              break;
            case DataType::WORDS:
              word_count++;
              break;
            case DataType::TEXT:
              text_count++;
              break;
          }
        }
      }
      int const total = byte_count + word_count + text_count;
      if (total > 0) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.5f, 0.8f, 1.0f, 1.0f));
        std::string summary = std::to_string(total) + " data area" +
                              (total > 1 ? "s" : "") + " in range (";
        bool first = true;
        if (byte_count > 0) {
          summary += std::to_string(byte_count) + " bytes";
          first = false;
        }
        if (word_count > 0) {
          if (!first) summary += ", ";
          summary += std::to_string(word_count) + " words";
          first = false;
        }
        if (text_count > 0) {
          if (!first) summary += ", ";
          summary += std::to_string(text_count) + " text";
        }
        summary += ")";
        ImGui::TextUnformatted(summary.c_str());
        ImGui::PopStyleColor();
      }
    }
  }

  ImGui::SetNextItemWidth(-1);
  ImGui::InputTextWithHint("##dexpath", "Output path (e.g. /tmp/out.asm)...",
                           dex_path_, sizeof(dex_path_));

  if (ImGui::Button("Export")) {
    unsigned long start_addr, end_addr;
    if (parse_hex(dex_start_, &start_addr, 0xFFFF) &&
        parse_hex(dex_end_, &end_addr, 0xFFFF) && start_addr <= end_addr) {
      std::string const result = disasm_export_source(
          static_cast<word>(start_addr), static_cast<word>(end_addr), symbol_at,
          /*with_bytes=*/false);
      if (dex_path_[0] != '\0') {
        if (has_path_traversal(dex_path_)) {
          dex_status_ = "Error: path traversal not allowed";
        } else {
          std::ofstream f(dex_path_);
          if (f) {
            f << result;
            f.close();
            dex_status_ = "Exported " + std::to_string(result.size()) +
                          " bytes to " + dex_path_;
          } else {
            dex_status_ = "Error: cannot write to " + std::string(dex_path_);
          }
        }
      } else {
        dex_status_ = "Error: no output path specified";
      }
    } else {
      dex_status_ = "Error: invalid address range";
    }
  }

  if (!dex_status_.empty()) {
    ImGui::TextWrapped("%s", dex_status_.c_str());
  }

  ImGui::Separator();

  // Quick "Mark as data" form
  if (ImGui::TreeNode("Mark as data")) {
    ImGui::SetNextItemWidth(ui_dpi_px(60));
    ImGui::InputText("Start##dexmark", dex_mark_start_, sizeof(dex_mark_start_),
                     ImGuiInputTextFlags_CharsHexadecimal);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ui_dpi_px(60));
    ImGui::InputText("End##dexmark", dex_mark_end_, sizeof(dex_mark_end_),
                     ImGuiInputTextFlags_CharsHexadecimal);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ui_dpi_px(80));
    const char* const mark_types[] = {"Bytes", "Words", "Text"};
    ImGui::Combo("##dexmarktype", &dex_mark_type_, mark_types, 3);
    ImGui::SameLine();
    if (ImGui::Button("Mark##dex")) {
      unsigned long ms, me;
      if (parse_hex(dex_mark_start_, &ms, 0xFFFF) &&
          parse_hex(dex_mark_end_, &me, 0xFFFF) && ms <= me) {
        DataType const dt =
            (dex_mark_type_ == 0) ? DataType::BYTES
            // nested conditional kept intentionally; no clang-tidy auto-fix.
            // NOLINTNEXTLINE(readability-avoid-nested-conditional-operator)
            : (dex_mark_type_ == 1) ? DataType::WORDS
                                    : DataType::TEXT;
        g_data_areas.mark(static_cast<uint16_t>(ms), static_cast<uint16_t>(me),
                          dt);
        dex_preview_.stale = true;
        dex_mark_start_[0] = '\0';
        dex_mark_end_[0] = '\0';
      } else {
        imgui_toast_error("Bad range: start and end are 0-FFFF, start first");
      }
    }
    ImGui::TreePop();
  }

  // Inline preview
  {
    unsigned long s_addr, e_addr;
    if (parse_hex(dex_start_, &s_addr, 0xFFFF) &&
        parse_hex(dex_end_, &e_addr, 0xFFFF) && s_addr <= e_addr) {
      ImGui::Separator();
      ImGui::Text("Preview:");
      ImGui::BeginChild("##dex_preview", ImVec2(0, 0), ImGuiChildFlags_Borders);
      constexpr std::size_t kMaxPreviewLines = 200;
      // Memory, symbols and data areas can change at any time without saying
      // so, so the lines are made again a few times a second, and at once when
      // the form changes.
      constexpr double kPreviewSeconds = 0.25;
      DexPreview& pv = dex_preview_;
      double const now = ImGui::GetTime();
      if (pv.stale || pv.start != s_addr || pv.end != e_addr ||
          pv.symbols != dex_symbols_ || now - pv.made_at >= kPreviewSeconds) {
        pv.lines = disasm_export_lines(static_cast<word>(s_addr),
                                       static_cast<word>(e_addr), symbol_at,
                                       kMaxPreviewLines);
        pv.start = s_addr;
        pv.end = e_addr;
        pv.symbols = dex_symbols_;
        pv.made_at = now;
        pv.stale = false;
      }
      for (auto const& line : pv.lines) {
        if (!line.label.empty())
          ImGui::Text("%04X  %s:", line.address, line.label.c_str());
        if (line.data)
          ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.6f, 0.9f, 0.6f, 1.0f));
        ImGui::Text("%04X    %s", line.address, line.text.c_str());
        if (line.data) ImGui::PopStyleColor();
      }
      if (pv.lines.size() >= kMaxPreviewLines) {
        ImGui::TextDisabled("... (truncated at %zu lines)", kMaxPreviewLines);
      }
      ImGui::EndChild();
    }
  }

  if (!open) show_disasm_export_ = false;
  ImGui::End();
}

// -----------------------------------------------
// Debug Window 12: Session Recording
// -----------------------------------------------

void DevToolsUI::render_session_recording() {
  apply_default_window_layout(11, 400, 200);

  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  bool open = true;
  if (!ImGui::Begin("Session Recording", &open)) {
    if (!open) show_session_recording_ = false;
    ImGui::End();
    return;
  }

  // Help icon
  ImGui::TextDisabled("(?)");
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Records keyboard input for replay.");
  ImGui::Separator();

  SessionState const state = g_session.state();

  // State indicator
  if (state == SessionState::IDLE) {
    ImGui::Text("Status: Idle");
  } else if (state == SessionState::RECORDING) {
    ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f),
                       "Status: Recording (%u frames, %u events)",
                       g_session.frame_count(), g_session.event_count());
  } else if (state == SessionState::PLAYING) {
    ImGui::TextColored(ImVec4(0.3f, 1.0f, 0.3f, 1.0f),
                       "Status: Playing (%u / %u frames)",
                       g_session.frame_count(), g_session.total_frames());
    float const progress = g_session.total_frames() > 0
                               ? static_cast<float>(g_session.frame_count()) /
                                     g_session.total_frames()
                               : 0.0f;
    ImGui::ProgressBar(progress, ImVec2(-1, 0));
  }

  ImGui::Separator();
  ImGui::SetNextItemWidth(-1);
  ImGui::InputTextWithHint("##srpath", "Recording file path (.ksr)...",
                           sr_path_, sizeof(sr_path_));

  // Buttons
  if (state == SessionState::IDLE) {
    if (ImGui::Button("Record")) {
      if (sr_path_[0] != '\0') {
        switch (session_start_recording(sr_path_)) {
          case SessionStart::Ok:
            sr_status_ = "Recording started";
            break;
          case SessionStart::NotIdle:
            sr_status_ = "Error: the machine did not stop; not recording";
            break;
          case SessionStart::SnapshotFailed:
            sr_status_ = "Error: failed to save snapshot";
            break;
          case SessionStart::SessionFailed:
            sr_status_ = "Error: failed to start recording";
            break;
        }
      } else {
        sr_status_ = "Error: no path specified";
      }
    }
    ImGui::SameLine();
    if (ImGui::Button("Play")) {
      if (sr_path_[0] != '\0') {
        switch (session_start_playback(sr_path_)) {
          case SessionStart::Ok:
            sr_status_ = "Playback started";
            break;
          case SessionStart::NotIdle:
            sr_status_ = "Error: the machine did not stop; not playing";
            break;
          case SessionStart::SnapshotFailed:
            sr_status_ = "Error: failed to load the recording's snapshot";
            break;
          case SessionStart::SessionFailed:
            sr_status_ = "Error: failed to start playback";
            break;
        }
      } else {
        sr_status_ = "Error: no path specified";
      }
    }
  } else {
    if (ImGui::Button("Stop")) {
      if (!session_stop()) {
        sr_status_ = "Error: the machine did not stop; try again";
      } else if (state == SessionState::RECORDING &&
                 !g_session.error().empty()) {
        sr_status_ = "Error: the recording is incomplete: " + g_session.error();
      } else if (state == SessionState::RECORDING) {
        sr_status_ = "Recording stopped";
      } else {
        sr_status_ = "Playback stopped";
      }
    }
  }

  if (!sr_status_.empty()) {
    ImGui::TextWrapped("%s", sr_status_.c_str());
  }

  if (!g_session.path().empty()) {
    ImGui::TextDisabled("File: %s", g_session.path().c_str());
  }

  if (!open) show_session_recording_ = false;
  ImGui::End();
}

// -----------------------------------------------
// Debug Window 13: Graphics Finder
// -----------------------------------------------

void DevToolsUI::render_gfx_finder() {
  apply_default_window_layout(12, 500, 500);

  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  bool open = true;
  if (!ImGui::Begin("Graphics Finder", &open)) {
    if (!open) show_gfx_finder_ = false;
    ImGui::End();
    return;
  }

  // Help icon
  ImGui::TextDisabled("(?)");
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Click on the canvas to paint pixels.");
  ImGui::SameLine();

  // Parameters
  ImGui::SetNextItemWidth(ui_dpi_px(60));
  ImGui::InputText("Addr##gfx", gfx_addr_, sizeof(gfx_addr_),
                   ImGuiInputTextFlags_CharsHexadecimal);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(ui_dpi_px(100));
  ImGui::InputInt("W (bytes)##gfx", &gfx_width_);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(ui_dpi_px(100));
  ImGui::InputInt("H##gfx", &gfx_height_);

  gfx_width_ = std::max(gfx_width_, 1);
  gfx_width_ = std::min(gfx_width_, 80);
  gfx_height_ = std::max(gfx_height_, 1);
  gfx_height_ = std::min(gfx_height_, 256);

  ImGui::SetNextItemWidth(ui_dpi_px(80));
  const char* const modes[] = {"Mode 0", "Mode 1", "Mode 2"};
  ImGui::Combo("Mode##gfx", &gfx_mode_, modes, 3);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(ui_dpi_px(80));
  ImGui::SliderInt("Zoom##gfx", &gfx_zoom_, 1, 16);
  ImGui::SameLine();
  ImGui::Checkbox("CPU view##gfx", &gfx_cpu_view_);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip(
        "ON: what the Z80 would read right now, ROMs included.\n"
        "OFF (default): the RAM, where the screen and sprites are and where\n"
        "painting goes.");

  // Decode the graphics
  unsigned long base_addr = 0;
  parse_hex(gfx_addr_, &base_addr, 0xFFFF);

  // Read CPC memory into a buffer starting from base_addr
  size_t const mem_size = static_cast<size_t>(gfx_width_) * gfx_height_;
  std::vector<uint8_t> mem_buf(mem_size);
  for (size_t i = 0; i < mem_size; i++) {
    mem_buf[i] = t_->read(gfx_cpu_view_ ? dbg::View::kCpu : dbg::View::kCpuRam,
                          static_cast<word>((base_addr + i) & 0xFFFF));
  }

  // Use address=0 since mem_buf is already relative to base_addr
  GfxViewParams params;
  params.address = 0;
  params.width = gfx_width_;
  params.height = gfx_height_;
  params.mode = gfx_mode_;

  // Get current palette
  uint32_t palette[27];
  gfx_get_palette_rgba(gfx_plus_palette_view(), palette, 27);

  // Decode
  gfx_pixels_.clear();
  gfx_pixel_width_ =
      gfx_decode(mem_buf.data(), mem_buf.size(), params, palette, gfx_pixels_);

  ImGui::Separator();

  // Palette selector for paint mode
  ImGui::Text("Paint color:");
  ImGui::SameLine();
  for (int i = 0; i < 16; i++) {
    uint32_t const rgba = palette[i];
    float const r = ((rgba >> 0) & 0xFF) / 255.0f;
    float const g = ((rgba >> 8) & 0xFF) / 255.0f;
    float const b = ((rgba >> 16) & 0xFF) / 255.0f;
    ImVec4 const col(r, g, b, 1.0f);
    ImGui::PushID(i);
    if (ImGui::ColorButton("##pal", col, ImGuiColorEditFlags_NoTooltip,
                           ImVec2(16, 16))) {
      gfx_paint_color_ = i;
    }
    ImGui::PopID();
    if (i < 15) ImGui::SameLine();
  }

  ImGui::Separator();

  // Render using DrawList rectangles
  if (gfx_pixel_width_ > 0 && !gfx_pixels_.empty()) {
    int const pixel_h = gfx_height_;
    int const pixel_w = gfx_pixel_width_;
    float const zoom = static_cast<float>(gfx_zoom_);

    ImVec2 const canvas_size(pixel_w * zoom, pixel_h * zoom);
    ImVec2 const canvas_pos = ImGui::GetCursorScreenPos();

    // Invisible button for interaction
    ImGui::InvisibleButton("##gfxcanvas", canvas_size);
    bool const hovered = ImGui::IsItemHovered();

    // Handle paint on click — only write back the single modified byte
    if (hovered && ImGui::IsMouseDown(0)) {
      ImVec2 const mouse = ImGui::GetMousePos();
      int const mx = static_cast<int>((mouse.x - canvas_pos.x) / zoom);
      int const my = static_cast<int>((mouse.y - canvas_pos.y) / zoom);
      if (mx >= 0 && mx < pixel_w && my >= 0 && my < pixel_h) {
        // nested conditional kept intentionally; no clang-tidy auto-fix.
        // NOLINTNEXTLINE(readability-avoid-nested-conditional-operator)
        int const ppb = (gfx_mode_ == 0) ? 2 : (gfx_mode_ == 1) ? 4 : 8;
        int const byte_col = mx / ppb;
        size_t const byte_offset =
            (static_cast<size_t>(my) * gfx_width_) + byte_col;
        uint8_t const was =
            byte_offset < mem_buf.size() ? mem_buf[byte_offset] : 0;
        word const at = static_cast<word>((base_addr + byte_offset) & 0xFFFF);
        // Only a byte that changed is written: the button held still paints
        // the same pixel every frame, and each write takes the machine.
        if (gfx_cpu_view_ && t_->slot_in_rom(at >> 14)) {
          ImGui::SetTooltip(
              "This is ROM. Turn CPU view off to paint the RAM under it.");
        } else if (gfx_paint(mem_buf.data(), mem_buf.size(), params, mx, my,
                             static_cast<uint8_t>(gfx_paint_color_)) &&
                   mem_buf[byte_offset] != was) {
          byte const painted = mem_buf[byte_offset];
          change_machine_alone([at, painted] { z80_write_mem(at, painted); });
        }
      }
    }

    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    // Only the pixels in view, and one rectangle for a run of one colour: a
    // large picture has more pixels than a frame can draw one by one.
    ImVec2 const clip_min = draw_list->GetClipRectMin();
    ImVec2 const clip_max = draw_list->GetClipRectMax();
    auto const inside = [zoom](float edge, float origin, int count) {
      return std::clamp((edge - origin) / zoom, 0.0f,
                        static_cast<float>(count));
    };
    int const x_begin =
        static_cast<int>(inside(clip_min.x, canvas_pos.x, pixel_w));
    int const x_end =
        static_cast<int>(std::ceil(inside(clip_max.x, canvas_pos.x, pixel_w)));
    int const y_begin =
        static_cast<int>(inside(clip_min.y, canvas_pos.y, pixel_h));
    int const y_end =
        static_cast<int>(std::ceil(inside(clip_max.y, canvas_pos.y, pixel_h)));
    for (int y = y_begin; y < y_end; y++) {
      const uint32_t* const row = &gfx_pixels_[y * pixel_w];
      for (int x = x_begin; x < x_end;) {
        int const run_begin = x;
        uint32_t const rgba = row[x];
        while (x < x_end && row[x] == rgba) x++;
        ImU32 const col = IM_COL32((rgba >> 0) & 0xFF, (rgba >> 8) & 0xFF,
                                   (rgba >> 16) & 0xFF, 255);
        draw_list->AddRectFilled(
            ImVec2(canvas_pos.x + (run_begin * zoom),
                   canvas_pos.y + (y * zoom)),
            ImVec2(canvas_pos.x + (x * zoom), canvas_pos.y + ((y + 1) * zoom)),
            col);
      }
    }

    // Show mouse coordinates
    if (hovered) {
      ImVec2 const mouse = ImGui::GetMousePos();
      int const mx = static_cast<int>((mouse.x - canvas_pos.x) / zoom);
      int const my = static_cast<int>((mouse.y - canvas_pos.y) / zoom);
      ImGui::Text("Pixel: (%d, %d)", mx, my);
    }
  } else {
    ImGui::TextDisabled("No graphics to display");
  }

  // Export
  ImGui::Separator();
  ImGui::SetNextItemWidth(-80);
  ImGui::InputTextWithHint("##gfxexport", "Export path (.bmp)...",
                           gfx_export_path_, sizeof(gfx_export_path_));
  ImGui::SameLine();
  if (ImGui::Button("Export BMP") && gfx_pixel_width_ > 0 &&
      !gfx_pixels_.empty()) {
    if (gfx_export_path_[0] != '\0') {
      if (gfx_export_bmp(gfx_export_path_, gfx_pixels_.data(), gfx_pixel_width_,
                         gfx_height_))
        imgui_toast_success("Exported " + std::string(gfx_export_path_));
      else
        imgui_toast_error("Cannot write " + std::string(gfx_export_path_));
    } else {
      imgui_toast_error("Enter the export path first");
    }
  }

  if (!open) show_gfx_finder_ = false;
  ImGui::End();
}

// -----------------------------------------------
// Debug Window 14: Video State
// -----------------------------------------------

void DevToolsUI::render_video_state() {
  apply_default_window_layout(13, 340, 420);

  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  bool open = true;
  if (!ImGui::Begin("Video State", &open)) {
    if (!open) show_video_state_ = false;
    ImGui::End();
    return;
  }

  ChipView const chips = chip_view();
  ImGui::TextDisabled("Live  |  Read-only");
  ImGui::Spacing();
  ImGui::Text("CRTC Registers");
  ImGui::Separator();
  const char* const crtc_names[] = {
      "R0: H Total",       "R1: H Displayed",   "R2: H Sync Pos",
      "R3: Sync Widths",   "R4: V Total",       "R5: V Total Adj",
      "R6: V Displayed",   "R7: V Sync Pos",    "R8: Interlace",
      "R9: Max Raster",    "R10: Cursor Start", "R11: Cursor End",
      "R12: Start Addr H", "R13: Start Addr L", "R14: Cursor H",
      "R15: Cursor L",     "R16: LPEN H",       "R17: LPEN L"};

  // loop index is used in the body; range-for would drop it (clang-tidy FP)
  // NOLINTNEXTLINE(modernize-loop-convert)
  for (int i = 0; i < 18; i++) {
    // clang-tidy FP — variable is mutated
    // (out-param/compound-assign/loop/reference)
    // NOLINTNEXTLINE(misc-const-correctness)
    unsigned char val = chips.crtc_registers[i];
    ImGui::SetNextItemWidth(ui_dpi_px(50));
    ImGui::InputScalar(crtc_names[i], ImGuiDataType_U8, &val, nullptr, nullptr,
                       "%02X", ImGuiInputTextFlags_ReadOnly);
  }

  ImGui::Spacing();
  ImGui::Text("Gate Array");
  ImGui::Separator();
  ImGui::Text("Screen Mode: %d", chips.screen_mode);
  ImGui::Text("ROM Config: %02X", chips.rom_config);
  ImGui::Text("RAM Config: %02X", chips.ram_config);
  ImGui::Text("Pen: %d", chips.pen);

  if (!open) show_video_state_ = false;
  ImGui::End();
}

// -----------------------------------------------
// Debug Window 15: Audio State
// -----------------------------------------------

namespace {
using Trace = subcycle::PsgTrace;
constexpr ImU32 kTraceColors[] = {IM_COL32(105, 227, 194, 255),
                                  IM_COL32(255, 191, 102, 255),
                                  IM_COL32(131, 182, 255, 255)};
constexpr ImU32 kGrid = IM_COL32(45, 54, 65, 255);

struct ScopeGrid {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 p = ImGui::GetCursorScreenPos();
  float w = std::max(40.f, ImGui::GetContentRegionAvail().x);
  float h;

  explicit ScopeGrid(float height) : h(height) {
    dl->AddRectFilled(p, {p.x + w, p.y + h}, IM_COL32(15, 20, 26, 255));
    for (int i = 1; i < 10; ++i) {
      float const x = p.x + (w * i / 10);
      dl->AddLine({x, p.y}, {x, p.y + h}, kGrid);
    }
    dl->AddLine({p.x, p.y + (h / 2)}, {p.x + w, p.y + (h / 2)}, kGrid);
    ImGui::Dummy({w, h});
  }
  float y(float v) const { return p.y + h - 4 - ((h - 8) * v); }
};

void draw_wave(const Trace& trace, unsigned ch, unsigned width, bool automatic,
               bool steps) {
  const auto color = kTraceColors[ch];
  const auto first = trace.start(ch, width);
  const unsigned n =
      static_cast<unsigned>(std::min<uint64_t>(width, trace.ticks));
  auto amplitude = [steps](uint8_t v) {
    return steps ? (v / 2) / 15.f
                 : subcycle::kPsgDac[v] /
                       static_cast<float>(subcycle::kPsgFullScale);
  };
  float peak = 0;
  if (automatic) {
    for (unsigned i = 0; i < n; ++i)
      peak = std::max(peak, amplitude(trace.level(first + i, ch)));
  }
  const float gain = peak > 0 ? 1.f / peak : 1.f;
  ImGui::BeginGroup();
  ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(color), "%c", 'A' + ch);
  ImGui::TextDisabled("%.1fx", gain);
  ImGui::EndGroup();
  ImGui::SameLine(ui_dpi_px(56));
  ScopeGrid grid(ui_dpi_px(54));
  // Retain both extrema of each pixel column. Skipping straight to the
  // next display sample can turn a narrow pulse into an empty line.
  const unsigned columns = std::min(static_cast<unsigned>(grid.w), 1024u);
  float prev = grid.y(0);
  unsigned i = 0;
  for (unsigned col = 0; col < columns && i < n; ++col) {
    const auto end = std::min(n, (col + 1) * width / columns);
    uint8_t lo = 31, hi = 0;
    while (i < end) {
      const auto v = trace.level(first + i++, ch);
      hi = std::max(hi, v);
      lo = std::min(lo, v);
    }
    const float top = grid.y(amplitude(hi) * gain);
    const float bottom = grid.y(amplitude(lo) * gain);
    const float x = grid.p.x + (grid.w * col / columns);
    const float right = grid.p.x + (grid.w * (col + 1) / columns);
    if (col == 0) prev = bottom;
    const float last = grid.y(amplitude(trace.level(first + i - 1, ch)) * gain);
    grid.dl->AddLine({x, std::min(top, prev)}, {x, std::max(bottom, prev)},
                     color);
    grid.dl->AddLine({x, last}, {right, last}, color);
    prev = last;
  }
}

void draw_levels(const Trace& trace, unsigned ch) {
  ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kTraceColors[ch]), "%c",
                     'A' + ch);
  ImGui::SameLine(ui_dpi_px(56));
  ScopeGrid grid(ui_dpi_px(30));
  const auto band = [&](unsigned i) {
    return trace.history[(trace.frames + i) % Trace::kFrames][ch];
  };
  const float dx = grid.w / Trace::kFrames;
  for (unsigned i = 0; i < Trace::kFrames; ++i) {
    const auto b = band(i);
    if (!b.high) continue;
    const float x = grid.p.x + (i * dx);
    grid.dl->AddRectFilled({x, grid.y(b.high / 15.f) - 1},
                           {x + std::max(dx, 1.f), grid.y(b.low / 15.f) + 1},
                           kTraceColors[ch]);
  }
  if (ImGui::IsItemHovered()) {
    const auto i = std::min(
        static_cast<unsigned>((ImGui::GetMousePos().x - grid.p.x) / dx),
        Trace::kFrames - 1);
    const auto b = band(i);
    const float v = subcycle::kPsgDac[2 * b.high] /
                    static_cast<float>(subcycle::kPsgFullScale);
    if (v > 0)
      ImGui::SetTooltip("AY %d..%d  |  peak %.1f dB  (%.1f%%)", b.low, b.high,
                        20 * std::log10(v), v * 100);
    else
      ImGui::SetTooltip("Silent");
  }
}

void draw_envelope(const PsgRegs& ps) {
  const unsigned shape = ps.reg[13] & 15;
  const unsigned period = ps.reg[11] + (256u * ps.reg[12]);
  const float ramp_ms = std::max(1u, period) * 0.256f;
  ImGui::Text("Shape %X    %.3f ms / ramp    Step %u", shape, ramp_ms,
              ps.env_level / 2u);
  ScopeGrid grid(ui_dpi_px(54));
  const auto gold = IM_COL32(255, 199, 97, 255);
  const float dx = grid.w / 64.f;
  float prev = 0;
  for (unsigned i = 0; i < 64; ++i) {
    const float level = subcycle::envelope_step(shape, i) / 15.f;
    float const x = grid.p.x + (dx * i);
    float const y = grid.y(level);
    if (i) grid.dl->AddLine({x, prev}, {x, y}, gold);
    grid.dl->AddLine({x, y}, {x + dx, y}, gold, 1.5f);
    prev = y;
  }
  const bool first_up = (shape & 4) != 0;
  const unsigned phase =
      ps.env_direction == 0
          ? 63
          : (ps.env_attack != first_up ? 16 : 0) + (ps.env_step / 2);
  const float x = grid.p.x + ((phase + .5f) * dx);
  grid.dl->AddLine({x, grid.p.y}, {x, grid.p.y + grid.h}, IM_COL32_WHITE);
  grid.dl->AddCircleFilled({x, grid.y((ps.env_level / 2) / 15.f)}, 3.f,
                           IM_COL32_WHITE);
}
}  // namespace

void DevToolsUI::render_audio_state() {
  apply_default_window_layout(14, 584, 654);

  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  bool open = true;
  if (!ImGui::Begin("Audio State", &open)) {
    if (!open) show_audio_state_ = false;
    ImGui::End();
    return;
  }

  const bool local = t_->has_local_state();
  const auto remote = local ? nullptr : t_->audio_scope();
  if (!local && !remote) {
    ImGui::TextDisabled("%s", t_->scopes_unsupported()
                                  ? "This core does not support scopes."
                                  : "Waiting for scope data from the core.");
    if (!open) show_audio_state_ = false;
    ImGui::End();
    return;
  }
  const auto capture = local ? audio_scope_view() : *remote;
  const auto& trace = capture.trace;
  const auto& ps = capture.psg;
  ChipView chips{};
  if (!trace.ticks && local)
    chips = chip_view();
  else
    std::copy_n(ps.reg, 16, chips.psg.Index);
  ImGui::Text("PSG (AY-3-8912) Registers");
  ImGui::Separator();

  if (ImGui::BeginTable("##psg_state", 4,
                        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
    ImGui::TableSetupColumn("Channel");
    ImGui::TableSetupColumn("Tone period");
    ImGui::TableSetupColumn("Volume");
    ImGui::TableSetupColumn("Tone/Noise");
    ImGui::TableHeadersRow();

    auto row = [](const char* ch, unsigned short tone, unsigned char amp,
                  bool tone_on, bool noise_on) {
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::Text("%s", ch);
      ImGui::TableNextColumn();
      ImGui::Text("%d", tone & 0xFFF);
      ImGui::TableNextColumn();
      if (amp & 16)
        ImGui::TextUnformatted("Envelope");
      else
        ImGui::Text("%d", amp & 15);
      ImGui::TableNextColumn();
      ImGui::Text("%s/%s", tone_on ? "ON" : "off", noise_on ? "ON" : "off");
    };

    byte const mixer = chips.psg.Mixer;
    row("A", chips.psg.TonA, chips.psg.AmplitudeA, !(mixer & 1), !(mixer & 8));
    row("B", chips.psg.TonB, chips.psg.AmplitudeB, !(mixer & 2), !(mixer & 16));
    row("C", chips.psg.TonC, chips.psg.AmplitudeC, !(mixer & 4), !(mixer & 32));
    ImGui::EndTable();
  }

  ImGui::Spacing();
  ImGui::TextDisabled("Noise period %d    Envelope period %d",
                      chips.psg.Noise & 31, chips.psg.Envelope);

  if (!trace.ticks) {
    ImGui::TextDisabled("Waiting for PSG samples. Run or step a frame.");
  } else {
    if (ImGui::CollapsingHeader("Waveforms", ImGuiTreeNodeFlags_DefaultOpen)) {
      ImGui::SetNextItemWidth(ui_dpi_px(83));
      ImGui::Combo("##Timebase", &scope_timebase_,
                   "5 ms\0"
                   "10 ms\0"
                   "20 ms\0");
      ImGui::SameLine();
      ImGui::Checkbox("Auto gain", &scope_auto_);
      ImGui::SameLine();
      ImGui::Checkbox("AY steps", &scope_steps_);
      ImGui::SameLine();
      ImGui::TextDisabled("1 MHz  |  Rising edge");
      for (unsigned ch = 0; ch < 3; ++ch)
        draw_wave(trace, ch, 5000u << scope_timebase_, scope_auto_,
                  scope_steps_);
    }
    if (ImGui::CollapsingHeader("Level history  /  512 frames  /  AY 0-15",
                                ImGuiTreeNodeFlags_DefaultOpen)) {
      for (unsigned ch = 0; ch < 3; ++ch) draw_levels(trace, ch);
    }
    if (ImGui::CollapsingHeader("Envelope", ImGuiTreeNodeFlags_DefaultOpen))
      draw_envelope(ps);
  }
  if (!open) show_audio_state_ = false;
  ImGui::End();
}

// -----------------------------------------------
// Debug Window 18: Drive Sound Lab
// -----------------------------------------------
// A live tuner for the procedural drive/tape SFX (drive_sounds.cpp). Those
// sounds play on their own SDL stream, physically independent of the AY — this
// window only edits the synthesis parameters and re-bakes the affected buffer
// on the fly (drive_sounds_regenerate). It never touches the emulated machine.
// The tuning auto-persists to [sound] drivesnd_params on exit.

void DevToolsUI::render_drive_sound_lab() {
  apply_default_window_layout(17, 440, 640);

  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  bool open = true;
  if (!ImGui::Begin("Drive Sound Lab", &open)) {
    if (!open) show_drive_sound_lab_ = false;
    ImGui::End();
    return;
  }

  DriveSoundParams& p = g_drive_sounds.params;
  unsigned dirty = 0;  // DriveSoundBuffer mask of buffers to re-bake this frame

  ImGui::TextDisabled("Procedural SFX — own audio stream, decoupled from AY");

  // Waveform preview: strides a baked buffer into a normalized strip for
  // PlotLines. Reading unlocked is safe — the buffers are only rewritten by
  // drive_sounds_regenerate(), which runs later in THIS (main) thread; the SDL
  // audio thread is a concurrent reader, never a writer.
  auto preview = [](const char* id, const std::vector<int16_t>& buf) {
    constexpr int N = 160;
    float pts[N] = {0};
    if (!buf.empty()) {
      for (int i = 0; i < N; i++) {
        size_t idx =
            static_cast<size_t>(static_cast<double>(i) / N * buf.size());
        if (idx >= buf.size()) idx = buf.size() - 1;
        pts[i] = buf[idx] / 32768.0f;
      }
    }
    float w = ImGui::GetContentRegionAvail().x;
    w = std::max(w, 60.0f);
    ImGui::PlotLines(id, pts, N, 0, nullptr, -1.0f, 1.0f, ImVec2(w, 44.0f));
  };

  // ── Output (live — no re-bake) ──
  ImGui::SeparatorText("Output");
  auto output = g_drive_sounds.output;
  bool changed = ImGui::SliderInt("Disk volume", &output.disk_volume, 0, 100,
                                  "%d%%", ImGuiSliderFlags_AlwaysClamp);
  changed |= ImGui::SliderInt("Tape hiss volume", &output.tape_volume, 0, 100,
                              "%d%%", ImGuiSliderFlags_AlwaysClamp);
  changed |= ImGui::SliderFloat("Pan (L bias)", &output.pan_left, 0.0f, 1.0f,
                                "%.2f", ImGuiSliderFlags_AlwaysClamp);
  changed |= ImGui::Checkbox("Disk enabled", &output.disk_enabled);
  ImGui::SameLine();
  changed |= ImGui::Checkbox("Tape enabled", &output.tape_enabled);
  if (changed) drive_sounds_set_output(output);
  ImGui::SameLine();
  ImGui::TextDisabled("(?)");
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip(
        "Enables gate the real FDC/tape hooks during emulation.\n"
        "The Play/Trigger controls below audition regardless, so you\n"
        "can tune with the machine idle.");

  // ── Motor ──
  ImGui::Spacing();
  if (ImGui::CollapsingHeader("Motor (spindle hum)",
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::Checkbox("Running##motor", &g_drive_sounds.motor_playing);
    if (ImGui::SliderFloat("Loop length (s)##m", &p.motor_len_s, 0.1f, 3.0f,
                           "%.2f"))
      dirty |= DS_MOTOR;
    if (ImGui::SliderFloat("Fundamental (Hz)", &p.motor_f0, 20.0f, 600.0f,
                           "%.1f"))
      dirty |= DS_MOTOR;
    if (ImGui::SliderFloat("Fundamental amp", &p.motor_a0, 0.0f, 1.0f, "%.3f"))
      dirty |= DS_MOTOR;
    if (ImGui::SliderFloat("2nd harmonic amp", &p.motor_a1, 0.0f, 1.0f, "%.3f"))
      dirty |= DS_MOTOR;
    if (ImGui::SliderFloat("3rd harmonic amp", &p.motor_a2, 0.0f, 1.0f, "%.3f"))
      dirty |= DS_MOTOR;
    if (ImGui::SliderFloat("Rumble", &p.motor_rumble, 0.0f, 0.5f, "%.3f"))
      dirty |= DS_MOTOR;
    if (ImGui::SliderFloat("Gain##m", &p.motor_gain, 0.0f, 16000.0f, "%.0f"))
      dirty |= DS_MOTOR;
    preview("##motorwave", g_drive_sounds.motor_samples);
  }

  // ── Seek ──
  if (ImGui::CollapsingHeader("Seek (head-step click)",
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    if (ImGui::Button("Trigger click")) {
      g_drive_sounds.seek_pos = 0;
      g_drive_sounds.seek_playing = true;
    }
    ImGui::SameLine();
    // clang-tidy FP — variable is mutated
    // (out-param/compound-assign/loop/reference)
    // NOLINTNEXTLINE(misc-const-correctness)
    static bool auto_seek = false;
    // clang-tidy FP — variable is mutated
    // (out-param/compound-assign/loop/reference)
    // NOLINTNEXTLINE(misc-const-correctness)
    static int auto_every = 6;
    static int auto_ctr = 0;
    ImGui::Checkbox("Auto-repeat", &auto_seek);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ui_dpi_px(150));
    ImGui::SliderInt("every N frames", &auto_every, 1, 30);
    if (auto_seek && ++auto_ctr >= auto_every) {
      auto_ctr = 0;
      g_drive_sounds.seek_pos = 0;
      g_drive_sounds.seek_playing = true;
    }
    if (ImGui::SliderFloat("Length (ms)", &p.seek_len_ms, 5.0f, 300.0f, "%.0f"))
      dirty |= DS_SEEK;
    if (ImGui::SliderFloat("Click freq (Hz)", &p.seek_freq, 100.0f, 3000.0f,
                           "%.0f"))
      dirty |= DS_SEEK;
    if (ImGui::SliderFloat("Decay", &p.seek_decay, 5.0f, 300.0f, "%.0f"))
      dirty |= DS_SEEK;
    if (ImGui::SliderFloat("Noise##s", &p.seek_noise, 0.0f, 1.0f, "%.3f"))
      dirty |= DS_SEEK;
    if (ImGui::SliderFloat("Gain##s", &p.seek_gain, 0.0f, 16000.0f, "%.0f"))
      dirty |= DS_SEEK;
    preview("##seekwave", g_drive_sounds.seek_samples);
  }

  // ── Tape ──
  if (ImGui::CollapsingHeader("Tape (loading hiss)",
                              ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::Checkbox("Running##tape", &g_drive_sounds.tape_playing);
    if (ImGui::SliderFloat("Loop length (s)##t", &p.tape_len_s, 0.2f, 4.0f,
                           "%.2f"))
      dirty |= DS_TAPE;
    if (ImGui::SliderFloat("Noise##t", &p.tape_noise, 0.0f, 2.0f, "%.3f"))
      dirty |= DS_TAPE;
    if (ImGui::SliderFloat("Low-pass", &p.tape_lpf, 0.0f, 0.99f, "%.3f"))
      dirty |= DS_TAPE;
    if (ImGui::SliderFloat("Gain##t", &p.tape_gain, 0.0f, 8000.0f, "%.0f"))
      dirty |= DS_TAPE;
    preview("##tapewave", g_drive_sounds.tape_samples);
  }

  // ── Preset ──
  ImGui::Spacing();
  ImGui::SeparatorText("Preset");
  if (ImGui::Button("Reset to defaults")) {
    drive_sounds_reset_tuning();
    dirty |= DS_ALL;
  }
  ImGui::SameLine();
  if (ImGui::Button("Copy config line")) {
    std::string const line =
        "drivesnd_params=" + drive_sounds_params_to_string();
    ImGui::SetClipboardText(line.c_str());
  }
  ImGui::SameLine();
  ImGui::TextDisabled("(auto-saved on exit)");

  ImGui::TextDisabled("motor %zu  seek %zu  tape %zu samples",
                      g_drive_sounds.motor_samples.size(),
                      g_drive_sounds.seek_samples.size(),
                      g_drive_sounds.tape_samples.size());

  if (dirty) drive_sounds_regenerate(dirty);

  if (!open) show_drive_sound_lab_ = false;
  ImGui::End();
}

// -----------------------------------------------
// Debug Window 16: Recording Controls
// -----------------------------------------------

namespace {
std::string format_size(uint64_t bytes) {
  char buf[32];
  if (bytes >= 1048576) {
    snprintf(buf, sizeof(buf), "%.1f MB", bytes / 1048576.0);
  } else if (bytes >= 1024) {
    snprintf(buf, sizeof(buf), "%.1f KB", bytes / 1024.0);
  } else {
    snprintf(buf, sizeof(buf), "%llu B",
             static_cast<unsigned long long>(bytes));
  }
  return buf;
}
}  // namespace

void DevToolsUI::render_recording_controls() {
  apply_default_window_layout(15, 420, 400);

  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  bool open = true;
  if (!ImGui::Begin("Recording Controls", &open)) {
    if (!open) show_recording_controls_ = false;
    ImGui::End();
    return;
  }

  ImGui::TextDisabled("(?)");
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip(
        "Records audio/video output to files.\nWAV = raw PCM audio, YM = PSG "
        "music, AVI = MJPEG video+audio.\nAVI pictures are the machine's own "
        "frame (768x544), without\nthe display's scanlines or scaling.");
  ImGui::Separator();

  // Audio config from CPC state
  unsigned int const sample_rate =
      SAMPLE_RATES[CPC.snd_playback_rate < SAMPLE_RATE_COUNT
                       ? CPC.snd_playback_rate
                       : 2];
  uint16_t const bits = CPC.snd_bits ? 16 : 8;
  uint16_t const channels = CPC.snd_stereo ? 2 : 1;

  // --- WAV ---
  if (ImGui::CollapsingHeader("WAV Audio", ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::SetNextItemWidth(-80);
    ImGui::InputTextWithHint("##wavpath", "WAV file path...", rc_wav_path_,
                             sizeof(rc_wav_path_));
    ImGui::SameLine();
    if (g_wav_recorder.is_recording()) {
      if (ImGui::Button("Stop##wav")) {
        uint32_t const written = g_wav_recorder.stop();
        std::string const err = g_wav_recorder.error();
        rc_status_ =
            err.empty()
                ? "WAV stopped (" + format_size(written) + " written" +
                      (g_wav_recorder.truncated() ? ", cut at the size limit"
                                                  : "") +
                      ")"
                : "WAV file incomplete: " + err;
      }
      if (g_wav_recorder.stopped_writing()) {
        std::string const err = g_wav_recorder.error();
        ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f),
                           "Stopped writing (%s): Stop ends it",
                           err.empty() ? "file size limit" : err.c_str());
      } else {
        ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f),
                           "Recording (%uHz, %d-bit %s)", sample_rate, bits,
                           channels == 2 ? "stereo" : "mono");
      }
      ImGui::Text("Written: %s",
                  format_size(g_wav_recorder.bytes_written()).c_str());
    } else {
      if (ImGui::Button("Record##wav")) {
        if (rc_wav_path_[0] != '\0') {
          std::string const err =
              g_wav_recorder.start(rc_wav_path_, sample_rate, bits, channels);
          rc_status_ = err.empty() ? "WAV recording started" : err;
        } else {
          rc_status_ = "Error: no WAV path specified";
        }
      }
      ImGui::TextDisabled("Idle");
    }
  }

  // --- YM ---
  if (ImGui::CollapsingHeader("YM Music", ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::SetNextItemWidth(-80);
    ImGui::InputTextWithHint("##ympath", "YM file path...", rc_ym_path_,
                             sizeof(rc_ym_path_));
    ImGui::SameLine();
    if (g_ym_recorder.is_recording()) {
      if (ImGui::Button("Stop##ym")) {
        uint32_t const frames = g_ym_recorder.stop();
        std::string const err = g_ym_recorder.error();
        rc_status_ = err.empty()
                         ? "YM stopped (" + std::to_string(frames) + " frames)"
                         : "YM file not written: " + err;
      }
      uint32_t const fc = g_ym_recorder.frame_count();
      ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f),
                         "Recording (%u frames, %.1fs)", fc, fc / 50.0f);
    } else {
      if (ImGui::Button("Record##ym")) {
        if (rc_ym_path_[0] != '\0') {
          std::string const err = g_ym_recorder.start(rc_ym_path_);
          rc_status_ = err.empty() ? "YM recording started" : err;
        } else {
          rc_status_ = "Error: no YM path specified";
        }
      }
      ImGui::TextDisabled("Idle");
    }
  }

  // --- AVI ---
  if (ImGui::CollapsingHeader("AVI Video", ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::SetNextItemWidth(-80);
    ImGui::InputTextWithHint("##avipath", "AVI file path...", rc_avi_path_,
                             sizeof(rc_avi_path_));
    ImGui::SameLine();
    if (g_avi_recorder.is_recording()) {
      if (ImGui::Button("Stop##avi")) {
        uint32_t const frames = g_avi_recorder.stop();
        std::string const err = g_avi_recorder.error();
        rc_status_ =
            err.empty()
                ? "AVI stopped (" + std::to_string(frames) + " frames" +
                      (g_avi_recorder.truncated() ? ", cut at the size limit"
                                                  : "") +
                      ")"
                : "AVI file incomplete: " + err;
      }
      uint32_t const fc = g_avi_recorder.frame_count();
      if (g_avi_recorder.stopped_writing()) {
        std::string const err = g_avi_recorder.error();
        ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f),
                           "Stopped writing after %u frames (%s): Stop ends it",
                           fc, err.empty() ? "file size limit" : err.c_str());
      } else {
        ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f),
                           "Recording (%u frames, %s)", fc,
                           format_size(g_avi_recorder.bytes_written()).c_str());
      }
    } else {
      ImGui::SetNextItemWidth(ui_dpi_px(120));
      ImGui::SliderInt("Quality##avi", &rc_avi_quality_, 1, 100);
      if (ImGui::Button("Record##avi")) {
        if (rc_avi_path_[0] != '\0') {
          std::string const err = g_avi_recorder.start(
              rc_avi_path_, rc_avi_quality_, sample_rate, channels, bits);
          rc_status_ = err.empty() ? "AVI recording started" : err;
        } else {
          rc_status_ = "Error: no AVI path specified";
        }
      }
      ImGui::TextDisabled("Idle");
    }
  }

  // --- Stop All ---
  ImGui::Separator();
  bool const any_recording = g_wav_recorder.is_recording() ||
                             g_ym_recorder.is_recording() ||
                             g_avi_recorder.is_recording();
  if (!any_recording) ImGui::BeginDisabled();
  if (ImGui::Button("Stop All")) {
    std::string failed;
    if (g_wav_recorder.is_recording()) {
      g_wav_recorder.stop();
      if (!g_wav_recorder.error().empty()) failed += " WAV";
    }
    if (g_ym_recorder.is_recording()) {
      g_ym_recorder.stop();
      if (!g_ym_recorder.error().empty()) failed += " YM";
    }
    if (g_avi_recorder.is_recording()) {
      g_avi_recorder.stop();
      if (!g_avi_recorder.error().empty()) failed += " AVI";
    }
    rc_status_ = failed.empty() ? "All recordings stopped"
                                : "Stopped; not fully written:" + failed;
  }
  if (!any_recording) ImGui::EndDisabled();

  if (!rc_status_.empty()) {
    ImGui::TextWrapped("%s", rc_status_.c_str());
  }

  if (!open) show_recording_controls_ = false;
  ImGui::End();
}

// -----------------------------------------------
// Debug Window 17: Assembler
// -----------------------------------------------

// ── Maxam-style auto-format helpers ──

// Uppercase a string in-place (returns same ref)
namespace {
std::string& asm_upper(std::string& s) {
  for (auto& c : s)
    c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
  return s;
}
}  // namespace

// Check if a word is a Z80 register name (for operand uppercasing)
namespace {
bool asm_is_register(const std::string& w) {
  static const char* const regs[] = {"A",   "B",   "C",   "D",   "E",    "H",
                                     "L",   "F",   "I",   "R",   "AF",   "BC",
                                     "DE",  "HL",  "SP",  "IX",  "IY",   "AF'",
                                     "IXH", "IXL", "IYH", "IYL", nullptr};
  std::string u = w;
  asm_upper(u);
  for (const char* const* r = regs; *r; ++r)
    if (u == *r) return true;
  return false;
}
}  // namespace

// Uppercase register names within an operands string, leave other tokens and
// quoted text alone
namespace {
std::string asm_upper_registers(const std::string& ops) {
  std::string result;
  result.reserve(ops.size());
  size_t i = 0;
  while (i < ops.size()) {
    if (size_t const end = Z80Assembler::quoted_end(ops, i); end > i) {
      result.append(ops, i, end - i);
      i = end;
      continue;
    }
    // Collect an alphanumeric+apostrophe token
    if (isalpha(static_cast<unsigned char>(ops[i]))) {
      size_t const start = i;
      while (i < ops.size() && (isalnum(static_cast<unsigned char>(ops[i])) ||
                                ops[i] == '\'' || ops[i] == '_'))
        ++i;
      std::string token = ops.substr(start, i - start);
      if (asm_is_register(token)) asm_upper(token);
      result += token;
    } else {
      result += ops[i++];
    }
  }
  return result;
}
}  // namespace

// ── Assembler editor <-> host source store ──

// Ensure the TextEditor exists (lazy creation to avoid ImGui context crash at
// static init)
namespace {
TextEditor& ensure_editor(std::unique_ptr<TextEditor>& ptr) {
  if (!ptr) ptr = std::make_unique<TextEditor>();
  return *ptr;
}
}  // namespace

// The host store (g_asm_source) is the source of truth.  Load its text when
// another writer (IPC 'asm text' / 'asm load') moved the generation.
void DevToolsUI::asm_pull_source(TextEditor& ed) {
  if (g_asm_source.generation() == asm_store_generation_) return;
  uint64_t generation = 0;
  std::string const text = g_asm_source.text(generation);
  ed.SetText(text);
  asm_store_generation_ = generation;
  asm_editor_serial_ = ed.GetChangeSerial();
}

// Write this frame's edits back.  If another writer got in since the pull,
// its text wins and the next frame loads it, as an IPC 'asm text' always
// replaced the editor's text before.
void DevToolsUI::asm_push_source(TextEditor& ed) {
  if (ed.GetChangeSerial() == asm_editor_serial_) return;
  asm_editor_serial_ = ed.GetChangeSerial();
  uint64_t const generation =
      g_asm_source.set_if_generation(ed.GetText(), asm_store_generation_);
  if (generation != 0) asm_store_generation_ = generation;
}

// Format one line into Maxam columns: label@0, mnemonic@16, operands@24,
// comment@40
namespace {
std::string asm_format_line(const std::string& line) {
  if (line.empty()) return line;
  // Pure comment — leave untouched
  size_t const first_nonspace = line.find_first_not_of(" \t");
  if (first_nonspace == std::string::npos) return line;
  if (line[first_nonspace] == ';') return line;

  // Parse into label, mnemonic, operands, comment
  std::string label, mnemonic, operands, comment;

  // Extract trailing comment
  std::string work = line;
  size_t semi = std::string::npos;
  for (size_t j = 0; j < work.size();) {
    if (work[j] == ';') {
      semi = j;
      break;
    }
    size_t const end = Z80Assembler::quoted_end(work, j);
    j = end > j ? end : j + 1;
  }
  if (semi != std::string::npos) {
    comment = work.substr(semi);
    work = work.substr(0, semi);
  }
  // Trim trailing whitespace from work
  while (!work.empty() && (work.back() == ' ' || work.back() == '\t'))
    work.pop_back();

  // Tokenize work
  // At column 0 a label can come first, by the assembler's own rules.
  size_t pos = 0;
  if (first_nonspace == 0) {
    Z80Assembler::Label const found = Z80Assembler::split_label(work);
    label = found.name;
    pos = found.end;
    // The colon goes, unless the name is not read as a label without it, or
    // stands alone, where the assembler would take it for a typing mistake.
    std::string const rest = work.substr(pos);
    bool const alone =
        rest.find_first_not_of(" \t") == std::string::npos && label[0] != '.';
    if (found.colon &&
        (alone || Z80Assembler::split_label(label + " " + rest).name != label))
      label += ':';
  }
  // Skip whitespace
  while (pos < work.size() && isspace(static_cast<unsigned char>(work[pos])))
    ++pos;
  // Mnemonic
  if (pos < work.size()) {
    size_t end = pos;
    while (end < work.size() &&
           !isspace(static_cast<unsigned char>(work[end])) &&
           work[end] != '"' && work[end] != '\'')
      ++end;
    if (end == pos) return line;  // no operation here: leave it as typed
    mnemonic = work.substr(pos, end - pos);
    pos = end;
  }
  // Skip whitespace
  while (pos < work.size() && isspace(static_cast<unsigned char>(work[pos])))
    ++pos;
  // Operands — rest of work
  if (pos < work.size()) {
    operands = work.substr(pos);
    // Trim trailing whitespace
    while (!operands.empty() &&
           (operands.back() == ' ' || operands.back() == '\t'))
      operands.pop_back();
  }

  // Build formatted line
  std::string out;
  out.reserve(80);

  // Column 0: label
  out += label;

  if (!mnemonic.empty()) {
    // Pad to column 16
    while (out.size() < 16) out += ' ';
    // Uppercase mnemonic
    asm_upper(mnemonic);
    out += mnemonic;

    if (!operands.empty()) {
      // Pad to column 24
      while (out.size() < 24) out += ' ';
      out += asm_upper_registers(operands);
    }
  }

  if (!comment.empty()) {
    // Pad to column 40
    while (out.size() < 40) out += ' ';
    out += comment;
  }

  // Trim trailing whitespace
  while (!out.empty() && out.back() == ' ') out.pop_back();

  return out;
}
}  // namespace

// Helper: run assemble/check, optionally prepending org directive
namespace {
std::string asm_build_source_with_org(const char* source,
                                      const char* org_addr) {
  // Check if source already has an org on the first non-empty/non-comment line
  std::istringstream ss(source);
  std::string line;
  bool has_org = false;
  while (std::getline(ss, line)) {
    size_t const nsp = line.find_first_not_of(" \t");
    if (nsp == std::string::npos) continue;  // empty line
    if (line[nsp] == ';') continue;          // pure comment
    // Check if this line starts with org (possibly after a label)
    //
    // clang-tidy FP — variable is mutated
    // (out-param/compound-assign/loop/reference)
    // NOLINTNEXTLINE(misc-const-correctness,performance-unnecessary-copy-initialization)
    std::string upper_line = line;
    for (auto& c : upper_line)
      c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
    if (upper_line.find("ORG") != std::string::npos) {
      has_org = true;
    }
    break;
  }
  if (!has_org && org_addr[0] != '\0') {
    return std::string("org &") + org_addr + "\n" + source;
  }
  return source;
}
}  // namespace

void DevToolsUI::render_assembler() {
  apply_default_window_layout(16, 700, 550);
  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  bool open = true;
  if (!ImGui::Begin("Assembler##devtools", &open)) {
    ImGui::End();
    return;
  }

  auto& ed = ensure_editor(asm_editor_);

  // Initialize editor on first use
  if (!asm_editor_initialized_) {
    ed.SetCustomLanguageDefinition(
        &TextEditor::LanguageDefinition::Z80Assembly());
    ed.SetPalette(TextEditor::PaletteId::Dark);
    ed.SetShowWhitespacesEnabled(false);
    ed.SetTabSize(8);
    asm_editor_initialized_ = true;
  }
  asm_pull_source(ed);

  // Helper lambda to get source text for assembler
  auto get_source = [&]() -> std::string {
    std::string const text = ed.GetText();
    return asm_build_source_with_org(text.c_str(), asm_org_addr_);
  };

  auto source_len = [&]() -> size_t { return ed.GetText().size(); };

  // ── Toolbar Row 1: Assemble/Check/Clear/Format ... Browse/Path/Load/Save ...
  // Ref ──
  if (ImGui::Button("Assemble")) {
    size_t const orig_len = source_len();
    std::string const src = get_source();
    AsmResult const r = g_assembler.assemble(
        src, [](std::size_t, const std::function<void()>& write) {
          return change_machine_alone(write);
        });
    asm_errors_ = r.errors;
    asm_errors_.insert(asm_errors_.end(), r.warnings.begin(), r.warnings.end());
    // Adjust line numbers if we prepended org
    if (src.size() > orig_len && !asm_errors_.empty()) {
      for (auto& e : asm_errors_)
        if (e.line > 0) --e.line;
    }
    if (r.success) {
      char buf[128];
      snprintf(buf, sizeof(buf), "OK: %d bytes at $%04X-$%04X", r.bytes_written,
               r.start_addr, r.end_addr);
      asm_status_ = buf;
      g_symfile.addSymbols(r.labels);
    } else {
      char buf[64];
      snprintf(buf, sizeof(buf), "%d error(s)",
               static_cast<int>(r.errors.size()));
      asm_status_ = buf;
    }
  }
  ImGui::SameLine();
  if (ImGui::Button("Check")) {
    size_t const orig_len = source_len();
    std::string const src = get_source();
    AsmResult const r = g_assembler.check(src);
    asm_errors_ = r.errors;
    asm_errors_.insert(asm_errors_.end(), r.warnings.begin(), r.warnings.end());
    if (src.size() > orig_len && !asm_errors_.empty()) {
      for (auto& e : asm_errors_)
        if (e.line > 0) --e.line;
    }
    if (r.success) {
      char buf[128];
      snprintf(buf, sizeof(buf), "OK: %d bytes at $%04X-$%04X (dry run)",
               r.bytes_written, r.start_addr, r.end_addr);
      asm_status_ = buf;
    } else {
      char buf[64];
      snprintf(buf, sizeof(buf), "%d error(s)",
               static_cast<int>(r.errors.size()));
      asm_status_ = buf;
    }
  }
  ImGui::SameLine();
  if (ImGui::Button("Clear")) {
    ed.SetText("");
    asm_errors_.clear();
    asm_status_.clear();
  }
  ImGui::SameLine();
  if (ImGui::Button("Format")) {
    std::string const text = ed.GetText();
    std::istringstream ss(text);
    std::string line, formatted;
    bool first = true;
    while (std::getline(ss, line)) {
      if (!first) formatted += '\n';
      formatted += asm_format_line(line);
      first = false;
    }
    ed.SetText(formatted);
  }

  // File operations with browse buttons
  auto const load_source = [&] {
    std::string content;
    if (has_path_traversal(asm_path_)) {
      asm_status_ = "Error: path traversal not allowed";
    } else if (!file_read_all(asm_path_, content)) {
      asm_status_ = "Error: cannot read file";
    } else {
      ed.SetText(content);
      asm_status_ = "Loaded " + std::to_string(content.size()) + " bytes";
      asm_errors_.clear();
    }
  };
  ImGui::SameLine(0, 16.0f);
  if (ImGui::Button("...##asm_open")) {
    auto result =
        pfd::open_file("Open Assembly Source", asm_path_,
                       {"Z80 Assembly", "*.asm *.z80 *.s", "All Files", "*"})
            .result();
    if (!result.empty()) {
      snprintf(asm_path_, sizeof(asm_path_), "%s", result[0].c_str());
      load_source();  // Auto-load
    }
  }
  ImGui::SameLine();
  ImGui::SetNextItemWidth(ui_dpi_px(200.0f));
  ImGui::InputText("##asm_path", asm_path_, sizeof(asm_path_));
  ImGui::SameLine();
  if (ImGui::Button("Load")) load_source();
  ImGui::SameLine();
  if (ImGui::Button("Save")) {
    if (asm_path_[0] == '\0') {
      // No path set — open Save dialog
      auto result =
          pfd::save_file("Save Assembly Source", "",
                         {"Z80 Assembly", "*.asm *.z80 *.s", "All Files", "*"})
              .result();
      if (!result.empty())
        snprintf(asm_path_, sizeof(asm_path_), "%s", result.c_str());
    }
    if (asm_path_[0] != '\0') {
      if (has_path_traversal(asm_path_)) {
        asm_status_ = "Error: path traversal not allowed";
      } else {
        std::ofstream f(asm_path_);
        if (f.good()) {
          f << ed.GetText();
          asm_status_ = "Saved";
        } else {
          asm_status_ = "Error: cannot write file";
        }
      }
    }
  }

  ImGui::SameLine(0, 16.0f);
  if (ImGui::Button("? Ref")) show_asm_reference_ = !show_asm_reference_;

  // ── Row 2: Origin address, Format hint, status ──
  ImGui::Text("Origin:");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(ui_dpi_px(60.0f));
  ImGui::InputText("##asm_org", asm_org_addr_, sizeof(asm_org_addr_),
                   ImGuiInputTextFlags_CharsHexadecimal);
  ImGui::SameLine();
  ImGui::TextDisabled("(hex)");

  // Status inline
  if (!asm_status_.empty()) {
    ImGui::SameLine(0, 16.0f);
    bool const is_error = asm_status_.find("error") != std::string::npos ||
                          asm_status_.find("Error") != std::string::npos;
    if (is_error)
      ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "%s",
                         asm_status_.c_str());
    else
      ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.4f, 1.0f), "%s",
                         asm_status_.c_str());
  }

  // ── Source editor (syntax-highlighted) ──
  float const avail = ImGui::GetContentRegionAvail().y;
  float const editor_height = asm_errors_.empty() ? avail : avail * 0.7f;

  // Check if the Assembler window (or any of its children, incl. the editor)
  // is focused.  Pass this to the TextEditor so it knows to accept keyboard
  // input even when focus is on the parent rather than the child.
  bool const asm_focused =
      ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
  bool const was_focused =
      ed.Render("##asm_editor", asm_focused, ImVec2(-1.0f, editor_height));

  // Auto-format previous line on Enter (Maxam-style column alignment)
  {
    int cur_line = 0, cur_col = 0;
    ed.GetCursorPosition(cur_line, cur_col);
    int const cur_line_count = ed.GetLineCount();
    if (asm_prev_line_count_ >= 0 &&
        cur_line_count == asm_prev_line_count_ + 1 &&
        cur_line == asm_prev_cursor_line_ + 1) {
      auto lines = ed.GetTextLines();
      int const prev = asm_prev_cursor_line_;
      if (prev >= 0 && prev < static_cast<int>(lines.size())) {
        std::string const formatted = asm_format_line(lines[prev]);
        if (formatted != lines[prev]) ed.ReplaceLine(prev, formatted);
      }
    }
    asm_prev_cursor_line_ = cur_line;
    asm_prev_line_count_ = cur_line_count;
  }

  // SDL3 requires SDL_StartTextInput() per-window for SDL_EVENT_TEXT_INPUT
  // events to be generated.  ImGui's built-in InputText widgets handle this
  // via PlatformImeData, but the TextEditor is a custom widget that doesn't
  // go through that path.  We call SDL directly when the editor has focus.
  if (was_focused || asm_focused) {
    SDL_Window* w = SDL_GetKeyboardFocus();
    if (w && !SDL_TextInputActive(w)) SDL_StartTextInput(w);
  }

  // Error list
  if (!asm_errors_.empty()) {
    ImGui::Separator();
    ImGui::Text("Errors:");
    ImGui::BeginChild("##asm_errors", ImVec2(0, 0), ImGuiChildFlags_None);
    for (auto& err : asm_errors_) {
      ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.4f, 0.4f, 1.0f));
      ImGui::Text("Line %d: %s", err.line, err.message.c_str());
      ImGui::PopStyleColor();
      if (ImGui::IsItemHovered()) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImGui::SetTooltip("Click to jump to line %d", err.line);
      }
      if (ImGui::IsItemClicked() && asm_editor_ && err.line > 0) {
        asm_editor_->SetCursorPosition(err.line - 1, 0);
      }
    }
    ImGui::EndChild();
  }

  asm_push_source(ed);
  if (!open) show_assembler_ = false;
  ImGui::End();

  // Render reference window if open
  if (show_asm_reference_) render_asm_reference();
}

// -----------------------------------------------
// Assembly Reference Window
// -----------------------------------------------

void DevToolsUI::render_asm_reference() {
  ImGui::SetNextWindowSize(ImVec2(ui_dpi_px(520), ui_dpi_px(600)),
                           ImGuiCond_FirstUseEver);
  if (!ImGui::Begin("Assembly Reference##devtools", &show_asm_reference_)) {
    ImGui::End();
    return;
  }

  if (ImGui::BeginTabBar("##asm_ref_tabs")) {
    // ── Tab 1: Quick Cheat Sheet ──
    if (ImGui::BeginTabItem("Cheat Sheet")) {
      ImGui::TextWrapped(
          "Syntax quick reference for the konCePCja Z80 assembler.");
      ImGui::Separator();

      if (ImGui::CollapsingHeader("Directives",
                                  ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::BulletText("ORG addr     - Set assembly origin address");
        ImGui::BulletText(
            "EQU / DEFL   - Define constant / reassignable symbol");
        ImGui::BulletText("DEFB / DB    - Define byte(s): DB 1,'A',\"text\"");
        ImGui::BulletText("DEFW / DW    - Define word(s): DW &C000");
        ImGui::BulletText("DEFS / DS    - Reserve N bytes: DS 10 or DS 10,&FF");
        ImGui::BulletText("END          - End of source (optional)");
      }

      if (ImGui::CollapsingHeader("Number Formats",
                                  ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::BulletText("&FF  #FF  $FF  0xFF  FFh  - Hexadecimal");
        ImGui::BulletText("%%10110011               - Binary");
        ImGui::BulletText("123                      - Decimal");
        ImGui::BulletText("'A'                      - Character literal");
        ImGui::BulletText(
            "$                        - Current PC (program counter)");
      }

      if (ImGui::CollapsingHeader("Operators")) {
        ImGui::BulletText(
            "+  -  *  /  %%  - Arithmetic (left-to-right, Maxam compat)");
        ImGui::BulletText("&  |  ^  ~     - Bitwise AND, OR, XOR, NOT");
        ImGui::BulletText("<<  >>         - Shift left, shift right");
      }

      if (ImGui::CollapsingHeader("Labels & Comments")) {
        ImGui::BulletText("Labels: alphanumeric + _ + ., optional : suffix");
        ImGui::BulletText("Comments: ; to end of line");
        ImGui::BulletText("Multi-statement: : separates on same line");
        ImGui::BulletText("  e.g.  LD A,B : INC A : RET");
      }

      if (ImGui::CollapsingHeader("Registers")) {
        ImGui::BulletText("8-bit:  A B C D E H L F I R");
        ImGui::BulletText("16-bit: AF BC DE HL SP IX IY");
        ImGui::BulletText("Shadow: AF' (EX AF,AF' / EXX)");
        ImGui::BulletText("Index:  (IX+d) (IY+d)  - signed offset");
      }

      if (ImGui::CollapsingHeader("Condition Codes")) {
        ImGui::BulletText("NZ  Z   - Not Zero / Zero");
        ImGui::BulletText("NC  C   - Not Carry / Carry");
        ImGui::BulletText("PO  PE  - Parity Odd / Even");
        ImGui::BulletText("P   M   - Plus (Sign=0) / Minus (Sign=1)");
      }

      ImGui::EndTabItem();
    }

    // ── Tab 2: Instruction Reference ──
    if (ImGui::BeginTabItem("Instructions")) {
      // Build grouped instruction cache on first use
      struct InstrEntry {
        std::string mnemonic;
        int length;
        int t_states;
        int t_extra;
      };
      struct InstrGroup {
        std::string name;
        std::vector<InstrEntry> entries;
      };
      static std::vector<InstrGroup> groups;
      static bool built = false;
      if (!built) {
        built = true;
        std::map<std::string, std::vector<InstrEntry>> grouped;
        for (int i = 0; i < g_z80_opcode_count; ++i) {
          const auto& op = g_z80_opcodes[i];
          // Extract mnemonic keyword (first word before space or operand)
          std::string const mn = op.mnemonic;
          size_t const sp = mn.find(' ');
          std::string keyword =
              (sp != std::string::npos) ? mn.substr(0, sp) : mn;
          // Uppercase keyword
          for (auto& c : keyword)
            c = static_cast<char>(toupper(static_cast<unsigned char>(c)));

          InstrEntry ie;
          // Uppercase the full mnemonic for display
          ie.mnemonic = op.mnemonic;
          for (auto& c : ie.mnemonic)
            c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
          ie.length = op.length;
          ie.t_states = op.t_states;
          ie.t_extra = op.t_states_extra;
          grouped[keyword].push_back(ie);
        }
        // Sort groups alphabetically
        for (auto& [key, entries] : grouped) {
          groups.push_back({key, std::move(entries)});
        }
        std::sort(groups.begin(), groups.end(),
                  [](const InstrGroup& a, const InstrGroup& b) {
                    return a.name < b.name;
                  });
      }

      ImGui::TextDisabled("%d groups, %d total instructions",
                          static_cast<int>(groups.size()), g_z80_opcode_count);
      ImGui::Separator();

      // Filter
      static char instr_filter[32] = "";
      ImGui::SetNextItemWidth(ui_dpi_px(200.0f));
      ImGui::InputTextWithHint("##instr_filter", "Filter...", instr_filter,
                               sizeof(instr_filter));

      std::string filter_upper;
      if (instr_filter[0]) {
        filter_upper = instr_filter;
        for (auto& c : filter_upper)
          c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
      }

      ImGui::BeginChild("##instr_list", ImVec2(ui_dpi_px(0), ui_dpi_px(0)));
      for (auto& grp : groups) {
        // Apply filter
        if (!filter_upper.empty() &&
            grp.name.find(filter_upper) == std::string::npos)
          continue;

        if (ImGui::CollapsingHeader(grp.name.c_str())) {
          if (ImGui::BeginTable("##instr_tbl", 4,
                                ImGuiTableFlags_BordersInnerV |
                                    ImGuiTableFlags_RowBg |
                                    ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Mnemonic", 0, 3.0f);
            ImGui::TableSetupColumn("Bytes", 0, 0.8f);
            ImGui::TableSetupColumn("T-states", 0, 1.0f);
            ImGui::TableSetupColumn("+Extra", 0, 0.8f);
            ImGui::TableHeadersRow();

            for (auto& ie : grp.entries) {
              ImGui::TableNextRow();
              ImGui::TableNextColumn();
              ImGui::TextUnformatted(ie.mnemonic.c_str());
              ImGui::TableNextColumn();
              ImGui::Text("%d", ie.length);
              ImGui::TableNextColumn();
              ImGui::Text("%d", ie.t_states);
              ImGui::TableNextColumn();
              if (ie.t_extra > 0)
                ImGui::Text("+%d", ie.t_extra);
              else
                ImGui::TextDisabled("-");
            }
            ImGui::EndTable();
          }
        }
      }
      ImGui::EndChild();
      ImGui::EndTabItem();
    }

    ImGui::EndTabBar();
  }

  ImGui::End();
}
