/* psg_test.cpp — the AY-3-8912 PSG Device: register file + masks, the AY-bus
 * latch/write/read protocol, keyboard read-back on register 14, tone toggle
 * rate, the 10 envelope shapes and the envelope rate, and the Fast tier's
 * bulk skip against one step at a time. See docs/hardware/psg-device.md. */

#include "hw/psg.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <vector>

#include "hw/board.h"

namespace {

struct PsgRig {
  std::vector<uint8_t> mem = std::vector<uint8_t>(psg_state_size());
  Board board;
  Device dev;
};

void make_psg(PsgRig& rig) {
  rig.dev = psg_init(rig.mem.data());
  board_init(&rig.board);
  board_add(&rig.board, rig.dev);
  board_reset(&rig.board);
}

// Drive the AY bus for one master cycle (no psg clock → no sound step).
void ay_cycle(PsgRig& rig, bool bdir, bool bc1, uint8_t da, uint8_t row = 0) {
  rig.board.bus = bus_resting();
  rig.board.bus.ay.bdir = bdir;
  rig.board.bus.ay.bc1 = bc1;
  rig.board.bus.ay.da = da;
  rig.board.bus.ay.kbd_row = row;
  board_tick(&rig.board);
}
// Read a register through the bus: BC1 asserted → PSG drives ay.da.
uint8_t ay_read(PsgRig& rig, uint8_t reg, uint8_t row = 0) {
  ay_cycle(rig, true, true, reg);  // latch address
  rig.board.bus = bus_resting();
  rig.board.bus.ay.bc1 = true;  // read
  rig.board.bus.ay.kbd_row = row;
  board_tick(&rig.board);
  return rig.board.bus.ay.da;
}
void ay_write(PsgRig& rig, uint8_t reg, uint8_t val) {
  ay_cycle(rig, true, true, reg);   // latch address
  ay_cycle(rig, true, false, val);  // write value
}
// Advance the PSG sound engine by n 1 MHz steps.
void psg_clocks(PsgRig& rig, int n) {
  for (int i = 0; i < n; ++i) {
    rig.board.bus = bus_resting();
    rig.board.bus.clk.psg = true;
    board_tick(&rig.board);
  }
}

}  // namespace

TEST(Psg, RegisterFileWriteReadWithMasks) {
  PsgRig rig;
  make_psg(rig);
  ay_write(rig, 0, 0xFF);
  ay_write(rig, 1, 0xFF);  // coarse tone A: masked to 0x0F
  ay_write(rig, 6, 0xFF);  // noise: masked to 0x1F
  ay_write(rig, 8, 0xFF);  // amplitude A: masked to 0x1F
  EXPECT_EQ(ay_read(rig, 0), 0xFF);
  EXPECT_EQ(ay_read(rig, 1), 0x0F) << "coarse tone period is 4-bit";
  EXPECT_EQ(ay_read(rig, 6), 0x1F) << "noise period is 5-bit";
  EXPECT_EQ(ay_read(rig, 8), 0x1F) << "amplitude is 5-bit";
}

TEST(Psg, LatchWriteReadRoundTrip) {
  PsgRig rig;
  make_psg(rig);
  ay_write(rig, 2, 0xAB);
  ay_write(rig, 4, 0xCD);
  EXPECT_EQ(ay_read(rig, 2), 0xAB);
  EXPECT_EQ(ay_read(rig, 4), 0xCD);
  PsgRegs r{};
  psg_peek(&rig.dev, &r);
  EXPECT_EQ(r.sel, 4) << "selected register persists after a read";
}

// The register number is 8 bits, and its high four are the chip select: with
// &18 latched nothing is written to register 8, and nothing answers a read.
TEST(Psg, ARegisterNumberAboveFifteenSelectsNoRegister) {
  PsgRig rig;
  make_psg(rig);
  ay_write(rig, 8, 0x0A);
  ay_write(rig, 0x18, 0x05);
  EXPECT_EQ(ay_read(rig, 0x18), 0xFF);
  EXPECT_EQ(ay_read(rig, 8), 0x0A);
  psg_fast_lines(&rig.dev, 1, 1, 0x18);
  psg_fast_lines(&rig.dev, 1, 0, 0x05);
  EXPECT_EQ(psg_fast_read(&rig.dev, 0, 0xFF), 0xFF);
  EXPECT_EQ(psg_take_scanned_rows(&rig.dev), 0);
  // A saved state keeps it.
  std::vector<uint8_t> blob(rig.dev.state_size(rig.dev.self));
  rig.dev.save(rig.dev.self, blob.data());
  ay_cycle(rig, true, true, 8);
  rig.dev.load(rig.dev.self, blob.data());
  EXPECT_EQ(psg_fast_read(&rig.dev, 0, 0xFF), 0xFF);
}

