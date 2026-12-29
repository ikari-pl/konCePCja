/* crtc_rules_test.cpp — what each CRTC type does at the edges of its counters:
 * the vertical adjust, the row's address latch, HSYNC on short lines, the
 * border latches, R7 written during its row, and the Plus's register reads and
 * line comparators. The section numbers are those of Longshot's Amstrad CPC
 * CRTC Compendium (ACCC) 1.11. See docs/hardware/crtc-device.md §7. */

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <initializer_list>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "hw/asic.h"
#include "hw/board.h"
#include "hw/crtc.h"

namespace {

using Regs = std::array<uint8_t, 10>;
constexpr Regs kStandard = {63, 40, 46, 0x8E, 38, 0, 25, 30, 0, 7};

struct Line {
  uint16_t ma;  // of the first character
  uint8_t ra;
  uint8_t vcc;
  int shown;  // characters with the display on
  bool vsync;
};

// A CRTC driven a character at a time through the Fast tier's entry points.
struct Chip {
  std::vector<uint8_t> mem = std::vector<uint8_t>(crtc_state_size());
  Device dev = crtc_init(mem.data());

  explicit Chip(uint8_t type, const Regs& regs = kStandard) {
    crtc_set_type(&dev, type);
    dev.reset(dev.self);
    for (uint8_t i = 0; i < 10; ++i) crtc_poke_reg(&dev, i, regs[i]);
  }
  CrtcRegs peek() const {
    CrtcRegs r{};
    crtc_peek(&dev, &r);
    return r;
  }
  CrtcCharView step() {
    CrtcCharView v{};
    crtc_advance_view(&dev, 1, &v);
    return v;
  }
  void run(int chars) {
    for (int i = 0; i < chars; ++i) step();
  }
  // To the character before which HCC, RA and VCC are these.
  bool run_to(int vcc, int ra, int hcc) {
    for (int i = 0; i < 100000; ++i) {
      step();
      const CrtcRegs r = peek();
      if (r.vcc == vcc && r.ra == ra && r.hcc == hcc) return true;
    }
    return false;
  }
  void write(uint8_t reg, uint8_t val) {
    crtc_fast_io_write(&dev, 0xBC00, reg);
    crtc_fast_io_write(&dev, 0xBD00, val);
  }
  uint8_t read(uint8_t reg, uint16_t port = 0xBF00) {
    crtc_fast_io_write(&dev, 0xBC00, reg);
    uint8_t v = 0xFF;
    crtc_fast_io_read(&dev, port, &v);
    return v;
  }
  Line line() {
    const CrtcRegs r = peek();
    Line l{0, r.ra, r.vcc, 0, false};
    for (int i = 0; i <= r.reg[0]; ++i) {
      const CrtcCharView v = step();
      if (i == 0) l.ma = v.ma;
      if (v.levels & CRTC_LVL_DISPEN) ++l.shown;
      if (i == 0 && (v.levels & CRTC_LVL_VSYNC)) l.vsync = true;
    }
    return l;
  }
  std::vector<Line> frame(int lines) {
    std::vector<Line> f;
    f.reserve(lines);
    for (int i = 0; i < lines; ++i) f.push_back(line());
    return f;
  }
};

}  // namespace

// ACCC 11.2.1, its own example: R4 = 10, R5 = 16, R9 = 3, R1 = 40.
TEST(CrtcRules, TheVerticalAdjustGoesOnCounting) {
  const Regs regs = {63, 40, 46, 0x8E, 10, 16, 25, 30, 0, 3};
  for (int type = 0; type <= 3; ++type) {
    SCOPED_TRACE(type);
    Chip c(static_cast<uint8_t>(type), regs);
    const auto f = c.frame(61);
    EXPECT_EQ(f[43].vcc, 10);
    EXPECT_EQ(f[43].ra, 3);
    for (int i = 0; i < 16; ++i) {
      SCOPED_TRACE(i);
      const Line& l = f[44 + i];
      if (type == 1 || type == 2) {  // whole rows go by
        EXPECT_EQ(l.vcc, 11 + (i / 4));
        EXPECT_EQ(l.ra, i % 4);
        EXPECT_EQ(l.ma, (11 + (i / 4)) * 40);
      } else {
        EXPECT_EQ(l.vcc, type == 0 ? 11 : 10);
        EXPECT_EQ(l.ra, i);
        EXPECT_EQ(l.ma, type == 0 && i > 3 ? 12 * 40 : 11 * 40);
      }
    }
    EXPECT_EQ(f[60].vcc, 0) << "the next frame";
    EXPECT_EQ(f[60].ra, 0);
  }
}

// ACCC 11.5: a VSYNC can start on a row of the adjust, but not on type 3.
TEST(CrtcRules, AVsyncCanStartInTheVerticalAdjust) {
  const Regs regs = {63, 40, 46, 0x8E, 10, 16, 25, 11, 0, 3};
  for (int type = 0; type <= 3; ++type) {
    Chip c(static_cast<uint8_t>(type), regs);
    const auto f = c.frame(60);
    EXPECT_EQ(f[45].vsync, type != 3) << type;
  }
}

