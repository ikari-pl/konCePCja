# kcpc

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
The end-to-end suite for the KCPC binary protocol (the frontend server on
port 6545; spec in `docs/protocol/kcpc-binary-v1.md` and
`docs/protocol/fb-ring-v1.md`) and for `koncepcja --connect`, the GUI acting as
a frontend of a separate core. Each script starts its own emulator, finds its
ports in the startup manifest and checks the result from outside. `kcpc/test.sh`
is the wiring `../run_tests.sh` picks up.

## Key Files
| File | Description |
|------|-------------|
| `kcpc_client.py` | The reference client (Python standard library only). The protocol is at major version 0; client and server must come from the same checkout. |
| `test.sh` | Runs the suite in this order: `test_exit_criterion.py`, `test_kcpc.py`, `test_kcpc.py --gui`, `test_fb_ring.py`, `test_fb_ring.py --gui`, `test_connect_video.py`, `test_connect_devtools.py`, `test_connect_input.py`. |
| `test_exit_criterion.py` | The phase 3 exit criterion as one test: a controller and an observer both get `EVT_STOPPED` on a breakpoint, and a 65536-byte read in one frame equals the text IPC's `mem read`. |
| `test_kcpc.py` | The main protocol suite (opcodes, memory, registers, media, snapshots, configuration). Options: `--ui-free`, `--gui`, `-k <substring>`. It also inserts `test_tapes/valid-minimal.cdt` by a relative path. |
| `test_fb_ring.py` | The shared-memory frame ring read by another process: the reference client and `tools/fb_dump` must give the same CRC32 as the core's frame hash. Option `--repeat N`. |
| `test_connect_video.py`, `test_connect_input.py`, `test_connect_devtools.py` | The GUI started with `--connect`: shows the core's frames and mirrors run state; typed keys reach the core's keyboard matrix; DevTools windows read and change the core. |

## For AI Agents
### Working In This Directory
- Three ways to run the same binary, and they differ on purpose: default is
  `-H` (main thread runs the frames), `--gui` is the GUI build under SDL's dummy
  drivers (a Z80 thread plus a render thread, so the pause lease runs against
  the threaded loop), `--ui-free` is a `KONCPC_MODERN_UI=0` build that is
  headless by construction. A new protocol test must pass in all three.
- Every wait is a blocking read with a watchdog that kills a hung core; no
  sleep-and-retry loops. Keep that: a poll hides a deadlock.
- Connect only to the ports in your own instance's manifest (`ports.binary`);
  never scan 6543 to 6554.
- A new opcode needs its codec in `src/kcpc/kcpc_proto.h` and a typed request
  in the C++ client (`src/kcpc/kcpc_client.{h,cpp}`), and the same in
  `kcpc_client.py`; the document in `docs/protocol/` changes with them.
- `test_fb_ring.py` finds `fb_dump` through `$KONCPC_FB_DUMP`, else next to the
  binary (`make e2e_test` builds `tools/fb_dump`).
- The scripts run from the repository root (`test.sh` does `cd` there) and
  default to `./koncepcja`; `$KONCPC_EXE` points at another build.

### Testing Requirements
- `make e2e_test` runs this directory with the rest. Alone, from the root:
  `sh test/integrated/kcpc/test.sh`, or one script, for example
  `python3 test/integrated/kcpc/test_kcpc.py --gui -k <substring>`.
- CI also runs `test_exit_criterion.py --ui-free`, `test_kcpc.py --ui-free` and
  `test_fb_ring.py --ui-free` against the UI-free build (`.github/workflows/linux.yml`).
- Missing `python3` fails the suite unless `KONCPC_ALLOW_SKIP_IPC=1`.

### Common Patterns
- A script opens with a docstring that lists numbered checks and cites the
  `beads-` id; the numbered list is the test plan.
- `with KcpcClient(port) as c:` then `c.hello(...)`, `c.acquire_control()`
  before any change; observers do not need control.

## Dependencies
### Internal
- `src/kcpc/`, `src/remote_session.{h,cpp}`, `src/connect_mode.{h,cpp}`,
  `tools/fb_dump`, `docs/protocol/`, `../ipc_harness.py` helpers where used.

### External
- `python3` standard library only.

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
