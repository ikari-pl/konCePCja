#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "TextEditor.h"
#include "debug_target.h"
#include "disasm_export.h"
#include "disk_file_editor.h"
#include "disk_sector_editor.h"
#include "imgui_ui_testable.h"
#include "types.h"
#include "z80_assembler.h"

// Forward-declared rather than including z80_view.h: these are only used as
// std::vector element types below (fine with an incomplete type; the vector
// destructor instantiates out-of-line in devtools_ui.cpp, which does include
// the full definitions).
struct BreakpointSnapshot;
struct WatchpointSnapshot;
struct IOBreakpointSnapshot;

enum class NavTarget : std::uint8_t { DISASM, MEMORY, GFX };

class DevToolsUI {
 public:
  // Declared (not defaulted) here and defined out-of-line in devtools_ui.cpp:
  // the implicit forms would need complete BreakpointSnapshot/etc. types --
  // forward-declared above -- wherever a DevToolsUI is constructed/destroyed,
  // including every other translation unit that just includes this header.
  DevToolsUI();
  ~DevToolsUI();
  void render();
  void toggle_window(const std::string& name);

  // What the core windows (Registers, Disassembly, Memory Hex, Stack) and the
  // step controls read and change (beads-3sp.6). By default the machine in
  // this process, or in --connect the remote core; a test may hand in its
  // own (nullptr: the default again).
  void set_debug_target(dbg::IDebugTarget* target) {
    target_override_ = target;
  }
  dbg::IDebugTarget& debug_target() const;
  // Whether the window `name` is drawn against this target: every window
  // locally, only the core windows against a remote core (the others read
  // state the wire does not carry yet, beads-3sp.7 to .9).
  bool window_available(const std::string& name) const;
  // Whether the window `name` was drawn last frame (tests).
  bool window_drawn(const std::string& name) const;
  void close_all_windows();
  // Closes them until reopen_hidden_windows(): DevTools hidden and shown again
  // is as it was. Any thread, as set_debugger_visible() is.
  void hide_windows();
  void reopen_hidden_windows();
  void forget_hidden_windows();

  // Per-window render timing (microseconds, updated each frame)
  static constexpr int NUM_WINDOWS = 18;
  struct WindowTiming {
    const char* name;
    float last_us;  // last frame's render time in microseconds
  };
  const WindowTiming* window_timings() const { return window_timings_; }
  bool is_window_open(const std::string& name) const;
  bool any_window_open() const;
  // Whether one of these windows was the focused one when last drawn.
  bool has_keyboard_focus() const { return has_keyboard_focus_; }
  bool* window_ptr(const std::string& name);
  void navigate_disassembly(word addr);
  void navigate_to(word addr, NavTarget target);
  void navigate_memory(word addr);

  // Returns the array of all window key strings (NUM_WINDOWS entries).
  static const char* const* all_window_keys(int* count);

  // Returns the "core debugging window set" — the windows that DevTools
  // auto-opens on first F12 and that the Debug workspace preset docks.
  // Single source of truth so the auto-open path and the preset can't drift
  // (beads-igq).  Array is null-terminated and static.
  static const char* const* core_debug_window_keys();

  // Open the core debugging window set (registers/disassembly/stack/...).
  // Safe to call repeatedly — only opens windows that are currently closed.
  void open_core_debug_windows();

  // Re-apply the default staggered window positions, so a user whose floating
  // windows have drifted off-screen can recover them (beads-pv7).  Each
  // window's reset is latched independently so a window that is currently
  // closed still resets the next time it is opened (its layout code does not
  // run while closed).
  void reset_window_positions() {
    for (bool& pending : reset_positions_pending_) pending = true;
  }

