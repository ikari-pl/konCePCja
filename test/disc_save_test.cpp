// What a drive holds is somebody's work: nothing a program wrote to a disc may
// vanish when the disc is loaded again, ejected, swapped, or its machine is
// rebuilt or quit, whatever the file it came from can take.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#include "disk_format.h"
#include "disk_sector_editor.h"
#include "file_size_limit.h"
#include "flux_save.h"
#include "hfe_write.h"
#include "hw/fdc.h"
#include "hw/tape.h"
#include "ipc_mru.h"
#include "koncepcja.h"
#include "mfm_encode.h"
#include "slotshandler.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"
#include "test_bridge_rom.h"

extern t_drive driveA;
extern t_drive driveB;
extern std::vector<byte> pbTapeImage;

namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

constexpr uint8_t kSector = 0xC1;

class DiscSaveTest : public testing::Test {
 protected:
  void SetUp() override {
    dir_ = fs::temp_directory_path() /
           ("koncpc_disc_save_" +
            std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir_ / "discs");
    saved_a_ = CPC.driveA;
    saved_b_ = CPC.driveB;
    saved_tape_ = CPC.tape;
    saved_dump_ = CPC.sdump_dir;
    saved_mru_ = CPC.mru_disks;
    CPC.driveA = t_slot{};
    CPC.driveA.drive = DRIVE::DSK_A;
    CPC.driveB = t_slot{};
    CPC.driveB.drive = DRIVE::DSK_B;
    CPC.tape = t_slot{};
    CPC.tape.drive = DRIVE::TAPE;
    CPC.sdump_dir = (dir_ / "rescue").string();
    // Never the user's own preferences folder: a file is in its place.
    std::ofstream(dir_ / "blocker") << "x";
    subcycle_bridge_set_picogx_pref_dir_for_test(
        (dir_ / "blocker" / "pref").string());
    dsk_eject_host(&driveA);
    dsk_eject_host(&driveB);
    pbTapeImage.clear();
  }

  void TearDown() override {
    CPC.sdump_dir = (dir_ / "rescue").string();  // an unsaved disc goes there
    if (subcycle_bridge_active()) {
      subcycle_bridge_write_back_discs();
      subcycle_bridge_stop();
    }
    ipc_mru_apply_staged(false);
    dsk_eject_host(&driveA);
    dsk_eject_host(&driveB);
    pbTapeImage.clear();
    CPC.driveA = saved_a_;
    CPC.driveB = saved_b_;
    CPC.tape = saved_tape_;
    CPC.sdump_dir = saved_dump_;
    CPC.mru_disks = saved_mru_;
    subcycle_bridge_set_picogx_pref_dir_for_test({});
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }

  std::string path(const char* name) const {
    return (dir_ / "discs" / name).string();
  }
  std::string new_disc(const char* name,
                       DiskBacking backing = DiskBacking::Sector) const {
    EXPECT_EQ("", disk_create_new(path(name), "data", backing));
    return path(name);
  }
  static t_slot& slot(int unit) { return unit == 0 ? CPC.driveA : CPC.driveB; }
  static t_drive& host(int unit) { return unit == 0 ? driveA : driveB; }

  // A load as every caller makes it, and the frame boundary after it.
  static void queue(int unit, const std::string& file) {
    ASSERT_EQ(0, disc_insert(slot(unit), file)) << file;
  }
  static void load(int unit, const std::string& file) {
    queue(unit, file);
    subcycle_bridge_apply_pending_media();
  }
  static void eject(int unit) {
    dsk_eject(&host(unit));
    subcycle_bridge_apply_pending_media();
    slot(unit).file.clear();
  }

