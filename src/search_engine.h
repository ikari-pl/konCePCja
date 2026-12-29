#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

enum class SearchMode : std::uint8_t { HEX, TEXT };

struct SearchResult {
  uint16_t address;
  std::vector<uint8_t> matched_bytes;  // empty for an instruction
  std::string context;  // hex dump, the text, or the disassembled instruction
};

// Search memory for a pattern with wildcard support.
std::vector<SearchResult> search_memory(const uint8_t* mem, size_t mem_size,
                                        const std::string& pattern,
                                        SearchMode mode,
                                        size_t max_results = 256);

// Whether all of `text` fits `pattern`: '?' is any one character, '*' any run
// of them. Case counts.
bool glob_match(const std::string& pattern, const std::string& text);

struct InstructionText {
  std::string text;
  int size = 1;  // in bytes
};

// Search the 64K address space for instructions whose whole text matches
// `pattern`: '?' is any one character, '*' any run of them, case is ignored.
// `instruction_at` disassembles one instruction, so this file needs no Z80
// code. Instructions are taken one after the other from address 0.
std::vector<SearchResult> search_instructions(
    const std::function<InstructionText(uint16_t addr)>& instruction_at,
    const std::string& pattern, size_t max_results = 256);

// Internal helpers exposed for testing
namespace search_detail {

struct PatternElement {
  enum Kind : std::uint8_t { LITERAL, ANY_ONE, ANY_MANY };
  Kind kind;
  uint8_t value;  // only meaningful when kind == LITERAL
};

std::vector<PatternElement> compile_hex_pattern(const std::string& pattern);
std::vector<PatternElement> compile_text_pattern(const std::string& pattern,
                                                 bool case_insensitive = true);
bool match_pattern(const std::vector<PatternElement>& compiled,
                   const uint8_t* mem, size_t mem_size, size_t offset,
                   size_t& match_len, bool case_insensitive = false);
int fuzzy_score(const std::string& query, const std::string& text);

}  // namespace search_detail