  // Request cache invalidation — safe to call from any thread.
  // Actual clearing happens on the next render() call (main thread).
  // One line of the Disassembly window.
  struct DisasmLine {
    word addr = 0;
    std::string text;
    std::string label;
    bool is_data_area = false;
  };
  // `count` lines, from up to 16 bytes before `anchor`. A line always starts
  // at `anchor`: what decodes across it is shown as bytes up to there.
  std::vector<DisasmLine> disassembly_lines(word anchor, int count);
  // The address the window is showing: PC while it follows PC.
  word disassembly_anchor();

  void disasm_cache_invalidate() { disasm_cache_pending_clear_.store(true); }

  // Mark symbol table cache as stale — safe to call from any thread.
  void symtable_mark_dirty() { symtable_dirty_ = true; }
  // A hex digit pressed now goes into the byte selected in Memory Hex.
  bool takes_hex_digits() const { return memhex_takes_digits_; }

  // What the Add BP and Add symbol forms hold (read-only, for the tests).
  const char* bp_form_addr() const { return bp_addr_; }
  const char* sym_form_name() const { return sym_name_; }
  // Disc Tools' cached Files listing (read-only, for the render tests).
  size_t disc_tools_listed_file_count() const { return dt_file_cache_.size(); }
  // How many times that listing has been rebuilt (read-only, for the render
  // tests): one swap must cost exactly one rebuild.
  uint64_t disc_tools_listing_rebuilds() const { return dt_listing_rebuilds_; }

  // Immediate cache clear — MAIN THREAD ONLY.
  void disasm_cache_clear() {
    disasm_cache_.clear();
    disasm_pc_history_count_ = 0;
    disasm_pc_history_head_ = 0;
    disasm_cache_ram_config_ = 0xFF;
    disasm_cache_rom_config_ = 0xFF;
    symtable_dirty_ = true;
    disasm_cache_pending_clear_.store(false);
  }

 private:
  WindowTiming window_timings_[NUM_WINDOWS] = {};

  // Each window of kDevToolsWindows: its open flag and its render function.
  struct Slot {
    bool DevToolsUI::* shown;
    void (DevToolsUI::*render)();
  };
  static const Slot* slots();
  bool drawn_[NUM_WINDOWS] = {};
  bool has_keyboard_focus_ = false;
  std::atomic<std::uint32_t> hidden_windows_{0};  // bit i: kDevToolsWindows[i]

  dbg::IDebugTarget* target_override_ = nullptr;
  // The target of the frame being drawn, set at the top of render().
  dbg::IDebugTarget* t_ = nullptr;
  // Remote only: each core window's "Live" toggle (refresh at 50 Hz while it
  // is open, decision D-A) and the ranges it asks the cache for.
  bool live_registers_ = false;
  bool live_disassembly_ = false;
  bool live_memory_hex_ = false;
  bool live_stack_ = false;
  // True when the window draws nothing more this frame: the target has no
  // state (remote: not connected, nothing fetched yet), and why is shown.
  bool render_no_state();
  void render_live_toggle(bool& live);

  // Default-position layout (beads-a34 / beads-pv7).  Each window declares its
  // default size and a stagger index; positions are computed relative to the
  // main viewport's work area so they respect the menubar/topbar and never
  // cascade onto a single origin.  When a window's reset_positions_pending_
  // slot is set, its next layout pass forces ImGuiCond_Always for one frame to
  // recover the drifted window.  Per-window (not a single global flag) so a
  // closed window — whose layout code does not run — still resets when
  // reopened.
  bool reset_positions_pending_[NUM_WINDOWS] = {};
  // Apply size + staggered default position for the window currently being
  // begun.  `stagger` is the window's slot index (see render() dispatch order).
  void apply_default_window_layout(int stagger, float w, float h);

  bool show_registers_ = false;
  bool show_disassembly_ = false;
  bool show_memory_hex_ = false;
  bool show_stack_ = false;
  bool show_breakpoints_ = false;
  bool show_symbols_ = false;
  bool show_session_recording_ = false;
  bool show_gfx_finder_ = false;
  bool show_silicon_disc_ = false;
  bool show_asic_ = false;
  bool show_disc_tools_ = false;
  bool show_data_areas_ = false;
  bool show_disasm_export_ = false;
  bool show_video_state_ = false;
  bool show_audio_state_ = false;
  bool show_recording_controls_ = false;
  bool show_assembler_ = false;
  bool show_drive_sound_lab_ = false;

