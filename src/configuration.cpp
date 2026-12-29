// konCePCja — INI-style configuration store.

#include "configuration.h"

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "disc_save.h"  // disc_replace_file
#include "log.h"
#include "utf8.h"  // IWYU pragma: keep (Windows)

namespace config {
namespace {

// Keys stop at whitespace or '='.
constexpr std::string_view kKeyDelims = "\t =";
constexpr std::string_view kBlanks = "\t ";

std::string_view strip_spaces(std::string_view s) {
  size_t const first = s.find_first_not_of(' ');
  if (first == std::string_view::npos) return {};
  size_t const last = s.find_last_not_of(' ');
  return s.substr(first, last - first + 1);
}

// "[section] # comment" → "section" (the token between bracket chars).
std::string_view parse_section_name(std::string_view line) {
  size_t const start = line.find_first_not_of("[]");
  if (start == std::string_view::npos) return {};
  size_t const end = line.find_first_of("[]", start);
  return line.substr(start, end == std::string_view::npos ? end : end - start);
}

// The key a line assigns, or empty when the line carries no key/value pair.
// Deliberately mirrors parseStream's tokenizer step for step: if the writer
// and the reader ever disagreed about which lines hold a value, a save would
// either duplicate a key or leave a stale one behind.
std::string_view line_key(std::string_view line) {
  if (!line.empty() && line.front() == '[') return {};  // section header
  size_t const key_start = line.find_first_not_of(kKeyDelims);
  if (key_start == std::string_view::npos) return {};  // blank
  if (line[key_start] == '#') return {};               // comment
  size_t const key_end = line.find_first_of(kKeyDelims, key_start);
  if (key_end == std::string_view::npos) return {};  // no separator
  return line.substr(key_start, key_end - key_start);
}

// The stored value, or nullptr when the map has no such section/key.
const std::string* find_in(const ConfigMap& map, const std::string& section,
                           const std::string& key) {
  auto sec = map.find(section);
  if (sec == map.end()) return nullptr;
  auto entry = sec->second.find(key);
  return entry == sec->second.end() ? nullptr : &entry->second;
}

// The value a line assigns and where it stands: the one tokenizer of the
// reader and the writer. A value in double quotes runs to the closing one
// ("" is a quote in it). Any other runs to a tab, or to a comment: a '#'
// with a blank before it. One without is part of the value, as is every '='.
struct ValueToken {
  size_t begin = 0;  // in the line
  size_t end = 0;    // one past the value
  std::string text;
};
ValueToken parse_value(std::string_view line, size_t key_end) {
  ValueToken token;
  size_t const start = line.find_first_not_of(kKeyDelims, key_end);
  if (start == std::string_view::npos) {
    token.begin = token.end = line.size();
    return token;
  }
  token.begin = token.end = start;
  if (line[start] == '"') {
    for (size_t i = start + 1; i < line.size(); ++i) {
      if (line[i] == '"') {
        if (i + 1 < line.size() && line[i + 1] == '"') {
          ++i;
        } else if (i + 1 == line.size() ||
                   kBlanks.find(line[i + 1]) != std::string_view::npos) {
          token.end = i + 1;
          return token;
        }
      }
      token.text += line[i];
    }
    token.text.clear();  // never closed: an ordinary value
  }
  size_t end = start;
  for (; end < line.size() && line[end] != '\t'; ++end) {
    if (line[end] == '#' &&
        kBlanks.find(line[end - 1]) != std::string_view::npos)
      break;
  }
  std::string_view const value = strip_spaces(line.substr(start, end - start));
  token.end = start + value.size();
  token.text = std::string(value);
  return token;
}

// `value` as it is written: in quotes when parse_value() would otherwise not
// give it back. rewrite_value() may put it after "= ", where a leading '#'
// starts a comment.
std::string value_text(const std::string& value) {
  bool const plain =
      value.empty() ||
      (value.front() != '"' && parse_value("= " + value, 0).text == value);
  if (plain) return value;
  std::string quoted = "\"";
  for (char const c : value) quoted.append(c == '"' ? 2 : 1, c);
  return quoted + '"';
}

// Rewrite `line`'s value, keeping its key spelling, its spacing around the
// separator and any inline '#' comment.
std::string rewrite_value(const std::string& line, const std::string& value) {
  size_t const key_end = line.find_first_of(
      kKeyDelims, line.find_first_not_of(kKeyDelims));  // past the key
  ValueToken const old = parse_value(line, key_end);
  std::string out = line.substr(0, old.begin);
  if (out.find('=', key_end) == std::string::npos) out += "=";
  out += value_text(value);

  // An emptied value takes its comment along.
  if (value.empty()) return out;
  size_t const hash = line.find_first_not_of(kBlanks, old.end);
  if (hash != std::string::npos && line[hash] == '#') {
    if (hash == old.end) out += " ";  // "key= # note": there was no value
    out += line.substr(old.end);
  }
  return out;
}

}  // namespace

bool fits_one_line(std::string_view value) {
  return value.find_first_of(std::string_view("\r\n\0", 3)) ==
         std::string_view::npos;
}

bool hasValue(const ConfigMap& config, const std::string& section,
              const std::string& key) {
  auto sec = config.find(section);
  return sec != config.end() && sec->second.find(key) != sec->second.end();
}

std::istream& Config::parseStream(std::istream& configStream) {
  std::string line;
  std::string section;
  while (std::getline(configStream, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();  // CRLF files
#ifdef _WIN32
    // Versions before the UTF-8 application manifest saved paths in the
    // system's ANSI code page; std::filesystem would throw on those now.
    if (!utf8_is_valid(line)) line = utf8_from_system_ansi(line);
#endif
    // Kept verbatim (comments and all) so toStream can rewrite this file
    // rather than regenerate it. Appended, not replaced: parsing a second
    // stream adds to this Config, and its text has to come along.
    lines_.push_back(line);
    std::string_view const rest = line;

    if (!rest.empty() && rest.front() == '[') {
      std::string_view const name = parse_section_name(rest);
      if (!name.empty()) section = std::string(name);
      continue;
    }

    size_t const key_start = rest.find_first_not_of(kKeyDelims);
    if (key_start == std::string_view::npos) continue;  // blank line
    if (rest[key_start] == '#') continue;               // comment line
    size_t const key_end = rest.find_first_of(kKeyDelims, key_start);
    if (key_end == std::string_view::npos) continue;  // no '=': not a pair
    std::string_view const key = rest.substr(key_start, key_end - key_start);

    ValueToken const value = parse_value(rest, key_end);
    if (value.begin == value.end) continue;  // empty value
    config_[section][std::string(key)] = value.text;
  }
  return configStream;
}

void Config::parseString(const std::string& configString) {
  std::istringstream configStream(configString);
  parseStream(configStream);
}

void Config::parseFile(const std::string& configFilename) {
  std::ifstream configStream(configFilename);
  parseStream(configStream);
}

std::ostream& Config::toStream(std::ostream& out) const {
  auto dump_section = [&out](const std::string& section,
                             const ConfigSection& entries) {
    out << "[" << section << "]\n";
    for (const auto& [key, value] : entries)
      out << key << "=" << value_text(value) << "\n";
  };

  if (lines_.empty()) {  // nothing was parsed: generate from scratch
    for (const auto& [section, entries] : config_)
      dump_section(section, entries);
    return out;
  }

  // Rewrite the parsed text in place. `pending` starts as the full model and
  // loses each key as its existing line is rewritten; whatever is left is
  // genuinely new and gets appended to its section (or to a new one).
  ConfigMap pending = config_;
  std::string section;
  std::vector<std::string> buffered;

  // Emit the section just finished, appending its new keys after its last
  // non-blank line so trailing blank lines stay trailing.
  auto flush = [&] {
    auto sec = pending.find(section);
    if (sec != pending.end() && !sec->second.empty()) {
      size_t at = buffered.size();
      while (at > 0 && buffered[at - 1].empty()) --at;
      std::vector<std::string> added;
      added.reserve(sec->second.size());
      for (const auto& [key, value] : sec->second) {
        std::string entry = key;
        entry += "=";
        entry += value_text(value);
        added.push_back(std::move(entry));
      }
      buffered.insert(buffered.begin() + static_cast<long>(at), added.begin(),
                      added.end());
    }
    pending.erase(section);
    for (const auto& line : buffered) out << line << "\n";
    buffered.clear();
  };

  for (const std::string& line : lines_) {
    if (!line.empty() && line.front() == '[') {
      std::string_view const name = parse_section_name(line);
      if (!name.empty()) {
        flush();
        section = std::string(name);
      }
      buffered.push_back(line);
      continue;
    }

    std::string_view const key = line_key(line);
    const std::string* value =
        key.empty() ? nullptr : find_in(config_, section, std::string(key));
    if (value != nullptr) {
      // Every occurrence is rewritten, not just the first: a file that
      // repeats a key must not re-parse to the stale duplicate.
      buffered.push_back(rewrite_value(line, *value));
      auto p = pending.find(section);
      if (p != pending.end()) p->second.erase(std::string(key));
      continue;
    }
    buffered.push_back(line);
  }
  flush();

  // Sections the file never had.
  for (const auto& [name, entries] : pending) {
    if (!entries.empty()) dump_section(name, entries);
  }
  return out;
}

bool Config::saveToFile(const std::string& configFilename) const {
  std::ostringstream text;
  toStream(text);
  std::vector<uint8_t> bytes;
  for (char const c : text.str()) {
#ifdef _WIN32
    if (c == '\n') bytes.push_back('\r');
#endif
    bytes.push_back(static_cast<uint8_t>(c));
  }
  // The file is saved again at every load of a medium: a write that fails
  // must not cost the user the one that was there.
  if (!disc_replace_file(configFilename, bytes)) {
    LOG_ERROR("Couldn't save configuration to '" << configFilename
                                                 << "'. Is the file writable?");
    return false;
  }
  return true;
}

void Config::setOverrides(const ConfigMap& overrides) {
  overrides_ = overrides;
  launch_overrides_ = overrides;
}

const std::string* Config::find(const std::string& section,
                                const std::string& key) const {
  if (const std::string* value = find_in(overrides_, section, key))
    return value;
  return find_in(config_, section, key);
}

int Config::getIntValue(const std::string& section, const std::string& key,
                        const int defaultValue) const {
  const std::string* value = find(section, key);
  // atoi semantics kept: leading number parsed, garbage yields 0, no throw.
  return value ? std::atoi(value->c_str()) : defaultValue;
}

std::string Config::getStringValue(const std::string& section,
                                   const std::string& key,
                                   const std::string& defaultValue) const {
  const std::string* value = find(section, key);
  return value ? *value : defaultValue;
}

void Config::setStringValue(const std::string& section, const std::string& key,
                            const std::string& value) {
  if (!fits_one_line(value)) {
    LOG_ERROR("Configuration: " << section << "." << key
                                << " is not saved, it holds a line break");
    return;
  }
  if (const std::string* launched = find_in(launch_overrides_, section, key)) {
    if (*launched == value) {
      // The one-run override echoing back through live state at save time.
      // Reads keep serving it; the FILE keeps its own value (beads-iorb).
      overrides_[section][key] = value;
      return;
    }
    // A different value is a real change: it persists, and the override no
    // longer shields this key.
    launch_overrides_[section].erase(key);
  }
  if (const std::string* loaded = find_in(baseline_, section, key)) {
    if (*loaded == value && find_in(config_, section, key) != nullptr) {
      // Unchanged since load, and the file still has the key: leave the
      // file's current value alone — it may carry a hand edit made while
      // this session ran (see setBaseline). Reads keep serving live state.
      overrides_[section][key] = value;
      return;
    }
  }
  overrides_[section][key] = value;
  config_[section][key] = value;
  // A persisted value is the new reference point for this key: the next save
  // compares against what was last WRITTEN, not what was loaded at boot.
  // Without this, change -> save -> revert -> save loses the revert (the
  // reverted value equals the boot baseline, so the second save skips it and
  // the file keeps the intermediate value). Skipped keys keep their loaded
  // baseline, so a hand edit to an untouched key still survives.
  baseline_[section][key] = value;
}

void Config::setBaseline(const ConfigMap& loaded) { baseline_ = loaded; }

const ConfigMap& Config::baseline() const { return baseline_; }

ConfigMap Config::parsedValues() const { return config_; }

void Config::setIntValue(const std::string& section, const std::string& key,
                         const int value) {
  setStringValue(section, key, std::to_string(value));
}

ConfigMap Config::getConfigMapForTests() const { return config_; }
}  // namespace config
