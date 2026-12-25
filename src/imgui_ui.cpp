#include "imgui_ui.h"

#include <cstdint>

#include "host_chords.h"
#include "host_state.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"

// Speed Test (Run Tier menu): OpenPopup must fire outside the menu's ID
// scope, so the click only raises this and the modal renders post-menu.
namespace {
bool g_speedtest_open = false;
}  // namespace

#include <SDL3/SDL.h>
#include <SDL3/SDL_dialog.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <mutex>
#include <optional>
#include <sstream>
#include <thread>

#include "amdrum.h"
#include "amx_mouse.h"
#include "command_palette.h"
#include "config_location.h"
#include "connect_mode.h"
#include "crtc_types.h"
#include "devtools_ui.h"
#include "disk_format.h"
#include "drive_sounds.h"
#include "drive_status.h"
#include "fileutils.h"
#include "flux_save.h"
#include "hw_views.h"
#include "imgui.h"
#include "imgui_ui_testable.h"
#include "input_sink.h"
#include "ipc_mru.h"  // koncpc_mru_push
#include "joy_key_capture.h"
#include "keyboard.h"
#include "koncepcja.h"
#include "log.h"
#include "m4board.h"
#include "m4board_http.h"
#include "macos_menu.h"  // koncpc_restore_keyboard_focus
#include "media_open.h"
#include "menu_actions.h"
#include "menu_bridge.h"
#include "net_socket.h"
#include "plotter.h"
#include "plotter_view.h"
#include "quit_policy.h"
#include "rom_identify.h"
#include "serial_interface.h"
#include "slotshandler.h"
#include "smartwatch.h"
#include "symbiface.h"
#include "symfile.h"
#include "tape_line_in.h"
#include "ui_symbols.h"
#include "update_ui.h"
#include "updater.h"
#include "video_host.h"
#include "vjoystick_map.h"
#include "vkeyboard_keys.h"
#include "workspace_layout.h"
#include "z80_disassembly.h"
#include "z80_view.h"

extern SDL_Window* mainSDLWindow;
extern t_CPC CPC;
extern t_z80regs z80;
extern t_CRTC CRTC;
extern t_GateArray GateArray;
extern t_PSG PSG;
extern t_drive driveA;
extern t_drive driveB;
extern byte* pbRAM;
extern byte* memmap_ROM[256];
extern bool g_debug;
extern byte bit_values[];
extern byte* pbExpansionROM;
extern byte* pbROMhi;

extern std::vector<byte> pbTapeImage;
extern byte* pbTapeImageEnd;
extern dword dwTapeZeroPulseCycles;
extern std::atomic<dword> dwFrameCountOverall;

// `imgui_state` singleton lives in src/imgui_state.cpp so the symbol is
// present in both MODERN_UI=ON and OFF builds — the core writes telemetry
// into it from headless TUs that don't link imgui_ui.cpp.

namespace {
// The serial card's registers off the board, as the CPC reads them; an idle,
// empty card while no board is built.
Rs232Regs serial_card_regs() {
  Rs232Regs card{};
  card.rr0 = 0x04;  // TX empty, nothing received
  if (subcycle::Machine* mach = subcycle_bridge_machine())
    rs232_peek(mach->rs232_card(), &card);
  return card;
}
}  // namespace

// Forward declarations
namespace {
void imgui_render_menubar();
}  // namespace
namespace {
void imgui_render_topbar();
}  // namespace
namespace {
void render_connect_overlay();
}  // namespace
namespace {
void imgui_render_about();
}  // namespace
namespace {
void imgui_render_devtools();
}  // namespace
namespace {
void imgui_render_memory_tool();
}  // namespace
namespace {
void imgui_render_vjoystick();
}  // namespace

// Height tracking for stacked menubar + topbar + devtools bar
namespace {
float s_menubar_h = 19.0f;  // ImGui main menu bar default height
}  // namespace
namespace {
int s_main_topbar_h = 25;
}  // namespace
namespace {
int s_devtools_bar_h = 0;
}  // namespace
namespace {
ImVec2 s_layout_btn_pos;  // set in topbar, read in layout dropdown
}  // namespace
namespace {
bool s_topbar_height_dirty = false;  // defer SDL_SetWindowSize to after render
}  // namespace
namespace {
int s_statusbar_h = 0;
}  // namespace
namespace {
bool s_bottombar_height_dirty =
    false;  // defer SDL_SetWindowSize to after render
}  // namespace

// Deep-link target for the Settings/Options window.  A Machine-menu item sets
// this, then imgui_render_options() selects the matching tab for exactly one
// frame (via ImGuiTabItemFlags_SetSelected) and resets it back to None so the
// user can click other tabs freely afterward.  Order mirrors the tab bar.
namespace {
enum class OptionsTab : std::uint8_t {
  None = 0,
  General,
  ROMs,
  Video,
  Audio,
  Input,
  M4,
  Serial,
};
}  // namespace
namespace {
OptionsTab s_pending_options_tab = OptionsTab::None;
}  // namespace

// ─────────────────────────────────────────────────
// SDL3 file dialog callback
// ─────────────────────────────────────────────────

namespace {
void apply_dialog_choice(FileDialogAction action, const std::string& path);

void SDLCALL file_dialog_callback(void* userdata, const char* const* filelist,
                                  int /*filter*/) {
  auto action =
      static_cast<FileDialogAction>(reinterpret_cast<intptr_t>(userdata));
  imgui_dialog_closed(filelist, [action](const std::string& path) {
    apply_dialog_choice(action, path);
  });
}

// What the file dialogs that have closed left for the UI thread, in order.
std::mutex s_dialog_mutex;
std::vector<std::function<void()>> s_dialog_results;
}  // namespace

void imgui_dialog_closed(const char* const* filelist,
                         std::function<void(const std::string&)> on_pick) {
  // After the dialog dismisses (whether the user picked a file or
  // cancelled), restore keyboard routing to the emulator.
  //
  // The hard part is OS-level: on macOS SDL_ShowOpenFileDialog runs as
  // an NSOpenPanel sheet attached to the parent NSWindow.  When the
  // sheet dismisses, AppKit doesn't always restore the SDL content view
  // as the window's firstResponder — keystrokes then route to the
  // NSApplication menu bar instead of [SDLContentView keyDown:], so
  // SDL never enqueues a SDL_EVENT_KEY_DOWN.  No ImGui-level gating
  // matters because the event never arrives.  SDL_RaiseWindow calls
  // [window makeKeyAndOrderFront:] which forces firstResponder back to
  // the SDL view.
  //
  // Then in Docked mode also tell the workspace renderer to refocus
  // the CPC Screen panel so cpc_screen_focused becomes true again.
  koncpc_restore_keyboard_focus();  // macOS: Cocoa makeFirstResponder; no-op
                                    // elsewhere
  std::function<void()> pick;
  if (filelist == nullptr) {
    // No list at all means there was no dialog; SDL keeps the reason per
    // thread, so it is read here.
    std::string const why = SDL_GetError();
    LOG_ERROR("File dialog failed: " << why);
#ifdef __linux__
    const char* const hint =
        "\nInstall zenity or xdg-desktop-portal, or drop the file here.";
#else
    const char* const hint = "";
#endif
    imgui_toast_error("Could not open the file dialog: " + why + hint);
  } else if (filelist[0] != nullptr) {  // an empty list: cancelled
    pick = [on_pick = std::move(on_pick), path = std::string(filelist[0])] {
      on_pick(path);
    };
  }
  std::scoped_lock const lock(s_dialog_mutex);
  s_dialog_results.emplace_back([pick = std::move(pick)] {
    imgui_state.request_cpc_screen_focus = true;
    if (pick) pick();
  });
}

void imgui_run_dialog_results() {
  std::vector<std::function<void()>> results;
  {
    std::scoped_lock const lock(s_dialog_mutex);
    results.swap(s_dialog_results);
  }
  for (auto const& result : results) result();
}

// Save a live drive medium to `path` as `fmt`. Under engine=1 the bytes come
// from the sub-cycle FDC's live medium (so engine=1 WRITE DATA / FORMAT are
// never dropped — the driveA/driveB structs they bypass are NOT the source);
// only a legacy engine=0 run (no bridge) falls back to the driveA/driveB struct
// via dsk_save, and flux formats never reach that branch (they are engine=1
// only, gated out of the menu when the bridge is inactive).
namespace {
void save_disk_to(int unit, SaveFormat fmt, const std::string& path,
                  const std::string& fname) {
  std::string err;
  bool ok = false;
  if (subcycle_bridge_active()) {
    ok = flux_save_as(unit, fmt, path, err);
  } else {
    ok = dsk_save(path, unit == 0 ? &driveA : &driveB) == 0;
    if (!ok) err = "write error";
  }
  if (ok) {
    imgui_toast_success("Saved disk " + std::string(unit == 0 ? "A" : "B") +
                        ": " + fname);
  } else {
    imgui_toast_error("Failed to save disk: " + fname +
                      (err.empty() ? "" : " (" + err + ")"));
  }
}
}  // namespace

// Create a blank disc at `path` (Sector or Flux per the New-disk modal) and
// load it into drive A through the normal file_load path, so both the legacy
// struct and the sub-cycle bridge receive it (file_load transcodes .scp/.hfe to
// writable flux for engine=1).
namespace {
void create_new_disk(const std::string& path, const std::string& fname) {
  const DiskBacking backing =
      imgui_state.new_disk_flux ? DiskBacking::Flux : DiskBacking::Sector;
  const std::string err = disk_create_new(path, "data", backing, nullptr);
  if (!err.empty()) {
    imgui_toast_error("Failed to create disk: " + err);
    return;
  }
  if (MediaOpenResult const opened = media_open(MediaKind::DiskA, path);
      opened.ok) {
    imgui_toast_success("New disk in A: " + fname);
  } else {
    imgui_toast_error(opened.message);
  }
}

// Opens `path` and says how it went.
void open_media(MediaKind kind, const std::string& path) {
  MediaOpenResult const opened = media_open(kind, path);
  if (opened.ok) {
    imgui_toast_success(opened.message);
  } else {
    imgui_toast_error(opened.message);
  }
}
}  // namespace

namespace {
void apply_dialog_choice(FileDialogAction action, const std::string& path) {
  int const rom_slot = imgui_state.pending_rom_slot;
  imgui_state.pending_rom_slot = -1;

  std::string const dir = folder_of(path);
  auto fname = std::filesystem::path(path).filename().string();

  switch (action) {
    case FileDialogAction::LoadDiskA:
    case FileDialogAction::LoadDiskA_LED:
      open_media(MediaKind::DiskA, path);
      CPC.current_dsk_path = dir;
      break;
    case FileDialogAction::LoadDiskB:
    case FileDialogAction::LoadDiskB_LED:
      open_media(MediaKind::DiskB, path);
      CPC.current_dsk_path = dir;
      break;
    case FileDialogAction::SaveDiskA:
      save_disk_to(0, SaveFormat::Dsk, path, fname);
      CPC.current_dsk_path = dir;
      break;
    case FileDialogAction::SaveDiskB:
      save_disk_to(1, SaveFormat::Dsk, path, fname);
      CPC.current_dsk_path = dir;
      break;
    case FileDialogAction::SaveDiskA_SCP:
      save_disk_to(0, SaveFormat::Scp, path, fname);
      CPC.current_dsk_path = dir;
      break;
    case FileDialogAction::SaveDiskA_HFE:
      save_disk_to(0, SaveFormat::Hfe, path, fname);
      CPC.current_dsk_path = dir;
      break;
    case FileDialogAction::NewDiskA:
      create_new_disk(path, fname);
      CPC.current_dsk_path = dir;
      break;
    case FileDialogAction::LoadSnapshot:
      open_media(MediaKind::Snapshot, path);
      CPC.current_snap_path = dir;
      break;
    case FileDialogAction::SaveSnapshot:
      if (snapshot_save_alone(path) == 0)
        imgui_toast_success("Snapshot saved: " + fname);
      else
        imgui_toast_error("Failed to save snapshot: " + fname);
      CPC.current_snap_path = dir;
      break;
    case FileDialogAction::LoadTape:
    case FileDialogAction::LoadTape_LED:
      open_media(MediaKind::Tape, path);
      CPC.current_tape_path = dir;
      break;
    case FileDialogAction::LoadCartridge:
      open_media(MediaKind::Cartridge, path);
      CPC.current_cart_path = dir;
      break;
    case FileDialogAction::LoadROM: {
      // Mutates memmap_ROM/rom_file like the IPC `rom load` handler, so hold
      // the same pause lease: the IPC thread's rom handlers and the rebuild
      // are lease-serialized against this, and load_expansion_rom_slot routes
      // the old image's free through cpc_defer_free (beads-nzhe r5).
      CpcPauseLease lease;
      if (!imgui_lease_ready(lease)) break;
      // CPC.rom_file is read when the machine is built, so load the slot now
      // too.
      if (rom_slot >= 0 && rom_slot < MAX_ROM_SLOTS) {
        std::string const previous = CPC.rom_file[rom_slot];
        imgui_state.options_rom_changed.set(static_cast<size_t>(rom_slot));
        CPC.rom_file[rom_slot] = path;
        // A refused file leaves the slot's ROM fitted, so it keeps its name.
        if (load_expansion_rom_slot(rom_slot, path) != 0 ||
            CPC.rom_file[rom_slot].empty()) {
          imgui_toast_error("Not a valid 16K CPC ROM: " + fname);
          CPC.rom_file[rom_slot] = previous;
        } else if (memmap_ROM[rom_slot] == nullptr) {
          imgui_toast_error("Could not load ROM: " + fname);
        } else {
          imgui_toast_success("ROM fitted in slot " + std::to_string(rom_slot) +
                              ": " + fname);
        }
      }
      lease.restore_run_state();
      break;
    }
    case FileDialogAction::SelectM4SDFolder:
      // Settings' Browse button: Apply or Save gives it to the board.
      imgui_state.options_m4_sd_path = path;
      break;
    case FileDialogAction::SavePlotterSVG: {
      PlotExportError err;
      if (plotter_view_export_svg(path, err))
        imgui_toast_success("SVG exported to " + fname);
      else
        imgui_toast_error("Failed to export SVG: " + err.text());
      break;
    }
    default:
      break;
  }

  // Always close the menu after any file dialog completes.
  // For status bar LED actions, show_menu is already false (no-op).
  // For Options sub-dialogs, imgui_close_menu() skips unpause while
  // show_options is still true.
  imgui_close_menu();
  ImGui::SetWindowFocus(nullptr);
}
}  // namespace

void imgui_register_action_commands(CommandPalette& palette) {
  for (const auto& ma : koncpc_menu_actions()) {
    KONCPC_KEYS const action = ma.action;
    if (ma.title[0] == '\0' || koncpc_action_is_scripting_only(action))
      continue;
    palette.register_command(ma.title, "", koncpc_action_shortcut(action),
                             [action]() { koncpc_menu_action(action); });
  }
}

// ─────────────────────────────────────────────────
// Theme setup
// ─────────────────────────────────────────────────

void imgui_apply_theme() {
  ImGuiStyle& style = ImGui::GetStyle();
  style.WindowRounding = 6.0f;
  style.FrameRounding = 4.0f;
  style.GrabRounding = 3.0f;
  style.ScrollbarRounding = 4.0f;
  style.TabRounding = 4.0f;
  style.WindowBorderSize = 1.0f;
  style.FrameBorderSize = 1.0f;  // fields and boxes are near the background
  style.WindowPadding = ImVec2(10, 10);
  style.FramePadding = ImVec2(6, 4);
  style.ItemSpacing = ImVec2(8, 6);

  ImVec4* c = style.Colors;
  // Background: 0x1A1A1E
  c[ImGuiCol_WindowBg] = ImVec4(0.102f, 0.102f, 0.118f, 1.00f);
  c[ImGuiCol_PopupBg] = ImVec4(0.120f, 0.120f, 0.140f, 0.95f);
  c[ImGuiCol_ChildBg] = ImVec4(0.090f, 0.090f, 0.105f, 1.00f);
  // Text: 0xF0F0F0
  c[ImGuiCol_Text] = ImVec4(0.941f, 0.941f, 0.941f, 1.00f);
  c[ImGuiCol_TextDisabled] = ImVec4(0.600f, 0.600f, 0.600f, 1.00f);
  // Accent amber: 0x8A6A10
  c[ImGuiCol_Header] = ImVec4(0.541f, 0.416f, 0.063f, 0.40f);
  c[ImGuiCol_HeaderHovered] = ImVec4(0.541f, 0.416f, 0.063f, 0.60f);
  c[ImGuiCol_HeaderActive] = ImVec4(0.541f, 0.416f, 0.063f, 0.80f);
  c[ImGuiCol_Button] = ImVec4(0.541f, 0.416f, 0.063f, 0.45f);
  c[ImGuiCol_ButtonHovered] = ImVec4(0.600f, 0.480f, 0.100f, 0.70f);
  c[ImGuiCol_ButtonActive] = ImVec4(0.650f, 0.520f, 0.130f, 0.90f);
  // Selection blue: 0x3D5AFE
  c[ImGuiCol_Tab] = ImVec4(0.240f, 0.353f, 0.996f, 0.30f);
  c[ImGuiCol_TabHovered] = ImVec4(0.240f, 0.353f, 0.996f, 0.60f);
  c[ImGuiCol_TabSelected] = ImVec4(0.240f, 0.353f, 0.996f, 0.80f);
  c[ImGuiCol_TabSelectedOverline] = ImVec4(0.240f, 0.353f, 0.996f, 1.00f);
  // Frame/border
  c[ImGuiCol_FrameBg] = ImVec4(0.160f, 0.160f, 0.180f, 1.00f);
  c[ImGuiCol_FrameBgHovered] = ImVec4(0.200f, 0.200f, 0.230f, 1.00f);
  c[ImGuiCol_FrameBgActive] = ImVec4(0.240f, 0.240f, 0.280f, 1.00f);
  c[ImGuiCol_Border] = ImVec4(0.430f, 0.430f, 0.490f, 1.00f);
  c[ImGuiCol_TitleBg] = ImVec4(0.080f, 0.080f, 0.100f, 1.00f);
  c[ImGuiCol_TitleBgActive] = ImVec4(0.120f, 0.120f, 0.150f, 1.00f);
  c[ImGuiCol_ScrollbarBg] = ImVec4(0.080f, 0.080f, 0.100f, 0.60f);
  c[ImGuiCol_ScrollbarGrab] = ImVec4(0.300f, 0.300f, 0.350f, 0.80f);
  c[ImGuiCol_CheckMark] = ImVec4(0.930f, 0.740f, 0.250f, 1.00f);
  c[ImGuiCol_SliderGrab] = ImVec4(0.780f, 0.610f, 0.180f, 1.00f);
  c[ImGuiCol_SliderGrabActive] = ImVec4(0.930f, 0.740f, 0.250f, 1.00f);
  c[ImGuiCol_Separator] = ImVec4(0.300f, 0.300f, 0.350f, 0.50f);

  // When viewports are enabled, platform windows should not have rounded
  // corners
  if (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable) {
    style.WindowRounding = 0.0f;
    c[ImGuiCol_WindowBg].w = 1.0f;
  }
}

void imgui_init_ui() {
  // Merge transport symbol glyphs from system font into default font
  ImGuiIO& io = ImGui::GetIO();
  io.Fonts->AddFontDefault();

  // Prevent accidental dragging of windows by clicking on their body.
  // Only the title bar can be used to move windows.
  io.ConfigWindowsMoveFromTitleBarOnly = true;

#if defined(__APPLE__) || defined(_WIN32)
  // Merge a system symbol font for transport control glyphs (play/stop/eject
  // etc.)
  {
    ImFontConfig merge_cfg;
    merge_cfg.MergeMode = true;
    merge_cfg.PixelSnapH = true;
    static const ImWchar symbol_ranges[] = {
        0x2014, 0x2014,  // — (the update notice)
        0x23CF, 0x23CF,  // ⏏
        0x25A0, 0x25A0,  // ■
        0x25B6, 0x25B6,  // ▶
        0x25C0, 0x25C0,  // ◀
        0,
    };
#ifdef __APPLE__
    io.Fonts->AddFontFromFileTTF("/System/Library/Fonts/Apple Symbols.ttf",
                                 13.0f, &merge_cfg, symbol_ranges);
#elif defined(_WIN32)
    {
      std::filesystem::path fonts_dir = "C:\\Windows\\Fonts";
      if (const char* sys_root = getenv("SystemRoot")) {
        fonts_dir = std::filesystem::path(sys_root) / "Fonts";
      }
      // Try Segoe UI Symbol first, then Segoe UI Emoji, then Arial Unicode MS
      const char* candidates[] = {"seguisym.ttf", "seguiemj.ttf",
                                  "ARIALUNI.TTF"};
      for (const char* name : candidates) {
        auto path = (fonts_dir / name).string();
        if (io.Fonts->AddFontFromFileTTF(path.c_str(), 13.0f, &merge_cfg,
                                         symbol_ranges))
          break;
      }
    }
#endif
  }
#endif
  // Last, so that a system font's version of a symbol wins where there is one.
  ui_symbols_merge(io.Fonts);

  imgui_apply_theme();

  // Register command palette entries from menu actions
  g_command_palette.clear_commands();
  imgui_register_action_commands(g_command_palette);
  // Extra commands
  g_command_palette.register_command("Pause / Resume", "Toggle emulation pause",
                                     "Pause", []() { dbg_run_pause_toggle(); });
  g_command_palette.register_command(
      "Registers", "Show CPU registers", "",
      []() { g_devtools_ui.toggle_window("registers"); });
  g_command_palette.register_command(
      "Disassembly", "Show disassembly view", "",
      []() { g_devtools_ui.toggle_window("disassembly"); });
  g_command_palette.register_command(
      "Memory Hex", "Show memory hex view", "",
      []() { g_devtools_ui.toggle_window("memory_hex"); });
  g_command_palette.register_command("Stack", "Show stack window", "", []() {
    g_devtools_ui.toggle_window("stack");
  });
  g_command_palette.register_command(
      "Breakpoints", "Show breakpoint list", "",
      []() { g_devtools_ui.toggle_window("breakpoints"); });
  g_command_palette.register_command(
      "Symbol Table", "Show symbol table", "",
      []() { g_devtools_ui.toggle_window("symbols"); });
  g_command_palette.register_command(
      "Session Recording", "Show session recording controls", "",
      []() { g_devtools_ui.toggle_window("session_recording"); });
  g_command_palette.register_command(
      "Graphics Finder", "Show graphics finder/tile viewer", "",
      []() { g_devtools_ui.toggle_window("gfx_finder"); });
  g_command_palette.register_command(
      "Silicon Disc", "Show Silicon Disc panel", "",
      []() { g_devtools_ui.toggle_window("silicon_disc"); });
  g_command_palette.register_command(
      "ASIC Registers", "Show ASIC register viewer", "",
      []() { g_devtools_ui.toggle_window("asic"); });
  g_command_palette.register_command(
      "Video State", "Show video hardware state", "",
      []() { g_devtools_ui.toggle_window("video_state"); });
  g_command_palette.register_command(
      "Audio State", "Show audio hardware state", "",
      []() { g_devtools_ui.toggle_window("audio_state"); });
  g_command_palette.register_command(
      "Disc Tools", "Show disc file/sector tools", "",
      []() { g_devtools_ui.toggle_window("disc_tools"); });
  g_command_palette.register_command(
      "Data Areas", "Show data area manager", "",
      []() { g_devtools_ui.toggle_window("data_areas"); });
  g_command_palette.register_command(
      "Disasm Export", "Export disassembly to file", "",
      []() { g_devtools_ui.toggle_window("disasm_export"); });
  g_command_palette.register_command(
      "Recording Controls", "WAV/YM/AVI recording start/stop", "",
      []() { g_devtools_ui.toggle_window("recording_controls"); });
  g_command_palette.register_command(
      "Assembler", "Z80 assembler IDE", "",
      []() { g_devtools_ui.toggle_window("assembler"); });
  g_command_palette.register_command(
      "Drive Sound Lab", "Tune procedural drive/tape sound effects", "",
      []() { g_devtools_ui.toggle_window("drive_sound_lab"); });
  g_command_palette.register_command(
      "Serial Terminal", "Show serial terminal window", "", []() {
        imgui_state.show_serial_terminal = !imgui_state.show_serial_terminal;
      });
  g_command_palette.register_command(
      "Plotter Preview", "HP-GL plotter output preview and SVG export", "",
      []() {
        imgui_state.show_plotter_preview = !imgui_state.show_plotter_preview;
      });
  for (int i = 0; i < koncpc_help_item_count(); ++i) {
    g_command_palette.register_command(koncpc_help_item_label(i), "Help", "",
                                       [i]() { koncpc_help_open(i); });
  }
  imgui_register_update_command(g_command_palette);
}

// ─────────────────────────────────────────────────
// Main dispatcher
// ─────────────────────────────────────────────────

namespace {
// The DevTools toolbar was the focused window when last drawn.
bool s_devtools_bar_focused = false;
}  // namespace

// The windows of the local machine, in the order they are drawn.
namespace {
void imgui_render_local_windows() {
  if (imgui_state.show_menu) imgui_render_menu();
  imgui_render_about();
  if (imgui_state.show_options) imgui_render_options();
  // Settings may have closed during that render, after the slot buttons were
  // drawn; a key pressed next frame must not land on a closed window.
  if (!imgui_state.show_options) g_joy_key_capture.disarm();
  g_joy_key_capture.end_frame();
  if (imgui_state.show_serial_terminal) imgui_render_serial_terminal();
  if (imgui_state.show_plotter_preview) imgui_render_plotter_preview();
  if (imgui_state.show_devtools) imgui_render_devtools();
  if (imgui_state.show_memory_tool) imgui_render_memory_tool();
  if (imgui_state.show_vkeyboard) imgui_render_vkeyboard();
  imgui_render_vjoystick();  // self-gates on show_vjoystick; always ticks so a
                             // closing window can release held matrix bits
  // Phase 2 debug windows (extracted to DevToolsUI)
  g_devtools_ui.render();
  imgui_debugger_shortcuts();
  g_command_palette.render();
}
}  // namespace

void imgui_render_ui() {
  // Reconcile ImGui mouse state with hardware — defense against stuck buttons.
  // Only poll hardware state when ImGui thinks a button is down, to avoid the
  // overhead of SDL_GetGlobalMouseState() every frame (slow on X11).
  {
    ImGuiIO& io = ImGui::GetIO();
    if (io.MouseDown[0] || io.MouseDown[1] || io.MouseDown[2]) {
      SDL_MouseButtonFlags const hw_buttons =
          SDL_GetGlobalMouseState(nullptr, nullptr);
      // SDL button indices: 1=Left, 2=Middle, 3=Right
      // ImGui button indices: 0=Left, 1=Right, 2=Middle
      static const int sdl_button[] = {SDL_BUTTON_LEFT, SDL_BUTTON_RIGHT,
                                       SDL_BUTTON_MIDDLE};
      for (int i = 0; i < 3; i++) {
        bool const hw_down = (hw_buttons & SDL_BUTTON_MASK(sdl_button[i])) != 0;
        if (io.MouseDown[i] && !hw_down) {
          io.MouseDown[i] = false;
        }
      }
    }
  }

  s_devtools_bar_focused = false;  // set again when the toolbar is drawn
  imgui_run_dialog_results();
  // Dockspace host must be rendered before other windows so they can dock into
  // it
  workspace_render_dockspace();
  // TODO(beads-34s): add a small dark host gutter / 1px inner bezel around the
  // emulated CPC screen so it doesn't touch the topbar/status bar. The screen
  // texture/quad is drawn in workspace_render_cpc_screen()
  // (workspace_layout.cpp), which is outside this file's edit scope — handle it
  // there.
  workspace_render_cpc_screen();
  imgui_render_menubar();
  imgui_render_topbar();
  imgui_render_statusbar();
  // A --connect frontend builds no machine: every window the local machine
  // has reads or changes it, so none is drawn, whatever a saved layout left
  // open, except the DevTools that read the core over the wire
  // (beads-3sp.6; later slices bring the rest, beads-3sp.4 to .9).
  if (koncpc_connect_mode()) {
    imgui_render_about();
    koncpc_connect_debug_frame();
    // Their keys go through the input sink, so to the core.
    if (imgui_state.show_vkeyboard) imgui_render_vkeyboard();
    imgui_render_vjoystick();
    if (imgui_state.show_devtools) imgui_render_devtools();
    g_devtools_ui.render();
    imgui_debugger_shortcuts();
    render_connect_overlay();
  } else {
    imgui_render_local_windows();
  }

  // ── Toast notifications ──
  {
    ImGuiIO const& io = ImGui::GetIO();
    float const dt = io.DeltaTime;
    float yOffset = ui_dpi_px(40.0f);  // bottom margin
    float const xMargin = ui_dpi_px(16.0f);
    float const maxWidth = ui_dpi_px(360.0f);

    // Any thread may add a toast (a reset over the text IPC does): age them
    // and take a copy under the lock, then draw the copy (beads-um90).
    static std::vector<ImGuiUIState::Toast> shown;
    imgui_toasts_tick(dt, shown);

    // Render from the bottom of the viewport the user is looking at,
    // stacking upward. With floating DevTools a toast on the main viewport
    // hid behind the debugger or landed on another screen (beads-ar4). The
    // viewport and its draw list are resolved only when there is a toast.
    ImGuiViewport* vp = nullptr;
    ImDrawList* dl = nullptr;
    if (!shown.empty()) {
      ImGuiPlatformIO const& pio = ImGui::GetPlatformIO();
      int const idx = toast_viewport_index(pio.Viewports.Size, [&pio](int i) {
        return (pio.Viewports[i]->Flags & ImGuiViewportFlags_IsFocused) != 0;
      });
      vp = (idx < pio.Viewports.Size) ? pio.Viewports[idx]
                                      : ImGui::GetMainViewport();
      dl = ImGui::GetForegroundDrawList(vp);
    }
    for (int i = static_cast<int>(shown.size()) - 1; i >= 0; --i) {
      auto const& t = shown[i];

      // Fade in/out
      float alpha = 1.0f;
      if (t.timer < ImGuiUIState::TOAST_FADE_TIME)
        alpha = t.timer / ImGuiUIState::TOAST_FADE_TIME;
      float const age = t.initial - t.timer;
      if (age < ImGuiUIState::TOAST_FADE_TIME)
        alpha = std::min(alpha, age / ImGuiUIState::TOAST_FADE_TIME);

      // Colors by level
      ImU32 bgCol, borderCol, textCol;
      switch (t.level) {
        case ImGuiUIState::ToastLevel::Success:
          bgCol = IM_COL32(0x10, 0x30, 0x18, static_cast<int>(210 * alpha));
          borderCol = IM_COL32(0x20, 0x90, 0x40, static_cast<int>(200 * alpha));
          textCol = IM_COL32(0x80, 0xFF, 0x80, static_cast<int>(255 * alpha));
          break;
        case ImGuiUIState::ToastLevel::Error:
          bgCol = IM_COL32(0x30, 0x10, 0x10, static_cast<int>(210 * alpha));
          borderCol = IM_COL32(0x90, 0x20, 0x20, static_cast<int>(200 * alpha));
          textCol = IM_COL32(0xFF, 0x80, 0x80, static_cast<int>(255 * alpha));
          break;
        default:  // Info
          bgCol = IM_COL32(0x18, 0x18, 0x20, static_cast<int>(210 * alpha));
          borderCol = IM_COL32(0x50, 0x50, 0x70, static_cast<int>(200 * alpha));
          textCol = IM_COL32(0xD0, 0xD0, 0xD0, static_cast<int>(255 * alpha));
          break;
      }

      ImVec2 const textSize = ImGui::CalcTextSize(t.message.c_str(), nullptr,
                                                  false, maxWidth - 16.0f);
      float const boxW = textSize.x + 16.0f;
      float const boxH = textSize.y + 12.0f;

      ToastPos const pos =
          toast_pos(vp->WorkPos.x, vp->WorkPos.y, vp->WorkSize.x,
                    vp->WorkSize.y, boxW, boxH, yOffset, xMargin);
      float const x = pos.x;
      float const y = pos.y;

      ImVec2 const p0(x, y);
      ImVec2 const p1(x + boxW, y + boxH);
      dl->AddRectFilled(p0, p1, bgCol, 4.0f);
      dl->AddRect(p0, p1, borderCol, 4.0f);
      dl->AddText(nullptr, 0.0f, ImVec2(x + 8.0f, y + 6.0f), textCol,
                  t.message.c_str(), nullptr, maxWidth - 16.0f);

      yOffset += boxH + 4.0f;
    }
  }

  // --- Quit confirmation popup (rendered here so it works regardless of
  // show_menu) ---
  if (imgui_state.show_quit_confirm) {
    ImGui::OpenPopup("Confirm Quit");
    imgui_state.show_quit_confirm = false;
  }
  if (ImGui::BeginPopupModal("Confirm Quit", nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    // P0: warn about unsaved disk and IDE changes here, since this GUI quit
    // path does not go through the native unsaved-changes guard that the OS
    // window-close path enforces (beads-bgs, beads-nfz8).
    bool const loses_writes = quitLosesWrites();
    if (loses_writes) {
      ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.2f, 1.0f), "%s",
                         koncpc_quit_unsaved_message(
                             driveAltered(), subcycle_bridge_ide_altered())
                             .c_str());
      ImGui::TextUnformatted("Quit anyway? Those changes will be lost.");
    } else {
      ImGui::TextUnformatted("Are you sure you want to quit?");
    }
    ImGui::Spacing();
    bool const cancel =
        ImGui::Button("Cancel", ImVec2(ui_dpi_px(90), ui_dpi_px(0)));
    ImGui::SetItemDefaultFocus();  // focus the safe button by default
    ImGui::SameLine();
    if (ImGui::Button("Quit", ImVec2(ui_dpi_px(90), ui_dpi_px(0)))) {
      // The warning said the changes will be lost: they are.
      if (loses_writes) {
        cleanExitQuitAnyway(0);
      } else {
        cleanExit(0, false);
      }
    }
    if (cancel || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      ImGui::CloseCurrentPopup();
      if (!imgui_state.show_menu && !imgui_state.show_options) {
        cpc_run();
      }
    }
    ImGui::EndPopup();
  }

  // --- New Disk backing-choice modal (Sector vs Flux) ---
  // Backing is chosen at creation because flux you don't keep can't be
  // reconstructed: a Flux disc preserves copy-protection on tracks the CPC
  // never overwrites and can export to real HxC/Gotek hardware.
  if (imgui_state.show_new_disk) {
    ImGui::OpenPopup("New Disk");
    imgui_state.show_new_disk = false;
  }
  if (ImGui::BeginPopupModal("New Disk", nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextUnformatted("Create a blank disc in drive A:");
    ImGui::Spacing();
    // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
    // mutated (out-param/compound-assign/loop/reference)
    int backing = imgui_state.new_disk_flux ? 1 : 0;
    ImGui::RadioButton("Sector  (.dsk)", &backing, 0);
    ImGui::TextDisabled(
        "     Small, universal. No weak-bit / copy-protection capability.");
    ImGui::RadioButton("Flux  (.scp)", &backing, 1);
    ImGui::TextDisabled(
        "     Larger. Preserves copy-protection on tracks you don't "
        "overwrite;");
    ImGui::TextDisabled(
        "     exports to real HxC/Gotek hardware (.hfe) and .scp.");
    imgui_state.new_disk_flux = backing == 1;
    ImGui::Spacing();
    if (ImGui::Button("Create...", ImVec2(ui_dpi_px(100), ui_dpi_px(0)))) {
      ImGui::CloseCurrentPopup();
      koncpc_request_file_dialog(static_cast<int>(FileDialogAction::NewDiskA));
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(ui_dpi_px(100), ui_dpi_px(0))) ||
        ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }

  // Reset devtools bar height when hidden so dockspace reclaims the space
  if (!imgui_state.show_devtools && s_devtools_bar_h != 0) {
    s_devtools_bar_h = 0;
    s_topbar_height_dirty = true;
  }

  // Apply deferred topbar/bottombar resize AFTER all ImGui rendering is
  // complete. Calling SDL_SetWindowSize during the render loop causes macOS to
  // shift window coordinates mid-frame, breaking button click detection.
  //
  // While video_hold_window_size() is active, set_topbar/bottombar update the
  // stored heights but skip SDL_SetWindowSize. Keep the dirty flags set so we
  // retry after the hold expires — and call video_apply_pending_chrome_resize
  // once heights already match (they were applied during the hold).
  if (s_topbar_height_dirty) {
    int const total =
        static_cast<int>(s_menubar_h) + s_main_topbar_h + s_devtools_bar_h;
    if (total != video_get_topbar_height()) {
      video_set_topbar(nullptr, total);
    } else if (!video_window_size_held()) {
      video_apply_pending_chrome_resize();
    }
    if (!video_window_size_held()) {
      s_topbar_height_dirty = false;
    }
  }
  if (s_bottombar_height_dirty) {
    if (s_statusbar_h != video_get_bottombar_height()) {
      video_set_bottombar(s_statusbar_h);
    } else if (!video_window_size_held()) {
      video_apply_pending_chrome_resize();
    }
    if (!video_window_size_held()) {
      s_bottombar_height_dirty = false;
    }
  }
  video_maybe_apply_fit_chrome_preserve();

  // Keyboard routing is handled at the SDL event level in kon_cpc_ja.cpp
  // using imgui_any_keyboard_ui_active() as the single source of truth.
  // No WantCaptureKeyboard override needed here.
}