  bool disasm_follow_pc_ = true;
  char disasm_goto_addr_[8] = "";
  int disasm_goto_value_ = -1;
  bool disasm_scroll_pending_ = false;
  float disasm_scroll_ratio_ = 0.3f;  // where in the view the target goes
  // Shows `addr` at `ratio` of the view's height, no longer following PC.
  void disasm_show(word addr, float ratio);

  // Execution-trace disassembly cache: only caches addresses PC has visited.
  // Gives stable, jitter-free display + O(1) lookup for hot code paths.
  // The bytes are kept to tell when the code under an entry has changed.
  struct CachedInsn {
    std::string text;    // disassembled instruction text
    uint8_t length = 0;  // instruction length in bytes (1-4)
    std::array<byte, 4> bytes = {};
  };
  // The entry at `addr`, or null: none, or memory holds other bytes by now
  // (the entry is dropped then).
  const CachedInsn* disasm_cached(word addr);
  std::unordered_map<word, CachedInsn> disasm_cache_;
  std::atomic<bool> disasm_cache_pending_clear_{
      false};  // set from any thread, drained in render()
  byte disasm_cache_ram_config_ = 0xFF;  // last seen RAM_config
  byte disasm_cache_rom_config_ = 0xFF;  // last seen ROM_config

  // PC history ring buffer — records every PC value for stable backward walk
  static constexpr int DISASM_PC_HISTORY_SIZE = 64;
  word disasm_pc_history_[DISASM_PC_HISTORY_SIZE] = {};
  int disasm_pc_history_head_ = 0;
  int disasm_pc_history_count_ = 0;

  // Record current PC into the cache + history (called each frame from render)
  void disasm_cache_record_pc();

  // The byte the Memory Hex window shows at addr, per the "CPU view" toggle:
  //  - CPU view    : what the Z80 would read right now, ROM overlays included.
  //  - direct view : the banked RAM byte, ROM overlays ignored.
  // The difference is not cosmetic. A game variable that lives under a
  // paged-in ROM — Fruity Frank's lives counter at &1AF1 is the reported case —
  // reads back as a firmware byte (&1AF1 holds &3E in the 6128 OS ROM) whenever
  // the OS has the lower ROM banked in, so in CPU view the cell appears to
  // flicker between its real value and &3E as the firmware pages ROM in and
  // out. Direct view is the default because that is what a memory editor is
  // for, and it matches what other CPC debuggers show.
  byte memhex_read(word addr) const;

  char memhex_goto_addr_[8] = "";
  int memhex_goto_value_ = -1;
  int memhex_bytes_per_row_ = 16;
  bool memhex_cpu_view_ = false;     // false=direct view, true=CPU view
  int memhex_highlight_addr_ = -1;   // address to flash-highlight (-1 = none)
  int memhex_highlight_frames_ = 0;  // remaining frames of highlight

  char symtable_filter_[64] = "";
  std::string symtable_filter_cached_;  // last filter used for cached results
  std::vector<std::pair<word, std::string>> symtable_cached_;
  // The target's symbol_generation() the cache was built at.
  std::uint64_t symtable_generation_ = UINT64_MAX;
  // A remote add the Add BP / Add symbol form sent and the core has not
  // answered yet: its fields stay until it took it (0: none).
  std::uint64_t bp_add_ticket_ = 0;
  std::uint64_t sym_add_ticket_ = 0;
  std::uint64_t wp_add_ticket_ = 0;
  std::uint64_t iobp_add_ticket_ = 0;
  std::uint64_t quick_add_ticket_ = 0;
  char quick_bp_addr_[16] = "";  // the quick "add breakpoint" row
  std::atomic<bool> symtable_dirty_{
      true};  // set from any thread, drained in render

