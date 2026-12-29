#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "configuration.h"
#include "koncepcja.h"
#include "silicon_disc.h"
#include "startup_manifest.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"
#include "test_bridge_rom.h"
#include "video_plugin.h"

extern t_CPC CPC;
extern t_GateArray GateArray;
extern std::atomic<size_t> g_host_ram_bytes;
extern std::atomic<bool> g_machine_memory_ready;
extern byte* pbRAM;
extern byte* membank_read[4];
extern byte* membank_write[4];
extern video_plugin* vid_plugin;

class RamExpansionTest : public testing::Test {
 protected:
  unsigned int saved_ram_size;
  unsigned char saved_RAM_config;
  unsigned char saved_RAM_bank;
  unsigned char saved_RAM_ext;
  bool saved_silicon_disc;
  size_t saved_host_ram_bytes;
  byte* saved_pbRAM;

  // A machine built with this much RAM.
  static void build_with(unsigned int kb) {
    CPC.ram_size = kb;
    g_host_ram_bytes.store(kb * size_t{1024});
  }

  void SetUp() override {
    saved_ram_size = CPC.ram_size;
    saved_host_ram_bytes = g_host_ram_bytes.load();
    saved_RAM_config = GateArray.RAM_config;
    saved_RAM_bank = GateArray.RAM_bank;
    saved_RAM_ext = GateArray.RAM_ext;

    // ga_memory_manager() skips the "bank beyond available memory" clamp for
    // any bank the Silicon Disc owns (expansion banks 4-7). That makes
    // g_silicon_disc.enabled a real input to every banking expectation here,
    // and it is process-global: ConfigurationTest loads a config containing
    // silicon_disc=1, which turns it on and never turns it back off. Under
    // --gtest_shuffle (which CI uses) that ordering made
    // Banking512K_Bank6Valid_Bank7Invalid fail with bank 7 unclamped.
    saved_silicon_disc = g_silicon_disc.enabled;
    g_silicon_disc.enabled = false;

    // The banks are addresses inside the RAM, so there has to be some: the
    // most a machine can have. Static, because the bank table keeps them.
    static std::vector<byte> ram((4160 + 64) * size_t{1024});
    saved_pbRAM = pbRAM;
    pbRAM = ram.data();
  }

  void TearDown() override {
    CPC.ram_size = saved_ram_size;
    g_host_ram_bytes.store(saved_host_ram_bytes);
    GateArray.RAM_config = saved_RAM_config;
    GateArray.RAM_bank = saved_RAM_bank;
    GateArray.RAM_ext = saved_RAM_ext;
    g_silicon_disc.enabled = saved_silicon_disc;
    pbRAM = saved_pbRAM;
  }
};

TEST_F(RamExpansionTest, DefaultRamSizeIs128K) {
  std::string tmpfile =
      (std::filesystem::temp_directory_path() / "ram_test_default.cfg")
          .string();
  {
    std::ofstream f(tmpfile);
    f << "[system]\nmodel=2\n";
  }
  t_CPC test_cpc;
  loadConfiguration(test_cpc, tmpfile);
  EXPECT_EQ(128u, test_cpc.ram_size);
  std::filesystem::remove(tmpfile);
}

TEST_F(RamExpansionTest, RamSize64K) {
  std::string tmpfile =
      (std::filesystem::temp_directory_path() / "ram_test_64.cfg").string();
  {
    std::ofstream f(tmpfile);
    f << "[system]\nmodel=0\nram_size=64\n";
  }
  t_CPC test_cpc;
  loadConfiguration(test_cpc, tmpfile);
  EXPECT_EQ(64u, test_cpc.ram_size);
  std::filesystem::remove(tmpfile);
}

TEST_F(RamExpansionTest, RamSize256K) {
  std::string tmpfile =
      (std::filesystem::temp_directory_path() / "ram_test_256.cfg").string();
  {
    std::ofstream f(tmpfile);
    f << "[system]\nmodel=2\nram_size=256\n";
  }
  t_CPC test_cpc;
  loadConfiguration(test_cpc, tmpfile);
  EXPECT_EQ(256u, test_cpc.ram_size);
  std::filesystem::remove(tmpfile);
}

TEST_F(RamExpansionTest, RamSize512K) {
  std::string tmpfile =
      (std::filesystem::temp_directory_path() / "ram_test_512.cfg").string();
  {
    std::ofstream f(tmpfile);
    f << "[system]\nmodel=2\nram_size=512\n";
  }
  t_CPC test_cpc;
  loadConfiguration(test_cpc, tmpfile);
  EXPECT_EQ(512u, test_cpc.ram_size);
  std::filesystem::remove(tmpfile);
}

