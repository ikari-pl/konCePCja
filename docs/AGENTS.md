# docs

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
Developer-facing documentation: the wire-protocol references, the hardware specification the emulator core is built from, design notes and decision records. It is written for people who work on or script the emulator, not for end users (the end-user manual is in `../manual/`). Several documents here are contracts that code and tests are checked against, so a code change often needs a matching edit here.

## Key Files
| File | Description |
|------|-------------|
| `ipc-protocol.md` | Full reference for the text IPC server on port 6543 (and the `--connect` frontend commands). The only complete IPC reference; shipped inside every release archive. Describes `src/koncepcja_ipc_server.cpp` and the commands it dispatches. |
| `hw-spec.md` | Language-neutral specification of the pin-level `Device` model and the `board_tick` scheduler. States that it is the source of truth and `src/hw/` is one implementation of it. |
| `cpct-tap.md` | The CPCT v0 bus-trace format and recording rule. Describes `src/hw/cpct_tap.{h,cpp}`; tests in `test/cpct_tap_test.cpp`. |
| `board-performance.md` | Design note on the cost of the device scheduler (companion to `hw-spec.md` section 7 and `src/hw/board.{h,cpp}`). |
| `core-refactor-roadmap.md` | Summary of the MemoryBus / IoBus / CpcMachine refactor phases. |
| `peripheral-audit.md` | Review of each emulated peripheral against datasheets and reference implementations, with the bugs found. |
| `replacement-ledger.md` | The doctrine and ledger for replacing inherited Caprice32 files; update it when a replacement lands. |

## Subdirectories
| Directory | Purpose |
|-----------|---------|
| `hardware/` | One spec per chip or board: real-hardware references and `Device` specs (see `hardware/AGENTS.md`) |
| `plans/` | Dated plan documents kept as decision records (see `plans/AGENTS.md`) |
| `protocol/` | Binary wire contracts: KCPC server and frame ring (see `protocol/AGENTS.md`) |
| `state-representations/` | Design proposals for new debugger views (see `state-representations/AGENTS.md`) |
| `perf/` | `2026-07-07-dual-path-pgo-fps.md`, a dated FPS measurement (no `AGENTS.md`) |

## For AI Agents
### Working In This Directory
- Which source a document describes, and so must change with it:
  - `ipc-protocol.md` <-> `src/koncepcja_ipc_server.cpp`. Add or change an IPC command, reply or error code and edit this file in the same change. `CLAUDE.md` at the repository root says the same: ask the server with `help`, do not trust the short table there.
  - `hw-spec.md`, `board-performance.md`, `cpct-tap.md` <-> `src/hw/` (notably `board.{h,cpp}`, `device.h`, `buses.h`, `cpct_tap.*`).
  - `peripheral-audit.md` <-> the peripheral sources under `src/hw/` and `src/m4board*.cpp`.
- `ipc-protocol.md` is copied into release archives by the `Makefile` (`cp docs/ipc-protocol.md $(ARCHIVE_DIR)/docs/`, and the same for source packages and the Windows build). Do not rename or move it. `test/licence_files_test.cpp` fails if the README stops linking it or those copy lines go away.
- Pin the host, the date and the commit in any measurement you add. Existing notes record the machine they were measured on.
- Terms the files use without defining: a `Device` is one chip modelled as an isolated unit on a shared bus; a "bead" (`beads-xxxx`) is an issue in the `bd` tracker.

### Testing Requirements
No test compiles these files. Two tests read them: `test/licence_files_test.cpp` (the copy lines above) and `test/recording_replies_test.cpp`, whose comment says its `record ...` replies are the ones `ipc-protocol.md` documents. Run with `./test_runner --gtest_filter='LicenceFiles*:RecordingReplies*'` after `make -j$(sysctl -n hw.ncpu) ARCH=macos test_runner`.

### Common Patterns
- Documents refer to work items as `beads-<id>`; keep the id when you edit a section that has one.
- Specs say "language-neutral": use plain records and functions, no C++ features, so the spec could be re-implemented in another language.

## Dependencies
### Internal
`src/`, `src/hw/`, `src/kcpc/`, `src/koncepcja_ipc_server.cpp`, `test/`, root `Makefile` (release packaging).

### External
Datasheets and community references are cited inside individual documents (for example CPCWiki, Dallas DS1216, ATA).

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
