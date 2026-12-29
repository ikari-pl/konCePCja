#pragma once

// Modern-UI public surface — function declarations for the ImGui +
// SDL_GPU build.  When KONCPC_BUILD_MODERN_UI=OFF the implementations
// in imgui_ui.cpp / devtools_ui.cpp / video.cpp are excluded, so this
// header is only included from translation units that themselves are
// part of the modern-UI compile.
//
// The data side of the UI (the `imgui_state` singleton + telemetry
// fields the core writes into) lives in `imgui_state.h`, which is
// headless-safe.  This header re-exports `imgui_state.h` so existing
// modern-UI callers keep compiling unchanged.

#include <functional>
#include <string>
#include <vector>

#include "imgui.h"
#include "imgui_state.h"

// Scale a hand-tuned pixel constant by the display's DPI scale.
//
// Hard-coded sizes (window sizes, item widths, paddings) are in ImGui
// coordinates, which on Windows are raw pixels.  Wrapping such a literal in
// this keeps its physical size as the desktop scale changes, so text and the
// box around it grow together.  Returns the value unchanged at 100%.
inline float ui_dpi_px(float px) {
  float const s = ImGui::GetStyle().FontScaleDpi;
  return px * ((s > 0.0f) ? s : 1.0f);
}

void imgui_init_ui();
// The colours and sizes every window is drawn with; part of imgui_init_ui().
void imgui_apply_theme();
// The on-screen CPC keyboard; exposed for the render tests.
void imgui_render_vkeyboard();
// The status bar; exposed for the render tests.
void imgui_render_statusbar();
// The topbar's Layout menu; exposed for the render tests.
void imgui_render_layout_dropdown();

// Call from every SDL file dialog callback, with the list SDL gave it. SDL
// may run that callback on a thread of its own, so `on_pick` is kept and runs
// on the UI thread, with the chosen path, in imgui_run_dialog_results(). A
// cancelled dialog runs nothing; one that could not open says so.
void imgui_dialog_closed(const char* const* filelist,
                         std::function<void(const std::string&)> on_pick);
// Runs what the closed dialogs left; imgui_render_ui() calls it every frame.
void imgui_run_dialog_results();

void imgui_render_ui();
// Blocks (bounded by Step Out's own 5s timeout) until a Step Out that was
// dispatched to a background thread has finished, so the app never tears
// down state a still-running step-out thread is touching. Call once from
// the main thread during shutdown, before the Z80 thread is joined.
void dbg_step_walk_await_shutdown();
bool dbg_step_walk_running();
void dbg_run_to_address(word target);
// The debugger step group, shared by the DevTools toolbar, the Disassembly
// window's menu bar and the F5/F7 shortcuts (see debug_step_controls() in
// imgui_ui_testable.h for what is enabled when).
void dbg_step_in();
void dbg_step_over();
void dbg_step_out();
void dbg_run_pause_toggle();
// Whether the GUI shows the machine as stopped: every Run/Pause toggle and
// label asks this. It is cpc_announced_stopped() (lock-free), not
// g_emu_paused, which another actor's pause lease also sets on a running
// machine: a Pause clicked then was taken for a Run (beads-wwz8).
bool dbg_machine_stopped();
// Toast how the last step walk ended (once); a no-op while one is running.
void dbg_step_walk_poll_outcome();
int imgui_topbar_height();
// Where the bars at the top of the main window end, in ImGui coordinates. The
// DevTools bar counts from the frame it is shown, before it was ever measured.
float imgui_bars_bottom();
void imgui_open_menu();
void imgui_close_menu();
// The F1 pause hub (Transport / Status / Save States). Drawn by
// imgui_render_ui() while imgui_state.show_menu; exposed for the headless
// render tests.
void imgui_render_menu();