// ─────────────────────────────────────────────────
// MRU (recent files) helper
// ─────────────────────────────────────────────────

// ─────────────────────────────────────────────────
// Toast notification API
// ─────────────────────────────────────────────────

namespace {
// Guards imgui_state.toasts: imgui_toast() is called from any thread (the
// text IPC's reset, the Z80 thread's media errors), the toasts are drawn on
// the render thread. An unguarded push_back beside the render thread's erase
// tore the deque (beads-um90).
std::mutex g_toast_mutex;
}  // namespace

void imgui_toast(const std::string& message, ImGuiUIState::ToastLevel level) {
  float const duration =
      (level == ImGuiUIState::ToastLevel::Error)
          ? ImGuiUIState::TOAST_DURATION * 1.5f  // errors stay longer
          : ImGuiUIState::TOAST_DURATION;
  std::scoped_lock const lock(g_toast_mutex);
  // Cap queue size
  while (static_cast<int>(imgui_state.toasts.size()) >=
         ImGuiUIState::MAX_TOASTS) {
    imgui_state.toasts.pop_front();
  }
  imgui_state.toasts.push_back({message, level, duration, duration});
}

void imgui_toasts_tick(float dt, std::vector<ImGuiUIState::Toast>& shown) {
  std::scoped_lock const lock(g_toast_mutex);
  for (auto it = imgui_state.toasts.begin(); it != imgui_state.toasts.end();) {
    it->timer -= dt;
    if (it->timer <= 0.0f) {
      it = imgui_state.toasts.erase(it);
    } else {
      ++it;
    }
  }
  shown.assign(imgui_state.toasts.begin(), imgui_state.toasts.end());
}

void imgui_toast_info(const std::string& message) {
  imgui_toast(message, ImGuiUIState::ToastLevel::Info);
}
void imgui_toast_success(const std::string& message) {
  imgui_toast(message, ImGuiUIState::ToastLevel::Success);
}
bool imgui_lease_ready(CpcPauseLease& lease) {
  if (lease.idle()) return true;
  lease.restore_run_state();
  imgui_toast_error(rebuild_failure_text(ERR_Z80_NOT_IDLE, ""));
  return false;
}

void imgui_toast_error(const std::string& message) {
  imgui_toast(message, ImGuiUIState::ToastLevel::Error);
}

// ─────────────────────────────────────────────────
// Keyboard routing: single source of truth
// ─────────────────────────────────────────────────

bool imgui_any_keyboard_ui_active() {
  ImGuiIO const& io = ImGui::GetIO();

  // Modal dialogs and popups always intercept keyboard, even when the CPC
  // screen has focus — otherwise dialogs (quit confirm, options, etc.) are
  // unreachable after the user clicked into the CPC Screen panel.
  if (imgui_state.show_menu || imgui_state.show_options ||
      imgui_state.show_about || imgui_state.show_quit_confirm ||
      imgui_state.show_layout_dropdown || g_command_palette.is_open() ||
      ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup))
    return true;

  // A text-input widget is actively focused — must go to ImGui.
  if (io.WantTextInput) return true;

  // The Virtual Joystick, when it is the focused window, maps the host arrows +
  // space onto the CPC joystick (see imgui_render_vjoystick) — so those keys
  // must be kept away from the CPC keyboard. Only while it is focused (and only
  // then).
  if (imgui_state.vjoystick_focused) return true;

  // In docked mode the CPC Screen window tracks focus explicitly.
  // When it's focused (and no modal/text-input is active), keyboard goes to
  // CPC.
  if (imgui_state.cpc_screen_focused) return false;

  // NOTE: show_devtools / g_devtools_ui.any_window_open() intentionally
  // NOT included. Debugger panels being visible does not block keyboard —
  // the CPC must remain interactive while the debugger is observing.
  // Specific text fields in devtools set WantTextInput when focused.
  return false;
}

// ─────────────────────────────────────────────────
// Debugger keys (F5 / F7 / Shift+F7 / Shift+F11)
// ─────────────────────────────────────────────────

namespace {
bool debugger_has_keyboard() {
  return !ImGui::GetIO().WantTextInput &&
         (s_devtools_bar_focused || g_devtools_ui.has_keyboard_focus());
}
}  // namespace

bool imgui_debugger_takes_key(int f_key, bool shift, bool other_modifier) {
  return debugger_key_for(f_key, shift, other_modifier) != DebuggerKey::None &&
         debugger_has_keyboard();
}

void imgui_debugger_shortcuts() {
  if (!debugger_has_keyboard()) return;
  ImGuiIO const& io = ImGui::GetIO();
  DebuggerKey key = DebuggerKey::None;
  for (int const f : {5, 7, 11}) {
    if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(ImGuiKey_F1 + f - 1),
                            false)) {
      key = debugger_key_for(f, io.KeyShift,
                             io.KeyCtrl || io.KeyAlt || io.KeySuper);
    }
  }
  if (key == DebuggerKey::None) return;

  dbg::IDebugTarget& target = g_devtools_ui.debug_target();
  const char* refused = nullptr;
  // Another client controls the remote core.
  if (!target.can_control(refused)) return;
  // The machine is paused for most of a step walk, but its worker is driving
  // it: only Pause is allowed until the walk ends, as on the buttons.
  bool const can_step = target.stopped() && !target.step_running();
  if (!can_step) {
    if (key == DebuggerKey::RunPause) target.pause();
    return;
  }
  switch (key) {
    case DebuggerKey::RunPause:
      target.run();
      break;
    case DebuggerKey::StepIn:
      target.step_in();
      break;
    case DebuggerKey::StepOver:
      target.step_over();
      break;
    case DebuggerKey::StepOut:
      target.step_out();
      break;
    case DebuggerKey::None:
      break;
  }
}

// ─────────────────────────────────────────────────
// Helper: close menu and resume emulation
// ─────────────────────────────────────────────────

void imgui_open_menu() {
  // The one true "enter pause" path, shared by F1, the topbar Pause button and
  // the native-menu pause: open the pause/session overlay AND pause the
  // emulator (so the topbar swaps the FPS readout for "PAUSED").
  imgui_state.show_menu = true;
  imgui_state.menu_just_opened = true;
  cpc_pause();
}

void imgui_close_menu() {
  imgui_state.show_menu = false;
  // Don't clear show_options/show_about/show_quit_confirm here —
  // they may have just been set by the menu action that triggered
  // imgui_close_menu(). Each dialog is responsible for clearing its own flag on
  // close. Only unpause if no dialog is keeping the emulator paused.
  //
  // cpc_run(), here and wherever the user's gesture means "run the machine"
  // (Resume, the DevTools Run, a dialog closing): a bare cpc_resume() does
  // nothing while another actor holds a pause lease, and the gesture was
  // lost with the machine left paused (beads-jlbg).
  if (!imgui_state.show_options && !imgui_state.show_quit_confirm) {
    cpc_run();
  }
}

// tape_scan_blocks() moved to src/tape.cpp (declaration in tape.h) so the
// headless build can call it without linking the modern UI.

// ─────────────────────────────────────────────────
// Main Menu Bar
// ─────────────────────────────────────────────────

// Render one ImGui menu item for an action, pulling its canonical label,
// derived shortcut hint and live checkmark from the single source of truth, and
// routing the click through the one koncpc_menu_action() sink.  Every
// emulator-command menu item should go through here so labels/shortcuts can
// never drift.
namespace {
// Whether a menu made only of these actions offers any of them: the shared
// availability list (connect_mode.h), so a --connect frontend opens the menus
// that hold something it can do.
bool any_action_available(std::initializer_list<KONCPC_KEYS> actions) {
  for (KONCPC_KEYS const action : actions) {
    if (koncpc_action_available(action)) return true;
  }
  return false;
}

bool RenderMenuItem(KONCPC_KEYS action, bool enabled = true) {
  const MenuAction* meta = koncpc_find_action(action);
  if (meta == nullptr) return false;
  std::string const sc = koncpc_action_shortcut(action);
  const char* shortcut = sc.empty() ? nullptr : sc.c_str();
  bool const clicked = ImGui::MenuItem(
      meta->title, shortcut, meta->toggle && koncpc_action_is_active(action),
      enabled && koncpc_action_available(action));
  if (clicked) koncpc_menu_action(action);
  return clicked;
}
}  // namespace

// Shared debugger step actions, so the DevTools toolbar buttons, the
// Disassembly window's menu bar and the keyboard shortcuts invoke identical
// behavior (beads-fa5, beads-4i4).
void dbg_step_in() {
  if (subcycle_bridge_active()) {
    cpc_pause();
    z80_step_instruction();
    return;
  }
  z80.step_in = 1;
  cpc_resume();
}

bool dbg_machine_stopped() { return cpc_announced_stopped(); }

void dbg_run_pause_toggle() {
  if (dbg_machine_stopped()) {
    cpc_run();
  } else {
    cpc_pause();
  }
}

namespace {
// Which GUI command asked for a bounded walk. Defined here rather than with
// the worker below because a scoped enum's enumerators are unusable until the
// definition is seen, and dbg_step_over() names them.
enum class StepWalkAction : std::uint8_t { StepOut, StepOver, RunToHere };

// Both defined with the step-walk worker below.
void dispatch_run_to(StepWalkAction action, word target);
void dispatch_step_walk(StepWalkAction action,
                        std::function<Z80StepOutResult()> walk);
}  // namespace

void dbg_step_over() {
  if (!subcycle_bridge_active()) {
    set_osd_message("Step Over needs a running machine", 3000);
    return;
  }
  // A lease, not a bare cpc_pause(): this reads PC, classifies it and may step
  // the machine, all from the render thread, so the Z80 thread must actually
  // be idle first -- cpc_pause() only sets the flag.
  word pc = 0;
  Z80StepClass cls;
  {
    CpcPauseLease lease;
    if (!imgui_lease_ready(lease)) return;
    pc = z80.PC.w.l;
    cls = z80_classify_at(pc);
    if (!cls.is_call && !cls.is_rst) {
      z80_step_instruction();
      lease.release_stopped();
      return;
    }
    if (cls.is_rst) {
      // NOT pc+len. The CPC firmware restarts (08/10/18/28) carry inline
      // operands and resume past them, so an ephemeral at pc+1 sits on a data
      // byte that is never fetched as an instruction and never fires. Step
      // into the vector; the walk below finishes the frame it opened.
      z80_step_instruction();
    }
    // A step is a stop somebody asked for. The walk below runs the machine
    // under its own control.
    lease.release_stopped();
  }
  if (cls.is_rst) {
    dispatch_step_walk(StepWalkAction::StepOver,
                       []() { return z80_step_out_finish(5000); });
    return;
  }
  // A real CALL returns to pc+len. Bounded, like every sibling path: the old
  // fire-and-forget resume had no deadline at all, so a callee that never
  // returned left the toolbar disabled indefinitely with a stale ephemeral
  // still armed.
  dispatch_run_to(StepWalkAction::StepOver, static_cast<word>(pc + cls.length));
}
// The bounded step walks (z80_step_out_finish, z80_run_until_ephemeral) block
// on 1ms-polled cpc_resume()/cpc_pause_if_epoch() loops for up to their
// deadline -- exactly what the IPC handlers do from the server thread. Running
// one on the render thread froze the whole GUI (no SDL_PumpEvents) for however
// long it took. So every GUI action that needs a bounded walk dispatches it to
// a short-lived worker and polls the result once per frame at the toolbar,
// matching the pattern IPC already established.
namespace {
std::atomic<bool> g_step_walk_running{false};
// Outcome of the last walk, or -1 for "nothing to report". An int because the
// walk can end unfinished for two different reasons and the toast must not
// call a stall a timeout.
constexpr int kStepWalkNoOutcome = -1;
std::atomic<int> g_step_walk_outcome{kStepWalkNoOutcome};
std::atomic<StepWalkAction> g_step_walk_action{StepWalkAction::StepOut};
// Upper bound on waiting for the Z80 thread to go idle before dispatching.
// Generous (a frame is 20ms); the point is that the render thread cannot hang.
constexpr int kStepWalkIdleWaitMs = 1000;
std::thread g_step_walk_thread;
}  // namespace

bool dbg_step_walk_running() {
  return g_step_walk_running.load(std::memory_order_acquire);
}

void dbg_step_walk_await_shutdown() {
  if (g_step_walk_thread.joinable()) g_step_walk_thread.join();
}

namespace {
// Run `walk` off the render thread, tagging the result with the action that
// asked for it so the toast names the right command.
void dispatch_step_walk(StepWalkAction action,
                        std::function<Z80StepOutResult()> walk) {
  if (g_step_walk_running.exchange(true, std::memory_order_acq_rel)) {
    return;  // a walk is already in flight; ignore the repeated click/shortcut
  }
  // Pause, then wait for the Z80 thread to go idle with a SHORT bound. A
  // plain CpcPauseLease waits up to kCpcIdleTimeoutMs, and this runs on the
  // render thread -- a long wait here would freeze the GUI, which is the
  // exact failure this worker exists to prevent.
  {
    CpcPauseLease lease(CpcPauseLeaseMode::PauseOnly);
    bool const idle = cpc_wait_until_idle(kStepWalkIdleWaitMs);
    lease.release_stopped();  // stopped either way, as before
    if (!idle) {
      g_step_walk_running.store(false, std::memory_order_release);
      set_osd_message("Z80 thread is not responding", 3000);
      return;
    }
  }
  // The previous run already flipped g_step_walk_running back to false before
  // this exchange could succeed, so this join cannot block.
  if (g_step_walk_thread.joinable()) g_step_walk_thread.join();
  g_step_walk_action.store(action, std::memory_order_release);
  try {
    g_step_walk_thread = std::thread([walk = std::move(walk)]() {
      Z80StepOutResult result = Z80StepOutResult::Stalled;
      try {
        result = walk();
      } catch (const std::exception& e) {
        // A worker that throws would otherwise call std::terminate and take the
        // emulator with it, and leave the running flag latched so the whole
        // step toolbar stays dead.
        LOG_ERROR("step walk failed: " << e.what());
      }
      // set_osd_message() touches render-thread-owned state (the toast queue);
      // only the outcome code crosses threads, and the render thread reads it
      // and calls set_osd_message() itself when it polls.
      g_step_walk_outcome.store(static_cast<int>(result),
                                std::memory_order_release);
      g_step_walk_running.store(false, std::memory_order_release);
    });
  } catch (...) {
    // std::thread construction can throw (resource exhaustion). Without this
    // the running flag stays latched true and the whole step toolbar is dead
    // for the rest of the session.
    g_step_walk_running.store(false, std::memory_order_release);
    set_osd_message("Could not start the step worker", 3000);
  }
}

// Run to `target` at full speed, bounded, off the render thread. Shared by
// Step Over's CALL skip and the disassembly view's "Run to here".
void dispatch_run_to(StepWalkAction action, word target) {
  dispatch_step_walk(action, [target]() {
    auto const deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(5000);
    switch (z80_run_until_ephemeral(target, deadline)) {
      case Z80RunUntilResult::Landed:
        return Z80StepOutResult::Done;
      case Z80RunUntilResult::OtherBreak:
        return Z80StepOutResult::BreakpointHit;
      case Z80RunUntilResult::Timeout:
        return Z80StepOutResult::Timeout;
      case Z80RunUntilResult::Stalled:
        return Z80StepOutResult::Stalled;
      case Z80RunUntilResult::Aborted:  // no predicate passed: unreachable
        return Z80StepOutResult::Stalled;
    }
    return Z80StepOutResult::Timeout;
  });
}

}  // namespace

// Public entry so the disassembly view's "Run to here" shares this bounded,
// off-render-thread path instead of its own fire-and-forget resume.
void dbg_run_to_address(word target) {
  if (!subcycle_bridge_active()) {
    set_osd_message("Run to here needs a running machine", 3000);
    return;
  }
  dispatch_run_to(StepWalkAction::RunToHere, target);
}

void dbg_step_out() {
  if (!subcycle_bridge_active()) {
    // No sub-cycle machine (the legacy interpreter is gone, so this is only
    // reachable before the board is up): there is nothing to step out of.
    set_osd_message("Step Out needs a running machine", 3000);
    return;
  }
  dispatch_step_walk(StepWalkAction::StepOut,
                     []() { return z80_step_out_finish(5000); });
}

// Report how the last walk ended, once. Called by every surface that draws
// the step group, so a walk started from the Disassembly window still gets
// its toast when the DevTools toolbar is not on screen.
void dbg_step_walk_poll_outcome() {
  if (g_step_walk_running.load(std::memory_order_acquire)) return;
  int const outcome = g_step_walk_outcome.exchange(kStepWalkNoOutcome,
                                                   std::memory_order_acq_rel);
  if (outcome == kStepWalkNoOutcome) return;
  // Name the command the user actually invoked: Step Over on an RST runs the
  // same walk, and reporting that as "Step Out" is simply wrong.
  char const* what = "Step Out";
  switch (g_step_walk_action.load(std::memory_order_acquire)) {
    case StepWalkAction::StepOver:
      what = "Step Over";
      break;
    case StepWalkAction::RunToHere:
      what = "Run to here";
      break;
    case StepWalkAction::StepOut:
      break;
  }
  if (outcome == static_cast<int>(Z80StepOutResult::Timeout)) {
    set_osd_message(std::string(what) + " timed out", 3000);
  } else if (outcome == static_cast<int>(Z80StepOutResult::Stalled)) {
    set_osd_message(std::string(what) + ": this never returns", 3000);
  }
}

// Apply a window-scale choice (0 = Fit window, 1..4 = 1x/1.5x/2x/3x): set
// CPC.scr_scale and resize the SDL window to match.  Shared by the Settings
// Video tab's Scale combo and the View > Scale menu so the two can't drift.
namespace {
void apply_scr_scale(int scale_idx) {
  if (scale_idx < 0 || scale_idx > 4) scale_idx = 0;
  CPC.scr_scale = scale_idx;
  // Fit mode has no derived size.  A fixed scale resizes to the geometry
  // video_derived_window_size() computes — doubled-scanline surface, CRT
  // aspect flag, live chrome — the one formula the reinit and launch paths use,
  // so the picker cannot drift from them again (its own copy sized from the
  // undoubled 270px height: a half-height window with scr_crt_aspect off).
  int w = 0;
  int h = 0;
  if (mainSDLWindow && video_derived_window_size(w, h)) {
    SDL_SetWindowSize(mainSDLWindow, w, h);
  }
}
}  // namespace

// ─────────────────────────────────────────────────
// Shared menu bridge (menu_bridge.h) — single source for the NON-KONCPC menu
// items consumed by BOTH the in-window ImGui bar and the native macOS bar.
// ─────────────────────────────────────────────────

// NOLINTNEXTLINE(misc-use-internal-linkage): external API consumed by other
// translation units/tests; internal linkage would break the link
const std::vector<SettingsTabItem>& koncpc_settings_tab_items() {
  // Order + separators mirror the Machine menu in the taxonomy.
  static std::vector<SettingsTabItem> const items = {
      {"System...", static_cast<int>(OptionsTab::General), false},
      {"ROMs...", static_cast<int>(OptionsTab::ROMs), false},
      {"Video...", static_cast<int>(OptionsTab::Video), false},
      {"Audio...", static_cast<int>(OptionsTab::Audio), false},
      {"Input Mapping...", static_cast<int>(OptionsTab::Input), false},
      {"M4 Board...", static_cast<int>(OptionsTab::M4), true},
      {"Serial Interface...", static_cast<int>(OptionsTab::Serial), false},
  };
  return items;
}

// NOLINTNEXTLINE(misc-use-internal-linkage): external API consumed by other
// translation units/tests; internal linkage would break the link
const std::vector<WindowMenuItem>& koncpc_window_menu_items() {
  // 3 specials + the 17 devtools windows, grouped exactly like the in-window
  // Window menu (separator_before reproduces the section breaks).
  static std::vector<WindowMenuItem> const items = {
      {"Virtual Keyboard", "$vkbd", false},
      {"Virtual Joystick", "$vjoy", false},
      {"Serial Terminal", "$serial", false},
      {"Plotter Preview", "$plotter", false},
      // Debug Windows
      {"Registers", "registers", true},
      {"Disassembly", "disassembly", false},
      {"Memory Hex", "memory_hex", false},
      {"Stack", "stack", false},
      {"Breakpoints", "breakpoints", false},
      {"Symbols", "symbols", false},
      {"Assembler", "assembler", false},
      // Hardware
      {"Video State", "video_state", true},
      {"Audio State", "audio_state", false},
      {"Drive Sound Lab", "drive_sound_lab", false},
      {"ASIC Registers", "asic", false},
      {"Silicon Disc", "silicon_disc", false},
      {"Disc Tools", "disc_tools", false},
      // Analysis
      {"GFX Finder", "gfx_finder", true},
      {"Data Areas", "data_areas", false},
      {"Disasm Export", "disasm_export", false},
      // Recording
      {"Session Recording", "session_recording", true},
      {"Recording Controls", "recording_controls", false},
  };
  return items;
}

// NOLINTNEXTLINE(misc-use-internal-linkage): external API consumed by other
// translation units/tests; internal linkage would break the link
const std::vector<const char*>& koncpc_scale_labels() {
  static std::vector<const char*> const labels = {"Fit window", "1x", "1.5x",
                                                  "2x", "3x"};
  return labels;
}

extern "C" void koncpc_show_about_dialog() { imgui_state.show_about = true; }

extern "C" void koncpc_open_settings_tab(int tab) {
  imgui_state.show_options = true;
  s_pending_options_tab = static_cast<OptionsTab>(tab);
}

namespace {
struct HelpItem {
  const char* label;
  const char* url;  // nullptr: the shortcuts window
};
constexpr HelpItem kHelpItems[] = {
    {"User Manual", "https://koncepcja.link/koncepcja_manual.html"},
    {"Keyboard Shortcuts...", nullptr},
};
}  // namespace

extern "C" int koncpc_help_item_count() { return IM_ARRAYSIZE(kHelpItems); }
extern "C" const char* koncpc_help_item_label(int i) {
  return i >= 0 && i < IM_ARRAYSIZE(kHelpItems) ? kHelpItems[i].label : "";
}
extern "C" void koncpc_help_open(int i) {
  if (i < 0 || i >= IM_ARRAYSIZE(kHelpItems)) return;
  if (kHelpItems[i].url == nullptr) {
    imgui_state.show_shortcuts = true;
  } else if (!SDL_OpenURL(kHelpItems[i].url)) {
    imgui_toast_error(std::string("Could not open the browser. The manual: ") +
                      kHelpItems[i].url);
  }
}

extern "C" void koncpc_open_command_palette() { g_command_palette.open(); }

extern "C" void koncpc_request_file_dialog(int action) {
  // Single source for the per-action filters + default paths.  Same callback
  // (which restores keyboard focus) used by every loader/saver.
  auto fda = static_cast<FileDialogAction>(action);
  // NOLINTNEXTLINE(performance-no-int-to-ptr): intentional integer/pointer
  // reinterpret for hardware/opaque handles
  auto ud = reinterpret_cast<void*>(static_cast<intptr_t>(action));
  switch (fda) {
    case FileDialogAction::LoadDiskA: {
      static const SDL_DialogFileFilter f[] = {
          {"Disk Images", "dsk;ipf;raw;scp;hfe;a2r;zip"}};
      SDL_ShowOpenFileDialog(file_dialog_callback, ud, mainSDLWindow, f, 1,
                             dialog_folder(CPC.current_dsk_path).c_str(),
                             false);
      break;
    }
    case FileDialogAction::LoadDiskB: {
      // No flux formats (scp/hfe/a2r) here on purpose: flux capture is
      // drive-A-only (side-0/drive-A FDC seam) — see drive_extensions() in
      // slotshandler.cpp, which the loader enforces.
      static const SDL_DialogFileFilter f[] = {
          {"Disk Images", "dsk;ipf;raw;zip"}};
      SDL_ShowOpenFileDialog(file_dialog_callback, ud, mainSDLWindow, f, 1,
                             dialog_folder(CPC.current_dsk_path).c_str(),
                             false);
      break;
    }
    case FileDialogAction::SaveDiskA: {
      static const SDL_DialogFileFilter f[] = {{"Disk Images", "dsk"}};
      SDL_ShowSaveFileDialog(file_dialog_callback, ud, mainSDLWindow, f, 1,
                             dialog_folder(CPC.current_dsk_path).c_str());
      break;
    }
    case FileDialogAction::SaveDiskB: {
      static const SDL_DialogFileFilter f[] = {{"Disk Images", "dsk"}};
      SDL_ShowSaveFileDialog(file_dialog_callback, ud, mainSDLWindow, f, 1,
                             dialog_folder(CPC.current_dsk_path).c_str());
      break;
    }
    case FileDialogAction::SaveDiskA_SCP: {
      static const SDL_DialogFileFilter f[] = {{"SuperCard Pro flux", "scp"}};
      SDL_ShowSaveFileDialog(file_dialog_callback, ud, mainSDLWindow, f, 1,
                             dialog_folder(CPC.current_dsk_path).c_str());
      break;
    }
    case FileDialogAction::SaveDiskA_HFE: {
      static const SDL_DialogFileFilter f[] = {{"HxC / Gotek flux", "hfe"}};
      SDL_ShowSaveFileDialog(file_dialog_callback, ud, mainSDLWindow, f, 1,
                             dialog_folder(CPC.current_dsk_path).c_str());
      break;
    }
    case FileDialogAction::NewDiskA: {
      // Filter (and so the default extension) tracks the chosen backing: a
      // Flux disc is written as .scp, a Sector disc as .dsk.
      static const SDL_DialogFileFilter dsk_f[] = {{"Disk Images", "dsk"}};
      static const SDL_DialogFileFilter scp_f[] = {
          {"SuperCard Pro flux", "scp"}};
      const SDL_DialogFileFilter* f = imgui_state.new_disk_flux ? scp_f : dsk_f;
      SDL_ShowSaveFileDialog(file_dialog_callback, ud, mainSDLWindow, f, 1,
                             dialog_folder(CPC.current_dsk_path).c_str());
      break;
    }
    case FileDialogAction::LoadTape: {
      static const SDL_DialogFileFilter f[] = {{"Tape Images", "cdt;voc;zip"}};
      SDL_ShowOpenFileDialog(file_dialog_callback, ud, mainSDLWindow, f, 1,
                             dialog_folder(CPC.current_tape_path).c_str(),
                             false);
      break;
    }
    case FileDialogAction::LoadCartridge: {
      static const SDL_DialogFileFilter f[] = {{"Cartridges", "cpr;xpr;zip"}};
      SDL_ShowOpenFileDialog(file_dialog_callback, ud, mainSDLWindow, f, 1,
                             dialog_folder(CPC.current_cart_path).c_str(),
                             false);
      break;
    }
    case FileDialogAction::LoadSnapshot: {
      static const SDL_DialogFileFilter f[] = {{"Snapshots", "sna;zip"}};
      SDL_ShowOpenFileDialog(file_dialog_callback, ud, mainSDLWindow, f, 1,
                             dialog_folder(CPC.current_snap_path).c_str(),
                             false);
      break;
    }
    case FileDialogAction::SaveSnapshot: {
      static const SDL_DialogFileFilter f[] = {{"Snapshots", "sna"}};
      SDL_ShowSaveFileDialog(file_dialog_callback, ud, mainSDLWindow, f, 1,
                             dialog_folder(CPC.current_snap_path).c_str());
      break;
    }
    default:
      break;
  }
}

extern "C" void koncpc_window_toggle(const char* key) {
  if (key == nullptr) return;
  if (strcmp(key, "$vkbd") == 0) {
    imgui_state.show_vkeyboard = !imgui_state.show_vkeyboard;
  } else if (strcmp(key, "$vjoy") == 0) {
    imgui_state.show_vjoystick = !imgui_state.show_vjoystick;
  } else if (strcmp(key, "$serial") == 0) {
    imgui_state.show_serial_terminal = !imgui_state.show_serial_terminal;
  } else if (strcmp(key, "$plotter") == 0) {
    imgui_state.show_plotter_preview = !imgui_state.show_plotter_preview;
  } else {
    g_devtools_ui.toggle_window(key);
  }
}

extern "C" bool koncpc_window_is_open(const char* key) {
  if (key == nullptr) return false;
  if (strcmp(key, "$vkbd") == 0) return imgui_state.show_vkeyboard;
  if (strcmp(key, "$vjoy") == 0) return imgui_state.show_vjoystick;
  if (strcmp(key, "$serial") == 0) return imgui_state.show_serial_terminal;
  if (strcmp(key, "$plotter") == 0) return imgui_state.show_plotter_preview;
  bool const* p = g_devtools_ui.window_ptr(key);
  return p != nullptr && *p;
}

extern "C" void koncpc_set_scale(int idx) { apply_scr_scale(idx); }
extern "C" int koncpc_current_scale() { return CPC.scr_scale; }

extern "C" void koncpc_set_renderer(int plugin_idx) {
  // An out-of-range index must not become scr_style (it is unsigned): a
  // huge wrapped value would index nowhere and crash the plugin flip.
  if (plugin_idx < 0 ||
      plugin_idx >= static_cast<int>(video_plugin_list.size()))
    return;
  CPC.scr_style = plugin_idx;
  CPC.style_fallback.chosen();
  imgui_state.video_reinit_pending = true;
}
extern "C" int koncpc_current_renderer() {
  return static_cast<int>(CPC.scr_style);
}

extern "C" int koncpc_renderer_count() {
  return static_cast<int>(video_plugin_list.size());
}
extern "C" const char* koncpc_renderer_name(int i) {
  if (i < 0 || i >= static_cast<int>(video_plugin_list.size())) return "";
  return video_plugin_list[i].name;
}
extern "C" bool koncpc_renderer_hidden(int i) {
  if (i < 0 || i >= static_cast<int>(video_plugin_list.size())) return true;
  return video_plugin_list[i].hidden;
}
extern "C" const char* koncpc_renderer_group(int i) {
  // Single source for the GPU/CPU grouping used by both menu bars.
  if (i < 0 || i >= static_cast<int>(video_plugin_list.size())) return "";
  const char* name = video_plugin_list[i].name;
  if (strncmp(name, "CRT", 3) == 0) return "GPU — CRT Shaders";
  if (strcmp(name, "Direct") == 0 || strcmp(name, "Direct (SDL)") == 0 ||
      strcmp(name, "OpenGL scaling") == 0)
    return "GPU — Direct";
  return "CPU — Software Scalers";
}

