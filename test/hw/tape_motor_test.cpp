/* tape_motor_test.cpp - the cassette wires on a whole machine: PLAY down with
 * the motor off (how a loaded game leaves the deck) stays on the Fast tier,
 * the motor starting under it gives every tier the same tape, and live
 * line-in levels reach the CPC in the order they were fed. */

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

#include "hw/tape.h"
#include "subcycle/machine.h"

namespace {

using Tier = subcycle::Machine::RunTier;

// 64 rounds of: motor on, 256 samples of the tape input into RAM from &8000,
// motor off, a wait. Then DI:HALT.
const std::vector<uint8_t> kSampler = {
    0xF3,              // 00 DI
    0x01, 0x82, 0xF7,  // 01 LD BC,&F782  ; PPI: port B in, A and C out
    0xED, 0x49,        // 04 OUT (C),C
    0x21, 0x00, 0x80,  // 06 LD HL,&8000
    0x01, 0x10, 0xF6,  // 09 LD BC,&F610  ; motor on
    0xED, 0x49,        // 0C OUT (C),C
    0x06, 0xF5,        // 0E LD B,&F5
    0x16, 0x00,        // 10 LD D,0
    0xED, 0x78,        // 12 IN A,(C)
    0xE6, 0x80,        // 14 AND &80
    0x77,              // 16 LD (HL),A
    0x23,              // 17 INC HL
    0x15,              // 18 DEC D
    0x20, 0xF7,        // 19 JR NZ,&12
    0x01, 0x00, 0xF6,  // 1B LD BC,&F600  ; motor off
    0xED, 0x49,        // 1E OUT (C),C
    0x11, 0x71, 0x0A,  // 20 LD DE,2673
    0x1B,              // 23 DEC DE
    0x7A,              // 24 LD A,D
    0xB3,              // 25 OR E
    0x20, 0xFB,        // 26 JR NZ,&23
    0x7C,              // 28 LD A,H
    0xFE, 0xC0,        // 29 CP &C0
    0x20, 0xDC,        // 2B JR NZ,&09
    0x76,              // 2D HALT
};

const std::vector<uint8_t> kMotorOn = {
    0xF3, 0x01, 0x82, 0xF7, 0xED, 0x49,        // DI : port C is an output
    0x01, 0x10, 0xF6, 0xED, 0x49, 0x18, 0xFE,  // motor on : JR $
};
const std::vector<uint8_t> kPark = {0xF3, 0x18, 0xFE};

std::vector<uint8_t> rom_with(const std::vector<uint8_t>& code) {
  std::vector<uint8_t> rom(0x8000, 0);
  std::copy(code.begin(), code.end(), rom.begin());
  return rom;
}

std::vector<uint8_t> tone_tape(uint16_t length, uint16_t count) {
  std::vector<uint8_t> c = {'Z', 'X', 'T', 'a', 'p', 'e', '!', 0x1a, 1, 20};
  for (const uint8_t b :
       {0x12, length & 0xFF, length >> 8, count & 0xFF, count >> 8})
    c.push_back(b);
  return c;
}

// The firmware's screen: without it there are no frames to count.
void program_crtc(subcycle::Machine& m) {
  constexpr uint8_t kRegs[] = {63, 40, 46, 0x8E, 38, 0, 25, 30, 0, 7};
  for (uint8_t i = 0; i < sizeof(kRegs); ++i) {
    m.io_write(0xBC00, i);
    m.io_write(0xBD00, kRegs[i]);
  }
}

struct Sampled {
  std::vector<uint8_t> ram;   // what the program read
  std::vector<uint8_t> deck;  // the deck's saved state
  uint32_t fast_frames = 0;
};

Sampled sample_tape(Tier tier) {
  const std::vector<uint8_t> rom = rom_with(kSampler);
  const std::vector<uint8_t> cdt = tone_tape(311, 60000);
  subcycle::Machine m;
  EXPECT_TRUE(m.build(rom.data(), rom.size()));
  program_crtc(m);
  m.set_run_tier(tier);
  EXPECT_EQ(m.effective_run_tier(), tier);
  EXPECT_TRUE(m.insert_tape(cdt.data(), cdt.size()));
  tape_play(m.tape(), 1);
  for (int i = 0; i < 90; ++i) m.run_frame();
  Sampled s;
  s.ram.resize(0x4000);
  m.ram_copy(0x8000, s.ram.data(), s.ram.size());
  s.deck.resize(m.tape()->state_size(m.tape()->self));
  m.tape()->save(m.tape()->self, s.deck.data());
  s.fast_frames = m.fast_frames_run();
  return s;
}

}  // namespace

TEST(TapeMotor, EveryTierHearsTheSameTape) {
  const Sampled faithful = sample_tape(Tier::Faithful);
  ASSERT_EQ(faithful.fast_frames, 0u);
  ASSERT_GT(std::count(faithful.ram.begin(), faithful.ram.end(), 0x80), 1000);
  for (const Tier tier : {Tier::Wake, Tier::Fast}) {
    const Sampled other = sample_tape(tier);
    if (tier == Tier::Fast) EXPECT_GT(other.fast_frames, 10u);
    EXPECT_EQ(other.ram, faithful.ram) << static_cast<int>(tier);
    EXPECT_EQ(other.deck, faithful.deck) << static_cast<int>(tier);
  }
}

