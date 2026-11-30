// PicoGX cartridge save channel, host side (docs/hardware/picogx.md §3): where
// the .SAV lives, and the bridge writing it after a commit - once per commit,
// atomically, never through a planted symlink.

#include <gtest/gtest.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "autotype.h"
#include "emu_frame.h"
#include "koncepcja.h"
#include "picogx_save_path.h"
#include "subcycle_bridge.h"

extern t_CPC CPC;
extern std::unique_ptr<byte[]> pbCartridgeImage;

TEST(PicoGxSavePath, SitsInSavesBesideTheCartridge) {
  EXPECT_EQ("/games/saves/Pinball.SAV", picogx_save_path("/games/Pinball.cpr"));
  EXPECT_EQ("./saves/game.SAV", picogx_save_path("game.cpr"));
  EXPECT_EQ("C:\\games/saves/X.SAV", picogx_save_path("C:\\games\\X.cpr"));
  EXPECT_EQ("/a.b/saves/noext.SAV", picogx_save_path("/a.b/noext"));
}

TEST(PicoGxSavePath, AnArchiveIsNamedAfterItsEntry) {
  EXPECT_EQ("/games/saves/Burnin.SAV",
            picogx_save_path("/games/pack.zip", "Burnin.cpr"));
  EXPECT_EQ("/games/saves/Pang.SAV",
            picogx_save_path("/games/pack.zip", "plus/Pang.cpr"));
  EXPECT_NE(picogx_save_path("/g/pack.zip", "a.cpr"),
            picogx_save_path("/g/pack.zip", "b.cpr"));
}

TEST(PicoGxSavePath, TheFallbackKeepsTheFileName) {
  EXPECT_EQ("/pref/saves/game.SAV",
            picogx_fallback_path("/pref/", "/ro/saves/game.SAV"));
  EXPECT_EQ("/pref/saves/game.SAV",
            picogx_fallback_path("/pref", "/ro/saves/game.SAV"));
}

namespace {

std::vector<uint8_t> slurp(const std::filesystem::path& p) {
  std::ifstream f(p, std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)),
                              std::istreambuf_iterator<char>());
}