namespace {
void imgui_render_menubar() {
  if (!ImGui::BeginMainMenuBar()) return;

  float const h = ImGui::GetWindowSize().y;
  if (h != s_menubar_h) {
    s_menubar_h = h;
    s_topbar_height_dirty = true;
  }

  // A --connect frontend builds no machine: the menus that act on one are
  // off until the slices that send them to the core (beads-3sp.4 to .6).
  bool const local = !koncpc_connect_mode();

  // ── konCePCja ──
  if (ImGui::BeginMenu("konCePCja")) {
    if (ImGui::MenuItem("About konCePCja")) {
      koncpc_show_about_dialog();
    }
    if (ImGui::MenuItem("Settings...", nullptr, false, local)) {
      koncpc_open_settings_tab(static_cast<int>(OptionsTab::General));
    }
    ImGui::Separator();
    RenderMenuItem(KONCPC_EXIT);
    ImGui::EndMenu();
  }

  // ── Machine ── deep-links straight to a Settings tab + Reset.  Each item
  // opens the Options window and asks it to select that tab for one frame.
  // The tab list is single-sourced via koncpc_settings_tab_items().
  if (ImGui::BeginMenu("Machine", local)) {
    for (const SettingsTabItem& it : koncpc_settings_tab_items()) {
      if (it.separator_before) ImGui::Separator();
      if (ImGui::MenuItem(it.label)) {
        koncpc_open_settings_tab(it.tab);
      }
    }
    ImGui::Separator();
    if (subcycle_bridge_active() && ImGui::BeginMenu("Run Tier")) {
      ImGui::TextDisabled(
          "All tiers give identical results — they differ in\n"
          "simulation granularity (speed vs. chip-level visibility).");
      ImGui::Separator();
      const bool pinned = subcycle_bridge_tier_env_pinned() != 0;
      const BridgeTierPolicy pol = subcycle_bridge_tier_policy();
      auto tier_item = [&](const char* label, BridgeTierPolicy p,
                           const char* tip) {
        if (ImGui::MenuItem(label, nullptr, pol == p, !pinned))
          subcycle_bridge_set_tier_policy(p);
        ImGui::SetItemTooltip("%s", tip);
      };
      tier_item("Automatic — fastest, drops in for the debugger (recommended)",
                BridgeTierPolicy::Auto,
                "Runs Performance, switching to Balanced for as long as any\n"
                "breakpoint or watchpoint is set — the debugger steps at\n"
                "cycle level. Switches back when the last one clears.");
      tier_item("Performance — instruction-stepped (fast)",
                BridgeTierPolicy::Fast,
                "Instruction-granularity catch-up scheduling over the same\n"
                "chips — the fastest tier; byte-identical at every frame.");
      tier_item("Balanced — cycle-stepped, event-driven",
                BridgeTierPolicy::Wake,
                "Every chip stepped per clock cycle, skipping cycles where a\n"
                "chip provably sleeps. The debugger's tier.");
      tier_item("Microscope", BridgeTierPolicy::Soldered,
                "Every chip stepped on every master cycle of the fixed board\n"
                "— full pin-level bus truth for scopes and pin watches.");
      tier_item("Microscope, socketed chips", BridgeTierPolicy::Faithful,
                "The same per-master-cycle stepping, but through pluggable\n"
                "chip sockets — slowest; accepts any board composition.");
      ImGui::Separator();
      if (ImGui::MenuItem("Speed Test  (~5 s)")) {
        subcycle_bridge_bench_request();
        g_speedtest_open = true;
      }
      ImGui::SetItemTooltip(
          "Measures each tier's top speed on the LIVE machine state.\n"
          "The program and its discs are put back after every sample, and\n"
          "nothing it sends out reaches your files; it runs on, slower,\n"
          "until the test is done.");
      ImGui::Separator();
      ImGui::TextDisabled("Running: %s%s",
                          subcycle_bridge_effective_tier_label(),
                          pinned ? " (pinned by env)" : "");
      ImGui::EndMenu();
    }
    RenderMenuItem(KONCPC_RESET);
    ImGui::EndMenu();
  }

  if (g_speedtest_open) {
    ImGui::OpenPopup("Speed Test");
    g_speedtest_open = false;
  }
  if (ImGui::BeginPopupModal("Speed Test", nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    static const char* const kTierNames[4] = {
        "Performance", "Balanced", "Microscope", "Microscope, socketed chips"};
    const int running = subcycle_bridge_bench_running();
    if (ImGui::BeginTable("speedtest", 3)) {
      for (int t = 0; t < 4; ++t) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(kTierNames[t]);
        const int fps = subcycle_bridge_bench_fps(t);
        ImGui::TableNextColumn();
        if (fps >= 0)
          ImGui::Text("up to ~%d FPS", fps);
        else if (t == running)
          ImGui::TextUnformatted("testing...");
        else
          ImGui::TextDisabled("-");
        ImGui::TableNextColumn();
        if (fps >= 0) ImGui::Text("%.0fx realtime", fps / 50.0);
      }
      ImGui::EndTable();
    }
    ImGui::Separator();
    const char* state = "Done. Measured on live machine state.";
    if (subcycle_bridge_bench_waiting())
      state = "Waiting for the emulation (paused, or an M4 download)...";
    else if (running >= 0)
      state = "Measuring - the emulation keeps running...";
    ImGui::TextDisabled("%s", state);
    if (ImGui::Button("Close")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }

  // ── Edit ──
  if (ImGui::BeginMenu("Edit", any_action_available({KONCPC_PASTE}))) {
    RenderMenuItem(KONCPC_PASTE);
    ImGui::EndMenu();
  }

  // ── Media ── (loaders/savers single-sourced via koncpc_request_file_dialog)
  if (ImGui::BeginMenu("Media", local)) {
    if (ImGui::MenuItem("Load Disk A...",
                        host_chord_label(HostChord::OpenDisk).c_str())) {
      koncpc_request_file_dialog(static_cast<int>(FileDialogAction::LoadDiskA));
    }
    if (ImGui::MenuItem("Load Disk B...")) {
      koncpc_request_file_dialog(static_cast<int>(FileDialogAction::LoadDiskB));
    }
    if (ImGui::MenuItem("New Disk...")) {
      imgui_state.show_new_disk = true;
    }
    // Save-As: the format picker's options track the drive's live backing,
    // read from the FDC medium — the only thing that knows whether a disc is
    // sector- or flux-backed.
    const FluxSaveCaps caps_a = flux_save_caps(0);
    const FluxSaveCaps caps_b = flux_save_caps(1);
    const bool a_dsk = caps_a.can_dsk;
    const bool b_dsk = caps_b.can_dsk;
    if (ImGui::BeginMenu("Save Disk A", a_dsk || caps_a.can_scp)) {
      if (ImGui::MenuItem("As .dsk...", nullptr, false, a_dsk)) {
        koncpc_request_file_dialog(
            static_cast<int>(FileDialogAction::SaveDiskA));
      }
      if (ImGui::MenuItem("As .scp (flux)...", nullptr, false,
                          caps_a.can_scp)) {
        koncpc_request_file_dialog(
            static_cast<int>(FileDialogAction::SaveDiskA_SCP));
      }
      if (ImGui::MenuItem("As .hfe (flux)...", nullptr, false,
                          caps_a.can_hfe)) {
        koncpc_request_file_dialog(
            static_cast<int>(FileDialogAction::SaveDiskA_HFE));
      }
      ImGui::EndMenu();
    }
    if (ImGui::MenuItem("Save Disk B...", nullptr, false, b_dsk)) {
      koncpc_request_file_dialog(static_cast<int>(FileDialogAction::SaveDiskB));
    }
    // Ejecting was only reachable by clicking the status-bar LED — an
    // affordance you had to already know about. Both routes raise the same
    // confirmation, drawn by the status bar.
    if (ImGui::MenuItem("Eject Disk A", nullptr, false, caps_a.present)) {
      imgui_state.eject_confirm_drive = 0;
    }
    if (ImGui::MenuItem("Eject Disk B", nullptr, false, caps_b.present)) {
      imgui_state.eject_confirm_drive = 1;
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Load Tape...")) {
      koncpc_request_file_dialog(static_cast<int>(FileDialogAction::LoadTape));
    }
    bool const tape_in = media_state(MediaSlot::Tape).present;
    RenderMenuItem(KONCPC_TAPEPLAY, tape_in);
    // Was ejecting immediately here while the status-bar route asked first.
    if (ImGui::MenuItem("Eject Tape", nullptr, false, tape_in)) {
      imgui_state.eject_confirm_tape = true;
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Load Cartridge...")) {
      koncpc_request_file_dialog(
          static_cast<int>(FileDialogAction::LoadCartridge));
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Load Snapshot...")) {
      koncpc_request_file_dialog(
          static_cast<int>(FileDialogAction::LoadSnapshot));
    }
    if (ImGui::MenuItem("Save Snapshot...",
                        host_chord_label(HostChord::SaveSnapshot).c_str())) {
      koncpc_request_file_dialog(
          static_cast<int>(FileDialogAction::SaveSnapshot));
    }
    // beads-5aa: group the default-slot quick snapshot actions so their labels
    // (which read like speed adjectives in isolation) are clearly about the
    // default slot. Canonical labels live in menu_actions.cpp (not edited).
    RenderMenuItem(KONCPC_SNAPSHOT);
    RenderMenuItem(KONCPC_LD_SNAP);
    ImGui::Separator();
    RenderMenuItem(KONCPC_NEXTDISKA);

    // ── Open Recent submenu ──
    bool const has_any_mru = !CPC.mru_disks.empty() || !CPC.mru_tapes.empty() ||
                             !CPC.mru_snaps.empty() || !CPC.mru_carts.empty();
    ImGui::Separator();
    if (ImGui::BeginMenu("Open Recent", has_any_mru)) {
      auto render_mru_section =
          [&](const char* label, std::vector<std::string>& list, auto load_fn) {
            if (!list.empty() && ImGui::BeginMenu(label)) {
              for (int i = 0; i < static_cast<int>(list.size()); i++) {
                auto item_fname =
                    std::filesystem::path(list[i]).filename().string();
                ImGui::PushID(i);
                if (ImGui::MenuItem(item_fname.c_str())) {
                  // A copy: opening it moves it to the front of `list`.
                  load_fn(std::string(list[i]));
                }
                if (ImGui::IsItemHovered())
                  ImGui::SetTooltip("%s", list[i].c_str());
                ImGui::PopID();
              }
              ImGui::EndMenu();
            }
          };
      render_mru_section("Disks", CPC.mru_disks, [](const std::string& p) {
        open_media(MediaKind::DiskA, p);
      });
      render_mru_section("Tapes", CPC.mru_tapes, [](const std::string& p) {
        open_media(MediaKind::Tape, p);
      });
      render_mru_section("Snapshots", CPC.mru_snaps, [](const std::string& p) {
        open_media(MediaKind::Snapshot, p);
      });
      render_mru_section("Cartridges", CPC.mru_carts, [](const std::string& p) {
        open_media(MediaKind::Cartridge, p);
      });
      ImGui::Separator();
      // Clears FOUR lists, not just the one the submenu is showing, and
      // cannot be undone — so it asks first and says what it did.
      const size_t mru_total = CPC.mru_disks.size() + CPC.mru_tapes.size() +
                               CPC.mru_snaps.size() + CPC.mru_carts.size();
      if (ImGui::MenuItem("Clear Recent...", nullptr, false, mru_total > 0)) {
        imgui_state.confirm_clear_recent = true;
      }
      if (ImGui::IsItemHovered() && mru_total > 0) {
        ImGui::SetTooltip(
            "Forget all %zu recent files (disks, tapes, "
            "snapshots and cartridges)",
            mru_total);
      }
      ImGui::EndMenu();
    }

    ImGui::EndMenu();
  }

  // ── View ──
  if (ImGui::BeginMenu("View")) {
    RenderMenuItem(KONCPC_FULLSCRN);

    // Fit — size the window to the emulated screen at the current scale plus
    // the chrome.  Available for a fixed scale in windowed mode.
    {
      // Fullscreen is read from the window, not from CPC.scr_window: entering
      // it through the OS (green button, WM shortcut) never touches the
      // config field, and resizing a fullscreen window is meaningless.
      bool const fullscreen =
          mainSDLWindow != nullptr &&
          (SDL_GetWindowFlags(mainSDLWindow) & SDL_WINDOW_FULLSCREEN) != 0;
      bool const fit_scale = CPC.scr_scale == 0;
      bool const can_fit = !fit_scale && !fullscreen;
      if (ImGui::MenuItem("Fit Window to Screen", nullptr, false, can_fit)) {
        video_fit_window_to_screen();
      }
      if (!can_fit &&
          ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(
            fullscreen
                ? "Not available in fullscreen"
                : "Scale is set to Fit — the image already follows the window");
      }
    }

    // Scale ▸ — window scale factor (mirrors Settings ▸ Video ▸ Scale, same
    // apply path via the bridge).  Checkmark on the current factor.
    if (ImGui::BeginMenu("Scale", local)) {
      const auto& labels = koncpc_scale_labels();
      for (int i = 0; i < static_cast<int>(labels.size()); i++) {
        if (ImGui::MenuItem(labels[i], nullptr, koncpc_current_scale() == i)) {
          koncpc_set_scale(i);
        }
      }
      ImGui::EndMenu();
    }

    // Renderer ▸ — video plugin (mirrors Settings ▸ Video ▸ Video Plugin),
    // grouped GPU/CPU via the bridge so the two stay in sync.
    if (ImGui::BeginMenu("Renderer", local)) {
      const char* prev_group = nullptr;
      for (int i = 0; i < koncpc_renderer_count(); i++) {
        if (koncpc_renderer_hidden(i)) continue;
        const char* group = koncpc_renderer_group(i);
        if (!prev_group || strcmp(prev_group, group) != 0) {
          ImGui::SeparatorText(group);
          prev_group = group;
        }
        if (ImGui::MenuItem(koncpc_renderer_name(i), nullptr,
                            koncpc_current_renderer() == i)) {
          koncpc_set_renderer(i);
        }
      }
      ImGui::EndMenu();
    }

    ImGui::Separator();
    RenderMenuItem(KONCPC_SCRNSHOT);
    RenderMenuItem(KONCPC_FPS);
    ImGui::EndMenu();
  }

  // ── Input ──
  if (ImGui::BeginMenu("Input",
                       any_action_available({KONCPC_JOY, KONCPC_PHAZER}))) {
    RenderMenuItem(KONCPC_JOY);
    RenderMenuItem(KONCPC_PHAZER);
    ImGui::EndMenu();
  }

  // ── Tools ── open when any of its actions is (the shared list,
  // koncpc_action_available()): in --connect, DevTools and Diagnostics.
  if (ImGui::BeginMenu("Tools",
                       local || koncpc_action_available(KONCPC_DEVTOOLS))) {
    RenderMenuItem(KONCPC_DEVTOOLS);
    // beads-qnf: surface the Cmd+K command palette (previously only mentioned
    // in the About box) as a discoverable menu entry.
    if (ImGui::MenuItem("Command Palette",
                        host_chord_label(HostChord::CommandPalette).c_str(),
                        false, local)) {
      koncpc_open_command_palette();
    }
    RenderMenuItem(KONCPC_MF2STOP);
    RenderMenuItem(KONCPC_SPEED);
    // beads-41p: developer/diagnostics group — Verbose Logging moved here from
    // the Options menu (where it sat among player toggles).
    ImGui::Separator();
    if (ImGui::BeginMenu("Diagnostics")) {
      RenderMenuItem(KONCPC_DEBUG);
      if (ImGui::IsItemHovered()) {
        // LOG_VERBOSE writes to stdout (log.h); errors and warnings go to
        // stderr regardless of this toggle. Say where the output lands —
        // "verbose logging" alone tells the user nothing about where to look.
        ImGui::SetTooltip(
            "Print detailed diagnostics to the terminal that started the "
            "emulator.\nErrors and warnings are always printed.");
      }
      ImGui::EndMenu();
    }
    ImGui::EndMenu();
  }

  // ── Window ── single-sourced via koncpc_window_menu_items().  The section
  // labels under each separator are added here for the in-window bar's denser
  // layout (the native bar shows the separators alone).
  if (ImGui::BeginMenu("Window",
                       local || koncpc_debug_window_available("registers"))) {
    static const char* const kSectionLabel[] = {"Debug Windows", "Hardware",
                                                "Analysis", "Recording"};
    // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
    // mutated (out-param/compound-assign/loop/reference)
    int section = 0;
    // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
    // mutated (out-param/compound-assign/loop/reference)
    bool first = true;
    for (const WindowMenuItem& it : koncpc_window_menu_items()) {
      if (it.separator_before) {
        ImGui::Separator();
        if (!first && section < IM_ARRAYSIZE(kSectionLabel)) {
          ImGui::TextDisabled("%s", kSectionLabel[section]);
          section++;
        }
      }
      first = false;
      // Virtual Keyboard keeps its discoverability hint; specials have no live
      // toggle pointer, so route clicks through the bridge toggle.
      const char* shortcut = nullptr;
      if (strcmp(it.key, "$vkbd") == 0)
        shortcut = "Shift+F1";
      else if (strcmp(it.key, "$vjoy") == 0)
        shortcut = "Shift+F6";
      if (ImGui::MenuItem(it.label, shortcut, koncpc_window_is_open(it.key),
                          koncpc_debug_window_available(it.key))) {
        koncpc_window_toggle(it.key);
      }
    }
    ImGui::EndMenu();
  }

  // ── Help ──
  if (ImGui::BeginMenu("Help")) {
    for (int i = 0; i < koncpc_help_item_count(); ++i) {
      if (ImGui::MenuItem(koncpc_help_item_label(i))) koncpc_help_open(i);
    }
    ImGui::EndMenu();
  }

  ImGui::EndMainMenuBar();
}
}  // namespace

// ─────────────────────────────────────────────────
// Top Bar
// ─────────────────────────────────────────────────

int imgui_topbar_height() {
  return static_cast<int>(s_menubar_h) + s_main_topbar_h + s_devtools_bar_h;
}

float imgui_bars_bottom() {
  float bottom = ImGui::GetMainViewport()->Pos.y +
                 static_cast<float>(imgui_topbar_height());
  if (imgui_state.show_devtools && s_devtools_bar_h == 0)
    bottom += ImGui::GetFrameHeight() + ui_dpi_px(4);
  return bottom;
}

void imgui_render_layout_dropdown() {
  if (!imgui_state.show_layout_dropdown) return;

  // Position below the Layout button, clamped to stay within the main viewport
  {
    ImGuiViewport const* mvp = ImGui::GetMainViewport();
    float const dd_w = ui_dpi_px(220.0f);
    float x = s_layout_btn_pos.x;
    float const right_edge = mvp->Pos.x + mvp->Size.x;
    if (x + dd_w > right_edge) x = right_edge - dd_w;
    ImGui::SetNextWindowPos(ImVec2(x, s_layout_btn_pos.y), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(dd_w, 0));
    ImGui::SetNextWindowViewport(mvp->ID);
  }

  ImGuiWindowFlags const dd_flags =
      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
      ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
      ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_AlwaysAutoResize;

  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                      ImVec2(ui_dpi_px(8), ui_dpi_px(6)));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 4.0f);
  if (ImGui::Begin("##LayoutDropdown", nullptr, dd_flags)) {
    // Close when clicking outside. A click in one of its own submenus or in
    // the Save Layout popup is not outside.
    if (!ImGui::IsWindowHovered(
            ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
        !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup) &&
        ImGui::IsMouseClicked(0)) {
      imgui_state.show_layout_dropdown = false;
    }

    // Mode selection
    if (ImGui::RadioButton(
            "Classic Mode",
            CPC.workspace_layout == t_CPC::WorkspaceLayoutMode::Classic)) {
      CPC.workspace_layout = t_CPC::WorkspaceLayoutMode::Classic;
      imgui_state.show_layout_dropdown = false;
    }
    if (ImGui::RadioButton(
            "Docked Mode",
            CPC.workspace_layout == t_CPC::WorkspaceLayoutMode::Docked)) {
      if (CPC.workspace_layout != t_CPC::WorkspaceLayoutMode::Docked) {
        CPC.workspace_layout = t_CPC::WorkspaceLayoutMode::Docked;
        workspace_request_initial_preset();
      }
      imgui_state.show_layout_dropdown = false;
    }
    ImGui::Separator();

    // Preset layouts
    if (CPC.workspace_layout == t_CPC::WorkspaceLayoutMode::Docked) {
      if (ImGui::MenuItem("Apply Debug Layout")) {
        workspace_apply_preset(WorkspacePreset::Debug);
        imgui_state.show_layout_dropdown = false;
      }
      if (ImGui::MenuItem("Apply IDE Layout")) {
        workspace_apply_preset(WorkspacePreset::IDE);
        imgui_state.show_layout_dropdown = false;
      }
      if (ImGui::MenuItem("Apply Hardware Layout")) {
        workspace_apply_preset(WorkspacePreset::Hardware);
        imgui_state.show_layout_dropdown = false;
      }
    }

    // Custom saved layouts
    ImGui::Separator();
    {
      static bool open_save_popup = false;
      if (ImGui::MenuItem("Save Layout...")) open_save_popup = true;

      auto layouts = workspace_list_layouts();

      if (ImGui::BeginMenu("Load Layout")) {
        if (layouts.empty()) {
          ImGui::MenuItem("No saved layouts", nullptr, false, false);
        } else {
          for (auto& l : layouts) {
            if (ImGui::MenuItem(l.c_str())) {
              workspace_load_layout(l);
              imgui_state.show_layout_dropdown = false;
            }
          }
        }
        ImGui::EndMenu();
      }

      if (ImGui::BeginMenu("Delete Layout")) {
        if (layouts.empty()) {
          ImGui::MenuItem("No saved layouts", nullptr, false, false);
        } else {
          for (auto& l : layouts) {
            if (ImGui::MenuItem(l.c_str())) workspace_delete_layout(l);
          }
        }
        ImGui::EndMenu();
      }

      // Deferred popup open
      if (open_save_popup) {
        ImGui::OpenPopup("Save Layout##popup");
        open_save_popup = false;
      }
    }

    // CPC Screen scale (only in docked mode)
    if (CPC.workspace_layout == t_CPC::WorkspaceLayoutMode::Docked) {
      ImGui::Separator();
      ImGui::TextUnformatted("CPC Screen Scale");
      if (ImGui::RadioButton("Fit",
                             CPC.cpc_screen_scale == t_CPC::ScreenScale::Fit))
        CPC.cpc_screen_scale = t_CPC::ScreenScale::Fit;
      if (ImGui::RadioButton("1x",
                             CPC.cpc_screen_scale == t_CPC::ScreenScale::X1))
        CPC.cpc_screen_scale = t_CPC::ScreenScale::X1;
      if (ImGui::RadioButton("2x",
                             CPC.cpc_screen_scale == t_CPC::ScreenScale::X2))
        CPC.cpc_screen_scale = t_CPC::ScreenScale::X2;
      if (ImGui::RadioButton("3x",
                             CPC.cpc_screen_scale == t_CPC::ScreenScale::X3))
        CPC.cpc_screen_scale = t_CPC::ScreenScale::X3;
    }

    // Save Layout popup
    {
      static char save_name[64] = "";
      static std::string save_error;
      if (ImGui::BeginPopup("Save Layout##popup")) {
        ImGui::TextUnformatted("Layout Name:");
        bool const enter_pressed =
            ImGui::InputText("##save_name", save_name, sizeof(save_name),
                             ImGuiInputTextFlags_EnterReturnsTrue);
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere(-1);

        if (!save_error.empty()) {
          ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.3f, 0.3f, 1.0f));
          ImGui::TextUnformatted(save_error.c_str());
          ImGui::PopStyleColor();
        }

        bool const do_save = enter_pressed || ImGui::Button("Save");
        ImGui::SameLine();
        bool const do_cancel = ImGui::Button("Cancel");

        if (do_save) {
          std::string name(save_name);
          while (!name.empty() && name.front() == ' ') name.erase(name.begin());
          while (!name.empty() && name.back() == ' ') name.pop_back();

          bool valid = !name.empty();
          if (valid) {
            for (char const c : name) {
              if (c == '/' || c == '\\' || c == '\0') {
                valid = false;
                break;
              }
            }
          }
          if (valid && (name == "." || name == "..")) valid = false;

          if (!valid) {
            save_error = "Invalid name";
          } else if (workspace_save_layout(name)) {
            save_name[0] = '\0';
            save_error.clear();
            ImGui::CloseCurrentPopup();
            imgui_state.show_layout_dropdown = false;
          } else {
            save_error = "Save failed";
          }
        }
        if (do_cancel) {
          save_name[0] = '\0';
          save_error.clear();
          ImGui::CloseCurrentPopup();
        }

        ImGui::EndPopup();
      }
    }
  }
  ImGui::End();
  ImGui::PopStyleVar(2);
}

// ─────────────────────────────────────────────────
// Updates: topbar notice, consent prompt, Settings group, palette entry
// ─────────────────────────────────────────────────

namespace {
// The em dash between the sentence and its links, when the font has one
// (the default font stops at U+00FF; Windows merges a symbol font).
const char* update_notice_dash() {
  ImFont* f = ImGui::GetFont();
  return (f != nullptr && f->IsGlyphInFont(0x2014)) ? " \xe2\x80\x94 " : " - ";
}

const char* const kUpdateLinkSep = " \xc2\xb7 ";  // U+00B7, in every font

// The ✕: a frame-high square with two drawn strokes, so it shows whatever
// the font holds.
bool update_dismiss_button() {
  float const h = ImGui::GetFrameHeight();
  bool const clicked = ImGui::InvisibleButton("##dismiss", ImVec2(h, h));
  bool const hovered = ImGui::IsItemHovered();
  ImVec2 const mn = ImGui::GetItemRectMin();
  ImVec2 const mx = ImGui::GetItemRectMax();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  if (hovered) {
    dl->AddRectFilled(mn, mx, ImGui::GetColorU32(ImGuiCol_ButtonHovered),
                      ImGui::GetStyle().FrameRounding);
    ImGui::SetTooltip("Hide until the next launch");
  }
  float const in = h * 0.32f;
  ImU32 const col = ImGui::GetColorU32(ImGuiCol_Text);
  dl->AddLine(ImVec2(mn.x + in, mn.y + in), ImVec2(mx.x - in, mx.y - in), col,
              1.5f);
  dl->AddLine(ImVec2(mx.x - in, mn.y + in), ImVec2(mn.x + in, mx.y - in), col,
              1.5f);
  return clicked;
}

bool update_is_link(const std::string& part) { return part != kUpdateDismiss; }

// The width `parts` take on the line, as imgui_render_update_notice draws
// them.
float update_notice_width(const std::vector<std::string>& parts,
                          const char* dash) {
  if (parts.empty()) return 0.0f;
  float w =
      ImGui::CalcTextSize(parts[0].c_str()).x + ImGui::CalcTextSize(dash).x;
  float const sep = ImGui::CalcTextSize(kUpdateLinkSep).x;
  bool first_link = true;
  for (size_t i = 1; i < parts.size(); i++) {
    if (!update_is_link(parts[i])) continue;
    if (!first_link) w += sep;
    w += ImGui::CalcTextSize(parts[i].c_str()).x;
    first_link = false;
  }
  return w + ImGui::GetStyle().ItemSpacing.x + ImGui::GetFrameHeight();
}

void update_open(const std::string& link, const std::string& version) {
  std::string const url = update_open_target(link, version);
  if (!SDL_OpenURL(url.c_str())) {
    LOG_ERROR("Could not open " << url << ": " << SDL_GetError());
  }
}
}  // namespace

namespace {
// Draws the notice from its parts (update_notice_parts). Narrow rooms get a
// compacted copy; the common case draws `all` as it is.
void render_update_notice_parts(const UpdaterView& v,
                                const std::vector<std::string>& all,
                                float max_width) {
  if (all.empty()) return;
  const char* const dash = update_notice_dash();
  std::vector<std::string> compact;
  const std::vector<std::string>* shown = &all;
  if (max_width > 0.0f && update_notice_width(all, dash) > max_width) {
    // A narrow window: keep the sentence, Download and the ✕.
    for (const std::string& p : all) {
      if (p != kUpdateWhatsNew && p != kUpdateSkip) compact.push_back(p);
    }
    if (update_notice_width(compact, dash) > max_width) {
      compact[0] = v.offered_version;
    }
    if (update_notice_width(compact, dash) > max_width) return;
    shown = &compact;
  }
  const std::vector<std::string>& parts = *shown;

  ImGui::PushID("update-notice");
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(parts[0].c_str());
  ImGui::SameLine(0.0f, 0.0f);
  ImGui::TextUnformatted(dash);
  bool first_link = true;
  for (size_t i = 1; i < parts.size(); i++) {
    const std::string& part = parts[i];
    if (!update_is_link(part)) continue;
    if (!first_link) {
      ImGui::SameLine(0.0f, 0.0f);
      ImGui::TextUnformatted(kUpdateLinkSep);
    }
    first_link = false;
    ImGui::SameLine(0.0f, 0.0f);
    if (!ImGui::TextLink(part.c_str())) continue;
    if (part == kUpdateWhatsNew) {
      update_open(v.notes_link, v.offered_version);
    } else if (part == kUpdateSkip) {
      updater_skip_offer();
    } else {  // Download, or Download the .deb
      update_open(v.link, v.offered_version);
    }
  }
  ImGui::SameLine();
  if (update_dismiss_button()) updater_dismiss_offer();
  ImGui::PopID();
}
}  // namespace

void imgui_render_update_notice(const UpdaterView& v, float max_width) {
  render_update_notice_parts(v, update_notice_parts(v, kUpdateDebBuild),
                             max_width);
}

void imgui_render_update_consent(const UpdaterView& v, float max_width) {
  if (!v.ask_consent) return;
  ImGuiStyle const& st = ImGui::GetStyle();
  float const w = ImGui::CalcTextSize(kUpdateConsentQuestion).x +
                  ImGui::CalcTextSize("Yes").x + ImGui::CalcTextSize("No").x +
                  (4.0f * st.FramePadding.x) + (2.0f * st.ItemSpacing.x);
  if (max_width > 0.0f && w > max_width) return;
  ImGui::PushID("update-consent");
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(kUpdateConsentQuestion);
  ImGui::SameLine();
  if (ImGui::Button("Yes")) updater_set_automatic(true);
  ImGui::SameLine();
  if (ImGui::Button("No")) updater_set_automatic(false);
  ImGui::PopID();
}

void imgui_render_update_settings(const UpdaterView& v) {
  ImGui::PushID("updates");
  ImGui::SeparatorText("Updates");
  bool const available = update_controls_available(v);
  ImGui::BeginDisabled(!available);
  // NOLINTNEXTLINE(misc-const-correctness): Checkbox writes it
  bool automatic = v.consent == update::Consent::Yes;
  if (ImGui::Checkbox("Automatically check for updates", &automatic)) {
    updater_set_automatic(automatic);
  }
  ImGui::BeginDisabled(v.state == UpdateStatus::State::Checking);
  if (ImGui::Button("Check now")) updater_check_now();
  ImGui::EndDisabled();
  ImGui::EndDisabled();
  if (!available) {
    ImGui::TextDisabled("%s", kUpdateNotAvailable);
  } else {
    std::string const status =
        update_status_text(v, update_local_time(v.last_check));
    ImGui::PushStyleColor(ImGuiCol_Text,
                          ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", status.c_str());
    ImGui::PopStyleColor();
  }
  ImGui::PopID();
}

void imgui_register_update_command(CommandPalette& palette) {
  palette.register_command(
      "Check for updates now", "Look for a newer konCePCja release", "",
      [] { updater_check_now(); },
      [] { return update_controls_available(updater_view()); },
      kUpdateNotAvailable);
}

namespace {
void imgui_render_topbar() {
  // Hand-tuned pixel sizes; ui_dpi_px() scales them with the display.
  float const pad_y = ui_dpi_px(2.0f);
  float const bar_height =
      ui_dpi_px(25.0f);  // topbar window only (not including menu bar)

  ImGuiViewport const* vp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(ImVec2(vp->Pos.x, vp->Pos.y + s_menubar_h));
  ImGui::SetNextWindowSize(ImVec2(vp->Size.x, bar_height));
  ImGui::SetNextWindowViewport(vp->ID);  // keep on main viewport
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(ui_dpi_px(4), pad_y));
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                      ImVec2(ui_dpi_px(8), ui_dpi_px(0)));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  ImGui::PushStyleColor(ImGuiCol_WindowBg,
                        ImVec4(0.094f, 0.094f, 0.094f, 1.0f));

  ImGuiWindowFlags const flags =
      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
      ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
      ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
      ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoFocusOnAppearing |
      ImGuiWindowFlags_NoNav;

  if (ImGui::Begin("##topbar", nullptr, flags)) {
    {
      int const h = static_cast<int>(ImGui::GetWindowSize().y);
      if (h != s_main_topbar_h) {
        s_main_topbar_h = h;
        s_topbar_height_dirty = true;
      }
    }
    // Label reflects the announced run state (dbg_machine_stopped(), not
    // g_emu_paused: another actor's lease sets that on a running machine).
    // When paused, the button resumes; when running, it opens the F1 menu and
    // pauses, exactly as before.
    // A --connect frontend shows the core's announced state, and pauses or
    // runs the core; only its controller may (decision D-H).
    bool const remote = koncpc_connect_mode();
    remote::Status const link =
        remote ? koncpc_connect_status() : remote::Status();
    const bool is_paused = remote ? link.paused : dbg_machine_stopped();
    // beads-uvo: reserve the gold/amber accent for the PAUSED state. While
    // running, the Pause button gets a flat neutral fill so the gold only
    // means "something is halted"; when paused, the Resume button keeps the
    // theme's gold so the call-to-action stands out.
    if (!is_paused) {
      ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.20f, 0.23f, 1.0f));
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                            ImVec4(0.28f, 0.28f, 0.32f, 1.0f));
      ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                            ImVec4(0.34f, 0.34f, 0.38f, 1.0f));
    }
    ImGui::BeginDisabled(remote && !link.is_controller());
    const char* run_label = is_paused ? "Resume (Esc)" : "Pause (F1)";
    if (remote && is_paused) run_label = "Run (F1)";
    if (ImGui::Button(run_label)) {
      if (remote) {
        koncpc_connect_post(remote::Command::kTogglePause);
      } else if (is_paused) {
        cpc_run();
        imgui_state.show_menu = false;
      } else {
        imgui_open_menu();
      }
    }
    ImGui::EndDisabled();
    if (!is_paused) ImGui::PopStyleColor(3);
    // (Tape waveform moved to bottom status bar)

    // beads-rwc: reformat the run-on FPS string ("50FPS 100%") produced by the
    // emulator core into "50 FPS · 100%" (space + middle-dot separator) for
    // legibility. Done here at the display site because the producer lives in
    // another translation unit.
    std::string fps_display;
    const std::string raw = host_status().fps_text;
    if (!raw.empty()) {
      size_t const fpos = raw.find("FPS");
      if (fpos != std::string::npos) {
        // Left part = digits before "FPS"; right part = remainder after "FPS".
        std::string left = raw.substr(0, fpos);
        std::string right = raw.substr(fpos + 3);
        // Trim surrounding spaces from both halves.
        auto trim = [](std::string& s) {
          size_t const a = s.find_first_not_of(' ');
          size_t const b = s.find_last_not_of(' ');
          s = (a == std::string::npos) ? std::string() : s.substr(a, b - a + 1);
        };
        trim(left);
        trim(right);
        fps_display = left + " FPS \xc2\xb7 " + right;  // U+00B7 middle dot
      } else {
        fps_display = raw;
      }
    }

    // ── Right status cluster: Layout button + (PAUSED | FPS) ──
    // Uses a state-flag + standalone window instead of ImGui popup, because
    // popups from the fixed topbar close immediately in docked mode due to
    // focus interactions with the dockspace.
    {
      // Right-align before rightmost element (PAUSED or FPS counter)
      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      float right_w = 0.0f;
      if (is_paused) {
        right_w = ImGui::CalcTextSize("PAUSED").x + 16.0f;
      } else if (!fps_display.empty()) {
        right_w = ImGui::CalcTextSize(fps_display.c_str()).x + 16.0f;
      }
      float const pad = ImGui::GetStyle().FramePadding.x * 2.0f;
      float const gap = ImGui::GetStyle().ItemSpacing.x;
      float const layout_w = ImGui::CalcTextSize("Layout").x + pad;
      float const shot_w = ImGui::CalcTextSize("Screenshot").x + pad;
      float const full_w = ImGui::CalcTextSize("Fullscreen").x + pad;
      // Right-aligned, but never left of where the row already is: on a
      // narrow window the cluster would otherwise draw over Pause.
      float const cluster_x = ImGui::GetWindowWidth() - right_w - layout_w -
                              gap - shot_w - gap - full_w - 12.0f;
      // The update notice or consent prompt goes between Pause and the
      // cluster, in this row: the bar keeps its height, so the CPC picture
      // is never resized when one appears. Sparkle shows them on macOS.
      ImGui::SameLine();
      if (kUpdateNoticeInApp) {
        float const room = cluster_x - ImGui::GetCursorPosX() - gap;
        if (room > 0.0f) {
          // Rebuilt only when the updater's generation moves: this runs
          // every frame.
          static UpdateViewCache cache;
          cache.refresh(updater_generation(), updater_view, kUpdateDebBuild);
          if (cache.view().ask_consent) {
            imgui_render_update_consent(cache.view(), room);
          } else {
            render_update_notice_parts(cache.view(), cache.notice_parts(),
                                       room);
          }
          ImGui::SameLine();
        }
      }
      ImGui::SameLine(std::max(cluster_x, ImGui::GetCursorPosX()));

      // Two frequent one-click actions with no fast path before (beads-flt):
      // the same deferred toggle the View menu posts, and the same screenshot.
      if (ImGui::Button("Fullscreen")) koncpc_menu_action(KONCPC_FULLSCRN);
      ImGui::SameLine();
      if (ImGui::Button("Screenshot")) koncpc_menu_action(KONCPC_SCRNSHOT);
      ImGui::SameLine();
      if (ImGui::Button("Layout")) {
        imgui_state.show_layout_dropdown = !imgui_state.show_layout_dropdown;
      }
      // Remember button position for dropdown window placement
      s_layout_btn_pos = ImGui::GetItemRectMin();
      s_layout_btn_pos.y = ImGui::GetItemRectMax().y + 2.0f;
    }

    if (is_paused) {
      float const pause_width = ImGui::CalcTextSize("PAUSED").x;
      ImGui::SameLine(ImGui::GetWindowWidth() - pause_width - 8);
      ImGui::AlignTextToFramePadding();
      ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.8f, 0.2f, 1.0f));
      ImGui::TextUnformatted("PAUSED");
      ImGui::PopStyleColor();
    } else if (!fps_display.empty()) {
      float const fps_width = ImGui::CalcTextSize(fps_display.c_str()).x;
      ImGui::SameLine(ImGui::GetWindowWidth() - fps_width - 8);
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(fps_display.c_str());
    }

    // beads-sxd: subtle bottom separator so the native title bar, menu bar, and
    // topbar don't merge into one undifferentiated dark band. Drawn 1px lighter
    // than the topbar background at the bottom edge of the window.
    {
      ImVec2 const wp = ImGui::GetWindowPos();
      ImVec2 const ws = ImGui::GetWindowSize();
      float const yb = wp.y + ws.y - 0.5f;
      ImGui::GetWindowDrawList()->AddLine(
          ImVec2(wp.x, yb), ImVec2(wp.x + ws.x, yb),
          IM_COL32(0x2A, 0x2A, 0x2E, 0xFF), 1.0f);
    }
  }
  ImGui::End();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(4);

  // ── Layout dropdown window (rendered outside topbar) ──
  imgui_render_layout_dropdown();
}
}  // namespace

