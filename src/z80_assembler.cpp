#include "z80_assembler.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "expr_math.h"
#include "log.h"
#include "stringutils.h"
#include "z80_opcode_table.h"
#include "z80_view.h"

Z80Assembler g_assembler;

// ── String helpers ──

using stringutils::trim;

namespace {
std::string to_upper(const std::string& s) {
  std::string r = s;
  for (auto& c : r)
    c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
  return r;
}
}  // namespace

// Check if a string is a Z80 register name (used to distinguish regs from
// labels)
namespace {
bool is_register(const std::string& s) {
  static const char* const regs[] = {
      "A",    "B",    "C",    "D",    "E",   "H",    "L",    "F",
      "AF",   "BC",   "DE",   "HL",   "SP",  "IX",   "IY",   "IXH",
      "IXL",  "IYH",  "IYL",  "I",    "R",   "AF'",  "(HL)", "(BC)",
      "(DE)", "(SP)", "(IX)", "(IY)", "(C)", nullptr};
  std::string const u = to_upper(s);
  for (int i = 0; regs[i]; i++)
    if (u == regs[i]) return true;
  return false;
}
}  // namespace

// Check if a character can start a label
namespace {
bool is_label_char(char c) {
  return isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.';
}
}  // namespace

size_t Z80Assembler::quoted_end(const std::string& s, size_t i) {
  char const q = s[i];
  if (q == '"') {
    size_t const close = s.find(q, i + 1);
    return close == std::string::npos ? s.size() : close + 1;
  }
  if (q != '\'' || (i > 0 && isalnum(static_cast<unsigned char>(s[i - 1]))))
    return i;
  if (i + 2 < s.size() && s[i + 2] == q) return i + 3;  // one character
  size_t const close = s.find(q, i + 1);
  return close == std::string::npos ? std::min(i + 2, s.size()) : close + 1;
}

namespace {
// Split at every `sep` outside quotes and parentheses; the parts are trimmed.
// Statements, operands and data items all go through here, so both passes see
// the same ones.
std::vector<std::string> split_top_level(const std::string& s, char sep) {
  std::vector<std::string> parts;
  int depth = 0;
  size_t start = 0;
  for (size_t i = 0; i < s.size();) {
    if (size_t const end = Z80Assembler::quoted_end(s, i); end > i) {
      i = end;
      continue;
    }
    if (s[i] == '(') depth++;
    if (s[i] == ')') depth--;
    if (s[i] == sep && depth <= 0) {
      parts.push_back(trim(s.substr(start, i - start)));
      start = i + 1;
    }
    i++;
  }
  parts.push_back(trim(s.substr(start)));
  return parts;
}

// Whether `item` is one quoted string and nothing else; `text` is what is
// between the quotes.
bool quoted_string(const std::string& item, std::string& text) {
  if (item.size() < 2 || (item[0] != '"' && item[0] != '\'') ||
      item.back() != item[0] ||
      Z80Assembler::quoted_end(item, 0) != item.size())
    return false;
  text = item.substr(1, item.size() - 2);
  return true;
}

// A label or symbol as the symbol table keys it: no case, and no leading dot
// (Maxam marks a definition with it: ".loop" defines loop).
std::string symbol_key(const std::string& name) {
  std::string const upper = to_upper(name);
  return upper.size() > 1 && upper[0] == '.' ? upper.substr(1) : upper;
}
}  // namespace

// ── Expression Evaluator (left-to-right, Maxam compatible) ──

// Tokenizer for expressions
namespace {
enum class ExprTokenType : std::uint8_t {
  NUMBER,
  SYMBOL,
  OP,
  LPAREN,
  RPAREN,
  DOLLAR,
  TILDE,
  END
};
}  // namespace

namespace {
struct ExprToken {
  ExprTokenType type;
  int32_t value;     // for NUMBER
  std::string text;  // for SYMBOL, OP
};
}  // namespace

