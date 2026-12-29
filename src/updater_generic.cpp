// The updater back end of a release build on Windows and Linux: the one
// GenericUpdater (updater_generic_core.h), bound to CPC.updates, the wall
// clock and update_fetch_https() (WinHTTP, or libcurl with HAS_LIBCURL).
// Each updater.h call forwards to it; the logic and its tests live there.
//
// Compiled exactly when KONCPC_UPDATER is defined and the target is not
// macOS (which has updater_sparkle.mm, or updater_off.cpp without Sparkle); the
// build globs every src/*.cpp, so the condition guards the whole file.

#include "updater.h"

#if defined(KONCPC_UPDATER) && !defined(__APPLE__)

#include <ctime>

#ifdef KONCPC_WINSPARKLE_KEY
#include <winsparkle.h>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#endif

#include "koncepcja.h"
#include "log.h"
#include "update_fetch.h"
#include "updater_generic_core.h"

extern t_CPC CPC;

namespace {

int64_t now_unix() { return static_cast<int64_t>(std::time(nullptr)); }

GenericUpdater& the_updater() {
  static GenericUpdater u(
      CPC.updates,
      GenericUpdater::Deps{update_fetch_https, now_unix, next_local_midnight,
                           updater_running_version(), update_fetch_available(),
                           update::kStartupDelaySec});
  return u;
}

#ifdef KONCPC_WINSPARKLE_KEY
// WinSparkle calls both quit callbacks on its own thread. The main thread
// owns the unsaved-disc dialog. Wake a blocked callback before cleanup,
// which joins that thread.
std::mutex quit_mutex;
std::condition_variable answered;
std::atomic<bool> asking{false};
bool stopping = false;
bool agreed = false;
bool initialized = false;

int __cdecl can_shutdown() {
  std::unique_lock lock(quit_mutex);
  if (stopping) return 0;
  asking = true;
  answered.wait(lock, [] { return stopping || !asking.load(); });
  return !stopping && agreed;
}

void __cdecl request_shutdown() {
  // Off the main thread cleanExit posts the normal, guarded quit.
  cleanExit(0);
}

void install_update() {
  if (!the_updater().enabled()) return;
  if (!initialized) {
    const auto version = updater_running_version().to_string();
    const std::wstring wide(version.begin(), version.end());
    win_sparkle_set_app_details(L"ikari-pl", L"konCePCja", wide.c_str());
    win_sparkle_set_appcast_url(update::kFeedUrl);
    if (!win_sparkle_set_eddsa_public_key(KONCPC_WINSPARKLE_KEY)) {
      LOG_ERROR("WinSparkle refused the update public key");
      return;
    }
    // Consent, skips and the schedule stay with GenericUpdater. Only the
    // user's Install update click reaches WinSparkle.
    win_sparkle_set_automatic_check_for_updates(0);
    win_sparkle_set_can_shutdown_callback(can_shutdown);
    win_sparkle_set_shutdown_request_callback(request_shutdown);
    win_sparkle_init();
    initialized = true;
  }
  win_sparkle_check_update_with_ui();
}
#endif

}  // namespace

void updater_start(const update::Gate& gate) { the_updater().start(gate); }
void updater_stop() {
#ifdef KONCPC_WINSPARKLE_KEY
  if (initialized) {
    {
      const std::scoped_lock lock(quit_mutex);
      stopping = true;
      answered.notify_one();
    }
    win_sparkle_cleanup();
    initialized = false;
  }
#endif
  the_updater().stop();
}
void updater_poll() {
#ifdef KONCPC_WINSPARKLE_KEY
  if (asking.load()) {
    const bool answer = koncpc_confirm_update_quit();
    const std::scoped_lock lock(quit_mutex);
    agreed = answer;
    asking = false;
    answered.notify_one();
  }
#endif
  the_updater().poll();
}
bool updater_enabled() { return the_updater().enabled(); }
void updater_check_now() { the_updater().check_now(); }
void updater_check_now_background() { the_updater().check_now(); }
void updater_set_automatic(bool on) { the_updater().set_automatic(on); }
void updater_clear_skip() { the_updater().clear_skip(); }
void updater_skip_offer() { the_updater().skip_offer(); }
void updater_dismiss_offer() { the_updater().dismiss_offer(); }
uint64_t updater_generation() { return the_updater().generation(); }
UpdaterView updater_view() {
  UpdaterView v = the_updater().view();
#ifdef KONCPC_WINSPARKLE_KEY
  if (v.enabled) v.install_update = install_update;
#endif
  return v;
}

#endif