// ACCC 17.1: the next row's address is taken as C0 meets R1, so a line that
// ends before shows the same row again.
TEST(CrtcRules, ALineShorterThanR1RepeatsTheRow) {
  const Regs regs = {40, 50, 30, 0x86, 38, 0, 25, 30, 0, 7};
  for (int type = 0; type <= 3; ++type) {
    Chip c(static_cast<uint8_t>(type), regs);
    const auto f = c.frame(24);
    EXPECT_EQ(f[8].vcc, 1);
    EXPECT_EQ(f[8].ma, f[0].ma) << type;
    EXPECT_EQ(f[16].ma, f[0].ma) << type;
    EXPECT_EQ(f[8].shown, 41) << "and no border comes";
  }
}

// ACCC 17.1: R1 changed on a row's last line, after the display ended, comes
// too late for the row that follows.
TEST(CrtcRules, R1WrittenAfterTheDisplayEndsLeavesTheNextRowsAddress) {
  Chip c(0);
  ASSERT_TRUE(c.run_to(2, 7, 45));
  const auto base = static_cast<uint16_t>(c.peek().ma - 44);
  c.write(1, 20);
  c.run(19);
  EXPECT_EQ(c.step().ma, base + 40);
}

// ACCC 15.3.1: R2 is not looked at while HSYNC runs.
TEST(CrtcRules, AnHsyncLongerThanTheLineStillEnds) {
  const Regs regs = {9, 5, 5, 0x8E, 38, 0, 25, 30, 0, 7};
  for (int type = 0; type <= 3; ++type) {
    Chip c(static_cast<uint8_t>(type), regs);
    std::vector<int> runs;
    int run = 0;
    for (int i = 0; i < 200; ++i) {
      if (c.step().levels & CRTC_LVL_HSYNC) {
        ++run;
      } else if (run != 0) {
        runs.push_back(run);
        run = 0;
      }
    }
    ASSERT_GE(runs.size(), 5u) << type;
    EXPECT_TRUE(std::all_of(runs.begin(), runs.end(), [](int r) {
      return r == 14;
    })) << type;
  }
}

// ACCC 15.3: where HSYNC would end exactly on R2 the types differ. Here a line
// is as long as HSYNC.
TEST(CrtcRules, AnHsyncThatEndsOnR2) {
  const Regs regs = {13, 5, 5, 0x8E, 38, 0, 25, 30, 0, 7};
  auto low_chars = [&](uint8_t type) {
    Chip c(type, regs);
    c.run(5);  // to R2
    int low = 0;
    for (int i = 0; i < 280; ++i)
      if (!(c.step().levels & CRTC_LVL_HSYNC)) ++low;
    return low;
  };
  EXPECT_EQ(low_chars(0), 140) << "it ends, and the next line's R2 starts one";
  EXPECT_EQ(low_chars(3), 0) << "the next one follows without a gap";
  // The counter runs on through 15 and 0 to R3 again: 14 + 2 + 14 characters,
  // then low until R2.
  for (const uint8_t type : {uint8_t{1}, uint8_t{2}}) {
    Chip c(type, regs);
    c.run(5);
    int high = 0;
    while (high < 100 && (c.step().levels & CRTC_LVL_HSYNC)) ++high;
    EXPECT_EQ(high, 30) << static_cast<int>(type);
  }
}

// ACCC 14.5: the HSYNC width counter is compared for equality, so an R3 written
// below it lets it run on through 15 and 0.
TEST(CrtcRules, R3WrittenDuringHsync) {
  auto length = [](int type, uint8_t r3l, int at) {
    Chip c(static_cast<uint8_t>(type));
    EXPECT_TRUE(c.run_to(3, 1, 46));
    c.run(at + 1);  // the count is `at`
    c.write(3, static_cast<uint8_t>(0x80 | r3l));
    int n = at + 1;
    while (n < 60 && (c.step().levels & CRTC_LVL_HSYNC)) ++n;
    return n;
  };
  for (int type = 0; type <= 3; ++type) {
    SCOPED_TRACE(type);
    EXPECT_EQ(length(type, 2, 6), 18);
    EXPECT_EQ(length(type, 10, 6), 10);
    EXPECT_EQ(length(type, 0, 6), type == 1 ? 7 : 16)
        << "only type 1 takes 0 for a stop";
    // Written with the count it has: it stops on types 0-2 (ACCC 14.5.4).
    EXPECT_EQ(length(type, 6, 6), type == 3 ? 22 : 7);
  }
}

// ACCC 11.3: so is the counter of the vertical adjust, but not on type 3.
TEST(CrtcRules, R5WrittenDuringTheAdjust) {
  const Regs regs = {63, 40, 46, 0x8E, 10, 8, 8, 9, 0, 7};
  auto lines = [&](int type, uint8_t r5) {
    Chip c(static_cast<uint8_t>(type), regs);
    c.frame(88 + 4);  // the adjust's fifth line is on
    c.write(5, r5);
    int n = 4;
    while (n < 80 && c.peek().scanline != 0) {
      c.line();
      ++n;
    }
    return n;
  };
  for (int type = 0; type <= 3; ++type) {
    SCOPED_TRACE(type);
    EXPECT_EQ(lines(type, 6), 6);
    EXPECT_EQ(lines(type, 2), type == 3 ? 5 : 34);
  }
}

