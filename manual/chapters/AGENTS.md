# chapters

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
The text of the User Manual, one Typst (`.typ`) file per chapter or appendix, plus the front matter. `../manual_build.typ` includes them in a fixed order; the table below follows that order.

## Key Files
| File | Description |
|------|-------------|
| `front_matter.typ` | Title page, licence, about this manual. |
| `ch01_getting_started.typ` | Installation, first launch, loading a program. |
| `ch02_interface.typ` | The main window, toolbar and menus. |
| `ch03_media.typ` | Disks, tapes and snapshots. |
| `ch04_configuration.typ` | Settings and the configuration file. Pairs with `appendix_c_config.typ`. |
| `ch05_hardware.typ` | The emulated machine: memory map, screen modes, palette (uses `memory-map.svg`, `screen-modes.svg`, `palette.svg`). |
| `ch06_peripherals.typ` | Expansions and peripherals. |
| `ch07_devtools.typ` | DevTools (F12): registers, disassembly, memory, breakpoints and the other windows. |
| `ch08_assembler.typ` | The built-in Z80 assembler and BASIC watchpoint example (`marker-result.png`). |
| `ch09_ipc.typ` | The IPC debugging interface (uses `topology.svg`). Pairs with `appendix_b_ipc.typ`. |
| `ch10_telnet.typ` | The telnet text console. |
| `ch11_m4.typ` | The M4 board and its HTTP server. |
| `ch12_recording.typ` | Recording audio, video and sessions. |
| `appendix_a_keys.typ` | Keyboard and function-key reference (uses `keyboard-labels.svg`, `keyboard-keynums.svg`). |
| `appendix_b_ipc.typ`, `appendix_c_config.typ`, `appendix_d_formats.typ`, `appendix_e_hardware.typ` | IPC command, configuration, file-format and hardware-specification references. |
| `appendix_f_glossary.typ`, `appendix_g_index.typ` | Glossary, and the generated index (built from the `idx` markers in the text). |

## For AI Agents
### Working In This Directory
- Each file starts with `#import "../template.typ": *` and then `#set-chapter("Short Title")` for a chapter or `#set-appendix(N, "Short Title")` for an appendix. In `appendix_g_index.typ` the number is `7`, so the number is the appendix's position, not a free choice. Keep the header when you copy a file.
- A new chapter must be added to the include list in `../manual_build.typ`, or it will not appear. Numbering follows include order.
- `#idx("term")` places an invisible index marker; `appendix_g_index.typ` collects them. Add one where a term is introduced, or it will not be indexed.
- Images are referenced as `../images/<name>`. The file must exist in `../images/` and be tracked.
- What each chapter must follow in the code: IPC chapters and appendix B <-> `../../docs/ipc-protocol.md`; config chapters <-> config load and save in `src/kon_cpc_ja.cpp`; keys <-> `src/keyboard.cpp`; DevTools <-> the windows listed in the Window menu. Update the chapter in the same change as the feature.
- Audience is end users: define each term at first use, and no emulator-internal names unless the reader needs them.

### Testing Requirements
Compile the whole manual: `make -C manual` (PDF) and `make -C manual site` (web). A broken `#include`, a missing image or a Typst syntax error stops the build with the file and line. The web build is stricter about some constructs than the PDF build, so run both.

### Common Patterns
A chapter opens with `#intro[...]`, then `=` and `==` headings, `#table` for reference lists and `#figure(image(...), caption: [...])` for images.

## Dependencies
### Internal
`../template.typ`, `../i18n.typ`, `../images/`, `../manual_build.typ`.

### External
The `typst` compiler.

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
