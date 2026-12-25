// Media the host holds outside the machine's saved state: the Symbiface's hard
// disc images and the Silicon Disc. What a program wrote to them outlives a
// file that takes no writes, a rebuild and the process, and the Speed Test
// leaves them alone.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#include "file_size_limit.h"
#include "hw/z80.h"
#include "koncepcja.h"
#include "silicon_disc.h"
#include "startup_manifest.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"
#include "symbiface.h"
#include "test_bridge_rom.h"
#include "z80_view.h"

namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

// Waits for a number in &8000. 2: fills sector 1 of the IDE master with &A5.
// 1: does the same to sector 0 after about three frames.
const Bytes kIdeWriter = {
    0xF3, 0x21, 0x4E, 0x0C, 0x3A, 0x00, 0x80, 0xFE, 0x02, 0x28, 0x0D, 0xFE,
    0x01, 0x20, 0xF5, 0x2B, 0x7C, 0xB5, 0x20, 0xF0, 0x16, 0x00, 0x18, 0x02,
    0x16, 0x01, 0x01, 0x0A, 0xFD, 0x3E, 0x01, 0xED, 0x79, 0x0C, 0xED, 0x51,
    0xAF, 0x0C, 0xED, 0x79, 0x0C, 0xED, 0x79, 0x0C, 0x3E, 0xE0, 0xED, 0x79,
    0x0C, 0x3E, 0x30, 0xED, 0x79, 0x0E, 0x08, 0x3E, 0xA5, 0x16, 0x02, 0x1E,
    0x00, 0xED, 0x79, 0x1D, 0x20, 0xFB, 0x15, 0x20, 0xF8, 0x18, 0xFE};

// Calls TXT OUTPUT (&BB5A, a RET) for ever and counts the calls in HL.
const Bytes kPrinter = {0x3E, 0xC9, 0x32, 0x5A,
                        0xBB,                    // LD A,&C9 : LD (&BB5A),A
                        0x31, 0x00, 0xC0,        // LD SP,&C000
                        0x21, 0x00, 0x00,        // LD HL,0
                        0xCD, 0x5A, 0xBB, 0x23,  // CALL &BB5A : INC HL
                        0x18, 0xFA};             // JR -6

int g_printed = 0;

class HostMediaTest : public testing::Test {
 protected:
  void SetUp() override {
    dir_ =
        fs::temp_directory_path() /
        ("koncepcja-host-media-" + std::to_string(startup_manifest_self_pid()));
    fs::create_directories(dir_ / "hd");
    saved_enabled_ = g_symbiface.enabled;
    saved_master_ = g_symbiface.ide_master.image_path;
    saved_dump_ = CPC.sdump_dir;
    saved_silicon_ = g_silicon_disc.enabled;
    CPC.sdump_dir = (dir_ / "rescue").string();
    std::ofstream(dir_ / "blocker") << "x";
    subcycle_bridge_set_picogx_pref_dir_for_test(
        (dir_ / "blocker" / "pref").string());
  }
  void TearDown() override {
    if (subcycle_bridge_active()) subcycle_bridge_stop();
    subcycle_bridge_write_back_discs();  // nothing kept for the next test
    silicon_disc_keep_in("");
    silicon_disc_free(g_silicon_disc);
    g_silicon_disc.enabled = saved_silicon_;
    g_symbiface.enabled = saved_enabled_;
    g_symbiface.ide_master.image_path = saved_master_;
    CPC.sdump_dir = saved_dump_;
    subcycle_bridge_set_picogx_pref_dir_for_test({});
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }

  std::string image(const char* name) const {
    return (dir_ / "hd" / name).string();
  }
  // A blank 64K image in the master.
  void plug(const char* name) const {
    const Bytes blank(size_t{64} * 1024, 0);
    std::ofstream(image(name), std::ios::binary)
        .write(reinterpret_cast<const char*>(blank.data()),
               static_cast<std::streamsize>(blank.size()));
    g_symbiface.enabled = true;
    g_symbiface.ide_master.image_path = image(name);
  }
  static Bytes read(const std::string& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in),
            std::istreambuf_iterator<char>()};
  }
  static int sector(const std::string& file, size_t n) {
    const Bytes bytes = read(file);
    return bytes.size() < (n + 1) * 512 ? -1 : bytes[n * 512];
  }
  static void frames(int n) {
    uint8_t rows[16];
    std::fill(std::begin(rows), std::end(rows), uint8_t{0xFF});
    for (int i = 0; i < n; ++i) {
      subcycle_bridge_frame(rows, nullptr, /*limit=*/false);
      subcycle_bridge_debug_sync();
    }
  }
  static void order(uint8_t what) {
    subcycle_bridge_machine()->poke_mem(0x8000, what);
  }
  static void write_sector_1() {
    order(2);
    frames(2);
    ASSERT_TRUE(subcycle_bridge_ide_altered());
  }

  fs::path dir_;
  bool saved_enabled_ = false;
  bool saved_silicon_ = false;
  std::string saved_master_;
  std::string saved_dump_;
};