// The Settings window. Drawn by imgui_render_ui() while
// imgui_state.show_options; exposed for the headless render tests.
void imgui_render_options();
// The hub's Eject A/B/Tape + DevTools row (see imgui_ui_testable.h's
// hub_media_buttons for the enable logic); exposed for the render tests.
struct HubMediaButtons;
void imgui_render_hub_media_row(const HubMediaButtons& media, float width);
// Free every cached save-state slot thumbnail GPU texture.  Must be called
// before video_shutdown() (e.g. on a renderer switch) so stale texture handles
// are never used or freed against a destroyed render device.
void imgui_invalidate_slot_thumbs();

// Returns true when any keyboard-consuming UI is active (menus, dialogs,
// text fields, popups). A focused DevTools window does not count: the CPC
// stays playable beside it. Single source of truth — used by both
// the keyboard capture policy in imgui_ui.cpp and the event filter in
// kon_cpc_ja.cpp. Does NOT include the virtual keyboard (mouse-only).
bool imgui_any_keyboard_ui_active();

// The debugger's own keys: true when F<f_key> with these modifiers is a step
// or run/pause key and a DevTools window has the keyboard. The event loops
// ask this so the same press does not also run the emulator command bound to
// the key (F5 is Reset).
bool imgui_debugger_takes_key(int f_key, bool shift, bool other_modifier);
// Runs the debugger key pressed this frame, if any. Call after the DevTools
// windows are drawn.
void imgui_debugger_shortcuts();

// Toast notifications
void imgui_toast(
    const std::string& message,
    ImGuiUIState::ToastLevel level = ImGuiUIState::ToastLevel::Info);
// The render thread's half of imgui_toast(), which any thread may call: ages
// the toasts by `dt` seconds, drops the expired ones and copies the rest into
// `shown`, oldest first, all under the toasts' lock.
void imgui_toasts_tick(float dt, std::vector<ImGuiUIState::Toast>& shown);

// MRU (recent files): koncpc_mru_push() in ipc_mru.h.

// tape_scan_blocks() moved to tape.h (callable from headless builds).

void imgui_toast_info(const std::string& message);
void imgui_toast_success(const std::string& message);
void imgui_toast_error(const std::string& message);

class CpcPauseLease;
// For a UI holder of a pause lease: true when the Z80 thread went idle. When
// the wait timed out, restores the run state the lease found, tells the user
// nothing was changed, and returns false -- the caller must then skip its
// work.
bool imgui_lease_ready(CpcPauseLease& lease);

// Serial Terminal window
void imgui_render_serial_terminal();

// Plotter Preview window
void imgui_render_plotter_preview();

// ── Updates (design §5.3, §5.4); what they show is in update_ui.h ──
struct UpdaterView;
class UpdateViewCache;
// After Pause, draw the notice if it fits and position the action buttons.
// right_w reserves room for the FPS or PAUSED label.
void imgui_layout_update_row(float right_w, const UpdateViewCache* cache);
class CommandPalette;
// The topbar's update notice for `v`: "konCePCja X is available — What's
// new · Download · Skip this version · ✕", drawn on the current line. Draws
// nothing without an undismissed offer. With `max_width` > 0 it drops
// "What's new" and "Skip this version", then the sentence, to fit, and draws
// nothing when even the version, Download and ✕ do not fit. The topbar
// calls it with updater_view(); not on macOS, where Sparkle shows offers.
void imgui_render_update_notice(const UpdaterView& v, float max_width = 0.0f);
// "Check for new versions automatically? Yes / No" on the current line,
// while `v.ask_consent`; nothing when it does not fit in `max_width` (> 0).
void imgui_render_update_consent(const UpdaterView& v, float max_width = 0.0f);
// The Settings "Updates" group (General tab).
void imgui_render_update_settings(const UpdaterView& v);
// Adds every menu action to `palette`, each running what its menu item runs.
void imgui_register_action_commands(CommandPalette& palette);
// Adds what the menus hold beside those actions: media, Settings pages, windows
// and Help.
void imgui_register_ui_commands(CommandPalette& palette);
// Adds "Check for updates now" to `palette`, greyed out while
// update_controls_available(updater_view()) is false.
void imgui_register_update_command(CommandPalette& palette);
