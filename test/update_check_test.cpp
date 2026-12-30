/* The update checker thread, driven by a fake fetch and a fake clock, and
 * the transfer rules every real fetcher shares (size cap, cancel, status).
 * Only the Windows cancellation test opens a socket, on loopback. State changes
 * are awaited by polling status() with a deadline, never by a bare sleep.
 */

#include "update_check.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <ctime>
#include <deque>
#include <functional>
#include <initializer_list>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

#include "net_socket.h"
#include "update_fetch.h"

namespace {

using std::chrono::milliseconds;
using update::Consent;
using update::Version;
using State = UpdateStatus::State;

constexpr int64_t kNow = 1'700'000'000;

constexpr const char* kTwoItemFeed =
    R"(<?xml version="1.0" encoding="utf-8"?>
<rss version="2.0" xmlns:sparkle="http://www.andymatuschak.org/xml-namespaces/sparkle">
  <channel>
    <item>
      <link>https://github.com/ikari-pl/konCePCja/releases/tag/v6.10.0</link>
      <sparkle:version>6.10.0</sparkle:version>
    </item>
    <item>
      <link>https://github.com/ikari-pl/konCePCja/releases/tag/v6.9.1</link>
      <sparkle:version>6.9.1</sparkle:version>
    </item>
  </channel>
</rss>
)";

// A fetch that answers with `result` and counts its calls. `then()` queues
// answers for the next calls; `result` answers once the queue is empty.
struct FakeFetch {
  FetchResult result;
  std::atomic<int> calls{0};

  void then(FetchResult r) {
    const std::scoped_lock lock(mu);
    queued.push_back(std::move(r));
  }

  FetchFn fn() {
    return [this](const std::string& /*url*/, const std::atomic<bool>&) {
      const std::scoped_lock lock(mu);
      ++calls;
      if (queued.empty()) return result;
      FetchResult r = std::move(queued.front());
      queued.pop_front();
      return r;
    };
  }

 private:
  std::mutex mu;
  std::deque<FetchResult> queued;
};

FetchResult feed(const std::string& body) {
  return FetchResult{true, 200, body, ""};
}

// Polls status() until `pred` holds or `timeout` passes; returns the last
// status seen.
UpdateStatus wait_for(const UpdateChecker& checker,
                      const std::function<bool(const UpdateStatus&)>& pred,
                      milliseconds timeout = milliseconds(2000)) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  UpdateStatus s = checker.status();
  while (!pred(s) && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(milliseconds(1));
    s = checker.status();
  }
  return s;
}

bool settled(const UpdateStatus& s) {
  return s.state != State::Idle && s.state != State::Checking;
}

// A feed listing exactly `versions`.
std::string feed_of(std::initializer_list<const char*> versions) {
  std::string xml = "<rss version='2.0'><channel>";
  for (const char* v : versions) {
    xml += "<item><link>https://koncepcja.link/v</link><sparkle:version>";
    xml += v;
    xml += "</sparkle:version></item>";
  }
  return xml + "</channel></rss>";
}

// Asks for a check and waits until fetch call number `n` has finished.
UpdateStatus check_and_wait(UpdateChecker& checker, const FakeFetch& fake,
                            int n) {
  checker.check_now();
  return wait_for(checker, [&fake, n](const UpdateStatus& s) {
    return fake.calls.load() >= n && settled(s);
  });
}

// Midnight in UTC, so the schedule does not depend on the machine's zone.
int64_t utc_midnight(int64_t t) { return ((t / 86400) + 1) * 86400; }

// 2023-11-14 00:00:00 UTC.
constexpr int64_t kDay = 1'699'920'000;
constexpr int64_t kHour = 3600;

std::function<int64_t()> clock_at(int64_t t) {
  return [t] { return t; };
}

TEST(UpdateChecker, OfferFromFeed) {
  FakeFetch fake;
  fake.result = feed(kTwoItemFeed);
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 1},
                        utc_midnight);
  checker.start(Consent::NotAsked, 0, std::nullopt, 0);
  checker.check_now();

  const UpdateStatus s = wait_for(checker, settled);
  ASSERT_EQ(s.state, State::Offer);
  ASSERT_TRUE(s.offer.has_value());
  EXPECT_EQ(s.offer->version, (Version{6, 10, 0}));
  EXPECT_EQ(s.last_check, kNow);
  checker.stop();
}