TEST_F(RamExpansionTest, RamSize4160K_Yarek) {
  std::string tmpfile =
      (std::filesystem::temp_directory_path() / "ram_test_4160.cfg").string();
  {
    std::ofstream f(tmpfile);
    f << "[system]\nmodel=2\nram_size=4160\n";
  }
  t_CPC test_cpc;
  loadConfiguration(test_cpc, tmpfile);
  EXPECT_EQ(4160u, test_cpc.ram_size);
  std::filesystem::remove(tmpfile);
}

TEST_F(RamExpansionTest, InvalidRamSizeDefaultsTo128) {
  std::string tmpfile =
      (std::filesystem::temp_directory_path() / "ram_test_invalid.cfg")
          .string();
  {
    std::ofstream f(tmpfile);
    f << "[system]\nmodel=2\nram_size=999\n";
  }
  t_CPC test_cpc;
  loadConfiguration(test_cpc, tmpfile);
  EXPECT_EQ(128u, test_cpc.ram_size);
  std::filesystem::remove(tmpfile);
}

TEST_F(RamExpansionTest, CPC6128MinRamIs128K) {
  std::string tmpfile =
      (std::filesystem::temp_directory_path() / "ram_test_6128_64.cfg")
          .string();
  {
    std::ofstream f(tmpfile);
    f << "[system]\nmodel=2\nram_size=64\n";
  }
  t_CPC test_cpc;
  loadConfiguration(test_cpc, tmpfile);
  EXPECT_EQ(128u, test_cpc.ram_size);
  std::filesystem::remove(tmpfile);
}

TEST_F(RamExpansionTest, Banking64K_ForcesConfig0) {
  build_with(64);
  GateArray.RAM_config = 0xC7;
  GateArray.RAM_ext = 0;
  GateArray.RAM_bank = 0;
  ga_memory_manager();
  EXPECT_EQ(0u, GateArray.RAM_config);
  EXPECT_EQ(0u, GateArray.RAM_bank);
}

TEST_F(RamExpansionTest, Banking128K_Bank0Config0) {
  build_with(128);
  GateArray.RAM_config = 0xC0;
  GateArray.RAM_ext = 0;
  GateArray.RAM_bank = 255;
  ga_memory_manager();
  EXPECT_EQ(0u, GateArray.RAM_bank);
}

TEST_F(RamExpansionTest, Banking128K_BankOutOfRange) {
  build_with(128);
  GateArray.RAM_config = 0xC8;
  GateArray.RAM_ext = 0;
  GateArray.RAM_bank = 255;
  ga_memory_manager();
  EXPECT_EQ(0u, GateArray.RAM_bank);
}

TEST_F(RamExpansionTest, Banking256K_ValidAndInvalid) {
  build_with(256);
  GateArray.RAM_ext = 0;

  GateArray.RAM_config = 0xD0;
  GateArray.RAM_bank = 255;
  ga_memory_manager();
  EXPECT_EQ(2u, GateArray.RAM_bank);

  GateArray.RAM_config = 0xD8;
  GateArray.RAM_bank = 255;
  ga_memory_manager();
  EXPECT_EQ(0u, GateArray.RAM_bank);
}

TEST_F(RamExpansionTest, Banking512K_Bank6Valid_Bank7Invalid) {
  build_with(512);
  GateArray.RAM_ext = 0;

  GateArray.RAM_config = 0xF0;
  GateArray.RAM_bank = 255;
  ga_memory_manager();
  EXPECT_EQ(6u, GateArray.RAM_bank);

  GateArray.RAM_config = 0xF8;
  GateArray.RAM_bank = 255;
  ga_memory_manager();
  EXPECT_EQ(0u, GateArray.RAM_bank);
}

TEST_F(RamExpansionTest, Banking576K_AllBanks0Through7) {
  build_with(576);
  GateArray.RAM_ext = 0;

  GateArray.RAM_config = 0xF8;
  GateArray.RAM_bank = 255;
  ga_memory_manager();
  EXPECT_EQ(7u, GateArray.RAM_bank);
}

TEST_F(RamExpansionTest, Yarek4MB_StandardPortBackwardCompatible) {
  build_with(4160);
  GateArray.RAM_config = 0xC0;
  GateArray.RAM_ext = 0;
  GateArray.RAM_bank = 255;
  ga_memory_manager();
  EXPECT_EQ(0u, GateArray.RAM_bank);
}

TEST_F(RamExpansionTest, Yarek4MB_ExtBank1) {
  build_with(4160);
  GateArray.RAM_config = 0xC0;
  GateArray.RAM_ext = 1;
  GateArray.RAM_bank = 255;
  ga_memory_manager();
  EXPECT_EQ(8u, GateArray.RAM_bank);
}

TEST_F(RamExpansionTest, Yarek4MB_MaxBank63) {
  build_with(4160);
  GateArray.RAM_config = 0xF8;
  GateArray.RAM_ext = 7;
  GateArray.RAM_bank = 255;
  ga_memory_manager();
  EXPECT_EQ(63u, GateArray.RAM_bank);
}

