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

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "hw/symbiface.h"
#include "hw_views.h"
#include "koncepcja.h"
#include "ram_fill.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"
#include "symbiface.h"
#include "video_plugin.h"

extern t_CPC CPC;
extern t_CRTC CRTC;
extern t_GateArray GateArray;
extern std::atomic<size_t> g_host_ram_bytes;
extern std::atomic<bool> g_machine_memory_ready;
extern byte* pbRAM;
extern byte* membank_read[4];
extern byte* membank_write[4];
extern video_plugin* vid_plugin;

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

// The Symbiface II switched on in Settings while the CPC runs.
class IdeMountTest : public RamFillBridgeTest {
 protected:
  void SetUp() override {
    RamFillBridgeTest::SetUp();
    saved_enabled_ = g_symbiface.enabled;
    saved_devices_ = CPC.devices;
    // The board is built without the images.
    g_symbiface.enabled = false;
    CPC.devices.ide_master = make_image("disc.img");
    CPC.devices.ide_slave.clear();
    m_ = start(128, image("zero", 128u * 1024), RunTier::Fast);
    ASSERT_NE(nullptr, m_);
    g_symbiface.enabled = true;
    subcycle_bridge_debug_sync();  // plugs the board in, as each frame does
  }
  void TearDown() override {
    stop();
    symbiface_cleanup();
    g_symbiface.enabled = saved_enabled_;
    CPC.devices = saved_devices_;
    RamFillBridgeTest::TearDown();
  }

  void stop() {
    if (started_) subcycle_bridge_stop();
    started_ = false;
  }

  std::string make_image(const char* name) const {
    std::string const path = (dir_ / name).string();
    std::ofstream(path, std::ios::binary) << std::string(1024, 'x');
    return path;
  }

  void out(uint16_t port, uint8_t val) const {
    const Device* dev = m_->symbiface();
    Bus in = bus_resting();
    in.cpu.addr = port;
    in.cpu.data = val;
    in.cpu.iorq = true;
    in.cpu.wr = true;
    Bus result = bus_resting();
    dev->tick(dev->self, &in, &result);
    in = bus_resting();
    dev->tick(dev->self, &in, &result);
  }

  // The CPC fills the master's sector 0 with `val`.
  void write_sector(uint8_t val) const {
    out(0xFD0E, 0xE0);  // LBA mode, master
    out(0xFD0A, 1);
    out(0xFD0B, 0);
    out(0xFD0C, 0);
    out(0xFD0D, 0);
    out(0xFD0F, 0x30);  // WRITE SECTORS
    for (int i = 0; i < 512; ++i) out(0xFD08, val);
  }

  // The host lets go of the master's file, so that a test can take it away on
  // Windows too. The board has its own copy of the image.
  static void release_file() {
    fclose(g_symbiface.ide_master.image);
    g_symbiface.ide_master.image = nullptr;
  }

  static std::string contents(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
  }

  static bool mount() {
    std::string failed;
    return koncpc_mount_ide_images(failed);
  }

  subcycle::Machine* m_ = nullptr;
  bool saved_enabled_ = false;
  t_DeviceConfig saved_devices_;
};

TEST_F(IdeMountTest, AnImageCanBeFittedWhileRunning) {
  Sf2Regs before{};
  sf2_peek(m_->symbiface(), &before);
  std::string failed;
  EXPECT_TRUE(koncpc_mount_ide_images(failed)) << failed;
  Sf2Regs after{};
  sf2_peek(m_->symbiface(), &after);
  EXPECT_NE(before.ide_status, after.ide_status) << "no drive on the board";

  // A missing file is named, not passed over, however often it is asked for.
  CPC.devices.ide_slave = (dir_ / "missing.img").string();
  for (int i = 0; i < 2; ++i) {
    failed.clear();
    EXPECT_FALSE(koncpc_mount_ide_images(failed)) << i;
    EXPECT_EQ(CPC.devices.ide_slave, failed) << i;
    EXPECT_FALSE(std::filesystem::exists(CPC.devices.ide_slave)) << i;
  }
}

