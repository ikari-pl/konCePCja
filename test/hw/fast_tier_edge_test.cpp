/* fast_tier_edge_test.cpp — writes that meet an edge of the raster.
 *
 * Fast applies an I/O or memory write once, between two characters; the
 * per-cycle tiers hold the strobe over a stretch in which HSYNC may rise or
 * fall. Each program here repeats one kind of write with a period that is no
 * multiple of a line, so the write drifts over every microsecond of it, and
 * the Fast twin must paint what the Wake twin paints. Both run a program from
 * power-on out of their own ROM: no hand-over, so no difference in alignment.
 */

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "subcycle/machine.h"
#include "tier_twins.h"

namespace {

using namespace tiertwins;  // NOLINT(google-build-using-namespace)

void expect_same_pictures(const Rom& rom, int frames, bool plus = false) {
  Side fast, wake;
  fast.start(rom, Tier::Fast, plus);
  wake.start(rom, Tier::Wake, plus);
  if (testing::Test::HasFatalFailure()) return;
  int moved = 0;
  std::vector<uint8_t> last;
  for (int f = 0; f < frames; ++f) {
    last = wake.fb;
    fast.frame();
    wake.frame();
    if (f > 8 && last != wake.fb) ++moved;
    ASSERT_TRUE(same_picture(fast, wake)) << "frame " << f;
  }
  EXPECT_GT(fast.m.fast_frames_run(), 0U);
  EXPECT_GT(moved, 0) << "the program changed nothing on the screen";
}

}  // namespace

// The screen mode latches at the HSYNC rise: a mode written in that very
// microsecond must wait for the next one.
TEST(FastTierEdge, AModeWriteAtAnHsyncRiseWaitsForTheNextLine) {
  Rom rom;
  rom.put(kBody, {0x01, 0x88, 0x7F,    // LD BC,&7F88 (mode 0)
                  0xED, 0x49,          // OUT (C),C
                  0x79, 0xEE, 0x01,    // LD A,C : XOR 1
                  0x4F,                // LD C,A
                  0x16, 0x1D,          // LD D,29
                  0x15, 0x20, 0xFD,    // DEC D : JR NZ
                  0x00, 0x18, 0xF2});  // NOP : JR OUT (129 us)
  expect_same_pictures(rom, 20);
}

// OUTI's strobe starts at another point of the microsecond.
TEST(FastTierEdge, AModeWrittenByOutiFollowsTheSameEdge) {
  Rom rom;
  rom.put(0x0280, {0x88, 0x89});
  rom.put(kBody, {0x21, 0x80, 0x02,  // LD HL,&0280
                  0x06, 0x80,        // LD B,&80 (OUTI writes to port B-1)
                  0xED, 0xA3,        // OUTI
                  0x7D, 0xE6, 0x01,  // LD A,L : AND 1
                  0xF6, 0x80, 0x6F,  // OR &80 : LD L,A
                  0x16, 0x1D,        // LD D,29
                  0x15, 0x20, 0xFD,  // DEC D : JR NZ
                  0x18, 0xEF});      // JR LD B (135 us)
  expect_same_pictures(rom, 20);
}

// Bit 4 of RMR holds the line counter at zero for as long as the strobe
// lasts, so an HSYNC that falls inside it does not count.
TEST(FastTierEdge, ACounterResetSwallowsAnHsyncFallUnderItsStrobe) {
  Rom rom;
  rom.put(kBody, {0xFB,                // EI
                  0x01, 0x99, 0x7F,    // LD BC,&7F99
                  0xED, 0x49,          // OUT (C),C
                  0x11, 0x80, 0x02,    // LD DE,640
                  0x1B, 0x7A, 0xB3,    // DEC DE : LD A,D : OR E
                  0x20, 0xFB,          // JR NZ
                  0x00, 0x18, 0xF2});  // NOP : JR LD BC (70 lines, 13 us)
  expect_same_pictures(rom, 60);
}

// So does an acknowledge with bit 5: taken more than 32 lines late, it clears
// the bit that a fall under it has just carried into.
TEST(FastTierEdge, ALateAcknowledgeClearsWhatAnHsyncUnderItCounted) {
  Rom rom;
  rom.put(kBody, {0x21, 0x00, 0x04,    // LD HL,&0400 (128 NOPs: a delay)
                  0xFB, 0x76, 0xF3,    // EI : HALT : DI
                  0x11, 0xF1, 0x02,    // LD DE,753 (to the 84th line)
                  0x1B, 0x7A, 0xB3,    // DEC DE : LD A,D : OR E
                  0x20, 0xFB, 0xE9});  // JR NZ : JP (HL)
  std::fill_n(rom.bytes.begin() + 0x0400, 0x80, 0);
  rom.put(0x0480, {0xFB, 0x00, 0x00,    // EI : NOP : NOP
                   0x2C, 0xCB, 0xBD,    // INC L : RES 7,L
                   0xC3, 0x03, 0x02});  // JP EI
  expect_same_pictures(rom, 60);
}