  static void write(int unit, unsigned track, uint8_t value) {
    ASSERT_TRUE(subcycle_bridge_pull_drive_view(static_cast<uint8_t>(unit)));
    ASSERT_EQ("", disk_sector_write(&host(unit), track, 0, kSector,
                                    Bytes(512, value)));
    ASSERT_TRUE(subcycle_bridge_push_drive_view(static_cast<uint8_t>(unit)));
  }
  static int first_byte(t_drive& drive, unsigned track) {
    std::string err;
    const Bytes data = disk_sector_read(&drive, track, 0, kSector, err);
    return data.empty() ? -1 : data[0];
  }
  // The byte `write` put on `track` of the disc in the machine's drive.
  static int in_drive(int unit, unsigned track) {
    if (!subcycle_bridge_pull_drive_view(static_cast<uint8_t>(unit))) return -1;
    return first_byte(host(unit), track);
  }
  static Bytes read(const std::string& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in),
            std::istreambuf_iterator<char>()};
  }
  // The same, of the disc a .dsk file holds.
  static int in_file(const std::string& file, unsigned track) {
    const Bytes bytes = read(file);
    t_drive drive{};
    if (dsk_load_bytes(bytes.data(), bytes.size(), &drive) != 0) return -1;
    const int value = first_byte(drive, track);
    dsk_eject_host(&drive);
    return value;
  }
  static size_t files_in(const fs::path& dir) {
    std::error_code ec;
    size_t n = 0;
    for (fs::directory_iterator it(dir, ec), end; it != end; it.increment(ec))
      ++n;
    return n;
  }
  static bool tape_attached() {
    TapeRegs regs{};
    tape_peek(subcycle_bridge_machine()->tape(), &regs);
    return regs.attached != 0;
  }
  // One pause block, enough to be a tape.
  std::string new_tape() const {
    const char cdt[] = {'Z', 'X', 'T', 'a',  'p',  'e',  '!',
                        26,  1,   20,  0x20, 0x01, 0x00, 0};
    std::ofstream(path("t.cdt"), std::ios::binary).write(cdt, 13);
    return path("t.cdt");
  }

  // Nothing can be written: not the discs' folder, not the rescue one.
  void unplug_every_folder() {
    fs::rename(dir_ / "discs", dir_ / "gone");
    CPC.sdump_dir = (dir_ / "blocker" / "rescue").string();
  }
  void plug_the_discs_back() { fs::rename(dir_ / "gone", dir_ / "discs"); }

  fs::path dir_;

 private:
  t_slot saved_a_, saved_b_, saved_tape_;
  std::string saved_dump_;
  std::vector<std::string> saved_mru_;
};

TEST_F(DiscSaveTest, EveryMediumLoadedWhilePausedArrives) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  queue(0, new_disc("a.dsk"));
  queue(1, new_disc("b.dsk"));
  ASSERT_EQ(0, tape_deck_insert(CPC.tape, new_tape()));
  subcycle_bridge_apply_pending_media();
  EXPECT_EQ(0xE5, in_drive(0, 0));
  EXPECT_EQ(0xE5, in_drive(1, 0));
  EXPECT_TRUE(tape_attached());
}

TEST_F(DiscSaveTest, ATapeLoadedBeforeTheMachineIsInItsDeck) {
  ASSERT_EQ(0, tape_deck_insert(CPC.tape, new_tape()));
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  EXPECT_TRUE(tape_attached());
  subcycle_bridge_stop();  // a rebuild
  ASSERT_TRUE(subcycle_bridge_start());
  EXPECT_TRUE(tape_attached());
  tape_eject();
  subcycle_bridge_stop();
  ASSERT_TRUE(subcycle_bridge_start());
  EXPECT_FALSE(tape_attached());
}

TEST_F(DiscSaveTest, LoadingTheDiscInTheDriveAgainKeepsItsWrites) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  const std::string a = new_disc("a.dsk");
  load(0, a);
  write(0, 39, 77);
  load(0, a);
  EXPECT_EQ(77, in_drive(0, 39));
  write(0, 38, 66);
  eject(0);
  EXPECT_EQ(77, in_file(a, 39));
  EXPECT_EQ(66, in_file(a, 38));
  EXPECT_EQ(1u, files_in(dir_ / "discs"));
}

TEST_F(DiscSaveTest, ADiscAlsoLoadedInTheOtherDriveKeepsBothSetsOfWrites) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  const std::string a = new_disc("a.dsk");
  load(0, a);
  write(0, 39, 77);
  load(1, a);
  EXPECT_EQ(77, in_drive(1, 39));
  write(0, 38, 66);
  write(1, 37, 55);
  eject(0);
  eject(1);
  EXPECT_EQ(66, in_file(a, 38));
  EXPECT_EQ(55, in_file(path("a-2.dsk"), 37));
}

TEST_F(DiscSaveTest, ANewFileUnderTheDiscsNameIsNotOverwritten) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  const std::string a = new_disc("a.dsk");
  load(0, a);
  write(0, 39, 77);
  fs::remove(a);
  ASSERT_EQ("", disk_create_new(a, "vendor"));  // New Disk over it
  const Bytes blank = read(a);
  load(0, a);
  EXPECT_EQ(blank, read(a));
  EXPECT_EQ(77, in_file(path("a-2.dsk"), 39));
}

TEST_F(DiscSaveTest, AFormatAfterAPausedLoadLeavesTheOutgoingDisc) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  const std::string a = new_disc("a.dsk");
  const std::string b = new_disc("b.dsk");
  load(0, a);
  write(0, 39, 77);
  queue(0, b);
  ASSERT_EQ("", disk_format_drive('A', "vendor"));
  subcycle_bridge_apply_pending_media();
  eject(0);
  EXPECT_EQ(77, in_file(a, 39));
}