TEST_F(RamExpansionTest, Yarek4MB_MixedBits) {
  build_with(4160);
  GateArray.RAM_config = 0xE8;
  GateArray.RAM_ext = 3;
  GateArray.RAM_bank = 255;
  ga_memory_manager();
  EXPECT_EQ(29u, GateArray.RAM_bank);
}

TEST_F(RamExpansionTest, Yarek4MB_ExtBitsIgnoredForSmallRam) {
  build_with(128);
  GateArray.RAM_config = 0xC0;
  GateArray.RAM_ext = 5;
  GateArray.RAM_bank = 255;
  ga_memory_manager();
  EXPECT_EQ(0u, GateArray.RAM_bank);
}

// CPC.ram_size is a setting the user may have changed since the machine was
// built. The banks mapped must lie in the buffer that exists.
TEST_F(RamExpansionTest, AStagedRamSizeDoesNotMoveTheBankLimit) {
  GateArray.RAM_ext = 0;
  for (unsigned int const staged : {256u, 576u, 4160u}) {
    build_with(128);
    CPC.ram_size = staged;
    GateArray.RAM_config = 0xD0;  // bank 2, which 128K does not have
    GateArray.RAM_bank = 255;
    ga_memory_manager();
    EXPECT_EQ(0u, GateArray.RAM_bank) << staged;
  }
  build_with(576);
  CPC.ram_size = 64;
  GateArray.RAM_config = 0xF8;
  GateArray.RAM_bank = 255;
  ga_memory_manager();
  EXPECT_EQ(7u, GateArray.RAM_bank) << "the machine still has its 576K";
}

// A reset clears the RAM the machine has, not the size staged for the next one.
TEST_F(RamExpansionTest, AResetClearsOnlyTheRamThatWasBuilt) {
  constexpr size_t kBuilt = 128 * size_t{1024};
  constexpr size_t kStaged = 192 * size_t{1024};
  std::vector<byte> ram(kStaged, 0xA5);

  byte* const saved_ram = pbRAM;
  bool const saved_ready = g_machine_memory_ready.load();
  video_plugin* const saved_plugin = vid_plugin;
  t_GateArray const saved_gate_array = GateArray;
  byte* saved_read[4];
  byte* saved_write[4];
  std::copy_n(membank_read, 4, saved_read);
  std::copy_n(membank_write, 4, saved_write);
  video_plugin stub{};
  stub.set_palette = [](HostColor*) {};

  vid_plugin = &stub;
  pbRAM = ram.data();
  build_with(128);
  CPC.ram_size = 192;
  g_machine_memory_ready.store(true);
  emulator_reset();

  g_machine_memory_ready.store(saved_ready);
  pbRAM = saved_ram;
  vid_plugin = saved_plugin;
  GateArray.RAM_bank = 255;  // rebuild the bank table: it points into `ram`
  ga_memory_manager();
  GateArray = saved_gate_array;
  std::copy_n(saved_read, 4, membank_read);
  std::copy_n(saved_write, 4, membank_write);

  auto const built_end = ram.begin() + kBuilt;
  EXPECT_EQ(static_cast<ptrdiff_t>(kBuilt),
            std::count(ram.begin(), built_end, 0));
  EXPECT_EQ(static_cast<ptrdiff_t>(kStaged - kBuilt),
            std::count(built_end, ram.end(), 0xA5))
      << "the reset wrote past the RAM the machine was built with";
}

// A binary has the room of the RAM the machine has, whatever size is staged.
TEST_F(RamExpansionTest, ABinaryIsMeasuredAgainstTheRamThatWasBuilt) {
  constexpr size_t kOffset = 0x6000;
  auto const file = std::filesystem::temp_directory_path() /
                    ("koncepcja-binload-" +
                     std::to_string(startup_manifest_self_pid()) + ".bin");
  std::vector<char> const bytes(60000, 0x5A);
  std::ofstream(file, std::ios::binary)
      .write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  TestBridgeRom const rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  build_with(128);
  CPC.ram_size = 64;
  EXPECT_EQ(BinLoadResult::Ok, bin_load(file.string(), kOffset));
  EXPECT_EQ(0x5A,
            subcycle_bridge_machine()->ram_read(kOffset + bytes.size() - 1));

  build_with(64);
  CPC.ram_size = 128;
  EXPECT_EQ(BinLoadResult::FileError, bin_load(file.string(), kOffset));
  std::filesystem::remove(file);
}

// NOTE: the legacy ga_init_banking() membank_config pointer-table tests
// (InitBanking_Bank0_PointsToBase /
// InitBanking_Config4to7_MapsExpansionToSlot1) were removed — they only ran on
// the legacy pbRAM global (which the unit-test binary never allocates, so they
// always skipped) and are fully covered by the clean-room memory device via the
// real banking I/O path: test/hw/memory_test.cpp Config2MapsWholeExpansionBank
// (config 0 base) and Configs4To7MapExpansionPagesIntoSlot1.
