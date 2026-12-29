/* The Windows/Linux updater back end (GenericUpdater, updater_generic_core.h)
 * driven by a fake fetch and a fixed clock, with its own settings in place
 * of CPC.updates. Nothing here reaches the network. State changes are
 * awaited by polling view() with a deadline.
 */

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>

#include "updater_generic_core.h"

namespace {

using std::chrono::milliseconds;
using update::Consent;
using State = UpdateStatus::State;

constexpr int64_t kNow = 1'700'000'000;

const update::Gate kOpen{true, false, false, false, false, false};

std::string feed_item(const char* version, const char* link,
                      const char* notes) {
  std::string xml = "<rss version='2.0'><channel><item><link>";
  xml += link;
  xml += "</link><sparkle:version>";
  xml += version;
  xml += "</sparkle:version>";
  if (notes != nullptr) {
    xml += "<sparkle:releaseNotesLink>";
    xml += notes;
    xml += "</sparkle:releaseNotesLink>";
  }
  return xml + "</item></channel></rss>";
}

const std::string kOfferFeed = feed_item(
    "6.11.0", "https://github.com/ikari-pl/konCePCja/releases/tag/v6.11.0",
    "https://koncepcja.link/notes/6.11.0");

struct Fixture {
  update::Settings settings;
  std::string body = kOfferFeed;
  std::atomic<int> calls{0};
  GenericUpdater updater{settings, deps()};

  GenericUpdater::Deps deps() {
    GenericUpdater::Deps d;
    d.fetch = [this](const std::string& /*url*/, const std::atomic<bool>&) {
      ++calls;
      return FetchResult{true, 200, body, ""};
    };
    d.now_unix = [] { return kNow; };
    d.next_midnight = [](int64_t t) { return ((t / 86400) + 1) * 86400; };
    d.running = update::Version{6, 10, 0};
    d.fetch_available = true;
    // Far away: only check_now() fetches.
    d.startup_delay_sec = 3600;
    return d;
  }

