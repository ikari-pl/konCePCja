# workflows

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
The GitHub Actions workflows. They build and test on Linux, macOS and Windows, package the releases, enforce commit and PR-title rules, and automate releases and the optional AI-assisted PR review.

## Key Files
| File | Trigger | What it does / gates |
|------|---------|----------------------|
| `ci-changes.yml` | `workflow_call` only | Reusable "Classify changes" job. Output `code` is `'false'` when only documentation changed; callers skip their build jobs then. |
| `linux.yml` | push to `master`, PR, merge group, release | Jobs: Linux build (`make`, `unit_test`, `e2e_test`, `board_only`, clang-tidy informational and changed-files blocking, clang-format, install smoke), UI-free build, hardened build (`HARDEN=1`), a compile-only release-flag build (`KONCPC_RELEASE_BUILD=1` with libcurl, so the updater compiles on every PR; not on release events), and on `master` pushes the `latest` tag. On a release it builds the source tarball (`make distrib`) and attaches it. |
| `macos.yml` | push to `master`, PR, merge group, release | macOS build, `unit_test`, `e2e_test`, `board_only`, `macos_bundle`, disk-image smoke test, a release-flag compile of `src/updater_sparkle.mm` alone after `scripts/fetch-sparkle.sh` (not on release), hardened unit suite (not on release), UI-free job. **Release only:** import certificate, sign with Developer ID (`tools/macos_sign_bundle.sh`: inside out, no `--deep`), build DMG, smoke test it, notarize, staple, publish to the `latest` or `v*` release. |
| `msvc.yml` | push to `master`, PR, merge group, release | CMake/vcpkg build matrix (x64, Win32, ARM64 by Release/Debug) with tests, Windows zip packaging, a compile-only `-DKONCPC_RELEASE_BUILD=ON` build of `koncepcja` on the x64-Release leg (the updater and WinHTTP fetcher; not on release), a zip smoke test, and a UI-free job. **Release only:** `windows-publish` (tag must start with `v`) attaches the zips that passed the smoke test. |
| `linux-packages.yml` | release, manual, PR touching packaging files | Builds `.deb` and AppImage (x86_64 and arm64) in an `ubuntu:22.04` container, smoke-tests each on every distribution INSTALL.md promises. **Release only:** the `publish` job attaches them. |
| `coverage.yml` | push to `master`/`develop`/`feature/**`, PR, merge group | "Coverage Report" job with a 30 minute cap. |
| `dco.yml` | `pull_request_target`, `issue_comment` | Posts the commit status `DCO` using `.github/scripts/dco-check.js`. |
| `pr-title-lint.yml` | PR opened/edited/reopened/synchronize | "Validate PR title": Conventional Commits check, because PRs are squash-merged and the title becomes the commit that release-please reads. |
| `release-please.yml` | push to `master`, manual | Opens or updates the release PR (version file plus changelog) when something releasable landed; merging it creates the `vX.Y.Z` tag and the GitHub release. |
| `pr-review.yml` | `review` label on a PR, manual | Runs a code review of the PR and posts one comment. Not run on pushes; fork PRs are skipped. |
| `shader-blobs.yml` | PR and non-`master` push touching `src/shaders/*.hlsl|*.glsl` or `scripts/blob_to_header.py` | Compiles shaders (DXBC on Windows, SPIR-V on Linux) and commits the regenerated headers back to the PR branch. Skips commits whose message starts with `chore(shaders):`, which stops it re-triggering itself. |
| `pages.yml` | push to `master` touching `manual/**`, manual | Builds the manual and homepage into `manual/site/` and deploys to GitHub Pages. |
| `check-notarization.yml` | manual | Lists recent notarization submissions or shows one by id (macOS runner, Apple secrets). |

## For AI Agents
### Working In This Directory
- **Runner images are pinned, never `*-latest`**: `ubuntu-26.04`, `macos-26`, `windows-2022` for the main jobs. Exceptions are deliberate: `linux-packages.yml` runs on `ubuntu-24.04` / `ubuntu-24.04-arm` (inside an `ubuntu:22.04` container, the oldest supported base), and the Windows zip smoke test also uses `windows-11-arm`. Move to a newer image in its own PR with CI green; when `ubuntu-latest` moved from 24.04 to 26.04 it broke `master` with no code change.
- The `release` trigger is `types: [published]`. For releases to start the platform workflows, release-please must publish with a personal access token (`RELEASE_PLEASE_TOKEN`), not the default `GITHUB_TOKEN`; the workflow deliberately has no fallback.
- The PR title types in `pr-title-lint.yml` must match `changelog-sections` in `release-please-config.json`.
- `dco.yml` uses `pull_request_target`, which is safe only because it never checks out or runs PR code. Keep it that way. The same holds for `pr-review.yml`'s base-commit checkout.
- `merge_group` triggers must stay on every workflow that has a required check, or merge-queue entries time out.
- Documented (not enforced by the workflow files) merge gates: add "DCO" and "Validate PR title" to the required checks in the repository ruleset if they should block.

### Testing Requirements
Push the change on a branch and read the run. `make` targets that a workflow calls can be run locally first (for example `make clang-format`, `make clang-tidy-changed BASE=origin/master`, `make board_only`).

### Common Patterns
- Jobs call `./.github/actions/linux-setup` or `macos-setup` right after checkout and give each job kind its own `ccache-key`.
- clang-tidy and clang-format are installed with `pip install clang-tidy==22.1.8` / `clang-format==22.1.8`; `.clang-tidy` needs the 19+ key `ExcludeHeaderFilterRegex`, so the runner's apt version does not work.
- macOS e2e needs `E2E_TEST_TIMEOUT: '600'` because the KCPC group's cold-boot scripts take about 350 s on shared runners.

## Dependencies
### Internal
`../actions/`, `../scripts/`, `../review/`, `makefile`, `CMakeLists.txt` (MSVC), `debian/`, `scripts/appimage/`, `tools/`, `test/integrated/` (`linux_package_smoke.sh`, `macos_package_smoke.sh`, `test_make_install.sh`, `headless_smoke.py`, `package_smoke.py`), `release-please-config.json`.

### External
GitHub-hosted runners, vcpkg (MSVC), Apple notarization service, GitHub Pages.

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
