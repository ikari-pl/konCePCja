# sim

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
Standalone programs built on the chip simulation alone (`src/hw` and `src/subcycle`), with no ImGui and no app globals: a live CPC in an SDL window, a headless frame runner, an FPS benchmark, and two rigs that drive the board for comparison against the CoPyCat hardware project's RTL (register-transfer-level hardware description) benches. They also prove that the board links without the host runtime.

## Key Files
| File | Description |
|------|-------------|
| `koncepcja_sim.cpp` | The simulation as a live CPC: Z80, Gate Array, CRTC, PPI, PSG, memory and video, firmware ROM, SDL window. `./koncepcja_sim [--rom PATH] [--disk PATH.dsk] [--flux PATH.scp] [--scale N]`; headless: `--frames N [--shot out.ppm]`. Built twice: `make sim` (SDL) and `make sim_headless` (`-DSIM_HEADLESS_ONLY`, no SDL, binary `koncepcja_sim_headless`). |
| `bench_fps.cpp` | Deterministic headless cold-boot of a 6128 that measures frames per second. Both the profile-guided-optimization (PGO) training workload and the thing measured. `make bench`; `make bench SOLDERED=1` measures the direct-dispatch scheduler instead of the default pluggable one; `make pgo` runs the instrument, train, merge, optimise flow. Prints a human line to stderr and a machine-readable line to stdout. |
| `cpct_tap_rig.cpp` | Boots a given 16 KB lower ROM with a CPCT bus tap attached, runs N master cycles and writes the trace. `./cpct_tap_rig --rom ROM16K --out TRACE.cpct`. Options are described in `docs/cpct-tap.md`. Exit: 0 ok, 1 I/O failure, 2 bad arguments, 3 unusable trace. |
| `psg_oracle_rig.cpp` | Drives the PSG device through the AY bus with a scripted register program and dumps its generators once per 1 MHz PSG clock, to measure the CoPyCat `cpc_psg.v` against it. `./psg_oracle_rig --script prog.txt --out dump.txt --us N`. Same exit codes. |
| `rig_args.h` | Strict numeric argument parsing shared by the two rigs: a missing or invalid number is a hard error, never a silent zero. |

## For AI Agents
### Working In This Directory
- Every target compiles `sim/*.cpp` together with `$(wildcard src/hw/*.cpp) $(wildcard src/subcycle/*.cpp)` (`SIM_HW_SRCS` in the makefile). That is the invariant: nothing under `src/hw` or `src/subcycle` may include host code (SDL, ImGui, `CPC`, app globals), or these targets stop linking.
- `make board_only` builds `sim`, `sim_headless`, `cpct_tap_rig` and `psg_oracle_rig`, boots 100 frames (`BOARD_SMOKE_FRAMES`) and fails if the framebuffer is blank, then runs a short `bench`. CI runs it in `linux.yml` and `macos.yml`. It exists because `sim/` once stopped compiling unnoticed.
- The rigs write their output files into the current directory. Default ROM paths (`rom/cpc6128.rom`) are relative, so run from the repository root.
- A new argument in a rig goes through `rig_args.h`; do not use `atol` or `strtoul` directly.
- The PSG levels in `psg_oracle_rig` use konCePCja's 5-bit scale: a fixed level `L` reads `2L+1`.

### Testing Requirements
`make board_only` is the gate. `make bench` gives the FPS number. The binaries (`koncepcja_sim`, `koncepcja_sim_headless`, `cpct_tap_rig`, `psg_oracle_rig`, `koncepcja_bench`) are removed by `make clean`.

### Common Patterns
Programs return distinct exit codes for I/O failure, bad arguments and unusable output, so scripts can tell them apart.

## Dependencies
### Internal
`src/hw/`, `src/subcycle/`, `docs/cpct-tap.md`, `rom/`, `makefile` (`sim`, `sim_headless`, `cpct_tap_rig`, `psg_oracle_rig`, `bench`, `pgo`, `board_only`).

### External
SDL3 (only the `sim` target). The CoPyCat project's benches (`copycat/sim/tap`, `copycat/sim/psg`) consume the rig outputs.

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