namespace {
bool tokenize_expr(const std::string& expr, std::vector<ExprToken>& tokens,
                   std::string& error) {
  size_t i = 0;
  try {
    while (i < expr.size()) {
      char const c = expr[i];
      if (isspace(static_cast<unsigned char>(c))) {
        i++;
        continue;
      }

      // Context-sensitive: & and % can be value prefixes or operators.
      // They are prefixes when a value is expected (at start, after op, after
      // '(', after '~')
      bool const expect_value = tokens.empty() ||
                                tokens.back().type == ExprTokenType::OP ||
                                tokens.back().type == ExprTokenType::LPAREN ||
                                tokens.back().type == ExprTokenType::TILDE;

      // & = hex prefix (&FF) when value expected, bitwise AND otherwise
      if (c == '&' && expect_value && i + 1 < expr.size() &&
          isxdigit(static_cast<unsigned char>(expr[i + 1]))) {
        i++;  // skip &
        size_t const start = i;
        while (i < expr.size() && isxdigit(static_cast<unsigned char>(expr[i])))
          i++;
        int32_t const val = static_cast<int32_t>(
            std::stoul(expr.substr(start, i - start), nullptr, 16));
        tokens.push_back({ExprTokenType::NUMBER, val, ""});
        continue;
      }

      // % = binary prefix (%10110011) when value expected, modulo otherwise
      if (c == '%' && expect_value && i + 1 < expr.size() &&
          (expr[i + 1] == '0' || expr[i + 1] == '1')) {
        i++;  // skip %
        size_t const start = i;
        while (i < expr.size() && (expr[i] == '0' || expr[i] == '1')) i++;
        int32_t const val = static_cast<int32_t>(
            std::stoul(expr.substr(start, i - start), nullptr, 2));
        tokens.push_back({ExprTokenType::NUMBER, val, ""});
        continue;
      }

      // Single-character operators
      if (c == '+' || c == '-' || c == '/' || c == '%' || c == '&' ||
          c == '|' || c == '^') {
        tokens.push_back({ExprTokenType::OP, 0, std::string(1, c)});
        i++;
        continue;
      }
      if (c == '<' && i + 1 < expr.size() && expr[i + 1] == '<') {
        tokens.push_back({ExprTokenType::OP, 0, "<<"});
        i += 2;
        continue;
      }
      if (c == '>' && i + 1 < expr.size() && expr[i + 1] == '>') {
        tokens.push_back({ExprTokenType::OP, 0, ">>"});
        i += 2;
        continue;
      }
      if (c == '*') {
        tokens.push_back({ExprTokenType::OP, 0, "*"});
        i++;
        continue;
      }
      if (c == '~') {
        tokens.push_back({ExprTokenType::TILDE, 0, "~"});
        i++;
        continue;
      }
      if (c == '(') {
        tokens.push_back({ExprTokenType::LPAREN, 0, "("});
        i++;
        continue;
      }
      if (c == ')') {
        tokens.push_back({ExprTokenType::RPAREN, 0, ")"});
        i++;
        continue;
      }

      // Character literal: 'A', 'A or "A"
      if (c == '\'' || c == '"') {
        size_t const end = Z80Assembler::quoted_end(expr, i);
        if (end == i) {
          error = std::string("unexpected character '") + c + "' in expression";
          return false;
        }
        bool const closed = end - i >= 2 && expr[end - 1] == c;
        std::string const text = expr.substr(i + 1, end - i - (closed ? 2 : 1));
        if (!closed && (c == '"' || text.empty())) {
          error = "unterminated char literal";
          return false;
        }
        if (text.size() != 1) {
          error = "expected one character between quotes";
          return false;
        }
        int32_t const val = static_cast<unsigned char>(text[0]);
        tokens.push_back({ExprTokenType::NUMBER, val, ""});
        i = end;
        continue;
      }

      // $ alone = current address; $FF = hex; we need context
      if (c == '$') {
        // If next char is hex digit, it's $XX hex literal
        if (i + 1 < expr.size() &&
            isxdigit(static_cast<unsigned char>(expr[i + 1]))) {
          i++;  // skip $
          size_t const start = i;
          while (i < expr.size() &&
                 isxdigit(static_cast<unsigned char>(expr[i])))
            i++;
          int32_t const val = static_cast<int32_t>(
              std::stoul(expr.substr(start, i - start), nullptr, 16));
          tokens.push_back({ExprTokenType::NUMBER, val, ""});
        } else {
          // $ = current address
          tokens.push_back({ExprTokenType::DOLLAR, 0, "$"});
          i++;
        }
        continue;
      }

      // # hex prefix: #FF
      if (c == '#') {
        i++;  // skip #
        size_t const start = i;
        while (i < expr.size() && isxdigit(static_cast<unsigned char>(expr[i])))
          i++;
        if (i == start) {
          error = "expected hex digit after #";
          return false;
        }
        int32_t const val = static_cast<int32_t>(
            std::stoul(expr.substr(start, i - start), nullptr, 16));
        tokens.push_back({ExprTokenType::NUMBER, val, ""});
        continue;
      }

      // Note: & hex prefix and % binary prefix are handled above (before
      // operators)

      // 0x hex prefix
      if (c == '0' && i + 1 < expr.size() &&
          (expr[i + 1] == 'x' || expr[i + 1] == 'X')) {
        i += 2;
        size_t const start = i;
        while (i < expr.size() && isxdigit(static_cast<unsigned char>(expr[i])))
          i++;
        if (i == start) {
          error = "expected hex digit after 0x";
          return false;
        }
        int32_t const val = static_cast<int32_t>(
            std::stoul(expr.substr(start, i - start), nullptr, 16));
        tokens.push_back({ExprTokenType::NUMBER, val, ""});
        continue;
      }

      // Decimal number
      if (isdigit(static_cast<unsigned char>(c))) {
        size_t const start = i;
        while (i < expr.size() && isxdigit(static_cast<unsigned char>(expr[i])))
          i++;
        // Check for 'h' suffix (e.g. 0FFh, 38h)
        if (i < expr.size() && (expr[i] == 'h' || expr[i] == 'H')) {
          int32_t const val = static_cast<int32_t>(
              std::stoul(expr.substr(start, i - start), nullptr, 16));
          i++;  // skip 'h'
          tokens.push_back({ExprTokenType::NUMBER, val, ""});
        } else {
          // Pure decimal (only digits, not hex letters)
          // Re-scan for just decimal digits
          i = start;
          while (i < expr.size() &&
                 isdigit(static_cast<unsigned char>(expr[i])))
            i++;
          int32_t const val =
              static_cast<int32_t>(std::stol(expr.substr(start, i - start)));
          tokens.push_back({ExprTokenType::NUMBER, val, ""});
        }
        continue;
      }

      // Symbol/label name
      if (isalpha(static_cast<unsigned char>(c)) || c == '_' || c == '.') {
        size_t const start = i;
        while (i < expr.size() && is_label_char(expr[i])) i++;
        // The bitwise operators and modulo as words, where an operator fits.
        if (!expect_value) {
          std::string const word_op = to_upper(expr.substr(start, i - start));
          const char* op = nullptr;
          if (word_op == "AND") op = "&";
          if (word_op == "OR") op = "|";
          if (word_op == "XOR") op = "^";
          if (word_op == "MOD") op = "%";
          if (op != nullptr) {
            tokens.push_back({ExprTokenType::OP, 0, op});
            continue;
          }
        }
        tokens.push_back(
            {ExprTokenType::SYMBOL, 0, expr.substr(start, i - start)});
        continue;
      }

      error = std::string("unexpected character '") + c + "' in expression";
      return false;
    }
  } catch (const std::invalid_argument&) {
    error = "invalid numeric literal in expression";
    return false;
  } catch (const std::out_of_range&) {
    error = "numeric literal out of range";
    return false;
  }
  tokens.push_back({ExprTokenType::END, 0, ""});
  return true;
}
}  // namespace

