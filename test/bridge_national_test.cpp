// What the configuration says about the machine's country reaches the board:
// the keyboard language in the system ROM, and the straps on PPI port B.

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

#include "koncepcja.h"
#include "rom_mods.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"
#include "test_bridge_rom.h"

extern t_CPC CPC;

namespace {

class BridgeNationalTest : public testing::Test {
 protected:
  void TearDown() override {
    CPC.rom_path = rom_path_;
    CPC.model = model_;
    CPC.ram_size = ram_;
    CPC.keyboard = keyboard_;
    CPC.jumpers = jumpers_;
  }

 private:
  std::string rom_path_ = CPC.rom_path;
  unsigned int model_ = CPC.model;
  unsigned int ram_ = CPC.ram_size;
  unsigned int keyboard_ = CPC.keyboard;
  unsigned int jumpers_ = CPC.jumpers;
};

// The firmware the board runs has the chosen language's keyboard table and
// character set, on each model with a plain ROM.
TEST_F(BridgeNationalTest, TheBoardRunsTheChosenKeyboardLanguage) {
  CPC.rom_path = "rom";
  CPC.ram_size = 128;
  for (unsigned int model = 0; model <= 2; ++model) {
    size_t const table = model == 0 ? 0x1d69 : 0x1eef;
    for (unsigned int language = 1; language <= 2; ++language) {
      SCOPED_TRACE(testing::Message()
                   << "model " << model << " language " << language);
      CPC.model = model;
      CPC.keyboard = language;
      ASSERT_TRUE(subcycle_bridge_start());
      std::vector<byte> rom(0x4000);
      subcycle_bridge_machine()->peek_mem_range(0, rom.data(), rom.size());
      subcycle_bridge_stop();
      EXPECT_TRUE(std::equal(std::begin(cpc_keytrans[language - 1]),
                             std::end(cpc_keytrans[language - 1]),
                             rom.begin() + static_cast<long>(table)));
      EXPECT_TRUE(std::equal(std::begin(cpc_charset[language - 1]),
                             std::end(cpc_charset[language - 1]),
                             rom.begin() + 0x3800));
    }
  }
}

// A ROM that is not the known firmware keeps its bytes.
TEST_F(BridgeNationalTest, AnotherFirmwareIsNotPatched) {
  std::vector<byte> const blank(0x8000, 0x55);
  std::vector<byte> rom = blank;
  EXPECT_FALSE(rom_patch_keyboard(rom.data(), rom.size(), 2, 1));
  EXPECT_FALSE(rom_patch_keyboard(rom.data(), 0x100, 2, 1));
  EXPECT_EQ(blank, rom);
}

TEST_F(BridgeNationalTest, TheJumpersAreOnPortB) {
  for (unsigned int const jumpers : {0x1Eu, 0x00u, 0x0Au}) {
    CPC.jumpers = jumpers;
    TestBridgeRom const board({
        0xF3,  // DI
        0x01,
        0x82,
        0xF7,  // LD BC,&F782   port B is an input
        0xED,
        0x49,  // OUT (C),C
        0x06,
        0xF5,  // LD B,&F5
        0xED,
        0x78,  // IN A,(C)
        0x32,
        0x00,
        0x80,  // LD (&8000),A
        0x18,
        0xFE,  // JR $
    });
    ASSERT_TRUE(board.started());
    byte rows[16];
    std::fill(std::begin(rows), std::end(rows), byte{0xFF});
    // The first frame after a start may end after a few cycles.
    for (int i = 0; i < 3; ++i) subcycle_bridge_frame(rows, nullptr, false);
    EXPECT_NE(0, subcycle_bridge_machine()->peek_mem(0x8000));
    EXPECT_EQ(jumpers, subcycle_bridge_machine()->peek_mem(0x8000) & 0x1Eu);
  }
}

}  // namespace