// ACCC 11.3.2: type 1 with R5 = 0 written there stays in the adjust. R4 still
// restarts the frame, and R5 ends the adjust once it is met again.
TEST(CrtcRules, Type1StaysInTheAdjustWhenR5BecomesZero) {
  Chip c(1, {63, 40, 46, 0x8E, 10, 8, 8, 9, 0, 7});
  c.frame(88 + 4);
  c.write(5, 0);
  c.frame(100);
  EXPECT_EQ(c.peek().vcc, 11 + 13);
  c.write(4, 25);
  ASSERT_TRUE(c.run_to(25, 7, 63));
  c.step();
  EXPECT_EQ(c.peek().vcc, 0);
  // Any line will do for the end now.
  c.write(5, static_cast<uint8_t>((c.peek().vta + 3) & 31));
  c.frame(2);
  EXPECT_NE(c.peek().scanline, 0);
  c.line();
  EXPECT_EQ(c.peek().scanline, 0);
}

// ACCC 15.6, its own three settings of type 2 and one that works.
TEST(CrtcRules, Type2WithHsyncAtTheLinesStart) {
  struct Case {
    uint8_t r2;
    uint8_t r3;
    bool shown;
    bool vsync;
    bool frames;  // C4 goes back to 0 after R4
  };
  for (const Case& k :
       {Case{50, 0x8D, true, true, true}, Case{50, 0x8E, true, false, true},
        Case{50, 0x8F, false, false, false},
        Case{0, 0x86, false, true, false}}) {
    SCOPED_TRACE(::testing::Message() << int{k.r2} << " " << int{k.r3});
    Regs regs = kStandard;
    regs[2] = k.r2;
    regs[3] = k.r3;
    for (int type = 0; type <= 3; ++type) {
      Chip c(static_cast<uint8_t>(type), regs);
      c.frame(312);
      int shown = 0;
      int vsyncs = 0;
      int last_row = 0;
      for (const Line& l : c.frame(1200)) {
        shown += l.shown;
        vsyncs += l.vsync ? 1 : 0;
        last_row = std::max<int>(last_row, l.vcc);
      }
      const bool ok = type != 2;
      EXPECT_EQ(shown > 0, ok || k.shown) << type;
      EXPECT_EQ(vsyncs > 0, ok || k.vsync) << type;
      EXPECT_EQ(last_row == 38, ok || k.frames) << type;
    }
  }
}

// ACCC 16.4.3: R7 written in HSYNC, or in the character after it, starts a
// VSYNC on type 2 that the pin never shows and that holds off any other for
// its sixteen lines.
TEST(CrtcRules, Type2CountsAGhostVsync) {
  for (int hcc = 44; hcc < 63; ++hcc) {
    SCOPED_TRACE(hcc);
    Chip c(2);
    ASSERT_TRUE(c.run_to(5, 2, hcc));
    c.step();  // the write comes in character `hcc`
    c.write(7, 5);
    const bool ghost = hcc >= 46 && hcc <= 46 + 14;
    ASSERT_EQ(c.peek().vsync != 0, !ghost);
    if (!ghost) continue;
    ASSERT_TRUE(c.run_to(6, 0, 10));
    c.write(7, 6);
    EXPECT_FALSE(c.peek().vsync) << "the ghost is still counted";
    ASSERT_TRUE(c.run_to(7, 3, 10));
    c.write(7, 7);
    EXPECT_TRUE(c.peek().vsync) << "and is over";
  }
}

// ACCC 12.4.1: type 2 recognises the frame's last line as it starts, or as R4
// or R9 make it one, and does not take that back.
TEST(CrtcRules, Type2LatchesTheLastLine) {
  auto row_after = [](Chip& c) {
    c.run(64 - c.peek().hcc);
    return static_cast<int>(c.peek().vcc);
  };
  for (int type = 1; type <= 2; ++type) {
    SCOPED_TRACE(type);
    Chip raised(static_cast<uint8_t>(type));
    ASSERT_TRUE(raised.run_to(38, 7, 20));
    raised.write(4, 45);
    EXPECT_EQ(row_after(raised), type == 2 ? 0 : 39);

    Chip in_sync(static_cast<uint8_t>(type));
    ASSERT_TRUE(in_sync.run_to(20, 7, 50));
    in_sync.write(4, 20);
    EXPECT_EQ(row_after(in_sync), type == 2 ? 21 : 0);

    Chip lowered(static_cast<uint8_t>(type));
    ASSERT_TRUE(lowered.run_to(20, 7, 20));
    lowered.write(4, 20);
    EXPECT_EQ(row_after(lowered), 0);
  }
}

// ACCC 17.4.3 and 20.3.3: type 2 takes R12/R13 where the display of the
// frame's last line ends, and not at all in a line that never meets R1.
TEST(CrtcRules, Type2TakesTheStartAddressAtR1) {
  for (int type = 0; type <= 3; ++type) {
    SCOPED_TRACE(type);
    for (const int hcc : {20, 55}) {
      Chip c(static_cast<uint8_t>(type));
      ASSERT_TRUE(c.run_to(38, 7, hcc));
      c.write(12, 0x10);
      c.run(64 - hcc);
      const bool late = type == 2 && hcc > 40;
      EXPECT_EQ(c.line().ma, late ? 0 : 0x1000) << hcc;
      ASSERT_TRUE(c.run_to(38, 7, 63));
      c.step();
      EXPECT_EQ(c.line().ma, 0x1000) << "a frame later";
    }
    // The adjust's last line is the frame's.
    Chip adj(static_cast<uint8_t>(type), {63, 40, 46, 0x8E, 5, 3, 4, 9, 0, 7});
    adj.frame(48 + 2);
    adj.run(20);
    adj.write(12, 0x10);
    adj.run(44);
    EXPECT_EQ(adj.line().ma, 0x1000);
  }
  // Also when R5 = 0, written in the adjust, is met by the count's wrap.
  for (int const type : {0, 2}) {
    Chip wrap(static_cast<uint8_t>(type), {63, 40, 46, 0x8E, 5, 3, 4, 9, 0, 7});
    wrap.frame(48 + 2);
    wrap.write(5, 0);
    wrap.frame(29);
    wrap.run(20);
    wrap.write(12, 0x10);
    wrap.run(44);
    ASSERT_EQ(wrap.peek().scanline, 0) << "the adjust's 32nd line was the last";
    EXPECT_EQ(wrap.line().ma, 0x1000) << type;
  }
  Chip wide(2, {63, 70, 46, 0x8E, 5, 0, 4, 9, 0, 7});
  wide.write(12, 0x10);
  EXPECT_EQ(wide.frame((48 * 2) + 1).back().ma, 0);
}