bool Z80Assembler::eval_expr(const std::string& expr,
                             const std::map<std::string, word>& symbols,
                             word current_addr, int32_t& result,
                             std::string& error) {
  std::string const trimmed = trim(expr);
  if (trimmed.empty()) {
    error = "empty expression";
    return false;
  }

  std::vector<ExprToken> tokens;
  if (!tokenize_expr(trimmed, tokens, error)) return false;

  // Recursive descent with left-to-right evaluation (no operator precedence —
  // Maxam compat) Forward declarations for mutual recursion
  struct Parser {
    const std::vector<ExprToken>& tokens;
    const std::map<std::string, word>& symbols;
    word current_addr;
    size_t pos;
    std::string error;
    int depth = 0;

    bool parse_atom(int32_t& val) {
      if (depth >= expr_math::kMaxDepth) {
        error = expr_math::kTooDeep;
        return false;
      }
      depth++;
      bool const ok = parse_atom_here(val);
      depth--;
      return ok;
    }

    bool parse_atom_here(int32_t& val) {
      if (pos >= tokens.size()) {
        error = "unexpected end of expression";
        return false;
      }
      auto& t = tokens[pos];

      if (t.type == ExprTokenType::NUMBER) {
        val = t.value;
        pos++;
        return true;
      }
      if (t.type == ExprTokenType::DOLLAR) {
        val = current_addr;
        pos++;
        return true;
      }
      if (t.type == ExprTokenType::SYMBOL) {
        auto it = symbols.find(symbol_key(t.text));
        if (it == symbols.end()) {
          error = "undefined symbol '" + t.text + "'";
          return false;
        }
        val = it->second;
        pos++;
        return true;
      }
      if (t.type == ExprTokenType::TILDE) {
        pos++;
        int32_t operand;
        if (!parse_atom(operand)) return false;
        val = ~operand;
        return true;
      }
      if (t.type == ExprTokenType::LPAREN) {
        pos++;  // skip (
        if (!parse_expr(val)) return false;
        if (pos >= tokens.size() || tokens[pos].type != ExprTokenType::RPAREN) {
          error = "missing closing parenthesis";
          return false;
        }
        pos++;  // skip )
        return true;
      }
      // Unary minus/plus
      if (t.type == ExprTokenType::OP && (t.text == "-" || t.text == "+")) {
        pos++;
        int32_t operand;
        if (!parse_atom(operand)) return false;
        val = (t.text == "-") ? expr_math::sub(0, operand) : operand;
        return true;
      }
      error = "unexpected token '" + t.text + "'";
      return false;
    }

    bool parse_expr(int32_t& val) {
      if (!parse_atom(val)) return false;
      // Left-to-right: all binary operators have equal precedence
      while (pos < tokens.size() && tokens[pos].type == ExprTokenType::OP) {
        std::string const op = tokens[pos].text;
        pos++;
        int32_t rhs;
        if (!parse_atom(rhs)) return false;
        if (op == "+") {
          val = expr_math::add(val, rhs);
        } else if (op == "-") {
          val = expr_math::sub(val, rhs);
        } else if (op == "*") {
          val = expr_math::mul(val, rhs);
        } else if (op == "/") {
          if (rhs == 0) {
            error = "division by zero";
            return false;
          }
          val = expr_math::div(val, rhs);
        } else if (op == "%") {
          if (rhs == 0) {
            error = "modulo by zero";
            return false;
          }
          val = expr_math::mod(val, rhs);
        } else if (op == "&") {
          val &= rhs;
        } else if (op == "|") {
          val |= rhs;
        } else if (op == "^") {
          val ^= rhs;
        } else if (op == "<<") {
          val = expr_math::shl(val, rhs);
        } else if (op == ">>") {
          val = expr_math::shr(val, rhs);
        } else {
          error = "unknown operator '" + op + "'";
          return false;
        }
      }
      return true;
    }
  };

  Parser p{tokens, symbols, current_addr, 0, ""};
  if (!p.parse_expr(result)) {
    error = p.error;
    return false;
  }
  if (p.pos < tokens.size() && tokens[p.pos].type != ExprTokenType::END) {
    error = "unexpected token after expression";
    return false;
  }
  return true;
}

// ── Parser ──

