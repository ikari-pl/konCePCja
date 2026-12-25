/* fast_tier_disc_test.cpp — a disc being read, on every tier.
 *
 * The program drives the µPD765A the way AMSDOS does: it polls the main status
 * register and takes each byte within its 32 µs. It copies a track to the
 * screen and shows in the border when each step was done, so a byte handed
 * over at another moment than on the per-cycle board shows in the picture.
 */

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

#include "hw/fdc.h"
#include "subcycle/machine.h"
#include "tier_twins.h"

namespace {

using namespace tiertwins;  // NOLINT(google-build-using-namespace)

constexpr int kTrackLen = 0x100 + (9 * 512);

// A 40-track data format disc with varied contents.
std::vector<uint8_t> make_disc() {
  std::vector<uint8_t> d(0x100, 0);
  std::memcpy(d.data(), "MV - CPCEMU Disk-File\r\nDisk-Info\r\n", 34);
  d[0x30] = 40;
  d[0x31] = 1;
  d[0x32] = kTrackLen & 0xFF;
  d[0x33] = kTrackLen >> 8;
  uint32_t lfsr = 0xACE1;
  for (uint8_t t = 0; t < 40; ++t) {
    std::vector<uint8_t> trk(0x100, 0);
    std::memcpy(trk.data(), "Track-Info\r\n", 12);
    trk[0x10] = t;
    trk[0x14] = 2;
    trk[0x15] = 9;
    trk[0x16] = 0x4E;
    trk[0x17] = 0xE5;
    for (uint8_t s = 0; s < 9; ++s) {
      uint8_t* id = &trk[0x18 + (size_t{s} * 8)];
      id[0] = t;
      id[2] = static_cast<uint8_t>(0xC1 + s);
      id[3] = 2;
    }
    for (int i = 0; i < 9 * 512; ++i) {
      lfsr = (lfsr >> 1) ^ ((0U - (lfsr & 1)) & 0xB400);
      trk.push_back(static_cast<uint8_t>(lfsr));
    }
    d.insert(d.end(), trk.begin(), trk.end());
  }
  return d;
}

Rom disc_reader() {
  Rom rom;
  rom.put(0x0300, {3, 0x03, 0xA1, 0x03});  // SPECIFY
  rom.put(0x0308, {2, 0x07, 0x00});        // RECALIBRATE
  rom.put(0x0310, {3, 0x0F, 0x00, 5});     // SEEK track 5
  rom.put(0x0318, {1, 0x08});              // SENSE INTERRUPT STATUS
  rom.put(0x0320, {9, 0x46, 0x00, 5, 0, 0xC1, 2, 0xC9, 0x2A, 0xFF});  // READ
  rom.put(0x0400, {0x01, 0x7E, 0xFB,          // send E: LD BC,&FB7E
                   0xED, 0x78, 0x87,          // IN A,(C) : ADD A,A
                   0x30, 0xFB, 0x0C,          // JR NC,IN : INC C
                   0xED, 0x59, 0xC9});        // OUT (C),E : RET
  rom.put(0x0420, {0x56, 0x23, 0x5E,          // command: LD D,(HL)
                   0xCD, 0x00, 0x04,          // INC HL : LD E,(HL) : CALL send
                   0x15, 0x20, 0xF8, 0xC9});  // DEC D : JR NZ,INC HL : RET
  rom.put(0x0440, {0x01, 0x7E, 0xFB,          // results: LD BC,&FB7E
                   0xED, 0x78, 0x87,          // IN A,(C) : ADD A,A
                   0x30, 0xFB, 0x87, 0xD0,    // JR NC,IN : ADD A,A : RET NC
                   0x0C, 0xED, 0x78, 0x0D,    // INC C : IN A,(C) : DEC C
                   0xDD, 0x77, 0x00,          // LD (IX+0),A
                   0xDD, 0x23, 0x18, 0xEE});  // INC IX : JR IN
  rom.put(0x0480, {0x01, 0x7E, 0xFB,          // data: LD BC,&FB7E
                   0xED, 0x78, 0xF2, 0x83, 0x04,  // IN A,(C) : JP P,IN
                   0xE6, 0x20, 0x28, 0x08,        // AND &20 : JR Z,done
                   0x0C, 0xED, 0x78, 0x0D,        // INC C : IN A,(C) : DEC C
                   0x77, 0x23, 0x18, 0xEF,        // LD (HL),A : INC HL : JR IN
                   0xC9});                        // done: RET
  rom.put(0x04C0, {0x21, 0x18, 0x03,              // seek end: LD HL,sense
                   0xCD, 0x20, 0x04,              // CALL command
                   0xDD, 0xE5,                    // PUSH IX
                   0xCD, 0x40, 0x04,              // CALL results
                   0xE1, 0xE5, 0xDD, 0xE1,        // POP HL : PUSH HL : POP IX
                   0xCB, 0x6E, 0x28, 0xED,        // BIT 5,(HL) : JR Z,seek end
                   0xC9});                        // RET
  rom.put(0x0540, {0x01, 0x10, 0x7F,              // mark: LD BC,&7F10
                   0xED, 0x49, 0xED, 0x5F,        // OUT (C),C : LD A,R
                   0xE6, 0x1F, 0xF6, 0x40,        // AND 31 : OR &40
                   0xED, 0x79, 0xC9});            // OUT (C),A : RET
  rom.put(kBody, {0x01, 0x7E, 0xFA,               // LD BC,&FA7E
                  0x3E, 0x01, 0xED, 0x79,         // motor on
                  0x21, 0x00, 0x03, 0xCD, 0x20, 0x04,  // SPECIFY
                  0xDD, 0x21, 0x00, 0xB0,              // loop: LD IX,&B000
                  0x21, 0x08, 0x03, 0xCD, 0x20, 0x04,  // RECALIBRATE
                  0xCD, 0xC0, 0x04, 0xCD, 0x40, 0x05,  // seek end : mark
                  0x21, 0x10, 0x03, 0xCD, 0x20, 0x04,  // SEEK
                  0xCD, 0xC0, 0x04, 0xCD, 0x40, 0x05,  // seek end : mark
                  0x21, 0x20, 0x03, 0xCD, 0x20, 0x04,  // READ DATA
                  0x21, 0x00, 0xC0, 0xCD, 0x80, 0x04,  // data to &C000
                  0xCD, 0x40, 0x04, 0xCD, 0x40, 0x05,  // results : mark
                  0x18, 0xD0});                        // JR loop
  return rom;
}

struct DiscSide : Side {
  std::vector<uint8_t> disc = make_disc();
  std::vector<FdcEvent> events;