// The same in the last line of an adjust, for a state that says no more than
// the counters: a snapshot's header, and a chip whose type is changed there.
TEST(CrtcRules, AStateFromTheAdjustsLastLineStartsTheNextFrameRight) {
  const Regs regs = {63, 40, 46, 0x8E, 38, 8, 25, 30, 0, 7};
  for (int const vta : {3, 7}) {
    for (int const hcc : {20, 50}) {
      SCOPED_TRACE(::testing::Message() << vta << " " << hcc);
      Chip a(2, regs);
      a.write(12, 0x30);
      a.frame(320 + 312 + vta);
      a.run(hcc);
      const CrtcRegs r = a.peek();
      ASSERT_EQ(r.in_vta, 1);
      ASSERT_EQ(r.vta, vta);
      Chip header(2, regs);
      Chip changed(1, regs);
      for (Chip* chip : {&header, &changed}) {
        chip->write(12, 0x30);
        crtc_restore_v3(&chip->dev, r.ma, r.scanline,
                        static_cast<uint8_t>(r.hcc), r.vcc, r.ra, r.hsw, r.vsw,
                        static_cast<uint8_t>(r.vsync | (r.hsync << 1) | 0x80),
                        r.vta);
      }
      crtc_set_type(&changed.dev, 2);
      // Up to the next frame's first row.
      a.run((64 * (8 - vta)) - hcc);
      header.run((64 * (8 - vta)) - hcc);
      changed.run((64 * (8 - vta)) - hcc);
      ASSERT_EQ(a.peek().scanline, 0);
      for (int i = 0; i < 64 * 40; ++i) {
        const uint16_t ma = a.step().ma;
        ASSERT_EQ(ma, header.step().ma) << i;
        ASSERT_EQ(ma, changed.step().ma) << i;
      }
    }
  }
}

// A snapshot's header gives the counters, not the row's address: the rest of
// the frame is still fetched from where the counters say.
TEST(CrtcRules, ARestoredHeaderGoesOnInTheSameRow) {
  for (int type = 0; type <= 3; ++type) {
    for (const auto& [row, hcc] :
         {std::pair{7, 20}, std::pair{7, 50}, std::pair{30, 10}}) {
      SCOPED_TRACE(::testing::Message() << type << " " << row << " " << hcc);
      Chip a(static_cast<uint8_t>(type));
      a.write(12, 0x30);
      a.frame(312);
      ASSERT_TRUE(a.run_to(row, 7, hcc));
      const CrtcRegs r = a.peek();
      Chip b(static_cast<uint8_t>(type));
      b.write(12, 0x30);
      crtc_restore_v3(&b.dev, r.ma, r.scanline, static_cast<uint8_t>(r.hcc),
                      r.vcc, r.ra, r.hsw, r.vsw,
                      static_cast<uint8_t>(r.vsync | (r.hsync << 1)), r.vta);
      for (int i = 0; i < 64 * 40; ++i)
        ASSERT_EQ(a.step().ma, b.step().ma) << i;
    }
  }
}

// An adjust longer than a row: the ASIC shows one row throughout, type 0 goes
// on to the next row's address without counting a row.
TEST(CrtcRules, ARestoredHeaderStaysInTheRowOfALongAdjust) {
  const Regs regs = {63, 40, 46, 0x8E, 37, 12, 39, 30, 0, 7};
  for (int const type : {0, 3}) {
    for (int const vta : {3, 7, 8}) {
      for (int const hcc : {20, 50}) {
        SCOPED_TRACE(::testing::Message() << type << " " << vta << " " << hcc);
        Chip a(static_cast<uint8_t>(type), regs);
        a.write(12, 0x30);
        a.frame(316 + 304 + vta);
        a.run(hcc);
        const CrtcRegs r = a.peek();
        ASSERT_EQ(r.in_vta, 1);
        ASSERT_EQ(r.vta, vta);
        Chip b(static_cast<uint8_t>(type), regs);
        b.write(12, 0x30);
        crtc_restore_v3(&b.dev, r.ma, r.scanline, static_cast<uint8_t>(r.hcc),
                        r.vcc, r.ra, r.hsw, r.vsw,
                        static_cast<uint8_t>(r.vsync | (r.hsync << 1) | 0x80),
                        r.vta);
        for (int i = 0; i < 64 * 40; ++i)
          ASSERT_EQ(a.step().ma, b.step().ma) << i;
      }
    }
  }
}