TEST_F(HostMediaTest, IdeWritesReachTheirFileOnARebuild) {
  plug("hd.img");
  TestBridgeRom rom(kIdeWriter);
  ASSERT_TRUE(rom.started());
  write_sector_1();
  subcycle_bridge_stop();
  EXPECT_EQ(0xA5, sector(image("hd.img"), 1));
  EXPECT_FALSE(subcycle_bridge_ide_altered());
}

TEST_F(HostMediaTest, AFullDiskLeavesTheIdeFileWholeAndKeepsTheWrites) {
  if (!ScopedFileSizeLimit::supported()) GTEST_SKIP() << "no file size limit";
  plug("hd.img");
  TestBridgeRom rom(kIdeWriter);
  ASSERT_TRUE(rom.started());
  write_sector_1();
  {
    const ScopedFileSizeLimit full(4096);
    ASSERT_TRUE(full.active());
    subcycle_bridge_stop();
  }
  EXPECT_EQ(size_t{64} * 1024, read(image("hd.img")).size());
  EXPECT_TRUE(subcycle_bridge_ide_altered()) << "a quit must still warn";
  ASSERT_TRUE(subcycle_bridge_start());
  frames(1);
  EXPECT_TRUE(subcycle_bridge_ide_altered());
  subcycle_bridge_stop();
  EXPECT_EQ(0xA5, sector(image("hd.img"), 1));
  EXPECT_FALSE(subcycle_bridge_ide_altered());
}

TEST_F(HostMediaTest, IdeWritesNoFileTookOutliveAnotherImageInTheDrive) {
  if (!ScopedFileSizeLimit::supported()) GTEST_SKIP() << "no file size limit";
  plug("hd.img");
  TestBridgeRom rom(kIdeWriter);
  ASSERT_TRUE(rom.started());
  write_sector_1();
  {
    const ScopedFileSizeLimit full(4096);
    subcycle_bridge_stop();
  }
  plug("other.img");
  ASSERT_TRUE(subcycle_bridge_start());
  EXPECT_EQ(size_t{64} * 1024, read(image("hd.img")).size());
  EXPECT_EQ(0xA5, sector(image("hd.img"), 1));
  EXPECT_EQ(0, sector(image("other.img"), 1));
}

#ifndef _WIN32
TEST_F(HostMediaTest, AnExitSavesIdeWritesElsewhereWhenTheirFileIsReadOnly) {
  plug("hd.img");
  TestBridgeRom rom(kIdeWriter);
  ASSERT_TRUE(rom.started());
  write_sector_1();
  fs::permissions(image("hd.img"), fs::perms::owner_read);
  if (std::ofstream(image("hd.img"), std::ios::app)) GTEST_SKIP() << "root";
  subcycle_bridge_write_back_discs();
  EXPECT_EQ(0, sector(image("hd.img"), 1));
  EXPECT_EQ(0xA5, sector(image("hd-2.img"), 1));
}
#endif

// The images are not part of a saved state, so loading one must not decide
// that they have nothing to save.
TEST_F(HostMediaTest, ALoadedStateDoesNotForgetIdeWrites) {
  plug("hd.img");
  TestBridgeRom rom(kIdeWriter);
  ASSERT_TRUE(rom.started());
  const Bytes before = subcycle_bridge_machine()->save_devices();
  write_sector_1();
  subcycle_bridge_machine()->load_devices(before);
  subcycle_bridge_stop();
  EXPECT_EQ(0xA5, sector(image("hd.img"), 1));
}

TEST_F(HostMediaTest, TheSpeedTestWritesToNoHardDisc) {
  plug("hd.img");
  TestBridgeRom rom(kIdeWriter);
  ASSERT_TRUE(rom.started());
  frames(1);
  order(1);  // the program is three frames short of writing sector 0
  subcycle_bridge_bench_request();
  frames(1);
  ASSERT_GE(subcycle_bridge_bench_running(), 0);
  write_sector_1();  // instead of that; the whole image is written back
  subcycle_bridge_stop();
  EXPECT_EQ(0xA5, sector(image("hd.img"), 1));
  EXPECT_EQ(0, sector(image("hd.img"), 0));
}

