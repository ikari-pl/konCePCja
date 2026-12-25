# hw

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
Tests of the hardware model: one test file per chip (Device) of `src/hw/`, and
machine-level tests of the board in `src/subcycle/` that boot real firmware.
The board is the sub-cycle simulator: it runs every chip together, clock tick
by clock tick. These files are compiled into `test_runner` with the rest of
`test/` (they have no `main()`). The directory also holds the reference
corpora the CPU tests compare against, and assembly test cartridges that were
run on real hardware.

## Key Files
| File | Description |
|------|-------------|
| `z80_fuse_test.cpp` | Runs the FUSE corpus (`fuse/tests.in`, `fuse/tests.expected`) against our Z80: 1356 single-instruction cases pinning registers, memory and T-states. |
| `z80_singlestep_test.cpp` | Runs the SingleStepTests JSON corpus in `sst/`; covers the Q latch and block I/O flags that FUSE cannot reach. |
| `z80_test.cpp`, `z80_timing_test.cpp`, `z80_ccop_sweep_test.cpp`, `z80_blockio_flags_test.cpp`, `z80_batch_int_test.cpp`, `z80_batch_mem_test.cpp` | Z80 behaviour, CPC-stretched instruction timing (a table sweep of nearly every opcode), and equivalence of the batch engine with the per-cycle board. |
| `crtc_test.cpp`, `crtc_quirks_test.cpp`, `crtc_rules_test.cpp`, `crtc_types_test.cpp`, `gate_array_test.cpp`, `video_test.cpp`, `memory_test.cpp`, `ppi_test.cpp`, `psg_test.cpp`, `ppi_psg_test.cpp` | The core chips. |
| `psg_output_test.cpp` | The PSG device and its output stage (`src/subcycle/psg_output.h`) against ayumi (`vendor/ayumi/ayumi.c`, compiled into this file only, inside a namespace): loudness per volume, tone, noise and envelope, a replayed sample's waveform. |
| `frame_dump.h` | `dump_frame()`: writes a test's frame as a `.ppm` into the directory `KONCPC_TEST_FRAME_DIR` names, nothing when it is not set. |
| `asic_test.cpp`, `asic_dma_test.cpp`, `plus_cart_boot_test.cpp`, `plus_rmr2_mode_test.cpp`, `plus_raster_int_test.cpp` | The 6128+ ASIC (the Plus's custom chip), its DMA, and booting the Plus system cartridge. |
| `crtc_scroll_test.cpp` | Plus vertical scroll, including row timing, splits, snapshots and ASIC disable. |
| `fdc_test.cpp`, `fdc_flux_write_test.cpp`, `flux_test.cpp`, `a2r_test.cpp`, `flux_synth.h` | Disc controller and flux media. `flux_synth.h` builds MFM tracks and SCP containers for tests. |
| `tape_test.cpp`, `tape_motor_test.cpp`, `tape_acid_test.cpp`, `tape_fastload_probe_test.cpp` | Cassette deck. `tape_motor_test.cpp` covers the motor relay and live line-in on a whole machine, on every tier. The acid test loads a firmware-format CDT through the real firmware. The probe file is a scratch investigation that prints PCs, not an assertion test. |
| `m4_test.cpp`, `m4_service_latency_test.cpp`, `symbiface_test.cpp`, `amx_test.cpp`, `dac_test.cpp`, `smartwatch_test.cpp`, `mf2_test.cpp`, `rs232_test.cpp`, `plotter_hp7470a_test.cpp`, `light_gun_test.cpp`, `silicon_disc_test.cpp`, `serial_pair_machine_test.cpp` | Expansion devices. |
| `board_smoke_test.cpp`, `machine_test.cpp`, `boot_test.cpp`, `probe_test.cpp`, `instr_trace_hook_test.cpp` | The board and the `Machine` object: boot, key and video/audio API, the bus probe (breakpoints and watches), the instruction trace hook. |
| `state_roundtrip_test.cpp`, `snapshot_chunks_test.cpp`, `record_replay_test.cpp`, `differential_harness_test.cpp`, `diff_harness.h` | Saved-state and determinism guards. `diff_harness.h` hashes the framebuffer and all device state so two machines can be compared. |
| `asic_dma_v3.kcdv.z` | Zlib-compressed bus handover from 6280d2fa. `SnapshotChunks.KcdvV3MigratesTheOldBus` loads each of 15 consecutive v3 board states, from before BUSRQ through BUSAK release. |
| `fast_tier_machine_test.cpp`, `fast_tier_edge_test.cpp`, `fast_tier_disc_test.cpp`, `tier_twins.h`, `hsync_width_test.cpp`, `fast_video_chain_test.cpp`, `fast_video_render_test.cpp`, `tier_peripheral_matrix_test.cpp`, `tier_expansion_test.cpp`, `irq_banking_invariants_test.cpp` | The run tiers (Faithful, Wake, Fast, Soldered): lockstep with the per-cycle board, and invariants across tiers. |

## Subdirectories
| Directory | Purpose |
|-----------|---------|
| `fuse/` | FUSE Z80 corpus: `tests.in`, `tests.expected`. Locally patched (see below). |
| `sst/` | Trimmed SingleStepTests JSON files (see `sst/AGENTS.md`). |
| `carts/` | One directory per test cartridge: `<name>.asm`, `<name>.cpr`, `README.md`; `picogx_timing/` also has `picogx_timing2.sav`. |

## For AI Agents
### Working In This Directory
- A new device or chip gets a `*_test.cpp` here. A new Device must also be added
  to `state_roundtrip_test.cpp` (its comment: give it a `make()` and a
  deterministic `mutate()`, register a `TEST`), which checks that `save()` /
  `load()` round-trip and that two instances end byte-identical.
- `fuse/tests.expected` is not the upstream file: five mid-loop block-I/O
  expectations (`edb2_1`, `edb3_1`, `edb9_2`, `edba_1`, `edbb_1`) carry the
  post-2018 values, noted in `z80_fuse_test.cpp`. Do not replace the file with
  a fresh download.
- `fuse/` and `sst/` are located by relative path
  (`test/hw/fuse/tests.in`, `test/hw/sst/*.json`, also `../test/...`); the
  tests skip when they are not found.
- The `carts/` files are hardware probes. They were built for real-console
  comparison (their READMEs cite photos and issue #170). The Fast and Wake
  tiers play `dma_step_photo.cpr` in `plus_cart_boot_test.cpp` to check DMA
  timing against the visible picture. Assemble the probes with
  `sjasmplus --raw=<name>.bin <name>.asm` (command from each README).
  The `.cpr` holds the `.bin` padded to 16 KB, in one block or repeated in
  all 32 cartridge blocks.

### Testing Requirements
- From the repository root, after building `test_runner` (see
  `../AGENTS.md`): `./test_runner --gtest_filter='<Suite>*'`, for example `Z80Fuse*` and
  `Z80SingleStep*`. Suite names are in each file and are not always the file
  name.
- Boot tests need `rom/cpc6128.rom` (or `rom/system.cpr` for the Plus) and
  skip with a message when run from another directory.
- Tests of the Fast tier and the machine tests compare against the per-cycle
  board, so a timing change in a Device usually breaks several files here at
  once; run the whole `hw` set, not one file.
- MSVC CI runs `test/hw` too (comment in `.github/workflows/msvc.yml`), so
  avoid POSIX-only code.
- `PlusCartBoot.RasterPhaseCartFastTierMatchesWake` checks the position of
  raster interrupt colour changes with `raster_phase.cpr`.

### Common Patterns
- A file opens with a block comment naming the issue (`beads-xxxx`), the
  design note in `docs/hardware/` and what the oracle is.
- Build a `Machine` from `subcycle/machine.h`, load a ROM read from
  `rom/`, step frames, then read state through the Device `*_peek()` calls.
- Where no ROM file is wanted, a synthetic ROM or cartridge is built in the
  test (`snapshot_chunks_test.cpp` uses a `JR $` cartridge).

## Dependencies
### Internal
- `src/hw/`, `src/subcycle/`, and for some tests `src/slotshandler.cpp`.
- Design notes in `docs/hardware/` that the file comments cite.

### External
- GoogleTest. `scripts/fetch-z80-sst.sh` fetches the full SingleStepTests set.

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
