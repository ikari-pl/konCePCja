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
// At most one check per day.
constexpr int64_t kCheckIntervalSec = 86400;
// The first check waits this long after startup.
constexpr int kStartupDelaySec = 30;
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

// `link` when it starts with an allowed prefix (and holds no space or control
// character), otherwise the GitHub release page of `v`.
std::string safe_link(const std::string& link, const Version& v);

// Stored in the config file as this int, so the width is part of the format.
// NOLINTNEXTLINE(performance-enum-size)
enum class Consent : int { NotAsked = -1, No = 0, Yes = 1 };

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

bool updates_allowed(const Gate& g);

// True when the user said yes and a day has passed since `last_check`, or
// the clock went backwards past it. Times are seconds since the epoch.
bool check_due(Consent c, int64_t last_check, int64_t now);

// Ask from the second launch on, and only until the user has answered.
bool should_ask_consent(Consent c, int launches);

}  // namespace update