TEST_F(HostMediaTest, TheProgramRunsOnceUnderTheSpeedTest) {
  g_printed = 0;
  uint16_t was_addr = 0;
  const TxtOutputHook was = z80_get_txt_output_hook(&was_addr);
  z80_set_txt_output_hook([](uint8_t) { ++g_printed; }, 0xBB5A);
  {
    TestBridgeRom rom(kPrinter);
    ASSERT_TRUE(rom.started());
    frames(1);  // a new machine's first frame is a short one
    subcycle_bridge_bench_request();
    frames(1);
    const int first = subcycle_bridge_machine()->regs().hl;
    ASSERT_GT(first, 100);
    frames(3);
    const int fourth = subcycle_bridge_machine()->regs().hl;
    EXPECT_GT(fourth, 3 * first) << "every frame started from the same state";
    EXPECT_NEAR(fourth, g_printed, 1) << "the console got the samples' output";
  }
  z80_set_txt_output_hook(was, was_addr);
}

// A state loaded over a machine that ran on: the scheduler's memory of the
// bus is of the run that is gone, and must not stand for the loaded one. The
// states stop the program at places all over its 13 us loop.
TEST_F(HostMediaTest, ALoadedStateRunsOnTheSameWhateverRanBefore) {
  using Tier = subcycle::Machine::RunTier;
  TestBridgeRom rom(kPrinter);
  ASSERT_TRUE(rom.started());
  frames(2);
  subcycle::Machine* const m = subcycle_bridge_machine();
  const auto run = [m](const Bytes& from, Tier tier) {
    EXPECT_TRUE(m->load_devices(from));
    m->set_run_tier(tier);
    m->run_frame();
    return m->regs().hl;
  };
  std::vector<Bytes> states;  // one for every master cycle of the loop
  for (int cut = 0; cut < 13 * 16; ++cut) {
    states.push_back(m->save_devices());
    board_tick(m->board());
  }
  // Loaded in the middle of a memory access, after a run that ended on the
  // same address and strobes: the memory slept through the access.
  for (size_t from = 12; from < states.size(); from += 16) {
    const int want = run(states[from], Tier::Faithful);
    for (const size_t before : {from + 19, from + 18, from + 34}) {
      run(states[before % states.size()], Tier::Wake);
      EXPECT_EQ(want, run(states[from], Tier::Wake))
          << "cycle " << from << " after " << before;
    }
  }
}

TEST_F(HostMediaTest, TheSiliconDiscOutlivesTheProcess) {
  const std::string kept = (dir_ / "silicon-disc.ksdx").string();
  silicon_disc_keep_in(kept);
  g_silicon_disc.enabled = true;
  constexpr size_t kAt = 0x10000 + subcycle::Machine::kSiliconStart + 1234;
  TestBridgeRom rom(test_rom_red_border());
  ASSERT_TRUE(rom.started());
  subcycle_bridge_machine()->ram_write(kAt, 0x5A);
  subcycle_bridge_keep_silicon_disc();  // the exit
  subcycle_bridge_stop();
  silicon_disc_free(g_silicon_disc);  // the process is gone
  silicon_disc_keep_in(kept);
  g_silicon_disc.enabled = true;
  ASSERT_TRUE(subcycle_bridge_start());
  EXPECT_EQ(0x5A, subcycle_bridge_machine()->ram_read(kAt));
}

TEST_F(HostMediaTest, ABlankSiliconDiscMakesNoFile) {
  const std::string kept = (dir_ / "silicon-disc.ksdx").string();
  silicon_disc_keep_in(kept);
  g_silicon_disc.enabled = true;
  TestBridgeRom rom(test_rom_red_border());
  ASSERT_TRUE(rom.started());
  subcycle_bridge_stop();
  EXPECT_FALSE(fs::exists(kept));
}

TEST_F(HostMediaTest, AFileThatIsNoSiliconDiscIsLeftAlone) {
  const std::string kept = (dir_ / "silicon-disc.ksdx").string();
  std::ofstream(kept) << "a letter";
  silicon_disc_keep_in(kept);
  g_silicon_disc.enabled = true;
  TestBridgeRom rom(test_rom_red_border());
  ASSERT_TRUE(rom.started());
  subcycle_bridge_machine()->ram_write(
      0x10000 + subcycle::Machine::kSiliconStart, 1);
  subcycle_bridge_stop();
  const Bytes now = read(kept);
  EXPECT_EQ("a letter", std::string(now.begin(), now.end()));
}

}  // namespace
