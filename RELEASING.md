# The version lives in exactly one file

`.release-please-manifest.json` is the **only** source of truth for the version:

```json
{
  ".": "6.1.0"
}
```

Everything else derives from it — do not hand-edit a version anywhere else:

| Consumer | How it reads the version |
|---|---|
| `makefile` | `KONCPC_VERSION` (sed over the manifest) → `-DKONCPC_VERSION_STRING` |
| `makefile` | `VERSION` (archive/.deb/.dmg names) defaults to the same value |
| `CMakeLists.txt` | `string(REGEX MATCH ...)` over the manifest → `project(... VERSION)` → CPack |
| `vcpkg.json` | `version-string`, bumped by release-please via `extra-files` |

`test/version_source_test.cpp` fails the build if the version compiled into the
binary, or `vcpkg.json`, disagrees with the manifest. This is not ceremony: a
top-level `VERSION` file used to hold this role, release-please never updated
it, and it silently sat at `5.10.0` while shipped releases were at `6.1.0` — so
every v6 binary misreported its own version. If that test fails, fix the
parser or the manifest; never "fix" it by editing a second file to match.

# Creating a new release

Releases are cut by release-please, not by hand. Merge conventional commits to
`master`; release-please opens a release PR that bumps
`.release-please-manifest.json` (and `vcpkg.json`) and updates the changelog.
Merging that PR tags the release.

To force a specific version, put `Release-As: X.Y.Z` in a commit message.

GitHub Actions then builds and packages for Linux, macOS (with notarization) and
Windows (MSVC) automatically on tag push. The release artifacts appear on the
GitHub Releases page.

## What a vX.Y.Z release produces

Each platform workflow attaches its own files when the release is published.
For a `vX.Y.Z` tag (not the rolling `latest`) they are release builds:
`KONCPC_RELEASE_BUILD=1` (`-DKONCPC_RELEASE_BUILD=ON` on Windows) compiles the
updater in. Any other build, local or from the source tarball, has none.

| Workflow | Files on the release |
|----------|----------------------|
| `macos.yml` | `konCePCja.dmg` (the app with Sparkle 2 embedded, signed with Developer ID, notarized, stapled), `koncepcja-macos.zip` (the bare binary, no updater), and `konCePCja.dmg.edsig` |
| `msvc.yml` | `koncepcja-windows-{x64,Win32,ARM64}.zip`, each only after its smoke test passed |
| `linux-packages.yml` | `koncepcja_X.Y.Z-1_{amd64,arm64}.deb` and `konCePCja-X.Y.Z-{x86_64,aarch64}.AppImage` |
| `linux.yml` | the source tarball |

`konCePCja.dmg.edsig` is the update signature of the DMG exactly as it ships:
one line, `sparkle:edSignature="…" length="…" sparkle:minimumSystemVersion="…"`,
written by Sparkle's `sign_update` after stapling succeeds and checked against
the public key the app carries. A release whose notarization or stapling
failed gets no `.edsig`.

### The update feed

Every installed release build reads the feed at the address in
`update::kFeedUrl` (`src/update_core.h`; the address is permanent). When
the macOS workflow's release run concludes with success, `pages.yml`
rebuilds the site and the feed: `tools/make_appcast.py` lists the newest ten `vX.Y.Z` releases that
are neither drafts nor prereleases and have a valid `.edsig` matching their
DMG. A release without one is left out, so a half-finished release is never
offered. Windows and Linux users get a notice that links to the release
page; the zip, `.deb` and AppImage may be attached a few minutes after the
feed lists the release.

The feed entry appears only when the whole MacOS run concludes with success,
not when the `.edsig` is uploaded. If a job of that run fails after the
upload (the UI-free job, say), the release stays out of the feed until you
re-run the failed jobs, or run `pages.yml` by hand (Actions ▸ "Deploy manual
& homepage to GitHub Pages" ▸ Run workflow); either rebuilds the feed from
what is attached.

Before re-running the macOS release job, delete the release's old
`konCePCja.dmg.edsig` asset. The re-run builds and signs a new DMG, and the
old signature does not match it. Either way it fails safe: the feed leaves
out a release whose `.edsig` length does not match the DMG, and Sparkle
refuses a signature that does not verify.

Repository settings the pipeline needs, once:

- secret `SPARKLE_ED_PRIVATE_KEY`: the EdDSA private key (from
  `generate_keys -x`; a copy is kept outside the repository, losing it means
  no Mac can update again);
- variable `SPARKLE_PUBLIC_KEY`: its public key (`generate_keys -p`);
- Pages: source "GitHub Actions", custom domain `koncepcja.link`, HTTPS
  enforced (`manual/web/CNAME` names the same domain).

The first release that carries the updater cannot update anyone; updates
start with the release after it. Say so in its release notes.

# Creating a minor release

Create a branch from the existing tag:

```
$ git checkout -b vX.Y vX.Y.Z
```

Apply fixes, then tag and push:

```
$ git tag vX.Y.Z
$ git push --tags
```

Verify the GitHub Actions workflows complete successfully on the release page.
