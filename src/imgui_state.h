#pragma once

// Headless-safe data side of the modern UI.
//
// Background: the modern UI (ImGui + SDL_GPU) and the emulator core both
// touch a process-wide "UIState" struct.  The UI writes request flags into
// it (show_devtools, …) that the host loop acts on.  Telemetry the core
// produces lives in host_state.h instead (beads-cv2.5).
//
// The UI-free build (KONCPC_MODERN_UI=0) has this struct but no
// imgui_ui.cpp, so this header holds the state alone: no ImGui include and
// no UI function. `imgui_ui.h` includes it.
//
// Definition of the singleton `imgui_state` lives in `imgui_state.cpp`,
// which is unconditionally compiled into `koncepcja_lib` (both MODERN_UI
// ON and OFF), so the symbol is always resolvable.

#include <atomic>
#include <bitset>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include "host_present.h"
#include "koncepcja.h"

enum class FileDialogAction : std::uint8_t {
  None,
  LoadDiskA,
  LoadDiskB,
  SaveDiskA,      // drive A → .dsk (the live FDC medium, not driveA)
  SaveDiskB,      // drive B → .dsk (the live FDC medium, not driveB)
  SaveDiskA_SCP,  // drive A → .scp flux (flux-backed disc only)
  SaveDiskA_HFE,  // drive A → .hfe flux (flux-backed disc only)
  NewDiskA,       // create a blank disc (Sector/Flux per new_disk_flux)
  LoadSnapshot,
  SaveSnapshot,
  LoadTape,
  LoadCartridge,
  LoadROM,
  SelectM4SDFolder,
  SavePlotterSVG
};

struct ImGuiUIState {
  // Dialog visibility flags
  bool show_menu = false;
  bool show_options = false;
  // Breakpoints open DevTools on the frame runner, IPC and the UI also
  // set the flag. Keep the UI state copyable for save/restore.
  struct DebugVisibility {
    std::atomic<bool> visible{false};
    DebugVisibility() = default;
    DebugVisibility(const DebugVisibility& other)
        : visible(other.visible.load()) {}
    DebugVisibility& operator=(const DebugVisibility& other) {
      return *this = other.visible.load();
    }
    DebugVisibility& operator=(bool value) {
      visible.store(value);
      return *this;
    }
    // Implicit load like std::atomic<bool>, including when passed to a UI host.
    // NOLINTNEXTLINE(misc-explicit-constructor)
    operator bool() const { return visible.load(); }
  } show_devtools;
  bool show_vkeyboard = false;
  bool show_vjoystick = false;
  bool show_about = false;
  bool show_quit_confirm = false;
  bool show_serial_terminal = false;
  bool show_plotter_preview = false;
  bool show_new_disk = false;  // "New Disk…" backing-choice modal
  bool new_disk_flux = false;  // its Sector/Flux radio (true = Flux)

  // Deferred video reinit (set in Options, handled after ImGui frame)
  bool video_reinit_pending = false;

  // Menu was just opened (for first-frame focus)
  bool menu_just_opened = false;

  // The top bar's FPS text and drive LEDs, the frame/audio telemetry and the
  // tape scope rings are produced by the emulation side: they live in
  // host_state.h (host_status(), host_frame_metrics(), g_host_tape).

  // Options dialog state
  t_CPC old_cpc_settings;
  // The same for two values that live outside t_CPC.
  unsigned char options_old_crtc_type = 0;
  bool options_old_m4_enabled = false;
  // The M4's folder and ROM slot as edited: the board gets them on Apply or
  // Save, with the restart they need.
  std::string options_m4_sd_path;
  int options_m4_rom_slot = 0;
  // ROM slots changed since Settings opened; the change is live already.
  std::bitset<MAX_ROM_SLOTS> options_rom_changed;
  int fullscreen_request = -1;  // desired scr_window, applied after ImGui frame

  // Eject confirmation
  bool show_shortcuts = false;        // Help > Keyboard Shortcuts asked
  int eject_confirm_drive = -1;       // -1=none, 0=A, 1=B
  bool confirm_clear_recent = false;  // Clear Recent asked, awaiting an answer
  bool eject_confirm_tape = false;

  // The tape block index moved to g_host_tape (host_state.h): the IPC
  // 'tape seek' reads it too, and that is not UI state.

  // The ROM slot an open ROM file dialog is for.
  int pending_rom_slot = -1;

  // Tape scope: which ring (g_host_tape) the top bar draws.
  int tape_wave_mode = 0;  // 0=pulse, 1=decoded

  // Virtual keyboard state
  bool vkeyboard_caps_lock = false;   // CAPS LOCK - sticky toggle
  bool vkeyboard_shift_next = false;  // SHIFT - one-shot, clears after 1 char
  bool vkeyboard_ctrl_next = false;   // CTRL - one-shot, clears after 1 char

  // Virtual joystick state
  enum class VJoyTarget : std::uint8_t { Joy0 = 0, Joy1 = 1 };
  VJoyTarget vjoystick_target =
      VJoyTarget::Joy0;  // which CPC joystick to drive
  unsigned vjoystick_held_mask =
      0;                           // matrix bits currently asserted by the vjoy
  int vjoystick_held_target = 0;   // CPC joystick those bits belong to
  bool vjoystick_focused = false;  // vjoy window is the focused one -> host
                                   // arrows+space drive the joystick (and only
                                   // then); also captures the CPC keyboard

  // Docked mode: CPC Screen focus tracking for keyboard routing
  bool cpc_screen_focused =
      false;  // true when CPC Screen tab is the focused window
  bool request_cpc_screen_focus = false;  // set by event loop on app focus gain
  // Where the CPC Screen window drew the picture last, and whether the pointer
  // was on it with nothing in front. For the light gun.
  HostPicture docked_picture;
  bool docked_picture_hovered = false;

  // Layout dropdown (topbar)
  bool show_layout_dropdown = false;

  // Toast notification system
  enum class ToastLevel : std::uint8_t { Info, Success, Error };
  struct Toast {
    std::string message;
    ToastLevel level = ToastLevel::Info;
    float timer = 0.0f;    // seconds remaining
    float initial = 0.0f;  // initial duration (for fade calc)
  };
  std::deque<Toast> toasts;  // rendered bottom-up, newest last
  static constexpr int MAX_TOASTS = 4;
  static constexpr float TOAST_DURATION = 3.5f;
  static constexpr float TOAST_FADE_TIME = 0.5f;
};

extern ImGuiUIState imgui_state;
