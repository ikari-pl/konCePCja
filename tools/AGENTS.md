# tools

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-23

## Purpose
Lint gates, macOS signing and bundling helpers, a standalone frame-ring reader, and the generators for the drive sound effects. Build helpers are in `scripts/`; the `makefile` calls most of the shell scripts here.

## Key Files
| File | Description |
|------|-------------|
| `check_clang_format.sh` | Backs `make clang-format`: runs clang-format with `-style=Google` on each file and diffs it. Takes the clang-format binary, then the argument string, then the files. |
| `clang_tidy_changed.sh` | Backs `make clang-tidy-changed BASE=<ref>`: clang-tidy on changed `.cpp` files, failing only on findings absent at `BASE`. Findings are keyed by file, check name and the text of the source line, not the line number. Exits non-zero when it cannot run. |
| `check_includes.sh` | Part of `make clang-tidy`. Every file under `src/` and `test/` that names `std::string` or `std::map` must include `<string>` / `<map>` itself. Exit status is the number of missing includes. Written for the bash 3.2 that ships with macOS (no associative arrays). |
| `macos_bundle_libs.sh` | Copies every non-system library a `.app` loads into `Contents/Frameworks` and rewrites the references. `--check` changes nothing and fails if anything still points outside the bundle. `Sparkle.framework` is left to the makefile (copied whole); `--check` only makes sure it is there. Runs before signing, because `install_name_tool` invalidates a signature. Given the unpacked macOS zip (a directory without `Contents/`) it uses `lib/` beside the executable instead. |
| `macos_sign_bundle.sh` | Signs a `.app` inside out without `--deep`: `Contents/Frameworks/*.dylib`, then Sparkle's `Installer.xpc`, `Downloader.xpc` (`--preserve-metadata=entitlements`), `Autoupdate`, `Updater.app` and `Sparkle.framework`, then the app. Developer ID with `--options runtime` when the keychain has one (or it is named), ad-hoc otherwise. Given the unpacked macOS zip it signs `lib/*.dylib` and `koncepcja`. Used by `make macos_bundle`, `make distrib`, `sign_and_notarize.sh` and the release workflow. |
| `sign_and_notarize.sh` | Local signing, DMG creation and notarization of `release/koncepcja-macos-bundle/konCePCja.app`. Needs a `notarytool` keychain profile named `koncepcja`. |
| `make_dmg.sh` | The one place that builds the `.dmg` (`make macos_bundle`, `macos.yml`, `sign_and_notarize.sh`): the app, a link to `/Applications` and the designed window. Installs `dmgbuild` from PyPI into `obj/dmg-venv`, pinned by hash; `KONCPC_DMG_PLAIN=1` needs no network and leaves the design out. |
| `macos_notarize.sh` | Submits files to Apple's notary service, waits for every verdict and staples the `.dmg` ones. Retries failed requests and answers that are not JSON; exits non-zero unless every file was accepted. Used by the release workflow, with `APPLE_ID`, `APPLE_TEAM_ID` and `APPLE_APP_PASSWORD` in the environment. |
| `test_macos_notarize.py` | Its unittest suite, against a stand-in for `xcrun`. Run by `make e2e_test` through `test/integrated/release_scripts/test.sh`. |
| `check_notarization.sh` | Lists recent notarization submissions or shows one by id (same keychain profile). The CI twin is `.github/workflows/check-notarization.yml`. |
| `make_appcast.py` | Writes the update feed `appcast.xml` (served at the address in `update::kFeedUrl`, `src/update_core.h`) from a GitHub releases API JSON and a directory of downloaded `<tag>.edsig` files. For installer releases, all three Windows installers and their matching `<tag>.<arch>.edsig` inputs are required. Their Windows-only enclosures share a separate item without a macOS version floor. Requires uploaded, nonempty Windows ZIPs (Win32, x64, ARM64), AppImages and Debian packages (both architectures), plus both AppImage `.zsync` files after 6.14.0. Lists the newest `--max-items` (10) `vX.Y.Z` releases that are not drafts or prereleases, have `konCePCja.dmg` and `konCePCja.dmg.edsig` assets, and whose `.edsig` is well formed with a length equal to the DMG asset's size; anything else is left out with a note on stderr. `--zsync-list` names the AppImage controls to publish alongside the feed. Pure: no network (`.github/workflows/pages.yml` fetches the inputs). |
| `test_make_appcast.py` | Its unittest suite over `testdata/appcast/` (`releases.json`, `sigs/`, and `expected.xml`, the feed they give). Run by `make e2e_test` through `test/integrated/make_appcast/test.sh`. |
| `fb_dump.c` | Copies the newest frame out of a running core's shared-memory frame ring to PNG or PPM. Plain C11, deliberately includes no emulator header, so it proves the format in `docs/protocol/fb-ring-v1.md` is enough to write a reader. Built by `make fb_dump` (`fb_dump_tool`); the KCPC e2e suite runs it. |

