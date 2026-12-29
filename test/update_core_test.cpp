/* The pure core of the update check: version parsing, the Sparkle appcast
 * reader, which release to offer, the link allow list and the rules that
 * decide whether a check may run at all. No test here touches the network;
 * every feed is an inline string, except the one tools/make_appcast.py
 * generates (tools/testdata/appcast/expected.xml).
 */

#include "update_core.h"

#include <gtest/gtest.h>

#include <fstream>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "updater.h"

namespace {

using update::Consent;
using update::FeedItem;
using update::Gate;
using update::Version;

constexpr const char* kTwoItemFeed =
    R"(<?xml version="1.0" encoding="utf-8"?>
<rss version="2.0" xmlns:sparkle="http://www.andymatuschak.org/xml-namespaces/sparkle">
  <channel>
    <title>konCePCja</title>
    <item>
      <title>6.10.0</title>
      <link>https://github.com/ikari-pl/konCePCja/releases/tag/v6.10.0</link>
      <sparkle:releaseNotesLink>https://koncepcja.link/notes/6.10.0</sparkle:releaseNotesLink>
      <enclosure url="https://example.invalid/a.dmg" sparkle:version="6.10.0" sparkle:shortVersionString="6.10.0" length="1" type="application/octet-stream"/>
    </item>
    <item>
      <title>6.9.1</title>
      <link>https://github.com/ikari-pl/konCePCja/releases/tag/v6.9.1</link>
      <sparkle:releaseNotesLink>https://koncepcja.link/notes/6.9.1?a=1&amp;b=2</sparkle:releaseNotesLink>
      <sparkle:version>6.9.1</sparkle:version>
    </item>
  </channel>
</rss>
)";

std::vector<FeedItem> items(std::initializer_list<Version> versions) {
  std::vector<FeedItem> out;
  for (const Version& v : versions) out.push_back(FeedItem{v, "", ""});
  return out;
}

TEST(UpdateCore, ParsesPlainAndVPrefixed) {
  const auto plain = update::parse_version("6.10.0");
  const auto prefixed = update::parse_version("v6.10.0");
  ASSERT_TRUE(plain.has_value());
  ASSERT_TRUE(prefixed.has_value());
  EXPECT_EQ(*plain, (Version{6, 10, 0}));
  EXPECT_EQ(*prefixed, (Version{6, 10, 0}));
  EXPECT_EQ(plain->to_string(), "6.10.0");

  EXPECT_FALSE(update::parse_version("latest").has_value());
  EXPECT_FALSE(update::parse_version("6.10").has_value());
  EXPECT_FALSE(update::parse_version("6.10.0-rc1").has_value());
  EXPECT_FALSE(update::parse_version(" 6.10.0").has_value());
  EXPECT_FALSE(update::parse_version("6.10.0 ").has_value());
  EXPECT_FALSE(update::parse_version("").has_value());
  EXPECT_FALSE(update::parse_version("6..0").has_value());
  EXPECT_FALSE(update::parse_version("99999999999.0.0").has_value());
}

TEST(UpdateCore, ComparesNumerically) {
  EXPECT_TRUE((Version{6, 9, 1} < Version{6, 10, 0}));
  EXPECT_FALSE((Version{6, 10, 0} < Version{6, 9, 1}));
  EXPECT_FALSE((Version{6, 10, 0} < Version{6, 10, 0}));
}

TEST(UpdateCore, ParsesTwoItemFeed) {
  const auto feed = update::parse_appcast(kTwoItemFeed);
  ASSERT_EQ(feed.size(), 2u);
  EXPECT_EQ(feed[0].version, (Version{6, 10, 0}));
  EXPECT_EQ(feed[0].link,
            "https://github.com/ikari-pl/konCePCja/releases/tag/v6.10.0");
  EXPECT_EQ(feed[0].notes_link, "https://koncepcja.link/notes/6.10.0");
  EXPECT_EQ(feed[1].version, (Version{6, 9, 1}));
  EXPECT_EQ(feed[1].link,
            "https://github.com/ikari-pl/konCePCja/releases/tag/v6.9.1");
  EXPECT_EQ(feed[1].notes_link, "https://koncepcja.link/notes/6.9.1?a=1&b=2");
}

