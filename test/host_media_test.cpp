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

#include "emu_frame.h"
#include "file_size_limit.h"
#include "hw/fdc.h"
#include "hw/z80.h"
#include "keyboard.h"
#include "koncepcja.h"
#include "reset_host.h"
#include "scp_write.h"
#include "session_recording.h"
#include "silicon_disc.h"
#include "slotshandler.h"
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
// 1: calls TXT OUTPUT (&BB5A), then waits for &8001 to be 0 and does the same
// to sector 0.
const Bytes kIdeWriter = {
    0xF3, 0x31, 0x00, 0xC0,                    // DI : LD SP,&C000
    0x3E, 0xC9, 0x32, 0x5A, 0xBB,              // LD A,&C9 : LD (&BB5A),A
    0x3A, 0x00, 0x80, 0xFE, 0x02, 0x28, 0x11,  // wait: LD A,(&8000) : CP 2
    0xFE, 0x01, 0x20, 0xF5,                    // CP 1 : JR NZ,wait
    0xCD, 0x5A, 0xBB,                          // CALL &BB5A
    0x3A, 0x01, 0x80, 0xB7, 0x20, 0xFA,        // LD A,(&8001) : OR A : JR NZ
    0x16, 0x00, 0x18, 0x02, 0x16, 0x01,        // D = the sector
    0x01, 0x0A, 0xFD, 0x3E, 0x01, 0xED, 0x79, 0x0C, 0xED, 0x51, 0xAF, 0x0C,
    0xED, 0x79, 0x0C, 0xED, 0x79, 0x0C, 0x3E, 0xE0, 0xED, 0x79, 0x0C, 0x3E,
    0x30, 0xED, 0x79, 0x0E, 0x08, 0x3E, 0xA5, 0x16, 0x02, 0x1E, 0x00, 0xED,
    0x79, 0x1D, 0x20, 0xFB, 0x15, 0x20, 0xF8, 0x18, 0xFE};

// Starts the drive motor, waits for &8000 to be other than 0, sends the FDC
// the (&8002) bytes at &8100 (a command and its data), puts the 7 result bytes
// at &8200 and clears &8000.
const Bytes kFdcSender = {
    0xF3, 0x31, 0x00, 0xC0,                    // DI : LD SP,&C000
    0x01, 0x7E, 0xFA, 0x3E, 0x01, 0xED, 0x79,  // motor on
    0x3A, 0x00, 0x80, 0xB7, 0x28, 0xFA,        // wait: LD A,(&8000) : JR Z
    0x21, 0x00, 0x81, 0xED, 0x5B, 0x02, 0x80,  // LD HL,&8100 : LD DE,(&8002)
    0x01, 0x7E, 0xFB,                          // LD BC,&FB7E
    0xED, 0x78, 0x87, 0x30, 0xFB,              // send: until RQM
    0xFA, 0x31, 0x00,                          // JP M,result
    0x7E, 0x0C, 0xED, 0x79, 0x0D, 0x23,        // a byte to &FB7F
    0x1B, 0x7A, 0xB3, 0x20, 0xED,              // DEC DE : JR NZ,send
    0x00, 0x00, 0x00, 0x21, 0x00, 0x82, 0x16, 0x07,  // result: LD HL,&8200
    0xED, 0x78, 0x87, 0x30, 0xFB,                    // until RQM
    0x0C, 0xED, 0x78, 0x0D, 0x77, 0x23, 0x15, 0x20,
    0xF2, 0xAF, 0x32, 0x00, 0x80, 0x18, 0xC1};  // LD (&8000),0 : JR wait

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
    subcycle_bridge_bench_drop_for_test();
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

