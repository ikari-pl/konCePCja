# tools

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
Python scripts that draw figures for the manual as SVG. Each is a pure-Python SVG writer with no dependencies, using the manual's colours (Amstrad red `#C41230`, blue `#1B3A5C`, greys), so the figures match the template.

## Key Files
| File | Description |
|------|-------------|
| `gen_memory_map.py` | Writes `../images/memory-map.svg`: the 64 KB address space as four 16 KB banks with the lower and upper ROM overlays. Used in `ch05_hardware.typ`. |
| `gen_screen_modes.py` | Writes `../images/screen-modes.svg`: modes 0, 1 and 2 side by side. Used in `ch05_hardware.typ`. |
| `gen_palette.py` | Writes `../images/palette.svg`: the 27 hardware colours. Used in `ch05_hardware.typ`. |
| `gen_topology.py` | Writes `../images/topology.svg`: the three TCP services (IPC 6543, telnet 6544, M4 HTTP 8080) and their clients. Used in `ch09_ipc.typ`. |

## For AI Agents
### Working In This Directory
- The generated SVGs in `../images/` are tracked, and the manual build does not run these scripts. After you change a script, run it and commit the new SVG with it: `python3 manual/tools/gen_memory_map.py` (and likewise for the others). Each script locates its output relative to its own path, so the working directory does not matter.
- Never edit a generated SVG by hand; the next run overwrites it. Edit the script.
- `gen_topology.py` hard-codes the port numbers 6543, 6544 and 8080. Update the script and re-run it if the defaults change in the emulator.
- `gen_memory_map.py` mentions `gen_keyboard.py`, and `../README.md` lists `gen_keyboard.py` and `gen_port_map.py`. Neither is tracked, so the keyboard and port-map figures have no generator in this directory.
- Use the existing colour constants rather than new colours, and keep the scripts dependency-free.

### Testing Requirements
No automated test. Run the script, open the SVG, and run `make -C manual` to confirm the figure still compiles into the PDF.

### Common Patterns
Each script defines colour constants, builds SVG strings in helper functions, and writes the file in `main()` behind `if __name__ == '__main__':`.

## Dependencies
### Internal
`../images/` (output), `../chapters/ch05_hardware.typ`, `../chapters/ch09_ipc.typ` (consumers).

### External
`python3` standard library only.

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
