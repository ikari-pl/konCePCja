# .github

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
GitHub configuration for the repository: the CI workflows (in `workflows/`), two composite actions that set up a build machine, a script that decides whether a change needs a build at all, the DCO sign-off checker, the files behind the automated PR review, and the pull request template.

## Key Files
| File | Description |
|------|-------------|
| `pull_request_template.md` | Template shown on every new PR: what changed, how it was checked, and the sign-off checklist item (see DCO below). |

## Subdirectories
| Directory | Purpose |
|-----------|---------|
| `workflows/` | One YAML file per workflow: builds, packaging, release, review gates (see `workflows/AGENTS.md`) |
| `actions/linux-setup/` | Composite action (`action.yml`): retried submodule fetch, apt packages with a download cache, applies `vendor/sdl-patches/*.patch` (`scripts/apply-sdl-patches.sh`), caches the vendored SDL3 build, sets up ccache. Takes `ccache-key` and `extra-packages` |
| `actions/macos-setup/` | Same job for macOS: retried submodule fetch, Homebrew packages, SDL patches, SDL3 cache, the static libpng/libjpeg-turbo built for macOS 13 by `scripts/build-macos-deps.sh` (cached by key `macos-deps-macos13-arm64-<hash of the script>`, no restore-keys), ccache. Takes `ccache-key` and `ccache-max-size` |
| `review/` | `compose_comment.py` builds the PR comment of the review workflow (marker line, report cut to GitHub's 65536-character limit, token footer); `litellm.yaml` is the config of the translating proxy that workflow starts |
| `scripts/` | `ci-changes.sh` (docs-only classifier), `dco-check.js` (sign-off decision) and its test `dco-check.test.js` (fake GitHub API) |

## For AI Agents
### Working In This Directory
- Every job that builds on Linux or macOS starts with `actions/checkout` using `submodules: false`, then calls the matching setup action. Do not add a plain `submodules: true` checkout: the setup action retries the submodule fetch because the SDL host sometimes fails transiently.
- The SDL3 cache key hashes `vendor/sdl-patches/*.patch`, so changing a patch invalidates the cache on its own.
- `scripts/ci-changes.sh` reads changed paths on stdin and prints `code=true` or `code=false`. Anything it is unsure about counts as code. It treats `AGENTS.md`, `CLAUDE.md`, `debian/*` and `.github/workflows/*` as code even though some are Markdown or YAML, because tests or packaging read them. If you add a file that a test reads, check it is not classified as documentation by the `*.md` / `docs/*` / `doc/*` / `manual/*` patterns.
- `dco-check.js` is run by `workflows/dco.yml` and can be run by hand: `node .github/scripts/dco-check.js <pr>` (read-only, needs `gh` logged in). The sign-off rule: each non-owner, non-bot contributor needs one commit with a `Signed-off-by:` line, or a comment containing the consent sentence defined in the script. Merge commits, bot commits and the owner's own commits are not counted. It posts the `DCO` status only when the verdict changed, and `dco.yml` skips comments written by bots: Codecov edits its comment after every status, so answering it looped for ever.
- `workflows/pr-review.yml` treats the PR as untrusted input. It must keep checking out the base commit and never run PR code.

### Testing Requirements
There is no test for the workflows themselves. A workflow change is checked by its own pull request run (and by `actionlint`, if you have it). `dco-check.js` is tested by `node .github/scripts/dco-check.test.js`, which `make e2e_test` runs. `ci-changes.sh` is only exercised through `workflows/ci-changes.yml`.

### Common Patterns
- Required checks must still report when the build is skipped for a docs-only change. Jobs therefore use `if: ${{ !cancelled() && needs.changes.outputs.code != 'false' }}` (a skipped job reports success), and the MSVC matrix gates its steps instead of the job so its four check names always appear.
- Issue and bead ids (`beads-xxxx`) in comments point to the issue tracker described in the root `AGENTS.md`.

## Dependencies
### Internal
`makefile` targets (`unit_test`, `e2e_test`, `board_only`, `clang-tidy-changed`, `clang-format`, `deb_pkg`, `appimage`, `macos_bundle`, `distrib`), `vendor/sdl-patches/`, `tools/`, `test/integrated/` smoke scripts, `release-please-config.json`, `.release-please-manifest.json`.

### External
GitHub Actions marketplace actions (`actions/checkout`, `actions/cache`, `softprops/action-gh-release`, `googleapis/release-please-action`, `amannn/action-semantic-pull-request`). Secrets are named in the workflow comments (`RELEASE_PLEASE_TOKEN`, `CROWBOT_API_KEY`, `APPLE_*`).

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