namespace {
// Words other CPC assemblers act on and this one does not. Only used to say
// so: any of them can still name a label.
bool is_unsupported_word(const std::string& word) {
  static const char* const words[] = {
      "ALIGN",  "BANK",   "BRK",    "ELSE",  "ENDIF", "ENDM", "IF",
      "IFDEF",  "IFNDEF", "INCBIN", "LET",   "LIMIT", "LIST", "INCLUDE",
      "INSERT", "MACRO",  "MEND",   "PRINT", "READ",  "REND", "REPEAT",
      "RUN",    "SAVE",   "WEND",   "WHILE", "WRITE", nullptr};
  for (const char* const* w = words; *w; ++w)
    if (word == *w) return true;
  return false;
}

// Whether a word can start a statement, supported or not.
bool is_statement_word(const std::string& word) {
  return Z80Assembler::is_directive(word) || z80_is_mnemonic_keyword(word) ||
         is_unsupported_word(word);
}
}  // namespace

Z80Assembler::Label Z80Assembler::split_label(const std::string& statement) {
  z80_opcode_table_init();  // Format can come before any assembly
  if (statement.empty() ||
      (!isalpha(static_cast<unsigned char>(statement[0])) &&
       statement[0] != '_' && statement[0] != '.'))
    return {};
  size_t end = 0;
  while (end < statement.size() && is_label_char(statement[end])) end++;
  std::string const name = statement.substr(0, end);
  std::string const word = to_upper(name);
  std::string const after = trim(statement.substr(end));
  std::string const next =
      to_upper(after.substr(0, after.find_first_of(" \t:")));

  // "text" is also a common name: a directive only with data after it.
  bool const operation =
      (is_directive(word) || z80_is_mnemonic_keyword(word)) &&
      (word != "TEXT" || (!next.empty() && !is_statement_word(next)));

  // A colon right behind it makes it a label, whatever the word is
  if (!after.empty() && after[0] == ':' &&
      (statement[end] == ':' || !operation))
    return {name, statement.find(':', end) + 1, true};
  // Without one, a label stands alone or before an operation. Anything else is
  // a misspelt or unsupported operation, reported as such.
  if (!operation &&
      (name[0] == '.' || after.empty() || is_statement_word(next)))
    return {name, end, false};
  return {};
}

std::vector<Z80Assembler::Line> Z80Assembler::parse(const std::string& source) {
  std::vector<Line> lines;
  std::istringstream stream(source);
  std::string raw_line;
  int line_num = 0;

  while (std::getline(stream, raw_line)) {
    line_num++;

    // Strip the comment, but not a ';' between quotes
    for (size_t i = 0; i < raw_line.size();) {
      if (raw_line[i] == ';') {
        raw_line.resize(i);
        break;
      }
      size_t const end = quoted_end(raw_line, i);
      i = end > i ? end : i + 1;
    }

    std::string rest = trim(raw_line);
    if (rest.empty()) continue;

    Label const label = split_label(rest);
    rest = trim(rest.substr(label.end));
    bool const bare = !label.name.empty() && !label.colon && rest.empty() &&
                      label.name[0] != '.';

    // Handle ':' statement separator
    std::vector<std::string> const statements = split_top_level(rest, ':');
    for (size_t si = 0; si < statements.size(); si++) {
      const std::string& stmt = statements[si];
      Line line;
      line.number = line_num;
      if (si == 0) {
        line.label = label.name;
        line.bare_label = bare;
      }
      if (stmt.empty() && line.label.empty()) continue;

      // Split into mnemonic + operands
      size_t const space_pos = stmt.find_first_of(" \t");
      if (space_pos == std::string::npos) {
        line.mnemonic = to_upper(stmt);
      } else {
        line.mnemonic = to_upper(stmt.substr(0, space_pos));
        line.operands = trim(stmt.substr(space_pos));
      }
      lines.push_back(std::move(line));
    }
  }

  return lines;
}

// ── Directives ──

bool Z80Assembler::is_directive(const std::string& mnemonic) {
  return mnemonic == "ORG" || mnemonic == "EQU" || mnemonic == "DEFL" ||
         mnemonic == "DEFB" || mnemonic == "DB" || mnemonic == "BYTE" ||
         mnemonic == "DEFM" || mnemonic == "TEXT" || mnemonic == "DEFW" ||
         mnemonic == "DW" || mnemonic == "WORD" || mnemonic == "DEFS" ||
         mnemonic == "DS" || mnemonic == "RMEM" || mnemonic == "END" ||
         mnemonic == "NOLIST";
}

namespace {
bool is_byte_data(const std::string& m) {
  return m == "DEFB" || m == "DB" || m == "BYTE" || m == "DEFM" || m == "TEXT";
}

bool is_word_data(const std::string& m) {
  return m == "DEFW" || m == "DW" || m == "WORD";
}

bool is_space(const std::string& m) {
  return m == "DEFS" || m == "DS" || m == "RMEM";
}

// The byte for an 8-bit value, or an error when it needs more than that.
// -256 to -1 is what ~ makes of a byte value, and the symbol table holds
// words, so a negative symbol reads &FFxx.
bool push_byte(int32_t val, std::vector<byte>& output, std::string& error) {
  if ((val < -256 || val > 255) && (val < 0xFF00 || val > 0xFFFF)) {
    error = "value " + std::to_string(val) + " does not fit in 8 bits";
    return false;
  }
  output.push_back(static_cast<byte>(val & 0xFF));
  return true;
}

// The (IX+d) displacement byte, a signed one.
bool push_displacement(int32_t val, std::vector<byte>& output,
                       std::string& error) {
  if ((val < -128 || val > 127) && (val < 0xFF80 || val > 0xFFFF)) {
    error = "displacement " + std::to_string(val) + " is outside -128 to 127";
    return false;
  }
  output.push_back(static_cast<byte>(val & 0xFF));
  return true;
}

void push_word(int32_t val, std::vector<byte>& output) {
  output.push_back(static_cast<byte>(val & 0xFF));
  output.push_back(static_cast<byte>((val >> 8) & 0xFF));
}
}  // namespace