TEST(UpdateChecker, UpToDate) {
  FakeFetch fake;
  fake.result = feed(kTwoItemFeed);
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 10, 0},
                        utc_midnight);
  checker.start(Consent::NotAsked, 0, std::nullopt, 0);
  checker.check_now();

  const UpdateStatus s = wait_for(checker, settled);
  EXPECT_EQ(s.state, State::UpToDate);
  EXPECT_FALSE(s.offer.has_value());
  EXPECT_EQ(s.last_check, kNow);
}

TEST(UpdateChecker, PortalPageReportsCouldNotCheck) {
  FakeFetch fake;
  fake.result = feed("<html><body>Log in to the Wi-Fi</body></html>");
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 1},
                        utc_midnight);
  checker.start(Consent::NotAsked, 0, std::nullopt, 0);
  checker.check_now();

  const UpdateStatus s = wait_for(checker, settled);
  EXPECT_EQ(s.state, State::CouldNotCheck);
  EXPECT_FALSE(s.offer.has_value());
  EXPECT_FALSE(s.error.empty());
}

TEST(UpdateChecker, NetworkErrorReportsCouldNotCheck) {
  FakeFetch fake;
  fake.result = FetchResult{false, 0, "", "timeout"};
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 1},
                        utc_midnight);
  checker.start(Consent::NotAsked, 0, std::nullopt, 0);
  checker.check_now();

  const UpdateStatus s = wait_for(checker, settled);
  EXPECT_EQ(s.state, State::CouldNotCheck);
  EXPECT_EQ(s.error, "timeout");
  EXPECT_FALSE(s.offer.has_value());
}

TEST(UpdateChecker, NoAutomaticFetchWithoutConsent) {
  FakeFetch fake;
  fake.result = feed(kTwoItemFeed);
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 1},
                        utc_midnight);
  checker.start(Consent::NotAsked, 0, std::nullopt, 0);
  std::this_thread::sleep_for(milliseconds(200));
  EXPECT_EQ(fake.calls.load(), 0);
  EXPECT_EQ(checker.status().state, State::Idle);
}

TEST(UpdateChecker, AutomaticFetchWhenDue) {
  FakeFetch fake;
  fake.result = feed(kTwoItemFeed);
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 1},
                        utc_midnight);
  checker.start(Consent::Yes, 0, std::nullopt, 0);

  const UpdateStatus s = wait_for(checker, settled, milliseconds(1000));
  ASSERT_EQ(s.state, State::Offer);
  // A check that is no longer due must not run again.
  std::this_thread::sleep_for(milliseconds(50));
  EXPECT_EQ(fake.calls.load(), 1);
}

TEST(UpdateChecker, LaunchCheckRunsWhateverLastCheckSays) {
  FakeFetch fake;
  fake.result = feed(kTwoItemFeed);
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 1},
                        utc_midnight);
  checker.start(Consent::Yes, kNow - 60, std::nullopt, 0);
  const UpdateStatus s = wait_for(checker, settled);
  EXPECT_EQ(s.state, State::Offer);
  EXPECT_EQ(fake.calls.load(), 1);
}

TEST(UpdateChecker, ConsentGivenLaterStartsTheCheck) {
  FakeFetch fake;
  fake.result = feed(kTwoItemFeed);
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 1},
                        utc_midnight);
  checker.start(Consent::NotAsked, 0, std::nullopt, 0);
  checker.set_consent(Consent::Yes);

  const UpdateStatus s = wait_for(checker, settled);
  EXPECT_EQ(s.state, State::Offer);
  EXPECT_EQ(fake.calls.load(), 1);
}

TEST(UpdateChecker, SkipHidesOffer) {
  FakeFetch fake;
  fake.result = feed(kTwoItemFeed);
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 1},
                        utc_midnight);
  checker.start(Consent::NotAsked, 0, std::nullopt, 0);
  checker.check_now();
  const UpdateStatus before = wait_for(checker, settled);
  ASSERT_EQ(before.state, State::Offer);

  checker.skip(Version{6, 10, 0});
  const UpdateStatus after = checker.status();
  EXPECT_EQ(after.state, State::UpToDate);
  EXPECT_FALSE(after.offer.has_value());
  EXPECT_GT(after.generation, before.generation);
}

