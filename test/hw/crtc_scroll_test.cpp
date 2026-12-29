/* crtc_scroll_test.cpp — Plus vertical scrolling (beads-ek9b).
 * See docs/hardware/crtc-device.md. The GX4000 row sequence below is
 * the per-cycle oracle. Batch tests check the fetched raster and address
 * across save, split and ASIC state changes. */

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <vector>

#include "hw/asic.h"
#include "hw/board.h"
#include "hw/crtc.h"
#include "hw/gate_array.h"

namespace {
class CrtcScroll : public ::testing::Test {
 protected:
  std::vector<uint8_t> gmem = std::vector<uint8_t>(ga_state_size());
  std::vector<uint8_t> cmem = std::vector<uint8_t>(crtc_state_size());
  std::vector<uint8_t> amem = std::vector<uint8_t>(asic_state_size());
  Device crtc = crtc_init(cmem.data());
  Device asic = asic_init(amem.data());
  Board board{};

  void SetUp() override {
    board_init(&board);
    board_add(&board, ga_init(gmem.data()));
    board_add(&board, crtc);
    board_add(&board, asic);
    board_reset(&board);
    crtc_attach_asic(&crtc, &asic);
    asic_set_plugged(&asic, 1);
    asic_set_locked(&asic, 0);
    asic_fast_io_write(&asic, 0x7F00, 0xB8, -1);  // RMR2 maps the register page
    ASSERT_TRUE(asic_page_armed(&asic));
    const uint8_t regs[] = {63, 40, 46, 0x8E, 38, 0, 25, 30, 0, 7};
    for (uint8_t i = 0; i < 10; ++i) crtc_poke_reg(&crtc, i, regs[i]);
    crtc_poke_reg(&crtc, 12, 0x30);
  }

