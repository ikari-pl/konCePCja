# state-representations

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
Design proposals for showing the simulated machine's state in ways the hardware itself suggests (waveforms, dataflow, nested state machines, memory laid out in space and time), instead of the usual register table, hex dump and disassembly. They are proposals, not implementations: `README.md` and `state-machine-atlas.md` both say "no code" and "design / vision". Each is grounded in the real sources `src/hw/buses.h` (the shared bus), `src/hw/board.h` (the scheduler) and `src/hw/device.h` (the Device contract).

## Key Files
| File | Description |
|------|-------------|
| `README.md` | Introduction and index of the proposals. |
| `logic-analyzer-view.md` | Pin and bus state drawn as waveforms. |
| `motherboard-dataflow.md` | The machine drawn as dataflow between chips. |
| `state-machine-atlas.md` | The Devices drawn as nested finite state machines (Z80 machine cycles, CRTC counters, ASIC knock recognizer, tape phases, FDC phases). |
| `spatial-beam-memory.md` | Memory shown by position and by the video beam over time. |

## For AI Agents
### Working In This Directory
- Treat every claim as a proposal. Do not describe a view here as existing in DevTools unless you have found it in `src/devtools_ui.cpp` and the files it uses.
- The proposals cite names from `src/hw/` (for example `z80_state::MC`, `feed_knock`, the `PH_*` phase names). If you rename one of those in code, search this directory for the old name and update the reference; the rest of the text stays as written.
- A new proposal gets its own file and a line in `README.md`.
- If a proposal is built, add a dated note to it that points to the implementing source, and keep the original reasoning.
- Any DevTools view built from these ideas must follow the rules in the root instructions: read chip state through the debug-target seam and the gate, never from the live host structs.

### Testing Requirements
None: no code or test reads these files.

### Common Patterns
Each proposal states a thesis, the real architecture it rests on, then a concrete rendering and the data it needs.

## Dependencies
### Internal
`src/hw/buses.h`, `src/hw/board.h`, `src/hw/device.h`, `../hardware/`, `../hw-spec.md`, `src/devtools_ui.cpp`.

### External
None.

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
