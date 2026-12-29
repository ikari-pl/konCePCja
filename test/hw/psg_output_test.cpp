/* psg_output_test.cpp — the PSG device and its output stage together, against
 * ayumi (vendor/ayumi, MIT), an independent emulation of the same chip: the
 * volume curve, tones, noise, the envelope, and a sample replayed through a
 * volume register; then the output stage alone. */

#include "subcycle/psg_output.h"

#include <gtest/gtest.h>
// What ayumi.c includes, included here first so it lands outside the
// namespace below.
#include <math.h>
#include <string.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

#include "hw/psg.h"
#include "subcycle/machine.h"

// The reference, in this file only: its names stay out of the program.
namespace ayumi_ref {
#include "../../vendor/ayumi/ayumi.c"
}  // namespace ayumi_ref

namespace {

using subcycle::kAudioGain;
using subcycle::kPsgChannelPeak;
using subcycle::kPsgDac;
using subcycle::kPsgHz;
using subcycle::PsgOutput;

constexpr long kHostHz = subcycle::kAudioHz;  // what the Machine puts out
constexpr int kSettle = 8820;  // 0.2 s: the DC blocks of both settle

// Channel A alone on both emulations. ours() and theirs() each return the next
// output sample, as a fraction of a channel at full volume.
struct Pair {
  std::vector<uint8_t> mem = std::vector<uint8_t>(psg_state_size());
  Device dev = psg_init(mem.data());
  PsgOutput out;
  std::unique_ptr<ayumi_ref::ayumi> ref = std::make_unique<ayumi_ref::ayumi>();
  long phase = 0;