TEST(UpdateCore, SkipsItemWithoutVersionAndLatestTag) {
  const std::string xml =
      "<rss version='2.0'><channel>"
      "<item><link>https://koncepcja.link/a</link>"
      "<enclosure sparkle:shortVersionString='latest' url='x'/></item>"
      "<item><link>https://koncepcja.link/b</link></item>"
      "<item><link>https://koncepcja.link/c</link>"
      "<enclosure sparkle:shortVersionString='v6.11.0'/></item>"
      "</channel></rss>";
  const auto feed = update::parse_appcast(xml);
  ASSERT_EQ(feed.size(), 1u);
  EXPECT_EQ(feed[0].version, (Version{6, 11, 0}));
  EXPECT_EQ(feed[0].link, "https://koncepcja.link/c");
}

TEST(UpdateCore, HtmlPageIsNotAFeed) {
  EXPECT_TRUE(update::parse_appcast("<html><body>Login to Wi-Fi</body></html>")
                  .empty());
}

TEST(UpdateCore, OversizedFeedIsRejected) {
  std::string xml = kTwoItemFeed;
  ASSERT_FALSE(update::parse_appcast(xml).empty());
  xml.append(update::kMaxFeedBytes + 1 - xml.size(), ' ');
  ASSERT_EQ(xml.size(), update::kMaxFeedBytes + 1);
  EXPECT_TRUE(update::parse_appcast(xml).empty());
}

TEST(UpdateCore, FeedOfExactlyMaxBytesIsAccepted) {
  std::string xml = kTwoItemFeed;
  xml.append(update::kMaxFeedBytes - xml.size(), ' ');
  ASSERT_EQ(xml.size(), update::kMaxFeedBytes);
  EXPECT_EQ(update::parse_appcast(xml).size(), 2u);
}

TEST(UpdateCore, CommentedOutItemIsIgnored) {
  const std::string xml =
      "<rss version='2.0'><channel>"
      "<!-- <item><link>https://koncepcja.link/hidden</link>"
      "<sparkle:version>9.0.0</sparkle:version></item> -->"
      "<item><link>https://koncepcja.link/a</link>"
      "<!-- <sparkle:version>8.0.0</sparkle:version> -->"
      "<sparkle:version>6.11.0</sparkle:version></item>"
      "</channel></rss>";
  const auto feed = update::parse_appcast(xml);
  ASSERT_EQ(feed.size(), 1u);
  EXPECT_EQ(feed[0].version, (Version{6, 11, 0}));
  EXPECT_FALSE(
      update::newest_offer(feed, Version{6, 11, 0}, std::nullopt).has_value());
}

TEST(UpdateCore, CdataTextIsTakenAsWritten) {
  const std::string xml =
      "<rss version='2.0'><channel><item>"
      "<link><![CDATA[https://koncepcja.link/a?x=1&amp;y=<2>]]></link>"
      "<sparkle:releaseNotesLink><![CDATA[https://koncepcja.link/n]]>"
      "</sparkle:releaseNotesLink>"
      "<sparkle:version><![CDATA[6.11.0]]></sparkle:version>"
      "</item></channel></rss>";
  const auto feed = update::parse_appcast(xml);
  ASSERT_EQ(feed.size(), 1u);
  EXPECT_EQ(feed[0].version, (Version{6, 11, 0}));
  EXPECT_EQ(feed[0].link, "https://koncepcja.link/a?x=1&amp;y=<2>");
  EXPECT_EQ(feed[0].notes_link, "https://koncepcja.link/n");
}

TEST(UpdateCore, NewestAboveRunning) {
  const auto feed = items({{6, 9, 0}, {6, 10, 0}, {6, 9, 2}});
  const auto offer = update::newest_offer(feed, Version{6, 9, 1}, std::nullopt);
  ASSERT_TRUE(offer.has_value());
  EXPECT_EQ(offer->version, (Version{6, 10, 0}));

  EXPECT_FALSE(
      update::newest_offer(feed, Version{6, 10, 0}, std::nullopt).has_value());
}