TEST(TapeMotor, PlayWithTheMotorOffStaysFast) {
  const std::vector<uint8_t> rom = rom_with(kPark);
  const std::vector<uint8_t> cdt = tone_tape(1000, 100);
  subcycle::Machine m;
  ASSERT_TRUE(m.build(rom.data(), rom.size()));
  program_crtc(m);
  m.set_run_tier(Tier::Fast);
  ASSERT_TRUE(m.insert_tape(cdt.data(), cdt.size()));
  tape_play(m.tape(), 1);
  m.tape_out_capture(true, /*source_rdata=*/true);  // the tape monitor
  for (int i = 0; i < 20; ++i) m.run_frame();
  EXPECT_GE(m.fast_frames_run(), 18u);
  EXPECT_TRUE(m.tape_out_samples().empty()) << "nothing to hear";
}

TEST(TapeMotor, LineInLevelsArriveInOrder) {
  const std::vector<uint8_t> rom = rom_with(kMotorOn);
  subcycle::Machine m;
  ASSERT_TRUE(m.build(rom.data(), rom.size()));
  program_crtc(m);
  m.run_frame();
  ASSERT_TRUE(m.tape_motor());
  m.tape_line_in(true);
  // Batches of 0.8 of a frame, each of its own level: a frame ends on the
  // last one fed, not on one already played.
  const std::vector<uint8_t> low(700, 0);
  const std::vector<uint8_t> high(700, 1);
  for (int i = 0; i < 6; ++i) {
    const bool level = (i % 2) == 0;
    m.feed_line_levels((level ? high : low).data(), 700, 44100);
    m.run_frame();
    EXPECT_EQ(m.tape_read_level(), level) << "batch " << i;
  }
}

// beads-ie19: a new recording (including a channel change) must not hear
// the previous recording's backlog, last level or partial sample.
TEST(TapeMotor, LineInStartsFreshWhenTheStreamChanges) {
  const auto rom = rom_with(kMotorOn);
  subcycle::Machine m;
  ASSERT_TRUE(m.build(rom.data(), rom.size()));
  program_crtc(m);
  m.run_frame();
  ASSERT_TRUE(m.tape_motor());
  m.tape_line_in(true);
  const std::vector<uint8_t> high(2048, 1);
  m.feed_line_levels(high.data(), 2048, 44100);
  m.run_frame();
  ASSERT_TRUE(m.tape_read_level());
  ASSERT_LT(m.line_in_pos().at, high.size());

  m.tape_line_in(true);
  m.run_frame();
  EXPECT_FALSE(m.tape_read_level());
  EXPECT_EQ(0u, m.line_in_pos().at);
  EXPECT_EQ(0, m.line_in_pos().clock);

  m.feed_line_levels(high.data(), 2048, 44100);
  m.run_frame();
  ASSERT_TRUE(m.tape_read_level());
  m.tape_line_in(false);
  m.run_frame();
  EXPECT_FALSE(m.tape_read_level());
  TapeRegs deck{};
  tape_peek(m.tape(), &deck);
  EXPECT_EQ(0, deck.level);
  EXPECT_EQ(0u, m.line_in_pos().at);
  EXPECT_EQ(0, m.line_in_pos().clock);
}

// The bridge reuses the Machine. Even a silent backlog forces per-cycle
// dispatch on the next boot until all the old samples have been consumed.
TEST(TapeMotor, RebuildingDiscardsQueuedLineIn) {
  const auto rom = rom_with(kPark);
  subcycle::Machine m;
  ASSERT_TRUE(m.build(rom.data(), rom.size()));
  m.tape_line_in(true);
  const std::vector<uint8_t> low(1764, 0);
  m.feed_line_levels(low.data(), 1764, 44100);
  ASSERT_TRUE(m.build(rom.data(), rom.size()));
  program_crtc(m);
  m.run_frame();
  m.run_frame();
  EXPECT_EQ(0u, m.line_in_pos().at);
  EXPECT_EQ(0, m.line_in_pos().clock);
}

// Audio that comes in faster than the machine runs loses its oldest part.
TEST(TapeMotor, ALineInBacklogKeepsTheNewestLevels) {
  const std::vector<uint8_t> rom = rom_with(kMotorOn);
  subcycle::Machine m;
  ASSERT_TRUE(m.build(rom.data(), rom.size()));
  program_crtc(m);
  m.run_frame();
  m.tape_line_in(true);
  const std::vector<uint8_t> low(1764, 0);
  const std::vector<uint8_t> high(1764, 1);
  m.feed_line_levels(low.data(), 1764, 44100);
  m.feed_line_levels(low.data(), 1764, 44100);
  m.feed_line_levels(high.data(), 1764, 44100);
  m.feed_line_levels(high.data(), 1, 44100);
  m.run_frame();
  EXPECT_TRUE(m.tape_read_level());
}