TEST(Psg, KeyboardReadOnRegister14) {
  PsgRig rig;
  make_psg(rig);
  // reg 7 mixer: Port A input (bit 6 = 0) — default 0xFF has bit6 set, so clear
  // it.
  ay_write(rig, 7, 0x3F);              // bits 6,7 clear → both ports input
  psg_set_key_row(&rig.dev, 5, 0xFB);  // row 5: one key pressed (bit 2 = 0)
  psg_set_key_row(&rig.dev, 9, 0x7F);  // row 9: bit 7 pressed
  EXPECT_EQ(ay_read(rig, 14, /*row=*/5), 0xFB)
      << "reg14 read returns row 5 columns";
  EXPECT_EQ(ay_read(rig, 14, /*row=*/9), 0x7F)
      << "row select picks the matrix row";
}

TEST(Psg, ToneTogglesAtExpectedRate) {
  PsgRig rig;
  make_psg(rig);
  ay_write(rig, 0, 0x01);  // tone A period = 1 → toggle every 8 psg clocks (÷8)
  ay_write(rig, 1, 0x00);
  PsgRegs r{};
  psg_peek(&rig.dev, &r);
  const uint8_t before = r.tone_out & 1;
  psg_clocks(rig, 7);  // not yet — one shy of a ÷8 period
  psg_peek(&rig.dev, &r);
  EXPECT_EQ(r.tone_out & 1, before) << "no toggle before 8 clocks";
  psg_clocks(rig, 1);  // completes the ÷8 period → f = 62500/period
  psg_peek(&rig.dev, &r);
  EXPECT_NE(r.tone_out & 1, before)
      << "channel A square wave toggled after 8 clocks";
}

TEST(Psg, NoiseLfsrAdvances) {
  // Independent ground truth: the AY 17-bit noise LFSR with the MAME/hardware
  // taps 0 and 3 (feedback = bit0 ^ bit3) seeded to 1 emits a FIXED output
  // sequence. At period 1 the LFSR steps once per 16 PSG clocks. With seed 1
  // the lone set bit needs 16 shifts to reach the output, so the first 16 taps
  // read 0, then a 1 at step 16 and again at step 30 (16 + the tap distance).
  // A wrong seed, tap position, or shift direction would move those 1s.
  static const uint8_t kNoiseRef[32] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                        0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0,
                                        0, 0, 0, 0, 0, 0, 0, 0, 1, 0};
  PsgRig rig;
  make_psg(rig);
  ay_write(rig, 6, 0x01);  // noise period 1 → one LFSR step per 16 clocks
  for (int i = 0; i < 32; ++i) {
    psg_clocks(rig, 16);  // advance the LFSR exactly one step
    PsgRegs r{};
    psg_peek(&rig.dev, &r);
    EXPECT_EQ(r.noise_out, kNoiseRef[i])
        << "noise output bit " << i << " of the seed-1 LFSR sequence";
  }
}

// One envelope step at period 1 (8 psg clocks; see EnvelopeRateMatchesDatasheet
// for where 8 comes from).
constexpr int kEnvStepClocksAtPeriod1 = 8;

// Sample an envelope shape: write period 0 (fastest, behaves as 1) + shape,
// then read the level once per envelope step. Returns the first `count`
// levels.
std::vector<int> sample_env(PsgRig& rig, uint8_t shape, int count) {
  make_psg(rig);
  ay_write(rig, 11, 0x00);
  ay_write(rig, 12, 0x00);   // envelope period → 1
  ay_write(rig, 13, shape);  // restarts the envelope
  std::vector<int> levels;
  PsgRegs r{};
  psg_peek(&rig.dev, &r);
  levels.push_back(r.env_level);
  for (int i = 0; i < count - 1; ++i) {
    psg_clocks(rig, kEnvStepClocksAtPeriod1);  // one envelope step
    psg_peek(&rig.dev, &r);
    levels.push_back(r.env_level);
  }
  return levels;
}

