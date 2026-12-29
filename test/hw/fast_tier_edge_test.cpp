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

void expect_same_pictures(const Rom& rom, int frames, bool plus = false,
                          void (*plug)(subcycle::Machine&) = nullptr) {
  Side fast, wake;
  fast.start(rom, Tier::Fast, plus);
  wake.start(rom, Tier::Wake, plus);
  if (testing::Test::HasFatalFailure()) return;
  if (plug != nullptr) {
    plug(fast.m);
    plug(wake.m);
  }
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

// Writes `on` and then `off` to `port` once a frame, in the visible picture and
// 7 us later each time. Runs from RAM, which the Multiface does not cover.
Rom mid_picture_switch(uint8_t port, uint8_t on, uint8_t off) {
  Rom rom;
  rom.put(kBody, {0x21, 0x00, 0x03, 0x11, 0x00, 0x80,  // LD HL,&0300 : LD DE
                  0x01, 0x40, 0x00, 0xED, 0xB0,        // LD BC,64 : LDIR
                  0x01, 0x82, 0xF7, 0xED, 0x49,        // PPI: port C out
                  0x21, 0x00, 0x04,                    // LD HL,&0400
                  0xC3, 0x00, 0x80});                  // JP &8000
  rom.put(0x0300, {0x06, 0xF5, 0xED, 0x78,             // loop: IN A,(&F5xx)
                   0x1F, 0x30, 0xF9,                   // RRA : JR NC,loop
                   0x7D, 0x32, 0x00, 0xC0,             // LD A,L : LD (&C000),A
                   0x54, 0x5D,                         // LD D,H : LD E,L
                   0x1B, 0x7A, 0xB3, 0x20, 0xFB,       // DEC DE until zero
                   0x23,                               // INC HL
                   0x01, on,   port, 0xED, 0x49,       // OUT (C),on
                   0x0E, off,  0xED, 0x49,             // OUT (C),off
                   0x18, 0xE3});                       // JR loop
  return rom;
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

// A soft-scrolled line takes its addresses from R1 and R9 up to the fetch, so
// a write to one of them already moves the character it comes in.
TEST(FastTierEdge, AScrolledLineFollowsR1AndR9FromTheVeryCharacter) {
  struct Case {
    uint8_t reg, value, flip;
  };
  for (const Case& c : {Case{1, 40, 40 ^ 41}, Case{9, 7, 7 ^ 3}}) {
    SCOPED_TRACE(testing::Message() << "R" << int{c.reg});
    Rom rom;
    rom.put(kBody, {0x01, 0xB8,    0x7F,  // LD BC,&7FB8 (register page)
                    0xED, 0x49,           // OUT (C),C
                    0x3E, 0x30,    0x32, 0x04, 0x68,  // LD A,&30 : LD (&6804),A
                    0x01, c.reg,   0xBC,              // LD BC,&BC00+reg
                    0xED, 0x49,    0x04,              // OUT (C),C : INC B
                    0x3E, c.value,                    // LD A,value
                    0xED, 0x79,                       // loop: OUT (C),A
                    0xEE, c.flip,                     // XOR flip
                    0x16, 0x1D,                       // LD D,29
                    0x15, 0x20,    0xFD,              // DEC D : JR NZ
                    0x00, 0x18,    0xF4});            // NOP : JR loop (127 us)
    expect_same_pictures(rom, 20, /*plus=*/true);
  }
}

// OUT (n),A strobes in the last T-state, when the character is fetched already.
TEST(FastTierEdge, AScrolledCharacterIsFetchedBeforeALateStrobe) {
  Rom rom;
  rom.put(kBody, {0x01, 0xB8, 0x7F,              // LD BC,&7FB8 (register page)
                  0xED, 0x49,                    // OUT (C),C
                  0x3E, 0x30, 0x32, 0x04, 0x68,  // LD A,&30 : LD (&6804),A
                  0x01, 0x01, 0xBC,              // LD BC,&BC01
                  0xED, 0x49,                    // OUT (C),C
                  0x01, 0x28, 0xBD,              // LD BC,&BD28
                  0x3E, 0xBD,                    // LD A,&BD
                  0xD3, 0xBD,                    // loop: OUT (&BD),A (R1 = 189)
                  0x00, 0x00, 0x00, 0x00,        // NOP x4
                  0xED, 0x49,                    // OUT (C),C (R1 = 40)
                  0x16, 0x1B,                    // LD D,27
                  0x15, 0x20, 0xFD,              // DEC D : JR NZ
                  0x18, 0xF1});                  // JR loop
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

// The display moves between two 16K pages, and the program keeps writing to the
// first byte of one: a byte that comes after the beam waits for the next frame,
// also when nothing of that page has been shown in this one yet.
TEST(FastTierEdge, AWriteBehindTheBeamWaitsOnAPageJustMovedTo) {
  Rom rom;
  rom.put(kBody, {0x21, 0x00, 0xC0,        // LD HL,&C000
                  0x01, 0x0C, 0xBC,        // LD BC,&BC0C
                  0xED, 0x49,              // OUT (C),C (R12)
                  0x1E, 0x30,              // LD E,&30
                  0x7B, 0xEE, 0x20, 0x5F,  // flip: LD A,E : XOR &20 : LD E,A
                  0x06, 0xBD, 0xED, 0x79,  // LD B,&BD : OUT (C),A
                  0x16, 0x0B,              // LD D,11
                  0x06, 0x00,              // LD B,0
                  0x34, 0x10, 0xFD,        // INC (HL) : DJNZ
                  0x15, 0x20, 0xFA,        // DEC D : JR NZ
                  0x18, 0xEC});            // JR flip
  expect_same_pictures(rom, 200);
  expect_same_pictures(rom, 200, /*plus=*/true);
}

// Fast hands the rest of the frame to the per-cycle board when the tape starts
// to run or the Multiface pages in. The char on the beam is painted once.
TEST(FastTierEdge, AMotorSwitchedOnMidPictureShiftsNothing) {
  const Rom rom = mid_picture_switch(0xF6, 0x10, 0x00);
  for (const bool plus : {false, true}) {
    expect_same_pictures(rom, 60, plus, [](subcycle::Machine& m) {
      m.tape_out_capture(true, /*source_rdata=*/false);
    });
  }
}

// So it is where a frame reaches its length bound with the beam in the picture:
// with lines of 241 us that is 165 lines after the VSYNC.
TEST(FastTierEdge, AFrameCutOffMidPictureShiftsNothing) {
  Rom rom;
  rom.put(kBody, {0x01, 0x00, 0xBC, 0xED, 0x49,  // R0
                  0x01, 0xF0, 0xBD, 0xED, 0x49,  // = 240
                  0x01, 0x01, 0xBC, 0xED, 0x49,  // R1
                  0x01, 0xC8, 0xBD, 0xED, 0x49,  // = 200
                  0x21, 0x00, 0xC0,              // LD HL,&C000
                  0x34, 0x23,                    // loop: INC (HL) : INC HL
                  0x7C, 0xF6, 0xC0, 0x67,        // LD A,H : OR &C0 : LD H,A
                  0x18, 0xF8});                  // JR loop
  expect_same_pictures(rom, 30);
}

// The bound falls elsewhere in a character with every line length, also between
// the fetch of its first byte and its paint.
TEST(FastTierEdge, AFrameCutOffWithinACharacterPaintsItWhole) {
  struct Machine {
    bool plus;
    uint8_t scroll;  // &6804
  };
  for (const Machine& on :
       {Machine{false, 0}, Machine{true, 0}, Machine{true, 0x30}}) {
    for (const uint8_t r0 : {180, 183, 189, 195, 201, 210, 225, 252}) {
      SCOPED_TRACE(testing::Message() << "plus " << on.plus << ", scroll "
                                      << int{on.scroll} << ", R0 " << int{r0});
      Rom rom;
      rom.put(kBody, {0x01, 0x00, 0xBC, 0xED, 0x49,    // R0
                      0x01, r0,   0xBD, 0xED, 0x49,    // = r0
                      0x01, 0x01, 0xBC, 0xED, 0x49,    // R1
                      0x01, 0xC8, 0xBD, 0xED, 0x49});  // = 200
      if (on.plus) {
        rom.put(kBody + 20, {0x01, 0xB8, 0x7F,  // LD BC,&7FB8
                             0xED, 0x49,        // OUT (C),C (page)
                             0x3E, on.scroll,   // LD A,scroll
                             0x32, 0x04, 0x68,  // LD (&6804),A
                             0x18, 0xFE});      // JR $
      } else {
        rom.put(kBody + 20, {0x18, 0xFE});  // JR $
      }
      Side fast, wake;
      fast.start(rom, Tier::Fast, on.plus);
      wake.start(rom, Tier::Wake, on.plus);
      if (HasFatalFailure()) return;
      for (int f = 0; f < 16; ++f) {
        fast.frame();
        wake.frame();
        // The last frame a VSYNC ends may end some characters later on Fast,
        // and so does the first one cut off: another last character.
        if (f < 8) continue;
        ASSERT_TRUE(same_picture(fast, wake)) << "frame " << f;
      }
      EXPECT_GT(fast.m.fast_frames_run(), 0U);
    }
  }
}

TEST(FastTierEdge, AMultifacePagedInMidPictureShiftsNothing) {
  static const std::vector<uint8_t> cartridge(0x2000, 0);
  const Rom rom = mid_picture_switch(0xFE, 0xE8, 0xEA);
  for (const bool plus : {false, true}) {
    expect_same_pictures(rom, 60, plus, [](subcycle::Machine& m) {
      m.attach_mf2_rom(cartridge.data(), cartridge.size());
      m.set_mf2(true);
    });
  }
}