int Z80Assembler::directive_size(const Line& line,
                                 const std::map<std::string, word>& symbols,
                                 word current_addr, std::string& error) {
  int size = 0;
  if (is_byte_data(line.mnemonic)) {
    std::string text;
    for (auto const& item : split_top_level(line.operands, ',')) {
      if (item.empty()) continue;
      size += quoted_string(item, text) ? static_cast<int>(text.size()) : 1;
    }
  } else if (is_word_data(line.mnemonic)) {
    for (auto const& item : split_top_level(line.operands, ','))
      if (!item.empty()) size += 2;
  } else if (is_space(line.mnemonic)) {
    int32_t count = 0;
    if (!eval_expr(split_top_level(line.operands, ',')[0], symbols,
                   current_addr, count, error)) {
      error = "in DEFS count: " + error;
      return -1;
    }
    if (count < 0 || count > 0x10000) {
      error = "DEFS count " + std::to_string(count) + " is out of range";
      return -1;
    }
    size = count;
  }
  return size;
}

bool Z80Assembler::encode_directive(const Line& line,
                                    const std::map<std::string, word>& symbols,
                                    word current_addr,
                                    std::vector<byte>& output,
                                    std::string& error) {
  auto const items = split_top_level(line.operands, ',');

  if (is_byte_data(line.mnemonic) || is_word_data(line.mnemonic)) {
    bool const words = is_word_data(line.mnemonic);
    std::string text;
    for (auto const& item : items) {
      if (item.empty()) continue;
      if (!words && quoted_string(item, text)) {
        for (char const c : text) output.push_back(static_cast<byte>(c));
        continue;
      }
      int32_t val = 0;
      word const here = static_cast<word>(current_addr + output.size());
      bool ok = eval_expr(item, symbols, here, val, error);
      if (ok && words) push_word(val, output);
      if (ok && !words) ok = push_byte(val, output, error);
      if (!ok) {
        error.insert(0, words ? "in DEFW: " : "in DEFB: ");
        return false;
      }
    }
    return true;
  }

  if (is_space(line.mnemonic)) {
    int const count = directive_size(line, symbols, current_addr, error);
    if (count < 0) return false;
    int32_t fill_val = 0;
    std::vector<byte> fill;
    if ((items.size() > 1 &&
         !eval_expr(items[1], symbols, current_addr, fill_val, error)) ||
        !push_byte(fill_val, fill, error)) {
      error = "in DEFS fill: " + error;
      return false;
    }
    output.assign(static_cast<size_t>(count), fill[0]);
    return true;
  }

  return true;  // the rest emits nothing and is handled by the passes
}

// ── Instruction encoding ──

// Build a mnemonic pattern from parsed mnemonic+operands for lookup in opcode
// table. E.g., mnemonic="LD", operands="A,(IX+5)" → tries patterns like "LD
// A,(IX+*)" Returns the matched opcode entry and the operand expressions.
//
// Matching looks only at the shape of the operands, never at their values, so
// pass 1 measures an instruction exactly as pass 2 encodes it.