  // Breakpoint/watchpoint/IO-breakpoint list caches, generation-gated: the
  // snapshot accessors take the same mutex the Z80 thread holds across each
  // emulated frame, so re-copying the lists every render frame (rather than
  // only when they actually change) needlessly contends with it.
  uint64_t bp_snapshot_generation_ = UINT64_MAX;  // forces the first refresh
  std::vector<BreakpointSnapshot> bp_snapshot_cache_;
  std::vector<WatchpointSnapshot> wp_snapshot_cache_;
  std::vector<IOBreakpointSnapshot> iobp_snapshot_cache_;
  void refresh_breakpoint_snapshots();

  // Session Recording state
  char sr_path_[256] = "";
  std::string sr_status_;

  // Graphics Finder state
  char gfx_addr_[8] = "C000";
  int gfx_width_ = 2;    // width in bytes
  int gfx_height_ = 16;  // height in pixel rows
  int gfx_mode_ = 1;     // CPC mode 0/1/2
  int gfx_zoom_ = 8;
  int gfx_paint_color_ = 1;
  bool gfx_cpu_view_ = false;  // as memhex_cpu_view_
  std::vector<uint32_t> gfx_pixels_;
  int gfx_pixel_width_ = 0;
  char gfx_export_path_[256] = "";

  // Silicon Disc state
  char sd_path_[256] = "";
  float sd_bank_usage_[4] = {};
  bool sd_usage_dirty_ = true;

  // Disc Tools state
  int dt_drive_ = 0;  // 0=A, 1=B
  int dt_format_ = 0;
  // What the "Disc Tools" confirmation is about, taken when it was asked for:
  // the disc may be swapped before the answer.
  enum class DiscConfirm : std::uint8_t { None, Format, Delete };
  DiscConfirm dt_confirm_ = DiscConfirm::None;
  DiscToolsMediaKey dt_confirm_media_{};
  std::string dt_confirm_file_;     // Delete: the entry's name on the disc
  std::string dt_confirm_display_;  // and as listed
  // Asks before the disc in the drive shown loses something; `act` does it.
  void render_disc_confirm(const std::function<void(DiscConfirm)>& act);
  int dt_track_ = 0;
  int dt_side_ = 0;
  char dt_sector_id_[4] = "C1";
  std::vector<DiskFileEntry> dt_file_cache_;
  std::string dt_file_error_;
  bool dt_files_dirty_ = true;
  // The drive + medium the Files listing was built from; a mismatch with the
  // live key (another drive picked, a disk loaded or ejected) re-lists.
  DiscToolsMediaKey dt_listed_media_{-1, 0};
  uint64_t dt_listing_rebuilds_ = 0;
  std::string dt_format_combo_;
  bool dt_format_combo_dirty_ = true;
  std::vector<SectorInfo> dt_sector_cache_;
  std::string dt_sector_error_;
  std::vector<uint8_t> dt_sector_data_;
  std::string dt_sector_read_error_;

  // Memory Hex search
  char memhex_search_[64] = "";
  bool memhex_search_hex_ = true;  // true=hex bytes, false=ASCII
  std::vector<word> memhex_matches_;
  int memhex_match_idx_ = -1;
  // Remote: a Find waits for the whole 64 KiB of the view to be fetched.
  std::vector<byte> memhex_pending_pattern_;
  bool memhex_search_pending_ = false;
  void memhex_run_search(const std::vector<byte>& pattern);

