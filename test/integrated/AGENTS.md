# integrated

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
The end-to-end (e2e) tests: they start the real `koncepcja` binary and check
what it does from outside, through its command line, its printer output, the
text IPC (port 6543) or the KCPC binary protocol. `make e2e_test` runs
`cd test/integrated && ./run_tests.sh`. The unit tests in `../` do not start
the emulator.

## Key Files
| File | Description |
|------|-------------|
| `run_tests.sh` | The runner. It loops over `*/test.sh`, runs each one from its own directory under a timeout (`E2E_TEST_TIMEOUT`, default 300 s; needs `timeout` or `gtimeout`), counts passes and prints `PASSED` or `FAILED (n%)`. It exports `KONCPC_TEST_WINDOW=1` so test windows ignore the person at the keyboard. |
| `ipc_harness.py` | The IPC test client and suite. `KoncepcjaIPC` talks to the server; `EmulatorRunner` starts and stops an emulator per test; `make_test_rom()` builds a synthetic system ROM. Runs with `SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy`. |
| `test_update_ipc.py` | The `update` IPC command with the updater off (every e2e launch sets `KONCPC_NO_DIALOGS=1`): `update status` shape and `enabled=0` with this build's version, `update check` refused with `ERR 409 updates-off`. Run by `update_ipc/test.sh`. |
| `headless_smoke.py` | Boots `-H`, reads the ports from the startup manifest on stdout, drives ping/regs/pause/run and quits. `--ui-free` checks a `KONCPC_MODERN_UI=0` build (no ImGui and no SDL linked, SIGTERM ends with 143). |
| `package_smoke.py`, `macos_package_smoke.sh`, `linux_package_smoke.sh` | Release package checks: `--version`, then boot and run BASIC, from an empty directory and an empty home per run, both with non-ASCII names in `package_smoke.py` (macOS and Windows; `.dmg` or `koncepcja-macos.zip`; `.deb` or AppImage). The macOS one also checks Info.plist (a numeric `CFBundleVersion`, `LSMinimumSystemVersion`, and that no Mach-O in the bundle has a minos above it; for the zip, above the executable's) and, when the bundle holds `Sparkle.framework`, its strict signature and the `SUFeedURL` / `SUPublicEDKey` keys. Run by the packaging workflows, not by `run_tests.sh`. |
| `test_make_install.sh`, `test_win_deps.sh`, `test_win_package.sh` | Install and Windows package checks, used by CI with a destination or architecture argument. |
| `cross_engine_harness.py` | Compares register and memory fingerprints of two emulator runs at frames 30, 60 and 120 after a cold boot. Nothing in the Makefile, scripts or workflows runs it. |
| `README.md` | Early planning notes on test ROMs and coverage goals. It is not a description of what runs. |

## Subdirectories
| Directory | Purpose |
|-----------|---------|
| `ipc/` | `test.sh` runs `ipc_harness.py`. |
| `headless_smoke/` | `test.sh` runs `headless_smoke.py`. |
| `update_ipc/` | `test.sh` runs `test_update_ipc.py`. |
| `make_appcast/` | `test.sh` runs `tools/test_make_appcast.py` (the update feed generator; no emulator, no network). |
| `release_scripts/` | `test.sh` runs `tools/test_macos_notarize.py` and `.github/scripts/dco-check.test.js` (no emulator, no network). |
| `kcpc/` | The KCPC protocol suite (see `kcpc/AGENTS.md`). |
| `recording/` | `test_recording.py` (WAV, AVI, YM recording over IPC) and `test.sh`, which runs it twice: `-H` and `--gui`. |
| `dsk/` | Loads `hello.zip`, runs `hello`, and diffs `output/printer.dat` with `expected.dat`. |
| `scr_style/` | Runs once per video plugin (`scr_style=0..N-1`) and diffs the printed `style=N` line with `model/printer.dat.N`. It checks that no plugin crashes, not what it draws. It compares the name in the emulator's "Video style in use" log line with `--list-plugins`: a plugin that was replaced by another one (no GPU) is reported as SKIPPED; with `KONCPC_REQUIRE_GPU=1`, which the Linux CI job sets, that is a failure, and a log without the line always is. |
| `scripted_operations_timing/` | Screenshot diff against `model/screenshot.png`. Skipped under the dummy video driver and on macOS and Windows (the reference is Linux-specific). |
| `perf_benchmark/` | `benchmark.py`: compares plugin frame timing through IPC metrics. Manual tool. |
| `zexall/` | `zexall.com`, the Z80 instruction exerciser, with its README. Not wired into `run_tests.sh`. |

## For AI Agents
### Working In This Directory
- `run_tests.sh` finds suites with the glob `*/test.sh`: a new suite is a new
  directory with a `test.sh` that exits 0 on success. Nothing else registers it.
- Python suites fail closed: `test.sh` exits 1 when `python3` is missing, unless
  `KONCPC_ALLOW_SKIP_IPC=1`. This is deliberate (a harness that was never
  invoked once let a step-out bug ship). Keep that behaviour.
- `ipc/`, `headless_smoke/`, `update_ipc/`, `kcpc/` and `recording/` `cd` to the repository
  root before running Python, because the emulator finds `rom/` and `resources/`
  relative to its working directory. `dsk/`, `scr_style/` and
  `scripted_operations_timing/` instead run `koncepcja` from the repository
  root from their own directory with their own `koncepcja.cfg`.
- Never assume port 6543. Read `ports.*` from the startup manifest (or "IPC:
  listening on port"): the server probes forward past a busy port.
- Scripted launches must set `KONCPC_NO_DIALOGS=1` (the harness does).
  `-a KONCPC_WAITBREAK` before `-a KONCPC_EXIT` is required: without it the
  exit fires before BASIC has run the typed command (see `scr_style/test.sh`).
- A new video plugin needs a new `scr_style/model/printer.dat.<N>` containing
  `style=<N>` with CR LF, or that suite fails.
- `ipc_harness.py` shows the traps: `mem write` and `disasm` do not see the same
  memory (use `make_test_rom` for restart vectors; pin `system.model=2`);
  `SDL_VIDEODRIVER=dummy` still runs the GUI build, not `-H`.

### Testing Requirements
- All suites: `make e2e_test` (needs the `koncepcja` binary and `tools/fb_dump`,
  both built by the target). Slow-runner reproduction: `make e2e_test_slow`
  (`taskpolicy -b` on macOS, `nice -n 19` elsewhere).
- Every IPC test against the `-H` loop: `KONCPC_E2E_HEADLESS=1 make e2e_test`.
- One suite by hand, from the repository root, for example
  `SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy python3 test/integrated/ipc_harness.py`
  or `python3 test/integrated/headless_smoke.py --ui-free`. CI also runs the
  UI-free list from `.github/workflows/linux.yml`.
- `KONCPC_EXE` names another build of the binary (CMake or UI-free).

## Dependencies
### Internal
- The `koncepcja` binary, `tools/fb_dump` (frame ring reader), `rom/`,
  `resources/`, `docs/ipc-protocol.md`, `docs/protocol/`.

### External
- `python3` (standard library only), bash, `diff`; GNU `sed` or `gsed`;
  `timeout` or `gtimeout`.

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