TEST(UpdateChecker, FailedRecheckKeepsEarlierOffer) {
  FakeFetch fake;
  fake.then(feed(feed_of({"6.11.0"})));
  fake.result = FetchResult{false, 0, "", "timeout"};
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 10, 0},
                        utc_midnight);
  checker.start(Consent::NotAsked, 0, std::nullopt, 0);

  const UpdateStatus first = check_and_wait(checker, fake, 1);
  ASSERT_EQ(first.state, State::Offer);
  ASSERT_EQ(first.offer->version, (Version{6, 11, 0}));

  const UpdateStatus second = check_and_wait(checker, fake, 2);
  EXPECT_EQ(fake.calls.load(), 2);
  EXPECT_EQ(second.state, State::Offer);
  ASSERT_TRUE(second.offer.has_value());
  EXPECT_EQ(second.offer->version, (Version{6, 11, 0}));
  EXPECT_EQ(second.last_check, kNow);
}

TEST(UpdateChecker, SkipHidesOlderVersionsUntilNewerArrives) {
  FakeFetch fake;
  fake.then(feed(feed_of({"6.10.0", "6.10.1"})));
  fake.result = feed(feed_of({"6.10.0", "6.10.1", "6.10.2"}));
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 0},
                        utc_midnight);
  checker.start(Consent::NotAsked, 0, std::nullopt, 0);

  const UpdateStatus first = check_and_wait(checker, fake, 1);
  ASSERT_EQ(first.state, State::Offer);
  ASSERT_EQ(first.offer->version, (Version{6, 10, 1}));

  checker.skip(Version{6, 10, 1});
  const UpdateStatus skipped = checker.status();
  EXPECT_EQ(skipped.state, State::UpToDate);
  EXPECT_FALSE(skipped.offer.has_value());

  const UpdateStatus later = check_and_wait(checker, fake, 2);
  ASSERT_EQ(later.state, State::Offer);
  EXPECT_EQ(later.offer->version, (Version{6, 10, 2}));
}

TEST(UpdateChecker, PersistedSkipHidesOlderVersions) {
  FakeFetch fake;
  fake.result = feed(feed_of({"6.10.0", "6.10.1"}));
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 0},
                        utc_midnight);
  checker.start(Consent::NotAsked, 0, Version{6, 10, 1}, 0);
  EXPECT_EQ(check_and_wait(checker, fake, 1).state, State::UpToDate);
}

TEST(UpdateChecker, SkippedAtStartIsNotOffered) {
  FakeFetch fake;
  fake.result = feed(kTwoItemFeed);
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 1},
                        utc_midnight);
  checker.start(Consent::NotAsked, 0, Version{6, 10, 0}, 0);
  checker.check_now();
  EXPECT_EQ(wait_for(checker, settled).state, State::UpToDate);
}

TEST(UpdateChecker, GenerationMovesOnEveryChange) {
  // The fetch holds until released, so the Checking state can be seen.
  std::atomic<bool> release{false};
  FetchFn gated = [&release](const std::string&,
                             const std::atomic<bool>& cancel) {
    while (!release.load() && !cancel.load()) {
      std::this_thread::sleep_for(milliseconds(1));
    }
    return feed(kTwoItemFeed);
  };
  UpdateChecker checker(gated, clock_at(kNow), Version{6, 9, 1}, utc_midnight);
  const uint64_t g0 = checker.status().generation;
  checker.start(Consent::NotAsked, 0, std::nullopt, 0);
  EXPECT_EQ(checker.status().generation, g0);  // start() shows nothing new

  checker.check_now();
  const UpdateStatus checking = wait_for(checker, [](const UpdateStatus& s) {
    return s.state == State::Checking;
  });
  ASSERT_EQ(checking.state, State::Checking);
  EXPECT_EQ(checking.generation, g0 + 1);

  release = true;
  const UpdateStatus offer = wait_for(checker, settled);
  ASSERT_EQ(offer.state, State::Offer);
  EXPECT_EQ(offer.generation, g0 + 2);

  checker.skip(Version{6, 9, 0});  // only the skipped version changes
  EXPECT_EQ(checker.status().generation, g0 + 3);
  checker.skip(Version{6, 10, 0});
  EXPECT_EQ(checker.status().state, State::UpToDate);
  EXPECT_EQ(checker.status().generation, g0 + 4);
}

TEST(UpdateChecker, FutureLastCheckDoesNotRefetchInALoop) {
  FakeFetch fake;
  fake.result = FetchResult{false, 0, "", "timeout"};
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 1},
                        utc_midnight);
  // A saved last_check ahead of the clock makes the first check due...
  checker.start(Consent::Yes, kNow + 100000, std::nullopt, 0);
  const UpdateStatus s = wait_for(checker, settled);
  EXPECT_EQ(s.state, State::CouldNotCheck);
  // ...but its failure must not leave it due.
  std::this_thread::sleep_for(milliseconds(200));
  EXPECT_EQ(fake.calls.load(), 1);
}

