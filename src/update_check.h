// The update checker: one worker thread that fetches the appcast when a
// check is due (or asked for) and publishes what it found.
//
// The fetch and the wall clock are injected (the fetch must not throw), so
// tests run it with a fake feed and a fixed time. Every decision (which
// release, when a check is due) comes from update_core.h. The worker never
// touches config or UI: the owner reads status() and persists last_check /
// skipped itself.

#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "update_core.h"
#include "update_fetch.h"

struct UpdateStatus {
  // Stored nowhere, so its width is not part of any format.
  // NOLINTNEXTLINE(performance-enum-size)
  enum class State { Idle, Checking, UpToDate, Offer, CouldNotCheck };
  State state = State::Idle;
  // Set in Offer. Kept while a recheck runs, and through a recheck that
  // fails (the state then stays Offer).
  std::optional<update::FeedItem> offer;
  std::optional<update::Version> skipped;
  int64_t last_check = 0;  // last successful check, seconds since the epoch
  std::string error;       // set only in CouldNotCheck
  // Goes up on every visible change, so the UI can redraw only when it
  // moves.
  uint64_t generation = 0;
};

// The first local midnight after `now` (seconds since the epoch), from the
// C library's local time, so a DST change is taken into account.
int64_t next_local_midnight(int64_t now);

// The automatic checks still to come: update::day_slots() of the launch
// day, then of each day the app runs into. Pure bookkeeping over the times
// it is given, shared by UpdateChecker and the macOS back end (which drives
// Sparkle with it).
class CheckSchedule {
 public:
  // `launch` is the launch check's time.
  CheckSchedule(int64_t launch, std::function<int64_t(int64_t)> next_midnight);
  // Seconds until the next slot, or nullopt when a slot is due at `now`
  // (and takes it: every slot already passed counts as that one check).
  // The midnight check is dropped when it comes less than
  // update::kMinCheckGapSec after the previous day's last taken one.
  std::optional<int64_t> next_slot_in(int64_t now);

 private:
  std::function<int64_t(int64_t)> next_midnight_;
  std::vector<int64_t> slots_;  // today's automatic checks still to come
  int64_t day_end_ = 0;         // the midnight that ends today
  int64_t last_taken_ = 0;      // when the last automatic check was taken
  bool taken_any_ = false;
};

class UpdateChecker {
 public:
  // `next_midnight` maps a time to the next local midnight; tests pass a
  // fixed rule, the way they pass a fixed clock.
  UpdateChecker(
      FetchFn fetch, std::function<int64_t()> now_unix, update::Version running,
      std::function<int64_t(int64_t)> next_midnight = next_local_midnight);
  ~UpdateChecker();
  UpdateChecker(const UpdateChecker&) = delete;
  UpdateChecker& operator=(const UpdateChecker&) = delete;

  // Starts the worker. With consent Yes, automatic checks run at the
  // update::day_slots() of the day: the launch check `startup_delay_sec`
  // from now (whatever `last_check` says), two more before midnight, and
  // the same again from each midnight the app runs into. The midnight check
  // is dropped when it comes less than update::kMinCheckGapSec after the
  // previous day's last automatic one. A failed check is
  // not retried early: the next try is the next slot. `last_check` is only
  // reported back in status(). A second call is ignored.
  void start(update::Consent consent, int64_t last_check,
             std::optional<update::Version> skipped, int startup_delay_sec);
  // Check once now, whatever the consent and the delay: the user asked.
  // The state is Checking when this returns. Ignored while a check runs or
  // before start().
  void check_now();
  void set_consent(update::Consent consent);
  // Never offer `v` or anything older; such an offer goes away at once.
  void skip(update::Version v);
  void clear_skip();
  // Cancels a running fetch, wakes the worker and joins it. Safe to call
  // more than once. start() and stop() belong to the owner's thread.
  void stop();
  UpdateStatus status() const;
  // status().generation, without copying the status.
  uint64_t generation() const;

 private:
  void run();
  void set_state(UpdateStatus::State s);  // mu_ held; no-op if unchanged
  void apply(const FetchResult& r);       // mu_ held
  void refresh_after_skip();
  void publish_offer();  // mu_ held

  const FetchFn fetch_;
  const std::function<int64_t()> now_unix_;
  const update::Version running_;
  const std::function<int64_t(int64_t)> next_midnight_;

  mutable std::mutex mu_;
  std::condition_variable cv_;
  std::atomic<bool> cancel_{false};
  std::thread worker_;

  // Under mu_.
  UpdateStatus status_;
  update::Consent consent_ = update::Consent::NotAsked;
  std::vector<update::FeedItem> items_;    // the last feed read
  std::optional<CheckSchedule> schedule_;  // set by start()
  bool started_ = false;
  bool check_requested_ = false;
  bool stopping_ = false;
};
