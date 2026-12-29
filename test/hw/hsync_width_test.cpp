/* hsync_width_test.cpp — what the CRTC's syncs do to the picture on a whole
 * 6128: the length of HSYNC (R3), and a VSYNC that comes early or never. The
 * monitor sees the Gate Array's sync, which begins two characters into HSYNC
 * and lasts at most four, and the Gate Array takes a new screen mode where that
 * sync ends. See docs/hardware/video-device.md and gate-array-device.md. */

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <initializer_list>
#include <vector>

#include "subcycle/machine.h"

namespace {

using Tier = subcycle::Machine::RunTier;

// A system ROM that sets the CRTC and three inks, fills the screen and runs
// `body` with interrupts off.
std::vector<uint8_t> make_rom(uint8_t r3, std::initializer_list<uint8_t> body) {
  std::vector<uint8_t> rom;
  auto emit = [&](std::initializer_list<uint8_t> b) {
    rom.insert(rom.end(), b);
  };
  auto out = [&](uint8_t port, uint8_t val) {
    emit({0x01, val, port, 0xED, 0x49});  // LD BC,port:val / OUT (C),C
  };
  emit({0xF3});  // DI
  const std::array<uint8_t, 14> crtc = {63, 40, 46, r3, 38, 0,    25,
                                        30, 0,  7,  0,  0,  0x30, 0};
  for (uint8_t i = 0; i < crtc.size(); ++i) {
    out(0xBC, i);
    out(0xBD, crtc[i]);
  }
  for (uint8_t pen = 0; pen < 16; ++pen) {
    out(0x7F, pen);
    out(0x7F, static_cast<uint8_t>(0x40 | (pen + 4)));
  }
  out(0x7F, 0x10);  // the border, bright white
  out(0x7F, 0x4B);
  out(0x7F, 0x89);         // mode 1, the upper ROM out
  emit({0x21, 0x00, 0xC0,  // LD HL,&C000
        0x7D, 0xAC, 0x77, 0x23, 0x7C, 0xB7, 0x20, 0xF8});  // fill to &FFFF
  emit(body);
  rom.resize(0x8000, 0x00);
  return rom;
}

struct Screen {
  std::vector<uint8_t> rom;
  subcycle::Machine m;
  std::vector<uint8_t> fb = std::vector<uint8_t>(
      static_cast<size_t>(subcycle::kFbWidth) * subcycle::kFbHeight * 3, 0);

  Screen(uint8_t r3, std::initializer_list<uint8_t> body, Tier tier)
      : rom(make_rom(r3, body)) {
    EXPECT_TRUE(m.build(rom.data(), rom.size()));
    m.attach_framebuffer(fb.data(), subcycle::kFbWidth, subcycle::kFbHeight);
    m.set_run_tier(tier);
  }
  void frames(int n) {
    for (int i = 0; i < n; ++i) m.run_frame();
  }
  const uint8_t* line(int y) const {
    return fb.data() + (static_cast<size_t>(y) * subcycle::kFbWidth * 3);
  }
  // Where the first pixel that is not border stands on a line of the picture.
  int left_edge() const {
    const uint8_t* p = line(140);
    for (int x = 0; x < subcycle::kFbWidth; ++x)
      if (p[x * 3] != 0xFF || p[(x * 3) + 1] != 0xFF || p[(x * 3) + 2] != 0xFF)
        return x;
    return -1;
  }
};

const std::initializer_list<uint8_t> kStop = {0x18, 0xFE};  // JR $

}  // namespace

// ACCC 14.4: from six characters up the picture does not move.
TEST(HsyncWidth, ThePictureStaysWhereItIsFromSixCharactersUp) {
  for (const Tier tier : {Tier::Wake, Tier::Fast}) {
    Screen standard(0x8E, kStop, tier);
    standard.frames(8);
    const int left = standard.left_edge();
    ASSERT_GT(left, 0);
    for (uint8_t width = 6; width < 14; ++width) {
      Screen s(static_cast<uint8_t>(0x80 | width), kStop, tier);
      s.frames(8);
      EXPECT_TRUE(s.fb == standard.fb) << static_cast<int>(width);
    }
    // One of fifteen reaches into the picture's first cell, and is black there.
    Screen wide(0x8F, kStop, tier);
    wide.frames(8);
    EXPECT_EQ(wide.line(140)[0], 0);
    EXPECT_EQ(wide.line(140)[16 * 3], 0xFF);
    // Each character below six moves it right by half of one; the canvas has
    // whole ones only.
    for (const uint8_t width : {5, 4, 3, 2}) {
      Screen s(static_cast<uint8_t>(0x80 | width), kStop, tier);
      s.frames(8);
      EXPECT_EQ(s.left_edge(), left + ((6 - width) / 2 * 16))
          << static_cast<int>(width);
    }
  }
}