  // Memory Hex selection and inline editing
  int memhex_sel_addr_ = -1;         // Selected (highlighted) byte (-1 = none)
  int memhex_edit_addr_ = -1;        // Address being edited (-1 = none)
  char memhex_edit_buf_[3] = "";     // 2 hex chars + null
  bool memhex_edit_focus_ = false;   // Set focus on first frame
  bool memhex_edit_to_end_ = false;  // Cursor after the digit that opened it
  int memhex_ctx_addr_ = -1;         // Byte the context menu was opened on
  bool memhex_takes_digits_ = false;
  // Opens the editor on `addr`: with the digit typed on it, or (0) with the
  // byte it holds. Says why when that byte cannot be edited.
  void memhex_begin_edit(word addr, char digit);
  void memhex_end_edit();

  // Disc tools async dialog state (captured at dialog-open time)
  int dt_dialog_drive_ = 0;         // Drive at time dialog was opened
  std::string dt_export_filename_;  // CPC filename being exported
  std::string dt_export_display_;   // Display name for toast

  // Add Breakpoint form state
  char bp_addr_[8] = "";
  char bp_cond_[128] = "";
  char bp_pass_[8] = "";

  // Add Watchpoint form state
  char wp_addr_[8] = "";
  char wp_len_[8] = "1";
  int wp_type_ = 2;  // 0=R, 1=W, 2=RW

  // Add IO Breakpoint form state
  char iobp_port_[8] = "";
  char iobp_mask_[8] = "FFFF";
  int iobp_dir_ = 2;  // 0=IN, 1=OUT, 2=BOTH

  // Add Symbol form state
  char sym_addr_[8] = "";
  char sym_name_[64] = "";
  char sym_path_[256] = "";

  // Data Areas window state
  char da_start_[8] = "";
  char da_end_[8] = "";
  char da_label_[64] = "";
  int da_type_ = 0;  // 0=BYTES, 1=WORDS, 2=TEXT

  // Disasm Export window state
  char dex_start_[8] = "0000";
  char dex_end_[8] = "FFFF";
  char dex_path_[256] = "";
  bool dex_symbols_ = true;
  bool dex_prefill_pending_ = false;
  std::string dex_status_;
  struct DexPreview {
    std::vector<DisasmExportLine> lines;
    unsigned long start = 0;
    unsigned long end = 0;
    bool symbols = false;
    bool stale = true;
    double made_at = 0;  // ImGui::GetTime()
  };
  DexPreview dex_preview_;
  char dex_mark_start_[8] = "";
  char dex_mark_end_[8] = "";
  int dex_mark_type_ = 0;

  // Recording Controls state
  char rc_wav_path_[256] = "";
  char rc_ym_path_[256] = "";
  char rc_avi_path_[256] = "";
  int rc_avi_quality_ = 85;
  std::string rc_status_;

  // Assembler state
  std::unique_ptr<TextEditor> asm_editor_;
  bool asm_editor_initialized_ = false;
  int asm_prev_cursor_line_ = -1;
  int asm_prev_line_count_ = -1;
  // The editor mirrors g_asm_source (asm_source.h), the host-owned text the
  // IPC 'asm' commands also read and write (beads-cv2.4).
  uint64_t asm_store_generation_ = 0;         // store text the editor holds
  unsigned long long asm_editor_serial_ = 0;  // editor serial last synced
  void asm_pull_source(TextEditor& ed);
  void asm_push_source(TextEditor& ed);
  std::vector<AsmError> asm_errors_;
  std::string asm_status_;
  char asm_path_[256] = "";
  char asm_org_addr_[8] = "4000";
  bool show_asm_reference_ = false;

  void render_registers();
  void render_disassembly();
  void render_disasm_step_controls();
  void render_memory_hex();
  void render_stack();
  void render_breakpoints();
  void render_symbols();
  void render_session_recording();
  void render_gfx_finder();
  void render_silicon_disc();
  void render_asic();
  void render_disc_tools();
  void render_data_areas();
  void render_disasm_export();
  void render_video_state();
  void render_audio_state();
  void render_recording_controls();
  void render_assembler();
  void render_asm_reference();
  void render_drive_sound_lab();
};

extern DevToolsUI g_devtools_ui;