  // check_now(), then waits for the check to settle.
  UpdaterView check() {
    const int before = calls.load();
    updater.check_now();
    const auto deadline = std::chrono::steady_clock::now() + milliseconds(2000);
    UpdaterView v = updater.view();
    while (std::chrono::steady_clock::now() < deadline &&
           (calls.load() <= before || v.state == State::Checking ||
            v.state == State::Idle)) {
      std::this_thread::sleep_for(milliseconds(1));
      v = updater.view();
    }
    return v;
  }
};

TEST(GenericUpdater, ConsentComesFromTheSettings) {
  for (const Consent c : {Consent::NotAsked, Consent::No, Consent::Yes}) {
    Fixture f;
    f.settings.check = c;
    ASSERT_TRUE(f.updater.start(kOpen));
    EXPECT_TRUE(f.updater.enabled());
    EXPECT_EQ(c, f.updater.view().consent);
    f.updater.stop();
  }
}

TEST(GenericUpdater, ClosedGateStaysOffButShowsTheConsent) {
  Fixture f;
  f.settings.check = Consent::No;
  update::Gate closed = kOpen;
  closed.headless = true;
  EXPECT_FALSE(f.updater.start(closed));
  EXPECT_FALSE(f.updater.enabled());
  const UpdaterView v = f.updater.view();
  EXPECT_FALSE(v.enabled);
  EXPECT_EQ("Disabled in headless mode", v.disabled_reason);
  EXPECT_EQ(Consent::No, v.consent);
  EXPECT_FALSE(v.ask_consent);
  f.updater.check_now();  // a no-op without a checker
  EXPECT_EQ(0, f.calls.load());
}

TEST(GenericUpdater, AsksFromTheSecondLaunchUntilAnswered) {
  {
    Fixture f;
    f.settings.launches = 1;
    f.updater.start(kOpen);
    EXPECT_FALSE(f.updater.view().ask_consent);
  }
  {
    Fixture f;
    f.settings.launches = 2;
    f.updater.start(kOpen);
    EXPECT_TRUE(f.updater.view().ask_consent);
  }
  {
    Fixture f;
    f.settings.launches = 5;
    f.settings.check = Consent::No;
    f.updater.start(kOpen);
    EXPECT_FALSE(f.updater.view().ask_consent);
  }
}

TEST(GenericUpdater, SetAutomaticPersistsAndEndsThePrompt) {
  Fixture f;
  f.settings.launches = 2;
  f.updater.start(kOpen);
  const uint64_t before = f.updater.generation();
  ASSERT_TRUE(f.updater.view().ask_consent);

  f.updater.set_automatic(true);
  EXPECT_EQ(Consent::Yes, f.settings.check);
  UpdaterView v = f.updater.view();
  EXPECT_EQ(Consent::Yes, v.consent);
  EXPECT_FALSE(v.ask_consent);
  EXPECT_GT(f.updater.generation(), before);

  f.updater.set_automatic(false);
  EXPECT_EQ(Consent::No, f.settings.check);
  EXPECT_EQ(Consent::No, f.updater.view().consent);
}

TEST(GenericUpdater, SetAutomaticWithoutACheckerChangesNothing) {
  Fixture f;
  f.updater.set_automatic(true);
  EXPECT_EQ(Consent::NotAsked, f.settings.check);
}

TEST(GenericUpdater, PollCopiesTheCheckTime) {
  Fixture f;
  f.updater.start(kOpen);
  ASSERT_EQ(State::Offer, f.check().state);
  EXPECT_EQ(0, f.settings.last_check);
  f.updater.poll();
  EXPECT_EQ(kNow, f.settings.last_check);
}

TEST(GenericUpdater, SkipIsWrittenToTheSettings) {
  Fixture f;
  f.updater.start(kOpen);
  const UpdaterView offered = f.check();
  ASSERT_EQ(State::Offer, offered.state);
  ASSERT_EQ("6.11.0", offered.offered_version);

  f.updater.skip_offer();
  EXPECT_EQ("6.11.0", f.settings.skipped);
  const UpdaterView after = f.updater.view();
  EXPECT_EQ(State::UpToDate, after.state);
  EXPECT_EQ("6.11.0", after.skipped_version);
  EXPECT_TRUE(after.offered_version.empty());
  EXPECT_GT(after.generation, offered.generation);
}

TEST(GenericUpdater, SkippedSettingHidesTheOfferAtStart) {
  Fixture f;
  f.settings.skipped = "6.11.0";
  f.updater.start(kOpen);
  EXPECT_EQ(State::UpToDate, f.check().state);
}

TEST(GenericUpdater, ClearSkipRestoresTheOfferWithoutFetching) {
  Fixture f;
  f.settings.skipped = "6.11.0";
  f.updater.start(kOpen);
  ASSERT_EQ("6.11.0", f.updater.view().skipped_version);
  const UpdaterView hidden = f.check();
  ASSERT_EQ(State::UpToDate, hidden.state);
  f.updater.clear_skip();
  const UpdaterView restored = f.updater.view();
  EXPECT_TRUE(f.settings.skipped.empty());
  EXPECT_TRUE(restored.skipped_version.empty());
  EXPECT_GT(restored.generation, hidden.generation);
  EXPECT_EQ(State::Offer, restored.state);
  EXPECT_EQ("6.11.0", restored.offered_version);
  EXPECT_EQ(1, f.calls.load());
}

TEST(GenericUpdater, ClearBeforeFirstCheckKeepsTheCheckerIdle) {
  Fixture f;
  f.settings.skipped = "6.11.0";
  f.updater.start(kOpen);
  const uint64_t before = f.updater.generation();
  f.updater.clear_skip();
  EXPECT_GT(f.updater.generation(), before);
  EXPECT_EQ(State::Idle, f.updater.view().state);
  EXPECT_EQ(0, f.calls.load());
  EXPECT_EQ(State::Offer, f.check().state);
}

TEST(GenericUpdater, DismissIsForTheSessionOnly) {
  Fixture f;
  f.updater.start(kOpen);
  const UpdaterView offered = f.check();
  ASSERT_EQ(State::Offer, offered.state);
  EXPECT_FALSE(offered.dismissed);

  f.updater.dismiss_offer();
  const UpdaterView after = f.updater.view();
  EXPECT_TRUE(after.dismissed);
  EXPECT_GT(after.generation, offered.generation);
  // Nothing is stored: the next launch shows it again.
  EXPECT_TRUE(f.settings.skipped.empty());
  EXPECT_EQ(Consent::NotAsked, f.settings.check);
}

TEST(GenericUpdater, SkipAndDismissWithoutAnOfferDoNothing) {
  Fixture f;
  f.body = feed_item("6.10.0", "https://koncepcja.link/x", nullptr);
  f.updater.start(kOpen);
  ASSERT_EQ(State::UpToDate, f.check().state);
  const uint64_t before = f.updater.generation();
  f.updater.skip_offer();
  f.updater.dismiss_offer();
  EXPECT_TRUE(f.settings.skipped.empty());
  EXPECT_EQ(before, f.updater.generation());
}

TEST(GenericUpdater, GenerationNeverGoesBackAcrossStop) {
  Fixture f;
  f.updater.start(kOpen);
  f.check();
  const uint64_t running = f.updater.generation();
  EXPECT_EQ(running, f.updater.view().generation);

  f.updater.stop();
  const uint64_t stopped = f.updater.generation();
  EXPECT_GT(stopped, running);  // "enabled" went false
  EXPECT_EQ(stopped, f.updater.view().generation);
  EXPECT_FALSE(f.updater.view().enabled);

  f.updater.stop();  // a second stop changes nothing
  EXPECT_EQ(stopped, f.updater.generation());

  f.updater.start(kOpen);
  EXPECT_GT(f.updater.generation(), stopped);
}

TEST(GenericUpdater, StopSavesTheLastCheck) {
  Fixture f;
  f.updater.start(kOpen);
  f.check();
  f.updater.stop();  // no poll in between
  EXPECT_EQ(kNow, f.settings.last_check);
}

TEST(GenericUpdater, ViewLinksGoThroughSafeLink) {
  const std::string release =
      "https://github.com/ikari-pl/konCePCja/releases/tag/v6.11.0";
  {
    Fixture f;
    f.body = feed_item("6.11.0",
                       "https://github.com/ikari-pl/konCePCja/../../evil/repo",
                       "https://evil.example/notes");
    f.updater.start(kOpen);
    const UpdaterView v = f.check();
    ASSERT_EQ(State::Offer, v.state);
    EXPECT_EQ(release, v.link);
    EXPECT_EQ(release, v.notes_link);
  }
  {
    Fixture f;  // allowed links are kept as written
    f.updater.start(kOpen);
    const UpdaterView v = f.check();
    ASSERT_EQ(State::Offer, v.state);
    EXPECT_EQ(release, v.link);
    EXPECT_EQ("https://koncepcja.link/notes/6.11.0", v.notes_link);
  }
  {
    Fixture f;  // no notes link in the feed: none in the view
    f.body = feed_item("6.11.0", "https://koncepcja.link/x", nullptr);
    f.updater.start(kOpen);
    const UpdaterView v = f.check();
    ASSERT_EQ(State::Offer, v.state);
    EXPECT_TRUE(v.notes_link.empty());
  }
}

TEST(GenericUpdater, FetchAvailableComesFromTheDeps) {
  update::Settings settings;
  GenericUpdater::Deps d;
  d.fetch = [](const std::string&, const std::atomic<bool>&) {
    return FetchResult{};
  };
  d.now_unix = [] { return kNow; };
  d.fetch_available = false;
  GenericUpdater u(settings, d);
  EXPECT_FALSE(u.view().fetch_available);
}

}  // namespace
