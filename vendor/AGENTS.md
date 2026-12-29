# vendor

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
Third-party libraries kept verbatim with their upstream provenance, so they count as declared dependencies and not as code the project still has to replace. `README.md` here holds the full table (upstream URL, licence, reason) and the doctrine.

## Key Files
| File | Description |
|------|-------------|
| `README.md` | Table of every vendored component, what does not belong here (the removed IPF decoder library; `src/argparse.*` is project code, not a library), and the conventions below. |

## Subdirectories
| Directory | Purpose |
|-----------|---------|
| `SDL/` | SDL3 (zlib licence): windowing, input, audio, GPU. A **git submodule** (`.gitmodules`, url `https://github.com/libsdl-org/SDL.git`), not vendored source. It is built separately into `vendor/SDL/build` and installed into `vendor/SDL/install` (`pkg-config` files under `install/lib/pkgconfig`), and the build links that private copy. |
| `sdl-patches/` | Patches applied on top of the SDL submodule. `0001-cocoa-reconcile-mouse-buttons.patch` (macOS Cocoa backend: `Cocoa_ReconcileMouseButtons()` called from `Cocoa_PumpEvents`) and `0002-audio-scratch-buffer-when-only-the-gain-changes.patch` (all platforms: a heap overflow in `SDL_audiocvt.c`). |
| `imgui/` | Dear ImGui (MIT), version string `1.92.6 WIP`, with the SDL3 / OpenGL3 / SDL renderer / SDL GPU backends. |
| `ImGuiColorTextEdit/` | Text editor widget (MIT), santaclose fork of BalazsJako's; konCePCja adds a `Z80Assembly()` language definition in `LanguageDefinitions.cpp`. Used by the DevTools assembler editor. |
| `msf_gif/` | `msf_gif.h`, single-header GIF encoder (MIT or Unlicense) for the session GIF recorder (`src/gif_recorder.cpp`). |
| `ayumi/` | ayumi (MIT), an AY-3-8910/YM2149 emulator. Test only: `test/hw/psg_output_test.cpp` includes `ayumi.c` as its reference; nothing in the program links it. |
| `portable-file-dialogs/` | `portable-file-dialogs.h`, native file open/save dialogs (WTFPL). |

## For AI Agents
### Working In This Directory
- Vendored files keep their original logic. Only a short attribution/SPDX header may be added where a file lacks one. Do not reformat or fix style here. They are kept out of clang-format and clang-tidy because they live outside `src/` (the `makefile`'s `VENDORED_EXCLUDE` covers the few exceptions in `src/`).
- Consumers include them with stable names (`#include "msf_gif.h"`, `#include "TextEditor.h"`) because the vendor subdirectory is on the include path (`-isystem` in the `makefile`, `target_include_directories` in `CMakeLists.txt`). Add a new library the same way, and add a row to `vendor/README.md`.
- SDL patches: add a numbered `.patch` file to `vendor/sdl-patches/`. Every build of the bundled SDL applies them with `scripts/apply-sdl-patches.cmake` (CI setup actions, `CMakeLists.txt`, `build-sdl.sh`, `build-appimage.sh`, `debian/rules`), which tells an applied patch by reversing it: two patches must not touch the same lines. The CI SDL caches are keyed on the patch files and the SDL sources, so a patch change rebuilds SDL. A build against a system SDL (MSYS2, `USE_VENDORED_SDL=0`) has none of them. Edits made directly inside `vendor/SDL/src/` need a rebuild: `cd vendor/SDL/build && make -j$(sysctl -n hw.ncpu)` then `cmake --install . --prefix ../install` (macOS). A patch that exists only in a working tree is lost on a fresh checkout.
- Updating a vendored library: the repository has no script or document for updating Dear ImGui, ImGuiColorTextEdit, msf_gif or portable-file-dialogs; they were relocated from the old `src/` layout in one pass. For SDL, `scripts/update-sdl.sh` moves the submodule and applies the patches again.
- Licences of vendored code must stay recorded in `NOTICE.md` (the project's provenance file) and `vendor/README.md`.

### Testing Requirements
There are no tests of the libraries themselves. A change here is covered by building and running `make unit_test` and `make e2e_test` (and the CMake build for Windows in CI). After changing an SDL patch, rebuild SDL and check what that patch fixes: for `0001`, use the mouse in floating DevTools windows on macOS; for `0002` (any platform), build SDL with AddressSanitizer and play a 16-bit stream that is alone on a 16-bit device with the same channels, at a gain below 1. The emulator keeps a second stream open for the drive sounds, so use a small SDL program for that. A new patch adds its own check here.

### Common Patterns
The worktree you are in may show `vendor/SDL/include` and `vendor/SDL/install` as symlinks to the main checkout; that is a local convenience for git worktrees, not part of the repository.

## Dependencies
### Internal
`makefile`, `CMakeLists.txt`, `src/imgui_ui*.cpp`, `src/devtools_ui.cpp`, `src/gif_recorder.cpp`, `src/kon_cpc_ja.cpp`, `scripts/build-sdl.sh`, `NOTICE.md`.

### External
Upstream projects listed in `vendor/README.md`.

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
