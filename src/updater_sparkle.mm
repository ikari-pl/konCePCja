// The updater back end of a release build on macOS: Sparkle 2
// (SPUStandardUpdaterController), which owns the offer, the consent prompt,
// the download, the install and the relaunch.
//
// Sparkle's user defaults are the source of truth for consent and the last
// check; CPC.updates mirrors them (written only here, on the main thread).
// Sparkle's own timer cannot express the day schedule (update_core.h), so
// updater_poll() drives it: a CheckSchedule from update_check.h, and
// checkForUpdatesInBackground at each slot while automatic checks are on.
// Info.plist's SUScheduledCheckInterval (a week) is only a backstop.
//
// Threads: Sparkle and everything that touches it run on the main thread.
// What the IPC thread may read (updater_view(), updater_enabled(),
// updater_generation()) is a copy under g_mu; updater_check_now() from any
// thread only raises a flag that updater_poll() acts on.
//
// Compiled exactly when KONCPC_UPDATER, __APPLE__ and KONCPC_HAVE_SPARKLE are
// all defined (the Makefile defines the last when vendor/Sparkle holds the
// framework); updater_off.cpp covers every other macOS build.

#include "updater.h"

#if defined(KONCPC_UPDATER) && defined(__APPLE__) && defined(KONCPC_HAVE_SPARKLE)

#import <Cocoa/Cocoa.h>
#import <Sparkle/Sparkle.h>

#include <atomic>
#include <cstdint>
#include <ctime>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

#include "koncepcja.h"
#include "log.h"

extern t_CPC CPC;

namespace {

// Sparkle's user-defaults key for the answer to "check automatically?". It
// is absent until the user has answered (Sparkle's second-launch prompt, or
// our Settings checkbox through automaticallyChecksForUpdates).
NSString* const kSparkleConsentKey = @"SUEnableAutomaticChecks";

// How often updater_poll() rereads Sparkle's consent and last check: the
// consent prompt answers asynchronously, and a frame is 20 ms.
constexpr int64_t kRefreshSec = 1;

std::mutex g_mu;
// Under g_mu: what updater_view() returns.
UpdaterView g_view;
// Under g_mu: the state a check request replaced with Checking, put back
// when Sparkle then cannot start the check. Empty when the request found a
// check already running (the state was Checking before it).
std::optional<UpdateStatus::State> g_state_before_request;

// A check asked for on any thread (updater_check_now*), run by
// updater_poll(). A window request outranks a background one still pending.
// Ordered: a greater value outranks a smaller one.
enum class CheckRequest : uint8_t { None = 0, Background = 1, Window = 2 };
std::atomic<CheckRequest> g_check_request{CheckRequest::None};

// The rest is main thread only.
std::optional<CheckSchedule> g_schedule;
int64_t g_next_slot = 0;     // when g_schedule's next slot falls due
int64_t g_next_refresh = 0;  // when to reread consent and last check
// The installer's go-ahead, held while the quit question waits for the next
// updater_poll(). Copied (MRC), released when used or dropped.
void (^g_install_handler)(void) = nil;

int64_t now_unix() { return static_cast<int64_t>(std::time(nullptr)); }

// Changes the view under g_mu; the generation moves when anything did.
template <typename F>
void change_view(F&& f) {
  const std::scoped_lock lock(g_mu);
  const UpdaterView before = g_view;
  f(g_view);
  if (before.disabled_reason != g_view.disabled_reason ||
      before.enabled != g_view.enabled || before.consent != g_view.consent ||
      before.state != g_view.state || before.offered_version != g_view.offered_version ||
      before.error != g_view.error || before.last_check != g_view.last_check) {
    ++g_view.generation;
  }
}

void set_state(UpdateStatus::State s) {
  change_view([s](UpdaterView& v) {
    v.state = s;
    if (s != UpdateStatus::State::CouldNotCheck) v.error.clear();
  });
}

}  // namespace

// Sparkle's delegate: the state of a check, and the relaunch that must go
// through the program's own quit.
@interface KoncpcSparkleDelegate : NSObject <SPUUpdaterDelegate>
@end

@implementation KoncpcSparkleDelegate

- (void)updater:(SPUUpdater*)updater didFindValidUpdate:(SUAppcastItem*)item {
  (void)updater;
  NSString* shown = item.displayVersionString ?: item.versionString;
  const std::string version = shown ? std::string([shown UTF8String]) : "";
  change_view([&version](UpdaterView& v) {
    v.state = UpdateStatus::State::Offer;
    v.offered_version = version;
    v.error.clear();
  });
}

- (void)updaterDidNotFindUpdate:(SPUUpdater*)updater error:(NSError*)error {
  (void)updater;
  (void)error;
  change_view([](UpdaterView& v) {
    v.state = UpdateStatus::State::UpToDate;
    v.offered_version.clear();
    v.error.clear();
  });
}