// Moves the fake clock to `t` and wakes the worker to look at it.
void move_clock(UpdateChecker& checker, std::atomic<int64_t>& now, int64_t t) {
  now = t;
  checker.set_consent(Consent::Yes);
}

// Waits until the fetch has been called `n` times and the check settled.
void wait_calls(const UpdateChecker& checker, const FakeFetch& fake, int n) {
  wait_for(checker, [&fake, n](const UpdateStatus& s) {
    return fake.calls.load() >= n && settled(s);
  });
}

TEST(UpdateChecker, FailedCheckWaitsForTheNextSlot) {
  FakeFetch fake;
  fake.result = FetchResult{false, 0, "", "timeout"};
  std::atomic<int64_t> now{kDay + (9 * kHour)};  // launched at 09:00
  UpdateChecker checker(
      fake.fn(), [&now] { return now.load(); }, Version{6, 9, 1}, utc_midnight);
  checker.start(Consent::Yes, 0, std::nullopt, 30);
  std::this_thread::sleep_for(milliseconds(50));
  EXPECT_EQ(fake.calls.load(), 0);  // the launch check waits 30 s

  move_clock(checker, now, kDay + (9 * kHour) + 30);
  wait_calls(checker, fake, 1);
  ASSERT_EQ(fake.calls.load(), 1);
  EXPECT_EQ(checker.status().state, State::CouldNotCheck);

  // Failed: no retry before the next slot at 14:00:20.
  move_clock(checker, now, kDay + (14 * kHour) + 19);
  std::this_thread::sleep_for(milliseconds(100));
  EXPECT_EQ(fake.calls.load(), 1);

  move_clock(checker, now, kDay + (14 * kHour) + 20);
  wait_calls(checker, fake, 2);
  EXPECT_EQ(fake.calls.load(), 2);
}

// A launch at 23:30 is the day's only check, and 00:00 is exactly
// kMinCheckGapSec after it, so the new day's first check runs at midnight.
TEST(UpdateChecker, RunningIntoANewDayStartsItsSlotsAtMidnight) {
  FakeFetch fake;
  fake.result = feed(kTwoItemFeed);
  const int64_t midnight = kDay + (24 * kHour);
  std::atomic<int64_t> now{midnight - (30 * 60)};  // launched at 23:30
  UpdateChecker checker(
      fake.fn(), [&now] { return now.load(); }, Version{6, 9, 1}, utc_midnight);
  checker.start(Consent::Yes, 0, std::nullopt, 0);
  wait_calls(checker, fake, 1);  // the launch check, the day's only one
  ASSERT_EQ(fake.calls.load(), 1);

  move_clock(checker, now, midnight - 1);
  std::this_thread::sleep_for(milliseconds(50));
  EXPECT_EQ(fake.calls.load(), 1);

  move_clock(checker, now, midnight);  // 00:00, no extra delay
  wait_calls(checker, fake, 2);
  EXPECT_EQ(fake.calls.load(), 2);

  move_clock(checker, now, midnight + (8 * kHour) - 1);
  std::this_thread::sleep_for(milliseconds(50));
  EXPECT_EQ(fake.calls.load(), 2);
  move_clock(checker, now, midnight + (8 * kHour));  // 08:00
  wait_calls(checker, fake, 3);
  EXPECT_EQ(fake.calls.load(), 3);

  move_clock(checker, now, midnight + (16 * kHour));  // 16:00
  wait_calls(checker, fake, 4);
  EXPECT_EQ(fake.calls.load(), 4);
}

