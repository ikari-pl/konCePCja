/* The update checker thread, driven by a fake fetch and a fake clock, and
 * the transfer rules every real fetcher shares (size cap, cancel, status).
 * Nothing here reaches the network. State changes are awaited by polling
 * status() with a deadline, never by a bare sleep.
 */

#include "update_check.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <initializer_list>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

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

std::function<int64_t()> clock_at(int64_t t) {
  return [t] { return t; };
}

TEST(UpdateChecker, OfferFromFeed) {
  FakeFetch fake;
  fake.result = feed(kTwoItemFeed);
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 1});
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
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 10, 0});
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
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 1});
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
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 1});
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
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 1});
  checker.start(Consent::NotAsked, 0, std::nullopt, 0);
  std::this_thread::sleep_for(milliseconds(200));
  EXPECT_EQ(fake.calls.load(), 0);
  EXPECT_EQ(checker.status().state, State::Idle);
}

TEST(UpdateChecker, AutomaticFetchWhenDue) {
  FakeFetch fake;
  fake.result = feed(kTwoItemFeed);
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 1});
  checker.start(Consent::Yes, 0, std::nullopt, 0);

  const UpdateStatus s = wait_for(checker, settled, milliseconds(1000));
  ASSERT_EQ(s.state, State::Offer);
  // A check that is no longer due must not run again.
  std::this_thread::sleep_for(milliseconds(50));
  EXPECT_EQ(fake.calls.load(), 1);
}

TEST(UpdateChecker, NotDueWhenCheckedRecently) {
  FakeFetch fake;
  fake.result = feed(kTwoItemFeed);
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 1});
  checker.start(Consent::Yes, kNow - 60, std::nullopt, 0);
  std::this_thread::sleep_for(milliseconds(100));
  EXPECT_EQ(fake.calls.load(), 0);
  EXPECT_EQ(checker.status().last_check, kNow - 60);
}

TEST(UpdateChecker, ConsentGivenLaterStartsTheCheck) {
  FakeFetch fake;
  fake.result = feed(kTwoItemFeed);
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 1});
  checker.start(Consent::NotAsked, 0, std::nullopt, 0);
  checker.set_consent(Consent::Yes);

  const UpdateStatus s = wait_for(checker, settled);
  EXPECT_EQ(s.state, State::Offer);
  EXPECT_EQ(fake.calls.load(), 1);
}

TEST(UpdateChecker, SkipHidesOffer) {
  FakeFetch fake;
  fake.result = feed(kTwoItemFeed);
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 1});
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
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 10, 0});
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
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 0});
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
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 0});
  checker.start(Consent::NotAsked, 0, Version{6, 10, 1}, 0);
  EXPECT_EQ(check_and_wait(checker, fake, 1).state, State::UpToDate);
}

TEST(UpdateChecker, SkippedAtStartIsNotOffered) {
  FakeFetch fake;
  fake.result = feed(kTwoItemFeed);
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 1});
  checker.start(Consent::NotAsked, 0, Version{6, 10, 0}, 0);
  checker.check_now();
  EXPECT_EQ(wait_for(checker, settled).state, State::UpToDate);
}

TEST(UpdateChecker, GenerationMovesOnEveryChange) {
  FakeFetch fake;
  fake.result = feed(kTwoItemFeed);
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 1});
  const uint64_t g0 = checker.status().generation;
  checker.start(Consent::NotAsked, 0, std::nullopt, 0);
  checker.check_now();
  const UpdateStatus s = wait_for(checker, settled);
  // Idle -> Checking -> Offer: two changes.
  EXPECT_GE(s.generation, g0 + 2);
}

TEST(UpdateChecker, StopDoesNotWaitForHungFetch) {
  std::atomic<bool> entered{false};
  FetchFn hung = [&entered](const std::string&,
                            const std::atomic<bool>& cancel) {
    entered = true;
    while (!cancel.load()) std::this_thread::sleep_for(milliseconds(1));
    return FetchResult{false, 0, "", "cancelled"};
  };
  UpdateChecker checker(hung, clock_at(kNow), Version{6, 9, 1});
  checker.start(Consent::NotAsked, 0, std::nullopt, 0);

  const auto t0 = std::chrono::steady_clock::now();
  checker.check_now();
  wait_for(checker,
           [](const UpdateStatus& s) { return s.state == State::Checking; });
  checker.stop();
  const auto took = std::chrono::steady_clock::now() - t0;
  EXPECT_TRUE(entered.load());
  EXPECT_LT(took, milliseconds(500));
}

TEST(UpdateChecker, StopDuringStartupDelayIsPrompt) {
  FakeFetch fake;
  fake.result = feed(kTwoItemFeed);
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 1});
  checker.start(Consent::Yes, 0, std::nullopt, 3600);
  const auto t0 = std::chrono::steady_clock::now();
  checker.stop();
  EXPECT_LT(std::chrono::steady_clock::now() - t0, milliseconds(500));
  EXPECT_EQ(fake.calls.load(), 0);
}

TEST(UpdateChecker, CheckNowSkipsTheStartupDelay) {
  FakeFetch fake;
  fake.result = feed(kTwoItemFeed);
  UpdateChecker checker(fake.fn(), clock_at(kNow), Version{6, 9, 1});
  checker.start(Consent::Yes, 0, std::nullopt, 3600);
  checker.check_now();
  EXPECT_EQ(wait_for(checker, settled).state, State::Offer);
}

// --- What every real fetcher does with the bytes and status it got. ---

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

TEST(UpdateCheckerFetch, CancelledTransferIsNotOk) {
  const std::atomic<bool> stop{true};
  const FetchResult r = update_fetch_result(stop, "", 200, "<rss/>");
  EXPECT_FALSE(r.ok);
  EXPECT_EQ(r.error, "cancelled");
}

}  // namespace