// ─────────────────────────────────────────────────
// Marquee text helper: scrolls text horizontally within a fixed-width box
// when text is wider than boxW. Uses ping-pong with pause at start/end.
// ─────────────────────────────────────────────────
namespace {
void imgui_marquee_text(const char* text, float boxW) {
  // AlignTextToFramePadding is called by the caller — capture position AFTER
  // alignment.
  ImVec2 const pos = ImGui::GetCursorScreenPos();
  float const frameH = ImGui::GetFrameHeight();
  float const lineH = ImGui::GetTextLineHeight();
  float const textY =
      pos.y + ((frameH - lineH) * 0.5f);  // vertically center text in frame
  float const textW = ImGui::CalcTextSize(text).x;
  ImU32 const color = ImGui::GetColorU32(ImGuiCol_Text);

  if (textW <= boxW) {
    ImGui::GetWindowDrawList()->AddText(ImVec2(pos.x, textY), color, text);
    ImGui::Dummy(ImVec2(boxW, frameH));
    return;
  }

  // Ping-pong scroll with 20px pause at each end
  float const overflow = textW - boxW;
  float const range = overflow + 40.0f;
  float const t =
      fmodf(static_cast<float>(ImGui::GetTime()) * 30.0f, range * 2.0f);
  float scroll = t < range ? t : (range * 2.0f) - t;
  scroll = fmaxf(0.0f, scroll - 20.0f);

  ImGui::PushClipRect(pos, ImVec2(pos.x + boxW, pos.y + frameH), true);
  ImGui::GetWindowDrawList()->AddText(ImVec2(pos.x - scroll, textY), color,
                                      text);
  ImGui::PopClipRect();

  ImGui::Dummy(ImVec2(boxW, frameH));
}
}  // namespace

// Draw a beveled LED indicator (16x8 px) with active/inactive state.
// r,g,b are the base color channel values (e.g. 255,0,0 for red).
namespace {
void draw_status_led(ImDrawList* dl, ImVec2 p0, ImVec2 p1, bool active, int r,
                     int g, int b) {
  if (active) {
    dl->AddRectFilled(p0, p1, IM_COL32(r, g, b, 255));
    ImU32 const hi = IM_COL32(std::min(255, r + 100), std::min(255, g + 100),
                              std::min(255, b + 100), 255);
    ImU32 const lo = IM_COL32(r * 63 / 100, g * 63 / 100, b * 63 / 100, 255);
    dl->AddLine(p0, ImVec2(p1.x, p0.y), hi);
    dl->AddLine(p0, ImVec2(p0.x, p1.y), hi);
    dl->AddLine(ImVec2(p0.x, p1.y), p1, lo);
    dl->AddLine(ImVec2(p1.x, p0.y), p1, lo);
  } else {
    dl->AddRectFilled(p0, p1, IM_COL32(r / 3, g / 3, b / 3, 255));
    ImU32 const hi = IM_COL32((r / 3) + 30, (g / 3) + 30, (b / 3) + 30, 255);
    ImU32 const lo = IM_COL32(r / 6, g / 6, b / 6, 255);
    dl->AddLine(p0, ImVec2(p1.x, p0.y), hi);
    dl->AddLine(p0, ImVec2(p0.x, p1.y), hi);
    dl->AddLine(ImVec2(p0.x, p1.y), p1, lo);
    dl->AddLine(ImVec2(p1.x, p0.y), p1, lo);
  }
}
}  // namespace

// ─────────────────────────────────────────────────
// Bottom Status Bar
// ─────────────────────────────────────────────────

namespace {
// The --connect status bar: which core, the link, the role, and "Take
// control" while another client holds it (decision D-H).
void render_connect_status() {
  remote::Status const st = koncpc_connect_status();
  ImGui::AlignTextToFramePadding();
  ImU32 const color = st.link == remote::Link::kConnected
                          ? IM_COL32(0x00, 0xFF, 0x80, 0xFF)
                          : IM_COL32(0xFF, 0xB0, 0x40, 0xFF);
  ImGui::PushStyleColor(ImGuiCol_Text, color);
  ImGui::Text("CORE  port %d", st.port);
  ImGui::PopStyleColor();
  ImGui::SameLine();
  if (st.link == remote::Link::kConnected) {
    ImGui::Text("pid %u  %s  %s%s", st.core_pid,
                st.is_controller() ? "controller" : "observer",
                st.paused ? "paused" : "running",
                st.interval > 1 ? "  every 2nd frame" : "");
    if (!st.is_controller()) {
      ImGui::SameLine();
      if (ImGui::SmallButton("Take control")) {
        koncpc_connect_post(remote::Command::kTakeControl);
      }
    }
  } else {
    ImGui::TextUnformatted(remote::link_name(st.link));
  }
  ImGui::AlignTextToFramePadding();
  ImGui::TextDisabled("%s", st.why.empty() ? "Input, media and DevTools "
                                             "reach a core in later releases"
                                           : st.why.c_str());
}

// Over the picture while the core is not connected: the window stays, says
// so, and the session tries the same port again (decision D-G).
void render_connect_overlay() {
  remote::Status const st = koncpc_connect_status();
  if (st.link == remote::Link::kConnected) return;
  char line[160];
  if (st.link == remote::Link::kConnecting && st.failures == 0) {
    std::snprintf(line, sizeof(line), "Connecting to the core on port %d...",
                  st.port);
  } else {
    std::snprintf(line, sizeof(line),
                  "Disconnected from the core on port %d: retrying (%d)",
                  st.port, st.failures);
  }
  ImGuiViewport const* vp = ImGui::GetMainViewport();
  ImDrawList* dl = ImGui::GetForegroundDrawList(ImGui::GetMainViewport());
  ImVec2 const a = ImGui::CalcTextSize(line);
  ImVec2 const b = ImGui::CalcTextSize(st.why.c_str());
  float const pad = ui_dpi_px(12.0f);
  float const w = std::max(a.x, b.x) + (pad * 2.0f);
  float const h = a.y + b.y + (pad * 2.0f) + ui_dpi_px(4.0f);
  ImVec2 const p0(vp->Pos.x + ((vp->Size.x - w) * 0.5f),
                  vp->Pos.y + ((vp->Size.y - h) * 0.5f));
  dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h),
                    IM_COL32(0x10, 0x10, 0x14, 0xE0), 6.0f);
  dl->AddRect(p0, ImVec2(p0.x + w, p0.y + h), IM_COL32(0xFF, 0xB0, 0x40, 0xC0),
              6.0f);
  dl->AddText(ImVec2(p0.x + pad, p0.y + pad), IM_COL32(0xFF, 0xD0, 0x80, 0xFF),
              line);
  dl->AddText(ImVec2(p0.x + pad, p0.y + pad + a.y + ui_dpi_px(4.0f)),
              IM_COL32(0xC0, 0xC0, 0xC0, 0xFF), st.why.c_str());
}

// The file name in a medium's path, for a label.
std::string media_file_name(const std::string& path) {
  size_t const pos = path.find_last_of("/\\");
  return pos == std::string::npos ? path : path.substr(pos + 1);
}

// Whether a cartridge other than the 6128+'s own is in the port.
bool user_cartridge_present() {
  MediaState const cart = media_state(MediaSlot::Cartridge);
  return cart.present && media_file_name(cart.path) != "system.cpr";
}

// Says what the transport button just drawn does.
void transport_tooltip(const char* text) {
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("%s", text);
  }
}

}  // namespace

void imgui_render_statusbar() {
  // These are hand-tuned pixel sizes, so they must follow the DPI scale.
  // Without this the font grows at high DPI while the bar stays 22px and
  // the content is clipped — the bar looks "mostly cropped out".  On macOS
  // the Retina factor is in the framebuffer scale, which multiplied these
  // literals for us; on Windows nothing does, so we do it here.
  // At scale 1.0 the arithmetic is identical to the previous constants.
  // Two rows: tape on top, disk drives below.  Height follows the live frame
  // height, so the rows track the font at any DPI.
  float const pad_y = ui_dpi_px(2.0f);
  float const bar_height = (ImGui::GetFrameHeight() * 2.0f) +
                           ImGui::GetStyle().ItemSpacing.y + (pad_y * 2.0f);

  ImGuiViewport const* vp = ImGui::GetMainViewport();
  float const bar_y = vp->Pos.y + vp->Size.y - bar_height;

  ImGui::SetNextWindowPos(ImVec2(vp->Pos.x, bar_y));
  ImGui::SetNextWindowSize(ImVec2(vp->Size.x, bar_height));
  ImGui::SetNextWindowViewport(
      vp->ID);  // keep on main viewport, don't spawn platform window
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                      ImVec2(ui_dpi_px(6.0f), pad_y));
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ui_dpi_px(8.0f), 0));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.08f, 0.08f, 0.08f, 1.0f));

  ImGuiWindowFlags const flags =
      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
      ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
      ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
      ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoFocusOnAppearing |
      ImGuiWindowFlags_NoNav;

  if (ImGui::Begin("##statusbar", nullptr, flags)) {
    // Track statusbar height for bottombar layout
    int const h = static_cast<int>(ImGui::GetWindowSize().y);
    if (h != s_statusbar_h) {
      s_statusbar_h = h;
      s_bottombar_height_dirty = true;
    }

    // A --connect frontend has no tape or drives of its own: its status bar
    // is its link to the core.
    if (koncpc_connect_mode()) {
      render_connect_status();
      ImGui::End();
      ImGui::PopStyleColor();
      ImGui::PopStyleVar(4);
      return;
    }

    // ── TAPE section ──
    {
      // Copies: other threads change the tape and its name.
      MediaState const tape = media_state(MediaSlot::Tape);
      int const tape_blocks = host_tape_block_count();
      bool const tape_loaded = tape.present;
      bool const tape_playing =
          tape_loaded && CPC.tape_motor && CPC.tape_play_button;

      ImGui::AlignTextToFramePadding();

      ImU32 const color_active = IM_COL32(0x00, 0xFF, 0x80, 0xFF);
      ImU32 const label_color =
          tape_playing ? color_active : IM_COL32(0xFF, 0xFF, 0xFF, 0xFF);

      // ── TAPE label ──
      ImGui::PushStyleColor(ImGuiCol_Text, label_color);
      ImGui::TextUnformatted("TAPE");
      ImGui::PopStyleColor();

      // ── Filename (clickable when no tape → load) ──
      ImGui::SameLine(0, ui_dpi_px(4));
      {
        std::string const tape_name = tape_loaded && !tape.path.empty()
                                          ? media_file_name(tape.path)
                                          : "(no tape)";
        ImGui::PushStyleColor(ImGuiCol_Text,
                              tape_loaded ? ImVec4(0.75f, 0.75f, 0.75f, 1.0f)
                                          : ImVec4(0.60f, 0.60f, 0.60f, 1.0f));
        ImGui::AlignTextToFramePadding();
        imgui_marquee_text(tape_name.c_str(), ui_dpi_px(120.0f));
        ImGui::PopStyleColor();
        if (!tape_loaded && ImGui::IsItemClicked()) {
          static const SDL_DialogFileFilter tape_filters[] = {
              {"Tape Images", "cdt;voc;zip"}};
          SDL_ShowOpenFileDialog(
              file_dialog_callback,
              // NOLINTNEXTLINE(performance-no-int-to-ptr): intentional
              // integer/pointer reinterpret for hardware/opaque handles
              reinterpret_cast<void*>(
                  static_cast<intptr_t>(FileDialogAction::LoadTape_LED)),
              mainSDLWindow, tape_filters, 1,
              dialog_folder(CPC.current_tape_path).c_str(), false);
        }
      }

      // ── Transport buttons (gray SmallButtons) ──
      ImGui::SameLine(0, ui_dpi_px(6));
      {
        // Gray button style
        ImGui::PushStyleColor(ImGuiCol_Button,
                              ImVec4(0.20f, 0.20f, 0.20f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                              ImVec4(0.30f, 0.30f, 0.30f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                              ImVec4(0.15f, 0.15f, 0.15f, 1.0f));

        bool const at_start = !tape_loaded || g_host_tape.current_block <= 0;
        bool const at_end = !tape_loaded || tape_blocks == 0;
        bool const is_playing = tape_loaded && CPC.tape_play_button;

        // |◀ Prev block
        ImGui::BeginDisabled(at_start);
        if (ImGui::SmallButton("\xe2\x97\x80##sb_prev")) {  // ◀
          int const prev = g_host_tape.current_block - 1;
          if (prev >= 0 && prev < tape_blocks) {
            CPC.tape_play_button = 0;
            g_host_tape.current_block = prev;
            // engine=1: the sub-cycle deck is a separate device — request the
            // same block seek by ordinal (applied on the Z80 thread at the
            // frame boundary; the deck walks its own cdt to that block).
            subcycle_bridge_request_tape_seek(static_cast<uint32_t>(prev));
          }
        }
        transport_tooltip("Previous block");
        {  // Draw bar on left side of prev button
          ImVec2 const rmin = ImGui::GetItemRectMin();
          ImVec2 const rmax = ImGui::GetItemRectMax();
          float const bx = rmin.x + ImGui::GetStyle().FramePadding.x - 1.0f;
          float const pad = (rmax.y - rmin.y) * 0.15f;
          ImU32 const barCol = at_start ? IM_COL32(0x50, 0x50, 0x50, 0xFF)
                                        : IM_COL32(0xFF, 0xFF, 0xFF, 0xFF);
          ImGui::GetWindowDrawList()->AddLine(
              ImVec2(bx, rmin.y + pad), ImVec2(bx, rmax.y - pad), barCol, 2.0f);
        }
        ImGui::EndDisabled();

        ImGui::SameLine(0, ui_dpi_px(2));

        // ▶ Play
        if (is_playing) {
          // Highlight play button green when playing
          ImGui::PushStyleColor(ImGuiCol_Button,
                                ImVec4(0.0f, 0.35f, 0.18f, 1.0f));
          ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                ImVec4(0.0f, 0.45f, 0.25f, 1.0f));
          ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                                ImVec4(0.0f, 0.25f, 0.12f, 1.0f));
        }
        ImGui::BeginDisabled(!tape_loaded || is_playing);
        if (ImGui::SmallButton("\xe2\x96\xb6##sb_play")) {  // ▶
          CPC.tape_play_button = 0x10;
        }
        transport_tooltip(
            ("Play (" + koncpc_action_shortcut(KONCPC_TAPEPLAY) + ")").c_str());
        ImGui::EndDisabled();
        if (is_playing) ImGui::PopStyleColor(3);

        ImGui::SameLine(0, ui_dpi_px(2));

        // ⏹ Stop
        ImGui::BeginDisabled(!is_playing);
        if (ImGui::SmallButton("\xe2\x96\xa0##sb_stop")) {  // ■
          CPC.tape_play_button = 0;
        }
        transport_tooltip(
            ("Stop (" + koncpc_action_shortcut(KONCPC_TAPEPLAY) + ")").c_str());
        ImGui::EndDisabled();

        ImGui::SameLine(0, ui_dpi_px(2));

        // ▷| Next block
        ImGui::BeginDisabled(at_end ||
                             g_host_tape.current_block >= tape_blocks - 1);
        if (ImGui::SmallButton("\xe2\x96\xb6##sb_next")) {  // ▶
          int const next = g_host_tape.current_block + 1;
          if (next < tape_blocks) {
            CPC.tape_play_button = 0;
            g_host_tape.current_block = next;
            // engine=1: mirror the seek onto the sub-cycle deck by ordinal (see
            // Prev).
            subcycle_bridge_request_tape_seek(static_cast<uint32_t>(next));
          }
        }
        transport_tooltip("Next block");
        {  // Draw bar on right side of next button
          ImVec2 const rmin = ImGui::GetItemRectMin();
          ImVec2 const rmax = ImGui::GetItemRectMax();
          float const bx = rmax.x - ImGui::GetStyle().FramePadding.x + 1.0f;
          float const pad = (rmax.y - rmin.y) * 0.15f;
          bool const dis =
              at_end || g_host_tape.current_block >= tape_blocks - 1;
          ImU32 const barCol = dis ? IM_COL32(0x50, 0x50, 0x50, 0xFF)
                                   : IM_COL32(0xFF, 0xFF, 0xFF, 0xFF);
          ImGui::GetWindowDrawList()->AddLine(
              ImVec2(bx, rmin.y + pad), ImVec2(bx, rmax.y - pad), barCol, 2.0f);
        }
        ImGui::EndDisabled();

        ImGui::SameLine(0, ui_dpi_px(2));

        // ⏏ Eject
        ImGui::BeginDisabled(!tape_loaded);
        if (ImGui::SmallButton("\xe2\x8f\x8f##sb_eject")) {  // ⏏
          imgui_state.eject_confirm_tape = true;
        }
        transport_tooltip("Eject the tape");
        ImGui::EndDisabled();

        ImGui::PopStyleColor(3);  // gray button style
      }

      // ── Block counter ──
      if (tape_loaded && tape_blocks > 0) {
        ImGui::SameLine(0, ui_dpi_px(4));
        char blockStr[32];
        snprintf(blockStr, sizeof(blockStr), "%d/%d",
                 g_host_tape.current_block + 1, tape_blocks);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.60f, 0.60f, 0.60f, 1.0f));
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(blockStr);
        ImGui::PopStyleColor();
      }

      // ── Tape waveform oscilloscope ──
      {
        // Reset state when tape is ejected
        if (!tape_loaded) {
          host_tape_clear_decoded();
        }

        ImGui::SameLine(0, ui_dpi_px(4));
        float const frameH = ImGui::GetFrameHeight();
        ImU32 const color_active = IM_COL32(0x00, 0xFF, 0x80, 0xFF);
        ImU32 const color_dim = IM_COL32(0x00, 0x40, 0x20, 0xFF);

        float const waveW = ui_dpi_px(100.0f);
        ImVec2 const cursor = ImGui::GetCursorScreenPos();
        float const yOff = (frameH - (frameH * 0.8f)) * 0.5f;
        ImVec2 const p0(cursor.x, cursor.y + yOff);
        float const boxH = frameH * 0.8f;
        ImVec2 const p1(p0.x + waveW, p0.y + boxH);

        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p0, p1, IM_COL32(0x10, 0x10, 0x10, 0xFF));
        dl->AddRect(p0, p1,
                    tape_playing ? IM_COL32(0x00, 0x80, 0x40, 0x80)
                                 : IM_COL32(0x00, 0x30, 0x18, 0x60));

        ImU32 const wave_color = tape_playing ? color_active : color_dim;
        constexpr int N = HostTapeView::kWaveSamples;
        float const stepX = waveW / static_cast<float>(N - 1);
        int const mode = imgui_state.tape_wave_mode;

        float yBot = p1.y - 2.0f;
        float yTop = p0.y + 2.0f;
        auto yForSample = [&](byte val) -> float { return val ? yTop : yBot; };
        int const oldest = g_host_tape.wave_head;

        if (mode == 0) {
          ImVec2 points[(N * 2) + 2];
          int nPoints = 0;
          float prevY = yForSample(g_host_tape.wave_buf[oldest]);
          points[nPoints++] = ImVec2(p0.x, prevY);
          for (int i = 1; i < N; i++) {
            int const idx = (oldest + i) % N;
            float const curX = p0.x + (i * stepX);
            float const curY = yForSample(g_host_tape.wave_buf[idx]);
            if (curY != prevY) {
              points[nPoints++] = ImVec2(curX, prevY);
              points[nPoints++] = ImVec2(curX, curY);
              prevY = curY;
            }
          }
          points[nPoints++] = ImVec2(p1.x, prevY);
          dl->AddPolyline(points, nPoints, wave_color, 0, 1.0f);
        } else {
          int const dN = HostTapeView::kDecodedSamples;
          int const dHead = g_host_tape.decoded_head;
          int visCount = static_cast<int>(waveW);
          visCount = std::min(visCount, dN);
          int const startIdx = (dHead - visCount + dN) % dN;
          ImU32 const col_one = tape_playing ? IM_COL32(0x00, 0xFF, 0x80, 0xFF)
                                             : IM_COL32(0x00, 0x44, 0x00, 0xFF);
          ImU32 const col_zero = tape_playing
                                     ? IM_COL32(0x00, 0x44, 0x00, 0xFF)
                                     : IM_COL32(0x00, 0x18, 0x00, 0xFF);
          for (int i = 0; i < visCount; i++) {
            int const idx = (startIdx + i) % dN;
            float const x = p0.x + (waveW - visCount) + i;
            ImU32 const c = g_host_tape.decoded_buf[idx] ? col_one : col_zero;
            dl->AddRectFilled(ImVec2(x, p0.y), ImVec2(x + 1.0f, p1.y), c);
          }
        }

        {
          const char* modeLabel = (mode == 0) ? "RAW" : "BITS";
          ImVec2 const labelSize = ImGui::CalcTextSize(modeLabel);
          ImVec2 const labelPos(p1.x - labelSize.x - 2.0f, p0.y + 1.0f);
          dl->AddText(labelPos, IM_COL32(0x80, 0x80, 0x80, 0xA0), modeLabel);
        }

        ImGui::Dummy(ImVec2(waveW, frameH));
        if (ImGui::IsItemClicked()) {
          imgui_state.tape_wave_mode = (imgui_state.tape_wave_mode + 1) % 2;
        }
        // Right-click: volume for the auto-armed tape data monitor (the
        // "screech"). Its own SDL stream — never the AY — so this scales only
        // that signal. Persisted as [sound] tape_data_volume.
        if (ImGui::BeginPopupContextItem("##tape_scope_ctx")) {
          ImGui::TextUnformatted("Tape data sound");
          // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
          // mutated (out-param/compound-assign/loop/reference)
          float vol = tape_line_out_volume() * 100.0f;
          ImGui::SetNextItemWidth(ui_dpi_px(140.0f));
          if (ImGui::SliderFloat("##tape_data_vol", &vol, 0.0f, 100.0f,
                                 "%.0f%%"))
            tape_line_out_set_volume(vol / 100.0f);
          ImGui::EndPopup();
        }
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip(
              "Left-click: cycle waveform (RAW pulse / decoded BITS)\n"
              "Right-click: tape data sound volume");
        }
      }
    }

    // ── Drive activity LEDs ──
    {
      float const frameH = ImGui::GetFrameHeight();
      const HostStatusView status = host_status();
      for (int drv = 0; drv < 2; drv++) {
        bool const active = drv == 0 ? status.drive_a_led : status.drive_b_led;
        t_drive const& drive = drv == 0 ? driveA : driveB;
        const char* driveLabel = drv == 0 ? "A:" : "B:";
        // Ask the medium, not the sector view: a flux-backed disc (.hfe/.scp/
        // .a2r) leaves drive.tracks at 0, which read here as "(no disk)" for a
        // disc the CPC was happily reading.
        const DriveMedium medium = drive_medium(drv);

        if (drv > 0) ImGui::SameLine(0, ui_dpi_px(12.0f));

        // Build display name
        std::string const disk_name =
            medium.present
                ? media_file_name(media_state(drv == 0 ? MediaSlot::DriveA
                                                       : MediaSlot::DriveB)
                                      .path)
                : "(no disk)";

        // Push unique ID per drive to avoid conflicts
        ImGui::PushID(100 + drv);  // offset IDs to avoid clashes with topbar

        ImGui::BeginGroup();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(driveLabel);
        ImGui::SameLine(0, ui_dpi_px(2.0f));

        // Draw LED
        ImVec2 const cursor = ImGui::GetCursorScreenPos();
        float const ledW = ui_dpi_px(16.0f);
        float const ledH = ui_dpi_px(8.0f);
        float const yOff = (frameH - ledH) * 0.5f;
        ImVec2 const p0(cursor.x, cursor.y + yOff);
        ImVec2 const p1(p0.x + ledW, p0.y + ledH);

        draw_status_led(ImGui::GetWindowDrawList(), p0, p1, active, 255, 0, 0);

        ImGui::Dummy(ImVec2(ledW, frameH));
        ImGui::SameLine(0, ui_dpi_px(4.0f));

        // Show track number when disk is loaded
        if (medium.present) {
          char trkStr[8];
          snprintf(trkStr, sizeof(trkStr), "T%02d",
                   static_cast<int>(drive.current_track));
          ImGui::PushStyleColor(ImGuiCol_Text,
                                ImVec4(0.60f, 0.60f, 0.60f, 1.0f));
          ImGui::AlignTextToFramePadding();
          ImGui::TextUnformatted(trkStr);
          ImGui::PopStyleColor();
          ImGui::SameLine(0, ui_dpi_px(4.0f));
        }

        // Show filename or "(no disk)" with marquee scrolling
        ImGui::PushStyleColor(
            ImGuiCol_Text, medium.present ? ImVec4(0.75f, 0.75f, 0.75f, 1.0f)
                                          : ImVec4(0.60f, 0.60f, 0.60f, 1.0f));
        ImGui::AlignTextToFramePadding();
        imgui_marquee_text(disk_name.c_str(), ui_dpi_px(120.0f));
        ImGui::PopStyleColor();
        ImGui::EndGroup();

        // Click on the whole group (label + LED + filename)
        if (ImGui::IsItemClicked()) {
          if (medium.present) {
            // Ask to confirm eject
            imgui_state.eject_confirm_drive = drv;
          } else {
            // Load disk. Per-drive filters: drive A takes the flux
            // containers, drive B must not (flux is drive-A-only — see
            // drive_extensions() in slotshandler.cpp).
            static const SDL_DialogFileFilter drive_a_filters[] = {
                {"Disk Images", "dsk;ipf;raw;scp;hfe;a2r;zip"}};
            static const SDL_DialogFileFilter drive_b_filters[] = {
                {"Disk Images", "dsk;ipf;raw;zip"}};
            const SDL_DialogFileFilter* disk_filters =
                drv == 0 ? drive_a_filters : drive_b_filters;
            auto act = drv == 0 ? FileDialogAction::LoadDiskA_LED
                                : FileDialogAction::LoadDiskB_LED;
            SDL_ShowOpenFileDialog(
                file_dialog_callback,
                // NOLINTNEXTLINE(performance-no-int-to-ptr): intentional
                // integer/pointer reinterpret for hardware/opaque handles
                reinterpret_cast<void*>(static_cast<intptr_t>(act)),
                mainSDLWindow, disk_filters, 1,
                dialog_folder(CPC.current_dsk_path).c_str(), false);
          }
        }

        ImGui::PopID();
      }
    }

    // ── M4 Board activity LED (green, only shown when M4 is enabled) ──
    if (g_m4board.enabled) {
      float const frameH = ImGui::GetFrameHeight();
      bool const active = g_m4board.activity_frames > 0;

      ImGui::SameLine(0, ui_dpi_px(12.0f));
      ImGui::BeginGroup();
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted("M4:");
      ImGui::SameLine(0, ui_dpi_px(2.0f));

      ImVec2 const cursor = ImGui::GetCursorScreenPos();
      float const ledW = ui_dpi_px(16.0f);
      float const ledH = ui_dpi_px(8.0f);
      float const yOff = (frameH - ledH) * 0.5f;
      ImVec2 const p0(cursor.x, cursor.y + yOff);
      ImVec2 const p1(p0.x + ledW, p0.y + ledH);

      draw_status_led(ImGui::GetWindowDrawList(), p0, p1, active, 0, 255, 0);

      ImGui::Dummy(ImVec2(ledW, frameH));

      // Show container name if inside a DSK (with marquee scrolling)
      if (g_m4board.container_type != M4Board::ContainerType::NONE) {
        ImGui::SameLine(0, ui_dpi_px(4.0f));
        // Cache the container filename — only changes on container open/close.
        static std::string cached_path;
        static std::string cached_fname;
        if (g_m4board.container_host_path != cached_path) {
          cached_path = g_m4board.container_host_path;
          auto pos = cached_path.find_last_of("/\\");
          cached_fname = (pos != std::string::npos)
                             ? cached_path.substr(pos + 1)
                             : cached_path;
        }
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.45f, 0.9f, 0.45f, 1.0f));
        ImGui::AlignTextToFramePadding();
        imgui_marquee_text(cached_fname.c_str(), ui_dpi_px(120.0f));
        ImGui::PopStyleColor();
      }

      ImGui::EndGroup();
    }

    // ── First-run empty-state hint ──
    // beads-mng: when no media is loaded anywhere, show an unobtrusive,
    // right-aligned dim hint so a fresh launch isn't a blank dead-end.
    if (!drive_medium(0).present && !drive_medium(1).present &&
        !media_state(MediaSlot::Tape).present && !user_cartridge_present()) {
      std::string const text = "Drop a file here, or press " +
                               host_chord_label(HostChord::OpenDisk) +
                               " or F1 to load";
      const char* hint = text.c_str();
      float const hint_w = ImGui::CalcTextSize(hint).x;
      ImGui::SameLine(ImGui::GetWindowWidth() - hint_w - 10.0f);
      ImGui::AlignTextToFramePadding();
      ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.60f, 0.60f, 0.60f, 1.0f));
      ImGui::TextUnformatted(hint);
      ImGui::PopStyleColor();
    }

    // ── Eject Disk confirmation popup ──
    // Latch the drive index when opening the popup — the popup may not
    // open until the next frame, and eject_confirm_drive could be reset
    // by the else branch before BeginPopupModal succeeds.
    static int popup_eject_drive = -1;

    // Clear Recent: destructive, spans four lists, and has no undo.
    if (imgui_state.confirm_clear_recent) {
      imgui_state.confirm_clear_recent = false;
      ImGui::OpenPopup("Clear Recent Files?");
    }
    if (ImGui::BeginPopupModal("Clear Recent Files?", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize)) {
      ImGui::TextUnformatted(
          "Forget every recent disk, tape, snapshot and cartridge?");
      ImGui::TextDisabled("This only clears the lists — no files are deleted.");
      ImGui::Spacing();
      if (ImGui::Button("Cancel", ImVec2(ui_dpi_px(90), ui_dpi_px(0))))
        ImGui::CloseCurrentPopup();
      ImGui::SetItemDefaultFocus();  // the safe choice is the default
      ImGui::SameLine();
      if (ImGui::Button("Clear", ImVec2(ui_dpi_px(90), ui_dpi_px(0)))) {
        const size_t cleared = CPC.mru_disks.size() + CPC.mru_tapes.size() +
                               CPC.mru_snaps.size() + CPC.mru_carts.size();
        CPC.mru_disks.clear();
        CPC.mru_tapes.clear();
        CPC.mru_snaps.clear();
        CPC.mru_carts.clear();
        imgui_toast_success("Cleared " + std::to_string(cleared) +
                            " recent files");
        ImGui::CloseCurrentPopup();
      }
      ImGui::EndPopup();
    }

    if (imgui_state.eject_confirm_drive >= 0) {
      popup_eject_drive = imgui_state.eject_confirm_drive;
      imgui_state.eject_confirm_drive = -1;
      ImGui::OpenPopup("Eject Disk?##sb");
    }
    if (ImGui::BeginPopupModal("Eject Disk?##sb", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize)) {
      const char* name = popup_eject_drive == 0 ? "A" : "B";
      ImGui::Text("Eject disk from drive %s?", name);
      ImGui::Spacing();
      if (ImGui::Button("Cancel", ImVec2(ui_dpi_px(80), ui_dpi_px(0)))) {
        popup_eject_drive = -1;
        ImGui::CloseCurrentPopup();
      }
      ImGui::SetItemDefaultFocus();  // keeping the disk is the safe choice
      ImGui::SameLine();
      if (ImGui::Button("Eject", ImVec2(ui_dpi_px(80), ui_dpi_px(0)))) {
        t_drive& drive = popup_eject_drive == 0 ? driveA : driveB;
        {
          CpcPauseLease lease;  // idle so the flush below is synchronous
          if (imgui_lease_ready(lease)) {
            dsk_eject(&drive);
            // dsk_eject only queues the FDC unmount; apply it now, while
            // the slot still names the outgoing disc, so any dirty sectors
            // are flushed back to it before we clear the path below (see
            // flush_dirty_media_unit — clearing first makes the flush a
            // silent no-op and drops unsaved writes).
            subcycle_bridge_apply_pending_media();
            slot_clear(popup_eject_drive == 0 ? CPC.driveA : CPC.driveB);
            lease.restore_run_state();
          }
        }
        popup_eject_drive = -1;
        ImGui::CloseCurrentPopup();
      }
      ImGui::EndPopup();
    }

    // ── Eject Tape confirmation popup ──
    if (imgui_state.eject_confirm_tape) {
      ImGui::OpenPopup("Eject Tape?##sb");
    }
    if (ImGui::BeginPopupModal("Eject Tape?##sb", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize)) {
      ImGui::TextUnformatted("Eject tape?");
      ImGui::Spacing();
      if (ImGui::Button("Cancel", ImVec2(ui_dpi_px(80), ui_dpi_px(0)))) {
        imgui_state.eject_confirm_tape = false;
        ImGui::CloseCurrentPopup();
      }
      ImGui::SetItemDefaultFocus();  // keeping the tape is the safe choice
      ImGui::SameLine();
      if (ImGui::Button("Eject", ImVec2(ui_dpi_px(80), ui_dpi_px(0)))) {
        int const rc = cpc_with_machine_held([] {
          tape_eject();
          CPC.tape.file.clear();
          tape_scan_blocks();  // of an empty deck: no blocks
          return 0;
        });
        if (rc != 0) {
          imgui_toast_error("Could not eject the tape: " +
                            media_error_text(rc));
        }
        imgui_state.eject_confirm_tape = false;
        ImGui::CloseCurrentPopup();
      }
      ImGui::EndPopup();
    } else {
      imgui_state.eject_confirm_tape = false;
    }
  }
  ImGui::End();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(4);
}

