# hw

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
The hardware itself: one **Device** per chip or expansion board, modelled at the pin level. A Device sees the machine only through a set of bus structs (`buses.h`) that the board passes through every device on each 16 MHz master cycle. Nothing here knows about SDL, ImGui, threads or the host file system; the host side lives in `src/subcycle/` (which builds and clocks the Devices) and `src/subcycle_bridge.cpp`. The written spec is `docs/hw-spec.md`; each chip also has a spec in `docs/hardware/`, named in the first lines of its header.

## Key Files
| File | Description |
|------|-------------|
| `device.h` | The one interface every chip implements: a `Device` is `self` (caller-owned state), `name`, and function pointers `tick`, `reset`, `state_size`, `save`, `load`. The Z80 is an ordinary Device. |
| `buses.h` | The pin-level bus structs (`CpuBus`, `VidBus`, `RamBus`, `DmaBus`, `AyBus`, `TapeBus`, `SerialBus`, `PenBus`, `Clocks`) bundled as `Bus`, plus `ay_dma` (the Plus DMA's AY-bus claim). Lines are active-high; the resting data value is `0xFF` (floating). |
| `board.h`, `board.cpp` | `Board`: the device list plus the committed `Bus`. `board_tick()` advances one master cycle; `BOARD_MAX_DEVICES` is 24. |
| `z80.*`, `crtc.*`, `gate_array.*`, `ppi.*`, `psg.*`, `memory.*`, `fdc.*`, `tape.*`, `asic.*` | The core chips: CPU, CRTC 6845, Gate Array, PPI 8255, AY-3-8912, memory map and banking, uPD765A, cassette deck, 6128+ ASIC. |
| `video.*` | Pixel path (pure functions: MA/RA to address, per-mode decode, palette, line renderer); also exposed as a Device. |
| `mf2.*`, `m4.*`, `symbiface.*`, `amx.*`, `amdrum.*`, `smartwatch.*`, `rs232.*`, `printer.*`, `light_gun.*`, `plotter_hp7470a.*` (`plotter_page.h` is its geometry, shared with `src/plotter.cpp`) | Expansion boards and peripherals, each a Device with its own spec in `docs/hardware/`. |
| `probe.*`, `cpct_tap.*` | Bench equipment: the ICE-style breakpoint/watchpoint probe and the CPCT bus trace tap. They watch the committed bus and drive nothing. |
| `flux.*`, `a2r.*` | Pure functions, no Device: SCP flux to DSK conversion, and A2R to SCP transcoding. |
| `state_load.h` | Helpers every `load()` uses to put copied bytes back in range (see below). |

## For AI Agents
### Working In This Directory
- **Two-phase tick** (`device.h`). In `tick(self, in, out)` read only `in` (the bus committed on the previous master cycle). `out` arrives in the resting state, so write only the lines this device drives. Owned or tri-state lines are assigned; wired-OR lines (`cpu.irq`, `cpu.wait`, `cpu.romdis`, `cpu.ramdis`) are OR-ed in (`out->cpu.irq |= mine`). Never read `out`, except to OR a wired-OR line. This is why device order does not matter, and it means a signal needs one master cycle per hop.
- **No heap.** State is caller-owned: each chip exposes `xxx_state_size()` and `xxx_init(storage)` returning the Device, and the storage must outlive the `Board`. Media (DSK, CDT, ROM images, expansion RAM, IDE images) is attached with `xxx_attach_*` calls, is caller-owned, never serialized, and survives reset and load.
- **State blobs.** `save`/`load` serialize logical state only, never raw pointers, and a blob starts with a 1-byte format version. A blob can come from a snapshot file (the `.SNA` KCDV chunk), and the chunk's device table proves only names and sizes, not values. So every `load()` treats the bytes as hostile: after the copy, put indices, lengths, loop bounds, shift counts and enums back in range, and normalise every `bool` with `hw_load::norm_bool` (`state_load.h`). A stray byte in a `bool` is undefined behaviour once read.
- **The `*_peek()` rule.** Each chip has a `xxx_peek(const Device*, XxxRegs*)` that returns a plain struct of its internal state (`crtc_peek`, `ga_peek`, `z80_peek`, `psg_peek`, ...). That is the only way host code reads chip state. Do not read the host-side view structs (`CRTC`, `GateArray`, `PSG`, `asic`, `pbRegisterPage`), which the frame runner rewrites every frame. From a socket or UI thread, call `*_peek()` through the gate or a pause lease (root `AGENTS.md`, "Threading & boundary invariants"). Memory has range variants (`mem_peek_cpu`, `mem_peek_ram`, `mem_peek_*_range`): the CPU view shows ROM overlays, the RAM view ignores them.
- **Poke versus debugger edits.** `z80_poke()` resets the engine to an instruction boundary and discards the instruction in flight. Debugger edits must use `z80_poke_regfile()`; `z80_at_instruction_boundary()` and `z80_abandon_instruction()` cover the rest (`z80.h`).
- **Phase constants** live in one table in `docs/hw-spec.md`; a chip must not hard-code a phase number that is not in it. `ga_clock_out()` in `gate_array.h` is the single definition of the GA's clock and video-fetch outputs, shared by the per-cycle path and the wake scheduler.
- **Add a device** by writing `xxx.h/.cpp` and its `docs/hardware/xxx-device.md`, then wiring it in `src/subcycle/machine.cpp`. The tier dispatch (Soldered, Wake, Fast) in `machine.cpp` can need updating too; see `../subcycle/AGENTS.md`. `make sim` compiles every `src/hw/*.cpp` and `src/subcycle/*.cpp` (`SIM_HW_SRCS` in the `Makefile`), so a new file is picked up by wildcard.

### Testing Requirements
- `test/hw/` holds one `*_test.cpp` per chip, plus `state_roundtrip_test.cpp` (save/load), `differential_harness_test.cpp` (tier equivalence) and the Z80 oracles (`z80_fuse_test.cpp`, `z80_singlestep_test.cpp`). The Makefile compiles every `.cpp` under `test/` into `test_runner`.
- Run one suite: `make -j$(sysctl -n hw.ncpu) ARCH=macos test_runner`, then `./test_runner --gtest_filter='Foo*'`.
- After touching container indexing, run `make -j$(nproc) HARDEN=1 unit_test` (root `AGENTS.md`).
- Run `make clang-tidy-changed BASE=origin/master` before pushing a changed `.cpp`.

### Common Patterns
- C-ABI headers (`extern "C"`, plain structs, fixed-width integers), so a Rust or Ada device could map the structs one to one. Implementation files are C++.
- Pure helpers (`video.*`, `flux.*`, `a2r.*`) take caller-owned buffers and keep scratch fixed-size and function-local.
- Host-coupled devices (`smartwatch`, `symbiface`, `m4`) read wall-clock time or the host file system, so they are not deterministic (see `../subcycle/AGENTS.md`).

## Dependencies
### Internal
- `docs/hw-spec.md` and `docs/hardware/*.md` (the specs). Consumed by `src/subcycle/` and `src/subcycle_bridge.cpp`.
### External
- C and C++ standard library only.

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