namespace {
struct OperandMatch {
  const Z80Opcode* opcode = nullptr;
  std::vector<std::string> operand_exprs;  // operand expressions in order
};

// The number of RST, IM, BIT, RES and SET is part of the opcode, so it is
// looked up as the opcode table spells it. Empty when it is out of range.
std::string opcode_number(const std::string& mnemonic, int32_t val) {
  if (mnemonic == "RST") {
    static const char* const vectors[] = {"00H", "08H", "10H", "18H",
                                          "20H", "28H", "30H", "38H"};
    return val >= 0 && val <= 0x38 && val % 8 == 0 ? vectors[val / 8] : "";
  }
  int32_t const last = mnemonic == "IM" ? 2 : 7;
  return val >= 0 && val <= last ? std::to_string(val) : "";
}

// Try to match a mnemonic pattern from the opcode table.
// The idea: take "LD A,5" → try "LD A,*" → lookup.
// For indexed: "LD A,(IX+5)" → "LD A,(IX+*)"
// For 16-bit immediate: "LD BC,1234" → "LD BC,**"
// For indirect: "LD (1234),A" → "LD (**),A"
// `symbols` is null when only the size is wanted.
bool try_match_opcode(const std::string& mnemonic, const std::string& operands,
                      const std::map<std::string, word>* symbols,
                      word current_addr, OperandMatch& match,
                      std::string& error) {
  z80_opcode_table_init();

  if (!z80_is_mnemonic_keyword(mnemonic)) {
    error = is_unsupported_word(mnemonic)
                ? mnemonic + " is not supported by this assembler"
                : "unknown instruction: " + mnemonic;
    return false;
  }

  // First, try the mnemonic alone (no operands — NOP, RET, HALT, etc.)
  if (operands.empty()) {
    auto& results = z80_asm_lookup(mnemonic);
    if (!results.empty()) {
      match.opcode = results[0];
      return true;
    }
    error = "missing operand: " + mnemonic;
    return false;
  }

  auto ops = split_top_level(operands, ',');

  // Generate all possible patterns
  struct PatternOp {
    std::string pattern;  // the text for this operand in the lookup pattern
    std::string expr;     // its value, when it contributes an operand byte
  };

  // For each operand, generate possible replacements
  std::vector<std::vector<PatternOp>> candidates;
  for (auto& op_str : ops) {
    std::vector<PatternOp> alts;
    std::string const upper_op = to_upper(op_str);

    // 1. As-is (for register names, conditions like NZ, Z, NC, C, PO, PE, P, M)
    alts.push_back({upper_op, ""});

    if (candidates.empty() &&
        (mnemonic == "RST" || mnemonic == "IM" || mnemonic == "BIT" ||
         mnemonic == "RES" || mnemonic == "SET")) {
      // 2. A number that selects the opcode; any of them has the same size
      int32_t val = 0;
      if (symbols != nullptr &&
          !Z80Assembler::eval_expr(op_str, *symbols, current_addr, val, error))
        return false;
      std::string const number = opcode_number(mnemonic, val);
      if (number.empty()) {
        error = mnemonic + " cannot take " + std::to_string(val);
        return false;
      }
      alts.push_back({number, ""});
    } else if (upper_op.size() >= 3 && upper_op[0] == '(' &&
               upper_op.back() == ')') {
      std::string const inner = trim(op_str.substr(1, op_str.size() - 2));
      std::string const upper_inner = to_upper(inner);
      std::string const reg = upper_inner.substr(0, 2);
      std::string const offset = inner.size() > 2 ? trim(inner.substr(2)) : "";
      if ((reg == "IX" || reg == "IY") &&
          (offset.empty() || offset[0] == '+' || offset[0] == '-')) {
        // 3. (IX+expr), (IX-expr), or (IX) with no displacement. The sign is
        // part of the expression.
        alts.push_back({"(" + reg + "+*)", offset.empty() ? "0" : offset});
      } else if (upper_inner != "HL" && upper_inner != "BC" &&
                 upper_inner != "DE" && upper_inner != "SP" &&
                 upper_inner != "C") {
        // 4. (expr) — indirect addressing
        alts.push_back({"(**)", inner});
        alts.push_back({"(*)", inner});
      }
    } else if (!upper_op.empty() && upper_op[0] != '(' &&
               !is_register(upper_op)) {
      // 5. Numeric expression → * or **
      alts.push_back({"*", op_str});
      alts.push_back({"**", op_str});
    }

    candidates.push_back(std::move(alts));
  }

  // Try all combinations of candidate patterns
  auto try_lookup = [&](const std::string& pattern,
                        const std::vector<PatternOp>& selected) -> bool {
    auto& results = z80_asm_lookup(pattern);
    if (results.empty()) return false;

    match.opcode = results[0];
    match.operand_exprs.clear();
    for (auto& sel : selected)
      if (!sel.expr.empty()) match.operand_exprs.push_back(sel.expr);
    return true;
  };

  if (candidates.size() == 1) {
    for (auto& alt : candidates[0]) {
      std::string const pattern = mnemonic + " " + alt.pattern;
      if (try_lookup(pattern, {alt})) return true;
    }
  } else if (candidates.size() == 2) {
    for (auto& a0 : candidates[0]) {
      for (auto& a1 : candidates[1]) {
        std::string const pattern =
            mnemonic + " " + a0.pattern + "," + a1.pattern;
        if (try_lookup(pattern, {a0, a1})) return true;
      }
    }
  } else if (candidates.size() == 3) {
    for (auto& a0 : candidates[0]) {
      for (auto& a1 : candidates[1]) {
        for (auto& a2 : candidates[2]) {
          std::string const pattern =
              mnemonic + " " + a0.pattern + "," + a1.pattern + "," + a2.pattern;
          if (try_lookup(pattern, {a0, a1, a2})) return true;
        }
      }
    }
  }

  error = "cannot match instruction: " + mnemonic + " " + operands;
  return false;
}
}  // namespace

int Z80Assembler::instruction_size(const std::string& mnemonic,
                                   const std::string& operands,
                                   std::string& error) {
  OperandMatch match;
  if (!try_match_opcode(mnemonic, operands, nullptr, 0, match, error)) return 0;
  return match.opcode->length;
}

