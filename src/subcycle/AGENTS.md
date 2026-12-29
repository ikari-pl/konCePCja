# subcycle

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
The board: the layer that builds the `src/hw` Devices into a complete CPC and clocks them. `Machine` owns the Device storage, wires the Devices onto a `Board`, and exposes what a host loop needs: run one video frame, set keyboard rows, attach media, pull audio, read the framebuffer. "Sub-cycle" means the machine is stepped per 16 MHz master cycle (a CPU T-state is 4 of them), not per instruction. The same class is driven by the emulator (through `src/subcycle_bridge.cpp`) and by the standalone sim (`sim/koncepcja_sim.cpp`). `record_replay.*` records host input tagged with the master cycle and replays it exactly.

## Key Files
| File | Description |
|------|-------------|
| `machine.h` | `subcycle::Machine`, the embeddable CPC. Constants for the framebuffer (768x272 RGB24), master cycles per frame, PSG and audio rates. Declares `RunTier`, the hooks and the peek surface. |
| `machine.cpp` | `build()` wires the chips (one `add(...)` line per chip), the four tier loops, composition and plug handling, frame and audio production. |
| `psg_scope.h` | Optional 1 MHz PSG trace, channel triggers and frame-level history. |
| `psg_output.h` | The PSG's output stage: the AY's measured volume curve (`kPsgDac`) and `PsgOutput`, which resamples the 1 MHz channel levels to 44 100 Hz with band-limited steps and blocks DC. Tested against ayumi in `test/hw/psg_output_test.cpp`. |
| `record_replay.h`, `record_replay.cpp` | `Recorder`, `Player` and `apply_deterministic_device_set()`. Trace format: magic `KRPL`, a 12-byte header, then 15-byte little-endian records. |

## For AI Agents
### Working In This Directory
- **This layer is host C++; `src/hw` stays pure.** Media buffers (ROMs, DSK, SCP, CDT) and the RGB24 framebuffer are caller-owned and must outlive their attachment. Audio is interleaved stereo s16 at 44 100 Hz, produced per frame.
- **Run tiers** (`Machine::RunTier`). All four run the same Devices over the same state and master clock and must be observation-identical at frame boundaries; they differ only in dispatch. `Faithful` is the per-cycle `board_tick` loop and runs any composition. `Soldered` is direct dispatch of the canonical device set. `Wake` is what a new `Machine` starts in: per-cycle with clock-wake scheduling, where a sleeping chip's bus lines are held. `Fast` runs at instruction granularity with batch catch-up; the app's Auto policy picks it unless a breakpoint is set. `set_run_tier()` takes effect at the next frame boundary, never mid-frame. `effective_run_tier()` is what actually runs: a tier degrades (Soldered, Wake, Fast fall back toward Faithful) when the composition is not the one it supports, so a peripheral plugged after `build()` can change it. For Wake and Fast that is only the M4: AmDrum, Multiface II, AMX mouse, SmartWatch and Symbiface are ticked on the cycles (Wake) or accesses (Fast) they decode, and Fast leaves the frame to Wake while the Multiface is paged in. `recompose_active()` recomputes which devices are dispatched.
- **A change to a chip's behaviour must hold in every tier.** `test/hw/differential_harness_test.cpp`, `test/hw/fast_tier_machine_test.cpp` and `test/hw/tier_peripheral_matrix_test.cpp` compare them; a wake or fast scheduler that skips a chip must synthesize the same bus outputs (`ga_clock_out()` is shared for this reason).
- **Hooks are fn-pointer seams, null by default** so a hot path pays one branch: `set_cycle_hook` (fires at the top of every master-cycle iteration, before the tick), `set_instr_hook` (per instruction, both Fast and per-cycle paths; only installed while a trace runs), `set_m4_service` (answers the M4's command at the cycle the mailbox raises "waiting", for hardware-honest latency). Keep them allocation-free.
- **The overlay is events-only.** `AudioOverlay` receives FDC motor and seek events; drive sounds are rendered on a separate host stream and are never summed into the emulated AY output.
- **Determinism** (`record_replay.h`). Replay applies each event at its absolute master cycle through the cycle hook. A reproducible corpus must feed all input from the trace and unplug the host-coupled devices `kHostCoupledDevices` (`smartwatch`, `symbiface`, `m4`: wall clock and host file system). Call `apply_deterministic_device_set()`. A change to the trace format needs `kFormatVersion` bumped.
- **Reads from other threads** go through the gate, never directly (root `AGENTS.md`, "Threading & boundary invariants"). Debug reads use the `peek_*` family and Device handles on `Machine`.

### Testing Requirements
- Tests: `test/hw/machine_test.cpp`, `record_replay_test.cpp`, `fast_tier_machine_test.cpp`, `differential_harness_test.cpp` (uses `test/hw/diff_harness.h`), `tier_peripheral_matrix_test.cpp`, `instr_trace_hook_test.cpp`, `serial_pair_machine_test.cpp`. Run with `./test_runner --gtest_filter='RecordReplay*'` after `make -j$(sysctl -n hw.ncpu) ARCH=macos test_runner` (take the suite name from the `TEST(...)` lines of the file).
- Run `make e2e_test` when changing frame production or the tiers.

### Common Patterns
- Device order on the board documents the wiring only; it never changes results (`docs/hw-spec.md` section 7).
- The standalone sim builds from `src/hw/*.cpp` and `src/subcycle/*.cpp` (`make sim`), so this directory must not include host UI or SDL headers.

## Dependencies
### Internal
- `src/hw/` (every Device). Used by `src/subcycle_bridge.cpp`, `sim/`, and the tests above. Tier plan: `docs/plans/2026-07-09-001-feat-runtier-fast-plan.md`.
### External
- C++ standard library only.

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
