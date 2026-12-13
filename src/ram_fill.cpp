#include "ram_fill.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <stdexcept>

namespace {

// The whole of `text` as an unsigned number in `base`, no
// larger than `max`. Rejects an empty string, a sign and trailing junk.
std::optional<uint64_t> parse_whole(const std::string& text, int base,
                                    uint64_t max) {
  if (text.empty() || text[0] == '-' || text[0] == '+' ||
      std::isspace(static_cast<unsigned char>(text[0])) != 0)
    return std::nullopt;
  try {
    size_t used = 0;
    const unsigned long long v = std::stoull(text, &used, base);
    if (used != text.size() || v > max) return std::nullopt;
    return v;
  } catch (const std::invalid_argument&) {
    return std::nullopt;
  } catch (const std::out_of_range&) {
    return std::nullopt;
  }
}

std::optional<uint32_t> parse_seed(const std::string& text) {
  const auto v = parse_whole(text, 10, UINT32_MAX);
  if (!v) return std::nullopt;
  return static_cast<uint32_t>(*v);
}

}  // namespace

std::optional<RamFill> ram_fill_parse(const std::string& spec) {
  RamFill f;
  if (spec == "aa55") {
    f.kind = RamFill::Kind::Alternate;
    return f;
  }
  if (spec.rfind("sparse:", 0) == 0) {
    const std::string rest = spec.substr(7);
    const size_t colon = rest.find(':');
    const auto seed = parse_seed(rest.substr(0, colon));
    if (!seed) return std::nullopt;
    f.kind = RamFill::Kind::Sparse;
    f.seed = *seed;
    f.permille = kRamFillSparseDefaultPermille;
    if (colon != std::string::npos) {
      const auto pm = parse_whole(rest.substr(colon + 1), 10, UINT32_MAX);
      if (!pm) return std::nullopt;
      f.permille = static_cast<unsigned>(std::min<uint64_t>(*pm, 1000));
    }
    return f;
  }
  if (spec.rfind("rand:", 0) == 0) {
    const auto seed = parse_seed(spec.substr(5));
    if (!seed) return std::nullopt;
    f.kind = RamFill::Kind::Random;
    f.seed = *seed;
    return f;
  }
  // A byte: 0x/0X means hex, anything else decimal (a leading zero is not
  // octal: "010" is ten).
  const bool hex =
      spec.size() > 2 && spec[0] == '0' && (spec[1] == 'x' || spec[1] == 'X');
  const auto v =
      hex ? parse_whole(spec.substr(2), 16, 0xFF) : parse_whole(spec, 10, 0xFF);
  if (!v) return std::nullopt;
  f.kind = RamFill::Kind::Byte;
  f.value = static_cast<uint8_t>(*v);
  return f;
}

void ram_fill_apply(const RamFill& fill, uint8_t* ram, size_t len) {
  if (ram == nullptr) return;
  switch (fill.kind) {
    case RamFill::Kind::Byte:
      std::memset(ram, fill.value, len);
      return;
    case RamFill::Kind::Alternate:
      for (size_t i = 0; i < len; i++) ram[i] = (i & 1) ? 0x55 : 0xAA;
      return;
    case RamFill::Kind::Random: {
      Xorshift32 rng(fill.seed);
      for (size_t i = 0; i < len; i++)
        ram[i] = static_cast<uint8_t>(rng.next() >> 24);
      return;
    }
    case RamFill::Kind::Sparse: {
      Xorshift32 rng(fill.seed);
      for (size_t i = 0; i < len; i++) {
        uint8_t v = 0;
        for (int bit = 0; bit < 8; bit++) {
          if ((rng.next() % 1000u) < fill.permille)
            v = static_cast<uint8_t>(v | (1u << bit));
        }
        ram[i] = v;
      }
      return;
    }
  }
}
