# rom

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
The firmware images the emulator boots: the Amstrad CPC system ROMs, the AMSDOS disc ROM, a Multiface II ROM, a serial interface ROM and a 6128+ cartridge image. They are third-party proprietary firmware, not covered by the konCePCja source licence.

## Key Files
| File | Description |
|------|-------------|
| `cpc464.rom`, `cpc664.rom`, `cpc6128.rom` | Firmware (OS plus BASIC) for each model, about 33 KB each. The file name comes from the model setting (`system.model`: 0=464, 1=664, 2=6128), so a missing file for the chosen model stops the boot. |
| `amsdos.rom` | AMSDOS disc ROM (16 KB). |
| `system.cpr` | 6128+ system cartridge image (128 KB). |
| `MF2.rom` | Multiface II ROM (8 KB). Support is marked experimental. |
| `serial.rom` | Serial interface (SI) ROM image (16 KB), loaded at run time by `src/serial_interface.cpp` and `src/subcycle_bridge.cpp` from `rom.rom_path`. |
| `ROM-LICENSE.txt` | Who owns each image and why redistribution is allowed (see below). |

## For AI Agents
### Working In This Directory
- These are binary files. Do not edit, regenerate or reformat them. Do not add ROMs from other sources without recording their provenance and licence in `ROM-LICENSE.txt`.
- Licensing facts from `ROM-LICENSE.txt`: the Amstrad and Locomotive ROMs may be redistributed with CPC emulators by permission announced in 1999, but stay their copyright; `MF2.rom` belongs to Romantic Robot Ltd, dissolved in August 2025, with no explicit redistribution permission (included for compatibility with upstream Caprice32 and community practice). None of it is under the konCePCja Source Licence (`LICENSE.md`).
- The emulator refuses to start with a missing or wrong-sized ROM (`ERR_CPC_ROM_MISSING` / `ERR_NOT_A_CPC_ROM`). Tests that need a synthetic ROM build one with `make_test_rom()` in `test/integrated/ipc_harness.py` and point `rom.rom_path` at its temporary directory; they do not edit files here.
- `rom.rom_path` is a directory. Packaging copies this whole directory (`make install`, `distrib`, `macos_bundle`, the AppImage) next to `resources/`, so a file added here ships.
- `sim/koncepcja_sim.cpp` and `sim/bench_fps.cpp` default to `rom/cpc6128.rom` (relative to the current directory, so run them from the repository root).

### Testing Requirements
Any e2e run (`make e2e_test`) boots these ROMs. No test checks their contents byte by byte.

## Dependencies
### Internal
`src/` ROM loading code (`rom.rom_path`), `sim/`, `makefile` packaging targets, `test/integrated/ipc_harness.py`.

### External
None.

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
