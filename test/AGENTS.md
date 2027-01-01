# test

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
The unit tests of konCePCja, written with GoogleTest (gtest, Google's C++ test
framework). Every `.cpp` under `test/` (this directory and all subdirectories)
is compiled into one binary, `test_runner`, which links the emulator's own
object files. `test/main.cpp` holds the only `main()`. The end-to-end tests,
which start the real emulator, live in `integrated/`; the chip-level tests of
the sub-cycle board live in `hw/`.

## Key Files
| File | Description |
|------|-------------|
| `main.cpp` | The only `main()`: `InitGoogleTest` then `RUN_ALL_TESTS`, with `CPC.sdump_dir` in the temp folder so that a disc left unsaved never lands in the user's own folders. |
| `disc_save_test.cpp` | Nothing written to a disc is lost on a re-insert, eject, swap, rebuild or exit (`src/disc_save.*` and the bridge's media swaps). |
| `host_media_test.cpp` | Media outside the machine's saved state: the Symbiface's hard disc images and the Silicon Disc outlive a full disk, a rebuild and the process; the Speed Test writes to none of them, nor to a floppy, and a disc write or FORMAT goes on under it; a loaded state runs on the same whatever ran before it; a session replay runs on the recorded Silicon Disc, gives the user's back and leaves no key down. |
| `*_test.cpp` | Newer tests, named after the unit they cover (`frame_pacer_test.cpp`, `kcpc_server_test.cpp`, `remote_session_test.cpp`, ...). |
| `<name>.cpp` (no `_test`) | Older tests that mirror a source file name (`zip.cpp`, `symfile.cpp`, `disk.cpp`, `z80_assembler.cpp`, `ipc_server.cpp`, ...). Both naming styles are in use; either is picked up. |
| `kcpc_*_test.cpp`, `kcpc_fake_machine.h`, `kcpc_test_wire.h` | KCPC binary protocol: codec, gate, events, server, client, input. `kcpc_fake_machine.h` is the fake machine the server and client tests both run against; `kcpc_test_wire.h` holds the socket loops they share. |
| `ui_shell_test.cpp`, `ui_symbols_test.cpp` | File dialog results, media opening, the F1 hub's slots, the Layout menu, the virtual keyboard, theme contrast; the symbols drawn into the font. |
| `devtools_render_test.cpp`, `pause_hub_render_test.cpp`, `headless_imgui.h` | Render tests for DevTools windows. `headless_imgui.h` starts a Dear ImGui context with no window or backend. |
| `light_gun_aim_test.cpp` | Window point to frame pixel for the light gun, in the classic and the docked layout, and without a window. |
| `host_present_test.cpp`, `host_present_goldens.inc` | Hash-checked output of the host presentation path; the `.inc` file holds the expected hashes. |
| `audio_pace_test.cpp` | The pitch, queue bounds and tape line-out samples at each `[system] speed` (`audio_pace_testable.h`), with made-up times. |
| `frame_pacer_test.cpp`, `host_pacing_thread_test.cpp`, `remote_pacing_test.cpp` | The 50 Hz pacing decisions (own clock, no real sleeping, except the OS thread-wake measurement in `host_pacing_thread_test.cpp`). |
| `ipc_test_client.h`, `stuck_z80_thread.h`, `test_bridge_rom.h`, `reset_host.h` | Fixtures: a client of the text IPC server under test, a Z80 thread that never ends its frame, a board brought up on a synthetic 32 KB ROM, and the host memory `emulator_reset()` needs. |
| `flux_encode_util.h`, `file_size_limit.h`, `timing_data.h` | Header-only helpers: synthetic disc builders, a scoped file-size limit for disk-full cases, Z80 timing tables. |
| `bundle_migration_test.cpp`, `config_test_tree.h` | Tests for user files inside the macOS app and the temporary filesystem fixture shared with `config_location_test.cpp`. Exercises migration, update blocking and retries on a later launch. |
| `config_location_test.cpp` | `config_location.h`: a config read from the macOS app bundle is saved to the profile config, every other one where it was read; the profile path's XDG/HOME order; which path keys are user data and which shipped content, user-data paths moved out of the bundle (absolute, relative to `Contents/MacOS`, outside it), `~/` expansion, the bundle template stamping no user folder inside the bundle, the migration list (never a shipped file) and `move_user_files()` / `writable_dir_or()` on a temp tree (moves, never replaces, runs twice safely, falls back when unwritable). |
| `update_core_test.cpp` | The update check's pure core: versions, appcast parsing from inline feeds and from `tools/testdata/appcast/expected.xml` (the feed `tools/make_appcast.py` generates, `UpdateCore.ParsesGeneratedFeed`), offer choice, link allow list, gate/throttle/consent rules, the launch count; and from `updater.h` the gate a launch assembles (`updater_gate`) and the off back end answering every seam call. Nothing reaches the network. |
| `updater_generic_test.cpp` | The Windows/Linux updater back end (`GenericUpdater`) with a fake fetch, a fixed clock and its own `update::Settings`: consent from the settings, ask-on-second-launch, `set_automatic`, skip and dismiss written back (or not), `poll`/`stop` copying the check time, the generation folding across `stop()`, and `safe_link` on the view's links. |
| `update_check_test.cpp` | The update checker thread with a fake fetch and fixed clock (offer, up to date, portal page, network error, consent, skip, prompt stop during a hung fetch), and the fetchers' shared size-cap/cancel/status rules. The Windows cancellation test waits for a TLS handshake on an ephemeral loopback socket and checks that shutdown interrupts the real WinHTTP fetch. No test contacts an external server. |
| `update_config_test.cpp` | The `[updates]` config section (`CPC.updates`): consent, skipped version, 64-bit `last_check`, launch count; load, save, reload and defaults. |
| `command_palette_render_test.cpp` | The command palette driven by real key events in headless frames: arrows, Enter, filtering and the IPC tab's history, that it opens over the main window with multi-viewport on, and that its menu actions run the action rather than press a CPC key. |
| `update_ui_render_test.cpp` | The update UI (`update_ui.h` and its ImGui drawing in `imgui_ui.cpp`): the notice's words, with and without a notes link and for the `.deb`; that the notice, consent prompt and Settings group draw (vertex counts, `headless_imgui.h`) only when the injected `UpdaterView` calls for them; the narrow-topbar fallback; the topbar's view cache refreshing only when the generation moves; the palette entry's disabled rule. `command_palette.cpp` covers the palette's disabled entries. |
| `m4board_test.cpp`, `m4board_net_test.cpp` | The M4 Board's host side, driven by the packets its ROM sends: files, and sockets, lookups and downloads against a loopback server of the test's own. |
| `utf8_paths_test.cpp` | Narrow paths are UTF-8 for `fopen()` and `std::filesystem` (on Windows through the application manifest), and a name that is not UTF-8 is an error, not an exception. |
| `stored_zip.h` | `stored_zip(name, payload)`: a one-entry .zip built in memory, for entry names no fixture has. |
| `version_source_test.cpp`, `licence_files_test.cpp` | Guard tests on repository files (version manifest, licence text), not on emulation. |

## Subdirectories
| Directory | Purpose |
|-----------|---------|
| `cartridge/` | Cartridge (`.cpr`, `.xpr`) fixture files (see `cartridge/AGENTS.md`). |
| `hw/` | Chip and board tests of the sub-cycle core, plus their corpora (see `hw/AGENTS.md`). |
| `integrated/` | End-to-end suites that start the emulator (see `integrated/AGENTS.md`). |
| `symfile/` | `example.sym` and `expected.sym`, read by `symfile.cpp`. |
| `zip/` | `test1.zip`, read by `zip.cpp`, `fileutils.cpp` and `slothandler.cpp`. |

## For AI Agents
### Working In This Directory
- Tests open fixtures by paths relative to the repository root
  (`test/zip/test1.zip`, `test/cartridge/dummy.cpr`, `rom/cpc6128.rom`). Run
  `test_runner` from the repository root, never from `test/`.
- No registration step: the Makefile finds tests with
  `find test -name \*.cpp` and CMake uses `file(GLOB_RECURSE ... test/*.cpp)`
  (`CONFIGURE_DEPENDS`). A new `.cpp` anywhere under `test/` is built. Do not
  add a second `main()`.
- Tests reach emulator globals with `extern` declarations (`extern t_CPC CPC;`),
  never by redefining them.
- Logic that is hard to test inside a UI or socket file is split out into a
  `*_testable.h` header in `src/`; test that header.
- The `HostPresent*` hashes in `host_present_goldens.inc` change only when the
  picture is meant to change. To regenerate, as written in
  `host_present_test.cpp`:
  `KONCPC_REGEN_GOLDENS=1 ./test_runner --gtest_filter='HostPresent*' | grep '^GOLDEN' | sed 's/^GOLDEN //' > test/host_present_goldens.inc`
- Code is formatted with clang-format `-style=Google`; `make clang-format`
  checks `TEST_SOURCES` and `TEST_HEADERS` too.

### Testing Requirements
- Build and run, from the root (commands from the Makefile and root
  `AGENTS.md`):
  - `make -j$(sysctl -n hw.ncpu) ARCH=macos koncepcja test_runner`
  - `make unit_test` (runs `./test_runner --gtest_shuffle`; on Windows it
    first runs `distrib` and works in the archive directory).
  - One suite: `./test_runner --gtest_filter='Foo*'`.
- `--gtest_shuffle` is on: tests must not depend on order. A helper that
  leaves the machine paused or a global changed leaks into the next test
  (`stuck_z80_thread.h` exists to put the machine back running).
- Container indexing changes: also run `make -j$(nproc) HARDEN=1 unit_test`.
- Do not run two `test_runner` processes at once: they race on the M4 HTTP
  port and `M4HttpTest` fails for no code reason.
- Windows/MinGW builds have no `/tmp`: use
  `std::filesystem::temp_directory_path()`.

### Common Patterns
- Tests that need the firmware skip rather than fail when it is missing
  (`GTEST_SKIP() << "rom/cpc6128.rom not found (run from project root)"`).
- Time-dependent code is tested with an injected clock or resolver so nothing
  sleeps (`frame_pacer_test.cpp`, `bounded_deadline_test.cpp`).
- A render test must assert `TotalVtxCount`: a collapsed ImGui window draws
  nothing and does not crash, so "no crash" proves nothing
  (`headless_imgui.h`).
- A test file opens with a comment saying why it exists and, for regressions,
  the beads issue id (`beads-xxxx`); keep that when adding tests.

## Dependencies
### Internal
- Compiles against `src/` headers and links the `src/` objects; `hw/` tests
  link `src/hw/` and `src/subcycle/`.
- `KONCPC_SOURCE_DIR` is defined for the test build (Makefile `TEST_CFLAGS`,
  CMake) so `version_source_test.cpp` and `licence_files_test.cpp` find the
  repository files from any working directory.

### External
- GoogleTest and GoogleMock from the `googletest/` checkout (the makefile
  fetches the pinned commit if absent); Dear ImGui and SDL3 headers for the UI tests.

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