// The minimum gap holds across midnight too: a launch check at 23:50:30
// drops the 00:00 check, and the new day goes on with its later slots.
TEST(UpdateChecker, MidnightCheckTooSoonAfterTheLastOneIsDropped) {
  FakeFetch fake;
  fake.result = feed(kTwoItemFeed);
  const int64_t midnight = kDay + (24 * kHour);
  std::atomic<int64_t> now{midnight - (10 * 60)};  // launched at 23:50
  UpdateChecker checker(
      fake.fn(), [&now] { return now.load(); }, Version{6, 9, 1}, utc_midnight);
  checker.start(Consent::Yes, 0, std::nullopt, 30);

  move_clock(checker, now, midnight - (10 * 60) + 30);  // 23:50:30
  wait_calls(checker, fake, 1);
  ASSERT_EQ(fake.calls.load(), 1);

  move_clock(checker, now, midnight);  // 00:00: 9.5 minutes later
  std::this_thread::sleep_for(milliseconds(100));
  EXPECT_EQ(fake.calls.load(), 1);
  move_clock(checker, now, midnight + (8 * kHour) - 1);
  std::this_thread::sleep_for(milliseconds(50));
  EXPECT_EQ(fake.calls.load(), 1);

  move_clock(checker, now, midnight + (8 * kHour));  // 08:00
  wait_calls(checker, fake, 2);
  EXPECT_EQ(fake.calls.load(), 2);

  move_clock(checker, now, midnight + (16 * kHour));  // 16:00
  wait_calls(checker, fake, 3);
  EXPECT_EQ(fake.calls.load(), 3);
}

// The schedule on its own, as the macOS back end uses it: no thread, the
// times given by hand.
TEST(CheckSchedule, LaunchThenTheThirdsThenEachMidnight) {
  const int64_t midnight = kDay + (24 * kHour);
  const int64_t launch = kDay + (6 * kHour);  // 06:00: thirds at 12:00, 18:00
  CheckSchedule s(launch, utc_midnight);
  ASSERT_TRUE(s.next_slot_in(launch - 30).has_value());
  EXPECT_EQ(*s.next_slot_in(launch - 30), 30);
  EXPECT_FALSE(s.next_slot_in(launch).has_value());  // the launch check
  EXPECT_EQ(*s.next_slot_in(launch + 1), (6 * kHour) - 1);
  EXPECT_FALSE(s.next_slot_in(kDay + (12 * kHour)).has_value());
  // Late for 18:00 (a sleeping laptop): one check, not one per slot missed.
  EXPECT_FALSE(s.next_slot_in(kDay + (20 * kHour)).has_value());
  EXPECT_EQ(*s.next_slot_in(kDay + (20 * kHour)), 4 * kHour);  // to 00:00
  EXPECT_FALSE(s.next_slot_in(midnight).has_value());
  EXPECT_EQ(*s.next_slot_in(midnight), 8 * kHour);
}

TEST(CheckSchedule, MidnightTooSoonAfterTheLastCheckIsDropped) {
  const int64_t midnight = kDay + (24 * kHour);
  const int64_t launch = midnight - (10 * 60);  // 23:50
  CheckSchedule s(launch, utc_midnight);
  EXPECT_FALSE(s.next_slot_in(launch).has_value());
  // 00:00 is 10 minutes on: dropped, the next is 08:00.
  ASSERT_TRUE(s.next_slot_in(midnight).has_value());
  EXPECT_EQ(*s.next_slot_in(midnight), 8 * kHour);
}

TEST(UpdateChecker, NextLocalMidnightIsTheStartOfTomorrow) {
  const int64_t m = next_local_midnight(kNow);
  EXPECT_GT(m, kNow);
  EXPECT_LE(m, kNow + (25 * kHour));  // a DST day can last 25 hours
  const auto t = static_cast<std::time_t>(m);
  std::tm tm{};
#ifdef _WIN32
  ASSERT_EQ(localtime_s(&tm, &t), 0);
#else
  ASSERT_NE(localtime_r(&t, &tm), nullptr);
#endif
  EXPECT_EQ(tm.tm_hour, 0);
  EXPECT_EQ(tm.tm_min, 0);
  EXPECT_EQ(tm.tm_sec, 0);
  // A time just before midnight belongs to the day that midnight ends.
  EXPECT_EQ(next_local_midnight(m - 1), m);
}

