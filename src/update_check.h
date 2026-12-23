// The update checker: one worker thread that fetches the appcast when a
// check is due (or asked for) and publishes what it found.
//
// The fetch and the wall clock are injected, so tests run it with a fake
// feed and a fixed time. Every decision (which release, when a check is due)
// comes from update_core.h. The worker never touches config or UI: the
// owner reads status() and persists last_check / skipped itself.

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
  int64_t last_check = 0;  // last successful check, seconds since the epoch
  std::string error;       // set only in CouldNotCheck
  // Goes up on every visible change, so the UI can redraw only when it
  // moves.
  uint64_t generation = 0;
};

class UpdateChecker {
 public:
  UpdateChecker(FetchFn fetch, std::function<int64_t()> now_unix,
                update::Version running);
  ~UpdateChecker();
  UpdateChecker(const UpdateChecker&) = delete;
  UpdateChecker& operator=(const UpdateChecker&) = delete;

  // Starts the worker. The first automatic check waits `startup_delay_sec`
  // and then runs only when update::check_due() says so. A second call is
  // ignored.
  void start(update::Consent consent, int64_t last_check,
             std::optional<update::Version> skipped, int startup_delay_sec);
  // Check once now, whatever the consent and the delay: the user asked.
  // Ignored while a check runs or before start().
  void check_now();
  void set_consent(update::Consent consent);
  // Never offer `v` or anything older; such an offer goes away at once.
  void skip(update::Version v);
  // Cancels a running fetch, wakes the worker and joins it. Safe to call
  // more than once. start() and stop() belong to the owner's thread.
  void stop();
  UpdateStatus status() const;

 private:
  void run(std::chrono::steady_clock::time_point delay_until);
  void set_state(UpdateStatus::State s);  // mu_ held; no-op if unchanged
  void apply(const FetchResult& r);       // mu_ held
  void publish_offer();                   // mu_ held

  const FetchFn fetch_;
  const std::function<int64_t()> now_unix_;
  const update::Version running_;

  mutable std::mutex mu_;
  std::condition_variable cv_;
  std::atomic<bool> cancel_{false};
  std::thread worker_;

  // Under mu_.
  UpdateStatus status_;
  update::Consent consent_ = update::Consent::NotAsked;
  std::optional<update::Version> skipped_;
  std::vector<update::FeedItem> items_;  // the last feed read
  int64_t last_attempt_ = 0;  // when the last check of any outcome ended
  bool check_requested_ = false;
  bool stopping_ = false;
};