TEST_F(IdeMountTest, MountingAgainKeepsWritesTheFileCannotTake) {
  std::string const file = CPC.devices.ide_master;
  ASSERT_TRUE(mount());
  write_sector(0x5A);
  ASSERT_TRUE(m_->symbiface_dirty());
  release_file();
  // A directory of that name: neither readable nor writable as a file.
  std::filesystem::remove(file);
  std::filesystem::create_directory(file);

  EXPECT_TRUE(mount());
  EXPECT_TRUE(m_->symbiface_dirty()) << "the write counts as saved";

  std::filesystem::remove(file);
  stop();  // saves
  EXPECT_EQ(std::string(512, 0x5A) + std::string(512, 'x'), contents(file));
}

TEST_F(IdeMountTest, MountingAgainKeepsADriveWhoseFileIsGone) {
  std::string const file = CPC.devices.ide_master;
  ASSERT_TRUE(mount());
  release_file();
  std::filesystem::remove(file);

  EXPECT_TRUE(mount());
  write_sector(0x5A);  // into the image the drive still has
  stop();
  EXPECT_EQ(std::string(512, 0x5A) + std::string(512, 'x'), contents(file));
}

TEST_F(IdeMountTest, AnotherImageWaitsForWritesTheOldFileCannotTake) {
  std::string const file = CPC.devices.ide_master;
  std::string const other = make_image("other.img");
  ASSERT_TRUE(mount());
  write_sector(0x5A);
  release_file();
  std::filesystem::remove(file);
  std::filesystem::create_directory(file);

  CPC.devices.ide_master = other;
  EXPECT_FALSE(mount());
  EXPECT_TRUE(subcycle_bridge_ide_altered()) << "the write counts as saved";

  // The file is writable again: now the images change places.
  std::filesystem::remove(file);
  EXPECT_TRUE(mount());
  EXPECT_FALSE(subcycle_bridge_ide_altered());
  EXPECT_EQ(std::string(512, 0x5A) + std::string(512, 'x'), contents(file));
  write_sector(0x33);
  stop();
  EXPECT_EQ(std::string(512, 0x33) + std::string(512, 'x'), contents(other));
}

// system.crtc_type outlives a reset and a rebuild of the machine.
TEST_F(RamFillBridgeTest, AChosenCrtcTypeStaysAfterAResetAndARebuild) {
  constexpr size_t kLen = 128u * 1024;
  std::vector<byte> host_ram(kLen);
  byte* const saved_ram = pbRAM;
  size_t const saved_ram_bytes = g_host_ram_bytes.load();
  bool const saved_ready = g_machine_memory_ready.load();
  video_plugin* const saved_plugin = vid_plugin;
  int const saved_choice = CPC.crtc_type;
  t_CRTC const saved_crtc = CRTC;
  t_GateArray const saved_gate_array = GateArray;
  byte* saved_read[4];
  byte* saved_write[4];
  std::copy_n(membank_read, 4, saved_read);
  std::copy_n(membank_write, 4, saved_write);
  video_plugin stub{};
  stub.set_palette = [](HostColor*) {};
  vid_plugin = &stub;
  pbRAM = host_ram.data();
  g_host_ram_bytes.store(kLen);
  g_machine_memory_ready.store(true);

  CPC.crtc_type = 0;  // a 6128 has type 1 unless told otherwise
  bool const built = start(128, image("zero", kLen), RunTier::Fast) != nullptr;
  if (built) {
    subcycle_bridge_debug_sync();  // the host's view of the board's chip
    EXPECT_EQ(0, CRTC.crtc_type) << "started";
    emulator_reset();
    EXPECT_EQ(0, CRTC.crtc_type) << "reset";
    subcycle_bridge_debug_sync();
    EXPECT_EQ(0, CRTC.crtc_type) << "reset, on the board";
    if (rebuild(128, image("zero", kLen), RunTier::Fast) != nullptr) {
      CRTC.crtc_type = 9;
      subcycle_bridge_debug_sync();
      EXPECT_EQ(0, CRTC.crtc_type) << "rebuilt";
    }
  }

  g_machine_memory_ready.store(saved_ready);
  g_host_ram_bytes.store(saved_ram_bytes);
  pbRAM = saved_ram;
  vid_plugin = saved_plugin;
  GateArray.RAM_bank = 255;  // rebuild the bank table: it points into host_ram
  ga_memory_manager();
  GateArray = saved_gate_array;
  std::copy_n(saved_read, 4, membank_read);
  std::copy_n(saved_write, 4, membank_write);
  CRTC = saved_crtc;
  CPC.crtc_type = saved_choice;
  EXPECT_TRUE(built);
}

}  // namespace
