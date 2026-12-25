#include "expr_parser.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <string>
#include <system_error>

#include "debug_timers.h"
#include "expr_math.h"
#include "koncepcja.h"
#include "z80_view.h"

// ─── Tokenizer ──────────────────────────────────────────────────────

namespace {
enum class TokenType : std::uint8_t {
  NUMBER,
  IDENT,
  LPAREN,
  RPAREN,
  COMMA,
  PLUS,
  MINUS,
  STAR,
  SLASH,
  LT,
  LE,
  GT,
  GE,
  EQ,
  NE,
  END,
  ERROR,
};
}  // namespace

namespace {
struct Token {
  TokenType type;
  int32_t num_value = 0;
  std::string str_value;
};
}  // namespace

namespace {
class Tokenizer {
 public:
  explicit Tokenizer(const std::string& input) : src(input), pos(0) {}

  Token next() {
    Token t = next_raw();
    // Operand tracking for the '&'/'%' prefix-vs-operator decision: a NUMBER,
    // a ')' or a value-shaped IDENT completes an operand; the word-operators
    // do not.
    if (t.type == TokenType::NUMBER || t.type == TokenType::RPAREN) {
      after_operand = true;
    } else if (t.type == TokenType::IDENT) {
      std::string n = t.str_value;
      std::transform(n.begin(), n.end(), n.begin(),
                     [](unsigned char c) { return std::tolower(c); });
      after_operand =
          n != "and" && n != "or" && n != "xor" && n != "mod" && n != "not";
    } else {
      after_operand = false;
    }
    return t;
  }

  Token next_raw() {
    skip_ws();
    if (pos >= src.size()) return {TokenType::END, 0, {}};

    char const ch = src[pos];

    // Parentheses and comma
    if (ch == '(') {
      pos++;
      return {TokenType::LPAREN, 0, {}};
    }
    if (ch == ')') {
      pos++;
      return {TokenType::RPAREN, 0, {}};
    }
    if (ch == ',') {
      pos++;
      return {TokenType::COMMA, 0, {}};
    }
    if (ch == '+') {
      pos++;
      return {TokenType::PLUS, 0, {}};
    }
    if (ch == '-') {
      pos++;
      return {TokenType::MINUS, 0, {}};
    }
    if (ch == '*') {
      pos++;
      return {TokenType::STAR, 0, {}};
    }
    if (ch == '/') {
      pos++;
      return {TokenType::SLASH, 0, {}};
    }

    // Comparison operators
    if (ch == '<') {
      pos++;
      if (pos < src.size() && src[pos] == '=') {
        pos++;
        return {TokenType::LE, 0, {}};
      }
      if (pos < src.size() && src[pos] == '>') {
        pos++;
        return {TokenType::NE, 0, {}};
      }
      return {TokenType::LT, 0, {}};
    }
    if (ch == '>') {
      pos++;
      if (pos < src.size() && src[pos] == '=') {
        pos++;
        return {TokenType::GE, 0, {}};
      }
      return {TokenType::GT, 0, {}};
    }
    if (ch == '=') {
      pos++;
      if (pos < src.size() && src[pos] == '=') pos++;  // accept both = and ==
      return {TokenType::EQ, 0, {}};
    }
    if (ch == '!' && pos + 1 < src.size() && src[pos + 1] == '=') {
      pos += 2;
      return {TokenType::NE, 0, {}};
    }

    // Number: decimal, #hex, &hex, $hex, 0xhex, %binary. The CPC prefixes
    // '&' and '%' double as the AND and MOD operators: after a complete
    // operand they cannot start a number, so they lex as the word-operators
    // the grammar already knows ("f & 1" == "f and 1"). In value position
    // they stay prefixes ("f & &41"). Same context rule the assembler uses.
    if (ch == '&' && after_operand) {
      pos++;
      return {TokenType::IDENT, 0, "and"};
    }
    if (ch == '%' && after_operand) {
      pos++;
      return {TokenType::IDENT, 0, "mod"};
    }
    if (ch == '#' || ch == '&' || ch == '$') {
      pos++;
      return parse_hex();
    }
    if (ch == '0' && pos + 1 < src.size() &&
        (src[pos + 1] == 'x' || src[pos + 1] == 'X')) {
      pos += 2;
      return parse_hex();
    }
    if (ch == '%') {
      pos++;
      return parse_binary();
    }
    if (std::isdigit(static_cast<unsigned char>(ch))) {
      return parse_decimal();
    }

    // Identifier (register, variable, keyword, function name)
    if (std::isalpha(static_cast<unsigned char>(ch)) || ch == '_' ||
        ch == '\'') {
      return parse_ident();
    }

    Token err;
    err.type = TokenType::ERROR;
    err.str_value = "unexpected character: ";
    err.str_value += ch;
    pos++;
    return err;
  }