TEST(UpdateCore, SkippedIsNotOffered) {
  const auto feed = items({{6, 9, 0}, {6, 10, 0}});
  EXPECT_FALSE(update::newest_offer(feed, Version{6, 9, 1}, Version{6, 10, 0})
                   .has_value());
}

TEST(UpdateCore, SkipHidesOlderVersionsToo) {
  const auto feed = items({{6, 10, 0}, {6, 10, 1}});
  EXPECT_FALSE(update::newest_offer(feed, Version{6, 9, 0}, Version{6, 10, 1})
                   .has_value());
  const auto later = items({{6, 10, 0}, {6, 10, 1}, {6, 10, 2}});
  const auto offer =
      update::newest_offer(later, Version{6, 9, 0}, Version{6, 10, 1});
  ASSERT_TRUE(offer.has_value());
  EXPECT_EQ(offer->version, (Version{6, 10, 2}));
}

TEST(UpdateCore, NewerThanSkippedIsOffered) {
  const auto feed = items({{6, 11, 0}, {6, 11, 1}});
  const auto offer =
      update::newest_offer(feed, Version{6, 10, 0}, Version{6, 11, 0});
  ASSERT_TRUE(offer.has_value());
  EXPECT_EQ(offer->version, (Version{6, 11, 1}));
}

TEST(UpdateCore, ForeignLinkFallsBackToReleasePage) {
  const Version v{6, 11, 1};
  const std::string fallback =
      "https://github.com/ikari-pl/konCePCja/releases/tag/v6.11.1";
  EXPECT_EQ(update::safe_link("http://github.com/ikari-pl/konCePCja/x", v),
            fallback);
  EXPECT_EQ(update::safe_link("https://evil.example/", v), fallback);
  EXPECT_EQ(update::safe_link("javascript:alert(1)", v), fallback);
  EXPECT_EQ(update::safe_link("https://github.com/ikari-pl/konCePCjaX/", v),
            fallback);
  EXPECT_EQ(update::safe_link("", v), fallback);
  EXPECT_EQ(update::safe_link("https://koncepcja.link/a b", v), fallback);
  EXPECT_EQ(update::safe_link("https://koncepcja.link/a\nb", v), fallback);
  EXPECT_EQ(update::safe_link("https://koncepcja.link/notes", v),
            "https://koncepcja.link/notes");
}

TEST(UpdateCore, LinkThatLeavesThePrefixFallsBack) {
  const Version v{6, 11, 1};
  const std::string fallback =
      "https://github.com/ikari-pl/konCePCja/releases/tag/v6.11.1";
  for (const char* bad : {
           "https://github.com/ikari-pl/konCePCja/../../evil/repo",
           "https://github.com/ikari-pl/konCePCja/releases/../../../evil",
           "https://github.com/ikari-pl/konCePCja/./releases",
           "https://github.com/ikari-pl/konCePCja/releases/..",
           "https://github.com/ikari-pl/konCePCja/releases/.",
           "https://github.com/ikari-pl/konCePCja/..",
           "https://github.com/ikari-pl/konCePCja/%2e%2e/evil",
           "https://github.com/ikari-pl/konCePCja/%2E%2E/evil",
           "https://github.com/ikari-pl/konCePCja/releases%2f..%2fevil",
           "https://github.com/ikari-pl/konCePCja/releases%2F",
           "https://github.com/ikari-pl/konCePCja/a%5cb",
           "https://github.com/ikari-pl/konCePCja/a%5Cb",
           "https://github.com/ikari-pl/konCePCja/a\\b",
           "https://github.com/ikari-pl/konCePCja/a@evil.example",
           "https://github.com/ikari-pl/konCePCja/a\tb",
           "https://github.com/ikari-pl/konCePCja/a\x7f",
           "https://github.com/ikari-pl/konCePCja/releases?x=1",
           "https://github.com/ikari-pl/konCePCja/releases#x",
           "https://github.com/ikari-pl/konCePCja//evil.example",
           "https://koncepcja.link/../evil",
           "https://koncepcja.link/%2e%2e/evil",
           "https://koncepcja.link/notes?x",
           "https://koncepcja.link/a:8080",
           "https://koncepcja.link:8443/notes",
       }) {
    EXPECT_EQ(update::safe_link(bad, v), fallback) << bad;
  }
}

