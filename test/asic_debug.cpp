#include "asic_debug.h"

#include <gtest/gtest.h>

#include <string>

#include "hw_views.h"

namespace {

class AsicDebugTest : public testing::Test {
 protected:
  asic_t view{};
  void SetUp() override { view.interrupt_vector = 1; }
};

TEST_F(AsicDebugTest, DmaDumpAfterReset) {
  std::string result = asic_dump_dma(view);
  EXPECT_NE(
      result.find("ch0: addr=0000 prescaler=00 enabled=0 pause=0 loop_count=0"),
      std::string::npos);
  EXPECT_NE(
      result.find("ch1: addr=0000 prescaler=00 enabled=0 pause=0 loop_count=0"),
      std::string::npos);
  EXPECT_NE(
      result.find("ch2: addr=0000 prescaler=00 enabled=0 pause=0 loop_count=0"),
      std::string::npos);
}

TEST_F(AsicDebugTest, DmaDumpWithState) {
  view.dma.ch[0].source_address = 0x1234;
  view.dma.ch[0].prescaler = 0x0A;
  view.dma.ch[0].enabled = true;
  view.dma.ch[0].pause_ticks = 5;
  view.dma.ch[0].loops = 3;

  view.dma.ch[2].source_address = 0xABCD;
  view.dma.ch[2].enabled = true;

  std::string result = asic_dump_dma(view);
  EXPECT_NE(
      result.find("ch0: addr=1234 prescaler=0A enabled=1 pause=1 loop_count=3"),
      std::string::npos);
  EXPECT_NE(
      result.find("ch1: addr=0000 prescaler=00 enabled=0 pause=0 loop_count=0"),
      std::string::npos);
  EXPECT_NE(
      result.find("ch2: addr=ABCD prescaler=00 enabled=1 pause=0 loop_count=0"),
      std::string::npos);
}

TEST_F(AsicDebugTest, SpritesDumpAfterReset) {
  std::string result = asic_dump_sprites(view);
  EXPECT_NE(result.find("spr0: x=0 y=0 mag_x=0 mag_y=0"), std::string::npos);
  EXPECT_NE(result.find("spr15: x=0 y=0 mag_x=0 mag_y=0"), std::string::npos);
}

TEST_F(AsicDebugTest, SpritesDumpWithPositions) {
  view.sprites_x[0] = 100;
  view.sprites_y[0] = 200;
  view.sprites_mag_x[0] = 2;
  view.sprites_mag_y[0] = 4;

  view.sprites_x[15] = -32;
  view.sprites_y[15] = 512;

  std::string result = asic_dump_sprites(view);
  EXPECT_NE(result.find("spr0: x=100 y=200 mag_x=2 mag_y=4"),
            std::string::npos);
  EXPECT_NE(result.find("spr15: x=-32 y=512 mag_x=0 mag_y=0"),
            std::string::npos);
}

TEST_F(AsicDebugTest, InterruptsDumpAfterReset) {
  std::string result = asic_dump_interrupts(view);
  EXPECT_NE(result.find("raster_interrupt: line=0 enabled=0"),
            std::string::npos);
  EXPECT_NE(result.find("dma_interrupt: ch0=0 ch1=0 ch2=0"), std::string::npos);
  // Interrupt vector after reset has D0=1
  EXPECT_NE(result.find("interrupt_vector: 01"), std::string::npos);
  EXPECT_NE(result.find("dcsr: 00"), std::string::npos);
}

TEST_F(AsicDebugTest, InterruptsDumpWithState) {
  view.pri_line = 42;
  view.dma.ch[0].interrupt = true;
  view.dma.ch[1].enabled = true;
  view.dma.ch[2].interrupt = true;
  view.dma.ch[2].enabled = true;
  view.interrupt_vector = 0xF8;
  view.dcsr = 0xD6;  // the ASIC's DCSR: a raster interrupt too

  std::string result = asic_dump_interrupts(view);
  EXPECT_NE(result.find("raster_interrupt: line=42 enabled=1"),
            std::string::npos);
  EXPECT_NE(result.find("dma_interrupt: ch0=1 ch1=0 ch2=1"), std::string::npos);
  EXPECT_NE(result.find("interrupt_vector: F8"), std::string::npos);
  EXPECT_NE(result.find("dcsr: D6"), std::string::npos);
}

TEST_F(AsicDebugTest, PaletteDumpAllZeros) {
  std::string result = asic_dump_palette(view);
  EXPECT_NE(result.find("pen0=0000"), std::string::npos);
  EXPECT_NE(result.find("pen15=0000"), std::string::npos);
  EXPECT_NE(result.find("ink0=0000"), std::string::npos);
  EXPECT_NE(result.find("ink15=0000"), std::string::npos);
}

TEST_F(AsicDebugTest, PaletteDumpWithColors) {
  // Set pen0 to R=F, G=0, B=0 => even byte = 0xF0, odd byte = 0x00
  int offset = 0;
  view.palette[offset] = 0xF0;      // R=F, B=0
  view.palette[offset + 1] = 0x00;  // G=0

  // Set pen1 to R=0, G=F, B=0 => even byte = 0x00, odd byte = 0x0F
  view.palette[offset + 2] = 0x00;  // R=0, B=0
  view.palette[offset + 3] = 0x0F;  // G=F

  // Set pen2 to R=0, G=0, B=F => even byte = 0x0F, odd byte = 0x00
  view.palette[offset + 4] = 0x0F;  // R=0, B=F
  view.palette[offset + 5] = 0x00;  // G=0

  // Set ink0 (entry 16) to white R=F, G=F, B=F => even = 0xFF, odd = 0x0F
  int ink0_offset = offset + (16 * 2);
  view.palette[ink0_offset] = 0xFF;      // R=F, B=F
  view.palette[ink0_offset + 1] = 0x0F;  // G=F

  std::string result = asic_dump_palette(view);
  EXPECT_NE(result.find("pen0=00F0"),
            std::string::npos);  // 0GRB: 0=0, G=0, R=F, B=0
  EXPECT_NE(result.find("pen1=0F00"),
            std::string::npos);  // 0GRB: 0=0, G=F, R=0, B=0
  EXPECT_NE(result.find("pen2=000F"),
            std::string::npos);  // 0GRB: 0=0, G=0, R=0, B=F
  EXPECT_NE(result.find("ink0=0FFF"),
            std::string::npos);  // 0GRB: 0=0, G=F, R=F, B=F
}

TEST_F(AsicDebugTest, PaletteDumpEmptySnapshot) {
  std::string result = asic_dump_palette(view);
  EXPECT_NE(result.find("pen0=0000"), std::string::npos);
}

TEST_F(AsicDebugTest, AllDumpContainsSections) {
  std::string result = asic_dump_all(view);
  EXPECT_NE(result.find("locked="), std::string::npos);
  EXPECT_NE(result.find("hscroll="), std::string::npos);
  EXPECT_NE(result.find("[sprites]"), std::string::npos);
  EXPECT_NE(result.find("[dma]"), std::string::npos);
  EXPECT_NE(result.find("[interrupts]"), std::string::npos);
  EXPECT_NE(result.find("[palette]"), std::string::npos);
}

TEST_F(AsicDebugTest, AllDumpReportsSplit) {
  std::string result = asic_dump_all(view);
  EXPECT_NE(result.find("split_line=0 split_addr=0000"), std::string::npos);

  view.split_line = 31;
  view.split_addr = 0xF000 + 744;  // the top two bits are not address bits
  result = asic_dump_all(view);
  EXPECT_NE(result.find("split_line=31 split_addr=32E8"), std::string::npos);
}

TEST_F(AsicDebugTest, AllDumpReflectsLockState) {
  view.locked = false;
  std::string result = asic_dump_all(view);
  EXPECT_NE(result.find("locked=0"), std::string::npos);

  view.locked = true;
  result = asic_dump_all(view);
  EXPECT_NE(result.find("locked=1"), std::string::npos);
}

}  // namespace