// Only the program's own run prints, and the hook then holds its write back:
// if sector 0 is written, a sample did it.
TEST_F(HostMediaTest, TheSpeedTestWritesToNoHardDisc) {
  uint16_t was_addr = 0;
  const TxtOutputHook was = z80_get_txt_output_hook(&was_addr);
  z80_set_txt_output_hook(
      [](uint8_t) { subcycle_bridge_machine()->poke_mem(0x8001, 1); }, 0xBB5A);
  plug("hd.img");
  {
    TestBridgeRom rom(kIdeWriter);
    ASSERT_TRUE(rom.started());
    frames(2);
    order(1);
    subcycle_bridge_bench_request();
    frames(1);
    EXPECT_EQ(1, subcycle_bridge_machine()->peek_mem(0x8001));
    EXPECT_FALSE(subcycle_bridge_ide_altered());
    subcycle_bridge_machine()->poke_mem(0x8001, 0);
    frames(2);
    EXPECT_TRUE(subcycle_bridge_ide_altered()) << "the program's own write";
  }
  z80_set_txt_output_hook(was, was_addr);
}

// Has the program send `command` to the FDC, with samples of the Speed Test
// before every frame or without, and returns the disc and the result bytes.
struct DiscRun {
  Bytes disc, result;
  bool moved = false;  // the image got another buffer on the way
};

class SpeedTestDiscTest : public HostMediaTest {
 protected:
  void SetUp() override {
    HostMediaTest::SetUp();
    saved_drive_ = CPC.driveA;
  }
  void TearDown() override {
    HostMediaTest::TearDown();
    CPC.driveA = saved_drive_;
  }

  // 40 tracks of 9 sectors (&C1-&C9), all &E5.
  static Bytes blank_disc(uint8_t tracks = 40) {
    constexpr size_t kTrack = 0x100 + (9 * 512);
    Bytes d(0x100 + (tracks * kTrack), 0);
    const std::string id = "MV - CPCEMU Disk-File\r\nDisk-Info\r\n";
    std::copy(id.begin(), id.end(), d.begin());
    d[0x30] = tracks;
    d[0x31] = 1;
    d[0x32] = kTrack & 0xFF;
    d[0x33] = kTrack >> 8;
    for (size_t t = 0; t < tracks; ++t) {
      uint8_t* th = d.data() + 0x100 + (t * kTrack);
      const std::string info = "Track-Info\r\n";
      std::copy(info.begin(), info.end(), th);
      th[0x10] = static_cast<uint8_t>(t);
      th[0x14] = 2;
      th[0x15] = 9;
      th[0x16] = 0x4E;
      th[0x17] = 0xE5;
      for (size_t i = 0; i < 9; ++i) {
        uint8_t* si = th + 0x18 + (8 * i);
        si[0] = static_cast<uint8_t>(t);
        si[2] = static_cast<uint8_t>(0xC1 + i);
        si[3] = 2;
        si[7] = 2;
      }
      std::fill(th + 0x100, th + kTrack, uint8_t{0xE5});
    }
    return d;
  }
  static Bytes format_track_0(uint8_t sectors) {
    Bytes c = {0x4D, 0, 2, sectors, 0x2A, 0x77};
    for (uint8_t i = 0; i < sectors; ++i) {
      const Bytes id = {0, 0, static_cast<uint8_t>(0xC1 + i), 2};
      c.insert(c.end(), id.begin(), id.end());
    }
    return c;
  }

  DiscRun run(const Bytes& medium, const char* ext, const Bytes& command,
              bool speed_test) const {
    const std::string name = (dir_ / (std::string("disc") + ext)).string();
    std::ofstream(name, std::ios::binary)
        .write(reinterpret_cast<const char*>(medium.data()),
               static_cast<std::streamsize>(medium.size()));
    CPC.driveA = t_slot{};
    CPC.driveA.file = name;
    DiscRun out;
    const TestBridgeRom rom(kFdcSender);
    EXPECT_TRUE(rom.started());
    if (!rom.started()) return out;
    subcycle::Machine* const m = subcycle_bridge_machine();
    FdcRegs fdc{};
    for (int i = 0; i < 100 && fdc.ready == 0; ++i) {  // the motor spins up
      frames(1);
      fdc_peek(m->fdc(), &fdc);
    }
    for (size_t i = 0; i < command.size(); ++i)
      m->poke_mem(static_cast<uint16_t>(0x8100 + i), command[i]);
    m->poke_mem(0x8002, static_cast<uint8_t>(command.size() & 0xFF));
    m->poke_mem(0x8003, static_cast<uint8_t>(command.size() >> 8));
    size_t len = 0;
    const uint8_t* const was = fdc_media_image_unit(m->fdc(), 0, len);
    order(1);
    int n = 0;
    for (; n < 60 && m->peek_mem(0x8000) != 0; ++n) {
      if (speed_test) subcycle_bridge_bench_request();
      frames(1);
    }
    EXPECT_GT(n, 1) << "no sample fell into the command";
    EXPECT_EQ(0, m->peek_mem(0x8000)) << "the command never ended";
    const uint8_t* image = fdc_media_image_unit(m->fdc(), 0, len);
    out.moved = image != was;
    if (image != nullptr) out.disc.assign(image, image + len);
    for (uint16_t i = 0; i < 7; ++i)
      out.result.push_back(m->peek_mem(static_cast<uint16_t>(0x8200 + i)));
    return out;
  }