TEST(UpdateCore, PlainLinksUnderThePrefixAreKept) {
  const Version v{6, 11, 1};
  for (const char* good : {
           "https://github.com/ikari-pl/konCePCja/releases/tag/v6.11.1",
           "https://github.com/ikari-pl/konCePCja/releases/",
           "https://github.com/ikari-pl/konCePCja/",
           "https://github.com/ikari-pl/konCePCja/releases/tag/v6.11.1.dmg",
           "https://koncepcja.link/notes/6.11.1.html",
           "https://koncepcja.link/",
           "https://koncepcja.link/a%20b",
       }) {
    EXPECT_EQ(update::safe_link(good, v), good);
  }
}

TEST(UpdateCore, GateEachSwitchTurnsItOff) {
  const Gate base{true, false, false, false, false, false};
  EXPECT_TRUE(update::updates_allowed(base));

  Gate g = base;
  g.headless = true;
  EXPECT_STREQ("Disabled in headless mode", update::updates_disabled_reason(g));
  EXPECT_FALSE(update::updates_allowed(g));
  g = base;
  g.scripted_exit = true;
  EXPECT_STREQ("Disabled for a scripted exit",
               update::updates_disabled_reason(g));
  EXPECT_FALSE(update::updates_allowed(g));
  g = base;
  g.no_dialogs = true;
  EXPECT_STREQ("Disabled by KONCPC_NO_DIALOGS",
               update::updates_disabled_reason(g));
  EXPECT_FALSE(update::updates_allowed(g));
  g = base;
  g.connect_frontend = true;
  EXPECT_STREQ("Disabled in --connect mode",
               update::updates_disabled_reason(g));
  EXPECT_FALSE(update::updates_allowed(g));
  g = base;
  g.env_no_update = true;
  EXPECT_STREQ("Disabled by KONCPC_NO_UPDATE_CHECK",
               update::updates_disabled_reason(g));
  EXPECT_FALSE(update::updates_allowed(g));

  g = base;
  g.release_build = false;
  EXPECT_FALSE(update::updates_allowed(g));
}

// 2023-11-14 00:00:00 UTC; the schedule only needs a day boundary.
constexpr int64_t kDay = 1'699'920'000;
constexpr int64_t kHour = 3600;

TEST(UpdateCore, LaunchAt9GivesThreeEvenSlots) {
  const int64_t start = kDay + (9 * kHour) + 30;  // 09:00:30
  const auto slots = update::day_slots(start, kDay + (24 * kHour));
  ASSERT_EQ(slots.size(), 3u);
  EXPECT_EQ(slots[0], start);
  EXPECT_EQ(slots[1], kDay + (14 * kHour) + 20);  // 14:00:20
  EXPECT_EQ(slots[2], kDay + (19 * kHour) + 10);  // 19:00:10
}

TEST(UpdateCore, LaunchLateInTheDayGivesTheLaunchSlotOnly) {
  const int64_t start = kDay + (23 * kHour) + (50 * 60) + 30;  // 23:50:30
  EXPECT_EQ(update::day_slots(start, kDay + (24 * kHour)),
            (std::vector<int64_t>{start}));
}

TEST(UpdateCore, NewDayFromMidnightGivesThirds) {
  const int64_t midnight = kDay + (24 * kHour);
  EXPECT_EQ(update::day_slots(midnight, midnight + (24 * kHour)),
            (std::vector<int64_t>{midnight, midnight + (8 * kHour),
                                  midnight + (16 * kHour)}));
}

