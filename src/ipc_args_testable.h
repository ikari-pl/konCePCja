#pragma once

// How a line of the text IPC becomes commands and words, with no I/O and no
// machine: the server splits with these, and test/ipc_args_test.cpp checks
// them.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "stringutils.h"

namespace ipc_args {

// `text` in double quotes: a quote or backslash in it escaped with one, a
// line break as \n or \r, so a reply is always one line.
inline std::string quoted_field(const std::string& text) {
  std::string out = "\"";
  for (char const c : text) {
    if (c == '\n') {
      out += "\\n";
    } else if (c == '\r') {
      out += "\\r";
    } else {
      if (c == '"' || c == '\\') out += '\\';
      out += c;
    }
  }
  return out + "\"";
}

inline bool is_blank(char c) { return c == ' ' || c == '\t'; }

// Where the quoted word that opens at `open` closes, or npos when that quote
// opens no word. A word is quoted only when it begins with the quote and a
// blank, a ';' or the end of the line follows the closing one. Any other
// quote is a character like the rest, so `autotype run"game` and
// `asm text ld a,"x` mean what they say.
inline std::size_t closing_quote(const std::string& s, std::size_t open) {
  for (std::size_t i = open + 1; i < s.size(); i++) {
    if (s[i] != '"') continue;
    if (i + 1 == s.size() || is_blank(s[i + 1]) || s[i + 1] == ';') return i;
  }
  return std::string::npos;
}

// Splits on blanks. "My Games/a.dsk" in double quotes is one word, without
// the quotes.
inline std::vector<std::string> split_words(const std::string& s) {
  std::vector<std::string> out;
  std::size_t i = 0;
  while (i < s.size()) {
    if (is_blank(s[i])) {
      i++;
      continue;
    }
    if (s[i] == '"') {
      std::size_t const close = closing_quote(s, i);
      if (close != std::string::npos) {
        out.push_back(s.substr(i + 1, close - i - 1));
        i = close + 1;
        continue;
      }
    }
    std::size_t end = i;
    while (end < s.size() && !is_blank(s[end])) end++;
    out.push_back(s.substr(i, end - i));
    i = end;
  }
  return out;
}

// The ';' that ends the command starting at `start`, or the end of the line.
// One inside a quoted word does not count, except after a command that types
// its whole line: a quote there belongs to the text, open or not.
inline std::size_t command_end(const std::string& s, std::size_t start,
                               bool raw_text) {
  bool word_start = true;
  for (std::size_t i = start; i < s.size(); i++) {
    if (s[i] == ';') return i;
    if (!raw_text && word_start && s[i] == '"') {
      std::size_t const close = closing_quote(s, i);
      if (close != std::string::npos) i = close;
    }
    word_start = is_blank(s[i]);
  }
  return s.size();
}

// The value of one hex digit, or -1.
inline int hex_digit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// The length of the 0x, $, & or # that `word` starts with, or 0.
inline std::size_t hex_prefix(const std::string& word) {
  if (word.size() >= 2 && word[0] == '0' && (word[1] == 'x' || word[1] == 'X'))
    return 2;
  return !word.empty() && (word[0] == '$' || word[0] == '&' || word[0] == '#')
             ? 1
             : 0;
}

// The bytes that `words` from `first` on spell, two hex digits each. A word
// may hold several bytes and may start with 0x, $, & or #. With `wildcards`,
// ?? is any byte and comes back as -1. Nothing when a word is anything else:
// a digit missing or mistyped is an error, never another byte.
inline std::optional<std::vector<int>> parse_hex_bytes(
    const std::vector<std::string>& words, std::size_t first,
    bool wildcards = false) {
  std::vector<int> bytes;
  for (std::size_t w = first; w < words.size(); w++) {
    const std::string& word = words[w];
    std::size_t i = hex_prefix(word);
    if (i == word.size() || (word.size() - i) % 2 != 0) return std::nullopt;
    for (; i < word.size(); i += 2) {
      if (wildcards && word[i] == '?' && word[i + 1] == '?') {
        bytes.push_back(-1);
        continue;
      }
      int const hi = hex_digit(word[i]);
      int const lo = hex_digit(word[i + 1]);
      if (hi < 0 || lo < 0) return std::nullopt;
      bytes.push_back((hi << 4) | lo);
    }
  }
  if (bytes.empty()) return std::nullopt;
  return bytes;
}

// A sector id as the disc tools print it: one or two hex digits, with or
// without a prefix.
inline std::optional<std::uint8_t> parse_sector_id(std::string word) {
  std::size_t const prefix = hex_prefix(word);
  if (word.size() == prefix + 1) word.insert(prefix, 1, '0');
  auto const id = parse_hex_bytes({word}, 0);
  if (!id || id->size() != 1) return std::nullopt;
  return static_cast<std::uint8_t>(id->front());
}

// What follows the address in `bp add`, `wp add` and `iobp add`: "if <expr>"
// and "pass <N>" in either order, the keywords in any case, and the other
// words, for the caller.
struct AddClauses {
  bool has_if = false;  // with an empty condition: "if" and nothing after it
  std::string condition;
  std::optional<std::string> pass;
  std::vector<std::string> words;
};

// Without `has_pass` (`iobp`) there is no pass clause: the word is one of the
// others, and an expression runs to the end of the line.
inline AddClauses split_add_clauses(const std::vector<std::string>& parts,
                                    std::size_t from, bool has_pass) {
  AddClauses out;
  bool in_expr = false;
  for (std::size_t i = from; i < parts.size(); ++i) {
    std::string const word = stringutils::lower(parts[i]);
    if (word == "if" && (has_pass || !in_expr)) {
      in_expr = out.has_if = true;
    } else if (has_pass && word == "pass" && i + 1 < parts.size()) {
      in_expr = false;
      out.pass = parts[++i];
    } else if (in_expr) {
      if (!out.condition.empty()) out.condition += ' ';
      out.condition += parts[i];
    } else {
      out.words.push_back(parts[i]);
    }
  }
  return out;
}

}  // namespace ipc_args