 private:
  t_slot saved_drive_;
};

struct DiscJob {
  const char* name;
  const char* ext;
  Bytes medium, command;
  size_t changes_at;   // where in the disc the command shows, 0: anywhere
  bool grows = false;  // past the image's buffer, which has to move
};

TEST_F(SpeedTestDiscTest, WritesAndFormatsGoThrough) {
  const Bytes dsk = blank_disc();
  const Bytes scp =
      scp_from_disk(nullptr, 0, dsk.data(), dsk.size(), nullptr, 0);
  ASSERT_FALSE(scp.empty());
  Bytes write = {0x45, 0, 0, 0, 0xC3, 2, 0xC3, 0x2A, 0xFF};
  write.insert(write.end(), 512, 0x99);
  const std::vector<DiscJob> jobs = {
      {"write", ".dsk", dsk, write, 0x200 + (2 * 512)},
      {"format", ".dsk", dsk, format_track_0(9), 0x200},
      // More sectors than the track has room for: the FORMAT of a sample moves
      // the image to another buffer. The disc is read in one piece (under 64K),
      // so the buffer it is in has nothing to spare.
      {"longer format", ".dsk", blank_disc(10), format_track_0(10), 0, true},
      // A flux disc takes writes in an image the machine holds.
      {"flux format", ".scp", scp, format_track_0(9), 0x200},
  };
  std::vector<DiscRun> want;  // all of them before the first sample
  want.reserve(jobs.size());
  for (const DiscJob& j : jobs)
    want.push_back(run(j.medium, j.ext, j.command, false));
  for (size_t i = 0; i < jobs.size(); ++i) {
    const DiscJob& j = jobs[i];
    SCOPED_TRACE(j.name);
    ASSERT_GT(want[i].disc.size(), 0x200U + (9 * 512));
    if (j.changes_at != 0) {
      EXPECT_EQ(j.command[0] == 0x45 ? 0x99 : 0x77, want[i].disc[j.changes_at]);
    }
    const DiscRun got = run(j.medium, j.ext, j.command, true);
    EXPECT_TRUE(want[i].disc == got.disc) << "the disc differs";
    EXPECT_EQ(want[i].result, got.result);
    if (j.grows) {
      EXPECT_TRUE(got.moved) << "the image had room to spare";
    }
  }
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

// Counts in A and strobes every value out to the printer.
TEST_F(HostMediaTest, TheSpeedTestPrintsNothing) {
  const Bytes strobes = {0xF3, 0x01, 0x00, 0xEF,  // DI : LD BC,&EF00
                         0xAF,                    // XOR A
                         0x3C, 0xE6, 0x7F,        // INC A : AND &7F
                         0xED, 0x79,              // OUT (C),A
                         0xF6, 0x80, 0xED, 0x79,  // OR &80 : OUT (C),A
                         0x18, 0xF5};             // JR -11
  const std::string file = (dir_ / "printer.txt").string();
  FILE* const was = pfoPrinter;
  pfoPrinter = fopen(file.c_str(), "wb");
  ASSERT_NE(nullptr, pfoPrinter);
  {
    TestBridgeRom rom(strobes);
    EXPECT_TRUE(rom.started());
    if (rom.started()) {
      frames(2);
      subcycle_bridge_bench_request();
      frames(3);
    }
  }
  EXPECT_EQ(0, fclose(pfoPrinter));
  pfoPrinter = was;
  const Bytes printed = read(file);
  ASSERT_GT(printed.size(), 1000U);
  size_t jumps = 0;
  for (size_t i = 1; i < printed.size(); ++i)
    if (printed[i] != ((printed[i - 1] + 1) & 0x7F)) ++jumps;
  EXPECT_EQ(0U, jumps) << "bytes the program did not send, or lost ones";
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

TEST_F(HostMediaTest, ASiliconDiscKeptElsewhereIsBroughtAlong) {
  namespace fs = std::filesystem;
  const char* const name = "silicon-disc.ksdx";
  const fs::path beside = dir_ / "beside";
  const fs::path prefs = dir_ / "prefs";
  const auto put = [&](const fs::path& folder, const char* text) {
    fs::create_directories(folder);
    std::ofstream(folder / name) << text;
  };
  const auto text_in = [&](const fs::path& folder) {
    std::ifstream in(folder / name);
    return std::string(std::istreambuf_iterator<char>(in), {});
  };
  const auto adopt = [&](const fs::path& to) {
    fs::create_directories(to);
    return silicon_disc_adopt({{}, beside, prefs}, name, to / name);
  };
  EXPECT_FALSE(adopt(dir_ / "none"));
  EXPECT_TRUE(fs::is_empty(dir_ / "none"));

  put(prefs, "prefs");
  EXPECT_TRUE(adopt(dir_ / "a"));
  EXPECT_EQ("prefs", text_in(dir_ / "a"));

  put(beside, "beside");
  constexpr fs::perms kWrite =
      fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write;
  fs::permissions(beside / name, kWrite, fs::perm_options::remove);
  EXPECT_TRUE(adopt(dir_ / "b"));
  EXPECT_EQ("beside", text_in(dir_ / "b")) << "the first place wins";
  EXPECT_NE(fs::perms::none, fs::status(dir_ / "b" / name).permissions() &
                                 fs::perms::owner_write);
  fs::permissions(beside / name, fs::perms::owner_write, fs::perm_options::add);

  EXPECT_FALSE(adopt(dir_ / "a"));
  EXPECT_EQ("prefs", text_in(dir_ / "a")) << "the one there was replaced";

  if (!ScopedFileSizeLimit::supported()) return;
  put(beside, std::string(40000, 'x').c_str());
  bool copied = true;
  {
    const ScopedFileSizeLimit full(4096);
    ASSERT_TRUE(full.active());
    copied = adopt(dir_ / "full");
  }
  EXPECT_FALSE(copied);
  EXPECT_TRUE(fs::is_empty(dir_ / "full"));
}

TEST_F(HostMediaTest, AFailedSiliconDiscCopyStillRestoresTheOriginal) {
  if (!ScopedFileSizeLimit::supported()) GTEST_SKIP() << "no file size limit";
  const char* const name = "silicon-disc.ksdx";
  const auto kept = dir_ / "hd" / name;
  silicon_disc_init(g_silicon_disc);
  g_silicon_disc.data[13] = 0x5A;
  ASSERT_TRUE(silicon_disc_save(g_silicon_disc, (dir_ / name).string()));
  silicon_disc_clear(g_silicon_disc);
  {
    const ScopedFileSizeLimit full(4096);
    ASSERT_TRUE(full.active());
    ASSERT_FALSE(silicon_disc_adopt({dir_}, name, kept));
  }
  ASSERT_FALSE(fs::exists(kept));
  silicon_disc_restore(g_silicon_disc);
  EXPECT_EQ(0x5A, g_silicon_disc.data[13]);
  g_silicon_disc.data[27] = 0x33;
  silicon_disc_store(g_silicon_disc);
  silicon_disc_clear(g_silicon_disc);
  silicon_disc_keep_in(kept.string());
  silicon_disc_restore(g_silicon_disc);
  EXPECT_EQ(0x5A, g_silicon_disc.data[13]);
  EXPECT_EQ(0x33, g_silicon_disc.data[27]);
  ASSERT_TRUE(silicon_disc_load(g_silicon_disc, (dir_ / name).string()));
  EXPECT_EQ(0, g_silicon_disc.data[27]);
}

TEST_F(HostMediaTest, ASnapshotLeavesTheSiliconDiscAlone) {
  g_silicon_disc.enabled = true;
  constexpr size_t kFirst = 0x10000 + subcycle::Machine::kSiliconStart;
  constexpr size_t kLast = 0x10000 + subcycle::Machine::kSiliconEnd - 1;
  TestBridgeRom rom(test_rom_red_border());
  ASSERT_TRUE(rom.started());
  subcycle::Machine* const m = subcycle_bridge_machine();
  const std::string sna = (dir_ / "old.sna").string();
  m->ram_write(kFirst - 1, 0x11);
  ASSERT_EQ(0, snapshot_save(sna));
  for (const size_t at : {kFirst - 1, kFirst, kLast}) m->ram_write(at, 0x5A);
  ASSERT_EQ(0, snapshot_load(sna));
  EXPECT_EQ(0x11, m->ram_read(kFirst - 1)) << "ordinary RAM is the snapshot's";
  EXPECT_EQ(0x5A, m->ram_read(kFirst));
  EXPECT_EQ(0x5A, m->ram_read(kLast));
}

// A replay reads the disc as it was recorded; the user's disc comes back
// however the replay ends, and only that one reaches the file.
TEST_F(HostMediaTest, AReplayRunsOnTheRecordedSiliconDisc) {
  const std::string kept = (dir_ / "silicon-disc.ksdx").string();
  silicon_disc_keep_in(kept);
  g_silicon_disc.enabled = true;
  constexpr size_t kFirst = 0x10000 + subcycle::Machine::kSiliconStart;
  constexpr size_t kLast = 0x10000 + subcycle::Machine::kSiliconEnd - 1;
  TestBridgeRom rom(test_rom_red_border());
  ASSERT_TRUE(rom.started());
  const auto fill = [](uint8_t value) {
    for (const size_t at : {kFirst, kLast})
      subcycle_bridge_machine()->ram_write(at, value);
  };
  const auto holds = [](uint8_t value) {
    const subcycle::Machine* const m = subcycle_bridge_machine();
    return m->ram_read(kFirst) == value && m->ram_read(kLast) == value;
  };
  const std::string ksr = (dir_ / "run.ksr").string();
  fill(0xAA);
  ASSERT_EQ(SessionStart::Ok, session_start_recording(ksr));
  for (int i = 0; i < 2; ++i) g_session.record_frame_sync();
  ASSERT_TRUE(session_stop());
  fill(0x55);

  ASSERT_EQ(SessionStart::Ok, session_start_playback(ksr));
  EXPECT_TRUE(holds(0xAA));
  fill(0x77);  // the replayed program saves a file
  ASSERT_TRUE(session_stop());
  EXPECT_TRUE(holds(0x55)) << "stopped";

  ASSERT_EQ(SessionStart::Ok, session_start_playback(ksr));
  emu_run_frame();
  EXPECT_EQ(SessionState::PLAYING, g_session.state());
  EXPECT_TRUE(holds(0xAA));
  emu_run_frame();
  EXPECT_EQ(SessionState::IDLE, g_session.state());
  EXPECT_TRUE(holds(0x55)) << "ran out";

  ASSERT_EQ(SessionStart::Ok, session_start_playback(ksr));
  subcycle_bridge_silicon_disc_copy_in(Bytes(SILICON_DISC_SIZE, 0x66).data());
  ASSERT_TRUE(session_stop());
  EXPECT_TRUE(holds(0x66)) << "a disc loaded meanwhile is the user's";

  ASSERT_EQ(SessionStart::Ok, session_start_playback(ksr));
  subcycle_bridge_stop();  // a rebuild, or the exit
  const Bytes file = read(kept);
  ASSERT_EQ(8 + SILICON_DISC_SIZE, file.size());
  EXPECT_EQ(0x66, file[8]);
  EXPECT_EQ(0x66, file.back());
  EXPECT_TRUE(session_stop());
}

// The recording stops with SHIFT and A down, so no release of them is in it.
TEST_F(HostMediaTest, AReplayLeavesNoKeyDownHoweverItEnds) {
  g_silicon_disc.enabled = true;
  TestBridgeRom rom(test_rom_red_border());
  ASSERT_TRUE(rom.started());
  const std::string ksr = (dir_ / "run.ksr").string();
  const std::string sna = (dir_ / "users.sna").string();
  ASSERT_EQ(0, snapshot_save(sna));
  uint8_t rows[16];
  std::fill(std::begin(rows), std::end(rows), uint8_t{0xFF});
  rows[2] = 0xDF;
  rows[8] = 0xDF;
  ASSERT_EQ(SessionStart::Ok, session_start_recording(ksr));
  g_session.record_keys(rows);
  for (int i = 0; i < 2; ++i) g_session.record_frame_sync();
  ASSERT_TRUE(session_stop());

  kbd_matrix_release_all(keyboard_matrix);
  const auto play_first_frame = [&] {
    ASSERT_EQ(SessionStart::Ok, session_start_playback(ksr));
    emu_run_frame();
    ASSERT_EQ(SessionState::PLAYING, g_session.state());
    ASSERT_EQ(0xDF, keyboard_matrix[2].load());
    ASSERT_EQ(0xDF, keyboard_matrix[8].load());
  };
  const auto expect_no_key_down = [](const char* ending) {
    EXPECT_EQ(SessionState::IDLE, g_session.state()) << ending;
    byte now[kKbdMatrixRows];
    kbd_matrix_read(keyboard_matrix, now);
    for (const byte row : now) EXPECT_EQ(0xFF, row) << ending;
  };

  ASSERT_NO_FATAL_FAILURE(play_first_frame());
  ASSERT_EQ(0, snapshot_load(sna));
  expect_no_key_down("snapshot loaded");

  ASSERT_NO_FATAL_FAILURE(play_first_frame());
  ASSERT_TRUE(session_stop());
  expect_no_key_down("stopped");

  ASSERT_NO_FATAL_FAILURE(play_first_frame());
  emu_run_frame();
  expect_no_key_down("ran out");
  kbd_matrix_release_all(keyboard_matrix);
}

// What the user saves after a reset or a loaded snapshot is not the replay's.
TEST_F(HostMediaTest, AResetOrALoadedSnapshotEndsTheReplay) {
  g_silicon_disc.enabled = true;
  constexpr size_t kAt = 0x10000 + subcycle::Machine::kSiliconStart;
  TestBridgeRom rom(test_rom_red_border());
  ASSERT_TRUE(rom.started());
  subcycle::Machine* const m = subcycle_bridge_machine();
  const std::string ksr = (dir_ / "run.ksr").string();
  const std::string sna = (dir_ / "users.sna").string();
  const std::string bad = (dir_ / "bad.sna").string();
  std::ofstream(bad) << "not a snapshot";
  ASSERT_EQ(0, snapshot_save(sna));
  m->ram_write(kAt, 0xAA);
  ASSERT_EQ(SessionStart::Ok, session_start_recording(ksr));
  g_session.record_frame_sync();
  ASSERT_TRUE(session_stop());

  m->ram_write(kAt, 0x55);
  ASSERT_EQ(SessionStart::Ok, session_start_playback(ksr));
  ASSERT_NE(0, snapshot_load(bad));
  EXPECT_EQ(SessionState::PLAYING, g_session.state()) << "nothing was loaded";
  EXPECT_EQ(0xAA, m->ram_read(kAt));
  ASSERT_EQ(0, snapshot_load(sna));
  EXPECT_EQ(SessionState::IDLE, g_session.state());
  EXPECT_EQ(0x55, m->ram_read(kAt));
  m->ram_write(kAt, 0x66);
  ASSERT_TRUE(session_stop());
  EXPECT_EQ(0x66, m->ram_read(kAt));

  ASSERT_EQ(SessionStart::Ok, session_start_playback(ksr));
  {
    ResetHost const host(size_t{128} * 1024);
    emulator_reset();
  }
  EXPECT_EQ(SessionState::IDLE, g_session.state());
  EXPECT_EQ(0x66, m->ram_read(kAt));
  m->ram_write(kAt, 0x77);
  ASSERT_TRUE(session_stop());
  EXPECT_EQ(0x77, m->ram_read(kAt));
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
