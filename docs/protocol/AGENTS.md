# protocol

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
The wire contracts for out-of-process frontends: the KCPC binary protocol (a TCP server, default port 6545) and the shared-memory frame ring that carries video. They are written so a client in any language can be built from the document alone. The text IPC on port 6543 is documented separately in `../ipc-protocol.md`.

## Key Files
| File | Description |
|------|-------------|
| `kcpc-binary-v1.md` | The KCPC binary protocol, version 1: framing, opcodes, events, capability bits, versioning, implementation slices and the exit criterion of phase 3. About 2400 lines. |
| `fb-ring-v1.md` | The frame ring: the layout of the shared-memory region a core publishes its canonical frame to, and how readers must treat it. |

## For AI Agents
### Working In This Directory
- These documents describe `src/kcpc/`: opcodes and codec in `kcpc_proto.h`, server in `kcpc_server.*`, the host seam in `kcpc_host.*`, events in `kcpc_events.h`, the ring in `fb_ring.h`, `fb_publish.*` and `fb_ring_reader.*`, and the OS shim `src/shm_region.*`. A new opcode, event or capability bit is added to the code and to `kcpc-binary-v1.md` in the same change. The root `CLAUDE.md` rule applies: one codec in `kcpc_proto.h`, a typed request in the client, never a second encoder.
- The server announces protocol version 0 and the document says layouts may still change until phase 5 (the remote GUI) has shipped, and that client and server must come from the same checkout until then. Do not claim compatibility across versions.
- `fb-ring-v1.md` says a ring reader trusts no header. If you change the header layout, change the reader's validation and the document together.
- Clients find the ports from the startup manifest (`ports.binary`), not by scanning. Keep any example you add consistent with that.
- Sections are cross-linked by anchor (`#16-implementation-slices`, `#exit-criterion-of-phase-3`); renumbering a section breaks those links.

### Testing Requirements
The documents are checked by the tests of the code they describe: `test/kcpc_proto_test.cpp`, `test/kcpc_server_test.cpp`, `test/kcpc_gate_test.cpp`, `test/kcpc_client_test.cpp`, and the end-to-end tests under `test/integrated/kcpc/` (for example `test_connect_video.py`, `test_connect_input.py`). Unit tests: `make -j$(sysctl -n hw.ncpu) ARCH=macos test_runner`, then `./test_runner --gtest_filter='<Suite>*'`.

### Common Patterns
Numbered sections, tables of field layouts with byte offsets, and bead ids (`beads-0ir.2`, `beads-cv2`) naming the work each part came from.

## Dependencies
### Internal
`src/kcpc/`, `src/shm_region.{h,cpp}`, `../ipc-protocol.md`, `test/integrated/kcpc/`.

### External
None.

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
