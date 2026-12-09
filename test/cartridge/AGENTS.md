# cartridge

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
Small cartridge fixtures for the 6128+ cartridge loader. A `.cpr` file is an
Amstrad CPC+ cartridge image in RIFF format (a chunked container with an
`AMS!` header); a PicoGX `.xpr` is the same container with a `CXME` header
and numbered pages (`../../docs/hardware/picogx.md` §6). These files let `test/cartridge.cpp` and `test/slothandler.cpp`
check how the loader treats good and bad input.

## Key Files
| File | Description |
|------|-------------|
| `dummy.cpr` | A valid cartridge; `cpr_load` must return 0 and the image starts with the bytes `test`, then zeros. |
| `invalid_empty.cpr` | Empty file; must be refused. |
| `invalid_noriff.cpr` | File without the RIFF header; must be refused. |
| `invalid_noams.cpr` | RIFF file without the `AMS!` form; load returns `ERR_CPR_INVALID`. |
| `testplus.zip` | A zip holding a cartridge; `fillSlotsOneZippedCprFile` in `slothandler.cpp` checks that `fillSlots` puts it in the cartridge slot (it only sorts the name into a slot; it does not load it). |
| `xpr/` | The PicoGX `.xpr` test carts (sources, `build.py`, the six built carts, a README with what each shows and what a GX4000 + PicoGX showed). Run on hardware, not by a unit test; `test/cartridge.cpp` builds its `.xpr` images in memory. |

## For AI Agents
### Working In This Directory
- The file names are hard-coded in `test/cartridge.cpp` and
  `test/slothandler.cpp` as `test/cartridge/<name>`. Renaming a file means
  editing both.
- `cartridge.cpp` also loads `test/cartridge/non_existent.cpr` on purpose: it
  must not exist. `CprLoadOnSystemCPRFile` loads the real `rom/system.cpr`
  instead of a file from here.

### Testing Requirements
- From the repository root: `./test_runner --gtest_filter='Cartridge*'` and
  `./test_runner --gtest_filter='SlotHandlerTest*'` (build `test_runner` as in
  `../AGENTS.md`). The relative paths only resolve from the root.

## Dependencies
### Internal
- `src/cartridge.h` (`cpr_load`), `src/slotshandler.h`, `src/errors.h`.

### External
None.

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
