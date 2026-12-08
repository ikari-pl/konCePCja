# kcpc

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
The KCPC binary frontend protocol: the code that lets another process (or another thread-world, such as `--connect` mode) drive and watch a running core. It holds the wire codec, the server, the gate that serialises reads against the frame runner, the event ring, the one seam to the emulator, the shared-memory frame ring (producer and reader), and a C++ client. The wire contract is `docs/protocol/kcpc-binary-v1.md`; the frame ring layout is `docs/protocol/fb-ring-v1.md`. The root `AGENTS.md` sections "KCPC Binary Server" and "Threading & boundary invariants" hold the rules; read them first. This file adds only what the headers here state.

## Key Files
| File | Description |
|------|-------------|
| `kcpc_proto.h` | Pure half of the protocol: magic `KCPC`, opcodes, status codes, capability bits, the 16-byte frame header, and a bounds-checked field `Reader`/`Writer`. All wire values are little-endian and read or written field by field; a buffer is never cast to a struct. |
| `kcpc_server.h`, `kcpc_server.cpp` | Listener plus a reader/writer thread per client and the fan-out thread. Knows nothing about the emulator: it reaches the machine through the callbacks of `ServerConfig`, so the same class runs in the GUI build, `-H`, the UI-free build and `test_runner`. At most one client is the controller. |
| `kcpc_gate.h`, `kcpc_gate.cpp` | `Gate`: how a socket thread reads the machine. A queued read is served at a frame boundary by the frame runner, or by the reader thread while the machine is stopped, or (fallback after `fallback_ms`) under a pause lease. Each job is `queued -> claimed -> done`, so it runs exactly once. |
| `kcpc_events.h` | `Event`, `encode_event()`/`decode_event()` and the lock-free MPSC `EventRing`. Posting never waits for a client; a full ring loses the event and counts it (`EVT_OVERRUN`). |
| `kcpc_host.h`, `kcpc_host.cpp` | The single seam between socket threads and the emulator: the global server instance and the code that reads and changes machine state for it. |
| `fb_ring.h`, `fb_ring.cpp` | The frame ring layout (`FbRingHeader`, 4 slots, seqlock per slot) and the producer and reader primitives. |
| `fb_publish.h`, `fb_publish.cpp` | The core's side: creates `kcpc-fb-<pid>` and publishes the canonical RGB24 frame (`subcycle::kFbWidth` x `kFbHeight`) at every frame completion. |
| `fb_ring_reader.h`, `fb_ring_reader.cpp` | `FbRingReader`: opens a ring read-only through `shm_region` and copies the latest whole frame. Not thread-safe; one thread reads. |
| `kcpc_client.h`, `kcpc_client.cpp` | `kcpc::Client`: HELLO, a reader thread matching responses to requests by `id`, blocking and async requests, CONTROL, keepalive PING. |

## For AI Agents
### Working In This Directory
- **The protocol is in development (major version 0):** client and server must come from the same checkout. Any change to opcodes, payloads or events needs `docs/protocol/kcpc-binary-v1.md` updated together with `kcpc_proto.h`.
- **One codec.** A new opcode gets its encoder and decoder in `kcpc_proto.h` or `kcpc_events.h` and a typed request in `kcpc_client.h`. Do not write a second encoder in the client or the server.
- **Emulator-free files stay emulator-free.** `kcpc_server`, `kcpc_gate`, `kcpc_events`, `kcpc_client` and the proto header must not include emulator headers or SDL; anything that touches CPC state goes in `kcpc_host.cpp`. That is what lets `test_runner` drive them with a fake machine (`test/kcpc_fake_machine.h`).
- **Posting events and gate callbacks must not block.** Events are posted from the frame runner, from under the pause mutex, and from client reader threads; each post is one push into a fixed ring. Never allocate, do file I/O or take a lease there.
- **Client callbacks run on the reader thread.** Never wait for a reply inside one. From a callback `close()` is allowed; `connect()` is refused with `kClosed` and destroying the client is not allowed.
- **A request's timeout bounds its send as well as its wait.** A frame the socket took only part of ends the connection.
- **Frame ring.** One producer, any number of readers that never talk back. Publish order is fixed in `fb_ring.h` (odd `slot_seq` while writing, even `2n` when whole, then `latest_slot`, then `latest_seq`); a reader must re-check `slot_seq` after copying and discard a torn copy. Start publishing before the frame runner runs and stop it after the runner has ended (`doCleanUp()`), because the runner publishes without a lock. `FbRingReader` trusts no header it did not validate in `open()`.
- **Never assume the port.** The server takes the first free port from 6545; read `ports.binary` from the startup manifest.

### Testing Requirements
- Unit tests in `test/`: `kcpc_proto_test.cpp`, `kcpc_server_test.cpp`, `kcpc_gate_test.cpp`, `kcpc_events_test.cpp`, `kcpc_client_test.cpp`, `kcpc_input_test.cpp`, `fb_ring_test.cpp` (shared wire helpers in `kcpc_test_wire.h`). Build `make -j$(sysctl -n hw.ncpu) ARCH=macos test_runner`, then `./test_runner --gtest_filter='Kcpc*:FbRing*'`.
- End-to-end against a real core: `test/integrated/kcpc/` (`test.sh`, `test_kcpc.py`, `test_fb_ring.py`, and the `--connect` tests). Launch scripted GUI runs with `KONCPC_NO_DIALOGS=1`.
- Run `make clang-tidy-changed BASE=origin/master` before pushing.

### Common Patterns
- Request handlers return a `Status` (`kOk`, `kBusy`, `kShuttingDown`, `kBadPayload`, `kOutOfRange`, `kNotPresent`, `kInternal`, ...) and fill out-parameters; they do not throw across the seam.
- A mutation runs under a pause lease and restores the prior run state; a read goes through the gate. Which of the two a new opcode needs is decided in the contract's section 8.

## Dependencies
### Internal
- `src/net_socket.*` (socket shim), `src/shm_region.*` (shared memory), `src/subcycle/` (frame size constants), and, from `kcpc_host.cpp` only, the emulator globals and pause machinery (`emu_frame.h`, `z80_view.h`, `host_state.h`).
### External
- C++ standard library (`std::thread`, atomics). No SDL in this directory.

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
