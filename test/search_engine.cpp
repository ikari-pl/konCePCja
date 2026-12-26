#include "search_engine.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace {

// Helper: build a memory buffer from initializer list
std::vector<uint8_t> mem(std::initializer_list<uint8_t> bytes) {
  return std::vector<uint8_t>(bytes);
}

// --- Hex search tests ---

TEST(SearchEngineHex, ExactMatchFindsKnownPattern) {
  auto m = mem({0x00, 0xCD, 0x38, 0x00, 0x00});
  auto results = search_memory(m.data(), m.size(), "CD 38", SearchMode::HEX);
  ASSERT_EQ(results.size(), 1u);
  EXPECT_EQ(results[0].address, 1);
  EXPECT_EQ(results[0].matched_bytes.size(), 2u);
  EXPECT_EQ(results[0].matched_bytes[0], 0xCD);
  EXPECT_EQ(results[0].matched_bytes[1], 0x38);
}

TEST(SearchEngineHex, WildcardQuestionMarkMatchesAnyByte) {
  auto m = mem({0xCD, 0x10, 0x38, 0xCD, 0x20, 0x38, 0xCD, 0x30, 0x39});
  auto results = search_memory(m.data(), m.size(), "CD ?? 38", SearchMode::HEX);
  ASSERT_EQ(results.size(), 2u);
  EXPECT_EQ(results[0].address, 0);
  EXPECT_EQ(results[1].address, 3);
}

TEST(SearchEngineHex, WildcardStarMatchesVariableLength) {
  auto m = mem({0x21, 0xAA, 0xBB, 0xCC, 0x00, 0x21, 0xDD, 0x00});
  auto results = search_memory(m.data(), m.size(), "21 * 00", SearchMode::HEX);
  ASSERT_GE(results.size(), 1u);
  EXPECT_EQ(results[0].address, 0);
}

TEST(SearchEngineHex, NoMatchReturnsEmpty) {
  auto m = mem({0x00, 0x01, 0x02, 0x03});
  auto results = search_memory(m.data(), m.size(), "FF EE", SearchMode::HEX);
  EXPECT_TRUE(results.empty());
}

TEST(SearchEngineHex, MultipleMatchesFound) {
  auto m = mem({0xAA, 0xBB, 0xAA, 0xBB, 0xAA, 0xBB});
  auto results = search_memory(m.data(), m.size(), "AA BB", SearchMode::HEX);
  ASSERT_EQ(results.size(), 3u);
  EXPECT_EQ(results[0].address, 0);
  EXPECT_EQ(results[1].address, 2);
  EXPECT_EQ(results[2].address, 4);
}

// --- Text search tests ---

TEST(SearchEngineText, CaseInsensitiveMatch) {
  std::string text = "Hello World";
  std::vector<uint8_t> m(text.begin(), text.end());
  auto results = search_memory(m.data(), m.size(), "hello", SearchMode::TEXT);
  ASSERT_EQ(results.size(), 1u);
  EXPECT_EQ(results[0].address, 0);
}

TEST(SearchEngineText, QuestionMarkMatchesSingleChar) {
  std::string text = "HELLO WORLD";
  std::vector<uint8_t> m(text.begin(), text.end());
  auto results = search_memory(m.data(), m.size(), "HEL?O", SearchMode::TEXT);
  ASSERT_EQ(results.size(), 1u);
  EXPECT_EQ(results[0].address, 0);
}

// --- Instruction search ---

// Three instructions, then a NOP in every other byte.
InstructionText instruction_at(uint16_t addr) {
  if (addr == 0) return {"ld a,($4000)", 3};
  if (addr == 3) return {"jp nz,$1234", 3};
  if (addr == 6) return {"ret", 1};
  return {"nop", 1};
}

std::vector<uint16_t> find_instructions(const std::string& pattern) {
  std::vector<uint16_t> found;
  for (auto const& r : search_instructions(instruction_at, pattern, 8))
    found.push_back(r.address);
  return found;
}

TEST(SearchInstructions, MatchesTheWholeTextWithWildcards) {
  using Found = std::vector<uint16_t>;
  EXPECT_EQ((Found{6}), find_instructions("RET"));
  EXPECT_EQ((Found{0}), find_instructions("ld a,*"));
  EXPECT_EQ((Found{3}), find_instructions("j? *,$1234"));
  EXPECT_EQ((Found{3}), find_instructions("*n?*34*"));
  EXPECT_EQ((Found{0, 3}), find_instructions("*$*"));
  EXPECT_EQ((Found{}), find_instructions("re"));
  EXPECT_EQ((Found{}), find_instructions("ret?"));
  EXPECT_EQ((Found{}), find_instructions(""));
  auto const r = search_instructions(instruction_at, "jp*");
  ASSERT_EQ(1u, r.size());
  EXPECT_EQ("jp nz,$1234", r[0].context);
}