// ACCC 17.1 and 18.2: the border is latched at R1 and R6, and only a new line
// or a new frame takes it away.
TEST(CrtcRules, TheBorderStaysOnceItHasBegun) {
  for (int type = 0; type <= 3; ++type) {
    SCOPED_TRACE(type);
    Chip c(static_cast<uint8_t>(type));
    ASSERT_TRUE(c.run_to(5, 2, 45));
    c.write(1, 60);
    EXPECT_FALSE(c.step().levels & CRTC_LVL_DISPEN) << "R1 raised past C0";
    c.write(1, 40);
    ASSERT_TRUE(c.run_to(5, 3, 20));
    c.write(1, 10);
    EXPECT_TRUE(c.step().levels & CRTC_LVL_DISPEN) << "R1 lowered below C0";
    c.write(1, 40);

    ASSERT_TRUE(c.run_to(5, 5, 20));
    c.write(6, 5);
    EXPECT_EQ((c.step().levels & CRTC_LVL_DISPEN) != 0, type == 3)
        << "the ASIC looks at R6 as a line starts, the others at once";
    ASSERT_TRUE(c.run_to(5, 6, 20));
    EXPECT_FALSE(c.step().levels & CRTC_LVL_DISPEN);
    c.write(6, 25);
    ASSERT_TRUE(c.run_to(8, 0, 20));
    EXPECT_FALSE(c.step().levels & CRTC_LVL_DISPEN) << "until the frame ends";
    ASSERT_TRUE(c.run_to(0, 0, 20));
    EXPECT_TRUE(c.step().levels & CRTC_LVL_DISPEN);

    // R6 lowered below C4 is never met.
    ASSERT_TRUE(c.run_to(9, 0, 20));
    c.write(6, 3);
    ASSERT_TRUE(c.run_to(30, 0, 20));
    EXPECT_TRUE(c.step().levels & CRTC_LVL_DISPEN);
  }
}

// ACCC 18.2.3: with R6 = 0 type 1 shows only border, on any row, and only for
// as long as R6 is 0.
TEST(CrtcRules, Type1ShowsNothingWhileR6IsZero) {
  Chip c(1);
  ASSERT_TRUE(c.run_to(5, 2, 20));
  c.write(6, 0);
  EXPECT_FALSE(c.step().levels & CRTC_LVL_DISPEN);
  c.write(6, 25);
  EXPECT_TRUE(c.step().levels & CRTC_LVL_DISPEN);
}

// ACCC 10.3.4: the ASIC's raster counter cannot run past R9.
TEST(CrtcRules, R9LoweredBelowTheRaster) {
  for (int type = 0; type <= 3; ++type) {
    Chip c(static_cast<uint8_t>(type));
    ASSERT_TRUE(c.run_to(2, 5, 20));
    c.write(9, 2);
    c.run(64);
    EXPECT_EQ(c.peek().ra, type == 3 ? 0 : 6) << type;
    EXPECT_EQ(c.peek().vcc, type == 3 ? 3 : 2) << type;
  }
}

// ACCC 16.4: R7 written with the row on show.
TEST(CrtcRules, R7WrittenDuringItsRow) {
  // The lines on which VSYNC is high as they start, after the write.
  auto lines_high = [](Chip& c) {
    c.run(64 - c.peek().hcc);
    int n = 0;
    while (n < 40 && c.line().vsync) ++n;
    return n;
  };
  for (int type = 0; type <= 3; ++type) {
    SCOPED_TRACE(type);
    Chip c(static_cast<uint8_t>(type));
    ASSERT_TRUE(c.run_to(5, 2, 30));
    c.write(7, 5);
    EXPECT_EQ(c.peek().vsync != 0, type != 3);
    // R3 asks for 8 lines on types 0 and 3; types 1 and 2 have 16. The line of
    // the write counts on them, not on type 0.
    EXPECT_EQ(lines_high(c), type == 0 ? 8 : (type == 3 ? 0 : 15));
  }
  // In a line's first two characters type 0 takes the match, but starts none.
  Chip early(0);
  ASSERT_TRUE(early.run_to(5, 2, 2));
  early.write(7, 5);
  EXPECT_FALSE(early.peek().vsync);
  EXPECT_EQ(lines_high(early), 0);
  // In the last character before the row, every type still makes it.
  for (int type = 0; type <= 3; ++type) {
    Chip c(static_cast<uint8_t>(type));
    ASSERT_TRUE(c.run_to(5, 0, 0));
    c.write(7, 5);
    EXPECT_TRUE(c.peek().vsync) << type;
    EXPECT_EQ(c.line().vsync, true) << type;
  }
}

// ACCC 21.2.3: the ASIC decodes three bits of the register number, and R10 and
// R11 read as status registers, on both read ports.
TEST(CrtcRules, ThePlusReadsItsRegistersThroughAMirror) {
  Chip c(3);
  c.write(12, 0x2C);
  c.write(13, 0x34);
  c.write(14, 0x15);
  c.write(15, 0x67);
  for (const uint16_t port : {uint16_t{0xBE00}, uint16_t{0xBF00}}) {
    for (int base = 0; base < 32; base += 8) {
      SCOPED_TRACE(base);
      auto rd = [&](int i) {
        return c.read(static_cast<uint8_t>(base + i), port);
      };
      EXPECT_EQ(rd(4), 0x2C);
      EXPECT_EQ(rd(5), 0x34);
      EXPECT_EQ(rd(6), 0x15);
      EXPECT_EQ(rd(7), 0x67);
      EXPECT_EQ(rd(2), c.read(10));
      EXPECT_EQ(rd(3), c.read(11));
      EXPECT_EQ(rd(2) & 0x40, 0x40);
      EXPECT_EQ(rd(3) & 0x50, 0x10);
    }
  }
}

