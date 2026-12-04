#pragma once

/* system.ram_fill: what the CPC's RAM holds at power-on.
 *
 *   0 (default) | a byte (255 or 0xFF; a bare FF is rejected) | aa55 (an
 *   alternation) | rand:<seed> (a seeded xorshift fill) |
 *   sparse:<seed>[:<per mille>] (scattered set bits, as real hardware).
 *
 * Real hardware powers up with arbitrary contents; a program that reads RAM it
 * never wrote shows up under a non-zero fill.
 *
 * Applied at power-on and at a machine rebuild (emulator start, `config apply`
 * after a model or RAM change), never at a reset: a reset (F5, the menu,
 * IPC/KCPC `reset`, M4 HTTP /reset, a cartridge insert) keeps RAM as it was,
 * as on hardware. */

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

// The seeded generator behind rand: and sparse:. The seed is mixed with the
// golden-ratio constant so seed 0 is a usable seed; a state of 0 would stay 0
// forever, so it becomes 1.
struct Xorshift32 {
  explicit Xorshift32(uint32_t seed) : s(seed ^ 0x9E3779B9u) {
    if (s == 0) s = 1;
  }
  uint32_t next() {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
  }
  uint32_t s;
};

// What a real CPC 6128 Plus / GX4000 shows at power-on: about 2% of the bits
// set (three power-ups photographed).
constexpr unsigned kRamFillSparseDefaultPermille = 20;

struct RamFill {
  enum class Kind : uint8_t { Byte, Alternate, Random, Sparse };
  Kind kind = Kind::Byte;
  uint8_t value = 0;  // Kind::Byte
  uint32_t seed = 0;  // Kind::Random, Kind::Sparse
  unsigned permille =
      kRamFillSparseDefaultPermille;  // Kind::Sparse: chance per bit of being
                                      // set, 0-1000
};

// Parses a system.ram_fill value. std::nullopt when it is not one of the forms
// above: a bare hex byte ("FF"), a seedless "rand:", trailing junk, a byte
// over 255. A per mille over 1000 is clamped to 1000 (every bit set).
std::optional<RamFill> ram_fill_parse(const std::string& spec);

// Fills `len` bytes of `ram` from physical address 0.
void ram_fill_apply(const RamFill& fill, uint8_t* ram, size_t len);
