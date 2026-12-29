// What the update UI shows, as pure functions of an UpdaterView: the topbar
// notice (design §5.3), the consent question and the Settings status line
// (§5.4). The ImGui code in imgui_ui.cpp draws what these return, so a test
// can check the words without rendering.

#pragma once

#include <cstdint>
#include <ctime>
#include <string>
#include <vector>

#include "update_core.h"
#include "updater.h"

// Sparkle owns the notice and the consent prompt on macOS (design §5.2), so
// the topbar draws them only elsewhere. The Settings group and the palette
// entry show on every platform.
#ifdef __APPLE__
inline constexpr bool kUpdateNoticeInApp = false;
#else
inline constexpr bool kUpdateNoticeInApp = true;
#endif

// Set by debian/rules (make KONCPC_PACKAGED_DEB=1): the package manager owns
// this install, so the notice offers the .deb rather than an update.
#ifdef KONCPC_PACKAGED_DEB
inline constexpr bool kUpdateDebBuild = true;
#else
inline constexpr bool kUpdateDebBuild = false;
#endif

inline constexpr const char* kUpdateWhatsNew = "What's new";
inline constexpr const char* kUpdateInstall = "Install update";
inline constexpr const char* kUpdateDownload = "Download";
inline constexpr const char* kUpdateDownloadDeb = "Download the .deb";
inline constexpr const char* kUpdateSkip = "Skip this version";
inline constexpr const char* kUpdateDismiss = "\xe2\x9c\x95";  // U+2715 ✕
inline constexpr const char* kUpdateConsentQuestion =
    "Check for new versions automatically?";
inline constexpr const char* kUpdateNotAvailable =
    "Not available in this build";

// The notice, part by part: the sentence, then each link in order, ending
// with the dismiss cross. Empty when there is no offer or the user closed
// it. "What's new" is left out when the feed gave no notes link.
inline std::vector<std::string> update_notice_parts(const UpdaterView& v,
                                                    bool deb_build) {
  if (v.offered_version.empty() || v.dismissed) return {};
  std::vector<std::string> parts;
  parts.push_back("konCePCja " + v.offered_version + " is available");
  if (!v.notes_link.empty()) parts.emplace_back(kUpdateWhatsNew);
  if (v.install_update && !deb_build) {
    parts.emplace_back(kUpdateInstall);
  } else {
    parts.emplace_back(deb_build ? kUpdateDownloadDeb : kUpdateDownload);
  }
  parts.emplace_back(kUpdateSkip);
  parts.emplace_back(kUpdateDismiss);
  return parts;
}

// The Settings controls, the palette entry and "Check now" work only with a
// running updater on a build that can fetch.
inline bool update_controls_available(const UpdaterView& v) {
  return v.enabled && v.fetch_available;
}

// The Settings status line. `last_checked_local` is the last check in local
// time (update_local_time), empty when there was none.
inline std::string update_status_text(const UpdaterView& v,
                                      const std::string& last_checked_local) {
  static const std::string kSep = " \xc2\xb7 ";  // U+00B7 middle dot
  std::string s = "Last checked: ";
  s += last_checked_local.empty() ? "never" : last_checked_local;
  const std::string offer =
      v.offered_version.empty()
          ? std::string()
          : "konCePCja " + v.offered_version + " is available";
  switch (v.state) {
    case UpdateStatus::State::Idle:
      break;
    case UpdateStatus::State::Checking:
      s += kSep + "Checking...";
      break;
    case UpdateStatus::State::UpToDate:
      s += kSep + "Up to date";
      break;
    case UpdateStatus::State::Offer:
      break;  // the offer itself, below
    case UpdateStatus::State::CouldNotCheck:
      s += kSep + "Could not check";
      if (!v.error.empty()) s += ": " + v.error;
      break;
  }
  if (!offer.empty()) s += kSep + offer;
  return s;
}

// `unix_seconds` as local time ("Dec 23 14:05"); empty for 0 or a time the
// C library cannot convert.
inline std::string update_local_time(int64_t unix_seconds) {
  if (unix_seconds <= 0) return "";
  auto const t = static_cast<std::time_t>(unix_seconds);
  std::tm tm_buf{};
#ifdef _WIN32
  if (localtime_s(&tm_buf, &t) != 0) return "";
#else
  if (localtime_r(&t, &tm_buf) == nullptr) return "";
#endif
  char out[32];
  if (std::strftime(out, sizeof(out), "%b %d %H:%M", &tm_buf) == 0) return "";
  return out;
}

// What a notice link opens: `link` again through the allow list, so the
// browser is only ever handed a page the list permits.
inline std::string update_open_target(const std::string& link,
                                      const std::string& version) {
  const auto v = update::parse_version(version);
  return update::safe_link(link, v ? *v : update::Version{});
}

// The view and the notice parts the topbar draws every frame, rebuilt only
// when the updater's generation moves (updater_generation()), so a frame
// with nothing new copies no strings and takes no updater lock beyond the
// generation read.
class UpdateViewCache {
 public:
  // Re-reads the view with `fetch` when nothing is cached yet or
  // `generation` differs from the cached one. True when it did.
  template <class Fetch>
  bool refresh(uint64_t generation, Fetch&& fetch, bool deb_build) {
    if (valid_ && generation == generation_ && deb_build == deb_build_) {
      return false;
    }
    view_ = fetch();
    parts_ = update_notice_parts(view_, deb_build);
    generation_ = generation;
    deb_build_ = deb_build;
    valid_ = true;
    return true;
  }
  const UpdaterView& view() const { return view_; }
  const std::vector<std::string>& notice_parts() const { return parts_; }

 private:
  bool valid_ = false;
  bool deb_build_ = false;
  uint64_t generation_ = 0;
  UpdaterView view_;
  std::vector<std::string> parts_;
};