// ─────────────────────────────────────────────────
// Save-state slot helpers (pause-menu state manager)
// ─────────────────────────────────────────────────

// Directory holding numbered save-state slots, derived from CPC.snap_path.
// CPC.snap_path may or may not end in a separator, so normalise it.
namespace {
// Under the pref path when the snapshot folder cannot be written (an
// installed app's own folder, a read-only volume); empty when neither can.
// The grid asks for every slot on every frame, so the probe runs once per
// CPC.snap_path, not per call.
WritableDirCache g_state_slots_dir;

std::string state_slots_dir() {
  return g_state_slots_dir.get(CPC.snap_path, [](const std::string& snap) {
    std::string base = writable_dir_or(snap, koncpc_pref_dir);
    if (base.empty()) return base;
    if (base.back() != '/' && base.back() != '\\') base += '/';
    return base + "states/";
  });
}
}  // namespace

namespace {
// Empty when there is no slot folder (nothing could be written anywhere).
std::string state_slot_file(int i, const char* ext) {
  const std::string dir = state_slots_dir();
  if (dir.empty()) return {};
  return (std::filesystem::path(dir) / ("state" + std::to_string(i) + ext))
      .string();
}
}  // namespace

namespace {
std::string state_slot_path(int i) { return state_slot_file(i, ".sna"); }
}  // namespace

namespace {
std::string state_slot_png(int i) { return state_slot_file(i, ".png"); }
}  // namespace

// Raw RGBA thumbnail (".kthm") captured at save time for the pause-screen grid.
namespace {
std::string state_slot_thumb(int i) { return state_slot_file(i, ".kthm"); }
}  // namespace

// Per-slot thumbnail texture cache (slots 1..8 -> index 1..8; index 0 unused).
// `sig` is the thumbnail file's last-write-time count, used to detect
// staleness.
namespace {
struct SlotThumb {
  uintptr_t tex = 0;
  std::string sig;
};
SlotThumb g_slot_thumb[9];

// Free + clear a cached slot texture (e.g. before re-saving over it).
void invalidate_slot_thumb(int i) {
  if (i < 0 || i > 8) return;
  if (g_slot_thumb[i].tex) {
    video_free_rgba_texture(g_slot_thumb[i].tex);
    g_slot_thumb[i].tex = 0;
  }
  g_slot_thumb[i].sig.clear();
}
}  // namespace

// Public: free ALL cached slot thumbnail textures.  Called before
// video_shutdown() on a renderer switch so the GPU handles are freed against
// the live device and the grid reloads fresh textures from the new backend.
void imgui_invalidate_slot_thumbs() {
  for (int i = 0; i < 9; ++i) invalidate_slot_thumb(i);
}

namespace {
bool state_slot_exists(int i) {
  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  std::error_code ec;
  return std::filesystem::exists(state_slot_path(i), ec);
}
}  // namespace

// Last-write time of a slot, formatted "MMM DD HH:MM", or "" if missing.
namespace {
std::string state_slot_time(int i) {
  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  std::error_code ec;
  std::string const path = state_slot_path(i);
  if (!std::filesystem::exists(path, ec)) return "";
  auto ftime = std::filesystem::last_write_time(path, ec);
  if (ec) return "";
  // Portable file_time -> system_clock conversion (avoids C++20 clock_cast).
  auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
      ftime - std::filesystem::file_time_type::clock::now() +
      std::chrono::system_clock::now());
  std::time_t tt = std::chrono::system_clock::to_time_t(sctp);
  std::tm tm_buf{};
#ifdef _WIN32
  if (localtime_s(&tm_buf, &tt) != 0) return "";
#else
  if (localtime_r(&tt, &tm_buf) == nullptr) return "";
#endif
  char out[32];
  if (std::strftime(out, sizeof(out), "%b %d %H:%M", &tm_buf) == 0) return "";
  return out;
}
}  // namespace

namespace {
void save_state_slot(int i) {
  std::string const path = state_slot_path(i);
  if (path.empty()) {
    set_osd_message("Save state " + std::to_string(i) +
                    " failed: no folder can be written");
    return;
  }
  // The folder was made when it was chosen; made again in case it has been
  // removed since.
  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — out-param
  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::path(path).parent_path(),
                                      ec);
  int const rc = snapshot_save_alone(path);
  if (rc == 0) {
    video_request_window_screenshot(state_slot_png(i));
    // Capture a small raw-RGBA thumbnail for the pause-screen grid, then drop
    // the cached texture so the grid reloads the fresh image.
    video_capture_cpc_thumbnail(state_slot_thumb(i), 160);
    invalidate_slot_thumb(i);
    set_osd_message("Saved state " + std::to_string(i));
  } else {
    set_osd_message("Save state " + std::to_string(i) + " failed");
  }
}
}  // namespace

namespace {
bool load_state_slot(int i) {
  int const rc = snapshot_load_alone(state_slot_path(i));
  if (rc != 0) {
    imgui_toast_error("Could not load state " + std::to_string(i) + ": " +
                      media_error_text(rc));
    return false;
  }
  set_osd_message("Loaded state " + std::to_string(i));
  return true;
}
}  // namespace

// ─────────────────────────────────────────────────
// Menu
// ─────────────────────────────────────────────────

