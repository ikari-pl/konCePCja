# scripts

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
Small build, packaging and data helper scripts that a developer or a packaging job runs by hand or from the `makefile`. Lint and release-signing helpers live in `tools/`, not here.

## Key Files
| File | Description |
|------|-------------|
| `build-macos.sh` | `make -j<ncpu> ARCH=macos "$@"`. The preferred macOS build entry point (root `AGENTS.md`). |
| `build-win64.bat` | Builds `koncepcja.exe` with MSYS2 MINGW64 (`make ARCH=win64`). Set `MSYS2_ROOT` if MSYS2 is not in `C:\msys64`; an optional argument is a make target such as `distrib`. |
| `build-sdl.sh` | Patches `vendor/SDL`, builds it with CMake (shared, Release) and installs it into `vendor/SDL/install`, where the makefile links it from. On macOS for `$MACOSX_DEPLOYMENT_TARGET` (default 13.0, the makefile's). Arguments go to the configure step; `JOBS` limits parallel compiles. `INSTALL.md` and both CI setup actions use it. |
| `fetch-googletest.sh` | Fetches the pinned GoogleTest commit into `googletest/`. The makefile and `msvc.yml` run it, `CMakeLists.txt` reads the commit from it: change the pin here only. |
| `build-macos-deps.sh` | Builds libpng 1.6.59 and libjpeg-turbo 3.2.2 (pinned version and SHA-256, checked before unpacking) static, for `MACOSX_DEPLOYMENT_TARGET` (default 13.0) and `MACOS_DEPS_ARCH` (default `uname -m`), into the git-ignored `vendor/macos-deps/install`. Stages under `vendor/` and swaps the prefix in with one rename. The makefile links them from there on macOS, ahead of Homebrew; a macOS release build stops without them. FreeType and Brotli are not built: nothing on macOS links them. CI caches the prefix by the script's hash (`.github/actions/macos-setup`). |
| `apply-sdl-patches.cmake`, `apply-sdl-patches.sh` | Applies every `vendor/sdl-patches/*.patch` to `vendor/SDL`: skips one that is in already, fails on one that does not fit. Uses `git` in the submodule, `patch` in a source tarball. `CMakeLists.txt` includes the `.cmake` file, `debian/rules` runs it with `cmake -P`; the `.sh` is the same for the CI setup actions, `build-sdl.sh` and `build-appimage.sh`. |
| `update-sdl.sh` | Moves the SDL submodule to the newest `release-*` tag (or `SDL_REF`): takes the patches out, checks the tag out and applies them again. |
| `compile_shaders.sh` | Developer tool, not run by CI: compiles `src/shaders/` sources into SPIR-V / DXBC blobs under `src/shaders/blobs`. |
| `blob_to_header.py` | Rewrites `src/shaders/{blit,crt}_{dxbc,spirv}_blobs.h` from the compiled blobs; run after `compile_shaders.sh`. Also run by `.github/workflows/shader-blobs.yml`. |
| `build-windows-installer.ps1`, `windows-installer.iss` | After the portable ZIP is sealed, relink with the pinned WinSparkle SDK and compile the per-user installer with Inno Setup. CI installs and removes it on each target architecture. |
| `fetch-sparkle.sh` | Downloads Sparkle 2.11.1 (pinned version and SHA-256), verifies it, and unpacks `Sparkle.framework` and `bin/` (`sign_update`, `generate_keys`, `generate_appcast`) into the git-ignored `vendor/Sparkle/`, staged under `vendor/` so the swap is a rename on one volume. A macOS release build (`KONCPC_RELEASE_BUILD=1`) stops with an error until it has run. |
| `unit-test-shards.sh` | Runs the unit suite (`./test_runner`, or the binary `TEST_RUNNER` names) in parallel processes (default: one per core, plus one for the suites that need a port to themselves and one for those that start the IPC server), each with its own temporary directory. Prints the log of a part that failed. Every CI job that runs the unit suite uses it, Windows (Git Bash) included. |
| `fetch-z80-sst.sh` | Downloads SingleStepTests Z80 JSON into `test/hw/sst/` (trimmed slice, default 100 cases per opcode). Needs `curl` and `jq`. |
| `dsk_add_file.py` | `dsk_add_file.py <disk.dsk> <host_file> <CPM_NAME.EXT>`: adds a file to an Extended DSK in CPC Data format (sectors `$C1`-`$C9`, 1K blocks). |
| `appimage/build-appimage.sh` | Builds `release/linux-packages/konCePCja-<version>-<arch>.AppImage` and its matching `.zsync` control file. The embedded URL is stable on Pages and the control file points to the versioned GitHub download. Run through `make appimage`, which sets `VERSION`. |
| `appimage/AppRun` | Entry point inside the AppImage; passes `-O system.resources_path=...` and `-O rom.rom_path=...` so nothing is written back into the user's config. |

## Subdirectories
| Directory | Purpose |
|-----------|---------|
| `appimage/` | AppImage build script and its `AppRun` (listed above; no separate `AGENTS.md`) |

## For AI Agents
### Working In This Directory
- A new way of building `vendor/SDL` must run `apply-sdl-patches` first: patch 0002 fixes a heap overflow on every platform.
- `build-appimage.sh` must be built on the oldest supported distribution (the glibc symbols the binary asks for come from the build machine). It pins its tools by version and SHA-256 and runs them with `APPIMAGE_EXTRACT_AND_RUN=1`, so no FUSE is needed. Tools go to `$APPIMAGE_TOOLS_DIR` (default `release/appimage/tools`).
- The Z80 SST fixture slice is committed so CI has a permanent oracle; only rerun `fetch-z80-sst.sh` to widen it.
- Shaders: the Metal backend ships MSL source in the header, so only SPIR-V and DXBC are compiled.

### Testing Requirements
No unit tests cover these scripts. The AppImage and Linux packages are exercised by `test/integrated/linux_package_smoke.sh` through `.github/workflows/linux-packages.yml`.

### Common Patterns
Scripts start with `set -euo pipefail` (bash) and locate the repository root from their own path (`ROOT=$(cd "$(dirname "$0")/.." && pwd)`), so they work from any directory.

## Dependencies
### Internal
`makefile` (`appimage`, `deb_pkg`), `vendor/SDL`, `src/shaders/`, `test/hw/sst/`, `.github/workflows/shader-blobs.yml`.

### External
CMake (`build-sdl.sh`), `glslangValidator` and `dxc` or `fxc` (`compile_shaders.sh`), `curl` and `jq` (`fetch-z80-sst.sh`), Python 3 (the `.py` files), MSYS2 (`build-win64.bat`).

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
