#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

namespace subcycle {

// At 1 MHz two 20 ms windows leave a full window to find a rising edge.
// Store three 5-bit PSG levels in one word. A short pulse survives even
// when the chip is clocked in batches or toggles faster than the display.
struct PsgTrace {
  static constexpr unsigned kTicks = 40000;
  static constexpr unsigned kFrames = 512;
  struct Range {
    uint8_t low = 0;  // quietest non-silent AY step
    uint8_t high = 0;
  };
  using Band = std::array<Range, 3>;
  std::array<uint16_t, kTicks> samples{};
  std::array<Band, kFrames> history{};
  uint64_t ticks = 0;
  uint64_t frames = 0;

  void append(const uint8_t levels[3], unsigned count) {
    const uint16_t packed =
        static_cast<uint16_t>(levels[0] | (levels[1] << 5) | (levels[2] << 10));
    while (count != 0) {
      const auto pos = static_cast<unsigned>(ticks % kTicks);
      const auto n = std::min(count, kTicks - pos);
      std::fill_n(samples.data() + pos, n, packed);
      ticks += n;
      count -= n;
    }
  }

  uint8_t level(uint64_t tick, unsigned ch) const {
    return (samples[tick % kTicks] >> (5 * ch)) & 31;
  }

  // The latest rising edge followed by a whole screenful, independently
  // for each channel. DC or a very slow tone simply free-runs.
  uint64_t start(unsigned ch, unsigned width) const {
    if (ticks <= width) return 0;
    const auto last = ticks - width;
    const auto first = ticks > kTicks ? ticks - kTicks : 0;
    for (auto t = last; t > first; --t) {
      if (level(t, ch) > 1 && level(t - 1, ch) <= 1) return t;
    }
    return last;
  }

  void finish_frame(uint64_t begin) {
    Band& band = history[frames++ % kFrames];
    band = {};
    if (ticks > kTicks) begin = std::max(begin, ticks - kTicks);
    for (auto t = begin; t < ticks; ++t) {
      for (unsigned ch = 0; ch < 3; ++ch) {
        const auto step = static_cast<uint8_t>(level(t, ch) / 2);
        if (!step) continue;
        auto& range = band[ch];
        if (!range.low || step < range.low) range.low = step;
        range.high = std::max(range.high, step);
      }
    }
  }
};
// Four ramps of the programmed envelope in AY steps. CONTINUE clear
// always holds at zero. HOLD freezes at the end of the first ramp,
// inverted if ALTERNATE is set.
inline unsigned envelope_step(unsigned shape, unsigned step) {
  bool up = (shape & 4) != 0;
  if (step >= 16) {
    if (!(shape & 8)) return 0;
    if (shape & 1) return up != ((shape & 2) != 0) ? 15 : 0;
    if ((shape & 2) && ((step / 16) & 1)) up = !up;
  }
  return up ? step % 16 : 15 - (step % 16);
}
}  // namespace subcycle
