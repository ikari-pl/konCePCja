# src

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
The emulator program itself. The chips live in the subdirectories `hw/` (one `Device` per chip) and `subcycle/` (the board that clocks them). The files directly in `src/` are the **host shell**: everything around the machine. That means the main loop and process state, the window and Dear ImGui interface, DevTools (the debugger windows), the text IPC server, the telnet console, `--connect` mode (the GUI as a frontend of a core running elsewhere), media loading (disks, tapes, snapshots, cartridges, flux images), host-side video and audio, keyboard and joystick input, configuration, and the peripheral boards that are still host code (M4, serial interface, plotter, SmartWatch). Global names come from `koncepcja.h` (`CPC`, `driveA`, `pbTapeImage`).

## Key Files
| File | Description |
|------|-------------|
| `kon_cpc_ja.cpp` | Process entry, main loop, Z80/render thread orchestration, config load/save, SDL event dispatch, cleanup. About 6500 lines. |
| `koncepcja.h` | Shared host header: the `t_CPC` configuration struct, SNA layout, loop entry points. |
| `emu_frame.h` | `emu_run_frame()` and `EmuFrameTurn`: the one frame plus every per-frame duty, called by both loops (GUI Z80 thread and `-H`). |
| `subcycle_bridge.{h,cpp}` | The seam between host and board: builds the machine, runs one frame, moves media, ROMs, input and views across. |
| `hw_views.{h,cpp}`, `z80_view.{h,cpp}`, `asic_debug.*`, `crtc_types.*`, `psg_types.h` | Host-side view buffers the bridge fills from Device state, and the Z80 debug view with the firmware/BDOS output hooks. |
| `frame_pacer.h`, `host_clock.*`, `bounded_deadline.h`, `fifo_mutex.h`, `main_thread_request.h` | Timing and threading primitives: the 50 Hz deadline, host clock, call-with-deadline, ticket lock, "run this on the main thread". |
| `host_state.*`, `imgui_state.{h,cpp}`, `cpc_machine.h`, `io_bus.h`, `memory_bus.h`, `layered_memory.h` | UI-neutral telemetry (`host_state`), UI request flags (`imgui_state`), and thin non-owning views over globals. |
| `imgui_ui.*`, `imgui_ui_host.*`, `iui_host.*`, `command_palette.*`, `workspace_layout.*`, `menu_actions.*`, `menu_bridge.h`, `macos_menu.{h,mm}`, `host_chords.*` | Interface: top bar, Settings, menus (one source for ImGui and the native macOS bar; the app menu gets "Check for Updates…" after About when `updater_enabled()`), command palette, dock layout, Cmd/Ctrl chords. `IUiHost` (`iui_host.h`) is the interface the core uses so it never names ImGui. |
| `devtools_ui.*`, `devtools_windows.h`, `debug_target*.{h,cpp}` | DevTools windows. `IDebugTarget` has a local implementation (this process) and a remote one (a core over KCPC). `debug_target_ipc.cpp` is the text IPC `remote dbg ...` view of the same data. |
| `connect_mode.*`, `remote_session.*`, `remote_input.*`, `remote_pacing.h`, `input_sink.*` | `--connect`: the GUI with no machine of its own. `remote_pacing.h` holds the pure decisions (which frames show, when to retry). `input_sink` is the one place keys and typed text leave the keymap. |
| `koncepcja_ipc_server.*`, `telnet_console.*`, `net_socket.*`, `http_guard.h`, `startup_manifest.*`, `shm_region.*`, `recording_replies.h`, `ipc_mru.*`, `ipc_config_save_testable.h`, `trace*.{h,cpp}` | Text IPC (port 6543, about 7500 lines), telnet console (6544), the loopback socket shim, the check that keeps web browsers off the line-based ports, the startup manifest naming this instance's ports, shared memory, IPC reply builders, instruction trace. |
| `slotshandler.*`, `zip_archive.*`, `cartridge.*`, `flux_ingest.*`, `flux_save.*`, `disc_save.*`, `ipf*.{h,cpp}`, `hfe*.{h,cpp}`, `kryoflux_stream.*`, `scp_write.*`, `mfm_encode.*`, `voc_import.*`, `silicon_disc.*`, `picogx_save_path.h` | Media: routes a file to a drive, tape, snapshot or cartridge slot (also from inside a `.zip`); flux containers are decoded to in-memory SuperCard Pro bytes and written back. `disc_save` holds the rules for where a disc's unsaved writes go when it leaves the drive: its own file, else a free name beside it, else the export folder; the bridge keeps a disc none of them takes and tries again. |
| `disk_file_editor.*`, `disk_sector_editor.*`, `disk_format.*`, `drive_status.*`, `drive_sounds.*` | Disc Tools: CP/M directory and AMSDOS header editing, raw sector access, new-disc formats, what is in a drive, synthesized drive noise. |
| `video_host.*`, `video_plugin.h`, `video_gpu.*`, `video_headless.cpp`, `host_present.*`, `host_surface.*` | Presentation: plugin registry, window, SDL_GPU pipelines, putting the machine's canonical RGB24 frame on a surface. `video_headless.cpp` is the SDL-free build's only plugin. |
| `keyboard.*`, `keyboard_manager.*`, `cpc_key_tables.h`, `autotype.*`, `joy_key_capture.h`, `vjoystick_map.h`, `amx_mouse.*`, `phazer_type.h`, `rom_mods.h` | Input: SDL events to CPC matrix scancodes, key-name tables, the AutoTypeQueue, joystick mapping, mouse and light-gun selection, national keyboard ROM patches. |
| `configuration.*`, `config_profile.*`, `config_location.h`, `argparse.*`, `log.*`, `errors.h`, `types.h`, `quit_policy.h`, `launch_echo.h`, `user_export_dir.h`, `video_fallback.h`, `utf8.*`, `window_rescue.h`, `test_window.*`, `ram_fill.*` | Config (INI store, profiles), command line, logging, error codes, and small pure policy headers. |
| `m4board.*`, `m4board_http.*`, `m4board_web_assets.h`, `serial_interface.*`, `serial_config.h`, `plotter*.{h,cpp}`, `smartwatch.*`, `symbiface.*`, `amdrum.*`, `io_dispatch.*` | Peripherals that remain host code, and the I/O port handler registry. |
| `z80_assembler.*`, `z80_disassembly.*`, `z80_opcode_table.*`, `asm_source.*`, `expr_parser.*`, `symfile.*`, `data_areas.*`, `search_engine.*`, `pokes.*`, `gfx_finder.*`, `debug_timers.*` | Debugger back ends: one master opcode table feeds both assembler and disassembler; expressions, symbols, memory search, pokes. |
| `avi_recorder.*`, `wav_recorder.*`, `ym_recorder.*`, `gif_recorder.*`, `session_recording.*`, `savepng.*`, `tape_line_in.*` | Recording and capture: AVI, WAV, YM, GIF, PNG, `.ksr` session files, live tape input. |
| `update_core.{h,cpp}` | The pure core of the update check (no network, files or clock): release version parsing, the Sparkle appcast reader, which release to offer, the feed-link allow list, and the gate, throttle and consent rules. |
| `curl_ca_bundle.h` | Gives libcurl this system's certificate file when the one it was built to use is not there (the AppImage on Fedora or openSUSE). Every `curl_easy_init()` that speaks HTTPS calls it. |
| `update_check.{h,cpp}`, `update_fetch.{h,cpp}` | The update checker: one worker thread (`UpdateChecker`) that fetches the appcast when a check is due or asked for and publishes an `UpdateStatus`; the fetch and clock are injected. `CheckSchedule` is the pure slot bookkeeping (the day's `day_slots`, midnight rollover, the minimum gap across midnight) that both `UpdateChecker` and the Sparkle back end use. `update_fetch` is the HTTPS GET (WinHTTP on Windows, libcurl with `HAS_LIBCURL`, none otherwise) plus the size-cap, cancel and status rules every fetcher shares. |
| `updater.h`, `updater_generic.cpp`, `updater_generic_core.{h,cpp}`, `updater_sparkle.mm`, `updater_off.cpp` | The updater seam the main loop, UI and IPC call (`updater_start/stop/poll`, `updater_view()`, `updater_generation()` (cheap, for per-frame callers), the setters, `updater_gate()`, and `updater_check_now()` (the user's: Sparkle's window on macOS) vs `updater_check_now_background()` (IPC: no window unless an update is found, then Sparkle's own alert, as for a scheduled check); both say Checking before they return). Exactly one back end links: `updater_generic.cpp` (`KONCPC_UPDATER`, not macOS) is thin wrappers around one `GenericUpdater` (`updater_generic_core.{h,cpp}`, compiled in every build so `test/updater_generic_test.cpp` drives it with a fake fetch), which runs an `UpdateChecker` and copies its findings into `CPC.updates` (an `update::Settings`; consent is an `update::Consent`, -1/0/1 in the INI) on the main thread only; `updater_sparkle.mm` (`KONCPC_UPDATER` + `KONCPC_HAVE_SPARKLE`, macOS) drives Sparkle 2: no controller at all when the gate is closed, `checkForUpdatesInBackground` at each `CheckSchedule` slot and for IPC checks from `updater_poll()`, consent and last check read from Sparkle's defaults and mirrored into `CPC.updates`, and the install-and-relaunch quit routed through `koncpc_confirm_update_quit()` (the unsaved-disc question) before Sparkle's handler runs; `updater_off.cpp` (every other build) makes each call a no-op. Each file guards its whole body with its condition. |
| `update_ui.h` | What the update UI shows, as pure functions of an `UpdaterView`: the topbar notice's parts (`update_notice_parts`, "Download the .deb" under `KONCPC_PACKAGED_DEB`, which `debian/rules` sets), the Settings status line, the "not available in this build" rule (`update_controls_available`) and the allow-listed link a notice opens, and `UpdateViewCache` (the topbar's view and notice parts, rebuilt only when `updater_generation()` moves). `imgui_ui.cpp` draws them: the notice or the consent prompt in the topbar's own row (never on macOS, `kUpdateNoticeInApp`; Sparkle owns that UI there), the "Updates" group in Settings ▸ General, and "Check for updates now" in the command palette. |
| `*_testable.h` (`imgui_ui_testable.h`, `trace_step_testable.h`, `ipc_config_save_testable.h`) | Pure logic split out of a UI or IPC file so a unit test can include it without ImGui, SDL or a machine. |
| `si_rom.asm`, `si_rsx.asm`, `si_serial.asm`, `serial_com.asm` | Z80 sources for the emulated Serial Interface ROM and the CP/M `SERIAL.COM` tool (build notes are in each file's header). `si_rom.bin` is the assembled ROM. |

## Subdirectories
| Directory | Purpose |
|-----------|---------|
| `hw/` | The chips, one `Device` each, pin-level (see `hw/AGENTS.md`) |
| `subcycle/` | The board that builds and clocks the Devices (see `subcycle/AGENTS.md`) |
| `kcpc/` | KCPC binary frontend server, client, frame ring (see `kcpc/AGENTS.md`) |
| `compat/` | MSVC portability shims (see `compat/AGENTS.md`) |
| `scalers/` | 2x pixel-scaling kernels (see `scalers/AGENTS.md`) |
| `shaders/` | GPU shader sources and generated blobs (see `shaders/AGENTS.md`) |

## For AI Agents
### Working In This Directory
- **Files are found by glob.** The Makefile takes every `src/**/*.cpp` (and `*.mm` on macOS) and CMake globs `src/*.c`, `src/*.cpp`; a new file needs no list entry. The exceptions are the two gates below.
- **UI-free build.** `make KONCPC_MODERN_UI=0` leaves out `MODERN_UI_FILES` (`imgui_ui`, `imgui_ui_host`, `devtools_ui`, `debug_target_local`, `command_palette`, `workspace_layout`) and `SDL_HOST_FILES` (`video_host`, `video_gpu`, `test_window`), and links no SDL. Code in the other files must not include ImGui or SDL headers directly; SDL-only code sits behind `KONCPC_SDL`, clocks go through `host_clock.h`, surfaces through `host_surface.h`. Both lists exist in `Makefile` and `CMakeLists.txt` and must be changed together.
- **Threads.** The machine runs on the Z80 thread (GUI) or the main thread (`-H`). Socket and UI threads never touch it directly: reads go through `kcpc::Gate`, changes take `CpcPauseLease` (rules in the root `AGENTS.md`). `EmuFrameTurn` in `emu_frame.h` documents the handshake (`g_emu_paused` / `g_z80_idle`, all seq_cst): check the pause before marking the runner busy, never the reverse.
- **Main-thread-only work** (machine rebuild, config save) requested from a socket thread goes through `main_thread_request.h`; the main loop drains it once per frame.
- **Telemetry vs UI flags.** Data the emulation side produces goes in `host_state.h`; request flags the UI sets go in `imgui_state.h`. `imgui_state.cpp` is compiled in every build so the symbol always resolves.
- **A new IPC command** goes in `koncepcja_ipc_server.cpp` and in `docs/ipc-protocol.md`. `./koncepcja` answers `help` with the real list; the table in the root `AGENTS.md` is a copy.
- **A new DevTools window** is registered once in `devtools_windows.h` (key, timing name, whether its data is on the wire). Its data goes through `IDebugTarget`, otherwise the window is greyed out under `--connect`.
- **Files excluded from lint:** `argparse.{cpp,h}`, `compat/` and `m4board_web_assets.h` are excluded from clang-format and clang-tidy by `VENDORED_EXCLUDE` in the `Makefile`. `argparse` is first-party despite the exclusion.
- **Config beside the Windows program is a template too:** it is saved to `%APPDATA%\konCePCja\koncepcja.cfg` (`shipped_config_dir()`), unless it was named with `-c`.
- **Config inside the macOS app bundle is a template:** a config read from `Contents/Resources` is saved to the profile config (`config_location.h`, `koncpc_config_write_path()`; the first save copies it there), and the sidecars (`imgui.ini`, `layouts/`) follow `koncpc_config_sidecar_file()`. Writing inside the bundle breaks its signature and a Sparkle update would wipe it. The same goes for the folders the program writes to: `config_path_kind()` sorts the config's path keys into user data (`snap_path`, `sdump_dir`, `printer_file`, `dsk_path`, `tape_path`, `cart_path`; `__USER_PATH__` in `koncepcja.cfg.tmpl`, which the bundle stamps as `~/Library/Application Support/konCePCja/konCePCja`) and shipped content (`rom_path`, `resources_path`; `__SHARE_PATH__`, `../Resources`). `loadConfiguration()` reads every path key through `read_path()`: `~/` is expanded (`config_expand_home()`) and a user-data path inside the running bundle is moved out (`config_relocate_out_of_bundle()`), so the next save writes the new value. Before it, `koncpc_move_user_files_out_of_bundle()` moves what 6.10.0 left in the bundle (`bundle_user_file_moves()`, `move_user_files()`: copy, then delete, never replace). Exports that cannot write their folder fall back to the pref path (`writable_dir_or()`, `koncpc_pref_dir()`, `koncpc_user_export_dir()`). A profile config read from inside a bundle runs with the working directory at `Contents/MacOS`, as the bundle config does, so its `../Resources/...` paths resolve. Because the working directory can move there, `koncpc_main()` makes the command-line files (slot files, `-i`, `-s`) absolute against the launch directory right after `parseArguments()` (`koncpc_absolutize_launch_paths()` in `argparse.h`, tested in `test/argparse.cpp`), and the value of each path key given with `-O` (`config_key_is_path()`).
- **Config keys:** `t_CPC` in `koncepcja.h`, the reader in `kon_cpc_ja.cpp` and `configuration.cpp` move together; model range is 0..3 (see `config_profile.cpp`).

### Testing Requirements
- Unit tests are in `../test/*.cpp`, built into one `test_runner`: `make -j$(sysctl -n hw.ncpu) ARCH=macos koncepcja test_runner`, then `./test_runner --gtest_filter='Foo*'`; `make unit_test` runs the whole suite shuffled.
- Pure logic has its own test file named after the header: `frame_pacer_test.cpp`, `remote_pacing_test.cpp`, `quit_policy_test.cpp`, `main_thread_request_test.cpp`, `bounded_deadline_test.cpp`, `startup_manifest_test.cpp`, `ipc_config_save_test.cpp`, `trace_step_test.cpp`, `host_present_test.cpp`, `emu_frame_test.cpp`, `net_socket_test.cpp`, `http_guard_test.cpp`. Others are named after the subject (`argparse.cpp`, `configuration.cpp`, `keyboard.cpp`, `ipc_server.cpp`). Do not guess a test name: `ls ../test`.
- DevTools render paths are tested headless (`devtools_render_test.cpp`) by counting draw vertices; changing a core window's drawing breaks `CoreWindowsDrawWhatTheyDrewBeforeTheSeam`.
- IPC and runtime behaviour: `make e2e_test` (`test/integrated/run_tests.sh`). Two test runners at once cause false M4 HTTP failures.
- Before pushing a source change: `make clang-tidy-changed BASE=origin/master` and `make clang-format`.
- Windows CI uses MINGW and MSVC: guard `<winsock2.h>` behind `_WIN32` (sockets belong in `net_socket.cpp`), and avoid `strncpy`.

### Common Patterns
- A pure decision is a header with no I/O (`*_pacing.h`, `*_policy.h`, `*_testable.h`) and the thread or socket code calls it.
- Callbacks on the frame runner or under a lock only copy memory or post to the lock-free event ring.
- Code that owns a seam says so in its first comment block (bead ids such as `beads-3sp.6` point to the issue tracker); read that block before changing the file.
- Names: `enum class` for any fixed set of values; reference out-parameters; specific exception types, never `catch(...)`.
- User-writable output (traces, dumps, screenshots) goes through `user_export_dir.h`, never `SDL_GetBasePath()`.

## Dependencies
### Internal
- `hw/`, `subcycle/` (the machine), `kcpc/` (binary server and client), `compat/`, `scalers/`, `shaders/`, `../vendor/` (ImGui, SDL, TextEditor, msf_gif).
### External
- SDL3 (pre-built submodule under `vendor/SDL`), Dear ImGui, libpng, zlib, optionally libjpeg (`HAS_LIBJPEG`, AVI recorder).

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