 private:
  const std::string& src;
  size_t pos;
  bool after_operand = false;

  void skip_ws() {
    while (pos < src.size() &&
           std::isspace(static_cast<unsigned char>(src[pos])))
      pos++;
  }

  // The digits from `start` to `pos`. A number that needs more than 32 bits
  // is an error in the text, never an exception: the callers on the KCPC and
  // UI threads have nobody above them to catch one.
  Token number_token(size_t start, int base) const {
    std::uint32_t value = 0;
    auto const [end, ec] =
        std::from_chars(src.data() + start, src.data() + pos, value, base);
    if (ec != std::errc()) return {TokenType::ERROR, 0, "number too large"};
    return {TokenType::NUMBER, static_cast<int32_t>(value), {}};
  }

  Token parse_hex() {
    size_t const start = pos;
    while (pos < src.size() &&
           std::isxdigit(static_cast<unsigned char>(src[pos])))
      pos++;
    if (pos == start) return {TokenType::ERROR, 0, "expected hex digits"};
    return number_token(start, 16);
  }

  Token parse_binary() {
    size_t const start = pos;
    while (pos < src.size() && (src[pos] == '0' || src[pos] == '1')) pos++;
    if (pos == start) return {TokenType::ERROR, 0, "expected binary digits"};
    return number_token(start, 2);
  }

  Token parse_decimal() {
    size_t const start = pos;
    while (pos < src.size() &&
           std::isdigit(static_cast<unsigned char>(src[pos])))
      pos++;
    return number_token(start, 10);
  }

  Token parse_ident() {
    size_t const start = pos;
    // Allow alphanumeric, underscore, and trailing apostrophe (for AF' etc.)
    while (pos < src.size() &&
           (std::isalnum(static_cast<unsigned char>(src[pos])) ||
            src[pos] == '_' || src[pos] == '\'')) {
      pos++;
    }
    Token t;
    t.type = TokenType::IDENT;
    t.str_value = src.substr(start, pos - start);
    return t;
  }
};
}  // namespace

// ─── Parser (recursive descent) ─────────────────────────────────────

namespace {
class Parser {
 public:
  explicit Parser(const std::string& input) : tok(input) {}

  std::unique_ptr<ExprNode> parse(std::string& error) {
    advance();
    auto node = parse_or_expr();
    if (!node) {
      error = err;
      return nullptr;
    }
    if (cur.type != TokenType::END) {
      error = cur.type == TokenType::ERROR
                  ? cur.str_value
                  : "unexpected token after expression";
      return nullptr;
    }
    return node;
  }

 private:
  Tokenizer tok;
  Token cur;
  std::string err;
  int depth = 0;
  int tokens = 0;

  // A chain like 1+1+1 parses without recursion but makes a tree as deep as
  // it is long, which expr_eval() and the destructor walk recursively. Every
  // node takes at least one token, so this bounds the tree.
  static constexpr int kMaxTokens = 1000;

