#include "search_engine.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace search_detail {

std::vector<PatternElement> compile_hex_pattern(const std::string& pattern) {
  std::vector<PatternElement> result;
  std::istringstream iss(pattern);
  std::string token;
  while (iss >> token) {
    if (token == "*") {
      result.push_back({PatternElement::ANY_MANY, 0});
    } else if (token == "?" || token == "??") {
      result.push_back({PatternElement::ANY_ONE, 0});
    } else {
      // Parse as hex byte — support multi-byte tokens like "CD38"
      for (size_t i = 0; i + 1 < token.size(); i += 2) {
        std::string const pair = token.substr(i, 2);
        if (pair == "??" || pair == "?") {
          result.push_back({PatternElement::ANY_ONE, 0});
        } else {
          unsigned int val = 0;
          try {
            val = std::stoul(pair, nullptr, 16);
          } catch (const std::logic_error&) {
            // Skip invalid hex
            continue;
          }
          result.push_back(
              {PatternElement::LITERAL, static_cast<uint8_t>(val)});
        }
      }
      // Handle odd-length token (single trailing char)
      if (token.size() % 2 == 1 && token.size() > 1) {
        // Ignore trailing nibble
      }
    }
  }
  return result;
}

std::vector<PatternElement> compile_text_pattern(const std::string& pattern,
                                                 bool case_insensitive) {
  std::vector<PatternElement> result;
  for (char const c : pattern) {
    if (c == '?') {
      result.push_back({PatternElement::ANY_ONE, 0});
    } else if (c == '*') {
      result.push_back({PatternElement::ANY_MANY, 0});
    } else {
      if (case_insensitive) {
        // Store uppercase version; matching will compare case-insensitively
        result.push_back({PatternElement::LITERAL,
                          static_cast<uint8_t>(
                              std::toupper(static_cast<unsigned char>(c)))});
      } else {
        result.push_back({PatternElement::LITERAL, static_cast<uint8_t>(c)});
      }
    }
  }
  return result;
}

namespace {
// How many bytes one '*' can stand for.
constexpr size_t kMaxSkip = 256;
constexpr size_t kNoMatch = SIZE_MAX;

bool element_matches(const PatternElement& elem, uint8_t value,
                     bool case_insensitive) {
  if (elem.kind != PatternElement::LITERAL) return true;
  if (case_insensitive) value = static_cast<uint8_t>(std::toupper(value));
  return value == elem.value;
}

// For every offset, where a match that starts there ends, or kNoMatch. Of
// several ends the one with the shortest '*' (the first '*' counting most) is
// taken. The parts between the '*'s are matched from the last one back, each
// once per offset, so the time does not depend on how many '*'s there are.
std::vector<size_t> match_ends(const std::vector<PatternElement>& compiled,
                               const uint8_t* mem, size_t mem_size,
                               bool case_insensitive) {
  std::vector<size_t> ends;  // of the part behind the current one
  size_t part_end = compiled.size();
  for (;;) {
    size_t part = part_end;
    while (part > 0 && compiled[part - 1].kind != PatternElement::ANY_MANY)
      part--;
    size_t const len = part_end - part;
    bool const last = part_end == compiled.size();

    std::vector<size_t> here(mem_size + 1, kNoMatch);
    size_t next = kNoMatch;  // the nearest match of what is behind this part
    for (size_t at = mem_size + 1; at-- > 0;) {
      if (len > mem_size - at) continue;
      size_t const after = at + len;
      if (!last && ends[after] != kNoMatch) next = after;
      bool matches = true;
      for (size_t i = 0; i < len && matches; i++)
        matches =
            element_matches(compiled[part + i], mem[at + i], case_insensitive);
      if (!matches) continue;
      if (last) {
        here[at] = after;
      } else if (next != kNoMatch && next - after <= kMaxSkip) {
        here[at] = ends[next];
      }
    }

    if (part == 0) return here;
    if (last && len == 0) {
      // A '*' at the end takes all it can.
      for (size_t at = 0; at <= mem_size; at++)
        here[at] = std::min(mem_size, at + kMaxSkip);
    }
    ends = std::move(here);
    part_end = part - 1;  // step over the '*'
  }
}
}  // namespace

bool match_pattern(const std::vector<PatternElement>& compiled,
                   const uint8_t* mem, size_t mem_size, size_t offset,
                   size_t& match_len, bool case_insensitive) {
  if (compiled.empty()) {
    match_len = 0;
    return true;
  }
  if (offset > mem_size) return false;
  size_t const end = match_ends(compiled, mem + offset, mem_size - offset,
                                case_insensitive)[0];
  if (end == kNoMatch) return false;
  match_len = end;
  return true;
}