TEST(Psg, EnvelopeShapeDecayThenHold) {
  PsgRig rig;
  // Shape 0x09 (CONT+HOLD, no ATT): ramp down 31→0 then hold at 0.
  auto lv = sample_env(rig, 0x09, 40);
  EXPECT_EQ(lv[0], 31) << "starts high";
  EXPECT_GT(lv[0], lv[5]) << "ramps down";
  EXPECT_EQ(lv[33], 0) << "held low after one decay segment";
  EXPECT_EQ(lv[39], 0);
}

TEST(Psg, EnvelopeShapeAttackThenHoldHigh) {
  PsgRig rig;
  // Shape 0x0D (CONT+ATT+HOLD): ramp up 0→31 then hold at 31.
  auto lv = sample_env(rig, 0x0D, 40);
  EXPECT_EQ(lv[0], 0) << "starts low";
  EXPECT_LT(lv[0], lv[5]) << "ramps up";
  EXPECT_EQ(lv[33], 31) << "held high after one attack segment";
  EXPECT_EQ(lv[39], 31);
}

TEST(Psg, EnvelopeShapeRepeatingSawtooth) {
  PsgRig rig;
  // Shape 0x08 (CONT only): ramp down repeating 31→0, 31→0, ...
  auto lv = sample_env(rig, 0x08, 70);
  EXPECT_EQ(lv[0], 31);
  EXPECT_EQ(lv[31], 0) << "reaches 0 at the end of the first segment";
  EXPECT_EQ(lv[32], 31) << "wraps back to 31 (repeating)";
}

TEST(Psg, EnvelopeShapeTriangle) {
  PsgRig rig;
  // Shape 0x0E (CONT+ATT+ALT): triangle up 0→31, then down 31→0, repeating. The
  // peak (31) holds for one extra sample at the alternate boundary — accepted
  // AY behavior.
  auto lv = sample_env(rig, 0x0E, 70);
  EXPECT_EQ(lv[0], 0);
  EXPECT_EQ(lv[31], 31) << "peak at the segment boundary";
  EXPECT_LT(lv[40], lv[31]) << "descending after the peak";
  EXPECT_EQ(lv[63], 0)
      << "returns to the trough at the end of the falling segment";
}

// Each write of register 13 restarts the envelope, so the YM recorder asks
// for the write, not for the value. The saved state does not carry it.
TEST(Psg, EnvelopeShapeWritesAreCountedNotHeldValues) {
  PsgRig rig;
  make_psg(rig);
  EXPECT_EQ(psg_take_env_shape_written(&rig.dev), 0);
  ay_write(rig, 12, 9);
  EXPECT_EQ(psg_take_env_shape_written(&rig.dev), 0);
  for (int i = 0; i < 2; ++i) {
    ay_write(rig, 13, 9);
    EXPECT_EQ(psg_take_env_shape_written(&rig.dev), 1);
    EXPECT_EQ(psg_take_env_shape_written(&rig.dev), 0);
  }
  std::vector<uint8_t> taken(rig.dev.state_size(rig.dev.self));
  std::vector<uint8_t> pending(rig.dev.state_size(rig.dev.self));
  ay_write(rig, 13, 9);
  rig.dev.save(rig.dev.self, pending.data());
  psg_take_env_shape_written(&rig.dev);
  rig.dev.save(rig.dev.self, taken.data());
  EXPECT_EQ(pending, taken);
}