// ACCC 21.3.4: the events the two status registers mark, a character each.
TEST(CrtcRules, ThePlusStatusRegisters) {
  Chip c(3);
  auto s1 = [&](int hcc) {
    EXPECT_TRUE(c.run_to(3, 1, hcc));
    return c.read(10);
  };
  EXPECT_EQ(s1(20) & 0x1F, 0x1E);
  EXPECT_EQ(s1(31) & 0x1F, 0x1C) << "R0 / 2";
  EXPECT_EQ(s1(39) & 0x1F, 0x1A) << "R1 - 1";
  EXPECT_EQ(s1(46) & 0x1F, 0x16) << "R2";
  EXPECT_EQ(s1(60) & 0x1F, 0x0E) << "R2 + R3";
  EXPECT_EQ(s1(63) & 0x1F, 0x1F) << "R0";

  auto s2 = [&](int vcc, int ra, int hcc) {
    EXPECT_TRUE(c.run_to(vcc, ra, hcc));
    return c.read(11) & 0xF7;  // without the frame timer
  };
  EXPECT_EQ(s2(3, 1, 20), 0x37);
  EXPECT_EQ(s2(3, 0, 20), 0xB7) << "a row's first line";
  EXPECT_EQ(s2(3, 7, 20), 0x17) << "a row's last line";
  EXPECT_EQ(s2(3, 7, 63), 0x97);
  EXPECT_EQ(s2(38, 7, 63), 0x96) << "the frame's last character";
  EXPECT_EQ(s2(24, 7, 63), 0x95) << "the last one on show";
  EXPECT_EQ(s2(29, 7, 63), 0x93) << "the last one before VSYNC";

  // Bit 3 turns over every 16 frames.
  int same = 0;
  int before = c.read(11) & 8;
  std::vector<int> turns;
  for (int f = 0; f < 64; ++f) {
    c.run(64 * 312);
    ++same;
    const int now = c.read(11) & 8;
    if (now != before) {
      turns.push_back(same);
      same = 0;
    }
    before = now;
  }
  ASSERT_GE(turns.size(), 3u);
  EXPECT_EQ(turns[1], 16);
  EXPECT_EQ(turns[2], 16);
}

namespace {

void asic_page_write(Device& asic, uint16_t addr, uint8_t val) {
  ASSERT_EQ(asic_fast_mem_write(&asic, addr, val, -1), 1);
}

// A type 3 with the ASIC attached and its registers paged in.
struct PlusChip : Chip {
  std::vector<uint8_t> amem = std::vector<uint8_t>(asic_state_size());
  Device asic = asic_init(amem.data());

  explicit PlusChip(const Regs& regs = kStandard) : Chip(3, regs) {
    asic_set_plugged(&asic, 1);
    crtc_attach_asic(&dev, &asic);
    const uint8_t knock[17] = {0xFF, 0x00, 0xFF, 0x77, 0xB3, 0x51,
                               0xA8, 0xD4, 0x62, 0x39, 0x9C, 0x46,
                               0x2B, 0x15, 0x8A, 0xCD, 0xEE};
    for (uint8_t const k : knock) asic_fast_io_write(&asic, 0xBC00, k, -1);
    asic_fast_io_write(&asic, 0x7F00, 0xB8, -1);
  }
  // The scanlines, from the frame's top, on which &6800 matches.
  std::vector<int> raster_lines(int chars) {
    std::vector<int> at;
    for (int i = 0; i < chars; ++i) {
      const CrtcCharView v = step();
      if (v.levels & CRTC_LVL_RASTER) at.push_back(v.frame_line);
    }
    return at;
  }
};

}  // namespace

// Arnold V specs, &6800: the comparator sees VC5-0 and RC2-0, not a count of
// lines, and never matches in the vertical adjust.
TEST(CrtcRules, TheRasterInterruptComparesRowAndRaster) {
  const int frame = 64 * 312;
  {
    PlusChip c;
    asic_page_write(c.asic, 0x6800, 100);
    EXPECT_EQ(c.raster_lines(frame), std::vector<int>{100});
  }
  // Rows of four lines: row 12, raster 2 is line 50. Row 76 has the same low
  // six bits.
  const Regs four = {63, 40, 46, 0x8E, 77, 0, 25, 60, 0, 3};
  {
    PlusChip c(four);
    asic_page_write(c.asic, 0x6800, (12 << 3) | 2);
    EXPECT_EQ(c.raster_lines(frame), (std::vector<int>{50, 306}));
  }
  {
    PlusChip c(four);
    asic_page_write(c.asic, 0x6800, (12 << 3) | 5);
    EXPECT_TRUE(c.raster_lines(frame).empty()) << "raster 5 never comes";
  }
  // Rows of sixteen: raster bit 3 is not compared, so the row matches twice.
  const Regs sixteen = {63, 40, 46, 0x8E, 18, 8, 12, 16, 0, 15};
  {
    PlusChip c(sixteen);
    asic_page_write(c.asic, 0x6800, (5 << 3) | 2);
    EXPECT_EQ(c.raster_lines(frame), (std::vector<int>{82, 90}));
  }
  // The adjust stays in row 18 and goes through its rasters without a match.
  {
    PlusChip c(sixteen);
    asic_page_write(c.asic, 0x6800, (18 << 3) | 2);
    EXPECT_EQ(c.raster_lines(frame), (std::vector<int>{290, 298}));
  }
}