// R4 = 31, R7 = 28: 256 lines, so the beam never reaches the canvas's last
// ones. They are black, not what a longer frame left there.
TEST(HsyncWidth, LinesBelowAShortFrameAreBlack) {
  const std::initializer_list<uint8_t> body = {
      0x01, 0x04, 0xBC, 0xED, 0x49,  // LD BC,&BC04 / OUT (C),C
      0x01, 0x1F, 0xBD, 0xED, 0x49,  // LD BC,&BD1F / OUT (C),C
      0x01, 0x07, 0xBC, 0xED, 0x49,  // LD BC,&BC07 / OUT (C),C
      0x01, 0x1C, 0xBD, 0xED, 0x49,  // LD BC,&BD1C / OUT (C),C
      0x18, 0xFE,                    // JR $
  };
  std::vector<uint8_t> wake;
  for (const Tier tier : {Tier::Wake, Tier::Fast}) {
    Screen s(0x8E, body, tier);
    s.frames(5);
    ASSERT_EQ(s.line(271)[0], 0xFF) << "the border of the standard frame";
    s.frames(25);
    EXPECT_EQ(s.line(210)[0], 0xFF);
    for (int x = 0; x < subcycle::kFbWidth * 3; ++x)
      ASSERT_EQ(s.line(271)[x], 0) << x;
    if (wake.empty())
      wake = s.fb;
    else
      EXPECT_TRUE(wake == s.fb) << "both tiers alike";
  }
}

// R7 = 127 is never met. The monitor runs free then, and the picture rolls, but
// what the program draws still shows.
TEST(HsyncWidth, ThePictureLivesOnWithoutVsync) {
  const std::initializer_list<uint8_t> body = {
      0x01, 0x07, 0xBC, 0xED, 0x49,  // LD BC,&BC07 / OUT (C),C
      0x01, 0x7F, 0xBD, 0xED, 0x49,  // LD BC,&BD7F / OUT (C),C
      0x01, 0x00, 0x40,              // LD BC,&4000
      0x0B, 0x78, 0xB1, 0x20, 0xFB,  // DEC BC / LD A,B / OR C / JR NZ
      0x01, 0x10, 0x7F, 0xED, 0x49,  // LD BC,&7F10 / OUT (C),C
      0x01, 0x4C, 0x7F, 0xED, 0x49,  // LD BC,&7F4C / OUT (C),C  bright red
      0x18, 0xFE,                    // JR $
  };
  for (const Tier tier : {Tier::Wake, Tier::Fast}) {
    Screen s(0x8E, body, tier);
    s.frames(40);
    int white = 0;
    int red = 0;
    for (int y = 0; y < subcycle::kFbHeight; ++y) {
      const uint8_t* p = s.line(y);
      if (p[0] == 0xFF && p[1] == 0xFF) ++white;
      if (p[0] == 0xFF && p[1] == 0) ++red;
    }
    EXPECT_EQ(white, 0);
    EXPECT_GT(red, 200);
  }
}

// Mode and border writes that drift through the line, HSYNC included, land on
// the same pixels in the Fast tier as cycle by cycle.
TEST(HsyncWidth, ModeWritesLandAlikeInBothTiers) {
  const std::initializer_list<uint8_t> body = {
      0x1E, 0x00,        // LD E,0
      0x1C,              // loop: INC E
      0x7B, 0xE6, 0x03,  // LD A,E / AND 3
      0xF6, 0x88,        // OR &88
      0x06, 0x7F,        // LD B,&7F
      0xED, 0x79,        // OUT (C),A
      0x7B, 0xE6, 0x1F,  // LD A,E / AND &1F
      0xF6, 0x40,        // OR &40
      0xED, 0x79,        // OUT (C),A
      0x06, 0x02,        // LD B,2
      0x10, 0xFE,        // DJNZ $
      0x18, 0xE9,        // JR loop
  };
  // The loop takes 33 µs, so its writes meet every character of a line.
  for (const uint8_t r3 : {0x81, 0x82, 0x84, 0x85, 0x86, 0x87, 0x8E, 0x8F}) {
    SCOPED_TRACE(static_cast<int>(r3));
    Screen fast(r3, body, Tier::Fast);
    Screen wake(r3, body, Tier::Wake);
    for (int f = 0; f < 12; ++f) {
      fast.frames(1);
      wake.frames(1);
      ASSERT_TRUE(fast.fb == wake.fb) << "frame " << f;
    }
    EXPECT_GT(fast.m.fast_frames_run(), 0u);
  }
}