- (void)updater:(SPUUpdater*)updater didAbortWithError:(NSError*)error {
  (void)updater;
  // "No update" and "the user cancelled" arrive here too; neither is a
  // failed check.
  if ([error.domain isEqualToString:SUSparkleErrorDomain] &&
      (error.code == SUNoUpdateError || error.code == SUInstallationCanceledError)) {
    return;
  }
  NSString* what = error.localizedDescription;
  const std::string text = what ? std::string([what UTF8String]) : "the check failed";
  change_view([&text](UpdaterView& v) {
    v.state = UpdateStatus::State::CouldNotCheck;
    v.error = text;
  });
}

- (void)updater:(SPUUpdater*)updater
    didFinishUpdateCycleForUpdateCheck:(SPUUpdateCheck)updateCheck
                                 error:(NSError*)error {
  (void)updater;
  (void)updateCheck;
  (void)error;
  // A cycle that ended without saying what it found leaves no "checking".
  change_view([](UpdaterView& v) {
    if (v.state == UpdateStatus::State::Checking) {
      v.state = UpdateStatus::State::Idle;
    }
  });
}

// "Skip This Version" in Sparkle's window: the offer is gone.
- (void)updater:(SPUUpdater*)updater
    userDidMakeChoice:(SPUUserUpdateChoice)choice
            forUpdate:(SUAppcastItem*)updateItem
                state:(SPUUserUpdateState*)state {
  (void)updater;
  (void)updateItem;
  (void)state;
  if (choice != SPUUserUpdateChoiceSkip) return;
  change_view([](UpdaterView& v) {
    v.state = UpdateStatus::State::UpToDate;
    v.offered_version.clear();
  });
}

// Install and relaunch: the quit goes through the program's own question
// about unsaved discs first (updater_poll(), next frame). Sparkle relaunches
// only when the handler is called; a quit the user declines never calls it,
// and Sparkle then installs when the app next quits.
- (BOOL)updater:(SPUUpdater*)updater
    shouldPostponeRelaunchForUpdate:(SUAppcastItem*)item
                 untilInvokingBlock:(void (^)(void))installHandler {
  (void)updater;
  (void)item;
  if (g_install_handler != nil) Block_release(g_install_handler);
  g_install_handler = Block_copy(installHandler);
  return YES;
}

@end

namespace {

SPUStandardUpdaterController* g_controller = nil;  // owned (MRC)
KoncpcSparkleDelegate* g_delegate = nil;           // owned (MRC)

SPUUpdater* updater() { return g_controller ? g_controller.updater : nil; }

update::Consent sparkle_consent() {
  SPUUpdater* u = updater();
  if (u == nil) return update::Consent::NotAsked;
  if ([[NSUserDefaults standardUserDefaults] objectForKey:kSparkleConsentKey] == nil) {
    return update::Consent::NotAsked;
  }
  return u.automaticallyChecksForUpdates ? update::Consent::Yes : update::Consent::No;
}

// Sparkle's consent and last check into the view and CPC.updates.
void refresh_from_sparkle() {
  SPUUpdater* u = updater();
  if (u == nil) return;
  const update::Consent consent = sparkle_consent();
  NSDate* last = u.lastUpdateCheckDate;
  const int64_t last_check = last ? static_cast<int64_t>(last.timeIntervalSince1970) : 0;
  change_view([&](UpdaterView& v) {
    v.consent = consent;
    v.last_check = last_check;
  });
  CPC.updates.check = consent;
  CPC.updates.last_check = last_check;
}

// A check Sparkle is about to run (ours, not its own timer's) shows as
// "checking" until a delegate callback says what it found. Only when Sparkle
// will take one (canCheckForUpdates: no session running, the updater
// started): a check it declines would never be answered, and the state would
// stay at Checking.
bool begin_check() {
  SPUUpdater* u = updater();
  if (u == nil || !u.canCheckForUpdates) return false;
  set_state(UpdateStatus::State::Checking);
  return true;
}

}  // namespace

void updater_start(const update::Gate& gate) {
  if (g_controller != nil) return;
  // Sparkle fetches in every build that has this back end.
  change_view([&gate](UpdaterView& v) {
    v.fetch_available = true;
    v.disabled_reason = update::updates_disabled_reason(gate);
  });
  if (!update::updates_allowed(gate)) {
    // No controller at all: Sparkle never starts, so nothing reaches the
    // network. Settings still shows the stored consent.
    const update::Consent c = CPC.updates.check;
    change_view([c](UpdaterView& v) { v.consent = c; });
    return;
  }
  g_delegate = [[KoncpcSparkleDelegate alloc] init];
  g_controller = [[SPUStandardUpdaterController alloc] initWithStartingUpdater:YES
                                                               updaterDelegate:g_delegate
                                                            userDriverDelegate:nil];
  const int64_t now = now_unix();
  g_schedule.emplace(now + update::kStartupDelaySec, next_local_midnight);
  g_next_slot = now + update::kStartupDelaySec;
  g_next_refresh = 0;
  change_view([](UpdaterView& v) {
    v.enabled = true;
    v.ask_consent = false;  // Sparkle asks itself, on the second launch
  });
  refresh_from_sparkle();
}