  void write_reg(uint16_t addr, uint8_t value) {
    ASSERT_EQ(asic_fast_mem_write(&asic, addr, value, -1), 1);
  }
};

// Plus vertical soft scroll changed within a char row: the ASIC moves to the
// next row only when a shown raster line passes R9, not where RA + vscroll
// does (a GX4000 video, AceDL). vscroll 5 from RA 4 shows RA 1-4 of the same
// row, then, from the CRTC's next row, RA 5-7 of the row before, then RA 0 of
// the CRTC's row.
TEST_F(CrtcScroll, ChangedInARowKeepsTheRow) {
  // RA 3 of row 1, after its display: vscroll 5 for the lines that follow.
  CrtcRegs cr{};
  int t = 0;
  for (; t < 400000; ++t) {
    board_tick(&board);
    crtc_peek(&crtc, &cr);
    if (cr.vcc == 1 && cr.ra == 3 && cr.hcc == 50) break;
  }
  ASSERT_LT(t, 400000) << "reached row 1, RA 3";
  board.bus.cpu.mreq = board.bus.cpu.wr = true;
  board.bus.cpu.addr = 0x6804;
  board.bus.cpu.data = 5 << 4;
  board_tick(&board);

  int seen = 0;
  for (; t < 400000 && seen != 0xFF; ++t) {
    board_tick(&board);
    crtc_peek(&crtc, &cr);
    if (!board.bus.vid.dispen || board.bus.vid.hsync || cr.hcc != 10) continue;
    const int line = (cr.vcc - 1) * 8 + cr.ra;  // 4..11: RA 4 of row 1 on
    if (line < 4 || line > 11 || (seen >> (line - 4) & 1)) continue;
    seen |= 1 << (line - 4);
    const int back = ((cr.ma - board.bus.vid.ma) & 0x3FFF) / 40;
    EXPECT_EQ(board.bus.vid.ra, (cr.ra + 5) % 8) << "line " << line;
    EXPECT_EQ(back, line >= 8 && line < 11 ? 1 : 0)
        << "line " << line << ": rows back";
  }
  EXPECT_EQ(seen, 0xFF) << "saw RA 4 of row 1 to RA 3 of row 2";
}

// Neither enabling nor disabling scroll after character 12 may change
// the remaining displayed cells. The next line sees the new setting.
TEST_F(CrtcScroll, MidDisplayWritesWaitForTheNextLine) {
  std::array<CrtcCharView, 64> line{};
  for (int row = 0; row < 2; ++row) {
    crtc_advance_view(&crtc, 12, line.data());
    write_reg(0x6804, row == 0 ? 0x50 : 0);
    crtc_advance_view(&crtc, 52, line.data() + 12);
    for (int ch = 0; ch < 40; ++ch) {
      ASSERT_EQ(line[ch].frame_line, row) << ch;
      EXPECT_EQ(line[ch].ra, row == 0 ? 0 : 6) << ch;
      EXPECT_EQ(line[ch].ma, ch);
    }
  }
  crtc_advance_view(&crtc, 1, line.data());
  EXPECT_EQ(line[0].ra, 2);
  EXPECT_EQ(line[0].ma, 0);
}

// A one-row frame, with and without vertical total adjust. Make the
// ASIC advance on line 2 then clear the scroll, retaining a whole row
// of displacement. The next frame must start exactly at R12/R13.
TEST_F(CrtcScroll, FrameRestartDiscardsAccumulatedRows) {
  crtc_poke_reg(&crtc, 4, 0);
  CrtcCharView view{};
  crtc_advance_view(&crtc, 1, &view);
  for (int adjust : {0, 2}) {
    SCOPED_TRACE(adjust);
    const uint16_t start = view.ma;
    crtc_poke_reg(&crtc, 5, static_cast<uint8_t>(adjust));
    write_reg(0x6804, 0x50);
    crtc_advance_chars(&crtc, 3 * 64 - 1, nullptr, 0);
    write_reg(0x6804, 0);
    crtc_advance_view(&crtc, 1, &view);
    ASSERT_EQ(view.ma, start + 40);
    ASSERT_EQ(view.ra, 0);
    crtc_advance_chars(&crtc, (5 + adjust) * 64 - 1, nullptr, 0);
    crtc_advance_view(&crtc, 1, &view);
    ASSERT_EQ(view.frame_line, 0);
    EXPECT_EQ(view.ma, 0x3000);
    EXPECT_EQ(view.ra, 0);
  }
}

// Force a displayed raster 7 on each successive line, so the ASIC
// advances a whole row every line while the CRTC advances every eight.
// This passes both the old snapshot clamp (8) and the signed-byte limit.
TEST_F(CrtcScroll, KeepsLargeOffsetsUntilASplit) {
  std::array<CrtcCharView, 64> line{};
  for (int next = 1; next <= 161; ++next) {
    write_reg(0x6804, static_cast<uint8_t>((7 - (next % 8)) << 4));
    crtc_advance_view(&crtc, line.size(), line.data());
    if (next == 17) {
      // The CRTC has stepped twice. The ASIC is fourteen rows ahead.
      std::vector<uint8_t> blob(crtc.state_size(crtc.self));
      crtc.save(crtc.self, blob.data());
      crtc.load(crtc.self, blob.data());
    }
    if (next > 1) {
      EXPECT_EQ(line[0].ra, 7) << next;
      ASSERT_EQ(line[0].ma, (next - 2) * 40) << next;
    }
  }

  // At line 161 the offset is 140 rows. Split after that line with
  // scroll still enabled. The next line starts exactly at the split base.
  write_reg(0x6801, 161);
  write_reg(0x6802, 0x20);
  write_reg(0x6803, 0);
  crtc_advance_view(&crtc, line.size(), line.data());
  EXPECT_EQ(line[0].ma, 160 * 40);
  crtc_advance_view(&crtc, line.size(), line.data());
  EXPECT_EQ(line[0].ma, 0x2000);
  EXPECT_EQ(line[0].ra, 0);
}

// Some compilers copy the padding of an aggregate temporary on reset.
// The bytes after the row count and the latches in the old pointer slot
// must never affect the replay hash, even on a reload.
TEST_F(CrtcScroll, SaveIgnoresTheRestOfThePointerSlot) {
  write_reg(0x6804, 0x50);
  crtc_restore_v3(&crtc, 0, 0, 0, 0, 0, 0, 0, 0, 0);
  crtc_advance_chars(&crtc, 3 * 64, nullptr, 0);
  std::vector<uint8_t> blob(crtc.state_size(crtc.self));
  crtc.save(crtc.self, blob.data());
  ASSERT_EQ(blob[0], 4);
  // Eight bytes follow the slot: scanline, split flag, split line, the next
  // row's address and the split address.
  ASSERT_GE(blob.size(), 8u + sizeof(const Device*));
  const size_t slot = blob.size() - 8 - sizeof(const Device*);
  ASSERT_EQ(blob[slot + 2], 5);
  std::vector<uint8_t> dirty = blob;
  for (size_t i = 4; i < sizeof(const Device*); ++i) {
    EXPECT_EQ(blob[slot + i], 0);
    dirty[slot + i] = 0xA5;
  }
  crtc.load(crtc.self, dirty.data());
  crtc.save(crtc.self, dirty.data());
  EXPECT_EQ(dirty, blob);
  CrtcCharView view{};
  crtc_advance_view(&crtc, 1, &view);
  EXPECT_EQ(view.ma, 0x3000 + 40);
  EXPECT_EQ(view.ra, 0);
}

// A v1 CRTC blob saved only the CRTC counters and a zeroed pointer slot.
// Restoring one must not import scroll state from padding or the live chip.
TEST_F(CrtcScroll, LegacyStateAndInactiveAsic) {
  write_reg(0x6804, 0x50);
  crtc_restore_v3(&crtc, 0, 0, 0, 0, 0, 0, 0, 0, 0);
  crtc_advance_chars(&crtc, 3 * 64, nullptr, 0);
  std::vector<uint8_t> blob(crtc.state_size(crtc.self));
  crtc.save(crtc.self, blob.data());
  CrtcCharView view{};
  crtc_advance_view(&crtc, 1, &view);
  EXPECT_EQ(view.ra, 0);
  EXPECT_EQ(view.ma, 0x3000 + 40);
  asic_set_plugged(&asic, 0);
  crtc_advance_view(&crtc, 1, &view);
  EXPECT_EQ(view.ra, 3);
  EXPECT_EQ(view.ma, 0x3000 + 1);
  // Cross two line boundaries unplugged. Neither the old row offset nor
  // the old scroll latch should return when the ASIC becomes active.
  crtc_advance_chars(&crtc, 2 * 64 - 2, nullptr, 0);
  asic_set_plugged(&asic, 1);
  crtc_advance_view(&crtc, 1, &view);
  EXPECT_EQ(view.ra, 5);
  EXPECT_EQ(view.ma, 0x3000);
  crtc_advance_chars(&crtc, 63, nullptr, 0);
  crtc_advance_view(&crtc, 1, &view);
  EXPECT_EQ(view.ra, 3) << "scroll sampled again at the next line";
  EXPECT_EQ(view.ma, 0x3000);
  // Reload the displaced v2 state first so v1 must clear live scroll.
  crtc.load(crtc.self, blob.data());
  blob[0] = 1;
  crtc.load(crtc.self, blob.data());
  crtc_advance_view(&crtc, 1, &view);
  EXPECT_EQ(view.ra, 3);
  EXPECT_EQ(view.ma, 0x3000);
}

}  // namespace
