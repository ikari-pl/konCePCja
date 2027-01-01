// The sound of a machine held to a [system] speed: its pitch, how much of it
// is queued, and the samples of the tape line-out (beads-kxrj). Made-up times:
// 1000000 ticks a second.

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "audio_pace_testable.h"

namespace {

constexpr uint64_t kFreq = 1000000;
constexpr unsigned kRate = 44100;
constexpr unsigned kFrame = kRate / 50;  // the samples of a 20 ms frame

// A host that turns out one frame every `period` ticks.
struct Host {
  AudioPace pace;
  uint64_t now = 5 * kFreq;

  float run(double seconds, uint64_t period, unsigned speed, bool late,
            unsigned samples = kFrame) {
    float ratio = 0.0f;
    uint64_t const end = now + static_cast<uint64_t>(seconds * kFreq);
    for (; now < end; now += period)
      ratio = pace.ratio(now, kFreq, samples, kRate, speed, late);
    return ratio;
  }
};

TEST(AudioPace, TheFirstSoundPlaysAtTheSpeedAskedFor) {
  for (unsigned const speed : {1U, 2U, 3U, 4U, 8U, 32U}) {
    AudioPace pace;
    EXPECT_FLOAT_EQ(static_cast<float>(speed) / 4.0f,
                    pace.ratio(7, kFreq, kFrame, kRate, speed, true))
        << speed;
  }
}

TEST(AudioPace, AHostThatKeepsUpPlaysAtTheSpeed) {
  Host h;
  EXPECT_FLOAT_EQ(1.0f, h.run(2, 20000, 4, false));
  EXPECT_FLOAT_EQ(2.0f, h.run(2, 10000, 8, false));
  EXPECT_FLOAT_EQ(8.0f, h.run(2, 2500, 32, false));
  EXPECT_FLOAT_EQ(0.5f, h.run(2, 40000, 2, false));
}

// Faithful computes about 14 ms a frame: 71 frames a second, never 100.
TEST(AudioPace, AHostTooSlowForTheSpeedPlaysAtItsOwnPace) {
  Host h;
  h.run(0.4, 14000, 8, true);
  EXPECT_NEAR(20.0 / 14.0, h.run(1, 14000, 8, true), 0.01);
  // Back to a tier that keeps up: the speed asked for again.
  EXPECT_FLOAT_EQ(2.0f, h.run(1.5, 10000, 8, false));
}

TEST(AudioPace, NeverBelowTheOrdinaryPitchAboveRealTime) {
  Host h;
  EXPECT_FLOAT_EQ(1.0f, h.run(2, 30000, 8, true));
}

// At real time and below the pitch is the speed's, however slow the host.
TEST(AudioPace, UpToRealTimeTheHostDoesNotMatter) {
  Host h;
  EXPECT_FLOAT_EQ(1.0f, h.run(2, 30000, 4, true));
  EXPECT_FLOAT_EQ(0.5f, h.run(2, 60000, 2, true));
}

TEST(AudioPace, JitterDoesNotWobbleThePitch) {
  Host h;
  float const held = h.run(1.5, 14000, 8, true);
  ASSERT_LT(held, 1.5f);
  for (uint64_t const period : {14150, 13850, 14200, 13900})
    EXPECT_FLOAT_EQ(held, h.run(1, period, 8, true)) << period;
}

// A stop makes no sound for a while; it does not make the host slow.
TEST(AudioPace, AStopIsNotASlowHost) {
  Host h;
  h.run(0.3, 10000, 8, false);
  h.now += 150000;  // under the pacer's quarter second: no frame was late
  EXPECT_FLOAT_EQ(2.0f, h.run(1, 10000, 8, false));
  h.run(0.3, 10000, 8, true);
  h.now += 3 * kFreq;
  EXPECT_FLOAT_EQ(2.0f, h.run(1, 10000, 8, true));
}

// Frames of 40 ms at full speed: half the frame rate, the same pace.
TEST(AudioPace, TheLengthOfAFrameDoesNotMatter) {
  Host h;
  EXPECT_FLOAT_EQ(2.0f, h.run(2, 20000, 8, true, 2 * kFrame));
}

TEST(AudioQueue, BoundsFollowThePace) {
  auto const expect = [](float ratio, int floor, int cap) {
    AudioQueueBounds const b = audio_queue_bounds(ratio);
    EXPECT_EQ(floor, b.floor) << ratio;
    EXPECT_EQ(cap, b.cap) << ratio;
  };
  expect(1.0f, 4, 8);
  expect(0.5f, 4, 8);
  expect(2.0f, 8, 16);
  expect(8.0f, 32, 64);
  expect(1.43f, 6, 12);
}

TEST(AudioQueue, OnlyAFullQueueStartsAfreshOnASlowdown) {
  constexpr int kBuffer = 4096;
  AudioQueueBounds const real = audio_queue_bounds(1.0f);
  AudioQueueBounds const fast = audio_queue_bounds(8.0f);
  EXPECT_TRUE(audio_queue_starts_afresh(fast, real, 32 * kBuffer, kBuffer));
  EXPECT_TRUE(audio_queue_starts_afresh(fast, real, 8 * kBuffer, kBuffer));
  EXPECT_FALSE(audio_queue_starts_afresh(fast, real, 5 * kBuffer, kBuffer));
  EXPECT_FALSE(audio_queue_starts_afresh(real, real, 32 * kBuffer, kBuffer));
  EXPECT_FALSE(audio_queue_starts_afresh(real, fast, 64 * kBuffer, kBuffer));
}

TEST(TapeSampleCopies, TheTotalFollowsTheSpeed) {
  auto const total = [](double speed) {
    double owed = 0.0;
    int sum = 0;
    for (int i = 0; i < 1200; ++i) sum += tape_sample_copies(owed, speed);
    return sum;
  };
  EXPECT_EQ(1200, total(1.0));
  EXPECT_EQ(2400, total(0.5));
  EXPECT_EQ(4800, total(0.25));
  EXPECT_EQ(1600, total(0.75));
  EXPECT_EQ(600, total(2.0));
}

TEST(TapeSampleCopies, RealTimePlaysEachSampleOnce) {
  double owed = 0.0;
  for (int i = 0; i < 100; ++i)
    ASSERT_EQ(1, tape_sample_copies(owed, 1.0)) << i;
}

}  // namespace

TEST(TapeLineOutput, TheMotorCarrierStaysAt19kHz) {
  for (const int speed : {1, 2, 4, 8}) {
    TapeLineOutput output;
    int samples = 0;
    int rising = 0;
    int16_t previous = 0;
    for (int i = 0; i < 44100 * speed / 4; ++i) {
      output.render(2, speed / 4.0, 1.0f, [&](int16_t, int16_t motor) {
        // Count the second half after the soft start has taken effect.
        if (samples >= 22050 && previous <= 0 && motor > 0) ++rising;
        previous = motor;
        ++samples;
      });
    }
    EXPECT_EQ(44100, samples);
    EXPECT_NEAR(9500, rising, 1) << speed;
    output.render(0, 1.0, 1.0f,
                  [](int16_t, int16_t motor) { EXPECT_EQ(0, motor); });
  }
}