bool Z80Assembler::encode_instruction(
    const std::string& mnemonic, const std::string& operands,
    const std::map<std::string, word>& symbols, word current_addr,
    std::vector<byte>& output, std::string& error) {
  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  OperandMatch match;
  if (!try_match_opcode(mnemonic, operands, &symbols, current_addr, match,
                        error))
    return false;

  auto* op = match.opcode;

  std::vector<int32_t> values;
  for (auto const& expr : match.operand_exprs) {
    int32_t val = 0;
    if (!eval_expr(expr, symbols, current_addr, val, error)) return false;
    values.push_back(val);
  }

  // Emit prefix bytes
  switch (op->prefix) {
    case OpcodePrefix::NONE:
      break;
    case OpcodePrefix::CB:
      output.push_back(0xCB);
      break;
    case OpcodePrefix::ED:
      output.push_back(0xED);
      break;
    case OpcodePrefix::DD:
      output.push_back(0xDD);
      break;
    case OpcodePrefix::FD:
      output.push_back(0xFD);
      break;
    case OpcodePrefix::DDCB:
      output.push_back(0xDD);
      output.push_back(0xCB);
      break;
    case OpcodePrefix::FDCB:
      output.push_back(0xFD);
      output.push_back(0xCB);
      break;
  }

  // For DDCB/FDCB: displacement comes BEFORE the opcode byte
  if (op->prefix == OpcodePrefix::DDCB || op->prefix == OpcodePrefix::FDCB) {
    if (values.empty()) {
      error = "DDCB/FDCB instruction missing displacement";
      return false;
    }
    if (!push_displacement(values[0], output, error)) return false;
    output.push_back(op->opcode);
    return true;
  }

  // Emit opcode byte
  output.push_back(op->opcode);

  // Emit operand bytes
  if (op->is_relative && !values.empty()) {
    // Relative jump: compute offset from (current_addr + instruction_length).
    // Addresses wrap at 64K, so &0000 can jump back to &FFFE.
    int32_t const offset =
        static_cast<int16_t>(values[0] - (current_addr + op->length));
    if (offset < -128 || offset > 127) {
      error = "relative jump out of range (" + std::to_string(offset) + ")";
      return false;
    }
    output.push_back(static_cast<byte>(offset & 0xFF));
    return true;
  }

  // Non-relative operands: the *'s in the mnemonic give the operand layout
  size_t val_idx = 0;
  const char* const start = op->mnemonic;
  for (const char* m = start; *m; m++) {
    if (*m != '*') continue;
    if (val_idx >= values.size()) {
      error = "missing operand value";
      return false;
    }
    int32_t const val = values[val_idx++];
    if (*(m + 1) == '*') {
      push_word(val, output);
      m++;
    } else if (m > start && *(m - 1) == '+') {
      if (!push_displacement(val, output, error)) return false;
    } else if (!push_byte(val, output, error)) {
      return false;
    }
  }

  return true;
}

// ── Two-pass assembly ──

bool Z80Assembler::pass1(std::vector<Line>& lines,
                         std::map<std::string, word>& symbols,
                         std::vector<AsmError>& errors) {
  // The size of an instruction does not depend on any symbol.
  for (auto& line : lines) {
    if (!line.mnemonic.empty() && !is_directive(line.mnemonic))
      line.size = instruction_size(line.mnemonic, line.operands, line.error);
  }

  // An EQU, ORG or DEFS may use a name defined further down, so the lines are
  // placed again, each time with the names of the round before, until nothing
  // moves. Resolving one more name always buys another round.
  int rounds_left = 32;
  size_t fewest = SIZE_MAX;
  for (;;) {
    std::map<std::string, word> const before = symbols;
    errors.clear();
    size_t const unresolved = place_lines(lines, symbols, errors);
    if (symbols == before) return true;
    if (unresolved < fewest) {
      fewest = unresolved;
      continue;
    }
    if (--rounds_left > 0) continue;

    // Two lines that push each other around, e.g. a DEFS sized by a label
    // behind it.
    errors.clear();
    for (auto const& line : lines) {
      auto const now = symbols.find(symbol_key(line.label));
      if (now == symbols.end()) continue;
      auto const then = before.find(now->first);
      if (then == before.end() || then->second != now->second) {
        errors.push_back(
            {line.number, "the value of " + line.label + " depends on itself"});
        break;
      }
    }
    return false;
  }
}

size_t Z80Assembler::place_lines(std::vector<Line>& lines,
                                 std::map<std::string, word>& symbols,
                                 std::vector<AsmError>& errors) {
  std::map<std::string, std::string> defined;  // name -> EQU, DEFL or label
  std::int64_t addr = 0;
  size_t unresolved = 0;

  for (auto& line : lines) {
    line.bad = false;
    auto fail = [&](const std::string& message) {
      errors.push_back({line.number, message});
      line.bad = true;
    };

    std::string err;
    bool const constant = line.mnemonic == "EQU" || line.mnemonic == "DEFL";
    word const here = static_cast<word>(addr);
    int32_t value = here;
    if (constant) {
      if (line.label.empty()) {
        fail(line.mnemonic + " needs a name in front of it");
        continue;
      }
      if (!eval_expr(line.operands, symbols, here, value, err)) {
        fail(line.mnemonic + ": " + err);
        unresolved++;
        continue;
      }
    }

    if (!line.label.empty()) {
      std::string const key = symbol_key(line.label);
      std::string const kind = constant ? line.mnemonic : "label";
      auto const [it, is_new] = defined.emplace(key, kind);
      // Only DEFL gives a name a second value.
      if (is_new || (kind == "DEFL" && it->second == kind)) {
        symbols[key] = static_cast<word>(value);
      } else if (kind != "EQU" || it->second != kind ||
                 symbols[key] != static_cast<word>(value)) {
        fail("duplicate label: " + line.label);
      }
    }
    if (line.mnemonic == "END") break;
    if (line.mnemonic.empty() || constant) continue;

    if (line.mnemonic == "ORG") {
      if (eval_expr(line.operands, symbols, here, value, err)) {
        addr = static_cast<word>(value);
      } else {
        fail("ORG: " + err);
        unresolved++;
      }
      continue;
    }

    if (is_directive(line.mnemonic)) {
      line.size = directive_size(line, symbols, here, err);
      if (line.size < 0) {
        fail(err);
        unresolved++;
        line.size = 0;
      }
    } else if (line.size == 0) {
      fail(line.error);
    }
    addr += line.size;
  }

  return unresolved;
}

