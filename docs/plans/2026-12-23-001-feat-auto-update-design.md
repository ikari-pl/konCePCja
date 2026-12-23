# Auto-update: tell every user about a new release, update macOS in place

**Status:** design, awaiting approval · **Date:** 2026-12-23 · **Bead:** to be filed

## 1. Why

konCePCja has users, and it ships often: sometimes several releases in a
day, sometimes days apart. Today a user only learns about a new version by
checking the releases page. The goal is that **users find out about a new
release without checking for it**. On macOS they should also be able to
install it in one click.

The phase built now is "A". The target is "C": every platform that can update
itself does so in place, and all of them use one feed. Phase A must not do
anything that phase C would have to undo.

## 2. Goals, non-goals, anti-goals

**Goals**
- Every desktop GUI build (macOS, Windows, Linux AppImage, Linux .deb) finds
  out about a newer release by itself and tells the user.
- macOS: Sparkle 2 downloads, verifies, installs and relaunches.
- One update feed (`appcast.xml`, Sparkle's format), produced by CI at
  release time, read by every platform. Phase C's WinSparkle and the
  AppImage updater read the same feed.
- A check never blocks, slows or crashes emulation.

**Non-goals (phase A)**
- In-place updates on Windows or Linux. Those are phase C (§8).
- Updating the `.deb` from inside the app. The package manager owns those
  files, now and in phase C.
- Delta updates, beta or nightly channels.

**Anti-goals (failure even if it technically works)**
- **Nagging.** With several releases a day, a prompt per release is spam.
  Checks are quiet (no prompt, only the notice), one notice covers every
  release since the installed one, and there is a "Skip this version"
  button. **Schedule (owner's call, 2026-12-23):** one check at each launch,
  then two more that day, evenly spaced between the launch check and local
  midnight; a session still running at midnight starts the next day the
  same way (see §5.3).
- **Any network traffic from scripted, headless or test runs.** That includes
  `-H`, `-E`, `-B`, `KONCPC_NO_DIALOGS=1`, the e2e suite and CI.
- **A notice that interrupts.** No modal window over the emulator in the
  middle of a game on Windows or Linux. On macOS, Sparkle's own window shows
  only after a scheduled check, never mid-session.
- **Dev builds offering to "update" themselves to a release.**

## 3. Constraints found in the tree

- **What counts as a release build.** Every build gets a real `X.Y.Z`:
  the Makefile reads `KONCPC_VERSION` from `.release-please-manifest.json`,
  so the version alone cannot tell a dev build from a release. **Decision
  (builder check):** a new `KONCPC_RELEASE_BUILD=1` is set only by the
  release jobs of `macos.yml`, `msvc.yml` and `linux-packages.yml`, and it
  compiles the updater in. Every other build has no updater at all: local,
  PR, e2e, and builds that outside packagers make from the source tarball.
  On macOS the `SU*` keys are stamped into `Info.plist` only by the release
  job, so a local `make macos_bundle` produces a bundle Sparkle cannot
  update.
- **`resources/Info.plist`** has no `CFBundleShortVersionString`, and its
  `CFBundleVersion` is hard-coded to `1.0`. Sparkle compares
  `CFBundleVersion`, so `macos_bundle` must stamp both from `VERSION`.
- **macOS signing.** The release job in `macos.yml` signs with Developer ID
  (`SIGN_MACOS … --deep`), notarizes and staples the DMG. Sparkle 2's XPC
  services and the `Autoupdate`/`Updater.app` helpers must be signed inside
  out (Sparkle's documented order), not with `--deep`.
  `tools/macos_bundle_libs.sh` rewrites library paths and must leave
  `Sparkle.framework` alone. `macos_package_smoke.sh` must still pass with
  Homebrew hidden.
- **Releases.** release-please creates `vX.Y.Z` releases. Each platform
  workflow (`macos.yml`, `msvc.yml`, `linux-packages.yml`) attaches its own
  assets on `release: published`. There is also a rolling `latest` tag that
  must never appear in the feed.
- **HTTPS.** libcurl is optional and used only for M4. Windows builds leave
  it out. A notice-only check must not add a hard dependency on Linux, and
  must not pull libcurl into Windows.
- **Threads.** Never block the render thread or the Z80 thread. Network work
  runs on its own thread and hands its result over the way the rest of the
  UI receives cross-thread state.

## 4. Approaches considered

| | What | Trade-off |
|---|---|---|
| **A (chosen now)** | Sparkle on macOS; on Windows and Linux the app reads the same appcast on the schedule of §5.3 and shows a notice in the topbar that links to the release | Every user is notified. Only Mac users get one-click installs. Moderate work |
| B | Notice only, everywhere (no Sparkle) | Least work, but Mac users still install by hand |
| C (target) | Sparkle + WinSparkle with a new Windows installer + AppImage update info | Every platform updates itself in place, but this is three projects |

The user picked A as the first step, with C as the target. A is the subset
of C that notifies everyone, and it puts the shared feed in place.

## 5. Design (phase A)

### 5.1 The feed

- **The feed sits at one fixed address that CI updates only when it is
  good. It never sits on the release itself.** `releases/latest/download/…`
  was rejected (builder check): release-please marks a release Latest
  before any assets exist, so that URL would return 404 during every macOS
  build, and indefinitely if that job failed. That would silence the notice
  on every platform. The address is baked into every shipped binary, so it
  is chosen once and never changes: **`https://koncepcja.link/appcast.xml`**.
  The owner holds the domain (OVH). The whole Pages site moves to it: an apex
  `A` record to GitHub Pages plus `www` as a `CNAME` to `ikari-pl.github.io`,
  and the custom domain set in the repo's Pages settings. GitHub redirects the
  old github.io addresses. The owner makes the DNS change. The feed job
  publishes `appcast.xml` into the Pages site, so the Pages build has to
  include the last good feed even when it was triggered by a `manual/**` push
  (builder's call: commit the feed, or fetch it during the site build).
- **How it is assembled:** the macOS release job uploads a small signature
  asset (`konCePCja.dmg.edsig`) **only after** notarization and stapling
  succeed. Notarization is `continue-on-error` today. A separate feed job
  builds `appcast.xml` from the GitHub releases API and lists only releases
  whose signature asset exists. A release whose macOS job failed is left
  out of the feed and is never offered half-finished. When the checker gets
  a 404 or a network error, it means "no update known". Settings shows
  "couldn't check" and the time of the error.
- **Contents:** the newest release, plus enough recent ones that release
  notes for several skipped versions can be shown. Builder's call: about
  the last 10 `v*` releases, built from the GitHub releases API. Each item
  has the version, the date, a release-notes link (the GitHub release
  page), `sparkle:minimumSystemVersion`, and:
  - a **macOS enclosure**: the stapled `konCePCja.dmg` as it ships today,
    with `sparkle:edSignature` and `length`, and `sparkle:os="macos"`.
    `koncepcja-macos.zip` is unusable, because it holds a bare binary, not
    the signed `.app`. The DMG means no new asset and no second
    notarization;
  - **no enclosure for other platforms in phase A.** The non-Mac notice uses
    the item's version and `<link>` (the release page). Phase C adds
    `sparkle:os="windows"` enclosures for WinSparkle and an AppImage entry,
    without changing what the existing parsers rely on.
- **Signing.** Sparkle EdDSA. The private key is a repo secret
  (`SPARKLE_ED_PRIVATE_KEY`). The public key goes into `Info.plist` as
  `SUPublicEDKey`. The key is generated once with Sparkle's `generate_keys`.
  The owner sets the secret, and a copy of the private key is kept outside
  the repo (in Bitwarden): losing it means no Mac user can ever update again.
- **Asset timing:** in phase A the feed job runs when the macOS job
  finishes. The Windows and Linux assets may land a few minutes later. A
  non-Mac user who clicks *Download* in that window sees the release page
  before their zip is attached. That is acceptable in phase A. In phase C
  the feed job waits for every platform's assets (§8).

### 5.2 macOS: Sparkle 2

- Embed `Sparkle.framework` (pinned 2.x, fetched by checksum in the same way
  `vendor/` fetches its other dependencies, builder's call) in
  `Contents/Frameworks`.
- `src/macos_updater.mm` (Objective-C++) owns an
  `SPUStandardUpdaterController`. The rest of the program sees a tiny C++
  seam in `src/updater.h` (§5.4), not Sparkle.
- Native macOS menu (`macos_menu.mm`): **konCePCja ▸ Check for Updates…**
- `Info.plist`: `SUFeedURL`, `SUPublicEDKey`, `SUScheduledCheckInterval =
  604800` (Sparkle's own timer is only a backstop: the app's day schedule,
  §5.3, calls `checkForUpdatesInBackground` at each slot while automatic
  checks are on), `SUEnableAutomaticChecks` left unset. Sparkle then asks once, on
  the second launch, whether to check automatically. **My call:** that is
  the conventional, polite default for something that contacts the network.
  The setting lives in Sparkle's defaults, and Settings shows the same
  checkbox (§5.4).
- Sparkle's own UI handles the rest: release notes, "Skip This Version",
  "Remind Me Later", install on quit, relaunch.
- **Quit path:** Sparkle installs on quit or relaunch. That quit must go
  through the program's normal quit (`quitLosesWrites()` /
  `koncpc_quit_unsaved_message()`), so unsaved disc images are offered for
  saving, never lost.

### 5.3 Windows and Linux: the notice

- **Checker** (`src/update_check.{h,cpp}`): it runs on its own thread at
  each launch, 30 s after startup so it never competes with boot, and then
  twice more that day, at one third and two thirds of the time left between
  the launch check and local midnight. A slot closer than 30 min to the
  previous check (also across midnight), or past midnight, is dropped (a launch at 23:50 gets one
  check). Still running at midnight: the new day begins with a check at
  midnight and two more at its thirds (≈08:00, ≈16:00). A failed check does
  not retry early; it waits for the next slot. The same schedule drives
  Sparkle on macOS. It fetches the appcast, takes the newest
  `<item>` whose version is greater than the running version (numeric
  `X.Y.Z` comparison) and newer than the skipped version (a skip hides
  that version and every older one), and publishes
  `{version, link, notes link}` for the UI to read.
- **HTTP:** WinHTTP on Windows (part of the system; no new DLL). On Linux,
  libcurl when the build has it (`HAS_LIBCURL`). Without libcurl the checker
  is compiled out, and the Settings row says "not available in this build".
  Builder's call whether the AppImage and `.deb` builds should then require
  libcurl. Both currently link it if the build host has it.
- **Parsing:** only the few appcast fields used (item, `sparkle:version` /
  `sparkle:shortVersionString`, `link`, `sparkle:releaseNotesLink`).
  Built as a pure, unit-tested function over a string, not a full XML
  library. It rejects anything malformed or oversized (cap the response,
  e.g. 256 KiB).
- **Notice:** one line in the topbar, unobtrusive and dismissible:

  ```
  konCePCja 6.11.2 is available — What's new · Download · Skip this version · ✕
  ```

  *Download* and *What's new* open the release page in the browser
  (`SDL_OpenURL`). *Skip* stores the version. *✕* hides the notice until the
  next launch. For `.deb` installs the *Download* text says so: "Download
  the .deb". The build knows it was packaged as a `.deb` from a
  packaging-time define.
- **Command palette:** "Check for updates now".

### 5.4 Shared pieces

- **`src/updater.h`**: one seam, two back ends (Sparkle on macOS, the
  checker elsewhere). `updater_start()`, `updater_check_now()`,
  `updater_set_automatic(bool)`, `updater_status()` (for the UI and IPC).
  Phase C adds back ends behind the same seam.
- **Config:** `[updates] check=` 0/1, with unset meaning "not asked yet",
  plus `skipped=`, a version string, and `last_check=`, a time. On macOS,
  Sparkle's defaults are the source of truth and the config mirrors them,
  so there is one checkbox, not two.
- **First run on Windows and Linux:** to match macOS, ask once, on the
  second launch, with a small non-modal prompt: "Check for new versions
  automatically? Yes / No". This is my call, for the same reason as on
  macOS.
- **Settings ▸ System:** a "Check for updates automatically" checkbox, a
  "Check now" button, and the last-check time and result.
- **IPC:** `update status`, which reports enabled, the current version, the
  latest version seen and the last-check time, and `update check`, which
  asks for a check. Both work over IPC like every other user action. Under
  `-H` they answer `ERR 409 updates-off`.
- **Hard off-switches:** not a release version; `-H`, `-E`, `-B`, `-a
  KONCPC_EXIT`; `KONCPC_NO_DIALOGS=1`; `--connect` frontends (the core is
  someone else's); and a new `KONCPC_NO_UPDATE_CHECK=1` for packagers. The
  UI-free build compiles all of it out.

## 6. Testing

- **Unit:** appcast parsing (good, malformed, huge, `latest` tag item,
  prerelease), version comparison (6.9.1 < 6.10.0), skip logic, the
  off-switch matrix, and the 24 h throttle with an injected clock.
- **Checker against a local feed:** a test HTTP server (or `file://` in
  test builds) serves a fixture appcast. No test touches the internet.
- **macOS:** extend `macos_package_smoke.sh` to check that `Sparkle.framework`
  is present and correctly signed (`codesign --verify --deep --strict`), and
  that `Info.plist` holds a real version, the feed URL and the public key.
- **End to end, once by hand before the first release that carries it:**
  install build N, publish N+1 with a feed (a throwaway prerelease feed URL
  set via a defaults override), and watch Sparkle update and relaunch. On
  Windows and Linux, watch the notice appear.
- **The first real release with Sparkle cannot update anyone.** Users get
  Sparkle only by installing that release. Updates start with the release
  after it. Say so in its release notes.

## 7. Risks

- **Losing the EdDSA private key** strands every Mac install. Back it up
  in Bitwarden.
- **Sparkle signing order and notarization** are the most likely CI
  failure. `check-notarization.yml` exists; run the release path on a test
  tag first.
- **Feed published before the Windows and Linux assets** (§5.1). This is a
  short window, and phase C closes it.
- **The domain must not lapse.** `koncepcja.link` expires on 2027-03-22.
  Auto-renew must be on, or every install stops seeing updates.
- **The feed address is permanent.** A wrong choice can only be fixed by a
  release that moves it, and installs that never take that release keep
  reading the old address forever.
- **GitHub rate limits:** clients only fetch a static file. Only the feed
  job calls the REST API, with its own token.

## 8. Phase C, later, one platform at a time on the same feed

1. **Feed job:** make it wait for every platform's assets, not only the
   macOS signature.
2. **Windows:** an installer (Inno Setup or MSIX, decide then), plus
   WinSparkle reading `sparkle:os="windows"` enclosures. The notice back end
   is replaced behind `updater.h`. Zip users keep the notice.
3. **AppImage:** embed update information (zsync against the release
   assets) and offer an in-app "Update" that runs `appimageupdatetool` or
   its library. `.deb` stays notice-only, or moves to an apt repository,
   which would be its own project.

## 9. Left to the builder

The exact Sparkle version and how it is fetched; zip vs DMG as the
enclosure; how many items the feed holds; the startup delay; the exact
topbar styling; how the `.deb` define is plumbed; how the feed job is triggered; and whether Linux
packages should require libcurl.
