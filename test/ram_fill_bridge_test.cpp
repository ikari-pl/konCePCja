// system.ram_fill reaches the RAM the CPU runs on: the sub-cycle machine's
// base and expansion RAM, at start and at every machine rebuild
// (koncpc_rebuild_machine() stops the bridge and starts it again with the new
// power-on image), on the Fast and the Faithful tier. A reset keeps RAM, as on
// hardware: subcycle_bridge_reset() (the board part of emulator_reset()) must
// not touch it. A fitted Silicon Disc is battery-backed and keeps its contents
// across a rebuild. The e2e test
// test_ram_fill_at_power_on_and_rebuild_not_reset (ipc_harness.py) drives the
// whole emulator_reset() path.

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "hw/symbiface.h"
#include "koncepcja.h"
#include "ram_fill.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"
#include "symbiface.h"

extern t_CPC CPC;

namespace {

using RunTier = subcycle::Machine::RunTier;

class RamFillBridgeTest : public testing::Test {
 protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() / "koncepcja-ram-fill";
    std::filesystem::create_directories(dir_);
    // DI : JR $ - the CPU never touches RAM.
    std::vector<unsigned char> rom(0x8000, 0);
    rom[0] = 0xF3;
    rom[1] = 0x18;
    rom[2] = 0xFE;
    std::filesystem::path const rom_file = dir_ / "cpc6128.rom";
    FILE* f = fopen(rom_file.string().c_str(), "wb");
    ASSERT_NE(nullptr, f);
    ASSERT_EQ(rom.size(), fwrite(rom.data(), 1, rom.size(), f));
    ASSERT_EQ(0, fclose(f));
    saved_rom_path_ = CPC.rom_path;
    saved_model_ = CPC.model;
    saved_ram_ = CPC.ram_size;
    CPC.rom_path = dir_.string();
    CPC.model = 2;  // chROMFile[2] == "cpc6128.rom"
  }