TEST(UpdateCore, SlotsCloserThanTheMinimumGapAreDropped) {
  const int64_t midnight = kDay + (24 * kHour);
  // 3 * kMinCheckGapSec before midnight: each third is exactly the gap.
  const int64_t at_gap = midnight - (3 * update::kMinCheckGapSec);
  EXPECT_EQ(update::day_slots(at_gap, midnight).size(), 3u);
  // Three seconds later a third is 1799 s: the first extra slot is dropped,
  // and the second is measured from the launch slot, so it stays.
  const int64_t short_start = at_gap + 3;
  EXPECT_EQ(update::day_slots(short_start, midnight),
            (std::vector<int64_t>{short_start, short_start + (2 * 1799)}));
  // Under 1.5 gaps to midnight even the second third is too close.
  const int64_t late = midnight - (3 * update::kMinCheckGapSec / 2) + 3;
  EXPECT_EQ(update::day_slots(late, midnight), (std::vector<int64_t>{late}));
  // A start at or past midnight (a clock oddity) keeps the start alone.
  EXPECT_EQ(update::day_slots(midnight + 5, midnight),
            (std::vector<int64_t>{midnight + 5}));
}

TEST(UpdateCore, GateDefaultsToAllOff) {
  const Gate g{};
  EXPECT_FALSE(g.release_build);
  EXPECT_FALSE(g.headless);
  EXPECT_FALSE(g.env_no_update);
  EXPECT_FALSE(update::updates_allowed(g));
}

TEST(UpdateCore, ConsentAskedOnSecondLaunch) {
  EXPECT_FALSE(update::should_ask_consent(Consent::NotAsked, 1));
  EXPECT_TRUE(update::should_ask_consent(Consent::NotAsked, 2));
  EXPECT_FALSE(update::should_ask_consent(Consent::Yes, 5));
  EXPECT_FALSE(update::should_ask_consent(Consent::No, 5));
}

// The launch count only grows, and stops at INT_MAX instead of wrapping to
// a negative count. A negative count from a hand-edited file starts at 1.
TEST(UpdateCore, CountLaunchSaturates) {
  EXPECT_EQ(update::count_launch(0), 1);
  EXPECT_EQ(update::count_launch(1), 2);
  EXPECT_EQ(update::count_launch(std::numeric_limits<int>::max() - 1),
            std::numeric_limits<int>::max());
  EXPECT_EQ(update::count_launch(std::numeric_limits<int>::max()),
            std::numeric_limits<int>::max());
  EXPECT_EQ(update::count_launch(-7), 1);
}

// The gate a launch assembles (updater.h): a release GUI launch with no
// script and no switches set may check; each switch alone turns it off.
TEST(UpdaterGate, ReleaseGuiLaunchMayCheck) {
  UpdaterLaunch l;
  l.release_build = true;
  EXPECT_TRUE(update::updates_allowed(updater_gate(l)));
  // Off spellings of both switches leave it on.
  l.no_dialogs_env = "0";
  l.no_update_env = "false";
  EXPECT_TRUE(update::updates_allowed(updater_gate(l)));
  l.no_update_env = "";
  EXPECT_TRUE(update::updates_allowed(updater_gate(l)));
}

TEST(UpdaterGate, EachSwitchTurnsItOff) {
  const auto off_with = [](void (*set)(UpdaterLaunch&)) {
    UpdaterLaunch l;
    l.release_build = true;
    set(l);
    return !update::updates_allowed(updater_gate(l));
  };
  EXPECT_TRUE(off_with([](UpdaterLaunch& l) { l.release_build = false; }));
  EXPECT_TRUE(off_with([](UpdaterLaunch& l) { l.headless = true; }));
  EXPECT_TRUE(off_with([](UpdaterLaunch& l) { l.connect_frontend = true; }));
  EXPECT_TRUE(off_with([](UpdaterLaunch& l) { l.exit_after = true; }));
  EXPECT_TRUE(off_with([](UpdaterLaunch& l) { l.exit_on_break = true; }));
  EXPECT_TRUE(off_with([](UpdaterLaunch& l) { l.autocmd_exits = true; }));
  EXPECT_TRUE(off_with([](UpdaterLaunch& l) { l.no_dialogs_env = "1"; }));
  EXPECT_TRUE(off_with([](UpdaterLaunch& l) { l.no_update_env = "1"; }));
  EXPECT_TRUE(off_with([](UpdaterLaunch& l) { l.no_update_env = "YES"; }));
}

