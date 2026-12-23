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

#if defined(HAS_LIBCURL) && !defined(_WIN32)
#include <curl/curl.h>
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

// libcurl wants curl_global_init() once, on one thread, before any other
// call. Nothing else in the program makes it (the M4 board's curl_easy_init()
// would otherwise do it implicitly, which is not thread-safe), so it is done
// here, on the main thread, before the checker thread or the machine runs.
// There is no matching curl_global_cleanup(): the M4 board may still use
// libcurl until exit, and the process exit frees it.
void init_fetch_library() {
#if defined(HAS_LIBCURL) && !defined(_WIN32)
  static const bool ok = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
  if (!ok) LOG_ERROR("updater: curl_global_init failed");
#endif
}

}  // namespace

void updater_start(const update::Gate& gate) {
  if (update::updates_allowed(gate)) init_fetch_library();
  the_updater().start(gate);
}
void updater_stop() { the_updater().stop(); }
void updater_poll() { the_updater().poll(); }
bool updater_enabled() { return the_updater().enabled(); }
void updater_check_now() { the_updater().check_now(); }
void updater_check_now_background() { the_updater().check_now(); }
void updater_set_automatic(bool on) { the_updater().set_automatic(on); }
void updater_skip_offer() { the_updater().skip_offer(); }
void updater_dismiss_offer() { the_updater().dismiss_offer(); }
uint64_t updater_generation() { return the_updater().generation(); }
UpdaterView updater_view() { return the_updater().view(); }

#endif
