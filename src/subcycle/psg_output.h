/* psg_output.h — from the PSG's channel levels to host-rate samples: the
 * chip's volume curve, the resampling from 1 MHz, the DC block.
 *
 * The curve is the AY-3-8910's as measured (the same table as ayumi's, MIT,
 * vendor/ayumi): about 3 dB a volume step, not a straight line. A 4-bit sample
 * replayed through a volume register sounds right only through this curve.
 *
 * The input is a staircase that can only change on a 1 µs step. Every change
 * is added to the output as a band-limited step placed at its exact time:
 * flat to 16 kHz (-0.7 dB at 16.8 kHz), and anything at or above the host
 * rate's half is at least 63 dB down before it can fold back as hiss. Nothing
 * is rounded before the final conversion to 16 bits. */
#ifndef KONCPC_SUBCYCLE_PSG_OUTPUT_H
#define KONCPC_SUBCYCLE_PSG_OUTPUT_H

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace subcycle {

// One channel at full volume = kPsgFullScale; a side of the stereo pair is the
// sum of two channels.
constexpr long kPsgFullScale = 65536;

// A channel at full volume in the 16-bit output: room for a side's two
// channels and a DAC (3 × 8680 = 26040) below 32767.
constexpr double kPsgChannelPeak = 8680.0;

// The PSG device's 0..31 level (volume v = 2v + 1, the envelope's own 32
// steps) -> the DAC's output. The AY has 16 distinct levels: pairs are equal.
inline constexpr std::array<long, 32> kPsgDac = {
    0,     0,     655,   655,   947,   947,   1380,  1380,  2012,  2012,  2985,
    2985,  4227,  4227,  7036,  7036,  8296,  8296,  13434, 13434, 19150, 19150,
    24434, 24434, 32278, 32278, 41637, 41637, 52795, 52795, 65536, 65536,
};

// How the three channels are spread over the two sides, both in percent. The
// default is what the boards do: A and C reach their side through 10K each, B
// reaches both sides through 22K each, so B is 10/22 of them (6128: R130 to
// R133, 6128 Plus: R164 to R167, GX4000: R64 to R67, in Amstrad's service
// manuals).
struct PsgMix {
  int width = 100;  // 100: A left only, C right only; 0: the same on both
  int centre = 45;  // how loud B is on each side
  bool operator==(const PsgMix& o) const {
    return width == o.width && centre == o.centre;
  }
};

struct PsgSides {
  long left, right;
};

// `dac` is on both sides whatever the mix. A side is never louder than its two
// channels and the DAC at full volume: A and C trade places, they do not add.
constexpr PsgSides psg_mix(long a, long b, long c, long dac, PsgMix mix) {
  const long both = (b * mix.centre / 100) + dac;
  const long own = 100 + mix.width;
  const long other = 100 - mix.width;
  return {(((a * own) + (c * other)) / 200) + both,
          (((c * own) + (a * other)) / 200) + both};
}

// One side of the stereo pair.
class PsgOutput {
 public:
  // The kernel is built here, once per process, not at the first sound on the
  // emulation thread (about 2 ms).
  PsgOutput() { kernel(); }

  // The input becomes `level` at `phase` / `phase_max` of the way through the
  // output sample being built. Call before the time at that level elapses.
  void set_level(long level, long phase, long phase_max) {
    if (level == level_) return;
    assert(phase >= 0 && phase < phase_max);  // else past the kernel's rows
    const double delta = static_cast<double>(level - level_);
    level_ = level;
    const double at =
        static_cast<double>(phase) * kPhases / static_cast<double>(phase_max);
    const auto row = static_cast<size_t>(at);
    const double part = at - static_cast<double>(row);
    const auto& a = kernel()[row];
    const auto& b = kernel()[row + 1];
    for (size_t i = 0; i < kTaps; ++i)
      pending_[(head_ + i) % kTaps] += delta * (a[i] + (part * (b[i] - a[i])));
  }

  // The output sample being built is complete: take it, 16 bits.
  int16_t take(double gain) {
    sum_ += pending_[head_];
    pending_[head_] = 0;
    head_ = (head_ + 1) % kTaps;
    const double raw = sum_ * gain;
    dc_y_ = raw - dc_x_ + (kDcPole * dc_y_);  // the AY's level is unipolar
    dc_x_ = raw;
    return static_cast<int16_t>(
        std::clamp(std::lround(dc_y_), -32768L, 32767L));
  }

 private:
  static constexpr size_t kTaps = 32;
  static constexpr size_t kPhases = 128;   // rows, a straight line between two
  static constexpr int kParts = 32;        // to integrate the kernel
  static constexpr double kCutoff = 0.42;  // x host rate: -6 dB, 18.5 kHz
  static constexpr double kDcPole = 0.9975;
  using Kernel = std::array<std::array<double, kTaps>, kPhases + 1>;

  // Blackman-windowed sinc, one row per place of the change between two output
  // samples; every row sums to exactly 1, so a level settles where it should.
  static const Kernel& kernel() {
    static const Kernel k = [] {
      Kernel out{};
      const double pi = std::acos(-1.0);
      for (size_t p = 0; p <= kPhases; ++p) {
        const double at = static_cast<double>(p) / kPhases;
        double total = 0;
        for (size_t i = 0; i < kTaps; ++i) {
          // The running sum in take() must pass through the band-limited
          // step: a tap is the impulse's integral over one output sample.
          const double from = static_cast<double>(i) - at - (kTaps / 2.0);
          for (int n = 0; n < kParts; ++n) {
            const double t = from + ((n + 0.5) / kParts);
            const double x = 2 * pi * kCutoff * t;
            const double w = std::clamp(t / kTaps, -0.5, 0.5);
            out[p][i] += (std::abs(x) < 1e-9 ? 1.0 : std::sin(x) / x) *
                         (0.42 + (0.5 * std::cos(2 * pi * w)) +
                          (0.08 * std::cos(4 * pi * w)));
          }
          total += out[p][i];
        }
        for (double& v : out[p]) v /= total;
      }
      return out;
    }();
    return k;
  }

  std::array<double, kTaps> pending_{};  // the steps still to come
  size_t head_ = 0;
  long level_ = 0;
  double sum_ = 0;
  double dc_x_ = 0, dc_y_ = 0;
};

}  // namespace subcycle

#endif  // KONCPC_SUBCYCLE_PSG_OUTPUT_H