TEST(UpdaterGate, FieldsLandWhereTheyBelong) {
  UpdaterLaunch l;
  l.exit_on_break = true;
  l.no_update_env = "on";
  const Gate g = updater_gate(l);
  EXPECT_TRUE(g.scripted_exit);
  EXPECT_TRUE(g.env_no_update);
  EXPECT_FALSE(g.no_dialogs);
  EXPECT_FALSE(g.headless);
  EXPECT_FALSE(g.connect_frontend);
  EXPECT_EQ(g.release_build, kUpdaterBuilt);
}

TEST(UpdaterGate, RunningVersionIsThisBuilds) {
#ifdef KONCPC_VERSION_STRING
  EXPECT_EQ(update::parse_version(KONCPC_VERSION_STRING),
            updater_running_version());
#else
  EXPECT_EQ(Version{}, updater_running_version());
#endif
}

// A build without the updater still answers every seam call.
TEST(UpdaterGate, OffBackEndIsInert) {
  if (kUpdaterBuilt) GTEST_SKIP() << "this build links an updater back end";
  updater_start(Gate{});
  EXPECT_FALSE(updater_enabled());
  updater_check_now();
  updater_set_automatic(true);
  updater_skip_offer();
  updater_dismiss_offer();
  updater_poll();
  const UpdaterView v = updater_view();
  EXPECT_FALSE(v.enabled);
  EXPECT_EQ(v.state, UpdateStatus::State::Idle);
  EXPECT_TRUE(v.offered_version.empty());
  EXPECT_FALSE(v.ask_consent);
  updater_stop();
}

}  // namespace

// The makefile reads update::kFeedUrl from src/update_core.h with sed (for
// the bundle's SUFeedURL). That works only while the definition stays on
// one line, in this shape, with the value the code uses.
TEST(UpdateCore, FeedUrlIsOnOneLineTheMakefileCanRead) {
  std::ifstream header(std::string(KONCPC_SOURCE_DIR) + "/src/update_core.h");
  ASSERT_TRUE(header.is_open());
  const std::string expected = std::string(
                                   "inline constexpr const char* "
                                   "kFeedUrl = \"") +
                               update::kFeedUrl + "\";";
  int found = 0;
  std::string line;
  while (std::getline(header, line)) {
    if (line.find("kFeedUrl =") == std::string::npos) continue;
    ++found;
    EXPECT_EQ(expected, line);
  }
  EXPECT_EQ(1, found);
}

// tools/make_appcast.py's output for its fixture (tools/testdata/appcast/),
// read by this side's parser. tools/test_make_appcast.py regenerates the
// file and fails when it differs, so the generator and the parser are tested
// against one feed: what CI publishes is what the app reads.
TEST(UpdateCore, ParsesGeneratedFeed) {
  std::ifstream in(std::string(KONCPC_SOURCE_DIR) +
                   "/tools/testdata/appcast/expected.xml");
  ASSERT_TRUE(in.is_open());
  const std::string xml((std::istreambuf_iterator<char>(in)),
                        std::istreambuf_iterator<char>());
  const std::vector<FeedItem> feed = update::parse_appcast(xml);
  ASSERT_EQ(2u, feed.size());
  const std::string page =
      "https://github.com/ikari-pl/konCePCja/releases/tag/v";
  EXPECT_EQ((Version{6, 10, 0}), feed[0].version);
  EXPECT_EQ(page + "6.10.0", feed[0].link);
  EXPECT_EQ(page + "6.10.0", feed[0].notes_link);
  EXPECT_EQ((Version{6, 9, 0}), feed[1].version);
  EXPECT_EQ(page + "6.9.0", feed[1].link);
  for (const FeedItem& item : feed) {
    EXPECT_EQ(item.link, update::safe_link(item.link, item.version));
    EXPECT_EQ(item.notes_link,
              update::safe_link(item.notes_link, item.version));
  }

  const std::optional<FeedItem> offer =
      update::newest_offer(feed, Version{6, 9, 1}, std::nullopt);
  ASSERT_TRUE(offer.has_value());
  EXPECT_EQ((Version{6, 10, 0}), offer->version);
  EXPECT_EQ(page + "6.10.0", offer->link);
  EXPECT_FALSE(
      update::newest_offer(feed, Version{6, 10, 0}, std::nullopt).has_value());
}
