// FramePacer: the 50 Hz deadline both emulation loops pace to (beads-gnx3),
// and whose lateness verdict drives auto frameskip (beads-af0k, beads-o478).
// A synthetic clock makes every case exact: 1000 ticks a second, 20 a frame.

#include "frame_pacer.h"

#include <gtest/gtest.h>

namespace {

constexpr uint64_t kFreq = 1000;
constexpr uint64_t kPeriod = kFreq / 50;
constexpr uint64_t kMasters = FramePacer::kMasterHz / 50;  // a frame of 20 ms

TEST(FramePacer, FirstFrameIsReleasedAtOnceAndIsNotLate) {
  FramePacer p;
  EXPECT_EQ(5000u, p.arrive(5000, kFreq, kMasters));
  EXPECT_FALSE(p.late());
}

TEST(FramePacer, OnTimeFramesAreHeldToTheFiftyHertzGrid) {
  FramePacer p;
  p.arrive(5000, kFreq, kMasters);
  // A frame that took 3 ticks waits for the next grid line, 20 after start.
  EXPECT_EQ(5000 + kPeriod, p.arrive(5003, kFreq, kMasters));
  EXPECT_FALSE(p.late());
  // The grid is fixed: an oversleep to 5021 does not shift the next line.
  EXPECT_EQ(5000 + 2 * kPeriod, p.arrive(5021 + 3, kFreq, kMasters));
  EXPECT_FALSE(p.late());
}

TEST(FramePacer, LessThanAPeriodBehindIsJitterNotLateness) {
  FramePacer p;
  p.arrive(5000, kFreq, kMasters);  // next line: 5020
  // An oversleep left this frame 15 ticks past its line: released at once and
  // made up by the next frame, but not late.
  EXPECT_EQ(5020u, p.arrive(5035, kFreq, kMasters));
  EXPECT_FALSE(p.late());
  EXPECT_EQ(5040u, p.arrive(5036, kFreq, kMasters));
  EXPECT_FALSE(p.late());
}

TEST(FramePacer, MoreThanAPeriodBehindIsLateUntilCaughtUp) {
  FramePacer p;
  p.arrive(5000, kFreq, kMasters);                           // next line: 5020
  uint64_t const release = p.arrive(5070, kFreq, kMasters);  // 50 ticks behind
  EXPECT_TRUE(p.late());
  EXPECT_EQ(5020u, release) << "a late frame is released at once";
  // Drift correction: the following frames keep the old grid (5040, 5060,
  // 5080) and stay late while more than a period behind it.
  p.arrive(5071, kFreq, kMasters);  // 31 behind 5040
  EXPECT_TRUE(p.late());
  p.arrive(5072, kFreq, kMasters);  // 12 behind 5060: within a period
  EXPECT_FALSE(p.late());
  EXPECT_EQ(5080u, p.arrive(5073, kFreq, kMasters))
      << "caught up: back on the grid";
  EXPECT_FALSE(p.late());
}

TEST(FramePacer, ALongStallResyncsAndIsNotLate) {
  FramePacer p;
  p.arrive(5000, kFreq, kMasters);  // next line: 5020
  // More than a quarter second past the line: a pause or a debugger stop.
  uint64_t const now = 5020 + kFreq / 4 + 1;
  EXPECT_EQ(now, p.arrive(now, kFreq, kMasters));
  EXPECT_FALSE(p.late()) << "the first frame after a pause must render";
  EXPECT_EQ(now + kPeriod, p.arrive(now + 1, kFreq, kMasters));
}

// beads-drzi: a stop of 150 ms (under the quarter second) was repaid as seven
// frames released at once.
TEST(FramePacer, AStopIsNotCaughtUp) {
  FramePacer p;
  p.arrive(5000, kFreq, kMasters);  // next line: 5020
  p.stopped();
  // The first frame after the stop arrives 150 ticks past its line.
  EXPECT_EQ(5170u, p.arrive(5170, kFreq, kMasters));
  EXPECT_FALSE(p.late());
  EXPECT_EQ(5170 + kPeriod, p.arrive(5171, kFreq, kMasters))
      << "paced from the restart";
  EXPECT_FALSE(p.late());
  // The stop is over: a later overshoot is jitter again, and is made up.
  EXPECT_EQ(5170 + 2 * kPeriod,
            p.arrive(5170 + 2 * kPeriod + 5, kFreq, kMasters));
  EXPECT_EQ(5170 + 3 * kPeriod,
            p.arrive(5170 + 2 * kPeriod + 6, kFreq, kMasters));
}

// A stop that is over before the frame's deadline must not release that frame
// early.
TEST(FramePacer, AStopThatEndsBeforeTheDeadlineKeepsTheGrid) {
  FramePacer p;
  p.arrive(5000, kFreq, kMasters);  // next line: 5020
  p.stopped();
  EXPECT_EQ(5020u, p.arrive(5008, kFreq, kMasters));
  EXPECT_EQ(5040u, p.arrive(5023, kFreq, kMasters));
}

// A program that sets 256 lines runs 61 frames a second on the machine, and a
// call without a VSYNC runs two frames' worth.
TEST(FramePacer, AFrameIsChargedTheTimeItRan) {
  FramePacer p;
  p.arrive(5000, kFreq, kMasters);
  EXPECT_EQ(5010u, p.arrive(5001, kFreq, kMasters / 2));
  EXPECT_EQ(5050u, p.arrive(5011, kFreq, kMasters * 2));
  EXPECT_EQ(5070u, p.arrive(5051, kFreq, kMasters));
}

// 312 lines are 19.968 ms: a tick is dropped every 31 frames or so, and none
// is lost for good.
TEST(FramePacer, FractionsOfATickAddUp) {
  FramePacer p;
  p.arrive(5000, kFreq, kMasters);
  uint64_t release = 0;
  for (int f = 0; f < 1000; ++f)
    release = p.arrive(5001, kFreq, uint64_t{312} * 64 * 16);
  EXPECT_EQ(5000u + 19968u, release);
}

// [system] speed (beads-kxrj): 8 is twice real time, 2 half.
TEST(FramePacer, TheSpeedScalesTheGrid) {
  FramePacer fast;
  FramePacer slow;
  FramePacer real;
  FramePacer plain;
  for (uint64_t f = 0; f < 10; ++f) {
    uint64_t const now = 5000 + f;  // the host is always early
    EXPECT_EQ(5000 + f * kPeriod / 2, fast.arrive(now, kFreq, kMasters, 8));
    EXPECT_EQ(5000 + f * kPeriod * 2, slow.arrive(now, kFreq, kMasters, 2));
    EXPECT_EQ(plain.arrive(now, kFreq, kMasters),
              real.arrive(now, kFreq, kMasters, 4));
  }
}

// At 75 % a 20 ms frame is due after 26 2/3 ticks: the thirds are carried.
TEST(FramePacer, TheSpeedKeepsTheFractions) {
  FramePacer p;
  p.arrive(5000, kFreq, kMasters, 3);
  EXPECT_EQ(5026u, p.arrive(5001, kFreq, kMasters, 3));
  EXPECT_EQ(5053u, p.arrive(5027, kFreq, kMasters, 3));
  EXPECT_EQ(5080u, p.arrive(5054, kFreq, kMasters, 3));
  uint64_t release = 0;
  for (int f = 0; f < 3000; ++f)
    release = p.arrive(5081, kFreq, kMasters, 3);
  EXPECT_EQ(5080u + 80000u, release);
}

TEST(FramePacer, ASpeedChangeCountsFromTheLastFrame) {
  FramePacer p;
  p.arrive(5000, kFreq, kMasters);
  EXPECT_EQ(5020u, p.arrive(5001, kFreq, kMasters));
  EXPECT_EQ(5030u, p.arrive(5021, kFreq, kMasters, 8)) << "up";
  EXPECT_EQ(5040u, p.arrive(5031, kFreq, kMasters, 8));
  EXPECT_EQ(5080u, p.arrive(5041, kFreq, kMasters, 2)) << "down";
  EXPECT_EQ(5100u, p.arrive(5081, kFreq, kMasters)) << "and back";
}

// A host too slow for 800 % is up to a quarter second behind; back at 100 %
// that debt would be ten frames released at once.
TEST(FramePacer, ASpeedChangeDropsWhatTheOldSpeedOwed) {
  FramePacer p;
  p.arrive(5000, kFreq, kMasters, 32);
  p.arrive(5200, kFreq, kMasters, 32);  // due at 5002
  ASSERT_TRUE(p.late());
  EXPECT_EQ(5210u, p.arrive(5210, kFreq, kMasters));
  EXPECT_FALSE(p.late());
  EXPECT_EQ(5230u, p.arrive(5211, kFreq, kMasters));
}

TEST(FramePacer, AnUnpacedFrameRestartsPacing) {
  FramePacer p;
  p.arrive(5000, kFreq, kMasters);
  p.arrive(5070, kFreq, kMasters);  // 50 behind 5020
  ASSERT_TRUE(p.late());
  p.unpaced();
  EXPECT_FALSE(p.late());
  EXPECT_EQ(9000u, p.arrive(9000, kFreq, kMasters));
  EXPECT_FALSE(p.late());
}

}  // namespace

