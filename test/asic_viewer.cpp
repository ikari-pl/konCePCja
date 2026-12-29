#include <gtest/gtest.h>

#include <string>

#include "asic_debug.h"
#include "hw_views.h"

namespace {

class AsicViewerTest : public testing::Test {
 protected:
  asic_t view{};
  void SetUp() override { view.interrupt_vector = 1; }
};

TEST_F(AsicViewerTest, DmaChannelInRange) {
  view.dma.ch[0].source_address = 0x1234;
  view.dma.ch[0].loop_address = 0x1000;
  view.dma.ch[0].prescaler = 0x05;
  view.dma.ch[0].enabled = true;
  view.dma.ch[0].interrupt = false;
  view.dma.ch[0].pause_ticks = 0;
  view.dma.ch[0].tick_cycles = 3;
  view.dma.ch[0].loops = 2;

  std::string result = asic_dump_dma_channel(view, 0);
  EXPECT_NE(result.find("ch0:"), std::string::npos);
  EXPECT_NE(result.find("addr=1234"), std::string::npos);
  EXPECT_NE(result.find("loop_addr=1000"), std::string::npos);
  EXPECT_NE(result.find("prescaler=05"), std::string::npos);
  EXPECT_NE(result.find("enabled=1"), std::string::npos);
  EXPECT_NE(result.find("interrupt=0"), std::string::npos);
  EXPECT_NE(result.find("pause=0"), std::string::npos);
  EXPECT_NE(result.find("tick_cycles=03"), std::string::npos);
  EXPECT_NE(result.find("loop_count=2"), std::string::npos);
}

TEST_F(AsicViewerTest, DmaChannelWithPause) {
  view.dma.ch[1].source_address = 0x4000;
  view.dma.ch[1].enabled = true;
  view.dma.ch[1].interrupt = true;
  view.dma.ch[1].pause_ticks = 10;
  view.dma.ch[1].loops = 7;

  std::string result = asic_dump_dma_channel(view, 1);
  EXPECT_NE(result.find("ch1:"), std::string::npos);
  EXPECT_NE(result.find("enabled=1"), std::string::npos);
  EXPECT_NE(result.find("interrupt=1"), std::string::npos);
  EXPECT_NE(result.find("pause=1"), std::string::npos);
  EXPECT_NE(result.find("loop_count=7"), std::string::npos);
}

TEST_F(AsicViewerTest, DmaChannelOutOfRange) {
  EXPECT_TRUE(asic_dump_dma_channel(view, 3).empty());
  EXPECT_TRUE(asic_dump_dma_channel(view, -1).empty());
}

// --- asic_dump_sprite tests ---

TEST_F(AsicViewerTest, SpriteInRange) {
  view.sprites_x[0] = 100;
  view.sprites_y[0] = 200;
  view.sprites_mag_x[0] = 2;
  view.sprites_mag_y[0] = 1;

  std::string result = asic_dump_sprite(view, 0);
  EXPECT_NE(result.find("spr0: x=100 y=200 mag_x=2 mag_y=1 enabled=1"),
            std::string::npos);
  // Header line + 16 rows of pixel data = 16 newlines
  int newlines = 0;
  for (char c : result)
    if (c == '\n') newlines++;
  EXPECT_EQ(newlines, 16);
}

TEST_F(AsicViewerTest, SpriteDisabledWhenMagZero) {
  view.sprites_x[5] = 50;
  view.sprites_y[5] = 60;
  view.sprites_mag_x[5] = 0;
  view.sprites_mag_y[5] = 0;

  std::string result = asic_dump_sprite(view, 5);
  EXPECT_NE(result.find("enabled=0"), std::string::npos);
}

TEST_F(AsicViewerTest, SpriteOutOfRange) {
  EXPECT_TRUE(asic_dump_sprite(view, 16).empty());
  EXPECT_TRUE(asic_dump_sprite(view, -1).empty());
}

TEST_F(AsicViewerTest, SpritePixelDataAllZeros) {
  std::string result = asic_dump_sprite(view, 0);
  EXPECT_NE(result.find("0000000000000000"), std::string::npos);
}

TEST_F(AsicViewerTest, SpritePixelDataWithColors) {
  // sprites[id][x][y]: color+16 when color>0, 0 when transparent
  view.sprites[3][0][0] = 17;  // palette index 1
  view.sprites[3][1][0] = 31;  // palette index 15 (F)
  view.sprites[3][2][0] = 0;   // transparent

  std::string result = asic_dump_sprite(view, 3);
  // First row: 1, F, 0, then thirteen 0s
  EXPECT_NE(result.find("1F00000000000000"), std::string::npos);
}

// --- Palette dump ---

TEST_F(AsicViewerTest, PaletteHas32Entries) {
  std::string result = asic_dump_palette(view);
  EXPECT_NE(result.find("pen0="), std::string::npos);
  EXPECT_NE(result.find("pen15="), std::string::npos);
  EXPECT_NE(result.find("ink0="), std::string::npos);
  EXPECT_NE(result.find("ink15="), std::string::npos);
}

// --- Full dump ---

TEST_F(AsicViewerTest, DumpAllContainsSections) {
  std::string result = asic_dump_all(view);
  EXPECT_NE(result.find("[sprites]"), std::string::npos);
  EXPECT_NE(result.find("[dma]"), std::string::npos);
  EXPECT_NE(result.find("[interrupts]"), std::string::npos);
  EXPECT_NE(result.find("[palette]"), std::string::npos);
  EXPECT_NE(result.find("locked="), std::string::npos);
}

TEST_F(AsicViewerTest, DumpAllShowsUnlocked) {
  view.locked = false;
  std::string result = asic_dump_all(view);
  EXPECT_NE(result.find("locked=0"), std::string::npos);
}

TEST_F(AsicViewerTest, DumpAllShowsLocked) {
  view.locked = true;
  std::string result = asic_dump_all(view);
  EXPECT_NE(result.find("locked=1"), std::string::npos);
}

}  // namespace
