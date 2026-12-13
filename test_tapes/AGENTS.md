# test_tapes

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
Tiny CDT tape images (the CPC's tape files, in the TZX block format, header `ZXTape!`) for
the tape loader: one valid file and several malformed ones, each cut off or
lying about its length in a different place. The malformed files check that the
loader rejects a bad block with an error instead of reading past the end of the
file (root `AGENTS.md`, section "Checking Tape File Validity", says malformed
CDT/TZX files once crashed older versions).

## Key Files
| File | Description |
|------|-------------|
| `valid-minimal.cdt` | 13 bytes: the 10-byte `ZXTape!` header (with version 1.20) and one pause block (id `0x20`, 1000 ms). Loads cleanly. |
| `truncated-header.cdt` | 11 bytes: the header, then a single block id (`0x10`, standard-speed data) and nothing else. |
| `truncated-length.cdt` | A `0x10` block whose header stops short. |
| `truncated-puredata.cdt` | A pure-data block (id `0x14`) that stops inside its header. |
| `truncated-turbo.cdt` | A turbo-speed block (id `0x11`) that stops inside its header. |
| `truncated-custom.cdt` | A custom-info block (id `0x35`) whose body is cut short. |
| `truncated-unknown.cdt` | A block with the unassigned id `0xff` and too few bytes after it. |
| `oversized-length.cdt` | A `0x10` block that claims `0xffff` bytes of data and has 9. |

## For AI Agents
### Working In This Directory
- Only `valid-minimal.cdt` is referenced by a tracked test: the KCPC suite
  (`test/integrated/kcpc/test_kcpc.py`) inserts it by the relative path
  `test_tapes/valid-minimal.cdt` and expects it to resolve against the core's
  working directory (the repository root). Keep its name and location.
- No test in the tree names the malformed files. To use one, load it by hand
  as the root `AGENTS.md` shows:
  `./koncepcja <file>.cdt 2>&1 | grep ERROR` and expect a line such as
  `CDT block 0xff extends past end of file`, with no crash.
- Add a malformed case as one small new file named `<kind>-<where>.cdt`, and
  wire it into a test in the same change; an unreferenced fixture rots.

### Testing Requirements
- Run the KCPC suite for the valid file: `python3 test/integrated/kcpc/test_kcpc.py`
  from the repository root (see `test/integrated/kcpc/AGENTS.md`).

## Dependencies
### Internal
- `src/slotshandler.cpp` (CDT loading; it logs "extends past end of file"); `test/integrated/kcpc/test_kcpc.py`.

### External
None.

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