  Pair() {
    ayumi_ref::ayumi_configure(ref.get(), 0, kPsgHz, kHostHz);
    ayumi_ref::ayumi_set_pan(ref.get(), 0, 0, 0);  // A: all of it left
    for (int c = 1; c < 3; ++c)
      ayumi_ref::ayumi_set_mixer(ref.get(), c, 1, 1, 0);
  }
  void setup(int tone, int noise, int mixer, int volume) {
    psg_poke_reg(&dev, 0, static_cast<uint8_t>(tone & 255));
    psg_poke_reg(&dev, 1, static_cast<uint8_t>(tone >> 8));
    psg_poke_reg(&dev, 6, static_cast<uint8_t>(noise));
    psg_poke_reg(&dev, 7, static_cast<uint8_t>(mixer));
    ayumi_ref::ayumi_set_tone(ref.get(), 0, tone);
    ayumi_ref::ayumi_set_noise(ref.get(), noise);
    ayumi_ref::ayumi_set_mixer(ref.get(), 0, mixer & 1, (mixer >> 3) & 1,
                               (volume >> 4) & 1);
    set_volume(volume);
  }
  void set_volume(int v) {
    psg_poke_reg(&dev, 8, static_cast<uint8_t>(v));
    ayumi_ref::ayumi_set_volume(ref.get(), 0, v & 15);
  }
  double ours() {
    for (;;) {
      psg_batch_step(&dev);
      uint8_t lv[3];
      psg_levels(&dev, lv);
      out.set_level(kPsgDac[lv[0]], phase, kPsgHz);
      phase += kHostHz;
      if (phase < kPsgHz) continue;
      phase -= kPsgHz;
      return out.take(kAudioGain) / kPsgChannelPeak;
    }
  }
  double theirs() {
    ayumi_ref::ayumi_process(ref.get());
    ayumi_ref::ayumi_remove_dc(ref.get());
    return ref->left;
  }
};

struct Rms {
  double ours = 0, theirs = 0;
};
Rms measure(Pair& p) {
  Rms r;
  for (int i = 0; i < kSettle + kHostHz; ++i) {
    const double a = p.ours();
    const double b = p.theirs();
    if (i < kSettle) continue;
    r.ours += a * a;
    r.theirs += b * b;
  }
  r.ours = std::sqrt(r.ours / kHostHz);
  r.theirs = std::sqrt(r.theirs / kHostHz);
  return r;
}
double db(const Rms& r) { return 20 * std::log10(r.ours / r.theirs); }

TEST(PsgOutput, ToneIsAsLoudAsTheReferenceAtEveryVolume) {
  for (int v = 1; v < 16; ++v) {
    Pair p;
    p.setup(142, 0, 0x3E, v);
    EXPECT_NEAR(db(measure(p)), 0, 0.3) << "volume " << v;
  }
}

TEST(PsgOutput, TonesOverTheWholeRange) {
  for (int period : {1000, 400, 100, 40}) {
    Pair p;
    p.setup(period, 0, 0x3E, 15);
    EXPECT_NEAR(db(measure(p)), 0, 0.3) << "period " << period;
  }
  // ayumi's interpolator dulls the top octave by up to 1 dB, so there the
  // arithmetic is the reference: at 8.9 kHz only a square wave's fundamental
  // fits under the host rate's half, 2 / pi high.
  Pair p;
  p.setup(7, 0, 0x3E, 15);
  EXPECT_NEAR(measure(p).ours, std::sqrt(2.0) / std::acos(-1.0), 0.005);
}

// What lies above the host's range must vanish, not fold back: 62.5 kHz
// (would land on 18.4 kHz) and 31.25 kHz (would land on 12.85 kHz).
TEST(PsgOutput, AToneAboveTheHostRateIsSilent) {
  for (int period : {1, 2}) {
    Pair p;
    p.setup(period, 0, 0x3E, 15);
    EXPECT_LT(measure(p).ours, 0.0005) << "period " << period;
  }
}

TEST(PsgOutput, NoiseIsAsLoudAsTheReference) {
  for (int period : {1, 4, 12, 31})
    for (int v : {6, 10, 15}) {
      Pair p;
      p.setup(142, period, 0x37, v);
      // 1 dB, not 0.3: noise is random, its loudness over a second varies.
      EXPECT_NEAR(db(measure(p)), 0, 1.0)
          << "noise " << period << " volume " << v;
    }
}

TEST(PsgOutput, EnvelopeIsAsLoudAsTheReference) {
  for (int shape : {8, 10, 12, 14}) {
    Pair p;
    p.setup(142, 0, 0x3F, 16);
    psg_poke_reg(&p.dev, 11, 5);
    psg_fast_lines(&p.dev, 1, 1, 13);
    psg_fast_lines(&p.dev, 1, 0, static_cast<uint8_t>(shape));
    ayumi_ref::ayumi_set_envelope(p.ref.get(), 5);
    ayumi_ref::ayumi_set_envelope_shape(p.ref.get(), shape);
    EXPECT_NEAR(db(measure(p)), 0, 0.3) << "shape " << shape;
  }
}

// A 4-bit sample: the volume register changes, tone and noise are off. Both
// waveforms are the same but for a fixed delay.
TEST(PsgOutput, ASampleHasTheReferencesWaveform) {
  Pair p;
  p.setup(142, 0, 0x3F, 0);
  std::vector<double> a, b;
  for (int i = 0; i < kSettle + 8192; ++i) {
    if (i % 6 == 0)  // 7.35 kHz
      p.set_volume(static_cast<int>(std::lround(
          7.5 + (4.5 * std::sin(i * 0.05)) + (3.0 * std::sin(i * 0.171)))));
    a.push_back(p.ours());
    b.push_back(p.theirs());
  }
  double best = 0;
  for (int delay = -60; delay <= 60; ++delay) {
    double ab = 0, aa = 0, bb = 0;
    for (int i = kSettle; i < kSettle + 8000; ++i) {
      const double x = a[i], y = b[i - delay];
      ab += x * y;
      aa += x * x;
      bb += y * y;
    }
    best = std::max(best, ab / std::sqrt(aa * bb));
  }
  EXPECT_GT(best, 0.995);
}

// Small differences survive: one part in 1000 of a channel still moves the
// output by its exact share (the old stage rounded to 1/31 of a channel).
TEST(PsgOutput, NothingIsRoundedBeforeTheSample) {
  PsgOutput out;
  for (int i = 0; i < 64; ++i) out.take(1.0);
  out.set_level(100, 0, kPsgHz);
  int peak = 0;
  for (int i = 0; i < 64; ++i) peak = std::max<int>(peak, out.take(1.0));
  EXPECT_NEAR(peak, 100, 12);  // the step, its overshoot, the DC block
}

// The settings left alone are the boards' resistors: A and C through 10K, B
// through 22K to each side.
TEST(PsgMix, TheDefaultIsALeftCRightAndBOnBothThroughTwiceTheResistor) {
  EXPECT_NEAR(subcycle::PsgMix{}.centre, 100 * 10.0 / 22.0, 0.5);
  for (long const a : subcycle::kPsgDac)
    for (long const b : subcycle::kPsgDac)
      for (long const c : subcycle::kPsgDac)
        for (long const dac : {-65536L, -512L, 0L, 65024L}) {
          subcycle::PsgSides const s = subcycle::psg_mix(a, b, c, dac, {});
          ASSERT_EQ(s.left, a + (b * 45 / 100) + dac);
          ASSERT_EQ(s.right, c + (b * 45 / 100) + dac);
        }
}

TEST(PsgMix, WidthMovesAAndCTogetherAndCentreIsTheLevelOfB) {
  constexpr long kFull = subcycle::kPsgFullScale;
  subcycle::PsgSides s = subcycle::psg_mix(kFull, 0, 0, 0, {0, 100});
  EXPECT_EQ(s.left, kFull / 2);
  EXPECT_EQ(s.right, kFull / 2);
  s = subcycle::psg_mix(kFull, 0, 0, 0, {50, 100});
  EXPECT_EQ(s.left, kFull * 3 / 4);
  EXPECT_EQ(s.right, kFull / 4);
  s = subcycle::psg_mix(0, kFull, 0, 1000, {100, 50});
  EXPECT_EQ(s.left, (kFull / 2) + 1000) << "the DACs are not channel B";
  EXPECT_EQ(s.right, (kFull / 2) + 1000);
  for (int width = 0; width <= 100; ++width)  // room for the loudest mix
    for (int centre = 40; centre <= 100; ++centre) {
      s = subcycle::psg_mix(kFull, kFull, kFull, kFull, {width, centre});
      EXPECT_LE(std::max(s.left, s.right), 3 * kFull);
    }
}

}  // namespace