// The hub's media rows: the four loaders; Eject A / B / Tape, enabled per
// `media`, raising the same confirmation the Media menu and the status-bar LEDs
// do; then DevTools, which opens beside the hub (the machine stays paused).
// External linkage so the headless render test can draw the row on its own.
void imgui_render_hub_media_row(const HubMediaButtons& media, float width) {
  static constexpr struct {
    const char* label;
    FileDialogAction action;
  } kLoads[] = {
      {"Load Disk...", FileDialogAction::LoadDiskA},
      {"Load Tape...", FileDialogAction::LoadTape},
      {"Load Snapshot...", FileDialogAction::LoadSnapshot},
      {"Load Cartridge...", FileDialogAction::LoadCartridge},
  };
  float const half = (width - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
  for (int i = 0; i < IM_ARRAYSIZE(kLoads); ++i) {
    if (i % 2 != 0) ImGui::SameLine();
    if (ImGui::Button(kLoads[i].label, ImVec2(half, 0))) {
      koncpc_request_file_dialog(static_cast<int>(kLoads[i].action));
    }
  }
  float const third = (width - (ImGui::GetStyle().ItemSpacing.x * 2)) / 3.0f;
  for (int i = 0; i < 3; ++i) {
    if (i > 0) ImGui::SameLine();
    ImGui::BeginDisabled(!media.button[i].enabled);
    if (ImGui::Button(media.button[i].label, ImVec2(third, 0))) {
      if (i == 2) {
        imgui_state.eject_confirm_tape = true;
      } else {
        imgui_state.eject_confirm_drive = i;
      }
    }
    ImGui::EndDisabled();
  }
  std::string const devtools_lbl =
      "DevTools (" + koncpc_action_shortcut(KONCPC_DEVTOOLS) + ")";
  if (ImGui::Button(devtools_lbl.c_str(), ImVec2(width, 0))) {
    koncpc_menu_action(KONCPC_DEVTOOLS);
  }
}

// The F1 pause hub — external linkage: imgui_ui.h exposes it for the
// headless render tests.
void imgui_render_menu() {
  ImGuiViewport* mvp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(mvp->GetCenter(), ImGuiCond_Appearing,
                          ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowBgAlpha(0.85f);
  ImGui::SetNextWindowSize(ImVec2(ui_dpi_px(360), ui_dpi_px(0)));
  ImGui::SetNextWindowViewport(mvp->ID);

  // Darken the emulator behind the overlay (the classic dimmed pause backdrop).
  // Drawn on the background list so it sits over the CPC screen but under this
  // window.
  ImGui::GetBackgroundDrawList(mvp)->AddRectFilled(
      mvp->Pos, ImVec2(mvp->Pos.x + mvp->Size.x, mvp->Pos.y + mvp->Size.y),
      IM_COL32(0, 0, 0, 150));

  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  ImGuiWindowFlags flags =
      ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
      ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking |
      ImGuiWindowFlags_AlwaysAutoResize;

  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  bool menu_open = true;
  if (!ImGui::Begin("konCePCja", &menu_open, flags)) {
    if (!menu_open) imgui_close_menu();
    ImGui::End();
    return;
  }
  if (!menu_open) {
    imgui_close_menu();
    ImGui::End();
    return;
  }

  // Keyboard shortcuts within pause menu. A popup it opened counts as focused
  // too, and the keys are the popup's then. Escape does not repeat: the press
  // that closed a popup must not close the menu as well.
  bool action = false;
  if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
      !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup)) {
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
      imgui_close_menu();
      ImGui::End();
      return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_R)) {
      emulator_reset();
      action = true;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Q)) {
      imgui_state.show_quit_confirm = true;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_A)) {
      imgui_state.show_about = true;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F5)) {
      emulator_reset();
      action = true;
    }
  }

  float const bw = ImGui::GetContentRegionAvail().x;

  // ── Section 1: Transport ────────────────────────────────────────────
  ImGui::TextDisabled("PAUSED");
  ImGui::Spacing();

  // Enable keyboard navigation for this window (arrows/tab cycle buttons)
  bool const just_opened = imgui_state.menu_just_opened;
  if (just_opened) {
    ImGui::SetKeyboardFocusHere();
    imgui_state.menu_just_opened = false;
  }
  if (ImGui::Button("Resume (Esc)", ImVec2(bw, 0))) {
    action = true;
  }
  {
    float const half = (bw - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
    std::string const reset_lbl =
        "Reset (" + koncpc_action_shortcut(KONCPC_RESET) + ")";
    if (ImGui::Button(reset_lbl.c_str(), ImVec2(half, 0))) {
      emulator_reset();
      action = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Screenshot", ImVec2(half, 0))) {
      std::string const dir = writable_dir_or(CPC.sdump_dir, koncpc_pref_dir);
      if (dir.empty()) {
        set_osd_message("Screenshot failed: no folder can be written");
      } else {
        std::string const shot = (std::filesystem::path(dir) /
                                  ("screenshot_" + getDateString() + ".png"))
                                     .string();
        video_request_window_screenshot(shot);
        set_osd_message("Screenshot saved");
      }
    }
  }
  // The hub is where a paused user reaches for the debugger and for the
  // media they want out (beads-7sh). Ejects raise the same confirmation the
  // Media menu and the status-bar LEDs do; DevTools opens beside the hub, the
  // machine stays paused.
  imgui_render_hub_media_row(
      hub_media_buttons(flux_save_caps(0).present, flux_save_caps(1).present,
                        media_state(MediaSlot::Tape).present),
      bw);

  // ── Section 2: Status dashboard ─────────────────────────────────────
  ImGui::Separator();
  ImGui::TextDisabled("Status");
  ImGui::Spacing();

  auto basename_or_dash = [](const std::string& p) -> std::string {
    if (p.empty()) return "—";
    return std::filesystem::path(p).filename().string();
  };

  ImGui::Columns(2, "pause_status", false);
  ImGui::Text("Disk A:");
  ImGui::NextColumn();
  ImGui::TextDisabled(
      "%s", basename_or_dash(media_state(MediaSlot::DriveA).path).c_str());
  ImGui::NextColumn();
  ImGui::Text("Disk B:");
  ImGui::NextColumn();
  ImGui::TextDisabled(
      "%s", basename_or_dash(media_state(MediaSlot::DriveB).path).c_str());
  ImGui::NextColumn();
  ImGui::Text("Tape:");
  ImGui::NextColumn();
  ImGui::TextDisabled(
      "%s", basename_or_dash(media_state(MediaSlot::Tape).path).c_str());
  ImGui::NextColumn();
  ImGui::Text("Cartridge:");
  ImGui::NextColumn();
  ImGui::TextDisabled(
      "%s", basename_or_dash(media_state(MediaSlot::Cartridge).path).c_str());
  ImGui::NextColumn();

  static const char* const kModelNames[] = {"CPC 464", "CPC 664", "CPC 6128",
                                            "6128+"};
  const char* model_name =
      (CPC.model < IM_ARRAYSIZE(kModelNames)) ? kModelNames[CPC.model] : "?";
  ImGui::Text("Model:");
  ImGui::NextColumn();
  ImGui::TextDisabled("%s", model_name);
  ImGui::NextColumn();
  // Which file this session runs on: a checkout-local koncepcja.cfg used to
  // win silently over the user's profile config, with nothing in the app to
  // show it (beads-825s).
  ImGui::Text("Config file:");
  ImGui::NextColumn();
  ImGui::TextDisabled("%s", koncpc_config_file().empty()
                                ? "(none loaded)"
                                : koncpc_config_file().c_str());
  if (!koncpc_config_file().empty() && ImGui::IsItemHovered()) {
    ImGui::SetTooltip("%s", koncpc_config_file().c_str());
  }
  ImGui::NextColumn();
  ImGui::Text("RAM:");
  ImGui::NextColumn();
  ImGui::TextDisabled("%u KB", CPC.ram_size);
  ImGui::NextColumn();
  ImGui::Text("CRTC:");
  ImGui::NextColumn();
  ImGui::TextDisabled("%s", crtc_type_chip_name(CRTC.crtc_type));
  ImGui::NextColumn();

  // Uptime derived from the global frame counter (50 frames per second).
  dword const secs = dwFrameCountOverall / 50;
  ImGui::Text("Uptime:");
  ImGui::NextColumn();
  ImGui::TextDisabled("%u:%02u", secs / 60, secs % 60);
  ImGui::NextColumn();
  ImGui::Columns(1);

  // ── Section 3: Save-state manager ───────────────────────────────────
  ImGui::Separator();
  ImGui::TextDisabled("Save States");
  ImGui::Spacing();

  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  static int state_mode = 0;  // 0 = Load, 1 = Save
  // Save writes over a slot, so it is chosen anew each time the hub opens.
  if (just_opened) state_mode = 0;
  static int overwrite_slot = 0;  // the slot the question below is about
  ImGui::RadioButton("Load", &state_mode, 0);
  ImGui::SameLine();
  ImGui::RadioButton("Save", &state_mode, 1);
  ImGui::Spacing();

  const int kCols = 4;
  float const spacing = ImGui::GetStyle().ItemSpacing.x;
  float cell_w = (bw - (spacing * (kCols - 1))) / kCols;
  // Every slot is one uniform 4:3 cell (4 wide : 3 tall): the thumbnail (or a
  // dark "empty" fill) with the label centered on top — built in the loop.
  float const cell_h = cell_w * 3.0f / 4.0f;

  // Return a cached/ refreshed thumbnail texture for slot i, or 0 if none.
  auto slot_thumb_texture = [](int i) -> uintptr_t {
    // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
    // mutated (out-param/compound-assign/loop/reference)
    std::string tp = state_slot_thumb(i);
    // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
    // mutated (out-param/compound-assign/loop/reference)
    std::error_code ec;
    if (!std::filesystem::exists(tp, ec)) {
      invalidate_slot_thumb(i);
      return 0;
    }
    auto wt = std::filesystem::last_write_time(tp, ec);
    std::string const sig = ec ? std::string()
                               : std::to_string(static_cast<long long>(
                                     wt.time_since_epoch().count()));
    if (g_slot_thumb[i].tex && g_slot_thumb[i].sig == sig) {
      return g_slot_thumb[i].tex;  // cache hit
    }
    // Miss or stale: free old texture, reload from disk.
    invalidate_slot_thumb(i);
    std::vector<unsigned char> rgba;
    int tw = 0, th = 0;
    if (video_load_rgba_thumbnail(tp, rgba, tw, th)) {
      uintptr_t const tex = video_make_rgba_texture(rgba.data(), tw, th);
      if (tex) {
        g_slot_thumb[i].tex = tex;
        g_slot_thumb[i].sig = sig;
        return tex;
      }
    }
    return 0;
  };

  bool ask_overwrite = false;
  for (int i = 1; i <= 8; ++i) {
    bool const exists = state_slot_exists(i);
    std::string const when = exists ? state_slot_time(i) : std::string("Empty");
    uintptr_t const thumb = exists ? slot_thumb_texture(i) : 0;

    bool const disabled = (state_mode == 0 && !exists);
    if (disabled) ImGui::BeginDisabled();

    // Uniform 4:3 cell: an invisible button for hit-testing, then we paint the
    // image (or empty fill) and the centered label on top via the draw list.
    char id[16];
    snprintf(id, sizeof(id), "##slot%d", i);
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    bool const clicked = ImGui::InvisibleButton(id, ImVec2(cell_w, cell_h),
                                                ImGuiButtonFlags_EnableNav);
    bool const hovered = ImGui::IsItemHovered() || ImGui::IsItemFocused();
    ImVec2 const p1(p0.x + cell_w, p0.y + cell_h);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    if (thumb) {
      dl->AddImage(static_cast<ImTextureID>(thumb), p0, p1);
      // Scrim so the centered label stays readable over a bright frame.
      dl->AddRectFilled(p0, p1, IM_COL32(0, 0, 0, 70));
    } else {
      dl->AddRectFilled(p0, p1, IM_COL32(28, 28, 34, 255));
    }
    dl->AddRect(
        p0, p1,
        hovered ? IM_COL32(120, 170, 255, 255) : IM_COL32(80, 80, 90, 255),
        0.0f, 0, hovered ? 2.0f : 1.0f);

    // Centered label (normal font): slot number, then the date and time on
    // separate lines (or "Empty").
    auto draw_centered = [&](const char* str, float cy) {
      ImVec2 const ts = ImGui::CalcTextSize(str);
      ImVec2 const tp(p0.x + ((cell_w - ts.x) * 0.5f), cy);
      dl->AddText(ImVec2(tp.x + 1, tp.y + 1), IM_COL32(0, 0, 0, 200), str);
      dl->AddText(tp, IM_COL32(255, 255, 255, 255), str);
    };
    char num[8];
    snprintf(num, sizeof(num), "%d", i);
    std::string l_date = when, l_time;
    if (exists) {
      // when is "Mon DD HH:MM" — split the trailing time onto its own line.
      size_t const sp = when.find_last_of(' ');
      if (sp != std::string::npos) {
        l_date = when.substr(0, sp);
        l_time = when.substr(sp + 1);
      }
    }
    float const lh = ImGui::GetTextLineHeight();
    int const nlines = l_time.empty() ? 2 : 3;
    float const y0 = p0.y + ((cell_h - (lh * nlines)) * 0.5f);
    draw_centered(num, y0);
    draw_centered(l_date.c_str(), y0 + lh);
    if (!l_time.empty()) draw_centered(l_time.c_str(), y0 + (lh * 2.0f));

    if (clicked) {
      if (state_mode == 1 && exists) {
        overwrite_slot = i;
        ask_overwrite = true;
      } else if (state_mode == 1) {
        save_state_slot(i);
      } else if (exists && load_state_slot(i)) {
        action = true;  // on a failure the hub stays, with the other slots
      }
    }
    if (disabled) ImGui::EndDisabled();

    if (i % kCols != 0 && i != 8) ImGui::SameLine();
  }

  if (ask_overwrite) ImGui::OpenPopup("Overwrite state?");
  if (ImGui::BeginPopupModal("Overwrite state?", nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::Text("Slot %d holds a state from %s.", overwrite_slot,
                state_slot_time(overwrite_slot).c_str());
    ImGui::TextUnformatted("Saving here replaces it.");
    ImGui::Spacing();
    if (ImGui::Button("Cancel", ImVec2(ui_dpi_px(90), 0)) ||
        ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
      ImGui::CloseCurrentPopup();
    }
    ImGui::SetItemDefaultFocus();  // keeping the state is the safe choice
    ImGui::SameLine();
    if (ImGui::Button("Overwrite", ImVec2(ui_dpi_px(90), 0))) {
      save_state_slot(overwrite_slot);
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }

  ImGui::End();

  if (action) imgui_close_menu();
}

namespace {

// The About box renders every frame, not from inside imgui_render_menu():
// OpenPopup and BeginPopupModal only run on frames where their host
// renders, so hosting it in the F1 overlay meant the menubar item did
// nothing until that overlay was on screen.
void imgui_render_about() {
  // --- About popup ---
  if (imgui_state.show_about) {
    ImGui::OpenPopup("About konCePCja");
    imgui_state.show_about = false;
  }
  if (ImGui::BeginPopupModal("About konCePCja", nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::Text("konCePCja %s", VERSION_STRING);
    ImGui::Separator();
    ImGui::Text("Amstrad CPC Emulator");
    ImGui::Text("Clean-room, hardware-modelled emulation");
    ImGui::Spacing();
    ImGui::Text("Shortcuts:");
    ImGui::BulletText("%s - Menu", koncpc_action_shortcut(KONCPC_GUI).c_str());
    ImGui::BulletText("%s - DevTools",
                      koncpc_action_shortcut(KONCPC_DEVTOOLS).c_str());
    ImGui::BulletText("%s - Reset",
                      koncpc_action_shortcut(KONCPC_RESET).c_str());
    ImGui::BulletText("%s - Quit", koncpc_action_shortcut(KONCPC_EXIT).c_str());
    ImGui::BulletText("%s - Screenshot",
                      koncpc_action_shortcut(KONCPC_SCRNSHOT).c_str());
    ImGui::BulletText("%s - Command Palette",
                      host_chord_label(HostChord::CommandPalette).c_str());
    ImGui::BulletText("%s - Load Disk A...",
                      host_chord_label(HostChord::OpenDisk).c_str());
    ImGui::BulletText("%s - Save Snapshot...",
                      host_chord_label(HostChord::SaveSnapshot).c_str());
    ImGui::Spacing();
    if (ImGui::Button("OK", ImVec2(ui_dpi_px(120), ui_dpi_px(0)))) {
      ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("User Manual", ImVec2(ui_dpi_px(120), ui_dpi_px(0)))) {
      koncpc_help_open(0);
    }
    ImGui::EndPopup();
  }

  // --- Every shortcut, from the list the menus are made of ---
  if (imgui_state.show_shortcuts) {
    ImGui::OpenPopup("Keyboard Shortcuts");
    imgui_state.show_shortcuts = false;
  }
  if (ImGui::BeginPopupModal("Keyboard Shortcuts", nullptr,
                             ImGuiWindowFlags_AlwaysAutoResize)) {
    if (ImGui::BeginTable("shortcuts", 2, ImGuiTableFlags_SizingFixedFit)) {
      auto row = [](const std::string& keys, const char* what) {
        if (keys.empty()) return;
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(keys.c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(what);
      };
      for (const MenuAction& a : koncpc_menu_actions()) {
        if (a.title[0] != '\0') row(koncpc_action_shortcut(a.action), a.title);
      }
      row(host_chord_label(HostChord::CommandPalette), "Command Palette");
      row(host_chord_label(HostChord::OpenDisk), "Load Disk A...");
      row(host_chord_label(HostChord::SaveSnapshot), "Save Snapshot...");
      ImGui::EndTable();
    }
    ImGui::Spacing();
    if (ImGui::Button("Close", ImVec2(ui_dpi_px(120), 0))) {
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
}
}  // namespace

// ─────────────────────────────────────────────────
// Options
// ─────────────────────────────────────────────────

// No hardcoded video plugin list — combo is built dynamically from
// video_plugin_list.
namespace {
const char* scale_items[] = {"Fit window", "1x", "1.5x", "2x", "3x"};
}  // namespace
namespace {
const char* cpc_models[] = {"CPC 464", "CPC 664", "CPC 6128", "6128+"};
}  // namespace
namespace {
const char* ram_sizes[] = {"64 KB",  "128 KB", "192 KB", "256 KB",
                           "320 KB", "512 KB", "576 KB", "4160 KB (Yarek 4MB)"};
}  // namespace
namespace {
int ram_size_values[] = {64, 128, 192, 256, 320, 512, 576, 4160};
}  // namespace

namespace {
const char* crtc_type_labels[] = {
    "Auto (from CPC Model)", "Type 0 - HD6845S (Hitachi)",
    "Type 1 - UM6845R (UMC)", "Type 2 - MC6845 (Motorola)",
    "Type 3 - AMS40489 (Amstrad ASIC)"};
}  // namespace

// find_ram_index and find_sample_rate_index moved to imgui_ui_testable.h

namespace {
// Takes the ROM out of `slot`. The caller holds the machine. Same contract as
// the IPC `rom unload`: repoint BASIC first, unfit the board, and defer the
// free (a lock-free IPC reader may still hold the old pointer).
void unload_rom_slot(int slot) {
  if (GateArray.upper_ROM == static_cast<unsigned char>(slot)) {
    pbExpansionROM = pbROMhi;
    if (!(GateArray.ROM_config & 0x08)) {
      memory_set_read_bank(3, pbExpansionROM);
    }
  }
  subcycle_bridge_attach_rom_slot(slot, nullptr);
  cpc_defer_free(memmap_ROM[slot]);
  memmap_ROM[slot] = nullptr;
  CPC.rom_file[slot] = "";
}

// Cancel: the slots changed since Settings opened get their old ROM back.
void restore_rom_slots(const t_CPC& old) {
  if (imgui_state.options_rom_changed.none()) return;
  CpcPauseLease lease;
  if (!imgui_lease_ready(lease)) return;
  for (int i = 0; i < MAX_ROM_SLOTS; ++i) {
    if (!imgui_state.options_rom_changed[static_cast<size_t>(i)]) continue;
    std::string const& name = old.rom_file[i];
    // "DEFAULT" is AMSDOS, which a 464 does not have (emulator_init()).
    bool const amsdos = name == "DEFAULT";
    if (name.empty() || (amsdos && old.model == 0)) {
      unload_rom_slot(i);
    } else if (load_expansion_rom_slot(i, amsdos ? "amsdos.rom" : name) != 0 ||
               memmap_ROM[i] == nullptr) {
      imgui_toast_error("Could not put the ROM back in slot " +
                        std::to_string(i));
    }
    CPC.rom_file[i] = name;
  }
  imgui_state.options_rom_changed.reset();
  lease.restore_run_state();
}

// Mouse mode needs the pointer, which the window must not take while Settings
// is open: the mode is chosen there and the pointer goes with Apply or Save.
void capture_pointer(bool capture) {
  if (mainSDLWindow) SDL_SetWindowRelativeMouseMode(mainSDLWindow, capture);
}
}  // namespace

void imgui_render_options() {
  static bool first_open = true;
  static unsigned char old_crtc_type = 0;
  // The window's size when Options opened: what Cancel restores when the old
  // scale was Fit, which has no size of its own to recompute.
  static int old_win_w = 0;
  static int old_win_h = 0;
  static bool old_m4_enabled = false;
  static std::string old_m4_sd_path;
  static int old_m4_rom_slot = 0;
  static bool old_symbiface = false;
  // The F1 menu was on screen beside this window. It leaves its pause to us
  // when it closes first.
  static bool menu_seen = false;
  // What the Escape key would have closed when it was pressed.
  static bool escape_is_taken = false;
  // Height of the notices and buttons under the tabs, as last drawn.
  static float footer_h = 0.0f;
  // Peripheral enable flags that Options only ever captures-on-open and
  // restores-on-revert (no auto-start or other side logic, unlike M4 above);
  // table-driven so a new toggle is one array entry, not three edit sites.
  static bool* const kPeripheralToggles[] = {
      &g_smartwatch.enabled,
      &g_symbiface.enabled,
      &g_amdrum.enabled,
      &g_amx_mouse.enabled,
      &g_drive_sounds.disk_enabled,
      &g_drive_sounds.tape_enabled,
  };
  static constexpr size_t kPeripheralToggleCount =
      sizeof(kPeripheralToggles) / sizeof(kPeripheralToggles[0]);
  static bool old_peripheral_toggles[kPeripheralToggleCount] = {};
  static SerialConfig old_serial_config;
  static SerialConfig edited_serial_config;
  if (first_open) {
    if (mainSDLWindow) {
      CPC.scr_window =
          (SDL_GetWindowFlags(mainSDLWindow) & SDL_WINDOW_FULLSCREEN) ? 0 : 1;
    }
    imgui_state.old_cpc_settings = CPC;
    old_crtc_type = CRTC.crtc_type;
    old_win_w = 0;
    old_win_h = 0;
    // Fullscreen reports the display size, and Cancel with the old scale at
    // Fit would park that as the floating window size. Capture nothing then:
    // the revert skips the resize on a zero.
    if (mainSDLWindow &&
        !koncpc_main_window_is_fullscreen().value_or(CPC.scr_window == 0)) {
      SDL_GetWindowSize(mainSDLWindow, &old_win_w, &old_win_h);
    }
    old_m4_enabled = g_m4board.enabled;
    old_m4_sd_path = g_m4board.sd_root_path;
    old_m4_rom_slot = g_m4board.rom_slot;
    imgui_state.options_m4_sd_path = old_m4_sd_path;
    imgui_state.options_m4_rom_slot = old_m4_rom_slot;
    imgui_state.options_rom_changed.reset();
    old_symbiface = g_symbiface.enabled;
    menu_seen = false;
    escape_is_taken = false;
    footer_h = ImGui::GetFrameHeightWithSpacing() * 2.0f;
    capture_toggle_values(kPeripheralToggles, old_peripheral_toggles,
                          kPeripheralToggleCount);
    old_serial_config = g_serial_interface.get_config();
    edited_serial_config = old_serial_config;
    first_open = false;
  }
  if (imgui_state.show_menu) {
    menu_seen = true;
  } else if (!g_emu_paused.load(std::memory_order_acquire)) {
    menu_seen = false;  // its pause is over; a later stop is not the menu's
  }

  ImGuiViewport const* mvp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(mvp->GetCenter(), ImGuiCond_Appearing,
                          ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(
      ImVec2(ui_dpi_px(480), std::min(ui_dpi_px(500), mvp->WorkSize.y)),
      ImGuiCond_Appearing);
  ImGui::SetNextWindowViewport(mvp->ID);

  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  bool open = true;
  // "Settings", as the menus call it — the window was the last place still
  // titled "Options" after the rename (beads-59j).
  if (!ImGui::Begin("Settings", &open, ImGuiWindowFlags_NoCollapse)) {
    if (!open) {
      imgui_state.show_options = false;
      first_open = true;
    }
    ImGui::End();
    return;
  }

  // Each tab's contents scroll on their own, between the tab bar and the
  // buttons, so both stay in view.
  auto begin_tab = [](const char* label, OptionsTab tab) {
    if (!ImGui::BeginTabItem(
            label, nullptr,
            s_pending_options_tab == tab ? ImGuiTabItemFlags_SetSelected : 0)) {
      return false;
    }
    ImGui::BeginChild("body", ImVec2(0, -footer_h));
    return true;
  };
  auto end_tab = [] {
    ImGui::EndChild();
    ImGui::EndTabItem();
  };

  if (ImGui::BeginTabBar("OptionsTabs")) {
    // ── General Tab ──
    if (begin_tab("General", OptionsTab::General)) {
      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      int model = static_cast<int>(CPC.model);
      if (ImGui::Combo("CPC Model", &model, cpc_models,
                       IM_ARRAYSIZE(cpc_models))) {
        CPC.model = model;
      }

      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      int ram_idx = find_ram_index(CPC.ram_size);
      if (ImGui::Combo("RAM Size", &ram_idx, ram_sizes,
                       IM_ARRAYSIZE(ram_sizes))) {
        CPC.ram_size = ram_size_values[ram_idx];
      }

      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      int crtc = CPC.crtc_type + 1;
      if (ImGui::Combo("CRTC Type", &crtc, crtc_type_labels,
                       IM_ARRAYSIZE(crtc_type_labels))) {
        CPC.crtc_type = crtc - 1;
        // The machine still is the model Settings opened with.
        CRTC.crtc_type =
            crtc_type_to_fit(CPC.crtc_type, imgui_state.old_cpc_settings.model);
        if (subcycle::Machine* m = subcycle_bridge_machine())
          m->set_crtc_type(CRTC.crtc_type);
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "The video chip. Auto is the one the CPC Model came with.\nThe "
            "other choices stay for every model, also after a reset.");
      }

      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      bool limit = CPC.limit_speed != 0;
      if (ImGui::Checkbox("Limit Speed", &limit)) {
        CPC.limit_speed = limit ? 1 : 0;
      }

      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      bool frameskip = CPC.frameskip != 0;
      if (ImGui::Checkbox("Auto Frameskip", &frameskip)) {
        CPC.frameskip = frameskip ? 1 : 0;
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "Skip rendering frames when emulation falls behind 100%% "
            "speed.\nOnly has an effect when 'Limit Speed' is enabled.");
      }

      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      int speed = static_cast<int>(CPC.speed);
      if (ImGui::SliderInt("Speed", &speed, MIN_SPEED_SETTING,
                           MAX_SPEED_SETTING)) {
        CPC.speed = speed;
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "CPU clock speed in MHz (default: 4).\nHigher = faster emulation.");
      }

      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      bool printer = CPC.printer != 0;
      if (ImGui::Checkbox("Printer Capture", &printer)) {
        CPC.printer = printer ? 1 : 0;
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "Saves CPC printer output to:\n%s\nStarts with Apply or Save, and "
            "replaces that file each time.",
            CPC.printer_file.c_str());
      }

      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      bool sw = g_smartwatch.enabled;
      if (ImGui::Checkbox("SmartWatch RTC", &sw)) {
        g_smartwatch.enabled = sw;
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "Dobbertin SmartWatch (DS1216) in upper ROM socket.\nProvides "
            "real-time clock via host system time.");
      }

      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      bool sf2 = g_symbiface.enabled;
      if (ImGui::Checkbox("Symbiface II", &sf2)) {
        g_symbiface.enabled = sf2;
      }
      if (ImGui::IsItemHovered()) {
        auto const image = [](const std::string& path) {
          return path.empty() ? "(none)" : path.c_str();
        };
        ImGui::SetTooltip(
            "Symbiface II expansion (IDE + RTC + PS/2 Mouse).\nHard disc "
            "images, set in the config file under [peripheral]:\n"
            "ide_master: %s\nide_slave: %s\nThey are fitted with Apply or "
            "Save.",
            image(CPC.devices.ide_master), image(CPC.devices.ide_slave));
      }

      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      bool m4 = g_m4board.enabled;
      if (ImGui::Checkbox("M4 Board", &m4)) {
        g_m4board.enabled = m4;
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "M4 Board — Virtual WiFi/SD expansion.\nSee the M4 Board tab for "
            "full settings.");
      }

      imgui_render_update_settings(updater_view());

      end_tab();
    }

    // ── ROMs Tab ──
    if (begin_tab("ROMs", OptionsTab::ROMs)) {
      ImGui::Text("Expansion ROM Slots:");
      ImGui::Spacing();
      if (ImGui::BeginTable(
              "rom_slots", 5,
              ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("##status", ImGuiTableColumnFlags_WidthFixed,
                                16.0f);
        ImGui::TableSetupColumn("Slot", ImGuiTableColumnFlags_WidthFixed,
                                34.0f);
        ImGui::TableSetupColumn("File", ImGuiTableColumnFlags_WidthStretch,
                                1.0f);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch,
                                1.0f);
        ImGui::TableSetupColumn("##unload", ImGuiTableColumnFlags_WidthFixed,
                                24.0f);
        ImGui::TableHeadersRow();

        for (int i = 0; i < MAX_ROM_SLOTS; i++) {
          ImGui::PushID(i);
          ImGui::TableNextRow();

          bool const loaded = (memmap_ROM[i] != nullptr);
          // The M4 and the serial card fit their own ROM. It is theirs to
          // take out again.
          bool const device_rom =
              loaded &&
              (CPC.rom_file[i].empty() ||
               (g_m4board.rom_auto_loaded && i == g_m4board.rom_slot));

          // Status dot
          ImGui::TableSetColumnIndex(0);
          ImVec4 const dot_color = loaded ? ImVec4(0.2f, 0.8f, 0.2f, 1.0f)
                                          : ImVec4(0.5f, 0.5f, 0.5f, 0.5f);
          ImGui::TextColored(dot_color, loaded ? "●" : "○");

          // Slot number
          ImGui::TableSetColumnIndex(1);
          ImGui::Text("%d", i);

          // ROM filename (clickable to load)
          ImGui::TableSetColumnIndex(2);
          std::string display;
          if (device_rom) {
            display = "(peripheral's own)";
          } else if (CPC.rom_file[i].empty()) {
            display = "(empty)";
          } else if (CPC.rom_file[i] == "DEFAULT") {
            display =
                (CPC.model == 0) ? "(default - none)" : "amsdos.rom (default)";
          } else {
            // Show just the filename, not the full path
            size_t const sep = CPC.rom_file[i].find_last_of("/\\");
            display = (sep != std::string::npos)
                          ? CPC.rom_file[i].substr(sep + 1)
                          : CPC.rom_file[i];
          }
          if (display.length() > 24)
            display = "..." + display.substr(display.length() - 21);

          if (ImGui::Selectable(
                  display.c_str(), false,
                  device_rom ? ImGuiSelectableFlags_Disabled : 0)) {
            static const SDL_DialogFileFilter filters[] = {
                {"ROM files", "rom;bin"}};
            imgui_state.pending_rom_slot = i;
            SDL_ShowOpenFileDialog(
                file_dialog_callback,
                // NOLINTNEXTLINE(performance-no-int-to-ptr): intentional
                // integer/pointer reinterpret for hardware/opaque handles
                reinterpret_cast<void*>(
                    static_cast<intptr_t>(FileDialogAction::LoadROM)),
                mainSDLWindow, filters, 1, CPC.rom_path.c_str(), false);
          }
          if (!CPC.rom_file[i].empty() && ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", CPC.rom_file[i].c_str());
          }

          // Identified ROM name
          ImGui::TableSetColumnIndex(3);
          if (loaded) {
            std::string const id = rom_identify(memmap_ROM[i]);
            if (!id.empty()) {
              ImGui::TextColored(ImVec4(0.6f, 0.8f, 1.0f, 1.0f), "%s",
                                 id.c_str());
            }
          }

          // Unload button (slots 0-1 are system ROMs, protected)
          ImGui::TableSetColumnIndex(4);
          if (i < 2) {
            ImGui::TextDisabled("system");
          } else if (loaded && !device_rom) {
            if (ImGui::SmallButton("X")) {
              CpcPauseLease lease;
              if (imgui_lease_ready(lease)) {
                imgui_state.options_rom_changed.set(static_cast<size_t>(i));
                unload_rom_slot(i);
                lease.restore_run_state();
              }
            }
            if (ImGui::IsItemHovered()) {
              ImGui::SetTooltip("Unload ROM from slot %d", i);
            }
          }

          ImGui::PopID();
        }
        ImGui::EndTable();
      }
      end_tab();
    }

    // ── Video Tab ──
    if (begin_tab("Video", OptionsTab::Video)) {
      // Build combo dynamically from video_plugin_list, skipping hidden
      // entries. Group plugins by type with section headers.
      const char* preview = video_plugin_list[CPC.scr_style].name;
      if (ImGui::BeginCombo("Video Plugin", preview)) {
        const char* prev_group = nullptr;
        for (size_t i = 0; i < video_plugin_list.size(); i++) {
          if (video_plugin_list[i].hidden) continue;
          // Determine group from plugin name
          const char* name = video_plugin_list[i].name;
          const char* group;
          if (strncmp(name, "CRT", 3) == 0)
            group = "GPU — CRT Shaders";
          else if (strcmp(name, "Direct") == 0 ||
                   strcmp(name, "Direct (SDL)") == 0 ||
                   strcmp(name, "OpenGL scaling") == 0)
            group = "GPU — Direct";
          else
            group = "CPU — Software Scalers";
          if (!prev_group || strcmp(prev_group, group) != 0) {
            if (prev_group) ImGui::Spacing();
            ImGui::SeparatorText(group);
            prev_group = group;
          }
          bool const selected =
              (static_cast<int>(i) == static_cast<int>(CPC.scr_style));
          if (ImGui::Selectable(video_plugin_list[i].name, selected)) {
            koncpc_set_renderer(static_cast<int>(i));
          }
          if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "GPU plugins render on the graphics card (fast).\nCPU plugins "
            "compute pixels in software (slow at high res).");
      }

      if (strncmp(preview, "CRT", 3) == 0 &&
          CPC.workspace_layout == t_CPC::WorkspaceLayoutMode::Docked) {
        ImGui::TextDisabled("CRT shaders show in the Classic layout only.");
      }

      // Scale combo: 0 = Fit window, 1-4 = 1x-4x
      // scr_scale 0 means "fit window" (no fixed multiplier).
      int scale_idx = static_cast<int>(CPC.scr_scale);
      if (scale_idx < 0 || scale_idx > 4) scale_idx = 0;
      if (ImGui::Combo("Scale", &scale_idx, scale_items,
                       IM_ARRAYSIZE(scale_items))) {
        apply_scr_scale(scale_idx);
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "Fit window: CPC image fills available space.\n1x-4x: fixed pixel "
            "size (cropped if window is smaller).");
      }

      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      bool crt_aspect = CPC.scr_crt_aspect != 0;
      if (ImGui::Checkbox("CRT aspect ratio (4:3)", &crt_aspect)) {
        CPC.scr_crt_aspect = crt_aspect ? 1 : 0;
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "Stretch to 4:3 like a real CPC monitor.\nOff = square pixels "
            "(768:270 raw ratio).");
      }

      bool const colour = CPC.scr_tube == 0;
      if (ImGui::RadioButton("Colour", colour)) {
        CPC.scr_tube = 0;
      }
      ImGui::SameLine();
      if (ImGui::RadioButton("Mono (Green)", !colour)) {
        CPC.scr_tube = 1;
      }

      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      int intensity = static_cast<int>(CPC.scr_intensity);
      if (ImGui::SliderInt("Intensity", &intensity, 5, 15)) {
        CPC.scr_intensity = intensity;
        video_set_palette();
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "CRT phosphor brightness.\nHigher = brighter colours.");
      }

      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      bool scanlines = CPC.scr_scanlines != 0;
      if (ImGui::Checkbox("Scanlines", &scanlines)) {
        CPC.scr_scanlines = scanlines ? 1 : 0;
        if (scanlines && CPC.scr_oglscanlines == 0) CPC.scr_oglscanlines = 30;
      }
      if (scanlines) {
        // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
        // mutated (out-param/compound-assign/loop/reference)
        int sl_intensity = static_cast<int>(CPC.scr_oglscanlines);
        if (ImGui::SliderInt("Scanline Intensity", &sl_intensity, 0, 100)) {
          CPC.scr_oglscanlines = sl_intensity;
          video_set_palette();
        }
      }

      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      bool fps = CPC.scr_fps != 0;
      if (ImGui::Checkbox("Show FPS", &fps)) {
        CPC.scr_fps = fps ? 1 : 0;
      }

      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      // From the window, not the flag: after an OS-driven transition (macOS's
      // green button) the flag lags and the box would show the wrong state.
      bool fullscreen =
          koncpc_main_window_is_fullscreen().value_or(CPC.scr_window == 0);
      if (ImGui::Checkbox("Fullscreen", &fullscreen)) {
        CPC.scr_window = fullscreen ? 0 : 1;
        imgui_state.fullscreen_request = CPC.scr_window;
      }

      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      bool aspect = CPC.scr_preserve_aspect_ratio != 0;
      if (ImGui::Checkbox("Preserve Aspect Ratio", &aspect)) {
        CPC.scr_preserve_aspect_ratio = aspect ? 1 : 0;
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "When off, the CPC screen stretches\nto fill the entire window.");
      }

      end_tab();
    }

    // ── Audio Tab ──
    if (begin_tab("Audio", OptionsTab::Audio)) {
      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      bool snd = CPC.snd_enabled != 0;
      if (ImGui::Checkbox("Enable Sound", &snd)) {
        if (snd) {
          // Open/resume the device BEFORE raising the flag: the Z80 thread's
          // push gate keys on snd_enabled, and a session that booted with
          // sound off has no stream at all until audio_enable() creates one.
          audio_enable();
          CPC.snd_enabled = 1;
        } else {
          CPC.snd_enabled = 0;  // close the push gate first, then halt
          audio_pause();
        }
      }

      ImGui::TextDisabled("Playback format: 44100 Hz, 16-bit stereo (fixed)");
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "The sub-cycle audio engine has one native output format.");
      }

      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      int vol = static_cast<int>(CPC.snd_volume);
      if (ImGui::SliderInt("Volume", &vol, 0, 100)) {
        CPC.snd_volume = vol;
        audio_apply_volume();  // live: gain on the AY stream, host-side
      }

      ImGui::Separator();
      ImGui::Text("Peripherals");
      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      bool pp = CPC.snd_pp_device != 0;
      if (ImGui::Checkbox("Digiblaster", &pp)) {
        CPC.snd_pp_device = pp ? 1 : 0;
      }
      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      bool amdrum = g_amdrum.enabled;
      if (ImGui::Checkbox("AmDrum", &amdrum)) {
        g_amdrum.enabled = amdrum;
      }
      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      bool disk_snd = g_drive_sounds.disk_enabled;
      if (ImGui::Checkbox("Disk Drive Sounds", &disk_snd)) {
        g_drive_sounds.disk_enabled = disk_snd;
      }
      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      bool tape_snd = g_drive_sounds.tape_enabled;
      if (ImGui::Checkbox("Tape Sounds", &tape_snd)) {
        g_drive_sounds.tape_enabled = tape_snd;
      }

      end_tab();
    }

    // ── Input Tab ──
    if (begin_tab("Input", OptionsTab::Input)) {
      int keyboard = static_cast<int>(CPC.keyboard);
      const char* const cpc_langs[] = {"English", "French", "Spanish"};
      int const max_langs = IM_ARRAYSIZE(cpc_langs);
      if (static_cast<int>(CPC.keyboard) >= max_langs) keyboard = 0;
      if (ImGui::Combo("CPC Language", &keyboard, cpc_langs, max_langs)) {
        CPC.keyboard = keyboard;
      }

      // Host keyboard layout: the *.map that translates the host's physical
      // keys into CPC keys. It was config-file-only before this combo, so a
      // wrong value (a Spanish map on a US keyboard) sat invisible for weeks
      // with no way to notice it, let alone fix it, from inside the app.
      {
        static std::vector<std::string> s_layouts;
        static std::string s_scanned_path;
        if (s_scanned_path != CPC.resources_path) {
          s_layouts = InputMapper::host_layout_files(CPC.resources_path);
          s_scanned_path = CPC.resources_path;
        }
        if (ImGui::BeginCombo("Host Keyboard Layout", CPC.kbd_layout.c_str())) {
          for (const std::string& name : s_layouts) {
            bool const selected = name == CPC.kbd_layout;
            if (ImGui::Selectable(name.c_str(), selected) && !selected) {
              CPC.kbd_layout = name;
              koncpc_reload_host_keymap();
            }
            if (selected) ImGui::SetItemDefaultFocus();
          }
          ImGui::EndCombo();
        }
        ImGui::SetItemTooltip(
            "Which host keys produce which CPC keys. Pick the map matching\n"
            "your physical keyboard (keymap_us.map for a US layout).\n"
            "Applies immediately.");
      }

      int ksm = static_cast<int>(CPC.keyboard_support_mode);
      const char* const ksm_modes[] = {"Direct", "Buffered Until Read",
                                       "Min. 2 Frames"};
      int const max_ksm = IM_ARRAYSIZE(ksm_modes);
      if (ksm < 0 || ksm >= max_ksm) ksm = 0;
      if (ImGui::Combo("Keyboard Support Mode", &ksm, ksm_modes, max_ksm)) {
        CPC.keyboard_support_mode = static_cast<KeyboardSupportMode>(ksm);
      }

      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      // Three-way, not a checkbox: "keys drive the joystick" and "the stick
      // presses keys" are different things (see JoystickEmulation).
      static constexpr JoystickEmulation kJoyModes[] = {
          JoystickEmulation::None,
          JoystickEmulation::Keyboard,
          JoystickEmulation::Mouse,
          JoystickEmulation::JoystickToKeys,
      };
      static const char* const kJoyModeNames[] = {
          "Off",
          "Keys press joystick",
          "Mouse moves joystick",
          "Stick presses keys",
      };
      int joy_mode = 0;
      for (int i = 0; i < IM_ARRAYSIZE(kJoyModes); ++i) {
        if (CPC.joystick_emulation == kJoyModes[i]) joy_mode = i;
      }
      if (ImGui::Combo("Joystick Emulation", &joy_mode, kJoyModeNames,
                       IM_ARRAYSIZE(kJoyModeNames))) {
        // Releases what the old mode pressed and rebuilds the host map.
        set_joystick_emulation_mode(kJoyModes[joy_mode]);
        if (kJoyModes[joy_mode] != JoystickEmulation::Mouse)
          capture_pointer(false);
      }
      if (ImGui::IsItemHovered()) {
        std::string const key = koncpc_action_shortcut(KONCPC_JOY);
        ImGui::SetTooltip(
            "Keys press joystick: arrow keys move, Z = Fire 1, X = Fire 2.\n"
            "Mouse moves joystick: takes the pointer after Apply or Save.\n"
            "Stick presses keys: for games that do not read a joystick.\n"
            "%s steps through the modes and releases the pointer.",
            key.empty() ? "The Machine menu" : key.c_str());
      }
      // Which keys the stick presses, for games that never read the joystick
      // port. Editable here so the config file is not the only way in.
      if (CPC.joystick_emulation == JoystickEmulation::JoystickToKeys &&
          ImGui::TreeNode("Stick presses these keys")) {
        static const char* const kSlotLabels[6] = {
            "Up", "Down", "Left", "Right", "Fire 1", "Fire 2",
        };
        // The key events reach g_joy_key_capture straight from the event
        // pump; here the slots arm it and the finished binding lands.
        g_joy_key_capture.mark_shown();
        if (std::optional<JoyKeyBinding> const b =
                g_joy_key_capture.take_binding()) {
          // Base keysym (modifier not folded in) plus the modifiers held
          // when the key went down: the layout table is keyed by the pair.
          SDL_Keycode const code =
              SDL_GetKeyFromScancode(b->scancode, SDL_KMOD_NONE, true);
          CapriceKey const unmapped = static_cast<CapriceKey>(0xff);
          CapriceKey const key =
              CPC.InputMapper != nullptr
                  ? CPC.InputMapper->CPCkeyFromKeysym(code, b->mods)
                  : unmapped;
          if (isCPCKey(key)) {
            // A pad may hold the slot's old key: let it go first.
            controller_release_all();
            CPC.joy_to_keys[b->slot] = static_cast<int>(key);
          } else if (key != unmapped) {
            // An emulator command (F-keys and the like), not a CPC key: keep
            // waiting for a key the CPC has.
            g_joy_key_capture.arm(b->slot);
          }
        }
        // A click anywhere but on a slot button gives up the capture.
        bool const clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
        bool on_slot = false;
        for (int i = 0; i < 6; ++i) {
          ImGui::PushID(i);
          bool const capturing = (g_joy_key_capture.slot() == i);
          std::string const shown =
              capturing ? std::string("press a key...")
                        : InputMapper::CPCkeyToString(
                              static_cast<CapriceKey>(CPC.joy_to_keys[i]));
          if (ImGui::Button(shown.c_str(), ImVec2(ui_dpi_px(180), 0))) {
            g_joy_key_capture.arm(i);
          }
          on_slot = on_slot || ImGui::IsItemHovered();
          ImGui::SameLine();
          ImGui::TextUnformatted(kSlotLabels[i]);
          ImGui::PopID();
        }
        if (clicked && !on_slot) g_joy_key_capture.disarm();
        ImGui::TextDisabled(
            "Click a slot, then press the key, with Shift or Ctrl held if "
            "the CPC key needs it. A modifier on its own binds when "
            "released. Esc cancels.");
        ImGui::TreePop();
      }

      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      bool joysticks = CPC.joysticks != 0;
      if (ImGui::Checkbox("Use Real Joysticks", &joysticks)) {
        CPC.joysticks = joysticks ? 1 : 0;
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Takes effect with Apply or Save.");
      }

      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      bool amx = g_amx_mouse.enabled;
      if (ImGui::Checkbox("AMX Mouse", &amx)) {
        g_amx_mouse.enabled = amx;
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "AMX Mouse on joystick port.\nMaps host mouse to CPC joystick "
            "directions + buttons.");
      }

      end_tab();
    }

    // ── M4 Board Tab ──
    if (begin_tab("M4 Board", OptionsTab::M4)) {
      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      bool m4_en = g_m4board.enabled;
      if (ImGui::Checkbox("Enable M4 Board", &m4_en)) {
        g_m4board.enabled = m4_en;
      }
      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "M4 Board — Virtual WiFi/SD expansion\n\n"
            "Set a host directory as the virtual SD card, then reset.\n\n"
            "RSX commands (type in BASIC after reset):\n"
            "  |SD            Switch to SD card\n"
            "  |DISC          Switch back to disc drive\n"
            "  |DIR           List SD directory\n"
            "  |CD,\"path\"     Change directory\n"
            "  |ERA,\"file\"    Delete file\n"
            "  |REN,\"new\",\"old\" Rename file\n"
            "  |MKDIR,\"dir\"   Create directory\n\n"
            "After |SD, standard BASIC commands work:\n"
            "  CAT  LOAD\"file\"  SAVE\"file\"  RUN\"file\"");
      }

      if (m4_en) {
        // ── SD Card ──
        ImGui::Separator();
        ImGui::TextDisabled("SD Card");

        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 80.0f);
        char sd_buf[512];
        std::string const& sd_path = imgui_state.options_m4_sd_path;
        snprintf(sd_buf, sizeof(sd_buf), "%s", sd_path.c_str());
        ImGui::InputText("##m4sd", sd_buf, sizeof(sd_buf),
                         ImGuiInputTextFlags_ReadOnly);
        ImGui::SameLine();
        if (ImGui::Button("Browse##m4sd")) {
          const char* default_loc = sd_path.empty() ? nullptr : sd_path.c_str();
          SDL_ShowOpenFolderDialog(
              file_dialog_callback,
              // NOLINTNEXTLINE(performance-no-int-to-ptr): intentional
              // integer/pointer reinterpret for hardware/opaque handles
              reinterpret_cast<void*>(
                  static_cast<intptr_t>(FileDialogAction::SelectM4SDFolder)),
              mainSDLWindow, default_loc, false);
        }
        if (sd_path.empty()) {
          ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f),
                             "No SD directory set");
        }

        int slot = imgui_state.options_m4_rom_slot;
        ImGui::SetNextItemWidth(ui_dpi_px(80.0f));
        if (ImGui::InputInt("ROM Slot##m4", &slot, 1, 1)) {
          slot = std::max(slot, 0);
          slot = std::min(slot, 31);
          imgui_state.options_m4_rom_slot = slot;
        }
        if (!CPC.rom_file[slot].empty()) {
          ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f),
                             "Slot %d has a ROM; the M4's replaces it.", slot);
        }

        // ── Status ──
        ImGui::Separator();
        ImGui::TextDisabled("Status");

        bool const active = g_m4board.activity_frames > 0;
        ImVec4 const led_color = active ? ImVec4(0.2f, 0.9f, 0.2f, 1.0f)
                                        : ImVec4(0.4f, 0.4f, 0.4f, 1.0f);
        ImGui::TextColored(led_color, "%s", active ? "SD Active" : "SD Idle");
        ImGui::SameLine(0, 16);
        ImGui::TextDisabled("Dir: %s", g_m4board.current_dir.get().c_str());

        int open_count = 0;
        for (auto& open_file : g_m4board.open_files) {
          if (open_file) open_count++;
        }
        ImGui::Text("Open files: %d/%d", open_count,
                    M4Board::MAX_FILES - 1);  // 0 is no descriptor
        if (!g_m4board.last_filename.empty()) {
          ImGui::SameLine(0, 16);
          ImGui::TextDisabled("Last: %s", g_m4board.last_filename.c_str());
        }
        if (g_m4board.cmd_count > 0) {
          ImGui::Text("Commands: %d", g_m4board.cmd_count.load());
        }

        // Network status
        ImGui::Text("Network: %s",
                    g_m4board.network_enabled ? "enabled" : "disabled");
        ImGui::SameLine(0, 16);
        int sock_count = 0;
        for (int const socket : g_m4board.sockets) {
          if (socket != M4Board::INVALID_SOCK) sock_count++;
        }
        ImGui::TextDisabled("Sockets: %d/%d", sock_count,
                            M4Board::MAX_SOCKETS - 1);  // 0 is no socket

        // ── HTTP Server ──
        ImGui::Separator();
        ImGui::TextDisabled("HTTP Server");

        int http_port = CPC.m4_http_port;
        ImGui::SetNextItemWidth(ui_dpi_px(140.0f));
        if (ImGui::InputInt("HTTP Port##m4http", &http_port, 1, 100)) {
          http_port = std::max(http_port, 1024);
          http_port = std::min(http_port, 65535);
          CPC.m4_http_port = http_port;
        }

        char ip_buf[64];
        snprintf(ip_buf, sizeof(ip_buf), "%s", CPC.m4_bind_ip.c_str());
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 80.0f);
        if (ImGui::InputText("Bind IP##m4ip", ip_buf, sizeof(ip_buf))) {
          CPC.m4_bind_ip = ip_buf;
        }
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip(
              "IP address to bind the HTTP server to.\n\n"
              "127.0.0.1 — localhost only (default)\n"
              "0.0.0.0   — all interfaces (LAN-accessible)\n"
              "127.0.0.2 — dedicated loopback address:\n"
              "  macOS: works without root\n"
              "  Linux: needs: sudo ip addr add 127.0.0.2/8 dev lo\n"
              "  Windows: needs admin\n"
              "Falls back to 127.0.0.1 if the address is unavailable.");
        }
        if (!CPC.m4_bind_ip.empty() && CPC.m4_bind_ip != "localhost" &&
            !net::is_ipv4(CPC.m4_bind_ip)) {
          ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f),
                             "Not an IP address: 127.0.0.1 will be used");
        }

        if (g_m4_http.is_running()) {
          ImGui::TextColored(ImVec4(0.2f, 0.9f, 0.2f, 1.0f),
                             "Listening on %s:%d", g_m4_http.bind_ip().c_str(),
                             g_m4_http.port());
          ImGui::SameLine();
          if (ImGui::SmallButton("Stop##m4http")) {
            g_m4_http.stop();
          }
          ImGui::SameLine();
          if (ImGui::SmallButton("Open in Browser##m4http")) {
            char url[128];
            snprintf(url, sizeof(url), "http://%s:%d/",
                     g_m4_http.bind_ip().c_str(), g_m4_http.port());
            SDL_OpenURL(url);
          }
        } else {
          ImGui::TextColored(ImVec4(0.6f, 0.6f, 0.6f, 1.0f),
                             "HTTP server stopped");
          ImGui::SameLine();
          if (ImGui::SmallButton("Start##m4http") &&
              !g_m4_http.start(CPC.m4_http_port, CPC.m4_bind_ip)) {
            imgui_toast_error("The M4 web server found no free port from " +
                              std::to_string(CPC.m4_http_port) + " up");
          }
        }

        // ── Port Forwarding ──
        ImGui::Separator();
        ImGui::TextDisabled("Port Forwarding");
        ImGui::TextWrapped(
            "When CPC software binds a port (C_NETBIND), the emulator maps it "
            "to a host port. User overrides (white) are persisted; "
            "auto-assigned (gray) are not.");

        if (ImGui::BeginTable("##m4ports", 5,
                              ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                  ImGuiTableFlags_SizingFixedFit)) {
          ImGui::TableSetupColumn("CPC Port", ImGuiTableColumnFlags_WidthFixed,
                                  70.0f);
          ImGui::TableSetupColumn("Host Port", ImGuiTableColumnFlags_WidthFixed,
                                  70.0f);
          ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed,
                                  50.0f);
          ImGui::TableSetupColumn("Source", ImGuiTableColumnFlags_WidthFixed,
                                  50.0f);
          ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch);
          ImGui::TableHeadersRow();

          auto mappings = g_m4_http.get_port_mappings_snapshot();
          for (size_t mi = 0; mi < mappings.size(); mi++) {
            const auto& pm = mappings[mi];
            ImGui::PushID(static_cast<int>(mi));
            ImGui::TableNextRow();
            ImVec4 const color = pm.user_override ? ImVec4(1, 1, 1, 1)
                                                  : ImVec4(0.6f, 0.6f, 0.6f, 1);

            ImGui::TableNextColumn();
            ImGui::TextColored(color, "%d", pm.cpc_port);

            ImGui::TableNextColumn();
            ImGui::TextColored(color, "%d", pm.host_port);

            ImGui::TableNextColumn();
            ImGui::TextColored(pm.active ? ImVec4(0.2f, 0.9f, 0.2f, 1)
                                         : ImVec4(0.5f, 0.5f, 0.5f, 1),
                               "%s", pm.active ? "active" : "idle");

            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", pm.user_override ? "user" : "auto");

            ImGui::TableNextColumn();
            if (!pm.description.empty()) {
              ImGui::TextDisabled("%s", pm.description.c_str());
            }
            if (pm.user_override) {
              ImGui::SameLine();
              if (ImGui::SmallButton("X")) {
                g_m4_http.remove_port_mapping(pm.cpc_port);
              }
              if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Remove user override");
            }
            ImGui::PopID();
          }
          ImGui::EndTable();
        }

        // Add manual mapping row
        // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — &var passed
        // to ImGui as a mutable in/out pointer
        static int new_cpc_port = 80;
        // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — &var passed
        // to ImGui as a mutable in/out pointer
        static int new_host_port = 8080;
        ImGui::SetNextItemWidth(ui_dpi_px(70.0f));
        ImGui::InputInt("##newcpc", &new_cpc_port, 0, 0);
        ImGui::SameLine();
        ImGui::TextDisabled("->");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ui_dpi_px(70.0f));
        ImGui::InputInt("##newhost", &new_host_port, 0, 0);
        ImGui::SameLine();
        if (ImGui::SmallButton("Add Mapping")) {
          if (new_cpc_port > 0 && new_cpc_port <= 65535 && new_host_port > 0 &&
              new_host_port <= 65535) {
            g_m4_http.set_port_mapping(static_cast<uint16_t>(new_cpc_port),
                                       static_cast<uint16_t>(new_host_port),
                                       true);
          }
        }
      }

      end_tab();
    }

    // ── Serial Interface Tab ──
    if (begin_tab("Serial Interface", OptionsTab::Serial)) {
      SerialConfig& cfg = edited_serial_config;
      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      bool serial_en = cfg.enabled;

      if (ImGui::Checkbox("Enable Serial Interface", &serial_en)) {
        cfg.enabled = serial_en;
      }

      if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "Serial Interface — AMSIf-compatible serial port emulation\n\n"
            "Emulates Z80 DART (Z8470) and Intel 8253 at ports $FADx/$FBDx.\n"
            "Supports backends: file, host serial, null modem, TCP, plotter.\n"
            "Plotter: use GSX driver DDHP7470.PRL on CPC to output SVG.");
      }

      ImGui::Separator();

      // Backend type selection
      const char* const backend_types[] = {"Null",        "File",
                                           "Host Serial", "Null Modem",
                                           "TCP Socket",  "HP-GL Plotter"};
      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      int current_backend = static_cast<int>(cfg.backend_type);
      ImGui::SetNextItemWidth(ui_dpi_px(150.0f));
      if (ImGui::Combo("Backend", &current_backend, backend_types,
                       IM_ARRAYSIZE(backend_types))) {
        cfg.backend_type = static_cast<SerialBackendType>(current_backend);
      }

      // Backend-specific options
      ImGui::Spacing();
      ImGui::TextDisabled("Connection Settings");

      switch (cfg.backend_type) {
        case SerialBackendType::File: {
          char input_buf[256] = {};
          char output_buf[256] = {};
          snprintf(input_buf, sizeof(input_buf), "%s", cfg.input_file.c_str());
          snprintf(output_buf, sizeof(output_buf), "%s",
                   cfg.output_file.c_str());

          ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
          if (ImGui::InputText("Input File##serial", input_buf,
                               sizeof(input_buf))) {
            cfg.input_file = input_buf;
          }
          ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
          if (ImGui::InputText("Output File##serial", output_buf,
                               sizeof(output_buf))) {
            cfg.output_file = output_buf;
          }
          break;
        }

        case SerialBackendType::HostSerial: {
          char device_buf[256] = {};
          snprintf(device_buf, sizeof(device_buf), "%s",
                   cfg.device_path.c_str());

          ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 100.0f);
          if (ImGui::InputText("Device##serial", device_buf,
                               sizeof(device_buf))) {
            cfg.device_path = device_buf;
          }
          ImGui::SameLine();
          if (ImGui::Button("List Ports##serial")) {
            auto ports = HostSerialBackend::list_ports();
            if (ports.empty()) {
              ImGui::OpenPopup("No Serial Ports");
            } else {
              ImGui::OpenPopup("Select Serial Port");
            }
          }

          // Port selection popup
          if (ImGui::BeginPopup("Select Serial Port")) {
            auto ports = HostSerialBackend::list_ports();
            for (const auto& port : ports) {
              if (ImGui::Selectable(port.c_str())) {
                cfg.device_path = port;
              }
            }
            ImGui::EndPopup();
          }
          if (ImGui::BeginPopup("No Serial Ports")) {
            ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f),
                               "No serial ports found");
            ImGui::EndPopup();
          }
          break;
        }

        case SerialBackendType::TcpSocket: {
          char host_buf[256] = {};
          snprintf(host_buf, sizeof(host_buf), "%s", cfg.tcp_host.c_str());

          ImGui::SetNextItemWidth(ui_dpi_px(200.0f));
          if (ImGui::InputText("Host##serial", host_buf, sizeof(host_buf))) {
            cfg.tcp_host = host_buf;
          }
          ImGui::SameLine();
          int port = cfg.tcp_port;
          ImGui::SetNextItemWidth(ui_dpi_px(80.0f));
          if (ImGui::InputInt("Port##serial", &port, 1, 100)) {
            port = std::max(port, 1);
            port = std::min(port, 65535);
            cfg.tcp_port = static_cast<uint16_t>(port);
          }
          break;
        }

        case SerialBackendType::NullModem:
          ImGui::TextColored(ImVec4(0.7f, 0.7f, 0.7f, 1.0f),
                             "Loopback mode - connect two emulated instances");
          break;

        case SerialBackendType::Null:
        default:
          ImGui::TextColored(ImVec4(0.7f, 0.7f, 0.7f, 1.0f),
                             "All data is dropped (null backend)");
          break;

        case SerialBackendType::Plotter:
          ImGui::TextColored(ImVec4(0.7f, 0.7f, 0.7f, 1.0f),
                             "HP 7470A plotter - outputs SVG");
          ImGui::Text("Enable and use GSX driver + DDHP7470.PRL on CPC.");
          break;
      }

      // Common settings
      ImGui::Spacing();
      ImGui::Separator();
      ImGui::TextDisabled("Serial Settings");

      const char* baud_items =
          "300\01200\02400\04800\09600\019200\038400\057600\0115200";
      int baud_idx = 4;  // default 9600
      int const baud = cfg.baud_rate;
      const int baud_rates[] = {300,   1200,  2400,  4800,  9600,
                                19200, 38400, 57600, 115200};
      for (int i = 0; i < 9; i++) {
        if (baud_rates[i] == baud) {
          baud_idx = i;
          break;
        }
      }
      ImGui::SetNextItemWidth(ui_dpi_px(120.0f));
      if (ImGui::Combo("Baud Rate##serial", &baud_idx, baud_items)) {
        cfg.baud_rate = baud_rates[baud_idx];
      }

      ImGui::Spacing();
      ImGui::TextDisabled("Serial changes take effect with Apply or Save.");

      // Status
      ImGui::Spacing();
      ImGui::Separator();
      ImGui::TextDisabled("Status");
      if (auto backend = g_serial_interface.backend()) {
        const Rs232Regs card = serial_card_regs();
        ImGui::Text("Backend: %s", backend->name().c_str());
        ImGui::Text("Status: %s", backend->status().c_str());
        ImGui::Text("TX Empty: %s", (card.rr0 & 0x04) ? "Yes" : "No");
        ImGui::Text("RX Available: %s", (card.rr0 & 0x01) ? "Yes" : "No");
      } else {
        ImGui::TextColored(ImVec4(0.8f, 0.8f, 0.8f, 1.0f),
                           "Serial interface disabled");
      }

      end_tab();
    }

    ImGui::EndTabBar();
  }
  // Deep-link consumed: the target tab (if any) has been selected this frame.
  s_pending_options_tab = OptionsTab::None;

  float const footer_top = ImGui::GetCursorPosY();
  ImGui::Separator();
  ImGui::Spacing();

  // Changing any of these rebuilds the machine: emulator_init() wipes RAM and
  // cold-boots the CPC. Computed once, because Save and Apply have to agree on
  // what forces it — they each carried their own copy of this condition.
  // Enabling the serial interface belongs here: g_si_rom.load() runs only
  // inside emulator_init(), so without a rebuild the backend comes up with no
  // RSX ROM mapped and the banner's claim to list what restarts is false.
  bool const serial_config_changed = edited_serial_config != old_serial_config;
  bool const m4_setup_changed =
      imgui_state.options_m4_sd_path != old_m4_sd_path ||
      imgui_state.options_m4_rom_slot != old_m4_rom_slot;
  const bool needs_restart = options_needs_restart(
      imgui_state.old_cpc_settings.model, CPC.model,
      imgui_state.old_cpc_settings.ram_size, CPC.ram_size,
      imgui_state.old_cpc_settings.keyboard, CPC.keyboard, old_m4_enabled,
      g_m4board.enabled, m4_setup_changed, serial_config_changed);
  const ImVec4 kWarn(0.95f, 0.75f, 0.2f, 1.0f);

  // Say so before it happens, rather than rebooting under the user. A restart
  // loses no disk changes: the bridge saves both discs first.
  if (needs_restart) {
    ImGui::TextColored(kWarn,
                       "These settings restart the CPC — RAM is cleared.");
    if (driveAltered()) {
      ImGui::TextUnformatted("Changes to a disk are saved to its file first.");
    }
    ImGui::Spacing();
  }

  // Settings never pauses the CPC, so closing it runs the CPC only to end the
  // pause of an F1 menu that closed meanwhile; a breakpoint's stop stays.
  auto close_options = [] {
    imgui_state.show_options = false;
    if (menu_seen && !imgui_state.show_menu) cpc_run();
    first_open = true;
  };

  // One commit path for both buttons; `save_to_file` is the only difference.
  auto commit_options = [&](bool save_to_file) {
    t_CPC const& old_cpc = imgui_state.old_cpc_settings;
    if (m4_setup_changed) {
      g_m4board.sd_root_path = imgui_state.options_m4_sd_path;
      g_m4board.rom_slot = imgui_state.options_m4_rom_slot;
    }
    SerialConfig const previous_serial = g_serial_interface.get_config();
    g_serial_interface.set_config(edited_serial_config);
    int const rc = needs_restart ? koncpc_rebuild_machine() : 0;
    if (rc != 0) {
      g_serial_interface.set_config(previous_serial);
      if (m4_setup_changed) {
        g_m4board.sd_root_path = old_m4_sd_path;
        g_m4board.rom_slot = old_m4_rom_slot;
      }
      // A refusal (Z80 thread stuck) returned before the bridge was stopped:
      // the old backend is still wired into the live machine, so it must not
      // be replaced. Any other failure happened after the teardown and needs
      // the previous backend reopened.
      if (rc != ERR_Z80_NOT_IDLE) g_serial_interface.apply_config();
      // A half-built machine — a missing ROM, say — must not be reported as
      // success and must not be resumed. Leave the dialog open on it.
      imgui_toast_error(rebuild_failure_text(
          rc,
          "Could not rebuild the CPC with these settings; check the ROM "
          "paths"));
      return;
    }
    if (CPC.printer != old_cpc.printer && !koncpc_apply_printer_setting()) {
      imgui_toast_error("Could not write the printer file: " +
                        CPC.printer_file);
    }
    if (g_symbiface.enabled && !old_symbiface) {
      std::string failed;
      if (!koncpc_mount_ide_images(failed)) {
        imgui_toast_error("Could not use the hard disc image: " + failed);
      }
    }
    if (CPC.joysticks != old_cpc.joysticks &&
        !koncpc_apply_joysticks_setting()) {
      imgui_toast_error("Could not start joystick support");
    }
    if (CPC.joystick_emulation != old_cpc.joystick_emulation) {
      capture_pointer(CPC.joystick_emulation == JoystickEmulation::Mouse);
    }
    if (save_to_file) {
      koncpc_save_live_configuration(getConfigurationFilename(true));
      // Options▸Save is a deliberate persist of printer/scr_window — refresh
      // the intent snapshot so cleanExit / MRU write-backs do not undo it.
      koncpc_capture_config_intent();
    }
    // Auto-START only on Save, and only when M4 was just enabled, so a
    // manual "Stop" in the UI stays effective.
    if (save_to_file && g_m4board.enabled && !old_m4_enabled &&
        !g_m4board.sd_root_path.empty() && !g_m4_http.is_running()) {
      g_m4_http.start(CPC.m4_http_port, CPC.m4_bind_ip);
    }
    // STOP regardless of Save/Apply: leaving the server publishing a disabled
    // board's SD directory is the surprising half of the asymmetry.
    if (!g_m4board.enabled && g_m4_http.is_running()) g_m4_http.stop();
    update_cpc_speed();
    video_set_palette();
    close_options();
  };

  // Discard the edits and put back what was live when the dialog opened. Three
  // routes need this — the button, Escape, and the window's X — and each used
  // to carry its own copy.
  auto revert_options = [&]() {
    OptionsRevertPlan const plan = options_revert_plan(
        CPC.scr_scale, imgui_state.old_cpc_settings.scr_scale, CPC.scr_style,
        imgui_state.old_cpc_settings.scr_style, CPC.kbd_layout,
        imgui_state.old_cpc_settings.kbd_layout);
    imgui_state.fullscreen_request = imgui_state.old_cpc_settings.scr_window;
    // The joystick mode combo rebuilt the host map live; a reverted mode has
    // to rebuild it again, and let go of what the edited mode or bindings
    // pressed, before the copy below changes them.
    t_CPC const& old_cpc = imgui_state.old_cpc_settings;
    if (old_cpc.joystick_emulation != CPC.joystick_emulation) {
      set_joystick_emulation_mode(old_cpc.joystick_emulation);
      capture_pointer(old_cpc.joystick_emulation == JoystickEmulation::Mouse);
    } else if (!std::equal(std::begin(CPC.joy_to_keys),
                           std::end(CPC.joy_to_keys),
                           std::begin(old_cpc.joy_to_keys))) {
      controller_release_all();
    }
    options_revert_settings(CPC, old_cpc);
    restore_rom_slots(old_cpc);
    // The host keymap was reloaded live when the combo changed; a reverted
    // kbd_layout has to reach the live map the same way.
    if (plan.reload_host_keymap) koncpc_reload_host_keymap();
    // The Scale combo resized the window live; copying scr_scale back does
    // not shrink it again (beads-ydkw).
    if (plan.rescale_window) apply_scr_scale(static_cast<int>(CPC.scr_scale));
    if (plan.restore_window_size && mainSDLWindow && old_win_w > 0 &&
        old_win_h > 0) {
      SDL_SetWindowSize(mainSDLWindow, old_win_w, old_win_h);
    }
    CRTC.crtc_type = old_crtc_type;
    if (subcycle::Machine* m = subcycle_bridge_machine())
      m->set_crtc_type(static_cast<uint8_t>(old_crtc_type));
    g_m4board.enabled = old_m4_enabled;
    restore_toggle_values(kPeripheralToggles, old_peripheral_toggles,
                          kPeripheralToggleCount);
    edited_serial_config = old_serial_config;
    g_serial_interface.set_config(old_serial_config);
    // Revert video plugin if it was changed live
    if (plan.reinit_video) imgui_state.video_reinit_pending = true;
    video_set_palette();
    audio_apply_volume();
    if (CPC.snd_enabled)
      audio_enable();
    else
      audio_pause();
    close_options();
  };
  // Bottom buttons, in Mac order: Cancel | Apply | Save, the default commit
  // on the right (beads-3v8). options_button_row() owns order, labels and
  // tooltips.
  for (const OptionsButtonSpec& spec : options_button_row()) {
    if (spec.id != options_button_row().front().id) ImGui::SameLine();
    bool const clicked =
        ImGui::Button(spec.label, ImVec2(ui_dpi_px(80), ui_dpi_px(0)));
    if (spec.is_default) ImGui::SetItemDefaultFocus();  // Enter
    if (spec.tooltip != nullptr && ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s", spec.tooltip);
    }
    if (!clicked) continue;
    switch (spec.id) {
      case OptionsButton::Cancel:
        revert_options();
        break;
      case OptionsButton::Apply:
      case OptionsButton::Save:
        commit_options(spec.id == OptionsButton::Save);
        break;
    }
  }
  footer_h = ImGui::GetCursorPosY() - footer_top;

  // Escape is Cancel, the same as every other dialog here, unless something
  // nearer took the key: a list or a text field that was open when it was
  // pressed, or another window. ImGui closes those before or while this
  // window draws, hence last frame's state.
  bool const escape =
      !escape_is_taken &&
      ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
      ImGui::IsKeyPressed(ImGuiKey_Escape, false);
  escape_is_taken = ImGui::IsAnyItemActive() ||
                    ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId |
                                               ImGuiPopupFlags_AnyPopupLevel);
  // The window's X is Cancel too. A button above may have closed it already.
  if (imgui_state.show_options && (escape || !open)) revert_options();

  ImGui::End();
}