  void TearDown() override {
    if (silicon_) {
      subcycle_bridge_silicon_disc_copy_in(nullptr);  // leave no pattern behind
      subcycle_bridge_silicon_disc_fit(false);
    }
    if (started_) subcycle_bridge_stop();
    CPC.rom_path = saved_rom_path_;
    CPC.model = saved_model_;
    CPC.ram_size = saved_ram_;
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  subcycle::Machine* start(unsigned ram_kb, const std::vector<uint8_t>& image,
                           RunTier tier) {
    CPC.ram_size = ram_kb;
    if (!subcycle_bridge_start(image.data(), image.size())) return nullptr;
    started_ = true;
    subcycle::Machine* m = subcycle_bridge_machine();
    if (m != nullptr) m->set_run_tier(tier);
    return m;
  }

  static std::vector<uint8_t> image(const char* spec, size_t len) {
    std::vector<uint8_t> ram(len, 0);
    const auto f = ram_fill_parse(spec);
    if (f) ram_fill_apply(*f, ram.data(), ram.size());
    return ram;
  }

  // What koncpc_rebuild_machine() does to the board: stop it, then start it
  // again from the power-on image emulator_init() filled.
  subcycle::Machine* rebuild(unsigned ram_kb, const std::vector<uint8_t>& image,
                             RunTier tier) {
    subcycle_bridge_stop();
    started_ = false;
    return start(ram_kb, image, tier);
  }

  static void expect_ram(const subcycle::Machine& m,
                         const std::vector<uint8_t>& want, size_t len) {
    for (size_t a = 0; a < len; ++a)
      ASSERT_EQ(m.ram_read(a), want[a]) << "physical address " << a;
  }

  std::filesystem::path dir_;
  std::string saved_rom_path_;
  unsigned int saved_model_ = 0;
  unsigned int saved_ram_ = 0;
  bool started_ = false;
  bool silicon_ = false;
};

TEST_F(RamFillBridgeTest, TheCpuSeesTheFillAtStartAndAfterARebuildOnBothTiers) {
  for (RunTier const tier : {RunTier::Fast, RunTier::Faithful}) {
    SCOPED_TRACE(tier == RunTier::Fast ? "fast" : "faithful");
    constexpr size_t kLen = 576u * 1024;
    const auto first = image("rand:1", kLen);
    subcycle::Machine* m = start(576, first, tier);
    ASSERT_NE(nullptr, m);
    ASSERT_EQ(kLen, m->ram_size());
    for (int i = 0; i < 2; ++i) m->run_frame();
    expect_ram(*m, first, kLen);

    const auto second = image("sparse:9", kLen);
    m = rebuild(576, second, tier);
    ASSERT_NE(nullptr, m);
    for (int i = 0; i < 2; ++i) m->run_frame();
    expect_ram(*m, second, kLen);
    // In the CPU's view: base RAM at &8000 (ROMs only overlay &0000/&C000),
    // and expansion bank 7 paged in at &4000 (physical 0x10000 + 7 * 64K).
    EXPECT_EQ(m->peek_mem(0x8123), second[0x8123]);
    m->io_write(0x7F00, 0xFC);  // PAL: bank 7, config 4 -> &4000
    EXPECT_EQ(m->peek_mem(0x4321), second[0x10000 + (7 * 0x10000) + 0x321]);

    subcycle_bridge_stop();
    started_ = false;
  }
}

// A reset keeps RAM: what the machine held before it, it holds after, on
// both tiers - the fill is not applied again.
TEST_F(RamFillBridgeTest, AResetKeepsRamOnBothTiers) {
  for (RunTier const tier : {RunTier::Fast, RunTier::Faithful}) {
    SCOPED_TRACE(tier == RunTier::Fast ? "fast" : "faithful");
    constexpr size_t kLen = 576u * 1024;
    const auto fill = image("0xAA", kLen);
    subcycle::Machine* m = start(576, fill, tier);
    ASSERT_NE(nullptr, m);
    std::vector<uint8_t> written(kLen);
    for (size_t a = 0; a < kLen; ++a) {
      written[a] = static_cast<uint8_t>((a * 13) ^ (a >> 8));
      m->ram_write(a, written[a]);
    }
    subcycle_bridge_reset();
    for (int i = 0; i < 2; ++i) m->run_frame();
    expect_ram(*m, written, kLen);

    subcycle_bridge_stop();
    started_ = false;
  }
}

// An image bigger than the machine (CPC.ram_size over what it was built with)
// fills what the machine has and no further.
TEST_F(RamFillBridgeTest, AnImageLargerThanTheMachineIsClamped) {
  const auto big = image("aa55", 576u * 1024);
  subcycle::Machine* m = start(128, big, RunTier::Fast);
  ASSERT_NE(nullptr, m);
  ASSERT_EQ(128u * 1024, m->ram_size());
  expect_ram(*m, big, m->ram_size());
}

// The Silicon Disc is battery-backed RAM: a rebuild's power-on image must not
// overwrite it.
TEST_F(RamFillBridgeTest, ARebuildKeepsTheSiliconDisc) {
  constexpr size_t kLen = 576u * 1024;
  const auto fill = image("0xFF", kLen);
  subcycle::Machine* m = start(576, fill, RunTier::Fast);
  ASSERT_NE(nullptr, m);
  subcycle_bridge_silicon_disc_fit(true);
  silicon_ = true;
  ASSERT_TRUE(m->silicon_disc_enabled());

  constexpr size_t kFirst = 0x10000 + subcycle::Machine::kSiliconStart;
  constexpr size_t kEnd = 0x10000 + subcycle::Machine::kSiliconEnd;
  for (size_t a = kFirst; a < kEnd; ++a)
    m->ram_write(a, static_cast<uint8_t>(a * 7));
  for (size_t a = 0; a < kFirst; ++a) m->ram_write(a, 0x11);

  m = rebuild(576, fill, RunTier::Fast);
  ASSERT_NE(nullptr, m);
  ASSERT_TRUE(m->silicon_disc_enabled());
  for (size_t a = kFirst; a < kEnd; ++a)
    ASSERT_EQ(m->ram_read(a), static_cast<uint8_t>(a * 7))
        << "the Silicon Disc lost its contents at " << a;
  // Every other byte got the fill.
  for (size_t a = 0; a < kFirst; ++a) ASSERT_EQ(m->ram_read(a), 0xFF) << a;
  for (size_t a = kEnd; a < kLen; ++a) ASSERT_EQ(m->ram_read(a), 0xFF) << a;
}

// The Symbiface II switched on in Settings while the CPC runs: the hard disc
// image reaches the running board, which was built without it.
TEST_F(RamFillBridgeTest, AHardDiscImageCanBeFittedWhileRunning) {
  bool const saved_enabled = g_symbiface.enabled;
  auto const saved_devices = CPC.devices;
  std::filesystem::path const img = dir_ / "disc.img";
  std::ofstream(img, std::ios::binary) << std::string(1024, 'x');

  g_symbiface.enabled = false;
  CPC.devices.ide_master = img.string();
  CPC.devices.ide_slave.clear();
  subcycle::Machine* m = start(128, image("zero", 128u * 1024), RunTier::Fast);
  ASSERT_NE(nullptr, m);
  Sf2Regs before{};
  sf2_peek(m->symbiface(), &before);

  g_symbiface.enabled = true;
  std::string failed;
  EXPECT_TRUE(koncpc_mount_ide_images(failed)) << failed;
  Sf2Regs after{};
  sf2_peek(m->symbiface(), &after);
  EXPECT_NE(before.ide_status, after.ide_status) << "no drive on the board";

  // A missing file is named, not passed over.
  CPC.devices.ide_slave = (dir_ / "missing.img").string();
  EXPECT_FALSE(koncpc_mount_ide_images(failed));
  EXPECT_EQ(CPC.devices.ide_slave, failed);

  subcycle_bridge_stop();
  started_ = false;
  symbiface_cleanup();
  g_symbiface.enabled = saved_enabled;
  CPC.devices = saved_devices;
}

}  // namespace
