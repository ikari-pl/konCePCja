# compat

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
Portability shims for building with Microsoft's compiler (MSVC). Nothing here changes behaviour on macOS or Linux.

## Key Files
| File | Description |
|------|-------------|
| `msvc_compat.h` | Supplies POSIX-style names MSVC lacks: `F_OK`/`R_OK`/`W_OK`, `S_ISDIR`/`S_ISREG`, `strcasecmp`/`strncasecmp`, `ssize_t`, and mappings for `_access`, `_getcwd`, `_mkdir`; it also silences warning 4996. The whole body sits under `#ifdef _MSC_VER`, so it is empty on GCC and Clang. |
| `getopt.h`, `getopt.c` | A minimal `getopt_long` (required-argument and no-argument options only), public-domain based, licensed 0BSD. |

## For AI Agents
### Working In This Directory
- `msvc_compat.h` is reached through `#include "compat/msvc_compat.h"` in `../koncepcja.h`. It is deliberately not force-included with `/FI`: `CMakeLists.txt` notes that this would pollute Windows SDK headers. Its own comment says it does not `#define` `access` or `getcwd` as macros for the same reason; keep to that.
- Nothing in `src/` or `test/` includes `getopt.h` today: command-line parsing is `../argparse.cpp`, which has no getopt dependency. CMake still compiles `getopt.c`, because it globs `src/*.c`. Check with `grep -rn getopt ..` before relying on or removing it.
- The `Makefile` lists `src/compat/%` in `VENDORED_EXCLUDE`, so clang-format and clang-tidy skip these files. Keep the code as it is rather than reformatting it.
- Test the MSVC path through CI (`.github/workflows/msvc.yml`); it cannot be exercised on macOS.

### Testing Requirements
No unit test covers this directory. A change is verified by the MSVC and MINGW CI jobs.

## Dependencies
### Internal
- Included from `../koncepcja.h`.
### External
- MSVC C runtime headers (`<io.h>`, `<direct.h>`).

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
