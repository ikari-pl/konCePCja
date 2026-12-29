#include "update_check.h"

#include <algorithm>
#include <ctime>
#include <utility>

namespace {

// The longest the worker sleeps before looking at the clock again, so a
// wall-clock jump (or a laptop waking up) is noticed within the hour.
constexpr int64_t kMaxSleepSec = 3600;

constexpr int64_t kDaySec = 86400;

}  // namespace

int64_t next_local_midnight(int64_t now) {
  const auto t = static_cast<std::time_t>(now);
  std::tm tm{};
#ifdef _WIN32
  if (localtime_s(&tm, &t) != 0) return now + kDaySec;
#else
  if (localtime_r(&t, &tm) == nullptr) return now + kDaySec;
#endif
  tm.tm_mday += 1;  // mktime() normalises the 32nd into the next month
  tm.tm_hour = 0;
  tm.tm_min = 0;
  tm.tm_sec = 0;
  tm.tm_isdst = -1;  // let mktime() decide whether DST is in force
  const std::time_t midnight = std::mktime(&tm);
  if (midnight == static_cast<std::time_t>(-1) || midnight <= t) {
    return now + kDaySec;
  }
  return static_cast<int64_t>(midnight);
}

UpdateChecker::UpdateChecker(FetchFn fetch, std::function<int64_t()> now_unix,
                             update::Version running,
                             std::function<int64_t(int64_t)> next_midnight)
    : fetch_(std::move(fetch)),
      now_unix_(std::move(now_unix)),
      running_(running),
      next_midnight_(std::move(next_midnight)) {}

UpdateChecker::~UpdateChecker() { stop(); }

void UpdateChecker::start(update::Consent consent, int64_t last_check,
                          std::optional<update::Version> skipped,
                          int startup_delay_sec) {
  const std::scoped_lock lock(mu_);
  if (started_ || stopping_) return;
  started_ = true;
  consent_ = consent;
  status_.last_check = last_check;
  status_.skipped = skipped;
  const int64_t launch = now_unix_() + std::max(0, startup_delay_sec);
  schedule_.emplace(launch, next_midnight_);
  worker_ = std::thread(&UpdateChecker::run, this);
}

void UpdateChecker::check_now() {
  {
    const std::scoped_lock lock(mu_);
    if (!started_ || stopping_) return;
    if (status_.state == UpdateStatus::State::Checking) return;
    check_requested_ = true;
    // Checking at once, not when the worker wakes: a caller that polls
    // status() right after (IPC `update check`, then `update status`) must
    // not read the state from before the request.
    set_state(UpdateStatus::State::Checking);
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
  if (status_.skipped && *status_.skipped == v) return;
  status_.skipped = v;
  refresh_after_skip();
}

void UpdateChecker::clear_skip() {
  const std::scoped_lock lock(mu_);
  if (!status_.skipped) return;
  status_.skipped.reset();
  refresh_after_skip();
}

void UpdateChecker::refresh_after_skip() {
  // A recheck still in flight may fail. Refresh the offer it would keep
  // without reporting that the recheck has finished.
  const auto before = status_.generation;
  if (status_.state == UpdateStatus::State::Checking) {
    status_.offer = update::newest_offer(items_, running_, status_.skipped);
  } else if (!items_.empty()) {
    publish_offer();
    status_.error.clear();
  }
  // Even when the offer stayed the same, Settings shows a new skip.
  if (status_.generation == before) ++status_.generation;
}

void UpdateChecker::stop() {
  {
    const std::scoped_lock lock(mu_);
    stopping_ = true;
  }
  cancel_ = true;
  // A real fetch may be blocked in a network call; cut it short.
  update_fetch_abort(cancel_);
  cv_.notify_all();
  if (worker_.joinable()) worker_.join();
}

UpdateStatus UpdateChecker::status() const {
  const std::scoped_lock lock(mu_);
  return status_;
}

uint64_t UpdateChecker::generation() const {
  const std::scoped_lock lock(mu_);
  return status_.generation;
}

CheckSchedule::CheckSchedule(int64_t launch,
                             std::function<int64_t(int64_t)> next_midnight)
    : next_midnight_(std::move(next_midnight)) {
  day_end_ = next_midnight_(launch);
  if (day_end_ <= launch) day_end_ = launch + kDaySec;  // a broken rule
  slots_ = update::day_slots(launch, day_end_);
}

std::optional<int64_t> CheckSchedule::next_slot_in(int64_t now) {
  // Into a new day (or several, after a sleep): its slots start at midnight.
  while (now >= day_end_) {
    const int64_t start = day_end_;
    day_end_ = next_midnight_(start);
    if (day_end_ <= start) day_end_ = start + kDaySec;  // a broken rule
    slots_ = update::day_slots(start, day_end_);
    // The minimum gap holds across midnight: a late check yesterday drops
    // the midnight one (day_slots() spaces the later ones far enough).
    if (taken_any_ && !slots_.empty() &&
        slots_.front() - last_taken_ < update::kMinCheckGapSec) {
      slots_.erase(slots_.begin());
    }
  }
  // Every slot already passed is taken by one check.
  bool due = false;
  while (!slots_.empty() && slots_.front() <= now) {
    slots_.erase(slots_.begin());
    due = true;
  }
  if (due) {
    taken_any_ = true;
    last_taken_ = now;
    return std::nullopt;
  }
  return (slots_.empty() ? day_end_ : slots_.front()) - now;
}

void UpdateChecker::run() {
  std::unique_lock<std::mutex> lock(mu_);
  while (!stopping_) {
    int64_t sleep_sec = kMaxSleepSec;
    bool check = check_requested_;
    if (!check && consent_ == update::Consent::Yes) {
      const std::optional<int64_t> wait = schedule_->next_slot_in(now_unix_());
      if (wait) {
        sleep_sec = std::min(sleep_sec, *wait);
      } else {
        check = true;
      }
    }
    if (check) {
      check_requested_ = false;
      set_state(UpdateStatus::State::Checking);
      lock.unlock();
      const FetchResult result = fetch_(update::kFeedUrl, cancel_);
      lock.lock();
      if (stopping_) break;
      apply(result);
      continue;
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
  status_.offer = update::newest_offer(items_, running_, status_.skipped);
  const auto next = status_.offer ? UpdateStatus::State::Offer
                                  : UpdateStatus::State::UpToDate;
  const bool same_offer =
      before.has_value() == status_.offer.has_value() &&
      (!before || before->version == status_.offer->version);
  if (status_.state == next && same_offer) return;
  status_.state = next;
  ++status_.generation;
}