  void advance() {
    if (++tokens > kMaxTokens) {
      cur = {TokenType::ERROR, 0, "expression too long"};
    } else {
      cur = tok.next();
    }
  }

  // Helper to make nodes
  static std::unique_ptr<ExprNode> make_literal(int32_t v) {
    auto n = std::make_unique<ExprNode>();
    n->type = ExprNodeType::LITERAL;
    n->value = v;
    return n;
  }
  static std::unique_ptr<ExprNode> make_var(const std::string& name) {
    auto n = std::make_unique<ExprNode>();
    n->type = ExprNodeType::VARIABLE;
    n->name = name;
    return n;
  }
  static std::unique_ptr<ExprNode> make_binop(BinaryOp op,
                                              std::unique_ptr<ExprNode> lhs,
                                              std::unique_ptr<ExprNode> rhs) {
    auto n = std::make_unique<ExprNode>();
    n->type = ExprNodeType::BINARY_OP;
    n->op = op;
    n->left = std::move(lhs);
    n->right = std::move(rhs);
    return n;
  }
  static std::unique_ptr<ExprNode> make_not(std::unique_ptr<ExprNode> operand) {
    auto n = std::make_unique<ExprNode>();
    n->type = ExprNodeType::UNARY_NOT;
    n->left = std::move(operand);
    return n;
  }
  static std::unique_ptr<ExprNode> make_func(const std::string& name,
                                             std::unique_ptr<ExprNode> arg) {
    auto n = std::make_unique<ExprNode>();
    n->type = ExprNodeType::FUNCTION_CALL;
    n->name = name;
    n->arg = std::move(arg);
    return n;
  }

