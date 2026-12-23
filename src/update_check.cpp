#include "update_check.h"

#include <algorithm>
#include <utility>

namespace {

// The longest the worker sleeps before looking at the clock again, so a
// wall-clock jump (or a laptop waking up) is noticed within the hour.
constexpr int64_t kMaxSleepSec = 3600;

}  // namespace

UpdateChecker::UpdateChecker(FetchFn fetch, std::function<int64_t()> now_unix,
                             update::Version running)
    : fetch_(std::move(fetch)),
      now_unix_(std::move(now_unix)),
      running_(running) {}

UpdateChecker::~UpdateChecker() { stop(); }

void UpdateChecker::start(update::Consent consent, int64_t last_check,
                          std::optional<update::Version> skipped,
                          int startup_delay_sec) {
  const std::scoped_lock lock(mu_);
  if (worker_.joinable() || stopping_) return;
  consent_ = consent;
  status_.last_check = last_check;
  skipped_ = skipped;
  const auto delay_until = std::chrono::steady_clock::now() +
                           std::chrono::seconds(std::max(0, startup_delay_sec));
  worker_ = std::thread(&UpdateChecker::run, this, delay_until);
}

void UpdateChecker::check_now() {
  {
    const std::scoped_lock lock(mu_);
    if (!worker_.joinable() || stopping_) return;
    if (status_.state == UpdateStatus::State::Checking) return;
    check_requested_ = true;
  }
  cv_.notify_all();
}

void UpdateChecker::set_consent(update::Consent consent) {
  {
    const std::scoped_lock lock(mu_);
    consent_ = consent;
  }
  cv_.notify_all();
}

void UpdateChecker::skip(update::Version v) {
  const std::scoped_lock lock(mu_);
  skipped_ = v;
  if (status_.state == UpdateStatus::State::Offer) {
    publish_offer();
  } else if (status_.offer) {
    // The offer is kept while a recheck runs; drop it there too, or a
    // failed recheck would bring it back.
    const update::Version was = status_.offer->version;
    status_.offer = update::newest_offer(items_, running_, skipped_);
    if (!status_.offer || !(status_.offer->version == was)) {
      ++status_.generation;
    }
  }
}

void UpdateChecker::stop() {
  {
    const std::scoped_lock lock(mu_);
    stopping_ = true;
  }
  cancel_ = true;
  cv_.notify_all();
  if (worker_.joinable()) worker_.join();
}

UpdateStatus UpdateChecker::status() const {
  const std::scoped_lock lock(mu_);
  return status_;
}

void UpdateChecker::run(std::chrono::steady_clock::time_point delay_until) {
  std::unique_lock<std::mutex> lock(mu_);
  cv_.wait_until(lock, delay_until,
                 [this] { return stopping_ || check_requested_; });
  while (!stopping_) {
    const int64_t now = now_unix_();
    const int64_t last = std::max(status_.last_check, last_attempt_);
    if (check_requested_ || update::check_due(consent_, last, now)) {
      check_requested_ = false;
      set_state(UpdateStatus::State::Checking);
      lock.unlock();
      const FetchResult result = fetch_(update::kFeedUrl, cancel_);
      lock.lock();
      if (stopping_) break;
      last_attempt_ = now_unix_();
      apply(result);
      continue;
    }
    // Not due: sleep until it is (check_due() was false, so with consent
    // the remaining time is positive), or until woken.
    int64_t sleep_sec = kMaxSleepSec;
    if (consent_ == update::Consent::Yes && now >= last) {
      sleep_sec = std::min(sleep_sec, update::kCheckIntervalSec - (now - last));
    }
    cv_.wait_for(lock, std::chrono::seconds(std::max<int64_t>(1, sleep_sec)));
  }
}

void UpdateChecker::set_state(UpdateStatus::State s) {
  if (status_.state == s) return;
  status_.state = s;
  ++status_.generation;
}

void UpdateChecker::apply(const FetchResult& r) {
  std::vector<update::FeedItem> items;
  if (r.ok) items = update::parse_appcast(r.body);
  if (items.empty()) {
    // A failed recheck keeps an offer found earlier in this run.
    if (status_.offer) {
      set_state(UpdateStatus::State::Offer);
      return;
    }
    if (r.ok) {
      status_.error = "the reply was not an update feed";
    } else {
      status_.error = r.error.empty() ? "the check failed" : r.error;
    }
    set_state(UpdateStatus::State::CouldNotCheck);
    return;
  }
  items_ = std::move(items);
  status_.last_check = now_unix_();
  status_.error.clear();
  publish_offer();
}

void UpdateChecker::publish_offer() {
  const std::optional<update::FeedItem> before = status_.offer;
  status_.offer = update::newest_offer(items_, running_, skipped_);
  const auto next = status_.offer ? UpdateStatus::State::Offer
                                  : UpdateStatus::State::UpToDate;
  const bool same_offer =
      before.has_value() == status_.offer.has_value() &&
      (!before || before->version == status_.offer->version);
  if (status_.state == next && same_offer) return;
  status_.state = next;
  ++status_.generation;
}
