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

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <vector>

#include "hw/asic.h"
#include "subcycle/machine.h"

namespace {

using Tier = subcycle::Machine::RunTier;

constexpr uint16_t kIsr = 0x0038;
constexpr uint16_t kBody = 0x0200;  // the test's own code

struct Rom {
  std::vector<uint8_t> bytes = std::vector<uint8_t>(0x8000);

  void put(uint16_t at, std::initializer_list<uint8_t> code) {
    std::copy(code.begin(), code.end(), bytes.begin() + at);
  }

  // Sets up a 50 Hz screen in mode 1 with a different ink for every pen and a
  // screenful of varied bytes, then falls into kBody with interrupts off. The
  // interrupt handler changes the border, so that the picture shows when each
  // interrupt was taken.
  Rom() {
    uint32_t lfsr = 0xACE1;  // varied bytes to fill the screen with
    for (size_t i = 0x1000; i < bytes.size(); ++i) {
      lfsr = (lfsr >> 1) ^ ((0U - (lfsr & 1)) & 0xB400);
      bytes[i] = static_cast<uint8_t>(lfsr);
    }
    put(0x0000, {0xF3, 0xED, 0x56,        // DI : IM 1
                 0x31, 0x00, 0xC0,        // LD SP,&C000
                 0xC3, 0x00, 0x01});      // JP &0100
    put(kIsr, {0x08, 0xD9,                // EX AF,AF' : EXX
               0x01, 0x10, 0x7F,          // LD BC,&7F10 (border)
               0xED, 0x49,                // OUT (C),C
               0x1C, 0x7B,                // INC E : LD A,E
               0xE6, 0x0F, 0xF6, 0x40,    // AND 15 : OR &40
               0xED, 0x79,                // OUT (C),A
               0xD9, 0x08, 0xFB, 0xC9});  // EXX : EX AF,AF' : EI : RET
    put(0x0100, {0x21, 0x80, 0x01,        // LD HL,table
                 0x01, 0x00, 0xBC,        // LD BC,&BC00
                 0xED, 0x49, 0x04,        // OUT (C),C : INC B
                 0x7E, 0xED, 0x79,        // LD A,(HL) : OUT (C),A
                 0x23, 0x05, 0x0C, 0x79,  // INC HL : DEC B : INC C : LD A,C
                 0xFE, 0x0E, 0x20, 0xF2,  // CP 14 : JR NZ
                 0x01, 0x10, 0x7F,        // LD BC,&7F10
                 0xED, 0x49, 0x79,        // OUT (C),C : LD A,C
                 0xF6, 0x40, 0xED, 0x79,  // OR &40 : OUT (C),A
                 0x0D, 0xF2, 0x17, 0x01,  // DEC C : JP P
                 0x01, 0x89, 0x7F,        // LD BC,&7F89: mode 1, no upper ROM
                 0xED, 0x49,              // OUT (C),C
                 0x21, 0x00, 0x10,        // LD HL,&1000
                 0x11, 0x00, 0xC0,        // LD DE,&C000
                 0x01, 0x00, 0x30,        // LD BC,&3000
                 0xED, 0xB0,              // LDIR
                 0xC3, 0x00, 0x02});      // JP kBody
    put(0x0180, {63, 40, 46, 0x8E, 38, 0, 25, 30, 0, 7, 0, 0, 0x30, 0});
  }
};

struct Side {
  subcycle::Machine m;
  std::vector<uint8_t> fb = std::vector<uint8_t>(
      static_cast<size_t>(subcycle::kFbWidth) * subcycle::kFbHeight * 3);
  std::vector<int16_t> audio;

  void start(const Rom& rom, Tier tier, bool plus) {
    ASSERT_TRUE(m.build(rom.bytes.data(), rom.bytes.size()));
    m.attach_framebuffer(fb.data(), subcycle::kFbWidth, subcycle::kFbHeight);
    m.set_asic(plus);
    if (plus) asic_set_locked(m.asic(), 0);
    m.set_run_tier(tier);
    m.recompose_active();
    ASSERT_EQ(m.effective_run_tier(), tier);
  }

  void frame() {
    m.run_frame();
    audio.insert(audio.end(), m.audio().begin(), m.audio().end());
  }
};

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
    const auto diff =
        std::mismatch(fast.fb.begin(), fast.fb.end(), wake.fb.begin());
    ASSERT_TRUE(diff.first == fast.fb.end())
        << "frame " << f << ", row "
        << ((diff.first - fast.fb.begin()) / 3) / subcycle::kFbWidth << ", x "
        << ((diff.first - fast.fb.begin()) / 3) % subcycle::kFbWidth;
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
  const size_t common = std::min(fast.audio.size(), wake.audio.size());
  EXPECT_TRUE(
      std::equal(fast.audio.begin(),
                 fast.audio.begin() + static_cast<std::ptrdiff_t>(common),
                 wake.audio.begin()));
}
