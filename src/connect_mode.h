#pragma once

// `koncepcja --connect <port>`: the GUI binary as the frontend of a remote
// core (beads-3sp.3, phase 5 of beads-cv2). It builds no machine. A
// remote::Session (remote_session.h) holds the KCPC connection and the frame
// ring; its frames reach the window through the same presenter, video ring
// and frame signal the local machine's do, so the render thread, plugins,
// CRT shaders and ImGui stay as they are.
//
// This file is the seam between that session and the rest of the program:
// the mode flag everything else asks, which actions a frontend offers, the
// frontend's own text IPC (decision D-F) and its main loop.
//
// What is off in --connect: every menu, key and IPC command that acts on a
// machine, the DevTools windows whose data the wire does not carry
// (koncpc_debug_window_on_the_wire()), the mouse and the light gun, audio
// (decision D4) and the Settings dialog. What is on: the picture, the run
// state, pause/run and taking control, fullscreen, screenshots, quitting, input
// (beads-3sp.4): the window's keys, the joysticks, paste and the virtual
// keyboard go to the core through the input sink (input_sink.h,
// remote_input.h), and DevTools with stepping and the windows the wire
// carries (beads-3sp.6, debug_target_remote.h).

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "debug_target.h"
#include "remote_session.h"

// True once koncpc_main() took the --connect branch; set before any other
// thread starts and never changed after.
bool koncpc_connect_mode();
int koncpc_connect_port();
void koncpc_connect_set_port(int port);

// Whether the menu action `action` (a KONCPC_KEYS value) does anything in
// this process. Everything is available to a local machine; a frontend
// offers the host's own actions, pause/run and input.
bool koncpc_action_available(int action);

// Whether the DevTools window `key` shows data the wire carries, so that a
// --connect frontend draws it: `on_the_wire` in kDevToolsWindows
// (devtools_windows.h).
bool koncpc_debug_window_on_the_wire(const char* key);
// Whether the Window menu entry `key` (a DevTools window key, or one of the
// "$" specials) is offered: every one locally, those above in --connect.
bool koncpc_debug_window_available(const char* key);

// The remote core's DevTools data (render thread; see debug_target.h).
dbg::IDebugTarget& koncpc_connect_debug_target();
// Once per frame on the render thread in --connect, before DevTools draw:
// opens DevTools when the core stopped at a breakpoint, watchpoint or I/O
// breakpoint, as a local stop does.
void koncpc_connect_debug_frame();

// koncpc_menu_action()'s --connect half: true when the caller should carry
// on with the local handling (an action of the host's own), false when this
// handled or refused it.
bool koncpc_connect_menu_action(int action);

// The frontend's text IPC (decision D-F). nullopt for a command the normal
// handler answers the same way in both modes (ping, version, gui, quit);
// otherwise the reply. A command that needs a local machine is refused with
// `ERR 409 no-local-machine`.
// `line` is the command as received, for the commands that take the rest of
// it verbatim (`remote type`).
std::optional<std::string> koncpc_connect_ipc(
    const std::vector<std::string>& parts, const std::string& line);

// The session, for the UI: copies, never a wait on the socket.
remote::Status koncpc_connect_status();
void koncpc_connect_post(remote::Command command);
bool koncpc_connect_copy_shown(std::vector<std::uint8_t>& rgb24,
                               std::uint64_t& seq, bool& paused);

// Starts the session (frames go to the window), and stops it: first thing
// in the teardown, before the video it presents into goes.
void koncpc_connect_start();
void koncpc_connect_stop();

#ifdef KONCPC_SDL
// The main loop of a --connect frontend, in place of the local machine's.
// Returns only through cleanExit(), which ends the process.
[[noreturn]] void koncpc_connect_main_loop();
#endif
