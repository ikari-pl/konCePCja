// The updater back end of a build without one: a debug or development
// build, the UI-free build, and a macOS build without vendor/Sparkle (a
// macOS release build refuses to build without it; see the Makefile).
// Every call is a no-op; updater_view() reports updates off, with the
// stored consent so `update status` still shows it.
//
// Compiled exactly when updater_generic.cpp (and a Sparkle back end) is not:
// the build globs every src/*.cpp, so the condition guards the whole file.

#include "updater.h"

#if !defined(KONCPC_UPDATER) || \
    (defined(__APPLE__) && !defined(KONCPC_HAVE_SPARKLE))

#include <atomic>

#include "koncepcja.h"
#include "update_fetch.h"

extern t_CPC CPC;

namespace {
// Copied from CPC.updates.check at start, so other threads never read CPC.
std::atomic<int> g_consent{static_cast<int>(update::Consent::NotAsked)};
}  // namespace

void updater_start(const update::Gate& /*gate*/) {
  const int c = CPC.updates.check;
  g_consent = (c >= -1 && c <= 1) ? c : -1;
}
void updater_stop() {}
void updater_poll() {}
bool updater_enabled() { return false; }
void updater_check_now() {}
void updater_set_automatic(bool /*on*/) {}
void updater_skip_offer() {}
void updater_dismiss_offer() {}

// Nothing here ever offers or asks, so the topbar has nothing to redraw.
uint64_t updater_generation() { return 0; }

UpdaterView updater_view() {
  UpdaterView v;
  v.fetch_available = update_fetch_available();
  v.consent = static_cast<update::Consent>(g_consent.load());
  return v;
}

#endif
