#pragma once

// Integer rules shared by the two expression evaluators, the breakpoint
// conditions (expr_parser.cpp) and the assembler (z80_assembler.cpp): 32-bit
// signed values that wrap round, on every compiler and processor. Plain C++
// leaves the overflow undefined, and x86 stops the program on
// 0x80000000 / -1.

#include <cstdint>

namespace expr_math {

// How deeply brackets, unary operators and function calls may nest. Both
// parsers recurse for each level, on threads with a small stack.
constexpr int kMaxDepth = 64;
constexpr const char* kTooDeep = "expression too deeply nested";

constexpr std::int32_t add(std::int32_t a, std::int32_t b) {
  return static_cast<std::int32_t>(static_cast<std::uint32_t>(a) +
                                   static_cast<std::uint32_t>(b));
}
constexpr std::int32_t sub(std::int32_t a, std::int32_t b) {
  return static_cast<std::int32_t>(static_cast<std::uint32_t>(a) -
                                   static_cast<std::uint32_t>(b));
}
constexpr std::int32_t mul(std::int32_t a, std::int32_t b) {
  return static_cast<std::int32_t>(static_cast<std::uint32_t>(a) *
                                   static_cast<std::uint32_t>(b));
}
// The caller decides what a zero divisor means.
constexpr std::int32_t div(std::int32_t a, std::int32_t b) {
  return b == -1 ? sub(0, a) : a / b;
}
constexpr std::int32_t mod(std::int32_t a, std::int32_t b) {
  return b == -1 ? 0 : a % b;
}
// Only the low five bits of the count are used.
constexpr std::int32_t shl(std::int32_t a, std::int32_t count) {
  return static_cast<std::int32_t>(static_cast<std::uint32_t>(a)
                                   << (static_cast<std::uint32_t>(count) & 31));
}
constexpr std::int32_t shr(std::int32_t a, std::int32_t count) {
  return a >> (static_cast<std::uint32_t>(count) & 31);
}

}  // namespace expr_math
