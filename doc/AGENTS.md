# doc

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
The Unix man page for the emulator, an HTML copy of it, and DevTools screenshots. This is not `../docs/`: `doc/` (singular) holds the installed user-facing man page and images; `docs/` (plural) holds developer documentation such as the protocol references and hardware specs. The full end-user manual is a third thing, in `../manual/`.

## Key Files
| File | Description |
|------|-------------|
| `man6/koncepcja.6` | The man page source, in groff `man` macros (section 6, games). Installed by `make install` to `share/man/man6/koncepcja.6`. |
| `man.html` | HTML rendering of the man page, produced by `make doc` (`groff -mandoc -Thtml`). A generated file that is tracked. |
| `screenshots/devtools_01_regs_disasm.png` ... `devtools_11_gfx_finder.png` | Eleven numbered DevTools screenshots (registers and disassembly, memory and stack, breakpoints, symbols, ASIC, silicon disc, disc tools, data areas, disassembly export, session recording, GFX finder). |
| `screenshots/devtools_12_psg_tones.png`, `screenshots/devtools_13_psg_envelope.png` | Audio State with steady tones and envelope-controlled channels. |

## Subdirectories
| Directory | Purpose |
|-----------|---------|
| `man6/` | The man page source (no `AGENTS.md`) |
| `screenshots/` | PNG screenshots of DevTools windows (no `AGENTS.md`) |

## For AI Agents
### Working In This Directory
- The man page describes the command-line options and behaviour of the emulator, which `./koncepcja --help` prints (the text is in `src/argparse.cpp`). When you add, remove or rename a command-line option, update `man6/koncepcja.6` as well; the root instructions call `--help` the source of truth. The page's header still reads `June 2017`, so check each option against `--help` before trusting it.
- Edit `man6/koncepcja.6` only. Then regenerate `man.html` with `make doc` (needs `groff`); never hand-edit `man.html`.
- The `Makefile` names both files (`HTML_DOC`, `GROFF_DOC`) and installs the groff file. Moving or renaming it breaks `make install`.
- The screenshots are numbered images of DevTools windows; the manual keeps its own copies under `../manual/images/` (`devtools-*.png`). Nothing here is read by the manual build, so a new screenshot needed in the manual must be copied there.
- Do not put end-user chapters or developer specs here.

### Testing Requirements
No automated check covers the man page or the screenshots. After editing the page, view it with `man ./doc/man6/koncepcja.6` and run `make doc` to confirm groff accepts it.

### Common Patterns
Screenshot names are `devtools_NN_<window>.png` with two-digit numbers; continue the sequence.

## Dependencies
### Internal
Root `Makefile` (`doc`, `install`), `src/argparse.cpp` (option parsing and `--help`), `../manual/images/`.

### External
`groff` to render the HTML.

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
