// ROM slot 7 on a 6128+ (docs/hardware/memory-device.md): the cartridge has
// its own AMSDOS in page 3, so the bundled amsdos.rom is not fitted over it,
// whether it is configured at start or loaded into the running machine. Any
// other ROM is.

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "hw/memory.h"
#include "koncepcja.h"
#include "startup_manifest.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"

extern t_CPC CPC;
extern std::unique_ptr<byte[]> pbCartridgeImage;
extern byte* memmap_ROM[];

namespace {

class PlusCartRomSlotTest : public testing::Test {
 protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() /
           ("koncepcja-plus-rom-slot-" +
            std::to_string(startup_manifest_self_pid()));
    std::filesystem::create_directories(dir_);
    std::ofstream f(dir_ / "amsdos.rom", std::ios::binary);
    f.write(reinterpret_cast<const char*>(amsdos_.data()),
            static_cast<std::streamsize>(amsdos_.size()));
    f.close();
    ASSERT_TRUE(f.good());
    saved_model_ = CPC.model;
    saved_ram_ = CPC.ram_size;
    saved_rom_path_ = CPC.rom_path;
    saved_rom_file_ = CPC.rom_file[7];
    saved_rom_ = memmap_ROM[7];
    saved_cart_ = std::move(pbCartridgeImage);
    pbCartridgeImage = std::make_unique<byte[]>(32 * 0x4000);
    CPC.model = 3;
    CPC.ram_size = 128;
    CPC.rom_path = dir_.string();
    CPC.rom_file[7].clear();
    memmap_ROM[7] = nullptr;
  }

  void TearDown() override {
    if (started_) subcycle_bridge_stop();
    pbCartridgeImage = std::move(saved_cart_);
    memmap_ROM[7] = saved_rom_;
    CPC.rom_file[7] = saved_rom_file_;
    CPC.rom_path = saved_rom_path_;
    CPC.ram_size = saved_ram_;
    CPC.model = saved_model_;
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  void start() {
    started_ = subcycle_bridge_start();
    ASSERT_TRUE(started_);
  }

  // What answers &C000 with the upper ROM on and number 7 selected.
  static MemSlotKind upper_seven() {
    const Device* mem = subcycle_bridge_machine()->mem();
    mem_fast_io_write(mem, 0x7F00, 0x80);
    mem_fast_io_write(mem, 0xDF00, 7);
    return mem_slot_source(mem, 3).kind;
  }

  std::filesystem::path dir_;
  std::vector<uint8_t> amsdos_ = std::vector<uint8_t>(0x4000, 0xD7);
  std::vector<uint8_t> other_ = std::vector<uint8_t>(0x4000, 0x55);
  unsigned int saved_model_ = 0;
  unsigned int saved_ram_ = 0;
  std::string saved_rom_path_;
  std::string saved_rom_file_;
  byte* saved_rom_ = nullptr;
  std::unique_ptr<byte[]> saved_cart_;
  bool started_ = false;
};

TEST_F(PlusCartRomSlotTest, TheConfiguredAmsdosStaysOffTheCartridge) {
  CPC.rom_file[7] = "amsdos.rom";
  memmap_ROM[7] = amsdos_.data();
  start();
  if (HasFatalFailure()) return;
  EXPECT_EQ(upper_seven(), MEM_SLOT_CART);
}

TEST_F(PlusCartRomSlotTest, AmsdosLoadedLiveStaysOffTheCartridge) {
  start();
  if (HasFatalFailure()) return;
  subcycle_bridge_attach_rom_slot(7, other_.data());
  EXPECT_EQ(upper_seven(), MEM_SLOT_UPPER_ROM);
  subcycle_bridge_attach_rom_slot(7, amsdos_.data());
  EXPECT_EQ(upper_seven(), MEM_SLOT_CART);
  subcycle_bridge_attach_rom_slot(6, amsdos_.data());
  mem_fast_io_write(subcycle_bridge_machine()->mem(), 0xDF00, 6);
  EXPECT_EQ(mem_slot_source(subcycle_bridge_machine()->mem(), 3).kind,
            MEM_SLOT_UPPER_ROM);
}

}  // namespace