// ─────────────────────────────────────────────────
// DevTools
// ─────────────────────────────────────────────────

// parse_hex, safe_read_word/dword moved to imgui_ui_testable.h

// Format memory line into stack buffer - zero heap allocations
// Buffer size: 512 bytes handles up to 64 bytes/line with all formats

// Shared poke input UI with proper validation
// Returns true if poke was executed
namespace {
bool ui_poke_input(char* addr_buf, size_t addr_size, char* val_buf,
                   // NOLINTNEXTLINE(misc-unused-parameters): parameter retained
                   // for API/callback signature stability
                   size_t val_size, const char* id_suffix) {
  ImGui::PushID(id_suffix);

  ImGui::SetNextItemWidth(ui_dpi_px(50));
  ImGui::InputText("Addr", addr_buf, addr_size,
                   ImGuiInputTextFlags_CharsHexadecimal);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(ui_dpi_px(40));
  ImGui::InputText("Val", val_buf, val_size,
                   ImGuiInputTextFlags_CharsHexadecimal);
  ImGui::SameLine();

  bool poked = false;
  if (ImGui::Button("Poke")) {
    unsigned long addr, val;
    if (parse_hex(addr_buf, &addr, 0xFFFF) && parse_hex(val_buf, &val, 0xFF)) {
      pbRAM[addr] = static_cast<byte>(val);
      poked = true;
    }
  }
  ImGui::PopID();
  return poked;
}
}  // namespace

namespace {
bool devtools_first_open = true;
}  // namespace

// A live numeric readout for the devtools bar whose tooltip stays put instead
// of flickering. Two causes are addressed:
//   1. The tooltip window is positioned at the cursor (BeginTooltipEx enforces
//      MousePos + offset); near a screen edge ImGui flips it so it lands
//      PARTIALLY UNDER THE POINTER. Once another window overlaps the item's
//      position, a plain IsItemHovered() returns false ("obstructed by another
//      window"), so the tooltip is skipped next frame, then reappears, then
//      hides… — the flicker. ImGuiHoveredFlags_AllowWhenOverlappedByWindow
//      keeps hover true while the cursor is inside the item's rect regardless
//      of the tooltip drawn on top of it.
//   2. The value's text width changes frame-to-frame as digits come and go; the
//      old TextUnformatted item rect jittered with it. We reserve a FIXED width
//      sized to `widest` (font-independent), draw the text into it, and
//      hover-test the constant-width box — stable like the fixed-label buttons
//      beside it (and it stops the whole bar shifting as the value changes).
// Returns true while hovered. Honors the caller's pushed ImGuiCol_Text colour.
namespace {
bool devbar_readout(const char* text, const char* widest) {
  const float box_w = ImGui::CalcTextSize(widest).x;
  const float frame_h = ImGui::GetFrameHeight();
  const ImVec2 pos = ImGui::GetCursorScreenPos();
  const ImVec2 text_size = ImGui::CalcTextSize(text);
  ImGui::GetWindowDrawList()->AddText(
      ImVec2(pos.x, pos.y + ((frame_h - text_size.y) * 0.5f)),
      ImGui::GetColorU32(ImGuiCol_Text), text);
  ImGui::Dummy(ImVec2(box_w, frame_h));  // constant-width item = stable hit-box
  return ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenOverlappedByWindow);
}
}  // namespace

namespace {
// A DevTools window's entry in the bar's menus: greyed out against a target
// that cannot draw it (a --connect core, beads-3sp.6), with why.
void devtools_window_item(const char* label, const char* key) {
  bool const available = g_devtools_ui.window_available(key);
  ImGui::MenuItem(label, nullptr, g_devtools_ui.window_ptr(key), available);
  if (!available && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("Not over the wire yet: open it on the core's own GUI");
  }
}

void imgui_render_devtools() {
  // However DevTools came to be shown: a breakpoint stop sets the flag alone.
  g_devtools_ui.reopen_hidden_windows();
  // Auto-open core windows on first DevTools open
  if (devtools_first_open) {
    if (!g_devtools_ui.any_window_open()) {
      g_devtools_ui.toggle_window("registers");
      g_devtools_ui.toggle_window("disassembly");
      g_devtools_ui.toggle_window("stack");
    }
    devtools_first_open = false;
  }

  ImGuiViewport const* vp = ImGui::GetMainViewport();
  float const bar_y =
      vp->Pos.y + s_menubar_h + static_cast<float>(s_main_topbar_h);

  ImGui::SetNextWindowPos(ImVec2(vp->Pos.x, bar_y));
  ImGui::SetNextWindowSize(ImVec2(vp->Size.x, 0));  // auto-height
  ImGui::SetNextWindowViewport(vp->ID);             // keep on main viewport
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                      ImVec2(ui_dpi_px(4), ui_dpi_px(2)));
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                      ImVec2(ui_dpi_px(8), ui_dpi_px(0)));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.11f, 0.11f, 0.11f, 1.0f));

  ImGuiWindowFlags const flags =
      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
      ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
      ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
      ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoFocusOnAppearing |
      ImGuiWindowFlags_NoNav | ImGuiWindowFlags_AlwaysAutoResize;

  if (ImGui::Begin("##devtools_bar", nullptr, flags)) {
    s_devtools_bar_focused =
        ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    // ── Window dropdown buttons ──
    if (ImGui::Button("CPU")) ImGui::OpenPopup("##dt_cpu");
    if (ImGui::BeginPopup("##dt_cpu")) {
      devtools_window_item("Registers", "registers");
      devtools_window_item("Disassembly", "disassembly");
      devtools_window_item("Stack", "stack");
      devtools_window_item("Breakpoints/WP/IO", "breakpoints");
      ImGui::EndPopup();
    }

    ImGui::SameLine();
    if (ImGui::Button("Memory")) ImGui::OpenPopup("##dt_mem");
    if (ImGui::BeginPopup("##dt_mem")) {
      devtools_window_item("Memory Hex", "memory_hex");
      devtools_window_item("Data Areas", "data_areas");
      devtools_window_item("Symbols", "symbols");
      ImGui::EndPopup();
    }

    ImGui::SameLine();
    if (ImGui::Button("Hardware")) ImGui::OpenPopup("##dt_hw");
    if (ImGui::BeginPopup("##dt_hw")) {
      devtools_window_item("Video State", "video_state");
      devtools_window_item("Audio State", "audio_state");
      devtools_window_item("Drive Sound Lab", "drive_sound_lab");
      devtools_window_item("ASIC Registers", "asic");
      devtools_window_item("Silicon Disc", "silicon_disc");
      ImGui::EndPopup();
    }

    ImGui::SameLine();
    if (ImGui::Button("Media")) ImGui::OpenPopup("##dt_media");
    if (ImGui::BeginPopup("##dt_media")) {
      devtools_window_item("Disc Tools", "disc_tools");
      devtools_window_item("Graphics Finder", "gfx_finder");
      ImGui::EndPopup();
    }

    ImGui::SameLine();
    {
      bool const asm_off = !g_devtools_ui.window_available("assembler");
      if (asm_off) ImGui::BeginDisabled();
      if (ImGui::Button("ASM")) g_devtools_ui.toggle_window("assembler");
      if (asm_off) ImGui::EndDisabled();
    }

    // Layout controls reachable from where the windows are (beads-p0e/pv7):
    // a rescue for windows that drifted off-screen in Classic mode, plus the
    // docking presets that were previously only in the topbar Layout dropdown.
    ImGui::SameLine();
    if (ImGui::Button("Layout")) ImGui::OpenPopup("##dt_layout");
    if (ImGui::BeginPopup("##dt_layout")) {
      if (ImGui::MenuItem("Reset Window Positions")) {
        g_devtools_ui.reset_window_positions();
      }
      ImGui::Separator();
      if (ImGui::MenuItem("Apply Debug Layout")) {
        CPC.workspace_layout = t_CPC::WorkspaceLayoutMode::Docked;
        workspace_apply_preset(WorkspacePreset::Debug);
      }
      if (ImGui::MenuItem("Apply IDE Layout")) {
        CPC.workspace_layout = t_CPC::WorkspaceLayoutMode::Docked;
        workspace_apply_preset(WorkspacePreset::IDE);
      }
      ImGui::EndPopup();
    }

    ImGui::SameLine();
    if (ImGui::Button("Export")) ImGui::OpenPopup("##dt_export");
    if (ImGui::BeginPopup("##dt_export")) {
      devtools_window_item("Disasm Export", "disasm_export");
      devtools_window_item("Session Recording", "session_recording");
      devtools_window_item("Recording Controls", "recording_controls");
      ImGui::EndPopup();
    }

    // ── Vertical separator ──
    ImGui::SameLine(0, 12.0f);
    {
      ImVec2 const cur = ImGui::GetCursorScreenPos();
      float const h = ImGui::GetFrameHeight();
      ImGui::GetWindowDrawList()->AddLine(ImVec2(cur.x, cur.y + 2.0f),
                                          ImVec2(cur.x, cur.y + h - 2.0f),
                                          IM_COL32(128, 128, 128, 128), 1.0f);
      ImGui::Dummy(ImVec2(1.0f, h));
    }

    // ── Step/Pause controls ──
    // Capture paused state once so BeginDisabled/EndDisabled stay balanced
    // even when a button handler calls cpc_resume() mid-frame. The machine
    // is the DevTools' target: this process's, or a --connect core
    // (beads-3sp.6).
    ImGui::SameLine(0, 12.0f);
    dbg::IDebugTarget& target = g_devtools_ui.debug_target();
    // The announced run state, not g_emu_paused (dbg_machine_stopped()).
    bool const was_paused = target.stopped();
    // A step walk in flight on its background thread is still resuming and
    // re-pausing the machine to skip nested CALLs -- Step In/Over issued
    // from this same toolbar while that's happening would race it over the
    // same ephemeral-breakpoint and pause/resume state, so the whole group
    // stays disabled until it reports back.
    bool const step_out_running = target.step_running();
    target.poll_step_outcome();
    DebugStepControls const ctl =
        debug_step_controls(was_paused, step_out_running, false);
    // A remote core another client controls: no step, no run or pause.
    const char* refused = nullptr;
    bool const control = target.can_control(refused);
    // Locally the tooltips show on enabled buttons only, as before; the
    // reason for a refused group shows on the disabled ones.
    ImGuiHoveredFlags const hover =
        control ? ImGuiHoveredFlags_None : ImGuiHoveredFlags_AllowWhenDisabled;
    if (!control) ImGui::BeginDisabled();
    if (!ctl.step_enabled) ImGui::BeginDisabled();
    if (ImGui::Button(ctl.step_in_label)) target.step_in();
    if (ImGui::IsItemHovered(hover)) {
      ImGui::SetTooltip("%s", control ? ctl.step_in_tooltip : refused);
    }
    ImGui::SameLine();
    if (ImGui::Button(ctl.step_over_label)) target.step_over();
    if (ImGui::IsItemHovered(hover)) {
      ImGui::SetTooltip("%s", control ? ctl.step_over_tooltip : refused);
    }
    ImGui::SameLine();
    if (ImGui::Button(ctl.step_out_label)) target.step_out();
    if (ImGui::IsItemHovered(hover)) {
      ImGui::SetTooltip("%s", control ? ctl.step_out_tooltip : refused);
    }
    if (!ctl.step_enabled) ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(ctl.run_pause_label)) target.run_pause_toggle();
    if (ImGui::IsItemHovered(hover)) {
      ImGui::SetTooltip("%s", control ? ctl.run_pause_tooltip : refused);
    }
    if (!control) ImGui::EndDisabled();

    // ── Per-window render timing ──
    {
      ImGui::SameLine(0, 16.0f);
      ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.5f, 0.5f, 0.5f, 1.0f));
      float total_us = 0;
      const auto* timings = g_devtools_ui.window_timings();
      for (int i = 0; i < DevToolsUI::NUM_WINDOWS; i++) {
        if (timings[i].last_us > 0.01f) total_us += timings[i].last_us;
      }
      char buf[32];
      snprintf(buf, sizeof(buf), "dt:%.1fms", total_us / 1000.0f);
      if (devbar_readout(buf, "dt:9999.9ms")) {
        ImGui::BeginTooltip();
        for (int i = 0; i < DevToolsUI::NUM_WINDOWS; i++) {
          if (timings[i].last_us > 0.01f && timings[i].name) {
            ImGui::Text("%-14s %6.0f us", timings[i].name, timings[i].last_us);
          }
        }
        ImGui::EndTooltip();
      }
      ImGui::PopStyleColor();
    }

    // ── Frame timing + audio diagnostics (--debug only) ──
    if (g_debug) {
      // host_frame_metrics() snapshots under the stats lock (the frame runner
      // publishes once a second); render from the copy.
      float s_frame_avg_ms, s_frame_min_ms, s_frame_max_ms;
      float s_z80_ms, s_disp_ms, s_sleep_ms;
      int s_underruns, s_near_underruns, s_pushes;
      float s_queue_avg_ms, s_queue_min_ms, s_push_interval_max_us;
      {
        HostFrameMetrics const m = host_frame_metrics();
        s_frame_avg_ms = m.frame_time_avg_us / 1000.0f;
        s_frame_min_ms = m.frame_time_min_us / 1000.0f;
        s_frame_max_ms = m.frame_time_max_us / 1000.0f;
        s_z80_ms = m.z80_time_avg_us / 1000.0f;
        s_disp_ms = m.display_time_avg_us / 1000.0f;
        s_sleep_ms = m.sleep_time_avg_us / 1000.0f;
        s_underruns = m.audio_underruns;
        s_near_underruns = m.audio_near_underruns;
        s_pushes = m.audio_pushes;
        s_queue_avg_ms = m.audio_queue_avg_ms;
        s_queue_min_ms = m.audio_queue_min_ms;
        s_push_interval_max_us = m.audio_push_interval_max_us;
      }

      ImGui::SameLine(0, 8.0f);
      {
        float const budget_pct =
            s_frame_avg_ms / 20.0f * 100.0f;  // 20ms = 50fps budget
        ImVec4 const ft_color =
            budget_pct > 90.0f
                ? ImVec4(1.0f, 0.3f, 0.3f, 1.0f)   // red: >90% budget used
                : ImVec4(0.4f, 0.4f, 0.4f, 1.0f);  // gray: healthy
        ImGui::PushStyleColor(ImGuiCol_Text, ft_color);
        char ftbuf[32];
        snprintf(ftbuf, sizeof(ftbuf), "frame:%.1fms", s_frame_avg_ms);
        if (devbar_readout(ftbuf, "frame:999.9ms")) {
          float const work_ms = s_frame_avg_ms - s_sleep_ms;
          ImGui::BeginTooltip();
          ImGui::Text("Frame time avg: %.1f ms (work: %.1f ms, sleep: %.1f ms)",
                      s_frame_avg_ms, work_ms, s_sleep_ms);
          ImGui::Text("Frame time min: %.1f ms  max: %.1f ms", s_frame_min_ms,
                      s_frame_max_ms);
          ImGui::Separator();
          ImGui::Text("Z80 emulation:  %.1f ms", s_z80_ms);
          ImGui::Text("Display/GL:     %.1f ms", s_disp_ms);
          ImGui::Text("Sleep (limiter):%.1f ms", s_sleep_ms);
          ImGui::EndTooltip();
        }
        ImGui::PopStyleColor();
      }

      // ── Audio diagnostics ──
      ImGui::SameLine(0, 8.0f);
      {
        ImVec4 snd_color;
        if (s_underruns > 0)
          snd_color = ImVec4(1.0f, 0.3f, 0.3f, 1.0f);  // red: hard underrun
        else if (s_near_underruns > 0)
          snd_color = ImVec4(1.0f, 0.8f, 0.2f, 1.0f);  // yellow: near-underrun
        else
          snd_color = ImVec4(0.4f, 0.4f, 0.4f, 1.0f);  // gray: healthy
        ImGui::PushStyleColor(ImGuiCol_Text, snd_color);
        char abuf[32];
        snprintf(abuf, sizeof(abuf), "snd:%.0fms", s_queue_avg_ms);
        if (devbar_readout(abuf, "snd:999ms")) {
          ImGui::BeginTooltip();
          ImGui::Text("Audio queue avg: %.1f ms", s_queue_avg_ms);
          ImGui::Text("Audio queue min: %.1f ms", s_queue_min_ms);
          ImGui::Text("Push interval max: %.0f us", s_push_interval_max_us);
          ImGui::Text("Pushes/sec: %d", s_pushes);
          ImGui::Text("Underruns/sec: %d", s_underruns);
          ImGui::Text("Near-underruns/sec: %d", s_near_underruns);
          ImGui::EndTooltip();
        }
        ImGui::PopStyleColor();
      }

    }  // g_debug

    // ── Sync devtools bar height ──
    {
      int const h = static_cast<int>(ImGui::GetWindowSize().y);
      if (h != s_devtools_bar_h) {
        s_devtools_bar_h = h;
        s_topbar_height_dirty = true;
      }
    }
  }
  ImGui::End();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(4);
}
}  // namespace

// ─────────────────────────────────────────────────
// Memory Tool
// ─────────────────────────────────────────────────

namespace {
void imgui_render_memory_tool() {
  ImGui::SetNextWindowSize(ImVec2(ui_dpi_px(400), ui_dpi_px(340)),
                           ImGuiCond_FirstUseEver);

  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  bool open = true;
  if (!ImGui::Begin("Memory Tool", &open, ImGuiWindowFlags_NoCollapse)) {
    if (!open) imgui_state.show_memory_tool = false;
    ImGui::End();
    return;
  }

  // Poke
  ui_poke_input(imgui_state.mem_poke_addr, sizeof(imgui_state.mem_poke_addr),
                imgui_state.mem_poke_val, sizeof(imgui_state.mem_poke_val),
                "mt");

  // Display address
  ImGui::SetNextItemWidth(ui_dpi_px(50));
  ImGui::InputText("Display##mt", imgui_state.mem_display_addr,
                   sizeof(imgui_state.mem_display_addr),
                   ImGuiInputTextFlags_CharsHexadecimal);
  ImGui::SameLine();
  if (ImGui::Button("Go##mt")) {
    unsigned long addr;
    if (parse_hex(imgui_state.mem_display_addr, &addr, 0xFFFF))
      imgui_state.mem_display_value = static_cast<int>(addr);
    else
      imgui_state.mem_display_value = -1;
    imgui_state.mem_filter_value = -1;
  }

  // Bytes per line
  const char* const bpl_items[] = {"1", "4", "8", "16", "32", "64"};
  int const bpl_values[] = {1, 4, 8, 16, 32, 64};
  int bpl_idx = 3;
  for (int i = 0; i < 6; i++) {
    if (bpl_values[i] == imgui_state.mem_bytes_per_line) bpl_idx = i;
  }
  ImGui::SetNextItemWidth(ui_dpi_px(60));
  if (ImGui::Combo("Bytes/Line##mt", &bpl_idx, bpl_items, 6)) {
    imgui_state.mem_bytes_per_line = bpl_values[bpl_idx];
  }

  // Filter
  ImGui::SetNextItemWidth(ui_dpi_px(40));
  ImGui::InputText("Filter Byte##mt", imgui_state.mem_filter_val,
                   sizeof(imgui_state.mem_filter_val),
                   ImGuiInputTextFlags_CharsHexadecimal);
  ImGui::SameLine();
  if (ImGui::Button("Filter##mt")) {
    unsigned long val;
    if (parse_hex(imgui_state.mem_filter_val, &val, 0xFF)) {
      imgui_state.mem_filter_value = static_cast<int>(val);
      imgui_state.mem_display_value = -1;
    } else {
      imgui_state.mem_filter_value = -1;
    }
  }
  ImGui::SameLine();
  if (ImGui::Button("Dump to stdout##mt")) {
    int const bpl = imgui_state.mem_bytes_per_line;
    for (unsigned int i = 0; i < 65536u / bpl; i++) {
      std::cout << std::uppercase << std::setfill('0') << std::setw(4)
                << std::hex << i * bpl << " : ";
      for (int j = 0; j < bpl; j++) {
        std::cout << std::setw(2)
                  << static_cast<unsigned int>(pbRAM[(i * bpl) + j]) << " ";
      }
      std::cout << "\n";
    }
    std::cout << std::flush;
  }

  // Active mode indicator
  if (imgui_state.mem_filter_value >= 0) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.8f, 0.2f, 1.0f));
    ImGui::Text("[FILTER: %02X]", imgui_state.mem_filter_value & 0xFF);
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (ImGui::SmallButton("Clear##mtclear")) {
      imgui_state.mem_filter_value = -1;
    }
  } else if (imgui_state.mem_display_value >= 0) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.3f, 1.0f, 0.5f, 1.0f));
    ImGui::Text("[DISPLAY: %04X]", imgui_state.mem_display_value & 0xFFFF);
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (ImGui::SmallButton("Clear##mtclear")) {
      imgui_state.mem_display_value = -1;
    }
  }

  // Hex dump
  if (ImGui::BeginChild("##mtmem", ImVec2(0, 0), ImGuiChildFlags_Borders)) {
    int const bpl = imgui_state.mem_bytes_per_line;
    int const total_lines = 65536 / bpl;
    bool const filtering = imgui_state.mem_filter_value >= 0 &&
                           imgui_state.mem_filter_value <= 255;
    bool const displaying = imgui_state.mem_display_value >= 0 &&
                            imgui_state.mem_display_value <= 0xFFFF;

    if (filtering || displaying) {
      // Can't use clipper with filtering — iterate all
      for (int i = 0; i < total_lines; i++) {
        unsigned int const base = i * bpl;
        bool show = false;
        if (!filtering && !displaying) {
          show = true;
        }
        if (displaying) {
          if (base <=
                  static_cast<unsigned int>(imgui_state.mem_display_value) &&
              static_cast<unsigned int>(imgui_state.mem_display_value) <
                  base + bpl)
            show = true;
        }
        if (filtering) {
          for (int j = 0; j < bpl; j++) {
            if (pbRAM[(base + j) & 0xFFFF] == imgui_state.mem_filter_value) {
              show = true;
              break;
            }
          }
        }
        if (!show) continue;

        char line[512];
        format_memory_line(line, sizeof(line), base, bpl, 0, pbRAM);
        ImGui::TextUnformatted(line);
      }
    } else {
      // Fast path with clipper
      ImGuiListClipper clipper;
      clipper.Begin(total_lines);
      while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; i++) {
          unsigned int const base = i * bpl;
          char line[512];
          format_memory_line(line, sizeof(line), base, bpl, 0, pbRAM);
          ImGui::TextUnformatted(line);
        }
      }
    }
  }
  ImGui::EndChild();

  if (!open) imgui_state.show_memory_tool = false;

  ImGui::End();
}
}  // namespace

// ─────────────────────────────────────────────────
// Virtual Keyboard – CPC 6128 layout
// Main keyboard left, numeric keypad (F0-F9) right, cursor keys below numpad
// ─────────────────────────────────────────────────

