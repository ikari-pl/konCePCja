# Auto-update (phase A) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Every release build learns of a newer konCePCja release by itself. On macOS, Sparkle 2 installs it. On Windows and Linux, a topbar notice links to it.

**Architecture:** A pure, unit-tested core (`update_core`) does version parsing, appcast parsing, gating and throttling. A checker thread (`update_check`) fetches the feed through an injectable fetch function: WinHTTP, libcurl, or a test fake. One seam (`updater.h`) hides the two back ends (Sparkle on macOS, the checker elsewhere) from the UI, IPC and the main loop. CI signs the DMG, and the Pages build generates `appcast.xml` from the releases API on every deploy.

**Tech Stack:** C++17, Dear ImGui, Objective-C++ (Sparkle 2.x), WinHTTP, libcurl, GoogleTest, Python 3 (feed generator), GitHub Actions.

**Spec:** `docs/plans/2026-12-23-001-feat-auto-update-design.md`

## Global Constraints

- Feed URL, compiled in and in `Info.plist`: `https://koncepcja.link/appcast.xml`. It never changes.
- The updater exists only when the build has `KONCPC_RELEASE_BUILD=1`. That sets `-DKONCPC_UPDATER`, and only the release jobs of `macos.yml`, `msvc.yml` and `linux-packages.yml` set it. The UI-free build (`KONCPC_MODERN_UI=0`) never compiles it in.
- Hard off, even in a release build: `g_headless`, `-E`, `-B`, `-a KONCPC_EXIT`, `KONCPC_NO_DIALOGS=1`, `--connect`, `KONCPC_NO_UPDATE_CHECK=1`.
- Automatic check schedule (owner, 2026-12-23): one check 30 s after each launch, then two more that day at S + (M−S)/3 and S + 2(M−S)/3 (S = launch-check time, M = next local midnight). Running across midnight: the new day starts with a check at midnight, then its thirds. A slot less than 1800 s after the previous check, or past M, is dropped. A failed check waits for the next slot. Same schedule on macOS (drives Sparkle's `checkForUpdatesInBackground`).
- Consent is asked once, on the second launch. Until the user answers "yes", nothing is fetched automatically. "Check now" always works, and does not count as consent.
- The feed response is capped at 256 KiB, and a fetch times out after 15 s.
- Feed and release-page links are opened only when they start with `https://github.com/ikari-pl/konCePCja/` or `https://koncepcja.link/`.
- No test reaches the internet.
- Config section `[updates]`: `check` (-1 = not asked, 0, 1), `skipped` (version string, or empty), `last_check` (unix seconds), `launches` (int).
- Notice copy: `konCePCja {ver} is available — What's new · Download · Skip this version · ✕`. For a `.deb` build, *Download* reads `Download the .deb`.
- clang-format 22.1.8 (Google style) applies to changed lines. `make clang-tidy-changed BASE=origin/master` must be clean.

## Review Focus

1. **Wall clock set backwards, or a saved `last_check` in the future:** the schedule ignores `last_check`, so checks still happen, and a failing check never loops. → Task 3 `FutureLastCheckDoesNotRefetchInALoop`.
2. **Captive portal or HTML error page with HTTP 200:** it parses to no items. The result is "couldn't check", with no offer and no crash. → Task 1 `HtmlPageIsNotAFeed`, Task 3 `PortalPageReportsCouldNotCheck`.
3. **A feed link pointing elsewhere** (`http://`, a foreign host, `javascript:`): it is never opened. The release-page URL built from the version is used instead. → Task 1 `ForeignLinkFallsBackToReleasePage`.
4. **A skipped version superseded by a newer one** (skipped 6.11.0, feed has 6.11.1): 6.11.1 is offered. → Task 1 `NewerThanSkippedIsOffered`.
5. **Quit while a fetch hangs:** `stop()` returns promptly. The fetch has its own timeout, and the thread is joined after the cancel flag is set. → Task 3 `StopDoesNotWaitForHungFetch`.

---

### Task 1: Pure update core

**Files:**
- Create: `src/update_core.h`, `src/update_core.cpp`
- Test: `test/update_core_test.cpp`

**Interfaces:**
- Produces (namespace `update`):
  - `struct Version { int major = 0, minor = 0, patch = 0; };` with `operator<`, `operator==` and `std::string to_string() const` (gives `"6.10.0"`).
  - `std::optional<Version> parse_version(std::string_view s)`: accepts `6.10.0` and `v6.10.0`. Rejects anything else, including `latest`, `6.10`, `6.10.0-rc1` and surrounding whitespace.
  - `struct FeedItem { Version version; std::string link; std::string notes_link; };`
  - `std::vector<FeedItem> parse_appcast(std::string_view xml)`: reads each `<item>`'s `sparkle:shortVersionString` (falling back to `sparkle:version`), `<link>` and `sparkle:releaseNotesLink`. It skips items without a valid version. Input over `kMaxFeedBytes`, or input that is not an RSS document, gives an empty vector.
  - `std::optional<FeedItem> newest_offer(const std::vector<FeedItem>&, const Version& running, const std::optional<Version>& skipped)`: the greatest version above `running` and above `skipped` (a skip hides that version and every older one; changed in Task 3).
  - `std::string safe_link(const std::string& link, const Version& v)`: returns `link` if it is on the allow list, otherwise `https://github.com/ikari-pl/konCePCja/releases/tag/v{v}`.
  - `enum class Consent : int { NotAsked = -1, No = 0, Yes = 1 };`
  - `struct Gate { bool release_build, headless, scripted_exit, no_dialogs, connect_frontend, env_no_update; };` and `bool updates_allowed(const Gate&)`.
  - Schedule (replaces `check_due`, changed 2026-12-23): `std::vector<int64_t> day_slots(int64_t start, int64_t next_midnight)` — `start` plus up to two more at the thirds of `[start, next_midnight)`, each dropped if under `kMinCheckGapSec = 1800` after the previous slot. Automatic checks still need `Consent::Yes`.
  - `bool should_ask_consent(Consent c, int launches)`: true only when `c == NotAsked && launches >= 2`.
  - `constexpr std::size_t kMaxFeedBytes = 256 * 1024; constexpr int64_t kMinCheckGapSec = 1800; constexpr int kStartupDelaySec = 30; inline constexpr const char* kFeedUrl = "https://koncepcja.link/appcast.xml";`

- [ ] **Step 1: Write the failing tests** in `test/update_core_test.cpp`, suite `UpdateCore`. Fixture strings sit inline:
  - `ParsesPlainAndVPrefixed`: `parse_version("6.10.0")` and `parse_version("v6.10.0")` both give `{6,10,0}`. `"latest"`, `"6.10"`, `"6.10.0-rc1"` and `" 6.10.0"` give `nullopt`.
  - `ComparesNumerically`: `{6,9,1} < {6,10,0}`.
  - `ParsesTwoItemFeed`: a 2-item Sparkle RSS (6.10.0, 6.9.1) gives 2 items with their versions, links and notes links.
  - `SkipsItemWithoutVersionAndLatestTag`: an item with `sparkle:shortVersionString="latest"` is dropped.
  - `HtmlPageIsNotAFeed`: `"<html><body>Login to Wi-Fi</body></html>"` gives an empty vector.
  - `OversizedFeedIsRejected`: a valid feed padded to `kMaxFeedBytes + 1` gives an empty vector.
  - `NewestAboveRunning`: with the running version 6.9.1 and items 6.9.0, 6.10.0 and 6.9.2, the offer is 6.10.0. With the running version 6.10.0 there is no offer.
  - `SkippedIsNotOffered`: skipped 6.10.0 and newest 6.10.0 → `nullopt`.
  - `NewerThanSkippedIsOffered`: skipped 6.11.0, items 6.11.0 and 6.11.1 → 6.11.1.
  - `ForeignLinkFallsBackToReleasePage`: `safe_link` on `http://github.com/ikari-pl/konCePCja/x`, `https://evil.example/`, `javascript:alert(1)` and `https://github.com/ikari-pl/konCePCjaX/` gives `https://github.com/ikari-pl/konCePCja/releases/tag/v6.11.1`. `https://koncepcja.link/notes` is kept.
  - `GateEachSwitchTurnsItOff`: a `Gate` with only `release_build = true` is allowed. Each other flag set alone (with `release_build = true`) gives false. `release_build = false` alone gives false.
  - `DaySlots`: launch 09:00:30 → three slots ending before midnight at the thirds; launch 23:50 → one slot; midnight start → 00:00, 08:00, 16:00.
  - `ConsentAskedOnSecondLaunch`: `(NotAsked, 1)` → false. `(NotAsked, 2)` → true. `(Yes, 5)` and `(No, 5)` → false.
- [ ] **Step 2:** Run `make -j$(sysctl -n hw.ncpu) ARCH=macos test_runner && ./test_runner --gtest_filter='UpdateCore*'`. Expected: the build fails, because `update_core.h` doesn't exist yet.
- [ ] **Step 3:** Implement `src/update_core.{h,cpp}`. Parse with a small tag scanner over `std::string_view` (find `<item>`…`</item>`, then attributes or child text within it), with no XML library. "Not an RSS document" means no `<rss` occurs in the first 512 bytes.
- [ ] **Step 4:** Run the same command. Expected: all `UpdateCore.*` tests PASS.
- [ ] **Step 5:** Commit `feat(update): pure version, appcast and gate logic`.

### Task 2: Release flag and `[updates]` config

**Files:**
- Modify: `Makefile` (near the `KONCPC_VERSION` block, ~line 175), `CMakeLists.txt` (an option beside `WITH_CURL`)
- Modify: `src/koncepcja.h` (add `struct UpdateSettings { int check = -1; std::string skipped; int64_t last_check = 0; int launches = 0; } updates;` to `t_CPC`, beside `binary_port_enabled`)
- Modify: `src/kon_cpc_ja.cpp` (load beside `read_flag("ipc", "binary_port_enabled", …)` at ~3735; save beside ~3953; `launches` is incremented on each GUI start, but only when `KONCPC_UPDATER` is defined)
- Test: `test/update_config_test.cpp`

**Interfaces:**
- Produces: `CPC.updates.{check, skipped, last_check, launches}`, and the macro `KONCPC_UPDATER`, defined when `KONCPC_RELEASE_BUILD=1` and `KONCPC_MODERN_UI` is not 0. CMake: `option(KONCPC_RELEASE_BUILD "Build with the updater" OFF)`.

- [ ] **Step 1:** Write `UpdateConfig.RoundTrips`. It writes a cfg containing `[updates] check=1 skipped=6.11.0 last_check=1766491200 launches=3`, loads it the way the existing config tests do (copy the pattern of the nearest existing test that loads `[ipc] binary_port_enabled`), saves, reloads, and asserts all four values. Add `UpdateConfig.DefaultsWhenAbsent`, which checks `-1`, `""`, `0`, `0`.
- [ ] **Step 2:** Run `./test_runner --gtest_filter='UpdateConfig*'`. Expected: it fails to compile.
- [ ] **Step 3:** Add the struct, load and save code, and both build flags (Makefile: `ifeq ($(KONCPC_RELEASE_BUILD),1)` → `COMMON_CFLAGS += -DKONCPC_UPDATER`, inside the modern-UI branch).
- [ ] **Step 4:** Run the tests. Expected: PASS. Also run `make ARCH=macos KONCPC_RELEASE_BUILD=1 koncepcja`, which must compile.
- [ ] **Step 5:** Commit `feat(update): [updates] config and release-build flag`.

### Task 3: Fetcher and checker thread

**Files:**
- Create: `src/update_fetch.h`, `src/update_fetch.cpp` (WinHTTP under `_WIN32`, libcurl under `HAS_LIBCURL`, otherwise `update_fetch_available() == false`)
- Create: `src/update_check.h`, `src/update_check.cpp`
- Modify: `Makefile` (Windows `LIBS += -lwinhttp`), `CMakeLists.txt` (`winhttp` beside `ws2_32 winmm`)
- Test: `test/update_check_test.cpp`

**Interfaces:**
- Consumes: Task 1's `update::*`.
- Produces:
  - `struct FetchResult { bool ok; long http_status; std::string body; std::string error; };`
  - `using FetchFn = std::function<FetchResult(const std::string& url, const std::atomic<bool>& cancel)>;`
  - `FetchResult update_fetch_https(const std::string& url, const std::atomic<bool>& cancel);` (15 s timeout, reads at most `kMaxFeedBytes + 1` bytes) and `bool update_fetch_available();`
  - `class UpdateChecker { public: UpdateChecker(FetchFn, std::function<int64_t()> now_unix, update::Version running); void start(update::Consent, int64_t last_check, std::optional<update::Version> skipped, int startup_delay_sec); void check_now(); void set_consent(update::Consent); void skip(update::Version); void stop(); UpdateStatus status() const; };`
  - `struct UpdateStatus { enum class State { Idle, Checking, UpToDate, Offer, CouldNotCheck } state; std::optional<update::FeedItem> offer; int64_t last_check; std::string error; uint64_t generation; };`. `generation` goes up on every change, so the UI can redraw only when it moves.

- [ ] **Step 1:** Write the tests, suite `UpdateChecker`. Each uses a fake `FetchFn` and a fake clock, with `startup_delay_sec = 0`:
  - `OfferFromFeed`: the fake returns a 2-item feed and the running version is 6.9.1. After `check_now()`, `status().state == Offer`, the offered version is 6.10.0, and `last_check` equals the fake clock.
  - `UpToDate`: running 6.10.0 → `UpToDate`.
  - `PortalPageReportsCouldNotCheck`: the fake returns 200 with an HTML body → `CouldNotCheck`, and `offer` is empty.
  - `NetworkErrorReportsCouldNotCheck`: the fake returns `ok=false, error="timeout"` → `CouldNotCheck` with error `"timeout"`.
  - `NoAutomaticFetchWithoutConsent`: `start(NotAsked, 0, …)` followed by waiting 200 ms → the fake is never called.
  - `AutomaticFetchWhenDue`: `start(Yes, 0, …)` → the fake is called exactly once within 1 s.
  - `SkipHidesOffer`: after an offer, `skip(6.10.0)` → `UpToDate`, and `generation` has gone up.
  - `StopDoesNotWaitForHungFetch`: the fake blocks until `cancel` is true. Measured from the start of `check_now()`, `stop()` returns within 500 ms.
  - Wait for state changes by polling `status().generation` with a deadline. Never use a bare sleep as the assertion.
- [ ] **Step 2:** Run `./test_runner --gtest_filter='UpdateChecker*'`. Expected: it fails to compile.
- [ ] **Step 3:** Implement. One worker thread waits on a condvar (for wake, check-now, stop, or the delay or interval), state is held under a mutex, and `stop()` sets cancel, notifies and joins. The real fetchers check `cancel` in their progress or read loop: the curl `XFERINFOFUNCTION`, or WinHTTP's async-free read loop between chunks with `WinHttpSetTimeouts(15000…)`.
- [ ] **Step 4:** Run the tests. Expected: PASS. Then run them 20 times (`--gtest_repeat=20`). Expected: no flakes.
- [ ] **Step 5:** Commit `feat(update): checker thread with injectable fetch`.

### Task 4: The `updater.h` seam, main-loop wiring and IPC

**Files:**
- Create: `src/updater.h`, `src/updater_generic.cpp` (`#if defined(KONCPC_UPDATER) && !defined(__APPLE__)`), `src/updater_off.cpp` (the no-op used when there is no updater)
- Modify: `src/kon_cpc_ja.cpp` (call `updater_start()` once the GUI window is up and `CPC.updates.launches` has been incremented; call `updater_stop()` in cleanup, before config save)
- Modify: `src/koncepcja_ipc_server.cpp` (`register_command("update", "CORE", "update status|check", …)`)
- Test: `test/integrated/test_update_ipc.py` (added to `run_tests.sh`), plus a gate unit test in `test/update_core_test.cpp` if the gate assembly gets a helper

**Interfaces:**
- Consumes: Tasks 1–3.
- Produces (all callable on any build, as no-ops when the updater is off):
  - `void updater_start(const update::Gate&);`, `void updater_stop();`
  - `bool updater_enabled();`: the gate passed and a back end exists.
  - `void updater_check_now();`, `void updater_set_automatic(bool);`, `void updater_skip_offer();`, `void updater_dismiss_offer();`
  - `UpdaterView updater_view();`, with `struct UpdaterView { bool enabled; bool fetch_available; update::Consent consent; UpdateStatus::State state; std::string offered_version, link, notes_link, error; int64_t last_check; bool dismissed; bool ask_consent; uint64_t generation; };`
  - The Gate is assembled in `kon_cpc_ja.cpp` from existing state: `g_headless`, the exit-after and exit-on-break flags, `-a KONCPC_EXIT`, `koncpc_dialogs_suppressed_by_env(getenv("KONCPC_NO_DIALOGS"))`, connect mode and `getenv("KONCPC_NO_UPDATE_CHECK")`. `env_no_update` uses the same truthiness parser as `KONCPC_NO_DIALOGS`.
  - IPC. `update status` → `OK enabled=<0|1> current=<X.Y.Z> consent=<-1|0|1> state=<idle|checking|uptodate|offer|couldnotcheck> latest=<ver|-> last_check=<unix>`. `update check` → `OK` (asynchronous). With the updater off: `ERR 409 updates-off`.

- [ ] **Step 1:** Write `test/integrated/test_update_ipc.py` using `EmulatorRunner`. Under the e2e environment (`KONCPC_NO_DIALOGS=1`, a non-release build), `update status` answers `OK enabled=0 …`, and `update check` answers `ERR 409 updates-off`.
- [ ] **Step 2:** Run `python3 test/integrated/test_update_ipc.py`. Expected: FAIL (unknown command).
- [ ] **Step 3:** Implement the seam, the off back end, the generic back end (wraps `UpdateChecker`, writes `CPC.updates.*` back through the main thread on the next frame, never from the worker), the wiring and IPC.
- [ ] **Step 4:** Run the e2e script and `make -j ARCH=macos unit_test`. Expected: both PASS.
- [ ] **Step 5:** Commit `feat(update): updater seam, startup wiring and IPC`.

### Task 5: Windows and Linux UI: notice, consent, Settings, palette

**Files:**
- Modify: `src/imgui_ui.cpp` (the topbar ~2191 gets a notice row whenever `updater_view()` has an undismissed offer; a consent prompt when `ask_consent`; the Settings "General" tab ~3743 gets an "Updates" group; the command palette ~554 gets "Check for updates now")
- Test: `test/update_ui_render_test.cpp` (uses `test/headless_imgui.h`)

**Interfaces:**
- Consumes: `updater_view()` and the Task 4 actions. Links open via `SDL_OpenURL(update::safe_link(...))`. The `.deb` wording comes from `-DKONCPC_PACKAGED_DEB`, which `debian/rules` passes.
- The UI lays out a pure function, `std::vector<std::string> update_notice_parts(const UpdaterView&, bool deb_build)`, so tests can check it without rendering.

- [ ] **Step 1:** Write the tests:
  - `UpdateUi.NoticeTextMatchesSpec`: an offer of 6.11.2 gives `{"konCePCja 6.11.2 is available", "What's new", "Download", "Skip this version", "✕"}`. With `deb_build=true`, the third part is `"Download the .deb"`.
  - `UpdateUi.NoNoticeWhenDismissedOrNoOffer`: dismissed or no offer gives an empty result.
  - `UpdateUi.TopbarDrawsNoticeOnlyWithOffer`: render the topbar in `headless_imgui` with an injected view. The vertex count with an offer is greater than without one.
- [ ] **Step 2:** Run `./test_runner --gtest_filter='UpdateUi*'`. Expected: FAIL.
- [ ] **Step 3:** Implement. On macOS the topbar notice and consent prompt stay hidden, because Sparkle owns that UI. The Settings group and palette entry show on every platform. Disable them with "not available in this build" when `!updater_enabled()` or `!fetch_available`.
- [ ] **Step 4:** Run the tests. Expected: PASS. Then build with `KONCPC_RELEASE_BUILD=1`, run it, and screenshot the topbar with a local feed (`KONCPC_UPDATE_FEED_URL=file://…`, an override accepted only in builds with `KONCPC_UPDATE_TEST_FEED` defined, which the test build defines).
- [ ] **Step 5:** Commit `feat(update): topbar notice, consent prompt, Settings and palette`.

### Task 6: macOS Sparkle back end

**Files:**
- Create: `scripts/fetch-sparkle.sh`. It downloads Sparkle 2.x (pin the latest 2.x at implementation time: version + sha256 in the script) into `vendor/Sparkle/`, and is git-ignored like the SDL install.
- Create: `src/updater_sparkle.mm` (`#if defined(KONCPC_UPDATER) && defined(__APPLE__)`)
- Modify: `src/macos_menu.mm` (`wire_app_menu` inserts "Check for Updates…" after About, only when `updater_enabled()`)
- Modify: `Makefile` (with `KONCPC_UPDATER` on macOS: `-F vendor/Sparkle -framework Sparkle`, rpath `@executable_path/../Frameworks`; in `macos_bundle`: copy `Sparkle.framework` into `Contents/Frameworks`; stamp `CFBundleShortVersionString` and `CFBundleVersion` from `$(KONCPC_VERSION)` with `plutil -replace` always; stamp `SUFeedURL`, `SUPublicEDKey` (from `$(SPARKLE_PUBLIC_KEY)`) and `SUScheduledCheckInterval=604800` (backstop; `updater_sparkle.mm` calls `checkForUpdatesInBackground` at each `day_slots` slot while `automaticallyChecksForUpdates` is on) only when `KONCPC_RELEASE_BUILD=1`; sign Sparkle inside-out before the app, without `--deep`)
- Modify: `tools/macos_bundle_libs.sh` (skip `Sparkle.framework`)
- Modify: `test/integrated/macos_package_smoke.sh` (when the bundle holds `Sparkle.framework`: run `codesign --verify --strict` on it, and check that `Info.plist` has a numeric `CFBundleVersion`, plus the `SUFeedURL` and `SUPublicEDKey` keys)

**Interfaces:**
- Implements Task 4's `updater_*` with `SPUStandardUpdaterController`. `updater_view().consent` maps from `automaticallyChecksForUpdates` and whether Sparkle has asked. `updater_set_automatic` sets `automaticallyChecksForUpdates`. Sparkle's quit-to-install path goes through `SPUUpdaterDelegate` `updater:shouldPostponeRelaunchForUpdate:untilInvokingBlock:`: post `KONCPC_EXIT` through the normal quit path (`quitLosesWrites()`), and call the block only if the quit proceeds.

- [ ] **Step 1:** Extend `macos_package_smoke.sh` with the checks above. Run `make ARCH=macos macos_bundle && test/integrated/macos_package_smoke.sh release/koncepcja-macos-bundle/konCePCja.dmg` on a plain build. Expected: PASS, with the Sparkle checks skipped. Run `KONCPC_RELEASE_BUILD=1 SPARKLE_PUBLIC_KEY=<test key>` with the same commands. Expected: FAIL until this task is done.
- [ ] **Step 2:** Implement the script, back end, menu item, Makefile and signing.
- [ ] **Step 3:** Rerun both smoke runs. Expected: PASS, including with `KONCPC_SMOKE_HIDE_HOMEBREW=1`.
- [ ] **Step 4:** Manual end to end. Build the release bundle as 6.10.0 with a local key and `SUFeedURL` pointing at a local `python3 -m http.server` that serves an appcast for a 6.10.1 DMG signed with `sign_update`. Launch, choose Check for Updates…, and confirm it installs and relaunches as 6.10.1, and that unsaved-disc changes prompt before it quits.
- [ ] **Step 5:** Commit `feat(update): Sparkle 2 on macOS`.

### Task 7: Feed generation and CI release wiring

**Files:**
- Create: `tools/make_appcast.py`. Input: a releases JSON (from `gh api repos/ikari-pl/konCePCja/releases`) and a directory of downloaded `konCePCja.dmg.edsig` files. Output: `appcast.xml`.
- Test: `tools/test_make_appcast.py` (run by `run_tests.sh`), with fixtures in `tools/testdata/appcast/`
- Modify: `.github/workflows/macos.yml` (release job: build with `KONCPC_RELEASE_BUILD=1 SPARKLE_PUBLIC_KEY=${{ vars.SPARKLE_PUBLIC_KEY }}`; after staple *succeeds*, run `sign_update` with `SPARKLE_ED_PRIVATE_KEY` → `konCePCja.dmg.edsig` holding `sparkle:edSignature="…" length="…"`; upload it beside the DMG on `v*` tags only)
- Modify: `.github/workflows/msvc.yml`, `.github/workflows/linux-packages.yml` (release builds get `KONCPC_RELEASE_BUILD=1`; `debian/rules` adds `-DKONCPC_PACKAGED_DEB`)
- Modify: `.github/workflows/pages.yml` (also trigger on `workflow_run` of "MacOS build" with `types: [completed]`, building only when `conclusion == 'success' && event == 'release'`; the build step runs `make_appcast.py` into `manual/site/appcast.xml`, regenerated on every deploy so a `manual/**` push never drops the feed)
- Create: `manual/web/CNAME` containing `koncepcja.link`

**Interfaces:**
- `make_appcast.py --releases releases.json --sigs DIR --out appcast.xml [--max-items 10]`. Items are only `v\d+.\d+.\d+` tags that are neither draft nor prerelease and that have an `.edsig`, newest first, at most 10. Each item: `<title>konCePCja X</title>`, `<link>https://github.com/ikari-pl/konCePCja/releases/tag/vX</link>`, `sparkle:version` = `sparkle:shortVersionString` = `X`, `sparkle:releaseNotesLink` = the same release URL, `pubDate` in RFC 822, `sparkle:minimumSystemVersion` read from the built `Info.plist` `LSMinimumSystemVersion` (pass it in via `--min-macos`), and `<enclosure url="…/releases/download/vX/konCePCja.dmg" type="application/octet-stream" sparkle:os="macos" sparkle:edSignature=… length=…/>`.

- [ ] **Step 1:** Write `tools/test_make_appcast.py` (unittest):
  - `test_only_signed_v_releases`: from fixtures {v6.10.0 signed, v6.9.1 unsigned, `latest` signed, v6.11.0-rc1 prerelease signed, a draft}, only 6.10.0 appears.
  - `test_order_and_cap`: 12 signed releases give 10 items, newest first.
  - `test_output_parses_with_update_core`: run the C++ parser on the output through a tiny `test_runner` case, `UpdateCore.ParsesGeneratedFeed`, which reads `tools/testdata/appcast/expected.xml`. The Python test regenerates that file and asserts it is byte-identical.
- [ ] **Step 2:** Run `python3 tools/test_make_appcast.py`. Expected: FAIL.
- [ ] **Step 3:** Implement the script and the workflow changes.
- [ ] **Step 4:** Run the Python test and `./test_runner --gtest_filter='UpdateCore.ParsesGeneratedFeed'`. Expected: PASS. Run `actionlint` on the changed workflows, if it's installed. Expected: clean.
- [ ] **Step 5:** Commit `ci(update): sign the DMG and publish appcast.xml on Pages`.

### Task 8: Docs, beads and owner hand-off

**Files:**
- Modify: `CLAUDE.md`/`AGENTS.md` (an IPC table row for `update`; `KONCPC_NO_UPDATE_CHECK`; a short "Auto-update" section), `docs/ipc-protocol.md`, `RELEASING.md` (Sparkle key, the secret, the variable, DNS), the manual chapter on settings (an Updates subsection), and the guides in `src/AGENTS.md`, `test/AGENTS.md` and `tools/AGENTS.md` for every new file
- Beads: an epic "Auto-update" with phase A closed when this merges, plus open children for phase C: "Feed job waits for all platform assets", "Windows installer + WinSparkle", "AppImage update info".

- [ ] **Step 1:** Write the docs. Every jargon term (appcast, EdDSA, Sparkle) is defined at first use.
- [ ] **Step 2:** Run `make -C manual` (if the manual builds locally) and `git diff --check`. Expected: clean.
- [ ] **Step 3:** Commit `docs(update): auto-update in the guides, protocol and manual`.
- [ ] **Step 4:** Owner hand-off list for the PR body: generate the key with Sparkle's `generate_keys`, set `gh secret set SPARKLE_ED_PRIVATE_KEY` and `gh variable set SPARKLE_PUBLIC_KEY`, back the key up in Bitwarden, configure DNS at OVH (apex `A` records 185.199.108–111.153, `www` CNAME `ikari-pl.github.io`), set the custom domain plus Enforce HTTPS in Settings ▸ Pages, and turn on auto-renew for `koncepcja.link`.