// &6801 uses the same comparator.
TEST(CrtcRules, TheSplitComparesRowAndRaster) {
  PlusChip c({63, 40, 46, 0x8E, 77, 0, 77, 60, 0, 3});
  asic_page_write(c.asic, 0x6801, (12 << 3) | 2);
  asic_page_write(c.asic, 0x6802, 0x20);
  const auto f = c.frame(60);
  EXPECT_LT(f[50].ma, 0x2000) << "the split's own line shows the old address";
  EXPECT_EQ(f[51].ma, 0x2000);
}

// Whatever a program writes, and whenever, a batch of characters and the
// per-cycle Device give the same picture, and the interrupt horizon skips no
// event.
TEST(CrtcRules, RandomRegisterWritesKeepBothPathsTogether) {
  std::mt19937 rng(6845);
  auto pick = [&](int lo, int hi) {
    return static_cast<int>(lo + (rng() % static_cast<uint32_t>(hi - lo + 1)));
  };
  for (int round = 0; round < 400; ++round) {
    const auto type = static_cast<uint8_t>(round & 3);
    const Regs regs = {static_cast<uint8_t>(pick(1, 63)),
                       static_cast<uint8_t>(pick(0, 50)),
                       static_cast<uint8_t>(pick(0, 50)),
                       static_cast<uint8_t>(pick(0, 255)),
                       static_cast<uint8_t>(pick(0, 12)),
                       static_cast<uint8_t>(pick(0, 20)),
                       static_cast<uint8_t>(pick(0, 12)),
                       static_cast<uint8_t>(pick(0, 12)),
                       static_cast<uint8_t>(pick(0, 3) << 4),
                       static_cast<uint8_t>(pick(0, 9))};
    PlusChip batch(regs);
    PlusChip ticked(regs);
    for (PlusChip* c : {&batch, &ticked}) {
      crtc_set_type(&c->dev, type);
      asic_set_plugged(&c->asic, type == 3);
      if (type == 3) {
        asic_page_write(c->asic, 0x6800, static_cast<uint8_t>(17 + round % 16));
        asic_page_write(c->asic, 0x6801, static_cast<uint8_t>(9 + round % 24));
        asic_page_write(c->asic, 0x6802, 0x11);
      }
    }
    Bus in = bus_resting();
    Bus out = bus_resting();
    in.clk.crtc = true;
    bool hs = false;
    int line = 0;
    for (int burst = 0; burst < 40; ++burst) {
      SCOPED_TRACE(::testing::Message()
                   << "round " << round << " burst " << burst);
      const int n = pick(1, 150);
      std::vector<CrtcCharView> v(static_cast<size_t>(n));
      auto quiet = static_cast<int>(crtc_irq_horizon_chars(&batch.dev)) - 1;
      crtc_advance_view(&batch.dev, static_cast<uint32_t>(n), v.data());
      for (int i = 0; i < n; ++i, --quiet) {
        ticked.dev.tick(ticked.dev.self, &in, &out);
        const CrtcRegs r = ticked.peek();
        const CrtcCharView& w = v[static_cast<size_t>(i)];
        ASSERT_EQ(w.frame_line, r.scanline) << i;
        ASSERT_EQ((w.levels & CRTC_LVL_HSYNC) != 0, r.hsync != 0) << i;
        ASSERT_EQ((w.levels & CRTC_LVL_VSYNC) != 0, r.vsync != 0) << i;
        ASSERT_EQ((w.levels & CRTC_LVL_DISPEN) != 0, r.dispen != 0) << i;
        ASSERT_EQ(w.ma, out.vid.ma) << i;
        ASSERT_EQ(w.ra, out.vid.ra) << i;
        const bool rise = r.hsync && !hs;
        ASSERT_EQ((w.levels & CRTC_LVL_RASTER) != 0, rise && out.vid.raster)
            << i;
        if (quiet > 0)
          ASSERT_FALSE((hs && !r.hsync) || r.scanline != line ||
                       (rise && out.vid.raster))
              << i << ": an event before the horizon";
        hs = r.hsync != 0;
        line = r.scanline;
      }
      const int choice = pick(0, 11);
      const int reg = choice < 10 ? choice : choice + 2;  // R12, R13
      const auto val = static_cast<uint8_t>(
          reg == 3 ? pick(0, 255) : (reg == 8 ? pick(0, 3) << 4 : pick(0, 40)));
      batch.write(static_cast<uint8_t>(reg), val);
      ticked.write(static_cast<uint8_t>(reg), val);
      hs = ticked.peek().hsync != 0;
      for (const uint8_t rr : {uint8_t{10}, uint8_t{11}, uint8_t{31}})
        ASSERT_EQ(batch.read(rr), ticked.read(rr));
    }
  }
}

