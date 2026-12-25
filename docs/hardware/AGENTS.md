# hardware

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
One specification per chip, board or medium format that the emulator models. Two kinds sit side by side: hardware references that describe the real device and say so in their first lines ("not the emulator's implementation"), and `*-device.md` specs that describe how the emulator's `Device` for that chip must behave. A `Device` is one chip modelled as an isolated unit with pin-level inputs and outputs, clocked by the board (see `../hw-spec.md`).

## Key Files
| File | Description |
|------|-------------|
| `z80.md` | Implementation reference for the Z80 as a cycle-stepped Device: machine cycles, flags, MEMPTR/Q, interrupts. Code: `src/hw/z80.*`. |
| `crtc-device.md`, `gate-array-device.md`, `ppi-device.md`, `psg-device.md`, `memory-device.md`, `video-device.md`, `asic-device.md` | Device specs for the core chips. Code: `src/hw/{crtc,gate_array,ppi,psg,memory,video,asic}.*`. |
| `crtc.md`, `gate-array.md`, `floppy-disc-system.md` | Real-hardware references for the CRTC, Gate Array and disc subsystem. |
| `gx4000-measurements.md` | What the hardware runs cited in the code as HW-nn showed. |
| `fdc-device.md` | The uPD765A FDC Device, including the mechanical event ring (`fdc_drain_events`). Code: `src/hw/fdc.*`. |
| `flux-media.md`, `flux-formats-feasibility.md`, `flux-ingestion-contract.md`, `hfe-format.md`, `kryoflux-stream-format.md`, `gw-protocol-notes.md` | Flux-level disc media: SCP container, PLL, MFM decode, HFE and KryoFlux formats, Greaseweazle protocol. Code: `src/hw/flux.*`, `src/hw/a2r.*`. |
| `ipf-format.md`, `ipf-decoder-contract.md`, `ipf-decoder-cleanroom-research.md` | The clean-room IPF decoder: format, the interface it must keep, and research notes. The contract is derived from `src/ipf.cpp` and `src/ipf.h`. |
| `tape-device.md`, `tape-remote-cable.md` | Cassette deck Device (`src/hw/tape.*`) and the host-side cable for a real deck. |
| `m4-board.md`, `m4-device.md` | Real M4 Board reference and the Device spec. `m4-device.md` is headed "DESIGN DRAFT"; the golden master it names is `src/m4board.cpp`. |
| `symbiface-device.md`, `amx-mouse-device.md`, `amdrum-device.md`, `light-gun-device.md`, `multiface-device.md`, `printer-device.md`, `plotter-device.md`, `rs232-device.md`, `smartwatch-device.md`, `picogx.md`, `v9990.md` | Peripheral specs. Code is in `src/hw/` under the matching name (`amx`, `amdrum`, `light_gun`, `mf2`, `printer`, `plotter_hp7470a`, `rs232`, `smartwatch`, `symbiface`). |
| `picogx-xpr/` | Photos of the `.xpr` test carts (`test/cartridge/xpr/`) on a GX4000 + PicoGX: the evidence behind the HARDWARE marks of `picogx.md` §6. |
| `silicon-disc-device.md` | Explains why the Silicon Disc is not a bus Device. Code: `src/silicon_disc.*`. |
| `probe-device.md` | The bus probe used by the debugger for breakpoints and watchpoints. Code: `src/hw/probe.*`. |
| `usb-fdd-bridge-plan.md`, `drive-sound-corpus-plan.md` | Planning documents for hardware and a recording corpus; not specs of shipped behaviour. |

## For AI Agents
### Working In This Directory
- Each `*-device.md` has a source file in `src/hw/`; change them together. Where the two disagree, `../hw-spec.md` says the document is the source of truth, but a file with "DESIGN DRAFT" or "plan" in its title is not yet a contract. Check the status line at the top before treating a file as authoritative.
- Keep the real-hardware references (`crtc.md`, `gate-array.md`, `floppy-disc-system.md`, `m4-board.md`) free of emulator behaviour. Put emulator choices in the matching `*-device.md`.
- Some specs mark where a value came from (for example `picogx.md` marks HARDWARE for measured and MODEL for chosen). Keep those marks when editing.
- Links between files are relative (`fdc-device.md`, `../hw-spec.md`); keep them valid when renaming.

### Testing Requirements
No test reads these files. Behaviour they specify is tested under `test/hw/` (for example `test/hw/crtc_test.cpp`, `test/hw/fdc_test.cpp`, `test/hw/m4_test.cpp`). Run the suite with `./test_runner --gtest_filter='<Suite>*'` after `make -j$(sysctl -n hw.ncpu) ARCH=macos test_runner`; list suites with `--gtest_list_tests`.

### Common Patterns
Device specs are numbered sections written to be reimplemented in any language: register layout, pin behaviour, timing, then edge cases. Follow that order in new files.

## Dependencies
### Internal
`../hw-spec.md`, `src/hw/`, `src/ipf.cpp`, `src/m4board.cpp`, `test/hw/`.

### External
Datasheets and vendor notes cited inline (for example the PicoGX programming notes, Yamaha V9990 documentation, Greaseweazle and KryoFlux format descriptions).

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