// PacingThreadRule: when the frame runner asks the OS to wake it on time
// (host_pacing_thread, beads-fijd).

TEST(PacingThreadRule, PacedFramesThatFitArePacedFromTheFirst) {
  PacingThreadRule r;
  EXPECT_TRUE(r.frame(true, 500));    // Fast
  EXPECT_TRUE(r.frame(true, 14000));  // Faithful
  EXPECT_TRUE(r.frame(true, 19999));
}

TEST(PacingThreadRule, AnUnpacedFrameIsNeverPaced) {
  PacingThreadRule r;
  EXPECT_FALSE(r.frame(false, 500));
  EXPECT_TRUE(r.frame(true, 500));  // pacing back on: nothing was owed
}

TEST(PacingThreadRule, AFrameThatFillsThePeriodStopsPacingForAWhile) {
  PacingThreadRule r;
  ASSERT_TRUE(r.frame(true, 500));
  // The runner cannot keep up: it would never block.
  EXPECT_FALSE(r.frame(true, PacingThreadRule::kPeriodUs));
  // It stays off until kRetryFrames frames in a row fit again.
  for (unsigned i = 1; i < PacingThreadRule::kRetryFrames; ++i) {
    EXPECT_FALSE(r.frame(true, 500)) << i;
  }
  EXPECT_TRUE(r.frame(true, 500));
}

TEST(PacingThreadRule, ALongFrameRestartsTheWait) {
  PacingThreadRule r;
  r.frame(true, 30000);
  for (unsigned i = 0; i + 1 < PacingThreadRule::kRetryFrames; ++i) {
    r.frame(true, 500);
  }
  EXPECT_FALSE(r.frame(true, 25000));  // one frame short of the retry
  for (unsigned i = 1; i < PacingThreadRule::kRetryFrames; ++i) {
    EXPECT_FALSE(r.frame(true, 500)) << i;
  }
  EXPECT_TRUE(r.frame(true, 500));
}

// The budget is the period of the speed the machine is held to.
TEST(PacingThreadRule, TheBudgetFollowsTheSpeed) {
  EXPECT_EQ(PacingThreadRule::kPeriodUs, PacingThreadRule::period_us(4));
  EXPECT_EQ(10000u, PacingThreadRule::period_us(8));
  EXPECT_EQ(40000u, PacingThreadRule::period_us(2));
  PacingThreadRule slow;
  EXPECT_TRUE(slow.frame(true, 25000, PacingThreadRule::period_us(2)));
  PacingThreadRule fast;
  EXPECT_FALSE(fast.frame(true, 14000, PacingThreadRule::period_us(8)));
}