TEST(UpdateChecker, StopClosesTheHandleABlockedFetchWaitsOn) {
  // Like a real fetcher blocked in a network call: it ignores `cancel` and
  // returns only when its handle is closed, which only stop() can do.
  // It says when its slot exists, and the test waits for that: a stop()
  // that came first would find no handle to close and the join would hang.
  // (Waiting for State::Checking is not enough: it is set before the fetch
  // is called.) The loop does not watch begin_step(), so only the abort
  // can end it: that is what this test proves.
  static std::atomic<bool> closed;
  static std::atomic<bool> registered;
  closed = false;
  registered = false;
  FetchFn blocked = [](const std::string&, const std::atomic<bool>& cancel) {
    int handle = 0;
    const FetchAbortSlot slot(cancel, &handle,
                              [](void* /*h*/) { closed = true; });
    registered = true;
    while (!closed.load()) std::this_thread::sleep_for(milliseconds(1));
    return FetchResult{false, 0, "", "closed"};
  };
  UpdateChecker checker(blocked, clock_at(kNow), Version{6, 9, 1},
                        utc_midnight);
  checker.start(Consent::NotAsked, 0, std::nullopt, 0);
  checker.check_now();
  const auto deadline = std::chrono::steady_clock::now() + milliseconds(2000);
  while (!registered.load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(milliseconds(1));
  }
  if (!registered.load()) {
    // Let the fake go before failing: the checker's destructor stops it,
    // and a slot made after that stop() would never be closed. No failure
    // path may hang the suite.
    closed = true;
    FAIL() << "the fetch never registered its slot";
  }

  const auto t0 = std::chrono::steady_clock::now();
  checker.stop();
  EXPECT_LT(std::chrono::steady_clock::now() - t0, milliseconds(500));
  EXPECT_TRUE(closed.load());
}

TEST(UpdateChecker, StopDoesNotWaitForHungFetch) {
  std::atomic<bool> entered{false};
  FetchFn hung = [&entered](const std::string&,
                            const std::atomic<bool>& cancel) {
    entered = true;
    while (!cancel.load()) std::this_thread::sleep_for(milliseconds(1));
    return FetchResult{false, 0, "", "cancelled"};
  };
  UpdateChecker checker(hung, clock_at(kNow), Version{6, 9, 1}, utc_midnight);
  checker.start(Consent::NotAsked, 0, std::nullopt, 0);

  checker.check_now();
  // check_now() says Checking at once; wait for the fetch itself.
  wait_for(checker, [&entered](const UpdateStatus&) { return entered.load(); });
  ASSERT_TRUE(entered.load());

  // The worker can take time to start on a busy runner. Only time shutdown.
  const auto t0 = std::chrono::steady_clock::now();
  checker.stop();
  const auto took = std::chrono::steady_clock::now() - t0;
  EXPECT_LT(took, milliseconds(500));
}

TEST(UpdateChecker, StopDuringStartupDelayIsPrompt) {
  FakeFetch fake;
  fake.result = feed(kTwoItemFeed);
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 1},
                        utc_midnight);
  checker.start(Consent::Yes, 0, std::nullopt, 3600);
  const auto t0 = std::chrono::steady_clock::now();
  checker.stop();
  EXPECT_LT(std::chrono::steady_clock::now() - t0, milliseconds(500));
  EXPECT_EQ(fake.calls.load(), 0);
}

TEST(UpdateChecker, CheckNowSkipsTheStartupDelay) {
  FakeFetch fake;
  fake.result = feed(kTwoItemFeed);
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 1},
                        utc_midnight);
  checker.start(Consent::Yes, 0, std::nullopt, 3600);
  checker.check_now();
  EXPECT_EQ(wait_for(checker, settled).state, State::Offer);
}

// A fetch whose calls after the first block until release(), answering
// `later`; the first answers `first` at once.
struct GatedFetch {
  FetchResult first;
  FetchResult later;
  std::atomic<int> calls{0};
  std::atomic<int> waiting{0};

  void release() {
    {
      const std::scoped_lock lock(mu);
      open = true;
    }
    cv.notify_all();
  }

  FetchFn fn() {
    return [this](const std::string& /*url*/, const std::atomic<bool>&) {
      if (++calls == 1) return first;
      std::unique_lock<std::mutex> lock(mu);
      ++waiting;
      cv.wait(lock, [this] { return open; });
      return later;
    };
  }

 private:
  std::mutex mu;
  std::condition_variable cv;
  bool open = false;
};

TEST(UpdateChecker, CheckNowReportsCheckingBeforeItReturns) {
  GatedFetch gated;
  gated.calls = 1;  // the first call waits too: the check cannot end early
  gated.later = feed(kTwoItemFeed);
  UpdateChecker checker(gated.fn(), clock_at(kNow), Version{6, 9, 1},
                        utc_midnight);
  checker.start(Consent::NotAsked, 0, std::nullopt, 3600);
  const UpdateStatus before = checker.status();
  ASSERT_EQ(before.state, State::Idle);

  checker.check_now();
  // No wait: the worker may not have woken yet.
  const UpdateStatus at_once = checker.status();
  EXPECT_EQ(at_once.state, State::Checking);
  EXPECT_GT(at_once.generation, before.generation);
  gated.release();
  EXPECT_EQ(wait_for(checker, settled).state, State::Offer);
}