void updater_stop() {
  if (g_controller == nil) return;
  refresh_from_sparkle();
  // quitNow() ends with _exit(): make sure Sparkle's defaults are written.
  [[NSUserDefaults standardUserDefaults] synchronize];
  change_view([](UpdaterView& v) { v.enabled = false; });
}

void updater_poll() {
  if (g_controller == nil) return;
  SPUUpdater* u = updater();

  if (g_install_handler != nil) {
    void (^handler)(void) = g_install_handler;
    g_install_handler = nil;
    // Asks about unsaved discs as a gesture's quit does; the updater's quit
    // that follows is then not asked again.
    if (koncpc_confirm_update_quit()) {
      handler();
    } else {
      LOG_INFO("updater: the quit to install the update was declined; "
               "Sparkle installs it at the next quit");
    }
    Block_release(handler);
  }

  if (const CheckRequest request = g_check_request.exchange(CheckRequest::None);
      request != CheckRequest::None) {
    std::optional<UpdateStatus::State> before;
    {
      const std::scoped_lock lock(g_mu);
      before = std::exchange(g_state_before_request, std::nullopt);
    }
    const bool started = begin_check();
    if (request == CheckRequest::Window) {
      // User-initiated: Sparkle's UI. One it cannot start brings the
      // session already running to the front, so it is asked either way.
      [g_controller checkForUpdates:nil];
    } else if (started) {
      // IPC: no window unless an update is found (then Sparkle's own alert).
      [u checkForUpdatesInBackground];
    }
    if (!started && before) {
      // The request said Checking at once, but no check runs: put back
      // what it replaced. (A check already running keeps its Checking.)
      change_view([&before](UpdaterView& v) {
        if (v.state == UpdateStatus::State::Checking) v.state = *before;
      });
    }
  }

  const int64_t now = now_unix();
  if (now >= g_next_refresh) {
    g_next_refresh = now + kRefreshSec;
    refresh_from_sparkle();
  }
  // As UpdateChecker: the schedule runs only while automatic checks are on,
  // so turning them on takes a slot already due at once. A slot due while
  // Sparkle cannot check (a session is running) waits for it, not lost.
  if (now >= g_next_slot && u.automaticallyChecksForUpdates && u.canCheckForUpdates) {
    const std::optional<int64_t> wait = g_schedule->next_slot_in(now);
    if (!wait) {
      // Due now. Whether or not the check could start, look again on the
      // next pass: the schedule says how long then.
      if (begin_check()) {
        [u checkForUpdatesInBackground];
      }
      g_next_slot = now + 1;
    } else {
      g_next_slot = now + *wait;
    }
  }
}

bool updater_enabled() {
  const std::scoped_lock lock(g_mu);
  return g_view.enabled;
}

namespace {
// Says Checking at once (so a poll right after an IPC `update check` never
// reads the state from before it) and leaves the check to updater_poll().
void request_check(CheckRequest kind) {
  {
    const std::scoped_lock lock(g_mu);
    if (!g_view.enabled) return;
    if (g_view.state != UpdateStatus::State::Checking) {
      g_state_before_request = g_view.state;
      g_view.state = UpdateStatus::State::Checking;
      g_view.error.clear();
      ++g_view.generation;
    }
  }
  CheckRequest pending = g_check_request.load();
  while (kind > pending && !g_check_request.compare_exchange_weak(pending, kind)) {
  }
}
}  // namespace

void updater_check_now() { request_check(CheckRequest::Window); }

void updater_check_now_background() { request_check(CheckRequest::Background); }

void updater_set_automatic(bool on) {
  SPUUpdater* u = updater();
  if (u == nil) return;
  u.automaticallyChecksForUpdates = on ? YES : NO;
  refresh_from_sparkle();
}

// Sparkle has its own "Skip This Version" and "Remind Me Later".
void updater_skip_offer() {}
void updater_clear_skip() {}
void updater_dismiss_offer() {}

uint64_t updater_generation() {
  const std::scoped_lock lock(g_mu);
  return g_view.generation;
}

UpdaterView updater_view() {
  const std::scoped_lock lock(g_mu);
  return g_view;
}

#endif