TEST_F(DiscSaveTest, AReadOnlyFileIsLeftAloneAndTheDiscSavedBesideIt) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  const std::string a = new_disc("a.dsk");
  const Bytes before = read(a);
  load(0, a);
  write(0, 39, 77);
  fs::permissions(a, fs::perms::owner_read);
  const bool enforced = !std::ofstream(a, std::ios::app).is_open();
  eject(0);
  fs::permissions(a, fs::perms::owner_all);
  if (!enforced) GTEST_SKIP() << "this user writes read-only files";
  EXPECT_EQ(before, read(a));
  EXPECT_EQ(77, in_file(path("a-2.dsk"), 39));
  ipc_mru_apply_staged(false);
  ASSERT_FALSE(CPC.mru_disks.empty());
  EXPECT_EQ(fs::path(ipc_mru_canonical_path(path("a-2.dsk"))),
            fs::path(CPC.mru_disks.front()));
}

TEST_F(DiscSaveTest, ADiscWhoseFolderIsGoneIsSavedInTheExportFolder) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  load(0, new_disc("a.dsk"));
  write(0, 39, 77);
  fs::remove_all(dir_ / "discs");
  subcycle_bridge_stop();  // a rebuild: the drive must find it again
  const std::string rescued = (dir_ / "rescue" / "a.dsk").string();
  EXPECT_EQ(77, in_file(rescued, 39));
  EXPECT_EQ(fs::path(rescued), fs::path(CPC.driveA.file));
  ASSERT_TRUE(subcycle_bridge_start());
  EXPECT_EQ(77, in_drive(0, 39));
}

TEST_F(DiscSaveTest, ADiscWithNoFileIsSavedInTheExportFolder) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  ASSERT_EQ("", disk_format_drive('A', "data"));
  write(0, 39, 77);
  eject(0);
  EXPECT_EQ(77, in_file((dir_ / "rescue" / "disk-a.dsk").string(), 39));
}

TEST_F(DiscSaveTest, SaveAsGivesADiscWithNoFileItsFile) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  ASSERT_EQ("", disk_format_drive('A', "data"));
  std::string err;
  ASSERT_TRUE(flux_save_to_file(0, SaveFormat::Dsk, path("mine.dsk"), err));
  write(0, 39, 77);
  ASSERT_TRUE(flux_save_to_file(0, SaveFormat::Dsk, path("mine.dsk"), err));
  write(0, 38, 66);
  eject(0);
  EXPECT_EQ(77, in_file(path("mine.dsk"), 39));
  EXPECT_EQ(66, in_file(path("mine.dsk"), 38));
  EXPECT_EQ(0u, files_in(dir_ / "rescue"));
  EXPECT_EQ(1u, files_in(dir_ / "discs"));
}

TEST_F(DiscSaveTest, ADiscNoFileTakesIsKeptAndSavedLater) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  load(0, new_disc("a.dsk"));
  write(0, 39, 77);
  unplug_every_folder();
  eject(0);
  EXPECT_TRUE(driveA.altered) << "a quit must still warn";
  plug_the_discs_back();
  subcycle_bridge_write_back_discs();  // the exit
  EXPECT_EQ(77, in_file(path("a.dsk"), 39));
}

TEST_F(DiscSaveTest, ADiscNoFileTakesSurvivesARebuild) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  load(0, new_disc("a.dsk"));
  write(0, 39, 77);
  unplug_every_folder();
  subcycle_bridge_stop();
  plug_the_discs_back();
  ASSERT_TRUE(subcycle_bridge_start());
  EXPECT_EQ(77, in_drive(0, 39));
  EXPECT_NE(0, fdc_media_dirty_unit(subcycle_bridge_fdc(), 0));
  eject(0);
  EXPECT_EQ(77, in_file(path("a.dsk"), 39));
}

TEST_F(DiscSaveTest, ADiscNoFileTookGoesBackInTheDriveWithItsWrites) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  load(0, new_disc("a.dsk"));
  write(0, 39, 77);
  unplug_every_folder();
  eject(0);
  plug_the_discs_back();
  load(0, path("a.dsk"));
  EXPECT_EQ(77, in_drive(0, 39));
  EXPECT_NE(0, fdc_media_dirty_unit(subcycle_bridge_fdc(), 0));
}

TEST_F(DiscSaveTest, AFullDiskLeavesTheOldFileWhole) {
  if (!ScopedFileSizeLimit::supported()) GTEST_SKIP() << "no file size limit";
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  const std::string a = new_disc("a.dsk");
  const Bytes before = read(a);
  load(0, a);
  write(0, 39, 77);
  {
    const ScopedFileSizeLimit full(4096);
    ASSERT_TRUE(full.active());
    eject(0);
  }
  EXPECT_EQ(before.size(), read(a).size());
  EXPECT_NE(-1, in_file(a, 0)) << "the original is no disc any more";
  EXPECT_EQ(1u, files_in(dir_ / "discs")) << "a partial file was left behind";
  subcycle_bridge_write_back_discs();
  EXPECT_EQ(77, in_file(a, 39));
}

