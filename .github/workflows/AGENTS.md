# workflows

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-23

## Purpose
The GitHub Actions workflows. They build and test on Linux, macOS and Windows, package the releases, enforce commit and PR-title rules, and automate releases and the optional AI-assisted PR review.

## Key Files
| File | Trigger | What it does / gates |
|------|---------|----------------------|
| `ci-changes.yml` | `workflow_call` only | Reusable "Classify changes" job. Output `code` is `'false'` when only documentation changed; callers skip their build jobs then. |
| `linux.yml` | push to `master`, PR, merge group, release | Jobs: Linux build (`make all distrib`, the unit suite through `scripts/unit-test-shards.sh`, `e2e_test`, every render style on a software Vulkan driver, `board_only`, clang-tidy informational and changed-files blocking, clang-format, install smoke), UI-free build, hardened build (`HARDEN=1`) and sanitizer build (`SANITIZE=address,undefined`), each with the unit suite, a compile-only release-flag build (`KONCPC_RELEASE_BUILD=1` with libcurl, so the updater compiles on every PR; not on release events). On a release it builds the source tarball (`make distrib`); the `linux-publish` job attaches it. |
| `macos.yml` | push to `master`, PR, merge group, release | macOS build, the unit suite (sharded) and `e2e_test` (neither on a release: the push of the same commit to `master` runs them), `board_only`, `macos_bundle`, smoke tests of the disk image and of `koncepcja-macos.zip`, a release-flag compile of `src/updater_sparkle.mm` alone after `scripts/fetch-sparkle.sh` (not on release), hardened unit suite (not on release), UI-free job. **Release only:** for a `v*` tag the bundle is rebuilt with `KONCPC_RELEASE_BUILD=1` in `obj/macos-release` (Sparkle fetched, `SPARKLE_PUBLIC_KEY` from the repo variable; the zip stays the one built before, without the updater), then import certificate, sign the app and the zip's contents with Developer ID (`tools/macos_sign_bundle.sh`: inside out, no `--deep`), build DMG, smoke test both, notarize both and staple the DMG (`tools/macos_notarize.sh`; when it fails the job fails and nothing is published), hand the files to the `macos-publish` job, which attaches them to the `latest` or `v*` release. For a `v*` tag, Sparkle's `sign_update` signs the DMG (private key `SPARKLE_ED_PRIVATE_KEY` on stdin), the signature is verified against `SPARKLE_PUBLIC_KEY` with OpenSSL, and `konCePCja.dmg.edsig` is uploaded last. |
| `msvc.yml` | push to `master`, PR, merge group, release | CMake/vcpkg build matrix (x64, Win32, ARM64 by Release/Debug) with tests, Windows zip packaging, a `-DKONCPC_RELEASE_BUILD=ON` build of `koncepcja` in `build-release-flag` (all Release legs build a WinSparkle installer after the portable ZIP is sealed), a zip smoke test, and a UI-free job. Tests always run the `build/` test_runner, without the flag, and not on a release. `WITH_JPEG` is on in the shipped builds, for AVI recording. **Release only:** `windows-publish` (tag must start with `v`) publishes the three installers, their verified signatures from `windows-sign`, then the portable ZIPs after smoke tests. |
| `linux-packages.yml` | release, manual, PR touching packaging files | Builds `.deb` and AppImage (x86_64 and arm64) in an `ubuntu:22.04` container, smoke-tests each on every distribution INSTALL.md promises. For a `v*` release the build job sets `KONCPC_RELEASE_BUILD=1` (`debian/rules` and the AppImage script's `make` pass it on), so the packages carry the updater. **Release only:** the `publish` job attaches them. |
| `coverage.yml` | push to `master`/`develop`/`feature/**`, PR, merge group | "Coverage Report" job with a 45 minute cap; it runs the unit suite in parallel through `scripts/unit-test-shards.sh`. |
| `dco.yml` | `pull_request_target`, `issue_comment` (people's comments only) | Posts the commit status `DCO` using `.github/scripts/dco-check.js`. |
| `pr-title-lint.yml` | PR opened/edited/reopened/synchronize | "Validate PR title": Conventional Commits check, because PRs are squash-merged and the title becomes the commit that release-please reads. |
| `release-please.yml` | push to `master`, manual | Opens or updates the release PR (version file plus changelog) when something releasable landed; merging it creates the `vX.Y.Z` tag and the GitHub release. |
| `pr-review.yml` | `review` label on a PR, manual | Runs a code review of the PR and posts one comment. Not run on pushes; fork PRs are skipped. |
| `shader-blobs.yml` | PR and non-`master` push touching `src/shaders/*.hlsl|*.glsl` or `scripts/blob_to_header.py` | Compiles shaders (DXBC on Windows, SPIR-V on Linux) and commits the regenerated headers back to the PR branch. Skips commits whose message starts with `chore(shaders):`, which stops it re-triggering itself. |
| `pages.yml` | push to `master` touching `manual/**`, `tools/make_appcast.py` or itself; manual; `workflow_run` of "MacOS build", "MSVC build" or "Linux packages" | Builds the manual and homepage into `manual/site/`, adds the update feed `appcast.xml` (`tools/make_appcast.py` over the releases API and each release's `konCePCja.dmg.edsig`, read-only token), and deploys to GitHub Pages at `https://koncepcja.link/` (`manual/web/CNAME`). The `workflow_run` trigger builds only for a successful run whose event was `release`, and filters out releases missing any platform download or the Mac signature. The same deployment publishes both architecture-specific AppImage controls from that feed’s newest complete release. Other runs get a concurrency group of their own so they cannot cancel a deployment. |
| `check-notarization.yml` | manual | Lists recent notarization submissions or shows one by id (macOS runner, Apple secrets). |

## For AI Agents
### Working In This Directory
- **Runner images are pinned, never `*-latest`**: `ubuntu-26.04`, `macos-26`, `windows-2022` for the main jobs. Exceptions are deliberate: `linux-packages.yml` runs on `ubuntu-24.04` / `ubuntu-24.04-arm` (inside an `ubuntu:22.04` container, the oldest supported base), and the Windows zip smoke test also uses `windows-11-arm`. Move to a newer image in its own PR with CI green; when `ubuntu-latest` moved from 24.04 to 26.04 it broke `master` with no code change.
- The `release` trigger is `types: [published]`. For releases to start the platform workflows, release-please must publish with a personal access token (`RELEASE_PLEASE_TOKEN`), not the default `GITHUB_TOKEN`; the workflow deliberately has no fallback.
- The PR title types in `pr-title-lint.yml` must match `changelog-sections` in `release-please-config.json`.
- `dco.yml` uses `pull_request_target`, which is safe only because it never checks out or runs PR code. Keep it that way. The same holds for `pr-review.yml`'s base-commit checkout.
- `merge_group` triggers must stay on every workflow that has a required check, or merge-queue entries time out.
- **The update feed must never list a release before its `konCePCja.dmg.edsig` exists.** That is why `pages.yml` follows the completion of every platform release workflow and checks all Windows and Linux downloads, not `release: published` (which fires before any asset is attached), and why the `.edsig` upload is the last step of `macos-publish`, after the DMG's. The private key reaches `sign_update` only on stdin; never echo it, pass it as an argument, write it to a file or import it into a keychain.
- Third-party actions are pinned to a full commit SHA with the version in a comment; `actions/*` stay on their major tag. To update one, look the new SHA up with `gh api repos/<owner>/<repo>/commits/<tag> -q .sha`.
- The build workflows run with `contents: read`. Only a job that attaches files to a release (`linux-publish`, `macos-publish`, `windows-publish`, `publish`) asks for `contents: write`, and it runs nothing from the build.
- `linux.yml`, `macos.yml`, `msvc.yml` and `coverage.yml` cancel a pull request's older run when a newer push arrives, and no other run.
- `KONCPC_RELEASE_BUILD` is set only for `v*` release builds; every PR or push build has no updater (compile-only release-flag checks aside).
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
