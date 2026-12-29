// The Windows/Linux updater back end, as a class every build compiles, so a
// unit test can drive it with a fake fetch, a fixed clock and its own
// settings (test/updater_generic_test.cpp).
//
// updater_generic.cpp (a release build that is not macOS) holds the one
// instance, bound to CPC.updates, update_fetch_https and the wall clock, and
// forwards every updater.h call to it.
//
// One UpdateChecker (update_check.h) runs the checks; its worker thread never
// touches the settings. poll() copies a successful check's time into
// settings.last_check, and the setters write settings.check and .skipped,
// all on the owner's (main) thread. Everything another thread may read sits
// under mu_, and mu_ is always taken before the checker's own lock, never the
// reverse.

#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>

#include "update_check.h"
#include "update_core.h"
#include "update_fetch.h"
#include "updater.h"

class GenericUpdater {
 public:
  struct Deps {
    FetchFn fetch;
    std::function<int64_t()> now_unix;
    std::function<int64_t(int64_t)> next_midnight = next_local_midnight;
    update::Version running = updater_running_version();
    bool fetch_available = true;  // what UpdaterView::fetch_available says
    int startup_delay_sec = update::kStartupDelaySec;
  };

  GenericUpdater(update::Settings& settings, Deps deps);
  ~GenericUpdater();
  GenericUpdater(const GenericUpdater&) = delete;
  GenericUpdater& operator=(const GenericUpdater&) = delete;

  // The updater.h calls of the same names (updater_start(), ...), with the
  // same threads: start, stop, poll and the setters on the owner's thread;
  // enabled, check_now, generation and view on any.
  // start() returns whether the checker now runs (the gate allowed it).
  bool start(const update::Gate& gate);
  void stop();
  void poll();
  bool enabled() const;
  void check_now();
  void set_automatic(bool on);
  void skip_offer();
  void clear_skip();
  void dismiss_offer();
  uint64_t generation() const;
  UpdaterView view() const;

 private:
  update::Settings& settings_;
  const Deps deps_;

  mutable std::mutex mu_;
  // Under mu_.
  std::unique_ptr<UpdateChecker> checker_;
  update::Consent consent_ = update::Consent::NotAsked;
  bool ask_consent_ = false;
  // The offered version the user closed the notice for, this session.
  std::string disabled_reason_;
  std::optional<update::Version> dismissed_;
  // Goes up on each change made here (consent, dismiss, start, stop); added
  // to the checker's generation, so the sum still only goes up.
  uint64_t local_generation_ = 0;
  // The checker generation poll() last copied.
  uint64_t polled_generation_ = 0;
};