TEST_F(DiscSaveTest, FluxDiscsGoBackToTheirOwnFile) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  const std::string scp = new_disc("f.scp", DiskBacking::Flux);
  load(0, scp);
  std::string err;
  ASSERT_TRUE(flux_save_to_file(0, SaveFormat::Hfe, path("h.hfe"), err)) << err;
  for (const std::string& file : {scp, path("h.hfe")}) {
    load(0, file);
    write(0, 39, 77);
    load(0, file);  // the same disc again
    EXPECT_EQ(77, in_drive(0, 39)) << file;
    write(0, 38, 66);
    subcycle_bridge_stop();
    ASSERT_TRUE(subcycle_bridge_start());
    EXPECT_EQ(77, in_drive(0, 39)) << file;
    EXPECT_EQ(66, in_drive(0, 38)) << file;
    write(0, 37, 55);
    eject(0);
    load(0, file);
    EXPECT_EQ(77, in_drive(0, 39)) << file;
    EXPECT_EQ(66, in_drive(0, 38)) << file;
    EXPECT_EQ(55, in_drive(0, 37)) << file;
  }
  EXPECT_EQ(2u, files_in(dir_ / "discs"));
}

TEST_F(DiscSaveTest, AFluxDumpThatWouldLoseAPartIsLeftAlone) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  const std::string scp = new_disc("two.scp", DiskBacking::Flux);
  Bytes dump = read(scp);
  std::copy_n(dump.begin() + 0x10, 4, dump.begin() + 0x14);  // side 1 too
  std::ofstream(scp, std::ios::binary)
      .write(reinterpret_cast<const char*>(dump.data()),
             static_cast<std::streamsize>(dump.size()));
  load(0, scp);
  write(0, 39, 77);
  eject(0);
  EXPECT_EQ(dump, read(scp));
  load(0, path("two-2.scp"));
  EXPECT_EQ(77, in_drive(0, 39));
}

TEST_F(DiscSaveTest, AFluxTrackNobodyWroteKeepsItsFlux) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  ASSERT_EQ("", disk_format_drive('B', "data"));
  Bytes dsk;
  ASSERT_EQ(0, dsk_to_bytes(&driveB, dsk));
  std::vector<t_mfm_track> tracks = mfm_tracks_from_dsk(dsk.data(), dsk.size());
  for (t_mfm_track& track : tracks) track.push_back(track.front());  // 2 revs
  const Bytes dump = scp_from_mfm_tracks(tracks);
  ASSERT_FALSE(dump.empty());
  std::ofstream(path("d.scp"), std::ios::binary)
      .write(reinterpret_cast<const char*>(dump.data()),
             static_cast<std::streamsize>(dump.size()));
  load(0, path("d.scp"));
  write(0, 39, 77);
  // What a WRITE DATA from the CPC marks: the track it wrote.
  int ntracks = 0;
  bool* written =
      const_cast<bool*>(fdc_media_track_dirty(subcycle_bridge_fdc(), ntracks));
  ASSERT_EQ(40, ntracks);
  std::fill_n(written, 39, false);
  eject(0);
  const Bytes after = read(path("d.scp"));
  ASSERT_NE(dump, after);
  EXPECT_EQ(dump[5], after[5]) << "revolutions";
  // Track 0's flux words sit at the same place in both.
  const auto offset = [](const Bytes& b, int slot) {
    const size_t at = 0x10 + (4 * static_cast<size_t>(slot));
    return b[at] | (b[at + 1] << 8) | (b[at + 2] << 16) | (b[at + 3] << 24);
  };
  const int from = offset(dump, 0);
  const int to = offset(dump, 2);
  ASSERT_LT(from, to);
  EXPECT_TRUE(
      std::equal(dump.begin() + from, dump.begin() + to, after.begin() + from));
  load(0, path("d.scp"));
  EXPECT_EQ(77, in_drive(0, 39));
}

TEST_F(DiscSaveTest, AFluxFileWithNoEncoderGetsAnScpBesideIt) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  // The name decides the encoder; the contents may be any flux container.
  fs::rename(new_disc("f.scp", DiskBacking::Flux), path("f.a2r"));
  const Bytes before = read(path("f.a2r"));
  load(0, path("f.a2r"));
  write(0, 39, 77);
  subcycle_bridge_stop();
  EXPECT_EQ(before, read(path("f.a2r")));
  EXPECT_EQ(fs::path(path("f.scp")), fs::path(CPC.driveA.file));
  ASSERT_TRUE(subcycle_bridge_start());
  EXPECT_EQ(77, in_drive(0, 39));
}

}  // namespace