void Z80Assembler::pass2(const std::vector<Line>& lines,
                         std::map<std::string, word> symbols, AsmResult& result,
                         std::vector<std::pair<word, byte>>& writes) {
  std::int64_t addr = 0;
  bool past_end = false;  // reported once for each ORG

  for (auto const& line : lines) {
    if (line.mnemonic == "END") break;
    if (line.mnemonic.empty() || line.mnemonic == "EQU") continue;
    if (line.bad) {
      // Reported in pass 1
      addr += line.size;
      continue;
    }

    std::string err;
    word const here = static_cast<word>(addr);
    if (line.mnemonic == "ORG" || line.mnemonic == "DEFL") {
      int32_t val = 0;
      if (!eval_expr(line.operands, symbols, here, val, err)) {
        result.errors.push_back({line.number, line.mnemonic + ": " + err});
      } else if (line.mnemonic == "DEFL") {
        symbols[symbol_key(line.label)] = static_cast<word>(val);
      } else {
        addr = static_cast<word>(val);
        past_end = false;
      }
      continue;
    }

    // Encode
    std::vector<byte> output;
    bool ok = is_directive(line.mnemonic)
                  ? encode_directive(line, symbols, here, output, err)
                  : encode_instruction(line.mnemonic, line.operands, symbols,
                                       here, output, err);
    if (ok && output.size() != static_cast<size_t>(line.size)) {
      // Every label after this line would be wrong.
      err = "measured as " + std::to_string(line.size) +
            " bytes but encoded as " + std::to_string(output.size());
      ok = false;
    }
    if (ok && !output.empty() && !past_end && addr + line.size > 0x10000) {
      err = "the code runs past &FFFF";
      past_end = true;
      ok = false;
    }

    if (!ok) {
      result.errors.push_back({line.number, err});
    } else if (!output.empty()) {
      if (writes.empty()) result.start_addr = here;
      word at = here;
      for (byte const b : output) writes.emplace_back(at++, b);
      result.end_addr = at;
    }
    addr += line.size;
  }
}

namespace {
// The words of an operand field outside quotes, as symbol keys.
void collect_words(const std::string& operands, std::set<std::string>& words) {
  for (size_t i = 0; i < operands.size();) {
    size_t end = Z80Assembler::quoted_end(operands, i);
    if (end == i) {
      while (end < operands.size() && is_label_char(operands[end])) end++;
      if (end > i) words.insert(symbol_key(operands.substr(i, end - i)));
    }
    i = std::max(end, i + 1);
  }
}
}  // namespace

// A word alone on a line is a label, and so is a misspelt "exz".
void Z80Assembler::find_stray_labels(const std::vector<Line>& lines,
                                     std::vector<AsmError>& warnings) {
  std::set<std::string> used;
  for (auto const& line : lines) collect_words(line.operands, used);
  for (auto const& line : lines) {
    if (line.mnemonic == "END") break;
    if (line.bare_label && used.count(symbol_key(line.label)) == 0)
      warnings.push_back(
          {line.number, "warning: nothing uses the label '" + line.label +
                            "' (add a ':' if it is not a typing mistake)"});
  }
}

AsmResult Z80Assembler::build(const std::string& source,
                              std::vector<std::pair<word, byte>>& writes) {
  z80_opcode_table_init();

  AsmResult result;
  result.success = false;
  result.start_addr = 0;
  result.end_addr = 0;
  result.bytes_written = 0;

  auto lines = parse(source);

  // Pass 1: resolve labels
  if (!pass1(lines, result.symbols, result.errors)) return result;
  find_stray_labels(lines, result.warnings);
  for (auto const& line : lines) {
    if (!line.label.empty() && line.mnemonic != "EQU" &&
        line.mnemonic != "DEFL") {
      auto const at = result.symbols.find(symbol_key(line.label));
      if (at != result.symbols.end())
        result.labels.emplace_back(at->second, line.label);
    }
    if (line.mnemonic == "END") break;
  }

  // Pass 2: encode. It runs after errors too, to report all of them at once.
  pass2(lines, result.symbols, result, writes);
  std::stable_sort(
      result.errors.begin(), result.errors.end(),
      [](const AsmError& a, const AsmError& b) { return a.line < b.line; });

  result.success = result.errors.empty();
  if (result.success) result.bytes_written = static_cast<int>(writes.size());
  return result;
}

// ── Public API ──

AsmResult Z80Assembler::assemble(const std::string& source,
                                 const AsmCommit& commit) {
  std::vector<std::pair<word, byte>> writes;
  AsmResult result = build(source, writes);

  // All of the program or none of it: half would replace a working routine
  // with one that has holes.
  if (!result.success || writes.empty()) return result;

  if (!commit(writes.size(), [&writes] {
        for (auto const& [addr, b] : writes) z80_write_mem(addr, b);
      })) {
    result.success = false;
    result.bytes_written = 0;
    result.machine_busy = true;
    result.errors.push_back({0, "the machine is busy: nothing was written"});
  }
  return result;
}

AsmResult Z80Assembler::check(const std::string& source) {
  std::vector<std::pair<word, byte>> writes;
  return build(source, writes);
}