// A state saved before the border and address latches existed loads with them
// as an undisturbed frame would have them.
TEST(CrtcRules, AnOlderStateLoadsWithTheLatchesAsTheCountersImply) {
  for (int type = 0; type <= 3; ++type) {
    for (const int row : {7, 28}) {
      for (const int hcc : {20, 50}) {
        Chip a(static_cast<uint8_t>(type));
        ASSERT_TRUE(a.run_to(row, 7, hcc));
        std::vector<uint8_t> blob(a.dev.state_size(a.dev.self));
        a.dev.save(a.dev.self, blob.data());
        blob[0] = 2;
        // The latches' byte, and where v2 kept a 16-bit split line.
        const size_t slot = blob.size() - 8 - sizeof(const Device*);
        blob[slot + 3] = 0;
        blob[blob.size() - 4] = blob[blob.size() - 3] = 0;
        Chip b(static_cast<uint8_t>(type));
        b.dev.load(b.dev.self, blob.data());
        for (int i = 0; i < 64 * 100; ++i) {
          const CrtcCharView x = a.step();
          const CrtcCharView y = b.step();
          ASSERT_EQ(x.ma, y.ma) << type << " " << row << " " << hcc << " " << i;
          ASSERT_EQ(x.levels, y.levels)
              << type << " " << row << " " << hcc << " " << i;
        }
      }
    }
  }
}

// Version 3 of the state (release 6.13.0), written by that release's code.
// Its size is that of a 64-bit build; a 32-bit one has a shorter Slot. A state
// of any other size on a 64-bit build no longer loads this one: Machine takes
// only the size its CRTC saves.
constexpr size_t kV3Size = 57;
constexpr bool k64Bit = sizeof(void*) == 8;
using V3Blob = std::array<uint8_t, kV3Size>;

// v3 marked an HSYNC count that has gone past R3 with bit 7. A 14-character
// line with R3 = 14 brings one about on types 1 and 2: R2 comes round again as
// the HSYNC is due to end. Here HCC = 7 and the count is 15, marked.
TEST(CrtcRules, AVersion3StateKeepsAnHsyncPastR3) {
  if (!k64Bit) GTEST_SKIP() << "32-bit";
  V3Blob blob = {0x03, 0x0D, 0x04, 0x05, 0x8E, 0x26, 0x00, 0x19, 0x1E, 0x00,
                 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                 0x01, 0x07, 0x01, 0x00, 0x8F, 0x00, 0x00, 0x01, 0x00, 0x00,
                 0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00,
                 0x00, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x01,
                 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
  // What that release showed next, a character each.
  const std::string hsync =
      "111111111111110000000000001111111111111111111111111111110000";
  for (const uint8_t type : {1, 2}) {
    SCOPED_TRACE(static_cast<int>(type));
    Chip c(type);
    ASSERT_EQ(c.dev.state_size(c.dev.self), kV3Size);
    blob[20] = type;
    c.dev.load(c.dev.self, blob.data());
    ASSERT_EQ(c.peek().hcc, 7);
    std::string shown;
    for (size_t i = 0; i < hsync.size(); ++i)
      shown += (c.step().levels & CRTC_LVL_HSYNC) != 0 ? '1' : '0';
    EXPECT_EQ(shown, hsync);
  }
}

// v3 did not have type 2's last-line latch. This state is past R1 in a frame's
// last line (R4 = 38, R9 = 7, HCC = 50) with R12/R13 at &3021: the frame that
// follows starts there, and a write to R12 now waits for the one after.
TEST(CrtcRules, AVersion3StateOfType2KnowsItsLastLine) {
  if (!k64Bit) GTEST_SKIP() << "32-bit";
  const V3Blob blob = {
      0x03, 0x3F, 0x28, 0x2E, 0x8E, 0x26, 0x00, 0x19, 0x1E, 0x00, 0x07, 0x00,
      0x00, 0x30, 0x21, 0x00, 0x00, 0x00, 0x00, 0x0D, 0x02, 0x32, 0x07, 0x26,
      0x03, 0x10, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF0, 0x05, 0x21,
      0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x60, 0x00, 0x00, 0x00,
      0x00, 0x37, 0x01, 0x00, 0x00, 0x18, 0x06, 0x00, 0x00};
  Chip c(2);
  ASSERT_EQ(c.dev.state_size(c.dev.self), kV3Size);
  c.dev.load(c.dev.self, blob.data());
  ASSERT_EQ(c.peek().vcc, 38);
  ASSERT_EQ(c.peek().hcc, 50);
  // The chip of today, brought to the same place.
  Chip now(2);
  now.write(12, 0x30);
  now.write(13, 0x21);
  ASSERT_TRUE(now.run_to(38, 7, 50));
  for (Chip* chip : {&c, &now}) {
    chip->write(12, 0x10);
    chip->run(14);
  }
  EXPECT_EQ(c.peek().vcc, 0);
  for (int i = 0; i < 64 * 700; ++i) {
    const CrtcCharView x = c.step();
    const CrtcCharView y = now.step();
    if (i == 0) EXPECT_EQ(x.ma, 0x3021);
    ASSERT_EQ(x.ma, y.ma) << i;
    ASSERT_EQ(x.levels, y.levels) << i;
  }
  // The same place in the last line of an adjust of 8 lines, in v2 as well.
  for (const uint8_t version : {2, 3}) {
    V3Blob adjust = blob;
    adjust[0] = version;
    adjust[6] = 8;   // R5
    adjust[26] = 7;  // the adjust's line
    adjust[29] = 1;  // in the adjust
    c.dev.load(c.dev.self, adjust.data());
    ASSERT_EQ(c.peek().in_vta, 1);
    ASSERT_EQ(c.peek().vta, 7);
    c.run(14);
    ASSERT_EQ(c.peek().scanline, 0);
    EXPECT_EQ(c.step().ma, 0x3021) << static_cast<int>(version);
  }
}