int fuzzy_score(const std::string& query, const std::string& text) {
  if (query.empty())
    return 1;  // Empty query matches everything with minimal score

  // Convert both to lowercase for case-insensitive matching
  std::string lq, lt;
  lq.reserve(query.size());
  lt.reserve(text.size());
  for (char const c : query)
    lq.push_back(
        static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  for (char const c : text)
    lt.push_back(
        static_cast<char>(std::tolower(static_cast<unsigned char>(c))));

  // Check if all query characters appear in order in text
  size_t qi = 0;
  int score = 0;
  bool prev_matched = false;
  size_t first_match = std::string::npos;

  for (size_t ti = 0; ti < lt.size() && qi < lq.size(); ti++) {
    if (lt[ti] == lq[qi]) {
      if (first_match == std::string::npos) first_match = ti;
      score += 10;                   // Base score per matched character
      if (prev_matched) score += 5;  // Consecutive match bonus
      if (ti == 0 || lt[ti - 1] == ' ' || lt[ti - 1] == '_' ||
          lt[ti - 1] == '-') {
        score += 10;  // Word boundary bonus
      }
      prev_matched = true;
      qi++;
    } else {
      prev_matched = false;
    }
  }

  // All query characters must be found
  if (qi < lq.size()) return 0;

  // Bonus for match starting at beginning
  if (first_match == 0) score += 20;

  // Bonus for exact prefix match
  if (lt.substr(0, lq.size()) == lq) score += 30;

  // Bonus for exact match
  if (lt == lq) score += 50;

  return score;
}

}  // namespace search_detail

// Build hex context string for a match
namespace {
std::string hex_context(const uint8_t* mem, size_t offset, size_t len) {
  std::ostringstream oss;
  for (size_t i = 0; i < len && i < 16; i++) {
    if (i > 0) oss << ' ';
    oss << std::hex << std::uppercase << std::setfill('0') << std::setw(2)
        << static_cast<unsigned>(mem[offset + i]);
  }
  return oss.str();
}
}  // namespace

std::vector<SearchResult> search_memory(const uint8_t* mem, size_t mem_size,
                                        const std::string& pattern,
                                        SearchMode mode, size_t max_results) {
  std::vector<SearchResult> results;
  if (!mem || mem_size == 0 || pattern.empty()) return results;

  if (mode == SearchMode::HEX) {
    auto compiled = search_detail::compile_hex_pattern(pattern);
    if (compiled.empty()) return results;
    auto const ends = search_detail::match_ends(compiled, mem, mem_size, false);

    for (size_t addr = 0; addr < mem_size && results.size() < max_results;
         addr++) {
      if (ends[addr] != search_detail::kNoMatch) {
        size_t const match_len = ends[addr] - addr;
        SearchResult r;
        r.address = static_cast<uint16_t>(addr);
        r.matched_bytes.assign(mem + addr, mem + addr + match_len);
        r.context = hex_context(mem, addr, match_len);
        results.push_back(std::move(r));
      }
    }
  } else if (mode == SearchMode::TEXT) {
    auto compiled = search_detail::compile_text_pattern(pattern, true);
    if (compiled.empty()) return results;
    auto const ends = search_detail::match_ends(compiled, mem, mem_size, true);

    for (size_t addr = 0; addr < mem_size && results.size() < max_results;
         addr++) {
      if (ends[addr] != search_detail::kNoMatch) {
        size_t const match_len = ends[addr] - addr;
        SearchResult r;
        r.address = static_cast<uint16_t>(addr);
        r.matched_bytes.assign(mem + addr, mem + addr + match_len);
        // Text context: show matched text
        std::string ctx;
        for (size_t i = 0; i < match_len && i < 32; i++) {
          char const c = static_cast<char>(mem[addr + i]);
          ctx.push_back((c >= 32 && c < 127) ? c : '.');
        }
        r.context = ctx;
        results.push_back(std::move(r));
      }
    }
  }

  return results;
}

namespace {
std::string lower(std::string text) {
  for (auto& c : text)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return text;
}

// Whether all of `text` fits `pattern`: '?' is any one character, '*' any run
// of them.
bool glob_match(const std::string& pattern, const std::string& text) {
  size_t p = 0;
  size_t t = 0;
  size_t star = std::string::npos;  // the last '*' passed
  size_t star_t = 0;                // where the text behind it is tried
  while (t < text.size()) {
    if (p < pattern.size() && pattern[p] == '*') {
      star = p++;
      star_t = t;
    } else if (p < pattern.size() &&
               (pattern[p] == text[t] || pattern[p] == '?')) {
      p++;
      t++;
    } else if (star != std::string::npos) {
      p = star + 1;
      t = ++star_t;
    } else {
      return false;
    }
  }
  while (p < pattern.size() && pattern[p] == '*') p++;
  return p == pattern.size();
}
}  // namespace

std::vector<SearchResult> search_instructions(
    const std::function<InstructionText(uint16_t addr)>& instruction_at,
    const std::string& pattern, size_t max_results) {
  std::vector<SearchResult> results;
  std::string const wanted = lower(pattern);
  for (uint32_t addr = 0; addr <= 0xFFFF && results.size() < max_results;) {
    InstructionText line = instruction_at(static_cast<uint16_t>(addr));
    if (glob_match(wanted, lower(line.text)))
      results.push_back(
          {static_cast<uint16_t>(addr), {}, std::move(line.text)});
    addr += static_cast<uint32_t>(std::max(line.size, 1));
  }
  return results;
}