void imgui_render_vkeyboard() {
  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  bool open = true;
  ImGui::SetNextWindowSize(ImVec2(ui_dpi_px(575), ui_dpi_px(265)),
                           ImGuiCond_FirstUseEver);

  if (!ImGui::Begin("CPC 6128 Keyboard", &open, ImGuiWindowFlags_NoCollapse)) {
    ImGui::End();
    if (!open) imgui_state.show_vkeyboard = false;
    return;
  }

  // Key dimensions
  const float K = ui_dpi_px(28.0f);  // standard key width
  const float H = ui_dpi_px(32.0f);  // key height (taller for two-line labels)
  const float S = ui_dpi_px(2.0f);   // spacing
  const float ROW = H + S;           // row height

  // CPC brown/tan key color
  ImVec4 const key_color(0.55f, 0.45f, 0.30f, 1.0f);
  ImVec4 const key_hover(0.65f, 0.55f, 0.40f, 1.0f);
  ImVec4 const key_active(0.45f, 0.35f, 0.20f, 1.0f);
  ImVec4 const mod_on_color(0.3f, 0.5f, 0.3f, 1.0f);

  ImGui::PushStyleColor(ImGuiCol_Button, key_color);
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, key_hover);
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, key_active);
  ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.0f);

  bool const caps_on = imgui_state.vkeyboard_caps_lock;
  bool const shift_on = imgui_state.vkeyboard_shift_next;
  bool const ctrl_on = imgui_state.vkeyboard_ctrl_next;

  // Type a key with the modifiers that are on. SHIFT and CTRL are for one
  // key; CAPS LOCK stays.
  auto emit_key = [&](const char* key) {
    input_sink().type_keys(vkeyboard_tap(key, {shift_on, ctrl_on, caps_on}));
    imgui_state.vkeyboard_shift_next = false;
    imgui_state.vkeyboard_ctrl_next = false;
  };

  // Modifier status line
  ImGui::Text("Modifiers:");
  ImGui::SameLine();
  if (caps_on) {
    ImGui::TextColored(ImVec4(0, 1, 0.5f, 1), "[CAPS]");
    ImGui::SameLine();
  }
  if (shift_on) {
    ImGui::TextColored(ImVec4(0.5f, 1, 0, 1), "[SHIFT]");
    ImGui::SameLine();
  }
  if (ctrl_on) {
    ImGui::TextColored(ImVec4(1, 0.5f, 0, 1), "[CTRL]");
    ImGui::SameLine();
  }
  ImGui::NewLine();

  float const x0 = ImGui::GetCursorPosX();
  float const y0 = ImGui::GetCursorPosY();

  // Helper: check if a CPC key is currently pressed in the keyboard matrix.
  // CPC_KEYS enum values are NOT matrix positions — must convert via scancode
  // table.
  auto cpc_key_down = [](byte cpc_key) -> bool {
    if (CPC.InputMapper == nullptr) return false;  // --connect: no machine
    CPCScancode const sc =
        CPC.InputMapper->CPCscancodeFromCPCkey(static_cast<CPC_KEYS>(cpc_key));
    byte const row = static_cast<byte>(sc >> 4);
    byte const bit = static_cast<byte>(sc & 7);
    return row < 16 && !(keyboard_matrix[row].load(std::memory_order_relaxed) &
                         bit_values[bit]);
  };
  // Helper: tint the last ImGui item if CPC key is pressed, lightly enough
  // to read its label through.
  auto highlight_if_pressed = [&](byte cpc_key) {
    if (cpc_key_down(cpc_key)) {
      ImVec2 const rmin = ImGui::GetItemRectMin();
      ImVec2 const rmax = ImGui::GetItemRectMax();
      ImGui::GetWindowDrawList()->AddRectFilled(
          rmin, rmax, IM_COL32(80, 180, 255, 70), 3.0f);
      ImGui::GetWindowDrawList()->AddRect(
          rmin, rmax, IM_COL32(120, 200, 255, 255), 3.0f, 0, ui_dpi_px(2.0f));
    }
  };

  // Width multipliers for special keys
  const float W_TAB = 1.3f;
  const float W_CAPS = 1.4f;
  const float W_LSHIFT = 1.9f;
  const float W_CTRL = 1.5f;
  const float W_COPY = 1.6f;
  // RETURN, right SHIFT, ENTER widths calculated dynamically to align right
  // edges

  // Calculate main keyboard right edge: 15 standard keys + ESC in row 0
  // ESC 1 2 3 4 5 6 7 8 9 0 - ^/£ CLR DEL = 15 keys
  float const main_end_x = x0 + ((K + S) * 15) - S;  // right edge of DEL

  // Numpad starts after a gap from main keyboard right edge
  float const np_x = main_end_x + (S * 4);

  // ── Key dispatch: render Button, emit keypress, highlight if held ──
  // vk() renders a single CPC key button with pressed-key overlay.
  auto vk = [&](const char* label, float w, const char* es, byte cpc_key) {
    if (ImGui::Button(label, ImVec2(w, H))) emit_key(es);
    highlight_if_pressed(cpc_key);
    ImGui::SameLine(0, S);
  };
  // vk_end() — same but no SameLine (end of row)
  auto vk_end = [&](const char* label, float w, const char* es, byte cpc_key) {
    if (ImGui::Button(label, ImVec2(w, H))) emit_key(es);
    highlight_if_pressed(cpc_key);
  };
  // ═══════════════════ ROW 0 ═══════════════════
  ImGui::SetCursorPos(ImVec2(x0, y0));
  vk("ESC", K, "~ESC~", CPC_ESC);
  vk("!\n1", K, "1", CPC_1);
  vk("\"\n2", K, "2", CPC_2);
  vk("#\n3", K, "3", CPC_3);
  vk("$\n4", K, "4", CPC_4);
  vk("%\n5", K, "5", CPC_5);
  vk("&\n6", K, "6", CPC_6);
  vk("'\n7", K, "7", CPC_7);
  vk("(\n8", K, "8", CPC_8);
  vk(")\n9", K, "9", CPC_9);
  vk("_\n0", K, "0", CPC_0);
  vk("=\n-", K, "-", CPC_MINUS);
  vk("\xc2\xa3\n^", K, "^", CPC_POWER);
  vk("CLR", K, "~CLR~", CPC_CLR);
  vk_end("DEL", K, "~DEL~", CPC_DEL);
  // Numpad
  ImGui::SetCursorPos(ImVec2(np_x, y0));
  vk("F7", K, "~F7~", CPC_F7);
  vk("F8", K, "~F8~", CPC_F8);
  vk_end("F9", K, "~F9~", CPC_F9);

  // ═══════════════════ ROW 1 ═══════════════════
  ImGui::SetCursorPos(ImVec2(x0, y0 + ROW));
  vk("TAB", K * W_TAB, "~TAB~", CPC_TAB);
  vk("Q", K, "q", CPC_Q);
  vk("W", K, "w", CPC_W);
  vk("E", K, "e", CPC_E);
  vk("R", K, "r", CPC_R);
  vk("T", K, "t", CPC_T);
  vk("Y", K, "y", CPC_Y);
  vk("U", K, "u", CPC_U);
  vk("I", K, "i", CPC_I);
  vk("O", K, "o", CPC_O);
  vk("P", K, "p", CPC_P);
  vk("|\n@", K, "@", CPC_AT);
  vk("{\n[", K, "[", CPC_LBRACKET);
  // RETURN upper part — fills to main_end_x
  float const ret_x = ImGui::GetCursorPosX();
  float const ret_w = main_end_x - ret_x;
  vk_end("RETURN##1", ret_w, "\n", CPC_RETURN);
  // RETURN lower part (L-shape into row 2)
  float const ret2_x = x0 + (K * W_CAPS) + S + (12 * (K + S));
  float const ret2_w = main_end_x - ret2_x;
  ImGui::SetCursorPos(ImVec2(ret2_x, y0 + ROW + H));
  if (ImGui::Button("##ret2", ImVec2(ret2_w, ROW))) emit_key("\n");
  highlight_if_pressed(CPC_RETURN);
  // Numpad
  ImGui::SetCursorPos(ImVec2(np_x, y0 + ROW));
  vk("F4", K, "~F4~", CPC_F4);
  vk("F5", K, "~F5~", CPC_F5);
  vk_end("F6", K, "~F6~", CPC_F6);

  // ═══════════════════ ROW 2 ═══════════════════
  ImGui::SetCursorPos(ImVec2(x0, y0 + (ROW * 2)));
  if (caps_on) ImGui::PushStyleColor(ImGuiCol_Button, mod_on_color);
  if (ImGui::Button("CAPS\nLOCK", ImVec2(K * W_CAPS, H)))
    imgui_state.vkeyboard_caps_lock = !caps_on;
  if (caps_on) ImGui::PopStyleColor();
  highlight_if_pressed(CPC_CAPSLOCK);
  ImGui::SameLine(0, S);
  vk("A", K, "a", CPC_A);
  vk("S", K, "s", CPC_S);
  vk("D", K, "d", CPC_D);
  vk("F", K, "f", CPC_F);
  vk("G", K, "g", CPC_G);
  vk("H", K, "h", CPC_H);
  vk("J", K, "j", CPC_J);
  vk("K", K, "k", CPC_K);
  vk("L", K, "l", CPC_L);
  vk("+\n;", K, ";", CPC_SEMICOLON);
  vk("*\n:", K, ":", CPC_COLON);
  vk_end("}\n]", K, "]", CPC_RBRACKET);
  // Numpad
  ImGui::SetCursorPos(ImVec2(np_x, y0 + (ROW * 2)));
  vk("F1", K, "~F1~", CPC_F1);
  vk("F2", K, "~F2~", CPC_F2);
  vk_end("F3", K, "~F3~", CPC_F3);

  // ═══════════════════ ROW 3 ═══════════════════
  ImGui::SetCursorPos(ImVec2(x0, y0 + (ROW * 3)));
  bool const shift_highlight = shift_on;
  if (shift_highlight) ImGui::PushStyleColor(ImGuiCol_Button, mod_on_color);
  if (ImGui::Button("SHIFT##L", ImVec2(K * W_LSHIFT, H)))
    imgui_state.vkeyboard_shift_next = !shift_on;
  if (shift_highlight) ImGui::PopStyleColor();
  highlight_if_pressed(CPC_LSHIFT);
  ImGui::SameLine(0, S);
  vk("Z", K, "z", CPC_Z);
  vk("X", K, "x", CPC_X);
  vk("C", K, "c", CPC_C);
  vk("V", K, "v", CPC_V);
  vk("B", K, "b", CPC_B);
  vk("N", K, "n", CPC_N);
  vk("M", K, "m", CPC_M);
  vk("<\n,", K, ",", CPC_COMMA);
  vk(">\n.##main", K, ".", CPC_PERIOD);
  vk("?\n/", K, "/", CPC_SLASH);
  vk("`\n\\", K, "\\", CPC_BACKSLASH);
  // Right SHIFT — fills to main_end_x
  float const rshift_x = ImGui::GetCursorPosX();
  float const rshift_w = main_end_x - rshift_x;
  if (shift_highlight) ImGui::PushStyleColor(ImGuiCol_Button, mod_on_color);
  if (ImGui::Button("SHIFT##R", ImVec2(rshift_w, H)))
    imgui_state.vkeyboard_shift_next = !shift_on;
  if (shift_highlight) ImGui::PopStyleColor();
  highlight_if_pressed(CPC_RSHIFT);
  // Numpad
  ImGui::SetCursorPos(ImVec2(np_x, y0 + (ROW * 3)));
  vk("F0", K, "~F0~", CPC_F0);
  vk("\xe2\x86\x91##up", K, "~UP~", CPC_CUR_UP);
  vk_end(".##np", K, "~KP_DOT~", CPC_FPERIOD);

  // ═══════════════════ ROW 4 ═══════════════════
  ImGui::SetCursorPos(ImVec2(x0, y0 + (ROW * 4)));
  if (ctrl_on)
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.6f, 0.4f, 0.2f, 1.0f));
  if (ImGui::Button("CTRL", ImVec2(K * W_CTRL, H)))
    imgui_state.vkeyboard_ctrl_next = !ctrl_on;
  if (ctrl_on) ImGui::PopStyleColor();
  highlight_if_pressed(CPC_CONTROL);
  ImGui::SameLine(0, S);
  vk("COPY", K * W_COPY, "~COPY~", CPC_COPY);
  float const space_w = K * 8.0f;
  vk("SPACE", space_w, " ", CPC_SPACE);
  float const enter_x = ImGui::GetCursorPosX();
  float const enter_w = main_end_x - enter_x;
  vk_end("ENTER", enter_w, "~KP_ENTER~", CPC_ENTER);
  // Numpad
  ImGui::SetCursorPos(ImVec2(np_x, y0 + (ROW * 4)));
  vk("\xe2\x86\x90##left", K, "~LEFT~", CPC_CUR_LEFT);
  vk("\xe2\x86\x93##down", K, "~DOWN~", CPC_CUR_DOWN);
  vk_end("\xe2\x86\x92##right", K, "~RIGHT~", CPC_CUR_RIGHT);

  // Move cursor below keyboard for the rest
  ImGui::SetCursorPos(ImVec2(x0, y0 + (ROW * 5) + (S * 2)));

  ImGui::PopStyleVar();
  ImGui::PopStyleColor(3);

  ImGui::Separator();

  // ── Quick commands ──
  ImGui::Text("Quick:");
  ImGui::SameLine();
  if (ImGui::SmallButton("cat")) koncpc_queue_virtual_keys("cat\n");
  ImGui::SameLine();
  if (ImGui::SmallButton("run\"")) koncpc_queue_virtual_keys("run\"\n");
  ImGui::SameLine();
  if (ImGui::SmallButton("cls")) koncpc_queue_virtual_keys("cls\n");
  ImGui::SameLine();
  if (ImGui::SmallButton("|tape")) koncpc_queue_virtual_keys("|tape\n");
  ImGui::SameLine();
  if (ImGui::SmallButton("|cpm")) koncpc_queue_virtual_keys("|cpm\n");
  ImGui::SameLine();
  if (ImGui::SmallButton("|a")) koncpc_queue_virtual_keys("|a\n");
  ImGui::SameLine();
  if (ImGui::SmallButton("|b")) koncpc_queue_virtual_keys("|b\n");

  if (!open) imgui_state.show_vkeyboard = false;

  ImGui::End();
}

// ─────────────────────────────────────────────────
// Virtual Joystick — on-screen 8-way pad + Fire1/Fire2, targets CPC joy 0/1
// ─────────────────────────────────────────────────

// Write a CPC_J{n}_* key into keyboard-matrix row 9/6.  Uses the direct matrix
// path (like the IPC `input joy` handler) so it still works while the emulator
// is paused — the F1 menu / options dialogs pause the CPC. Through the input
// sink, so in --connect it reaches the remote core's matrix.
namespace {
void vjoy_actuate(CPC_KEYS key, bool pressed) {
  CPCScancode const sc = CPC.InputMapper->CPCscancodeFromCPCkey(key);
  input_sink().key_direct(sc, pressed, true);
}
}  // namespace

// Release every bit a previously-held mask asserted for a given target.
namespace {
void vjoy_release_mask(int target, unsigned mask) {
  vjoy::VJoyKeys const k = vjoy::vjoy_active_keys(target, mask);
  for (int i = 0; i < k.count; i++) vjoy_actuate(k.keys[i], false);
}
}  // namespace

namespace {
void imgui_render_vjoystick() {
  // Always ticks (called unconditionally) so that when the window is closed we
  // can release any bits still held from the last frame.
  if (!imgui_state.show_vjoystick) {
    imgui_state.vjoystick_focused = false;
    if (imgui_state.vjoystick_held_mask) {
      vjoy_release_mask(imgui_state.vjoystick_held_target,
                        imgui_state.vjoystick_held_mask);
      imgui_state.vjoystick_held_mask = 0;
    }
    return;
  }

  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  bool open = true;
  ImGui::SetNextWindowSize(ImVec2(ui_dpi_px(250), ui_dpi_px(240)),
                           ImGuiCond_FirstUseEver);
  // NoNav: arrow keys are read for the joystick (below), not consumed by
  // ImGui's keyboard navigation between the d-pad buttons.
  if (!ImGui::Begin("Virtual Joystick", &open,
                    ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoNav)) {
    imgui_state.vjoystick_focused = false;
    ImGui::End();
    if (!open) imgui_state.show_vjoystick = false;
    return;
  }

  // Target selector (CPC joystick 0 or 1).
  int target = static_cast<int>(imgui_state.vjoystick_target);
  ImGui::TextUnformatted("Target:");
  ImGui::SameLine();
  if (ImGui::RadioButton("Joy 0", target == 0)) {
    imgui_state.vjoystick_target = ImGuiUIState::VJoyTarget::Joy0;
  }
  ImGui::SameLine();
  if (ImGui::RadioButton("Joy 1", target == 1)) {
    imgui_state.vjoystick_target = ImGuiUIState::VJoyTarget::Joy1;
  }
  target = static_cast<int>(imgui_state.vjoystick_target);
  ImGui::Separator();

  using namespace vjoy;

  // While THIS is the focused window, the host arrows + space also drive the
  // target joystick — and ONLY then (imgui_any_keyboard_ui_active() reports a
  // focused vjoy window as keyboard-capturing, so these keys don't also reach
  // the CPC keyboard). Compute the keyboard-held bits UP FRONT so the on-screen
  // buttons can render as pressed too.
  const bool focused =
      ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
  imgui_state.vjoystick_focused = focused;
  unsigned kbd = 0;
  if (focused) {
    if (ImGui::IsKeyDown(ImGuiKey_UpArrow)) kbd |= VJOY_UP;
    if (ImGui::IsKeyDown(ImGuiKey_DownArrow)) kbd |= VJOY_DOWN;
    if (ImGui::IsKeyDown(ImGuiKey_LeftArrow)) kbd |= VJOY_LEFT;
    if (ImGui::IsKeyDown(ImGuiKey_RightArrow)) kbd |= VJOY_RIGHT;
    if (ImGui::IsKeyDown(ImGuiKey_Space)) kbd |= VJOY_FIRE1;
  }

  // Collect held buttons: mouse (IsItemActive) OR keyboard (kbd). A button
  // whose bits are all keyboard-held is drawn in the "active" colour so the
  // press shows on screen.
  unsigned mask = 0;
  auto pad_btn = [&](const char* label, unsigned bit, float w, float h) {
    const bool forced = bit != 0 && (kbd & bit) == bit;
    if (forced)
      ImGui::PushStyleColor(ImGuiCol_Button,
                            ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
    ImGui::Button(label, ImVec2(w, h));
    if (forced) ImGui::PopStyleColor();
    if (forced || ImGui::IsItemActive()) mask |= bit;
  };

  const float B = ui_dpi_px(52.0f);  // d-pad cell size
  const float S = ui_dpi_px(4.0f);   // spacing
  // 3x3 d-pad grid: diagonals fill the corners.
  float x0 = ImGui::GetCursorPosX();
  auto row = [&](const char* a, unsigned am, const char* b, unsigned bm,
                 const char* c, unsigned cm) {
    ImGui::SetCursorPosX(x0);
    pad_btn(a, am, B, B);
    ImGui::SameLine(0, S);
    pad_btn(b, bm, B, B);
    ImGui::SameLine(0, S);
    pad_btn(c, cm, B, B);
  };
  row("\xE2\x86\x96", VJOY_UP | VJOY_LEFT, "\xE2\x86\x91", VJOY_UP,
      "\xE2\x86\x97", VJOY_UP | VJOY_RIGHT);  // ↖ ↑ ↗
  row("\xE2\x86\x90", VJOY_LEFT, "\xC2\xB7", 0u, "\xE2\x86\x92",
      VJOY_RIGHT);  // ← · →
  row("\xE2\x86\x99", VJOY_DOWN | VJOY_LEFT, "\xE2\x86\x93", VJOY_DOWN,
      "\xE2\x86\x98", VJOY_DOWN | VJOY_RIGHT);  // ↙ ↓ ↘

  ImGui::Spacing();
  pad_btn("Fire 1", VJOY_FIRE1, (B * 1.5f) + (S / 2), B * 0.8f);
  ImGui::SameLine(0, S);
  pad_btn("Fire 2", VJOY_FIRE2, (B * 1.5f) + (S / 2), B * 0.8f);

  ImGui::Spacing();
  ImGui::TextDisabled("%s", focused ? "Arrows + Space drive the joystick"
                                    : "Click this window for Arrows + Space");

  // Apply the delta against what we held last frame.  Delta (not full rewrite)
  // so an external source (gamepad/keyboard) driving the same joystick isn't
  // clobbered every frame.
  if (target != imgui_state.vjoystick_held_target &&
      imgui_state.vjoystick_held_mask) {
    // Target switched — release the old target's held bits first.
    vjoy_release_mask(imgui_state.vjoystick_held_target,
                      imgui_state.vjoystick_held_mask);
    imgui_state.vjoystick_held_mask = 0;
  }
  imgui_state.vjoystick_held_target = target;
  unsigned const prev = imgui_state.vjoystick_held_mask;
  unsigned const added = mask & ~prev;
  unsigned const removed = prev & ~mask;
  if (added) {
    VJoyKeys const k = vjoy_active_keys(target, added);
    for (int i = 0; i < k.count; i++) vjoy_actuate(k.keys[i], true);
  }
  if (removed) vjoy_release_mask(target, removed);
  imgui_state.vjoystick_held_mask = mask;

  if (!open) imgui_state.show_vjoystick = false;
  ImGui::End();
}
}  // namespace

// ─────────────────────────────────────────────────
// Serial Terminal Window
// ─────────────────────────────────────────────────

namespace {
struct SerialTerminalState {
  static constexpr int BUFFER_SIZE = 4096;
  std::vector<uint8_t> tx_buffer;
  std::vector<uint8_t> rx_buffer;
  bool auto_scroll = true;
  bool show_hex = true;
  bool show_ascii = true;
  bool wrap_lines = true;
  uint8_t filter_byte = 0;
  bool use_filter = false;
  char input_buf[256] = "";
};
}  // namespace

namespace {
SerialTerminalState s_serial_term;
}  // namespace

namespace {
void render_hex_line(const uint8_t* data, int len) {
  char hex[64] = {};
  char ascii[17] = {};
  int j = 0;
  for (int i = 0; i < len && i < 16; i++) {
    snprintf(hex + j, sizeof(hex) - j, "%02X ", data[i]);
    j += 3;
    ascii[i] = (data[i] >= 32 && data[i] < 127) ? data[i] : '.';
  }
  ascii[len < 16 ? len : 16] = '\0';
  ImGui::Text("%-48s %s", hex, ascii);
}
}  // namespace

namespace {
// Typed bytes go to the CPC: queued for the card's RX FIFO, and listed in
// the TX buffer the window shows.
void serial_terminal_send(const char* text) {
  if (!g_serial_interface.host_wired()) return;
  size_t const n = strlen(text);
  g_serial_interface.queue_rx(reinterpret_cast<const uint8_t*>(text), n);
  s_serial_term.tx_buffer.insert(s_serial_term.tx_buffer.end(), text, text + n);
  keep_newest(s_serial_term.tx_buffer, SerialTerminalState::BUFFER_SIZE);
}
}  // namespace

void imgui_render_serial_terminal() {
  ImGui::SetNextWindowSize(ImVec2(ui_dpi_px(700), ui_dpi_px(500)),
                           ImGuiCond_FirstUseEver);
  if (!ImGui::Begin("Serial Terminal", &imgui_state.show_serial_terminal)) {
    ImGui::End();
    return;
  }

  // What the CPC sent since last frame (SerialInterface::host_tx mirrors it).
  g_serial_interface.drain_monitor(s_serial_term.rx_buffer);
  keep_newest(s_serial_term.rx_buffer, SerialTerminalState::BUFFER_SIZE);

  // Status bar: the board's card, as the CPC sees it at $FADD
  const Rs232Regs card = serial_card_regs();
  const auto backend = g_serial_interface.backend();
  ImGui::Text("DART: TX=%s RX=%s (%d in FIFO, %zu queued) | Backend: %s",
              (card.rr0 & 0x04) ? "Empty" : "Busy",
              (card.rr0 & 0x01) ? "Data" : "Empty",
              static_cast<int>(card.fifo_depth),
              g_serial_interface.rx_pending(),
              backend ? backend->name().c_str() : "None");

  ImGui::Separator();

  // Controls
  ImGui::Checkbox("Auto-scroll", &s_serial_term.auto_scroll);
  ImGui::SameLine();
  ImGui::Checkbox("Hex", &s_serial_term.show_hex);
  ImGui::SameLine();
  ImGui::Checkbox("ASCII", &s_serial_term.show_ascii);
  ImGui::SameLine();
  ImGui::Checkbox("Wrap", &s_serial_term.wrap_lines);
  ImGui::SameLine();

  ImGui::PushButtonRepeat(true);
  if (ImGui::SmallButton("Clear")) {
    s_serial_term.rx_buffer.clear();
    s_serial_term.tx_buffer.clear();
  }
  ImGui::PopButtonRepeat();

  ImGui::Separator();

  // Data display
  {
    ImGui::BeginChild(
        "##serial_data",
        ImVec2(0, -ImGui::GetFrameHeightWithSpacing() - ui_dpi_px(30.0f)), true,
        s_serial_term.wrap_lines ? ImGuiWindowFlags_None
                                 : ImGuiWindowFlags_HorizontalScrollbar);

    // Display RX buffer
    if (s_serial_term.show_hex) {
      int line_start = 0;
      while (line_start < static_cast<int>(s_serial_term.rx_buffer.size())) {
        int const line_len = std::min(
            16, static_cast<int>(s_serial_term.rx_buffer.size()) - line_start);
        render_hex_line(&s_serial_term.rx_buffer[line_start], line_len);
        line_start += 16;
      }
    }

    if (s_serial_term.show_ascii) {
      ImGui::Spacing();
      ImGui::TextDisabled("ASCII View:");
      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      std::string ascii_str;
      for (uint8_t const b : s_serial_term.rx_buffer) {
        char const c = (b >= 32 && b < 127) ? b : '.';
        ascii_str += c;
      }
      if (s_serial_term.wrap_lines) {
        ImGui::TextWrapped("%s", ascii_str.c_str());
      } else {
        ImGui::TextUnformatted(ascii_str.c_str());
      }
    }

    if (s_serial_term.auto_scroll) {
      ImGui::SetScrollHereY(1.0f);
    }
    ImGui::EndChild();
  }

  // Input area
  ImGui::Separator();
  ImGui::Text("TX Buffer: %zu bytes", s_serial_term.tx_buffer.size());

  ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - ui_dpi_px(190.0f));
  if (ImGui::InputText("##serial_input", s_serial_term.input_buf,
                       sizeof(s_serial_term.input_buf),
                       ImGuiInputTextFlags_EnterReturnsTrue)) {
    serial_terminal_send(s_serial_term.input_buf);
    s_serial_term.input_buf[0] = '\0';
  }
  ImGui::SameLine();
  if (ImGui::Button("Send", ImVec2(ui_dpi_px(60), ui_dpi_px(0)))) {
    serial_terminal_send(s_serial_term.input_buf);
    s_serial_term.input_buf[0] = '\0';
  }

  ImGui::SameLine();
  if (ImGui::SmallButton("0D")) {
    strncat(
        s_serial_term.input_buf, "\r",
        sizeof(s_serial_term.input_buf) - strlen(s_serial_term.input_buf) - 1);
  }
  ImGui::SameLine();
  if (ImGui::SmallButton("0A")) {
    strncat(
        s_serial_term.input_buf, "\n",
        sizeof(s_serial_term.input_buf) - strlen(s_serial_term.input_buf) - 1);
  }
  ImGui::SameLine();
  if (ImGui::SmallButton("1B")) {
    strncat(
        s_serial_term.input_buf, "\x1B",
        sizeof(s_serial_term.input_buf) - strlen(s_serial_term.input_buf) - 1);
  }

  ImGui::End();
}

// ─────────────────────────────────────────────────
// Plotter Preview Window
// ─────────────────────────────────────────────────

namespace {

// A line, circle or arc: `at(t)` is its point at t = 0..1, `length` its length
// and `dash` its pattern, both in plotter units; `scale` is pixels per unit.
template <typename At>
void draw_plot_curve(ImDrawList* dl, const At& at, float length, int points,
                     const PlotDash& dash, float scale, ImU32 col) {
  auto const stroke = [&](float t0, float t1) {
    int const n = std::max(
        1, static_cast<int>(std::ceil((t1 - t0) * static_cast<float>(points))));
    for (int i = 0; i <= n; ++i)
      dl->PathLineTo(
          at(t0 + ((t1 - t0) * static_cast<float>(i) / static_cast<float>(n))));
    dl->PathStroke(col, 0, 1.5f);
  };
  // A pattern finer than the pixels would only cost time. So would more
  // repeats than any curve on the paper has, and a length far beyond the
  // pattern's would leave `pos` where it is when a dash is added.
  constexpr float kMaxRepeats = 20000;
  if (dash.count == 0 || length <= 0 || dash.total * scale < 3.0f ||
      length > dash.total * kMaxRepeats) {
    stroke(0, 1);
    return;
  }
  float pos = -dash.offset;
  while (pos < length) {
    for (int i = 0; i < dash.count && pos < length; ++i) {
      float const end = pos + dash.len[i];
      if (i % 2 == 0 && end >= 0) {
        if (dash.len[i] <= 0)
          dl->AddCircleFilled(at(pos / length), 1.0f, col);
        else
          stroke(std::max(pos, 0.0f) / length, std::min(end, length) / length);
      }
      pos = end;
    }
  }
}

// The sheet with its top left corner at (ox, oy).
void draw_plotter_page(ImDrawList* dl, const std::vector<PlotSegment>& segments,
                       float ox, float oy, float scale) {
  ImVec2 const p0(ox, oy);
  ImVec2 const p1(ox + (HPGL_MAX_X * scale), oy + (HPGL_MAX_Y * scale));
  dl->AddRectFilled(p0, p1, IM_COL32(255, 255, 255, 255));
  dl->AddRect(p0, p1, IM_COL32(180, 180, 180, 255));

  auto const at = [&](float x, float y) {
    return ImVec2(ox + (x * scale), oy + ((HPGL_MAX_Y - y) * scale));
  };
  PlotDasher dashers[2];  // one for each pen, as in the SVG
  for (const auto& seg : segments) {
    ImU32 const col =
        seg.pen == 2 ? IM_COL32(200, 0, 0, 255) : IM_COL32(0, 0, 0, 255);
    PlotDash const dash = dashers[seg.pen == 2 ? 1 : 0].next(seg);
    switch (seg.type) {
      case PlotPrimitive::Line:
        draw_plot_curve(
            dl,
            [&](float t) {
              return at(seg.x1 + ((seg.x2 - seg.x1) * t),
                        seg.y1 + ((seg.y2 - seg.y1) * t));
            },
            std::hypot(seg.x2 - seg.x1, seg.y2 - seg.y1), 1, dash, scale, col);
        break;
      case PlotPrimitive::Circle:
      case PlotPrimitive::Arc: {
        bool const circle = seg.type == PlotPrimitive::Circle;
        float const rad = 3.14159265f / 180.0f;
        float const from = circle ? 0.0f : seg.start_angle * rad;
        float const turn = (circle ? 360.0f : seg.sweep_angle) * rad;
        draw_plot_curve(
            dl,
            [&](float t) {
              float const a = from + (turn * t);
              return at(seg.x1 + (seg.radius * std::cos(a)),
                        seg.y1 + (seg.radius * std::sin(a)));
            },
            std::abs(turn) * seg.radius, 64, dash, scale, col);
        break;
      }
      case PlotPrimitive::Label:
        dl->AddText(at(seg.x1, seg.y1), col, seg.text.c_str());
        break;
    }
  }
}

}  // namespace

void imgui_render_plotter_preview() {
  ImGui::SetNextWindowSize(ImVec2(ui_dpi_px(600), ui_dpi_px(500)),
                           ImGuiCond_FirstUseEver);
  if (!ImGui::Begin("Plotter Preview", &imgui_state.show_plotter_preview)) {
    ImGui::End();
    return;
  }

  const PlotterPage& page = plotter_view_page();
  const auto& segments = page.segments;
  const PlotterViewStatus& pv = page.status;

  // Toolbar
  ImGui::Text("Segments: %zu | Pen: %d %s | Pos: %.0f, %.0f", segments.size(),
              pv.pen, pv.pen_down ? "DOWN" : "UP", pv.x, pv.y);

  ImGui::SameLine(ImGui::GetContentRegionAvail().x - 180.0f);
  if (ImGui::SmallButton("Export SVG...")) {
    static const SDL_DialogFileFilter filters[] = {{"SVG files", "svg"}};
    SDL_ShowSaveFileDialog(
        file_dialog_callback,
        // NOLINTNEXTLINE(performance-no-int-to-ptr): intentional
        // integer/pointer reinterpret for hardware/opaque handles
        reinterpret_cast<void*>(
            static_cast<intptr_t>(FileDialogAction::SavePlotterSVG)),
        mainSDLWindow, filters, 1, "plotter_output.svg");
  }
  ImGui::SameLine();
  if (ImGui::SmallButton("Clear")) {
    if (!plotter_view_clear())
      imgui_toast_error("The plotter's page was not cleared: machine busy");
  }

  ImGui::Separator();

  // Drawing canvas
  ImVec2 const canvas_pos = ImGui::GetCursorScreenPos();
  ImVec2 canvas_size = ImGui::GetContentRegionAvail();
  canvas_size.x = std::max(canvas_size.x, 50.0f);
  canvas_size.y = std::max(canvas_size.y, 50.0f);

  // Aspect ratio of HP 7470A paper (A4 landscape)
  float const paper_aspect = static_cast<float>(HPGL_MAX_X) / HPGL_MAX_Y;
  float const canvas_aspect = canvas_size.x / canvas_size.y;
  float scale, ox, oy;
  if (canvas_aspect > paper_aspect) {
    scale = canvas_size.y / HPGL_MAX_Y;
    ox = canvas_pos.x + ((canvas_size.x - (HPGL_MAX_X * scale)) * 0.5f);
    oy = canvas_pos.y;
  } else {
    scale = canvas_size.x / HPGL_MAX_X;
    ox = canvas_pos.x;
    oy = canvas_pos.y + ((canvas_size.y - (HPGL_MAX_Y * scale)) * 0.5f);
  }
  // FBO-relative offsets (same values minus canvas_pos origin).
  const float fbo_ox = ox - canvas_pos.x;
  const float fbo_oy = oy - canvas_pos.y;

  ImDrawList* dl = ImGui::GetWindowDrawList();

  // Try to render segments into a cached FBO texture (only redraws when
  // segment count or canvas size changes — avoids per-frame iteration).
  const int canvas_w = static_cast<int>(canvas_size.x);
  const int canvas_h = static_cast<int>(canvas_size.y);
  uintptr_t const fbo_tex = video_offscreen_texture(
      "plotter", canvas_w, canvas_h, segments.size(),
      [&segments, fbo_ox, fbo_oy, scale](ImDrawList* fdl, int /*w*/,
                                         int /*h*/) {
        draw_plotter_page(fdl, segments, fbo_ox, fbo_oy, scale);
      });

  if (fbo_tex) {
    // Display the cached texture (Y-flipped UV: FBO is stored bottom-up in GL).
    dl->AddImage(
        static_cast<ImTextureID>(fbo_tex), canvas_pos,
        ImVec2(canvas_pos.x + canvas_size.x, canvas_pos.y + canvas_size.y),
        ImVec2(0, 1), ImVec2(1, 0));
  } else {
    // SDL_Renderer fallback: draw per-frame (no FBO support).
    draw_plotter_page(dl, segments, ox, oy, scale);
  }

  // Current pen position indicator
  if (pv.pen > 0) {
    ImVec2 const pp(ox + (pv.x * scale), oy + ((HPGL_MAX_Y - pv.y) * scale));
    ImU32 const pc =
        pv.pen_down ? IM_COL32(0, 180, 0, 255) : IM_COL32(100, 100, 255, 255);
    dl->AddCircleFilled(pp, 3.0f, pc);
  }

  // Reserve canvas space for scrolling/interaction
  ImGui::Dummy(canvas_size);

  ImGui::End();
}