  void turn_on(const Rom& rom, Tier tier) {
    start(rom, tier, /*plus=*/false);
    ASSERT_TRUE(m.insert_disk(disc.data(), disc.size()));
  }
  void step() {
    frame();
    FdcEvent ev[64];
    const int n = m.drain_fdc_events(ev, 64);
    events.insert(events.end(), ev, ev + n);
  }
};

void expect_same_disc_run(const Rom& rom, Tier tier, int frames) {
  DiscSide fast, board;
  fast.turn_on(rom, tier);
  board.turn_on(rom, Tier::Faithful);
  if (testing::Test::HasFatalFailure()) return;
  for (int f = 0; f < frames; ++f) {
    fast.step();
    board.step();
    ASSERT_TRUE(same_picture(fast, board)) << "frame " << f;
  }
  EXPECT_TRUE(same_sound(fast, board));
  ASSERT_GT(fast.events.size(), 10U);
  ASSERT_EQ(fast.events.size(), board.events.size());
  for (size_t i = 0; i < fast.events.size(); ++i) {
    EXPECT_EQ(fast.events[i].type, board.events[i].type) << i;
    EXPECT_EQ(fast.events[i].cycle, board.events[i].cycle) << i;
  }
  for (uint16_t a = 0xB000; a < 0xB008; ++a)
    EXPECT_EQ(fast.m.peek_mem(a), board.m.peek_mem(a)) << a;
}

}  // namespace

// Every frame of a load runs batched: the drive's motor is on throughout.
TEST(FastTierDisc, ReadsATrackAsThePerCycleBoardDoes) {
  const Rom rom = disc_reader();
  expect_same_disc_run(rom, Tier::Fast, 180);
  if (HasFatalFailure()) return;

  DiscSide side;
  side.turn_on(rom, Tier::Fast);
  if (HasFatalFailure()) return;
  for (int f = 0; f < 180; ++f) side.step();
  EXPECT_GT(side.m.fast_frames_run(), 170U);
  const uint8_t* track = &side.disc[0x100 + (5 * kTrackLen) + 0x100];
  for (uint16_t i = 0; i < 9 * 512; ++i)
    ASSERT_EQ(side.m.peek_mem(static_cast<uint16_t>(0xC000 + i)), track[i])
        << i;
}

TEST(FastTierDisc, WakeReadsATrackAsThePerCycleBoardDoes) {
  expect_same_disc_run(disc_reader(), Tier::Wake, 120);
}

// A program that takes too long over each byte misses one: the controller
// gives up on the same cycle on every tier.
TEST(FastTierDisc, OverrunsAsThePerCycleBoardDoes) {
  Rom rom = disc_reader();
  rom.put(0x0492, {0xC3, 0x00, 0x05});  // JP &0500, where JR IN was
  rom.put(0x0495, {0xC9});
  rom.bytes[0x048B] = 0x09;             // done moved up by one
  rom.put(0x0500, {0x16, 0x02,          // LD D,2
                   0x15, 0x20, 0xFD,    // DEC D : JR NZ
                   0xC3, 0x83, 0x04});  // JP IN
  expect_same_disc_run(rom, Tier::Fast, 120);
}