  // Lowercase helper
  static std::string lower(const std::string& s) {
    std::string r = s;
    std::transform(r.begin(), r.end(), r.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    return r;
  }

  // Grammar: or_expr := xor_expr ('or' xor_expr)*
  std::unique_ptr<ExprNode> parse_or_expr() {
    auto node = parse_xor_expr();
    if (!node) return nullptr;
    while (cur.type == TokenType::IDENT && lower(cur.str_value) == "or") {
      advance();
      auto rhs = parse_xor_expr();
      if (!rhs) return nullptr;
      node = make_binop(BinaryOp::OR, std::move(node), std::move(rhs));
    }
    return node;
  }

  // xor_expr := and_expr ('xor' and_expr)*
  std::unique_ptr<ExprNode> parse_xor_expr() {
    auto node = parse_and_expr();
    if (!node) return nullptr;
    while (cur.type == TokenType::IDENT && lower(cur.str_value) == "xor") {
      advance();
      auto rhs = parse_and_expr();
      if (!rhs) return nullptr;
      node = make_binop(BinaryOp::XOR, std::move(node), std::move(rhs));
    }
    return node;
  }

  // and_expr := cmp_expr ('and' cmp_expr)*
  std::unique_ptr<ExprNode> parse_and_expr() {
    auto node = parse_cmp_expr();
    if (!node) return nullptr;
    while (cur.type == TokenType::IDENT && lower(cur.str_value) == "and") {
      advance();
      auto rhs = parse_cmp_expr();
      if (!rhs) return nullptr;
      node = make_binop(BinaryOp::AND, std::move(node), std::move(rhs));
    }
    return node;
  }

  // cmp_expr := add_expr (('<'|'<='|'='|'>='|'>'|'<>'|'!=') add_expr)?
  std::unique_ptr<ExprNode> parse_cmp_expr() {
    auto node = parse_add_expr();
    if (!node) return nullptr;
    BinaryOp op;
    bool found = true;
    switch (cur.type) {
      case TokenType::LT:
        op = BinaryOp::LT;
        break;
      case TokenType::LE:
        op = BinaryOp::LE;
        break;
      case TokenType::EQ:
        op = BinaryOp::EQ;
        break;
      case TokenType::GE:
        op = BinaryOp::GE;
        break;
      case TokenType::GT:
        op = BinaryOp::GT;
        break;
      case TokenType::NE:
        op = BinaryOp::NE;
        break;
      default:
        found = false;
    }
    if (found) {
      advance();
      auto rhs = parse_add_expr();
      if (!rhs) return nullptr;
      node = make_binop(op, std::move(node), std::move(rhs));
    }
    return node;
  }

  // add_expr := mul_expr (('+'|'-') mul_expr)*
  std::unique_ptr<ExprNode> parse_add_expr() {
    auto node = parse_mul_expr();
    if (!node) return nullptr;
    while (cur.type == TokenType::PLUS || cur.type == TokenType::MINUS) {
      BinaryOp const op =
          (cur.type == TokenType::PLUS) ? BinaryOp::ADD : BinaryOp::SUB;
      advance();
      auto rhs = parse_mul_expr();
      if (!rhs) return nullptr;
      node = make_binop(op, std::move(node), std::move(rhs));
    }
    return node;
  }

  // mul_expr := unary (('*'|'/'|'mod') unary)*
  std::unique_ptr<ExprNode> parse_mul_expr() {
    auto node = parse_unary();
    if (!node) return nullptr;
    while (true) {
      BinaryOp op;
      if (cur.type == TokenType::STAR)
        op = BinaryOp::MUL;
      else if (cur.type == TokenType::SLASH)
        op = BinaryOp::DIV;
      else if (cur.type == TokenType::IDENT && lower(cur.str_value) == "mod")
        op = BinaryOp::MOD;
      else
        break;
      advance();
      auto rhs = parse_unary();
      if (!rhs) return nullptr;
      node = make_binop(op, std::move(node), std::move(rhs));
    }
    return node;
  }

  // unary := 'not' unary | '-' unary | atom
  std::unique_ptr<ExprNode> parse_unary() {
    if (depth >= expr_math::kMaxDepth) {
      err = expr_math::kTooDeep;
      return nullptr;
    }
    depth++;
    auto node = parse_unary_here();
    depth--;
    return node;
  }

  std::unique_ptr<ExprNode> parse_unary_here() {
    if (cur.type == TokenType::IDENT && lower(cur.str_value) == "not") {
      advance();
      auto operand = parse_unary();
      if (!operand) return nullptr;
      return make_not(std::move(operand));
    }
    if (cur.type == TokenType::MINUS) {
      advance();
      auto operand = parse_unary();
      if (!operand) return nullptr;
      // Negate: 0 - operand
      return make_binop(BinaryOp::SUB, make_literal(0), std::move(operand));
    }
    return parse_atom();
  }

  // atom := number | variable | function '(' expr ')' | '(' expr ')'
  std::unique_ptr<ExprNode> parse_atom() {
    if (cur.type == TokenType::NUMBER) {
      auto node = make_literal(cur.num_value);
      advance();
      return node;
    }
    if (cur.type == TokenType::LPAREN) {
      advance();
      auto node = parse_or_expr();
      if (!node) return nullptr;
      if (cur.type != TokenType::RPAREN) {
        err = "expected ')'";
        return nullptr;
      }
      advance();
      return node;
    }
    if (cur.type == TokenType::IDENT) {
      std::string const name = cur.str_value;
      advance();
      // Check if it's a function call
      if (cur.type == TokenType::LPAREN) {
        advance();
        auto arg = parse_or_expr();
        if (!arg) return nullptr;
        if (cur.type != TokenType::RPAREN) {
          err = "expected ')' after function argument";
          return nullptr;
        }
        advance();
        return make_func(lower(name), std::move(arg));
      }
      // It's a variable
      return make_var(name);
    }
    if (cur.type == TokenType::ERROR) {
      err = cur.str_value;
    } else {
      err = "unexpected token";
    }
    return nullptr;
  }
};
}  // namespace

// ─── Public API: parse ──────────────────────────────────────────────

// external API consumed by other translation units/tests; internal linkage
// would break the link.
// NOLINTNEXTLINE(misc-use-internal-linkage)
namespace {
// Forward declarations of the evaluator's name authorities, used at parse
// time so an unknown name is an error the user sees when arming, not a
// silent constant 0 discovered days later (beads-tib2).
bool expr_variable_known(const std::string& name);
bool expr_function_known(const std::string& name);

bool validate_names(const ExprNode* node, std::string& error) {
  if (node == nullptr) return true;
  switch (node->type) {
    case ExprNodeType::VARIABLE:
      if (!expr_variable_known(node->name)) {
        error = "unknown name '" + node->name + "'";
        return false;
      }
      return true;
    case ExprNodeType::FUNCTION_CALL:
      if (!expr_function_known(node->name)) {
        error = "unknown function '" + node->name + "'";
        return false;
      }
      return validate_names(node->arg.get(), error);
    default:
      return validate_names(node->left.get(), error) &&
             validate_names(node->right.get(), error) &&
             validate_names(node->arg.get(), error);
  }
}
}  // namespace

std::unique_ptr<ExprNode> expr_parse(const std::string& input,
                                     std::string& error) {
  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  Parser p(input);
  auto ast = p.parse(error);
  if (ast && !validate_names(ast.get(), error)) return nullptr;
  return ast;
}

// ─── Evaluator ──────────────────────────────────────────────────────

// Resolve a register variable name to its value (case-insensitive)
namespace {
// The single authority on names: resolves AND reports existence, so parse
// validation and evaluation can never drift apart (an unknown name silently
// evaluating to 0 is how `bp add ... if carry` armed cleanly and never fired
// — beads-tib2).
int32_t resolve_variable_impl(const std::string& name, const ExprContext& ctx,
                              bool* found) {
  *found = true;
  if (!ctx.z80) return 0;
  const t_z80regs& z = *ctx.z80;

  // Normalize to lowercase for uniform matching
  //
  // clang-tidy FP — std::transform writes in place.
  // NOLINTNEXTLINE(misc-const-correctness)
  std::string n = name;
  std::transform(n.begin(), n.end(), n.begin(),
                 [](unsigned char c) { return std::tolower(c); });

  // 8-bit registers
  if (n == "a") return z.AF.b.h;
  if (n == "f") return z.AF.b.l;
  if (n == "b") return z.BC.b.h;
  if (n == "c") return z.BC.b.l;
  if (n == "d") return z.DE.b.h;
  if (n == "e") return z.DE.b.l;
  if (n == "h") return z.HL.b.h;
  if (n == "l") return z.HL.b.l;
  if (n == "i") return z.I;
  if (n == "r") return z.R;

  // 16-bit registers
  if (n == "af") return z.AF.w.l;
  if (n == "bc") return z.BC.w.l;
  if (n == "de") return z.DE.w.l;
  if (n == "hl") return z.HL.w.l;
  if (n == "ix") return z.IX.w.l;
  if (n == "iy") return z.IY.w.l;
  if (n == "sp") return z.SP.w.l;
  if (n == "pc") return z.PC.w.l;

  // IX/IY halves
  if (n == "ixh") return z.IX.b.h;
  if (n == "ixl") return z.IX.b.l;
  if (n == "iyh") return z.IY.b.h;
  if (n == "iyl") return z.IY.b.l;

  // Shadow registers (accept both AF' and AFx forms)
  if (n == "af'" || n == "afx") return z.AFx.w.l;
  if (n == "bc'" || n == "bcx") return z.BCx.w.l;
  if (n == "de'" || n == "dex") return z.DEx.w.l;
  if (n == "hl'" || n == "hlx") return z.HLx.w.l;

  // Status
  if (n == "im") return z.IM;
  if (n == "iff1") return z.IFF1;
  if (n == "iff2") return z.IFF2;

  // Flags, by name (F bit layout: C=0, N=1, P/V=2, H=4, Z=6, S=7)
  if (n == "carry") return (z.AF.b.l & 0x01) != 0 ? 1 : 0;
  if (n == "nsub") return (z.AF.b.l & 0x02) != 0 ? 1 : 0;
  if (n == "parity" || n == "overflow") return (z.AF.b.l & 0x04) != 0 ? 1 : 0;
  if (n == "halfcarry") return (z.AF.b.l & 0x10) != 0 ? 1 : 0;
  if (n == "zero") return (z.AF.b.l & 0x40) != 0 ? 1 : 0;
  if (n == "sign") return (z.AF.b.l & 0x80) != 0 ? 1 : 0;

  // Context variables
  if (n == "address") return ctx.address;
  if (n == "value") return ctx.value;
  if (n == "previous") return ctx.previous;
  if (n == "mode") return ctx.mode;

  *found = false;
  return 0;
}

int32_t resolve_variable(const std::string& name, const ExprContext& ctx) {
  bool found = false;
  return resolve_variable_impl(name, ctx, &found);
}

bool expr_variable_known(const std::string& name) {
  static t_z80regs dummy{};
  ExprContext ctx;
  ctx.z80 = &dummy;
  bool found = false;
  resolve_variable_impl(name, ctx, &found);
  return found;
}
}  // namespace

// Function calls: ONE table owns both the name set and the dispatch, so a
// new function cannot exist for the evaluator without existing for the
// parser's arm-time validation (and vice versa) — the identifier fix's
// single-authority rule, applied to functions.
namespace {
struct ExprFunction {
  const char* name;
  int32_t (*fn)(int32_t arg, const ExprContext& ctx);
};

const ExprFunction kExprFunctions[] = {
    {"peek",
     [](int32_t arg, const ExprContext&) -> int32_t {
       return z80_read_mem(static_cast<word>(arg));
     }},
    {"byte",
     [](int32_t arg, const ExprContext&) -> int32_t { return arg & 0xFF; }},
    {"hibyte",
     [](int32_t arg, const ExprContext&) -> int32_t {
       return (arg >> 8) & 0xFF;
     }},
    {"word",
     [](int32_t arg, const ExprContext&) -> int32_t { return arg & 0xFFFF; }},
    {"hiword",
     [](int32_t arg, const ExprContext&) -> int32_t {
       return (arg >> 16) & 0xFFFF;
     }},
    {"ay",
     [](int32_t arg, const ExprContext& ctx) -> int32_t {
       if (ctx.psg && arg >= 0 && arg < 16) {
         auto* psg = static_cast<t_PSG*>(ctx.psg);
         return psg->RegisterAY.Index[arg];
       }
       return 0;
     }},
    {"crtc",
     [](int32_t arg, const ExprContext& ctx) -> int32_t {
       if (ctx.crtc && arg >= 0 && arg < 18) {
         auto* crtc = static_cast<t_CRTC*>(ctx.crtc);
         return crtc->registers[arg];
       }
       return 0;
     }},
    {"timer_start",
     [](int32_t arg, const ExprContext&) -> int32_t {
       g_debug_timers.timer_start(arg, g_tstate_counter);
       return 0;
     }},
    {"timer_stop",
     [](int32_t arg, const ExprContext&) -> int32_t {
       return g_debug_timers.timer_stop(arg, g_tstate_counter);
     }},
};

const ExprFunction* find_function(const std::string& name) {
  for (const auto& f : kExprFunctions)
    if (name == f.name) return &f;
  return nullptr;
}

int32_t resolve_function(const std::string& name, int32_t arg,
                         const ExprContext& ctx) {
  const ExprFunction* f = find_function(name);
  return f != nullptr ? f->fn(arg, ctx) : 0;
}

bool expr_function_known(const std::string& name) {
  return find_function(name) != nullptr;
}
}  // namespace

int32_t expr_eval(const ExprNode* node, const ExprContext& ctx) {
  if (!node) return 0;

  switch (node->type) {
    case ExprNodeType::LITERAL:
      return node->value;

    case ExprNodeType::VARIABLE:
      return resolve_variable(node->name, ctx);

    case ExprNodeType::UNARY_NOT: {
      // Logical negation against the dialect's nonzero-truth rule. Bitwise ~
      // made `not carry` always true: flags return 0/1, and ~0/~1 are both
      // nonzero. Comparisons already return -1/0; match that so `not` composes
      // with flag names and with `f & 1` the same way.
      return expr_eval(node->left.get(), ctx) != 0 ? 0 : -1;
    }

    case ExprNodeType::FUNCTION_CALL:
      return resolve_function(node->name, expr_eval(node->arg.get(), ctx), ctx);

    case ExprNodeType::BINARY_OP: {
      int32_t const lv = expr_eval(node->left.get(), ctx);
      int32_t const rv = expr_eval(node->right.get(), ctx);
      switch (node->op) {
        case BinaryOp::ADD:
          return expr_math::add(lv, rv);
        case BinaryOp::SUB:
          return expr_math::sub(lv, rv);
        case BinaryOp::MUL:
          return expr_math::mul(lv, rv);
        case BinaryOp::DIV:
          return rv == 0 ? 0 : expr_math::div(lv, rv);
        case BinaryOp::MOD:
          return rv == 0 ? 0 : expr_math::mod(lv, rv);
        case BinaryOp::AND:
          return lv & rv;
        case BinaryOp::OR:
          return lv | rv;
        case BinaryOp::XOR:
          return lv ^ rv;
        case BinaryOp::LT:
          return lv < rv ? -1 : 0;
        case BinaryOp::LE:
          return lv <= rv ? -1 : 0;
        case BinaryOp::EQ:
          return lv == rv ? -1 : 0;
        case BinaryOp::GE:
          return lv >= rv ? -1 : 0;
        case BinaryOp::GT:
          return lv > rv ? -1 : 0;
        case BinaryOp::NE:
          return lv != rv ? -1 : 0;
      }
      return 0;
    }
  }
  return 0;
}

// ─── Stringify ──────────────────────────────────────────────────────

namespace {
const char* binop_str(BinaryOp op) {
  switch (op) {
    case BinaryOp::ADD:
      return "+";
    case BinaryOp::SUB:
      return "-";
    case BinaryOp::MUL:
      return "*";
    case BinaryOp::DIV:
      return "/";
    case BinaryOp::MOD:
      return " mod ";
    case BinaryOp::AND:
      return " and ";
    case BinaryOp::OR:
      return " or ";
    case BinaryOp::XOR:
      return " xor ";
    case BinaryOp::LT:
      return "<";
    case BinaryOp::LE:
      return "<=";
    case BinaryOp::EQ:
      return "=";
    case BinaryOp::GE:
      return ">=";
    case BinaryOp::GT:
      return ">";
    case BinaryOp::NE:
      return "<>";
  }
  return "?";
}
}  // namespace

std::string expr_to_string(const ExprNode* node) {
  if (!node) return "";
  switch (node->type) {
    case ExprNodeType::LITERAL: {
      char buf[16];
      if (node->value < 0 || node->value > 255) {
        snprintf(buf, sizeof(buf), "#%X",
                 static_cast<unsigned>(node->value) & 0xFFFFFFFF);
      } else {
        snprintf(buf, sizeof(buf), "%d", node->value);
      }
      return buf;
    }
    case ExprNodeType::VARIABLE:
      return node->name;
    case ExprNodeType::UNARY_NOT:
      return "not " + expr_to_string(node->left.get());
    case ExprNodeType::BINARY_OP:
      return "(" + expr_to_string(node->left.get()) + binop_str(node->op) +
             expr_to_string(node->right.get()) + ")";
    case ExprNodeType::FUNCTION_CALL:
      return node->name + "(" + expr_to_string(node->arg.get()) + ")";
  }
  return "";
}
