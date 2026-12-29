# plans

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
Dated plan documents for large pieces of work: decoupling emulation from rendering, the cycle-exact machine, the two-mode simulation architecture, the Fast run tier, the Gate C cutover and a review-gap clean-up. Each records what was decided, why, and in what order. They are decision records: they explain how the project reached its present design.

## Key Files
| File | Description |
|------|-------------|
| `2026-06-21-001-refactor-decouple-emulation-render-plan.md` | Triple-buffer split of emulation and render, plus live display under native menus. Front matter says `status: active`. |
| `2026-06-30-cycle-exact-machine.md` | Rebuild the machine as uniform pin-level components, one chip at a time. |
| `2026-07-05-001-two-mode-simulation-architecture.md` | One faithful simulator with several fast ways to run it; section 12 logs the decisions and reasons. |
| `2026-07-09-001-feat-runtier-fast-plan.md` | The `RunTier::Fast` tier (a run tier is a speed/fidelity mode of the sub-cycle machine). |
| `2026-07-13-001-feat-gate-c-cutover-plan.md` | Ordered, gated phases to remove the last inherited engine code; refines `../replacement-ledger.md`. |
| `2026-09-08-001-pr45-review-gaps-plan.md` | Chore plan for leftover review findings from PR #45. |
| `2026-12-23-001-feat-auto-update-design.md` | Design of the release update check: Sparkle 2 on macOS, a notice on Windows and Linux, the appcast feed on `koncepcja.link`, consent and the daily schedule. |
| `2026-12-23-002-feat-auto-update-plan.md` | The task-by-task plan that implements that design (phase A). |

## For AI Agents
### Working In This Directory
- These files are decision records. Do not delete them and do not rewrite their content after the fact, even when the code has moved on: a reader needs to see what was believed and decided at the time. When a plan is overtaken, add a dated note at the top that points to the document or code that supersedes it, and leave the body as it was.
- A new plan gets a new file named `YYYY-MM-DD-NNN-type-short-name.md` (the date prefix and sequence number are the convention of the existing files; two of them use a shorter `YYYY-MM-DD-name.md` form). Do not reuse a date-and-number.
- Plans refer to each other by relative link. Keep those links working if you add a file; never rename an existing one.
- Work items are tracked in `bd` (beads), not in plan checklists. Link a plan to its `beads-<id>` and file new follow-up work with `bd create`, as the root instructions say.

### Testing Requirements
None: no code or test reads these files.

### Common Patterns
Plans open with a status line (status, epic or bead, date), then a first-principles section, the phases, risks and a decision log.

## Dependencies
### Internal
`../board-performance.md`, `../replacement-ledger.md`, `../hw-spec.md`, and the code the plans describe: `src/hw/`, `src/subcycle/`, `src/subcycle_bridge.cpp`.

### External
None.

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