TEST(UpdateChecker, CheckNowAfterAnOfferReportsChecking) {
  GatedFetch gated;  // holds the second check until its state was read
  gated.first = feed(kTwoItemFeed);
  gated.later = feed(kTwoItemFeed);
  UpdateChecker checker(gated.fn(), clock_at(kNow), Version{6, 9, 1},
                        utc_midnight);
  checker.start(Consent::NotAsked, 0, std::nullopt, 3600);
  checker.check_now();
  ASSERT_EQ(wait_for(checker, settled).state, State::Offer);
  checker.check_now();
  // Not the Offer from before the request.
  EXPECT_EQ(checker.status().state, State::Checking);
  gated.release();
  EXPECT_EQ(wait_for(checker, settled).state, State::Offer);
}

TEST(UpdateChecker, SkipDuringARecheckDropsTheKeptOffer) {
  GatedFetch gated;
  gated.first = feed(feed_of({"6.11.0"}));
  gated.later = FetchResult{false, 0, "", "timeout"};
  UpdateChecker checker(gated.fn(), clock_at(kNow), Version{6, 10, 0},
                        utc_midnight);
  checker.start(Consent::NotAsked, 0, std::nullopt, 3600);
  checker.check_now();
  ASSERT_EQ(wait_for(checker, settled).state, State::Offer);

  // The recheck blocks in its fetch; the offer is kept meanwhile.
  checker.check_now();
  const UpdateStatus during = wait_for(
      checker, [&gated](const UpdateStatus&) { return gated.waiting > 0; });
  ASSERT_EQ(gated.waiting.load(), 1);
  ASSERT_EQ(during.state, State::Checking);
  ASSERT_TRUE(during.offer.has_value());

  checker.skip(Version{6, 11, 0});
  const UpdateStatus skipped = checker.status();
  EXPECT_EQ(skipped.state, State::Checking);
  EXPECT_FALSE(skipped.offer.has_value());
  EXPECT_GT(skipped.generation, during.generation);

  // The recheck fails: the skipped offer does not come back with it.
  gated.release();
  const UpdateStatus after = wait_for(checker, settled);
  EXPECT_EQ(after.state, State::CouldNotCheck);
  EXPECT_FALSE(after.offer.has_value());
  checker.stop();
}

TEST(UpdateChecker, ClearSkipDuringFailedRecheckRestoresTheCachedOffer) {
  GatedFetch gated;
  gated.first = feed(feed_of({"6.11.0"}));
  gated.later = FetchResult{false, 0, "", "timeout"};
  UpdateChecker checker(gated.fn(), clock_at(kNow), Version{6, 10, 0},
                        utc_midnight);
  checker.start(Consent::NotAsked, 0, Version{6, 11, 0}, 3600);
  checker.check_now();
  ASSERT_EQ(wait_for(checker, settled).state, State::UpToDate);
  checker.check_now();
  checker.clear_skip();
  EXPECT_EQ(checker.status().state, State::Checking);
  gated.release();
  EXPECT_EQ(wait_for(checker, settled).state, State::Offer);
}

// --- What every real fetcher does with the bytes and status it got. ---

#ifdef _WIN32
TEST(UpdateCheckerFetch, StopCancelsAnUnansweredWinHttpHandshake) {
  ASSERT_TRUE(net::startup());
  const auto listener = net::listen_ipv4("127.0.0.1", 0, 1);
  ASSERT_NE(listener.socket, net::kInvalidSocket);
  const std::string url =
      "https://127.0.0.1:" + std::to_string(listener.port) + "/";
  UpdateChecker checker(
      [&url](const std::string&, const std::atomic<bool>& cancel) {
        return update_fetch_https(url, cancel);
      },
      clock_at(kNow), Version{6, 10, 0}, utc_midnight);
  checker.start(Consent::NotAsked, 0, std::nullopt, 3600);
  checker.check_now();
  // Wait for the TLS ClientHello, then leave the socket open and silent.
  // This proves the request reached WinHTTP and the server before stop().
  net::Socket client = net::kInvalidSocket;
  if (net::wait_readable(listener.socket, 5000)) {
    client = net::accept_client(listener.socket);
  }
  EXPECT_NE(client, net::kInvalidSocket);
  if (client != net::kInvalidSocket) {
    std::uint8_t first = 0;
    EXPECT_TRUE(net::wait_readable(client, 5000));
    EXPECT_EQ(1u, net::recv_some(client, &first, 1).bytes);
    EXPECT_EQ(0x16, first);
  }
  const auto start = std::chrono::steady_clock::now();
  checker.stop();
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(2));
  if (client != net::kInvalidSocket) net::close_socket(client);
  net::close_socket(listener.socket);
  net::cleanup();
}
#endif