## Subdirectories
| Directory | Purpose |
|-----------|---------|
| `dmg/` | The disk image window: `settings.py` (size, icon places), `background.png` and `background@2x.png` (drawn by `draw_background.py`), `requirements.txt` (pinned `dmgbuild`). Move an icon and the picture must move with it. |
| `testdata/appcast/` | Fixtures of `test_make_appcast.py`. `expected.xml` is also read by the C++ test `UpdateCore.ParsesGeneratedFeed` (`test/update_core_test.cpp`), so the generator and `update::parse_appcast` are tested on the same feed; regenerate it with the command in `test_make_appcast.py`'s docstring after a deliberate output change |
| `drive-sounds/` | Python generators for the reference sound files in `resources/drive-sounds/` (see its `README.md`): `foley.py` (insert, eject, head load), `motor.py` (spin-up, hum, spin-down), `stepper.py` (head steps), `composite.py` (reference `cat` mix), `dsp_common.py` (shared case-acoustics chain) |

## For AI Agents
### Working In This Directory
- `fb_dump` must keep building without any emulator header. Do not include files from `src/`; follow `docs/protocol/fb-ring-v1.md` only. Exit codes: 0 ok, 1 usage, 2 ring cannot be opened, 3 picture cannot be written. Its output line (`seq=N crc32=... width=W height=H`) uses the same CRC32 as the text IPC `hash frame`.
- The drive-sound generators are deterministic (fixed RNG seeds): rerunning one reproduces the committed WAV byte for byte. If a regenerated file differs, the code or the numpy/scipy version changed. Regenerate with `python3 tools/drive-sounds/foley.py` and `python3 tools/drive-sounds/composite.py`, then commit the WAVs together with the generator change. Requires numpy, scipy and matplotlib.
- `make_appcast.py`'s output must stay what `update::parse_appcast` (`src/update_core.cpp`) and Sparkle read: per item `sparkle:version`/`sparkle:shortVersionString`, `<link>` and `sparkle:releaseNotesLink` (the release page, which `update::safe_link` accepts), `sparkle:minimumSystemVersion`, and the DMG enclosure with `sparkle:edSignature` and `length`. `test_make_appcast.py` fails when `testdata/appcast/expected.xml` is stale.
- The lint scripts are the CI gates, so keep them runnable with the macOS defaults (BSD tools, bash 3.2).
- `check_includes.sh` only knows the token pairs listed in its `pairs` variable; extend with care, because a token must not be a prefix of another type (`std::map` also matches `std::multimap`).

### Testing Requirements
`make clang-format`, `make clang-tidy-changed BASE=origin/master` and `make clang-tidy` exercise the lint scripts. `python3 tools/test_make_appcast.py` tests the feed generator. `make e2e_test` builds and runs `fb_dump`. `tools/macos_bundle_libs.sh --check` is run by `make macos_bundle`, `make distrib` (macOS) and `test/integrated/macos_package_smoke.sh`.

### Common Patterns
Shell scripts print what they do and exit non-zero on failure rather than reporting success when they could not run.

## Dependencies
### Internal
`makefile`, `docs/protocol/fb-ring-v1.md`, `resources/drive-sounds/`. Note that `src/drive_sounds.h` says the emulator synthesizes its drive sounds procedurally with no WAV files; the generated assets are reference renders of the same sounds.

### External
clang-format and clang-tidy 22.1.8 (pinned in CI), Xcode command line tools (`codesign`, `hdiutil`, `notarytool`, `install_name_tool`), Python 3 with numpy, scipy and matplotlib.

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