// A 6128+ with the PicoGX enabled, booting a synthetic cartridge whose
// bank 0 copies a stub into RAM and runs it: write 11 22 33, then stop (the
// commit), then spin.
class PicoGxBridgeTest : public testing::Test {
 protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() / "koncepcja-picogx-bridge";
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
    std::filesystem::create_directories(dir_);
    saved_model_ = CPC.model;
    saved_ram_ = CPC.ram_size;
    saved_limit_ = CPC.limit_speed;
    saved_rom_path_ = CPC.rom_path;
    saved_slot_ = CPC.cartridge;
    saved_picogx_ = CPC.devices.picogx;
    saved_busy_ms_ = CPC.devices.picogx_busy_ms;
    saved_cart_ = std::move(pbCartridgeImage);
    pbCartridgeImage = std::make_unique<byte[]>(32 * 0x4000);
    byte* c = pbCartridgeImage.get();
    const uint8_t stub[] = {
        0x3A, 0x3C, 0x13, 0x3A, 0xC4, 0x25, 0x3A, 0x06, 0x00,  // write mode
        0x3A, 0x11, 0x00, 0x3A, 0x22, 0x00, 0x3A, 0x33, 0x00,  // 11 22 33
        0x3A, 0x3C, 0x13, 0x3A, 0xC4, 0x25, 0x3A, 0x07, 0x00,  // stop
        0x18, 0xFE,                                            // JR $
    };
    const uint8_t boot[] = {
        0xF3, 0x31,         0x00, 0xC0,  // DI ; LD SP,&C000
        0x21, 0x00,         0x01,        // LD HL,&0100
        0x11, 0x00,         0x80,        // LD DE,&8000
        0x01, sizeof(stub), 0,           // LD BC,len
        0xED, 0xB0,                      // LDIR
        0xC3, 0x00,         0x80,        // JP &8000
    };
    std::copy(std::begin(boot), std::end(boot), c);
    std::copy(std::begin(stub), std::end(stub), c + 0x100);
    CPC.model = 3;
    CPC.ram_size = 128;
    CPC.limit_speed = 0;
    CPC.rom_path = dir_.string();
    CPC.cartridge.file = (dir_ / "game.cpr").string();
    CPC.cartridge.zip_index = 0;
    CPC.devices.picogx = true;
    CPC.devices.picogx_busy_ms = 0;
    g_autotype_queue.clear();
    sav_ = dir_ / "saves" / "game.SAV";
  }

  void TearDown() override {
    if (started_) subcycle_bridge_stop();
    pbCartridgeImage = std::move(saved_cart_);
    CPC.model = saved_model_;
    CPC.ram_size = saved_ram_;
    CPC.limit_speed = saved_limit_;
    CPC.rom_path = saved_rom_path_;
    CPC.cartridge = saved_slot_;
    CPC.devices.picogx = saved_picogx_;
    CPC.devices.picogx_busy_ms = saved_busy_ms_;
    g_autotype_queue.clear();
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  void start() {
    started_ = subcycle_bridge_start();
    ASSERT_TRUE(started_);
  }
  void frames(int n) {
    for (int i = 0; i < n; ++i)
      ASSERT_EQ(EmuFrameResult::kFrameComplete, emu_run_frame());
  }
  static std::vector<uint8_t> expected() {
    std::vector<uint8_t> want(0x4000, 0);
    want[0] = 0x11;
    want[1] = 0x22;
    want[2] = 0x33;
    return want;
  }

  std::filesystem::path dir_;
  std::filesystem::path sav_;
  unsigned int saved_model_ = 0;
  unsigned int saved_ram_ = 0;
  unsigned int saved_limit_ = 0;
  std::string saved_rom_path_;
  t_slot saved_slot_{};
  bool saved_picogx_ = false;
  int saved_busy_ms_ = 0;
  std::unique_ptr<byte[]> saved_cart_;
  bool started_ = false;
};

TEST_F(PicoGxBridgeTest, ACommitWritesTheSaveOnce) {
  start();
  frames(3);
  ASSERT_TRUE(std::filesystem::exists(sav_)) << sav_;
  EXPECT_EQ(slurp(sav_), expected());
  EXPECT_FALSE(std::filesystem::exists(sav_.string() + ".tmp"));

  // No new commit: the .SAV is not written again.
  std::filesystem::remove(sav_);
  frames(5);
  EXPECT_FALSE(std::filesystem::exists(sav_)) << "rewritten without a commit";
}

// A symlink planted where the .SAV goes is neither loaded nor written
// through: the commit replaces the link with a regular file.
TEST_F(PicoGxBridgeTest, APlantedSymlinkIsReplacedNotFollowed) {
  std::filesystem::create_directories(sav_.parent_path());
  const std::filesystem::path target = dir_ / "elsewhere.bin";
  {
    std::ofstream f(target, std::ios::binary);
    f << std::string(0x4000, '\xAA');
  }
  std::error_code ec;
  std::filesystem::create_symlink(target, sav_, ec);
  if (ec) GTEST_SKIP() << "cannot create a symlink here: " << ec.message();
  start();
  frames(3);
  EXPECT_FALSE(std::filesystem::is_symlink(sav_));
  EXPECT_EQ(slurp(sav_), expected()) << "the link's 0xAA was loaded";
  EXPECT_EQ(slurp(target), std::vector<uint8_t>(0x4000, 0xAA))
      << "written through the link";
}

// A rebuild with the PicoGX off drops the old save: the fresh machine's
// commit count must not look like a new commit of the stale buffer.
TEST_F(PicoGxBridgeTest, ARebuildWithoutThePicoGxWritesNothing) {
  start();
  frames(3);
  ASSERT_TRUE(std::filesystem::exists(sav_));
  subcycle_bridge_stop();
  started_ = false;
  std::filesystem::remove(sav_);
  CPC.devices.picogx = false;
  start();
  frames(3);
  EXPECT_FALSE(std::filesystem::exists(sav_)) << "the stale save came back";
}

}  // namespace