TEST(UpdateCheckerFetch, AppendKeepsAtMostOneByteOverTheCap) {
  std::string body;
  const std::string chunk(update::kMaxFeedBytes, 'x');
  EXPECT_TRUE(update_fetch_append(body, chunk.data(), chunk.size()));
  EXPECT_EQ(body.size(), update::kMaxFeedBytes);
  EXPECT_FALSE(update_fetch_append(body, chunk.data(), chunk.size()));
  EXPECT_EQ(body.size(), update::kMaxFeedBytes + 1);
}

TEST(UpdateCheckerFetch, ResultOkOnlyFor200UnderTheCap) {
  const std::atomic<bool> go{false};
  const FetchResult ok = update_fetch_result(go, "", 200, "<rss/>");
  EXPECT_TRUE(ok.ok);
  EXPECT_EQ(ok.http_status, 200);
  EXPECT_EQ(ok.body, "<rss/>");

  const FetchResult not_found = update_fetch_result(go, "", 404, "nope");
  EXPECT_FALSE(not_found.ok);
  EXPECT_EQ(not_found.error, "HTTP 404");

  const FetchResult net = update_fetch_result(go, "could not connect", 0, "");
  EXPECT_FALSE(net.ok);
  EXPECT_EQ(net.error, "could not connect");

  const FetchResult big = update_fetch_result(
      go, "write aborted", 200, std::string(update::kMaxFeedBytes + 1, 'x'));
  EXPECT_FALSE(big.ok);
  EXPECT_EQ(big.error, "response too large");
  EXPECT_TRUE(big.body.empty());
}

int g_closes = 0;
void count_close(void* /*handle*/) { ++g_closes; }

TEST(UpdateCheckerFetch, AbortClosesOnceAndEndsTheSteps) {
  g_closes = 0;
  std::atomic<bool> cancel{false};
  int handle = 0;
  {
    FetchAbortSlot slot(cancel, &handle, count_close);
    EXPECT_EQ(slot.begin_step(), &handle);
    cancel = true;
    EXPECT_EQ(slot.begin_step(), nullptr);  // cancelled: no further step
    update_fetch_abort(cancel);
    EXPECT_EQ(g_closes, 1);
    update_fetch_abort(cancel);
    EXPECT_EQ(g_closes, 1);
    EXPECT_EQ(slot.begin_step(), nullptr);
  }
  EXPECT_EQ(g_closes, 1);  // the destructor does not close it again
}

TEST(UpdateCheckerFetch, SlotClosesItsHandleWhenNeverAborted) {
  g_closes = 0;
  const std::atomic<bool> cancel{false};
  int handle = 0;
  {
    FetchAbortSlot slot(cancel, &handle, count_close);
    EXPECT_EQ(slot.begin_step(), &handle);
    EXPECT_EQ(g_closes, 0);
  }
  EXPECT_EQ(g_closes, 1);
}

TEST(UpdateCheckerFetch, AbortTouchesOnlyFetchesWithThatFlag) {
  g_closes = 0;
  const std::atomic<bool> mine{false};
  const std::atomic<bool> other{false};
  int a = 0;
  int b = 0;
  {
    FetchAbortSlot slot_a(mine, &a, count_close);
    FetchAbortSlot slot_b(other, &b, count_close);
    update_fetch_abort(mine);
    EXPECT_EQ(g_closes, 1);
    EXPECT_EQ(slot_a.begin_step(), nullptr);
    EXPECT_EQ(slot_b.begin_step(), &b);
  }
  EXPECT_EQ(g_closes, 2);
}

TEST(UpdateCheckerFetch, CancelledTransferIsNotOk) {
  const std::atomic<bool> stop{true};
  const FetchResult r = update_fetch_result(stop, "", 200, "<rss/>");
  EXPECT_FALSE(r.ok);
  EXPECT_EQ(r.error, "cancelled");
}

}  // namespace
