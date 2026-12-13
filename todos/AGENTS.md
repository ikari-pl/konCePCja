# todos

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
Ten markdown files that are code-review finding records from the early ImGui interface branch, written when the project used file-based review follow-ups. They are a historical record, not the project's task list. The project tracks work in `bd` (beads), and the root instructions forbid markdown TODO lists. Nothing here is read by code, tests or the build.

## Key Files
| File | Description |
|------|-------------|
| `001-pending-p1-tzx-buffer-overread.md` ... `010-pending-p3-waveform-addpolyline.md` | One finding each: problem statement, findings, proposed solutions, acceptance criteria, work log. Front matter holds `status`, `priority` (p1 to p3), `issue_id`, `tags` (all carry `code-review` and `imgui-branch`) and `dependencies`. |
| `007-pending-p2-long-topbar-function.md` | The one file whose front matter still says `status: pending` (the 528-line `imgui_render_topbar()`). The file names all say `pending`, but the other nine have `status: completed` in their front matter. |

## For AI Agents
### Working In This Directory
- Do not add new files here and do not use this directory to plan work. File new work with `bd create "title" --description="..." -t task -p <0-4> --json`, as the root instructions say. Priorities there are 0 to 4 (0 is critical), unlike the p1 to p3 in these file names.
- The file name does not track status: `001-pending-p1-...` has `status: completed`. Read the `status:` line in the front matter, not the name. Do not rename files to fix this; the numbers are the record.
- Line numbers and function names inside these files (`tape_scan_blocks()`, `imgui_render_topbar()` in `src/imgui_ui.cpp`) were true when written and have likely moved. Check the current source before acting on one.
- A different file, `todos/011-pending-p2-hp-gl-plotter-emulation.md`, exists as an untracked file in the main checkout and is not part of this branch. Do not copy it in.
- Before acting on the one open finding (007), look for an existing `bd` issue (`bd ready`) and create one if none exists. Do not work from this file alone.

### Testing Requirements
None: no code or test reads these files.

### Common Patterns
Front matter (`status`, `priority`, `issue_id`, `tags`, `dependencies`), then the sections Problem Statement, Findings, Proposed Solutions, Recommended Action, Technical Details, Acceptance Criteria, Work Log, Resources.

## Dependencies
### Internal
`src/imgui_ui.cpp` and `src/devtools_ui.cpp` (the code the findings point at).

### External
None.

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
