// The updater back end of a release build on Windows and Linux: one
// UpdateChecker (update_check.h) fetching the appcast with
// update_fetch_https() (WinHTTP, or libcurl with HAS_LIBCURL).
//
// The checker's worker thread never touches CPC. updater_poll(), on the main
// thread, copies a successful check's time into CPC.updates.last_check; the
// setters, also on the main thread, write CPC.updates.check and .skipped.
// Everything the IPC thread may read sits under g_mu, and g_mu is always
// taken before the checker's own lock, never the reverse.
//
// Compiled exactly when KONCPC_UPDATER is defined and the target is not
// macOS (which has updater_sparkle.mm, or updater_off.cpp without Sparkle); the
// build globs every src/*.cpp, so the condition guards the whole file.

#include "updater.h"

#if defined(KONCPC_UPDATER) && !defined(__APPLE__)

#include <ctime>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

#if defined(HAS_LIBCURL) && !defined(_WIN32)
#include <curl/curl.h>
#endif

#include "koncepcja.h"
#include "log.h"
#include "update_fetch.h"

extern t_CPC CPC;

namespace {

std::mutex g_mu;
// Under g_mu.
std::unique_ptr<UpdateChecker> g_checker;
update::Consent g_consent = update::Consent::NotAsked;
bool g_ask_consent = false;
// The offered version the user closed the notice for, this session.
std::optional<update::Version> g_dismissed;
// Goes up on each change made here (consent, dismiss); added to the
// checker's generation, so the sum still only goes up.
uint64_t g_local_generation = 0;
// The checker generation updater_poll() last copied.
uint64_t g_polled_generation = 0;

int64_t now_unix() { return static_cast<int64_t>(std::time(nullptr)); }

update::Consent consent_from_config(int check) {
  switch (check) {
    case 0:
      return update::Consent::No;
    case 1:
      return update::Consent::Yes;
    default:
      return update::Consent::NotAsked;
  }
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
  const update::Consent consent = consent_from_config(CPC.updates.check);
  {
    const std::scoped_lock lock(g_mu);
    g_consent = consent;
    if (g_checker || !update::updates_allowed(gate)) return;
  }
  init_fetch_library();
  const std::optional<update::Version> skipped =
      update::parse_version(CPC.updates.skipped);
  auto checker = std::make_unique<UpdateChecker>(update_fetch_https, now_unix,
                                                 updater_running_version());
  // Started whatever the consent: automatic checks wait for Yes inside the
  // checker, and "check now" works before the user has answered.
  checker->start(consent, CPC.updates.last_check, skipped,
                 update::kStartupDelaySec);
  const std::scoped_lock lock(g_mu);
  g_ask_consent = update::should_ask_consent(consent, CPC.updates.launches);
  g_checker = std::move(checker);
  // enabled and ask_consent just changed: a UI that redraws on a new
  // generation must see it move.
  ++g_local_generation;
}

void updater_stop() {
  std::unique_ptr<UpdateChecker> checker;
  {
    const std::scoped_lock lock(g_mu);
    checker = std::move(g_checker);
    // The checker's share of the generation leaves with it; fold it in, plus
    // one for "enabled" going false, so the sum never goes back.
    if (checker) g_local_generation += checker->generation() + 1;
  }
  if (!checker) return;
  checker->stop();
  // A check that finished since the last poll is still worth saving.
  CPC.updates.last_check = checker->status().last_check;
}

void updater_poll() {
  int64_t last_check = 0;
  {
    const std::scoped_lock lock(g_mu);
    if (!g_checker) return;
    const UpdateStatus s = g_checker->status();
    if (s.generation == g_polled_generation) return;
    g_polled_generation = s.generation;
    last_check = s.last_check;
  }
  CPC.updates.last_check = last_check;
}

bool updater_enabled() {
  const std::scoped_lock lock(g_mu);
  return g_checker != nullptr;
}

void updater_check_now() {
  const std::scoped_lock lock(g_mu);
  if (g_checker) g_checker->check_now();
}

void updater_set_automatic(bool on) {
  const update::Consent consent =
      on ? update::Consent::Yes : update::Consent::No;
  {
    const std::scoped_lock lock(g_mu);
    if (!g_checker) return;
    g_consent = consent;
    g_ask_consent = false;
    ++g_local_generation;
    g_checker->set_consent(consent);
  }
  CPC.updates.check = static_cast<int>(consent);
}

void updater_skip_offer() {
  std::string skipped;
  {
    const std::scoped_lock lock(g_mu);
    if (!g_checker) return;
    const UpdateStatus s = g_checker->status();
    if (!s.offer) return;
    g_checker->skip(s.offer->version);
    skipped = s.offer->version.to_string();
  }
  CPC.updates.skipped = skipped;
}

void updater_dismiss_offer() {
  const std::scoped_lock lock(g_mu);
  if (!g_checker) return;
  const UpdateStatus s = g_checker->status();
  if (!s.offer) return;
  g_dismissed = s.offer->version;
  ++g_local_generation;
}

uint64_t updater_generation() {
  const std::scoped_lock lock(g_mu);
  return g_local_generation + (g_checker ? g_checker->generation() : 0);
}

UpdaterView updater_view() {
  UpdaterView v;
  v.fetch_available = update_fetch_available();
  const std::scoped_lock lock(g_mu);
  v.consent = g_consent;
  v.generation = g_local_generation;
  if (!g_checker) return v;
  const UpdateStatus s = g_checker->status();
  v.enabled = true;
  v.state = s.state;
  v.error = s.error;
  v.last_check = s.last_check;
  v.ask_consent = g_ask_consent;
  v.generation += s.generation;
  if (s.offer) {
    const update::FeedItem& offer = *s.offer;
    v.offered_version = offer.version.to_string();
    v.link = update::safe_link(offer.link, offer.version);
    if (!offer.notes_link.empty()) {
      v.notes_link = update::safe_link(offer.notes_link, offer.version);
    }
    v.dismissed = g_dismissed && *g_dismissed == offer.version;
  }
  return v;
}

#endif
