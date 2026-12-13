// konCePCja — the pure decisions of a --connect frontend's session
// (beads-3sp.3): which remote frames it shows (decision D-B) and when it
// tries the core's port again (decision D-G). Times are made up: nothing
// here sleeps.

#include "remote_pacing.h"

#include <gtest/gtest.h>

#include <cstdint>

namespace {

using remote::FramePacing;
using remote::ReconnectBackoff;

constexpr std::int64_t kMs = 1'000'000;

// Feeds `seconds` of EVT_FRAMEs, one per `event_gap_ms` of wall time, the
// core's frame number going up by `frames_per_event` each, every shown frame
// taking `cost_ms`. Returns how many it showed.
int feed(FramePacing& p, std::int64_t& now, std::uint64_t& frame, int seconds,
         std::int64_t event_gap_ms, std::uint64_t frames_per_event,
         std::int64_t cost_ms = 1) {
  int shown = 0;
  // Up to and including the event at the end, which a judgement falls on.
  std::int64_t const end = now + (seconds * 1000 * kMs);
  while (now <= end) {
    if (p.on_frame(frame, now)) {
      p.shown(cost_ms * kMs);
      ++shown;
    }
    now += event_gap_ms * kMs;
    frame += frames_per_event;
  }
  return shown;
}

TEST(FramePacing, APacedCoreIsShownEveryFrame) {
  FramePacing p;
  std::int64_t now = 0;
  std::uint64_t frame = 1;
  int const shown = feed(p, now, frame, 5, 20, 1);
  EXPECT_EQ(shown, 251);
  EXPECT_FALSE(p.degraded());
  EXPECT_EQ(p.interval(), 1u);
}

TEST(FramePacing, JitterAroundFiftyHertzDropsNothing) {
  FramePacing p;
  std::int64_t now = 0;
  int shown = 0;
  for (std::uint64_t frame = 1; frame <= 200; ++frame) {
    if (p.on_frame(frame, now)) {
      p.shown(kMs);
      ++shown;
    }
    now += (frame % 2 == 0 ? 17 : 23) * kMs;  // 20 ms on average
  }
  EXPECT_EQ(shown, 200);
  EXPECT_FALSE(p.degraded());
}

TEST(FramePacing, AnUnpacedCoreDropsToEverySecondFrameAtTwentyFiveHertz) {
  FramePacing p;
  std::int64_t now = 0;
  std::uint64_t frame = 1;
  // 500 events a second, each one frame on: 500 core frames a second.
  feed(p, now, frame, 1, 2, 1);
  EXPECT_TRUE(p.degraded());
  EXPECT_TRUE(p.unpaced());
  EXPECT_EQ(p.interval(), 2u);
  // Subscribed at interval 2: 250 events a second, two frames apart.
  int const shown = feed(p, now, frame, 4, 4, 2);
  EXPECT_LE(shown, 4 * 34);  // a 30 ms minimum gap: at most 34 a second
  EXPECT_GE(shown, 4 * 25);
  EXPECT_TRUE(p.degraded());
}

TEST(FramePacing, AFrontendThatTakesLongerThanAFrameFallsBehind) {
  FramePacing p;
  std::int64_t now = 0;
  std::uint64_t frame = 1;
  feed(p, now, frame, 2, 20, 1, /*cost_ms=*/25);
  EXPECT_TRUE(p.degraded());
  EXPECT_TRUE(p.behind());
  EXPECT_FALSE(p.unpaced());
  EXPECT_EQ(p.interval(), 2u);
}

TEST(FramePacing, ShowingFewerThanFourInFiveOfAPacedCoresFramesIsBehind) {
  FramePacing p;
  std::int64_t now = 0;
  std::uint64_t frame = 1;
  // A paced core, but the session wakes only every 40 ms: two EVT_FRAMEs
  // pile up into one wake each time, and half the frames are never shown.
  feed(p, now, frame, 1, 40, 2);
  EXPECT_TRUE(p.behind());
  EXPECT_FALSE(p.unpaced());
  EXPECT_EQ(p.interval(), 2u);
}

TEST(FramePacing, TwoGoodSecondsRestoreEveryFrame) {
  FramePacing p;
  std::int64_t now = 0;
  std::uint64_t frame = 1;
  feed(p, now, frame, 1, 2, 1);  // unpaced
  ASSERT_TRUE(p.degraded());
  // Paced again, at interval 2: 25 events a second, two frames apart.
  feed(p, now, frame, 1, 40, 2);
  EXPECT_TRUE(p.degraded()) << "one good second is not enough";
  feed(p, now, frame, 1, 40, 2);
  EXPECT_FALSE(p.degraded());
  EXPECT_EQ(p.interval(), 1u);
}

TEST(FramePacing, APauseIsNotMistakenForAnything) {
  FramePacing p;
  std::int64_t now = 0;
  std::uint64_t frame = 1;
  feed(p, now, frame, 1, 20, 1);
  now += 60'000 * kMs;  // paused for a minute
  feed(p, now, frame, 2, 20, 1);
  EXPECT_FALSE(p.degraded());
}

TEST(FramePacing, ResetForgetsTheLastConnection) {
  FramePacing p;
  std::int64_t now = 0;
  std::uint64_t frame = 1;
  feed(p, now, frame, 2, 2, 1);
  ASSERT_TRUE(p.degraded());
  p.reset();
  EXPECT_FALSE(p.degraded());
  EXPECT_EQ(p.interval(), 1u);
}

TEST(ReconnectBackoff, QuickAtFirstThenEveryTwoSeconds) {
  ReconnectBackoff b;
  EXPECT_EQ(b.failed(), 250);
  EXPECT_EQ(b.failed(), 500);
  EXPECT_EQ(b.failed(), 1000);
  EXPECT_EQ(b.failed(), 2000);
  for (int i = 0; i < 50; ++i) EXPECT_EQ(b.failed(), 2000);
  EXPECT_EQ(b.failures(), 54);
}

TEST(ReconnectBackoff, AConnectionStartsItAgain) {
  ReconnectBackoff b;
  b.failed();
  b.failed();
  b.connected();
  EXPECT_EQ(b.failures(), 0);
  EXPECT_EQ(b.failed(), 250);
}

}  // namespace
