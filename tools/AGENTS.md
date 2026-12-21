# tools

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-15

## Purpose
Lint gates, macOS signing and bundling helpers, a standalone frame-ring reader, and the generators for the drive sound effects. Build helpers are in `scripts/`; the `makefile` calls most of the shell scripts here.

## Key Files
| File | Description |
|------|-------------|
| `check_clang_format.sh` | Backs `make clang-format`: runs clang-format with `-style=Google` on each file and diffs it. Takes the clang-format binary, then the argument string, then the files. |
| `clang_tidy_changed.sh` | Backs `make clang-tidy-changed BASE=<ref>`: clang-tidy on changed `.cpp` files, failing only on findings absent at `BASE`. Findings are keyed by file, check name and the text of the source line, not the line number. Exits non-zero when it cannot run. |
| `check_includes.sh` | Part of `make clang-tidy`. Every file under `src/` and `test/` that names `std::string` or `std::map` must include `<string>` / `<map>` itself. Exit status is the number of missing includes. Written for the bash 3.2 that ships with macOS (no associative arrays). |
| `macos_bundle_libs.sh` | Copies every non-system library a `.app` loads into `Contents/Frameworks` and rewrites the references. `--check` changes nothing and fails if anything still points outside the bundle. Runs before signing, because `install_name_tool` invalidates a signature. |
| `sign_and_notarize.sh` | Local signing, DMG creation and notarization of `release/koncepcja-macos-bundle/konCePCja.app`. Needs a `notarytool` keychain profile named `koncepcja`. |
| `check_notarization.sh` | Lists recent notarization submissions or shows one by id (same keychain profile). The CI twin is `.github/workflows/check-notarization.yml`. |
| `fb_dump.c` | Copies the newest frame out of a running core's shared-memory frame ring to PNG or PPM. Plain C11, deliberately includes no emulator header, so it proves the format in `docs/protocol/fb-ring-v1.md` is enough to write a reader. Built by `make fb_dump` (`fb_dump_tool`); the KCPC e2e suite runs it. |

## Subdirectories
| Directory | Purpose |
|-----------|---------|
| `ay-measure/` | Measures a real CPC's AY-3-8912 volume curve and stereo mix (see its `README.md`): `AYMEASUR.BAS` plays a fixed schedule of tones, timed to the frame by a frame-flyback counter; `ay_measure.py` makes the `.dsk` (`dsk`), analyses a WAV recording of it (`analyze`), and `check`s itself by running the program in a headless konCePCja, which must give back its own `kPsgDac` |
| `drive-sounds/` | Python generators for the reference sound files in `resources/drive-sounds/` (see its `README.md`): `foley.py` (insert, eject, head load), `motor.py` (spin-up, hum, spin-down), `stepper.py` (head steps), `composite.py` (reference `cat` mix), `dsp_common.py` (shared case-acoustics chain) |

## For AI Agents
### Working In This Directory
- `fb_dump` must keep building without any emulator header. Do not include files from `src/`; follow `docs/protocol/fb-ring-v1.md` only. Exit codes: 0 ok, 1 usage, 2 ring cannot be opened, 3 picture cannot be written. Its output line (`seq=N crc32=... width=W height=H`) uses the same CRC32 as the text IPC `hash frame`.
- The drive-sound generators are deterministic (fixed RNG seeds): rerunning one reproduces the committed WAV byte for byte. If a regenerated file differs, the code or the numpy/scipy version changed. Regenerate with `python3 tools/drive-sounds/foley.py` and `python3 tools/drive-sounds/composite.py`, then commit the WAVs together with the generator change. Requires numpy, scipy and matplotlib.
- The lint scripts are the CI gates, so keep them runnable with the macOS defaults (BSD tools, bash 3.2).
- `ay-measure/`: `schedule()` in `ay_measure.py` mirrors `AYMEASUR.BAS` line for line; change both together and run `python3 tools/ay-measure/ay_measure.py check ./koncepcja` (needs numpy and a build with `kPsgDac`; about 15 s). It is not run in CI.
- `check_includes.sh` only knows the token pairs listed in its `pairs` variable; extend with care, because a token must not be a prefix of another type (`std::map` also matches `std::multimap`).

### Testing Requirements
`make clang-format`, `make clang-tidy-changed BASE=origin/master` and `make clang-tidy` exercise the lint scripts. `make e2e_test` builds and runs `fb_dump`. `tools/macos_bundle_libs.sh --check` is run by `make macos_bundle` and by `test/integrated/macos_package_smoke.sh`.

### Common Patterns
Shell scripts print what they do and exit non-zero on failure rather than reporting success when they could not run.

## Dependencies
### Internal
`makefile`, `docs/protocol/fb-ring-v1.md`, `resources/drive-sounds/`. Note that `src/drive_sounds.h` says the emulator synthesizes its drive sounds procedurally with no WAV files; the generated assets are reference renders of the same sounds.

### External
clang-format and clang-tidy 22.1.8 (pinned in CI), Xcode command line tools (`codesign`, `hdiutil`, `notarytool`, `install_name_tool`), Python 3 with numpy, scipy and matplotlib.

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
