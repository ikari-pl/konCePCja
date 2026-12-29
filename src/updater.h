// The updater seam: what the main loop, the UI and the IPC server call to
// run the update check, whatever back end the build has.
//
// Every build links exactly one back end:
//  - updater_generic.cpp (a release build that is not macOS) forwards to a
//    GenericUpdater (updater_generic_core.h, compiled and unit-tested in
//    every build), which runs an UpdateChecker (update_check.h) and copies
//    what it finds into CPC.updates on the main thread;
//  - updater_sparkle.mm (a release build on macOS with vendor/Sparkle,
//    KONCPC_HAVE_SPARKLE) drives Sparkle 2, which shows the offer and the
//    consent prompt itself (ask_consent is always false there);
//  - updater_off.cpp (every other build) makes each call a no-op, and
//    updater_enabled() false.
// Each back end guards its whole body with its condition, since the build
// compiles every src/*.cpp.
//
// Threads: updater_start(), updater_stop(), updater_poll() and the setters
// (updater_set_automatic, updater_skip_offer, updater_dismiss_offer) belong
// to the main thread, the only one that writes CPC.updates. updater_view(),
// updater_enabled() and updater_check_now() may be called from any thread
// (the IPC server calls them from its socket thread).

#pragma once

#include <cstdint>
#include <string>

#include "quit_policy.h"
#include "update_check.h"
#include "update_core.h"

#ifdef KONCPC_UPDATER
inline constexpr bool kUpdaterBuilt = true;
#else
inline constexpr bool kUpdaterBuilt = false;
#endif

// What the UI and IPC show. A copy: reading it holds no lock.
struct UpdaterView {
  bool enabled = false;          // the gate passed and a back end runs
  bool fetch_available = false;  // this build can fetch at all
  update::Consent consent = update::Consent::NotAsked;
  UpdateStatus::State state = UpdateStatus::State::Idle;
  std::string disabled_reason;
  std::string skipped_version;
  std::string offered_version;  // "6.11.0", empty without an offer
  std::string link;             // allow-listed (update::safe_link)
  std::string notes_link;       // allow-listed, empty when the feed had none
  std::string error;            // set only in CouldNotCheck
  int64_t last_check = 0;       // last successful check, unix seconds
  // The user closed the notice for this offer. Session only: a different
  // offered version, or the next launch, shows it again.
  bool dismissed = false;
  // Only an installed Windows build can launch a signed update. Invoked
  // on the main thread in response to an explicit click.
  void (*install_update)() = nullptr;
  // Show the consent prompt: the second GUI launch on, not answered yet.
  bool ask_consent = false;
  uint64_t generation = 0;  // moves on every visible change
};

// What a launch knows that decides whether updates may run.
struct UpdaterLaunch {
  bool release_build = kUpdaterBuilt;
  bool headless = false;
  bool connect_frontend = false;
  bool exit_after = false;               // -E/--exit-after
  bool exit_on_break = false;            // -B/--exit-on-break
  bool autocmd_exits = false;            // -a ... KONCPC_EXIT
  const char* no_dialogs_env = nullptr;  // getenv("KONCPC_NO_DIALOGS")
  const char* no_update_env = nullptr;   // getenv("KONCPC_NO_UPDATE_CHECK")
};

// The gate for this launch. Both environment switches use the same
// truthiness rule (koncpc_env_flag_on: "0", "false", "no", "off" and empty
// are off).
inline update::Gate updater_gate(const UpdaterLaunch& l) {
  update::Gate g;
  g.release_build = l.release_build;
  g.headless = l.headless;
  g.scripted_exit = l.exit_after || l.exit_on_break || l.autocmd_exits;
  g.no_dialogs = koncpc_dialogs_suppressed_by_env(l.no_dialogs_env);
  g.connect_frontend = l.connect_frontend;
  g.env_no_update = koncpc_env_flag_on(l.no_update_env);
  return g;
}

// This build's version (KONCPC_VERSION_STRING); 0.0.0 when it has none.
inline update::Version updater_running_version() {
#ifdef KONCPC_VERSION_STRING
  if (const auto v = update::parse_version(KONCPC_VERSION_STRING)) return *v;
#endif
  return {};
}

// The state as `update status` spells it.
inline const char* updater_state_name(UpdateStatus::State s) {
  switch (s) {
    case UpdateStatus::State::Idle:
      return "idle";
    case UpdateStatus::State::Checking:
      return "checking";
    case UpdateStatus::State::UpToDate:
      return "uptodate";
    case UpdateStatus::State::Offer:
      return "offer";
    case UpdateStatus::State::CouldNotCheck:
      return "couldnotcheck";
  }
  return "idle";
}

// Starts the back end when `gate` allows updates, with the consent, skipped
// version and last check from CPC.updates. The checker runs whatever the
// consent: automatic checks wait for consent Yes, but "check now" always
// works. Main thread, once, after the config is loaded.
void updater_start(const update::Gate& gate);
// Stops the checker (cutting a running fetch short) and copies its last
// successful check into CPC.updates. Main thread, before the config save.
void updater_stop();
// Copies what the checker found into CPC.updates. Main thread, every frame;
// cheap when nothing changed.
void updater_poll();

bool updater_enabled();
// Check once now, whatever the consent. The state reads Checking before this
// returns (a poll of updater_view() right after never sees the state from
// before the request). updater_check_now() is the user's "Check now" (menu,
// Settings, palette): on macOS Sparkle shows its own window with the
// result. updater_check_now_background() is for scripts (IPC `update
// check`): it opens no window unless an update is found; then Sparkle shows
// its own alert, as for a scheduled check. The result also shows in
// updater_view().
// The two are the same call in the other back ends, which have no window.
void updater_check_now();
void updater_check_now_background();
// The user's answer to "check automatically?": stored in CPC.updates.check
// (an update::Consent) and handed to the checker. Ends the consent prompt.
void updater_set_automatic(bool on);
// Never offer the current offer's version (or anything older) again;
// stored in CPC.updates.skipped.
void updater_skip_offer();
// Show skipped offers again, including any in the last successful feed.
void updater_clear_skip();
// Hide the notice for the current offer, for this session.
void updater_dismiss_offer();
UpdaterView updater_view();
// updater_view().generation, cheaply: no strings copied. A UI that draws
// every frame rebuilds what it shows only when this moves. Any thread.
uint64_t updater_generation();
