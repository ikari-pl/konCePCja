#include "update_core.h"

#include <cctype>
#include <climits>
#include <initializer_list>
#include <tuple>
#include <utility>

namespace update {

namespace {

constexpr std::string_view kAllowedPrefixes[] = {
    "https://github.com/ikari-pl/konCePCja/",
    "https://koncepcja.link/",
};

// How far into the input "<rss" must appear for it to count as a feed.
constexpr std::size_t kRssSniffBytes = 512;

bool is_space(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

std::string_view trim(std::string_view s) {
  while (!s.empty() && is_space(s.front())) s.remove_prefix(1);
  while (!s.empty() && is_space(s.back())) s.remove_suffix(1);
  return s;
}

// Reads one run of decimal digits from the front of `s` into `out`.
bool take_number(std::string_view& s, int& out) {
  std::size_t i = 0;
  long long value = 0;
  while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
    value = (value * 10) + (s[i] - '0');
    if (value > INT_MAX) return false;
    ++i;
  }
  if (i == 0) return false;
  out = static_cast<int>(value);
  s.remove_prefix(i);
  return true;
}

// The five predefined XML entities; anything else is left as written.
std::string decode_entities(std::string_view s) {
  static constexpr std::pair<std::string_view, char> kEntities[] = {
      {"&amp;", '&'},  {"&lt;", '<'},    {"&gt;", '>'},
      {"&quot;", '"'}, {"&apos;", '\''},
  };
  std::string out;
  out.reserve(s.size());
  while (!s.empty()) {
    bool replaced = false;
    if (s.front() == '&') {
      for (const auto& [name, ch] : kEntities) {
        if (s.substr(0, name.size()) == name) {
          out.push_back(ch);
          s.remove_prefix(name.size());
          replaced = true;
          break;
        }
      }
    }
    if (!replaced) {
      out.push_back(s.front());
      s.remove_prefix(1);
    }
  }
  return out;
}

// The text of the first <name ...>text</name> in `body`. A self-closing
// <name/> counts as absent.
std::optional<std::string_view> element_text(std::string_view body,
                                             std::string_view name) {
  const std::string open = "<" + std::string(name);
  const std::string close = "</" + std::string(name) + ">";
  std::size_t pos = 0;
  while ((pos = body.find(open, pos)) != std::string_view::npos) {
    const std::size_t after = pos + open.size();
    if (after >= body.size()) return std::nullopt;
    const char c = body[after];
    if (c != '>' && !is_space(c)) {  // a longer name, e.g. <linkx>
      pos = after;
      continue;
    }
    const std::size_t gt = body.find('>', after);
    if (gt == std::string_view::npos) return std::nullopt;
    if (body[gt - 1] == '/') return std::nullopt;
    const std::size_t end = body.find(close, gt + 1);
    if (end == std::string_view::npos) return std::nullopt;
    return trim(body.substr(gt + 1, end - gt - 1));
  }
  return std::nullopt;
}

// The value of the first name="..." (or '...') attribute in `body`.
std::optional<std::string_view> attribute_value(std::string_view body,
                                                std::string_view name) {
  std::size_t pos = 0;
  while ((pos = body.find(name, pos)) != std::string_view::npos) {
    std::size_t i = pos + name.size();
    const bool starts_name = pos > 0 && is_space(body[pos - 1]);
    pos = i;
    if (!starts_name) continue;
    while (i < body.size() && is_space(body[i])) ++i;
    if (i >= body.size() || body[i] != '=') continue;
    ++i;
    while (i < body.size() && is_space(body[i])) ++i;
    if (i >= body.size() || (body[i] != '"' && body[i] != '\'')) continue;
    const char quote = body[i];
    const std::size_t end = body.find(quote, i + 1);
    if (end == std::string_view::npos) return std::nullopt;
    return body.substr(i + 1, end - i - 1);
  }
  return std::nullopt;
}

// Sparkle writes these either as an <enclosure> attribute or as an element.
std::optional<std::string_view> sparkle_field(std::string_view body,
                                              std::string_view name) {
  if (auto v = attribute_value(body, name)) return v;
  return element_text(body, name);
}

// `xml` with every <!-- comment --> removed and every <![CDATA[text]]>
// replaced by `text` with & < > escaped, so the scanner never sees markup
// inside a comment and decode_entities() gives CDATA text back as written.
// An unterminated comment or CDATA section runs to the end of the input.
std::string strip_comments_and_cdata(std::string_view xml) {
  constexpr std::string_view kCommentOpen = "<!--";
  constexpr std::string_view kCommentClose = "-->";
  constexpr std::string_view kCdataOpen = "<![CDATA[";
  constexpr std::string_view kCdataClose = "]]>";
  std::string out;
  out.reserve(xml.size());
  while (!xml.empty()) {
    const std::size_t lt = xml.find('<');
    out.append(xml.substr(0, lt));
    if (lt == std::string_view::npos) break;
    xml.remove_prefix(lt);
    if (xml.substr(0, kCommentOpen.size()) == kCommentOpen) {
      const std::size_t end = xml.find(kCommentClose, kCommentOpen.size());
      if (end == std::string_view::npos) break;
      xml.remove_prefix(end + kCommentClose.size());
    } else if (xml.substr(0, kCdataOpen.size()) == kCdataOpen) {
      const std::size_t end = xml.find(kCdataClose, kCdataOpen.size());
      const std::string_view text =
          xml.substr(kCdataOpen.size(), end == std::string_view::npos
                                            ? std::string_view::npos
                                            : end - kCdataOpen.size());
      for (const char c : text) {
        switch (c) {
          case '&':
            out += "&amp;";
            break;
          case '<':
            out += "&lt;";
            break;
          case '>':
            out += "&gt;";
            break;
          default:
            out.push_back(c);
        }
      }
      if (end == std::string_view::npos) break;
      xml.remove_prefix(end + kCdataClose.size());
    } else {
      out.push_back('<');
      xml.remove_prefix(1);
    }
  }
  return out;
}

std::optional<FeedItem> parse_item(std::string_view body) {
  std::optional<std::string_view> ver =
      sparkle_field(body, "sparkle:shortVersionString");
  if (!ver) ver = sparkle_field(body, "sparkle:version");
  if (!ver) return std::nullopt;
  const std::optional<Version> version = parse_version(decode_entities(*ver));
  if (!version) return std::nullopt;

  FeedItem item;
  item.version = *version;
  if (auto link = element_text(body, "link")) {
    item.link = decode_entities(*link);
  }
  if (auto notes = element_text(body, "sparkle:releaseNotesLink")) {
    item.notes_link = decode_entities(*notes);
  }
  return item;
}

}  // namespace

bool Version::operator<(const Version& o) const {
  return std::tie(major, minor, patch) < std::tie(o.major, o.minor, o.patch);
}

bool Version::operator==(const Version& o) const {
  return major == o.major && minor == o.minor && patch == o.patch;
}

std::string Version::to_string() const {
  return std::to_string(major) + "." + std::to_string(minor) + "." +
         std::to_string(patch);
}

std::optional<Version> parse_version(std::string_view s) {
  if (!s.empty() && s.front() == 'v') s.remove_prefix(1);
  Version v;
  if (!take_number(s, v.major)) return std::nullopt;
  if (s.empty() || s.front() != '.') return std::nullopt;
  s.remove_prefix(1);
  if (!take_number(s, v.minor)) return std::nullopt;
  if (s.empty() || s.front() != '.') return std::nullopt;
  s.remove_prefix(1);
  if (!take_number(s, v.patch)) return std::nullopt;
  if (!s.empty()) return std::nullopt;
  return v;
}

std::vector<FeedItem> parse_appcast(std::string_view xml) {
  std::vector<FeedItem> items;
  if (xml.size() > kMaxFeedBytes) return items;
  if (xml.substr(0, kRssSniffBytes).find("<rss") == std::string_view::npos) {
    return items;
  }
  const std::string cleaned = strip_comments_and_cdata(xml);
  const std::string_view doc = cleaned;

  constexpr std::string_view kOpen = "<item";
  constexpr std::string_view kClose = "</item>";
  std::size_t pos = 0;
  while ((pos = doc.find(kOpen, pos)) != std::string_view::npos) {
    const std::size_t after = pos + kOpen.size();
    if (after >= doc.size()) break;
    if (doc[after] != '>' && !is_space(doc[after])) {  // e.g. <items>
      pos = after;
      continue;
    }
    const std::size_t end = doc.find(kClose, after);
    if (end == std::string_view::npos) break;
    if (auto item = parse_item(doc.substr(after, end - after))) {
      items.push_back(std::move(*item));
    }
    pos = end + kClose.size();
  }
  return items;
}

std::optional<FeedItem> newest_offer(const std::vector<FeedItem>& items,
                                     const Version& running,
                                     const std::optional<Version>& skipped) {
  std::optional<FeedItem> best;
  for (const FeedItem& item : items) {
    if (!(running < item.version)) continue;
    if (skipped && !(*skipped < item.version)) continue;
    if (!best || best->version < item.version) best = item;
  }
  return best;
}

namespace {

// The path after an allowed prefix is safe when a browser cannot resolve it
// out of that prefix or read part of it as something other than a path: no
// "." or ".." segment (nor an empty one), no percent-encoded dot, slash or
// backslash, no backslash, no "@" (userinfo), no ":" (a port, should the
// prefix ever end at the host), no "?" or "#", and nothing at or below space
// or DEL.
bool safe_path(std::string_view path) {
  for (const char c : path) {
    const auto u = static_cast<unsigned char>(c);
    if (u <= 0x20 || u == 0x7f) return false;
    if (c == '\\' || c == '@' || c == ':' || c == '?' || c == '#') {
      return false;
    }
  }
  for (std::size_t i = 0; i + 2 < path.size(); ++i) {
    if (path[i] != '%') continue;
    const char hi = path[i + 1];
    const char lo = static_cast<char>(
        std::tolower(static_cast<unsigned char>(path[i + 2])));
    if ((hi == '2' && (lo == 'e' || lo == 'f')) || (hi == '5' && lo == 'c')) {
      return false;
    }
  }
  std::size_t start = 0;
  while (start <= path.size()) {
    std::size_t end = path.find('/', start);
    if (end == std::string_view::npos) end = path.size();
    const std::string_view segment = path.substr(start, end - start);
    if (segment == "." || segment == "..") return false;
    // An empty segment in the middle ("a//b"); a trailing "/" is fine.
    if (segment.empty() && end < path.size()) return false;
    start = end + 1;
  }
  return true;
}

}  // namespace

std::string safe_link(const std::string& link, const Version& v) {
  const std::string_view view = link;
  for (const std::string_view prefix : kAllowedPrefixes) {
    if (view.substr(0, prefix.size()) == prefix &&
        safe_path(view.substr(prefix.size()))) {
      return link;
    }
  }
  return "https://github.com/ikari-pl/konCePCja/releases/tag/v" + v.to_string();
}

const char* updates_disabled_reason(const Gate& g) {
  if (!g.release_build) return "Not available in this build";
  if (g.headless) return "Disabled in headless mode";
  if (g.scripted_exit) return "Disabled for a scripted exit";
  if (g.no_dialogs) return "Disabled by KONCPC_NO_DIALOGS";
  if (g.connect_frontend) return "Disabled in --connect mode";
  if (g.env_no_update) return "Disabled by KONCPC_NO_UPDATE_CHECK";
  return "";
}

bool updates_allowed(const Gate& g) {
  return *updates_disabled_reason(g) == '\0';
}

std::vector<int64_t> day_slots(int64_t start, int64_t next_midnight) {
  std::vector<int64_t> slots{start};
  if (next_midnight <= start) return slots;
  const int64_t third = (next_midnight - start) / 3;
  for (const int64_t slot : {start + third, start + (2 * third)}) {
    if (slot - slots.back() < kMinCheckGapSec || slot > next_midnight) {
      continue;
    }
    slots.push_back(slot);
  }
  return slots;
}

Consent consent_from_int(int v) {
  switch (v) {
    case 0:
      return Consent::No;
    case 1:
      return Consent::Yes;
    default:
      return Consent::NotAsked;
  }
}

bool should_ask_consent(Consent c, int launches) {
  return c == Consent::NotAsked && launches >= 2;
}

int count_launch(int launches) {
  if (launches < 0) return 1;
  if (launches == INT_MAX) return launches;
  return launches + 1;
}

}  // namespace update