// The envelope rate in datasheet terms (GI AY-3-8910/8912, p.5-21/5-22): the
// input clock is counted down by 256, then by the 16-bit envelope period EP,
// and that drives one 16-state envelope cycle. So one full ramp takes
// 256 x EP clocks and the well-known "envelope buzz" sounds at
// 1 MHz / (256 x EP). This PSG ramps over 32 levels, so each level step lasts
// 256 x EP / 32 = 8 x EP clocks. EP = 0 behaves as 1. Shape 0x0C (CONTINUE +
// ATTACK) is the rising sawtooth 0, 1, ..., 31, 0, 1, ...
TEST(Psg, EnvelopeRateMatchesDatasheet) {
  struct Case {
    uint16_t ep;      // value written to registers 11/12
    int step_clocks;  // one 5-bit level step
    int ramp_clocks;  // one full 32-level ramp = 256 x EP
  };
  const Case cases[] = {
      {16, 128, 4096},
      {300, 2400, 76800},  // the coarse register (12) counts too
      {1, 8, 256},
      {0, 8, 256},  // EP 0 behaves as 1
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(testing::Message() << "EP=" << c.ep);
    ASSERT_EQ(c.step_clocks * 32, c.ramp_clocks);
    PsgRig rig;
    make_psg(rig);
    ay_write(rig, 11, static_cast<uint8_t>(c.ep & 0xFF));
    ay_write(rig, 12, static_cast<uint8_t>(c.ep >> 8));
    ay_write(rig, 13, 0x0C);  // rising sawtooth; restarts at level 0
    PsgRegs r{};
    psg_peek(&rig.dev, &r);
    ASSERT_EQ(r.env_level, 0);
    for (int step = 1; step <= 32; ++step) {
      psg_clocks(rig, c.step_clocks - 1);
      psg_peek(&rig.dev, &r);
      ASSERT_EQ(r.env_level, step - 1) << "level moved before " << c.step_clocks
                                       << " clocks (step " << step << ")";
      psg_clocks(rig, 1);
      psg_peek(&rig.dev, &r);
      ASSERT_EQ(r.env_level, step % 32)
          << "no level step after " << c.step_clocks << " clocks (step " << step
          << ")";
    }
    // 32 steps = one ramp: back at the bottom after exactly 256 x EP clocks.
    EXPECT_EQ(r.env_level, 0) << "a full ramp takes " << c.ramp_clocks;
  }
}

namespace {

// Write a register the way the Fast tier relays AY line changes.
void fast_write(const Device* dev, uint8_t reg, uint8_t val) {
  psg_fast_lines(dev, 1, 1, reg);   // latch
  psg_fast_lines(dev, 1, 0, val);   // write
  psg_fast_lines(dev, 0, 0, 0xFF);  // rest
}

std::vector<uint8_t> psg_blob(const Device* dev) {
  std::vector<uint8_t> blob(dev->state_size(dev->self));
  dev->save(dev->self, blob.data());
  return blob;
}

}  // namespace

// The Fast tier's F8 bulk audio pair (psg_batch_quiet_steps + psg_batch_skip,
// driven as Machine::fs_audio_steps drives it) must leave the PSG exactly
// where stepping one clock at a time leaves it, with the output levels
// unchanged across every skipped stretch. Envelope-heavy programs: every
// channel follows the envelope, over several shapes and periods.
// Writing R13 restarts the period too: wherever in a period the retrigger
// lands, the first step lasts the full 8 x EP us.
TEST(Psg, EnvelopeRetriggerStartsAFullPeriod) {
  for (const int before : {10, 300, 700, 790, 803}) {
    PsgRig rig;
    make_psg(rig);
    ay_write(rig, 11, 100);
    ay_write(rig, 12, 0);
    ay_write(rig, 13, 0x0D);
    psg_clocks(rig, before);
    ay_write(rig, 13, 0x0D);
    PsgRegs r{};
    psg_clocks(rig, 799);
    psg_peek(&rig.dev, &r);
    EXPECT_EQ(r.env_level, 0) << "after " << before;
    psg_clocks(rig, 1);
    psg_peek(&rig.dev, &r);
    EXPECT_EQ(r.env_level, 1) << "after " << before;
  }
}