// The Plus latches a line's scroll, sprites and palette at the HSYNC fall: a
// register written later in that microsecond belongs to the next line.
TEST(FastTierEdge, AScrollWriteAtAnHsyncFallWaitsForTheNextLine) {
  Rom rom;
  rom.put(kBody, {0x01, 0xB8, 0x7F,    // LD BC,&7FB8 (register page)
                  0xED, 0x49,          // OUT (C),C
                  0x21, 0x04, 0x68,    // LD HL,&6804
                  0xAF,                // XOR A
                  0x77,                // LD (HL),A
                  0xEE, 0x07,          // XOR 7
                  0x16, 0x1E,          // LD D,30
                  0x15, 0x20, 0xFD,    // DEC D : JR NZ
                  0x00, 0x18, 0xF5});  // NOP : JR LD (HL),A (129 us)
  expect_same_pictures(rom, 20, /*plus=*/true);
}

// Palette writes at the same point: the latched line keeps the old colour, the
// cells already on their way take the new one.
TEST(FastTierEdge, APaletteWriteAtAnHsyncFallWaitsForTheNextLine) {
  Rom rom;
  rom.put(kBody, {0x01, 0xB8, 0x7F,    // LD BC,&7FB8 (register page)
                  0xED, 0x49,          // OUT (C),C
                  0x21, 0x20, 0x64,    // LD HL,&6420 (border)
                  0xAF,                // XOR A
                  0x77,                // LD (HL),A
                  0xEE, 0x0F,          // XOR 15
                  0x16, 0x1E,          // LD D,30
                  0x15, 0x20, 0xFD,    // DEC D : JR NZ
                  0x00, 0x18, 0xF5});  // NOP : JR LD (HL),A (129 us)
  expect_same_pictures(rom, 20, /*plus=*/true);
}

// With VSYNC moved off the screen a call runs two frames' worth of cycles, the
// same number on every tier: the host charges the frame for them.
TEST(FastTierEdge, AFrameWithoutVsyncIsAsLongAsPerCycle) {
  Rom rom;
  rom.put(kBody, {0xFB,                // EI
                  0x01, 0x07, 0xBC,    // LD BC,&BC07
                  0xED, 0x49,          // OUT (C),C
                  0x01, 0x7F, 0xBD,    // LD BC,&BD7F
                  0xED, 0x49,          // OUT (C),C
                  0x76, 0x18, 0xFD});  // HALT : JR HALT
  Side fast, wake;
  fast.start(rom, Tier::Fast, /*plus=*/false);
  wake.start(rom, Tier::Wake, /*plus=*/false);
  if (HasFatalFailure()) return;
  const auto run = [](Side& s) {
    const uint64_t before = s.m.master_cycle();
    s.frame();
    return s.m.master_cycle() - before;
  };
  constexpr uint64_t kWhole = 2 * uint64_t{subcycle::kMasterPerFrame};
  for (int f = 0; f < 12; ++f) {
    const uint64_t fast_ran = run(fast);
    const uint64_t wake_ran = run(wake);
    if (f < 4) continue;  // the program is still setting up
    ASSERT_EQ(wake_ran, kWhole) << "frame " << f;
    ASSERT_EQ(fast_ran, kWhole) << "frame " << f;
  }
  EXPECT_TRUE(same_sound(fast, wake));
}

// Bits of these status registers mark one character or one line, so a byte read
// at the wrong side of the CRTC's clock is another byte.
TEST(FastTierEdge, ACrtcStatusReadGivesTheSameByteOnEveryTier) {
  struct Case {
    const char* name;
    uint8_t type, reg, port;
  };
  for (const Case& c : {Case{"type 3 status 1", 3, 10, 0xBF},
                        Case{"type 3 status 2", 3, 11, 0xBE},
                        Case{"type 1 status", 1, 0, 0xBE}}) {
    SCOPED_TRACE(c.name);
    Rom rom;
    rom.put(kBody, {0x01, c.reg,  0xBC,  // LD BC,&BC00+reg
                    0xED, 0x49,          // OUT (C),C
                    0x06, c.port,        // LD B,port
                    0x21, 0x00,   0x40,  // LD HL,&4000
                    0xED, 0x78,          // IN A,(C)
                    0x77, 0x23,   0x7C,  // LD (HL),A : INC HL : LD A,H
                    0xFE, 0xC0,          // CP &C0
                    0x00, 0x00,   0x00,  // NOP x3 (17 us a turn)
                    0x20, 0xF4,          // JR NZ,IN
                    0x3C,                // INC A
                    0x32, 0x00,   0x00,  // LD (0),A: done
                    0x18, 0xFE});        // JR $
    auto const bytes_read = [&](Tier tier) {
      Side side;
      side.start(rom, tier, c.type == 3);
      side.m.set_crtc_type(c.type);
      for (int f = 0; f < 60; ++f) side.frame();
      EXPECT_NE(side.m.ram_read(0), 0) << "the program did not finish";
      std::vector<uint8_t> ram(0x8000);
      side.m.ram_copy(0x4000, ram.data(), ram.size());
      return ram;
    };
    std::vector<uint8_t> const faithful = bytes_read(Tier::Faithful);
    EXPECT_NE(faithful, std::vector<uint8_t>(faithful.size(), faithful[0]));
    for (Tier const tier : {Tier::Soldered, Tier::Wake, Tier::Fast}) {
      std::vector<uint8_t> const got = bytes_read(tier);
      int wrong = 0;
      for (size_t i = 0; i < got.size(); ++i) wrong += got[i] != faithful[i];
      EXPECT_EQ(wrong, 0) << "tier " << static_cast<int>(tier);
    }
  }
}
