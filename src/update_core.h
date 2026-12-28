// The pure core of the update check: no network, no files, no clock.
//
// It parses release versions and the Sparkle appcast (an RSS feed listing
// releases), picks which release to offer, keeps feed links to an allow list,
// and holds the rules that decide whether a check may run at all. Everything
// the network and UI layers decide is decided here, so a unit test can cover
// it with inline strings.

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace update {

// The feed is refused unread past this size.
constexpr std::size_t kMaxFeedBytes = 256 * 1024;
// The launch check waits this long after startup.
constexpr int kStartupDelaySec = 30;
// A scheduled check closer than this to the previous one is dropped.
constexpr int64_t kMinCheckGapSec = 1800;
inline constexpr const char* kFeedUrl = "https://koncepcja.link/appcast.xml";

struct Version {
  int major = 0, minor = 0, patch = 0;

  bool operator<(const Version& o) const;
  bool operator==(const Version& o) const;
  // "6.10.0" (no "v").
  std::string to_string() const;
};

// "6.10.0" or "v6.10.0", exactly: three decimal numbers, nothing around them.
// Anything else ("latest", "6.10", "6.10.0-rc1", " 6.10.0") is nullopt.
std::optional<Version> parse_version(std::string_view s);

struct FeedItem {
  Version version;
  std::string link;        // <link>, entities decoded, not yet allow-listed
  std::string notes_link;  // <sparkle:releaseNotesLink>, same
};

// Each <item>'s sparkle:shortVersionString (attribute or element; only when
// it is absent, sparkle:version), <link> and <sparkle:releaseNotesLink>.
// Items without a valid version are skipped. Comments are ignored and CDATA
// text is taken as written. Input over kMaxFeedBytes, or with no "<rss" in
// its first 512 bytes (a captive-portal page, say), gives an empty vector.
std::vector<FeedItem> parse_appcast(std::string_view xml);

// The greatest version above `running` and above `skipped`: skipping a
// version also skips every older one, until a newer release appears.
std::optional<FeedItem> newest_offer(const std::vector<FeedItem>& items,
                                     const Version& running,
                                     const std::optional<Version>& skipped);

// `link` when it starts with an allowed prefix and the path after it cannot
// leave that prefix: no "." or ".." segment, no empty one, no %2e, %2f or %5c
// (any case), no backslash, "@", ":", "?" or "#", and no space or control
// character. Otherwise the GitHub release page of `v`.
std::string safe_link(const std::string& link, const Version& v);

// Stored in the config file as this int, so the width is part of the format.
// NOLINTNEXTLINE(performance-enum-size)
enum class Consent : int { NotAsked = -1, No = 0, Yes = 1 };

// The config file's int (-1, 0, 1) as a Consent; anything else is NotAsked.
Consent consent_from_int(int v);
inline int consent_to_int(Consent c) { return static_cast<int>(c); }

// The [updates] config section (CPC.updates). `skipped` is the version the
// user chose to skip ("" for none); `last_check` unix seconds, 64-bit so it
// survives 2038; `launches` the GUI starts a release build has counted.
struct Settings {
  Consent check = Consent::NotAsked;  // stored as consent_to_int()
  std::string skipped;
  int64_t last_check = 0;
  int launches = 0;
};

// Every switch that turns update checks off. Only a release build with all
// the others false may check.
struct Gate {
  bool release_build = false;
  bool headless = false;
  bool scripted_exit = false;
  bool no_dialogs = false;
  bool connect_frontend = false;
  bool env_no_update = false;
};

// Empty when allowed, otherwise the reason shown in Settings.
const char* updates_disabled_reason(const Gate& g);
bool updates_allowed(const Gate& g);

// The automatic checks of one day, in order: `start` (the launch check, or
// local midnight when the app runs into a new day), then two more at a third
// and two thirds of the way from `start` to `next_midnight`. A slot less
// than kMinCheckGapSec after the one before it, or past `next_midnight`, is
// dropped, so a launch at 23:50 gives the launch check alone. Times are
// seconds since the epoch.
std::vector<int64_t> day_slots(int64_t start, int64_t next_midnight);

// Ask from the second launch on, and only until the user has answered.
bool should_ask_consent(Consent c, int launches);

// The launch count after one more GUI launch: never below 1, and it stops
// at INT_MAX rather than wrapping.
int count_launch(int launches);

}  // namespace update