TEST(Psg, BulkSkipMatchesSingleStepsWithEnvelope) {
  struct Program {
    uint8_t shape;
    uint16_t ep;
    uint8_t mixer;
  };
  const Program programs[] = {
      {0x08, 0, 0x3F},  {0x0C, 1, 0x3F}, {0x0E, 2, 0x38},
      {0x0A, 16, 0x07}, {0x09, 3, 0x3F}, {0x0D, 300, 0x3E},
      {0x00, 5, 0x3F},  {0x0B, 7, 0x00}, {0x0F, 1, 0x3F},
  };
  for (const Program& pr : programs) {
    SCOPED_TRACE(testing::Message()
                 << "shape=" << int{pr.shape} << " EP=" << pr.ep);
    std::vector<uint8_t> mem_a(psg_state_size());
    std::vector<uint8_t> mem_b(psg_state_size());
    const Device a = psg_init(mem_a.data());  // one step at a time
    const Device b = psg_init(mem_b.data());  // step + bulk skip
    for (const Device* d : {&a, &b}) {
      fast_write(d, 0, 3);    // tone A period 3
      fast_write(d, 2, 40);   // tone B period 40
      fast_write(d, 4, 255);  // tone C period 255
      fast_write(d, 6, 9);    // noise period 9
      fast_write(d, 7, pr.mixer);
      for (uint8_t amp = 8; amp <= 10; ++amp) fast_write(d, amp, 0x10);
      fast_write(d, 11, static_cast<uint8_t>(pr.ep & 0xFF));
      fast_write(d, 12, static_cast<uint8_t>(pr.ep >> 8));
      fast_write(d, 13, pr.shape);
    }
    ASSERT_EQ(psg_blob(&a), psg_blob(&b));

    // A full ramp at EP=300 is 76800 clocks, so this is about four of them.
    const uint32_t total = 300000;
    // The program rewrites the envelope while it runs, the same on both: a
    // period lowered below the running count (the count then expires on the
    // next prescaler tick), a period raised again, and a shape restart. The
    // odd step numbers land between prescaler ticks.
    struct Rewrite {
      uint32_t at;
      uint8_t reg;
      uint8_t val;
    };
    const Rewrite rewrites[] = {
        {2001, 11, 200}, {2001, 12, 0},  {9003, 11, 2},
        {20005, 11, 44}, {20005, 12, 1}, {150007, 13, pr.shape},
    };
    size_t next_rewrite = 0;
    uint32_t done = 0;
    uint32_t skipped = 0;
    while (done < total) {
      while (next_rewrite < std::size(rewrites) &&
             done >= rewrites[next_rewrite].at) {
        fast_write(&a, rewrites[next_rewrite].reg, rewrites[next_rewrite].val);
        fast_write(&b, rewrites[next_rewrite].reg, rewrites[next_rewrite].val);
        ++next_rewrite;
      }
      psg_batch_step(&a);
      psg_batch_step(&b);
      ++done;
      const uint32_t quiet = psg_batch_quiet_steps(&b);
      ASSERT_GE(quiet, 1u);
      const uint32_t m = std::min(total - done, quiet - 1);
      uint8_t held[3];
      psg_levels(&b, held);
      for (uint32_t i = 0; i < m; ++i) {
        psg_batch_step(&a);
        uint8_t now[3];
        psg_levels(&a, now);
        ASSERT_EQ(0, std::memcmp(now, held, sizeof(now)))
            << "an output level moved inside a quiet stretch at step "
            << done + i;
      }
      if (m > 0) psg_batch_skip(&b, m);
      done += m;
      skipped += m;
      ASSERT_EQ(psg_blob(&a), psg_blob(&b))
          << "state diverged at step " << done;
    }
    EXPECT_GT(skipped, 0u) << "the bulk path never skipped";
  }
}

TEST(Psg, AmplitudeScalesToFiveBits) {
  // Independent ground truth (NOT a restatement of the impl's `2V+1`): on the
  // AY-3-8910/8912 the 16 fixed 4-bit amplitudes select the ODD steps of the
  // 32-level (5-bit) DAC — levels 1,3,…,31 — the same 16 rungs the log volume
  // table Amplitudes_AY[0..15] spans. These are literal hardware values; a
  // impl that used 2V, 2V+2, or a lookup typo would miss the vector.
  static const uint8_t kFixedLevel[16] = {1,  3,  5,  7,  9,  11, 13, 15,
                                          17, 19, 21, 23, 25, 27, 29, 31};
  PsgRig rig;
  make_psg(rig);
  ay_write(rig, 7, 0x3F);  // mixer: tone + noise disabled → steady DC level
  for (uint8_t v = 0; v < 16; ++v) {
    ay_write(rig, 8, v);  // channel A fixed amplitude v (bit 4 clear)
    psg_clocks(rig, 1);
    PsgRegs r{};
    psg_peek(&rig.dev, &r);
    EXPECT_EQ(r.chan_level[0], kFixedLevel[v])
        << "amp " << int(v) << " → AY fixed-DAC step (odd rung " << int(v)
        << ")";
  }
}