TEST(SearchInstructions, StopsAtTheLimitAndAtTheEndOfMemory) {
  EXPECT_EQ(8u, find_instructions("nop").size());
  auto const all = search_instructions(instruction_at, "nop", 0x10000);
  EXPECT_EQ(0x10000u - 7, all.size());
  EXPECT_EQ(0xFFFF, all.back().address);
}

// --- Edge cases ---

TEST(SearchEngineEdge, EmptyPatternReturnsEmpty) {
  auto m = mem({0x00, 0x01});
  auto results = search_memory(m.data(), m.size(), "", SearchMode::HEX);
  EXPECT_TRUE(results.empty());
}

TEST(SearchEngineEdge, PatternLongerThanMemory) {
  auto m = mem({0xAA});
  auto results =
      search_memory(m.data(), m.size(), "AA BB CC DD EE", SearchMode::HEX);
  EXPECT_TRUE(results.empty());
}

TEST(SearchEngineEdge, ResultLimitRespected) {
  // Fill with 0xAA pattern
  std::vector<uint8_t> m(1000, 0xAA);
  auto results = search_memory(m.data(), m.size(), "AA", SearchMode::HEX, 10);
  EXPECT_EQ(results.size(), 10u);
}

// --- Fuzzy score tests ---

TEST(FuzzyScore, ExactPrefixScoresHighest) {
  int score_exact = search_detail::fuzzy_score("pause", "Pause");
  int score_sub = search_detail::fuzzy_score("pause", "Toggle Pause Mode");
  EXPECT_GT(score_exact, 0);
  EXPECT_GT(score_sub, 0);
  EXPECT_GT(score_exact, score_sub);
}

TEST(FuzzyScore, SubstringMatchScoresLower) {
  int score = search_detail::fuzzy_score("dev", "DevTools");
  EXPECT_GT(score, 0);
}

TEST(FuzzyScore, NoMatchReturnsZero) {
  int score = search_detail::fuzzy_score("xyz", "Pause");
  EXPECT_EQ(score, 0);
}

// --- Several wildcards ---

// The definition of a match, slow and plain: a '*' takes the fewest bytes, 0
// to 256, that let the rest match.
bool reference_match(const std::vector<search_detail::PatternElement>& p,
                     size_t pi, const std::vector<uint8_t>& m, size_t at,
                     size_t& end) {
  using search_detail::PatternElement;
  for (; pi < p.size(); pi++) {
    if (p[pi].kind == PatternElement::ANY_MANY) {
      size_t const most = std::min<size_t>(m.size() - at, 256);
      if (pi + 1 == p.size()) {
        end = at + most;
        return true;
      }
      for (size_t skip = 0; skip <= most; skip++)
        if (reference_match(p, pi + 1, m, at + skip, end)) return true;
      return false;
    }
    if (at >= m.size()) return false;
    if (p[pi].kind == PatternElement::LITERAL && m[at] != p[pi].value)
      return false;
    at++;
  }
  end = at;
  return true;
}

TEST(SearchEngineHex, WildcardsMatchWhatTheyAreDefinedTo) {
  std::vector<uint8_t> m(700);
  uint32_t seed = 1;
  for (auto& b : m) {
    seed = (seed * 1103515245) + 12345;
    b = (seed >> 16) % 5 == 0 ? 1 + ((seed >> 20) % 2) : 0;
  }
  m[600] = 7;
  for (const char* pattern :
       {"01 * 02", "* 01", "01 *", "*", "* *", "01 * * 07", "01 * 02 * 07",
        "02 ? * 01 01 * 07", "* 07 *", "07 * 07", "? * 01 ?", "01 * 09"}) {
    auto const compiled = search_detail::compile_hex_pattern(pattern);
    auto const results =
        search_memory(m.data(), m.size(), pattern, SearchMode::HEX, m.size());
    size_t next = 0;
    for (size_t at = 0; at < m.size(); at++) {
      size_t end = 0;
      size_t len = 0;
      bool const want = reference_match(compiled, 0, m, at, end);
      ASSERT_EQ(
          search_detail::match_pattern(compiled, m.data(), m.size(), at, len),
          want)
          << pattern << " at " << at;
      if (!want) continue;
      EXPECT_EQ(len, end - at) << pattern << " at " << at;
      ASSERT_LT(next, results.size()) << pattern;
      EXPECT_EQ(results[next].address, at) << pattern;
      EXPECT_EQ(results[next].matched_bytes.size(), len) << pattern;
      next++;
    }
    EXPECT_EQ(next, results.size()) << pattern;
  }
}

TEST(SearchEngineHex, ManyWildcardsOverAllMemory) {
  // Trying every combination of skips here would not end in a lifetime.
  std::vector<uint8_t> const m(65536, 0);
  EXPECT_TRUE(search_memory(m.data(), m.size(), "* 00 * 00 * 00 * 00 * DB DB",
                            SearchMode::HEX)
                  .empty());
}

}  // namespace
