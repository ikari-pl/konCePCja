// What a drive holds is somebody's work: nothing a program wrote to a disc may
// vanish when the disc is loaded again, ejected, swapped, or its machine is
// rebuilt or quit, whatever the file it came from can take.

#include "disc_save.h"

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
#include "kcpc/kcpc_host.h"
#include "kcpc/kcpc_proto.h"
#include "koncepcja.h"
#include "koncepcja_ipc_server.h"
#include "media_open.h"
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
  // Another disc's file under the name of `file`.
  static void replace_disc(const std::string& file, const char* format) {
    const auto old_time = fs::last_write_time(file);
    fs::remove(file);
    ASSERT_EQ("", disk_create_new(file, format));
    // Both files can be made within one tick of a coarse file clock.
    fs::last_write_time(file, old_time + std::chrono::seconds(2));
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

  static void put(const std::string& file, const Bytes& bytes) {
    std::ofstream(file, std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
  }
  // The MFM tracks of a blank data disc.
  static std::vector<t_mfm_track> blank_tracks() {
    t_drive drive{};
    EXPECT_EQ(0, dsk_format(&drive, disk_format_index_by_name("data")));
    Bytes dsk;
    EXPECT_EQ(0, dsk_to_bytes(&drive, dsk));
    dsk_eject_host(&drive);
    return mfm_tracks_from_dsk(dsk.data(), dsk.size());
  }
  static constexpr int kOddTrack = 20;
  // A one-revolution dump whose track kOddTrack holds flux but no sectors.
  static Bytes dump_with_an_odd_track() {
    std::vector<t_mfm_track> tracks = blank_tracks();
    t_mfm_rev& rev = tracks[kOddTrack][0];
    std::fill(rev.bits.begin(), rev.bits.end(), uint8_t{0xAA});
    return scp_from_mfm_tracks(tracks);
  }
  // The flux of one side-0 track of a one-revolution .scp file.
  static Bytes flux_of(const Bytes& scp, int track) {
    const auto word = [&scp](size_t at) {
      return at + 4 > scp.size() ? size_t{0}
                                 : static_cast<size_t>(scp[at]) |
                                       (static_cast<size_t>(scp[at + 1]) << 8) |
                                       (static_cast<size_t>(scp[at + 2]) << 16);
    };
    const size_t at = word(0x10 + (8 * static_cast<size_t>(track)));
    if (at == 0) return {};
    const size_t from = at + word(at + 12);
    const size_t to = from + (2 * word(at + 8));
    if (to > scp.size()) return {};
    return {scp.begin() + static_cast<std::ptrdiff_t>(from),
            scp.begin() + static_cast<std::ptrdiff_t>(to)};
  }
  // What a WRITE DATA from the CPC marks: only the track it wrote.
  static void only_written(int track) {
    int ntracks = 0;
    bool* written = const_cast<bool*>(
        fdc_media_track_dirty(subcycle_bridge_fdc(), ntracks));
    ASSERT_LT(track, ntracks);
    std::fill_n(written, ntracks, false);
    written[track] = true;
  }
  // Fills track 39, the last one, of the flux disc in drive A in the image its
  // written tracks are served from. The host tools' push takes no disc with
  // an unformatted track.
  static void write_last_track(uint8_t value) {
    size_t len = 0;
    uint8_t* image = const_cast<uint8_t*>(
        fdc_media_image_unit(subcycle_bridge_fdc(), 0, len));
    ASSERT_GT(len, size_t{9 * 512});
    std::fill_n(image + len - (9 * 512), 9 * 512, value);
    fdc_media_mark_dirty_unit(subcycle_bridge_fdc(), 0);
  }
  // A write to the flux disc in drive A that no flux file can hold: a sector
  // with a read error, which the encoders write as a good one.
  static void write_with_a_read_error() {
    ASSERT_TRUE(subcycle_bridge_pull_drive_view(0));
    driveA.track[5][0].sector[0].flags[0] = 0x20;
    driveA.track[5][0].sector[0].flags[1] = 0x20;
    ASSERT_EQ("", disk_sector_write(&driveA, 39, 0, kSector, Bytes(512, 77)));
    ASSERT_TRUE(subcycle_bridge_push_drive_view(0));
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

// The block table is the new tape's at once, so the deck must be too.
TEST_F(DiscSaveTest, AnOpenedTapeIsInTheDeckBeforeTheNextFrame) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  ASSERT_FALSE(tape_attached());
  ASSERT_TRUE(media_open(MediaKind::Tape, new_tape()).ok);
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

// Why F5 and the menus reset without asking: there is nothing to lose.
TEST_F(DiscSaveTest, AResetKeepsTheDiscAndItsWrites) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  const std::string a = new_disc("a.dsk");
  load(0, a);
  write(0, 39, 77);
  emulator_reset();
  EXPECT_EQ(77, in_drive(0, 39));
  eject(0);
  EXPECT_EQ(77, in_file(a, 39));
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

// Both saves can fall within one tick of a coarse file clock, and the images
// are the same size: only the contents tell that the file has changed.
TEST_F(DiscSaveTest, AFileChangedWithinOneClockTickIsNotOverwritten) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  const std::string a = new_disc("a.dsk");
  load(0, a);
  load(1, a);
  write(0, 38, 66);
  write(1, 37, 55);
  const auto old_time = fs::last_write_time(a);
  eject(0);
  fs::last_write_time(a, old_time);
  ASSERT_EQ(old_time, fs::last_write_time(a));
  eject(1);
  EXPECT_EQ(66, in_file(a, 38));
  EXPECT_EQ(55, in_file(path("a-2.dsk"), 37));
}

// Nobody can tell whether such a file still is the disc's own.
TEST_F(DiscSaveTest, AFileThatCannotBeReadAnyMoreIsNotOverwritten) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  const std::string a = new_disc("a.dsk");
  const Bytes before = read(a);
  load(0, a);
  write(0, 39, 77);
  fs::permissions(a, fs::perms::owner_write);
  const bool enforced = !std::ifstream(a).is_open();
  eject(0);
  fs::permissions(a, fs::perms::owner_read | fs::perms::owner_write);
  if (!enforced) GTEST_SKIP() << "this user or system reads every file";
  EXPECT_EQ(before, read(a));
  EXPECT_EQ(77, in_file(path("a-2.dsk"), 39));
}

#ifdef __linux__
// It opens, and its first read is an I/O error, as on a failing disk.
TEST(DiscFileStampTest, AReadErrorDoesNotThrowAndMatchesNothing) {
  const DiscFileStamp stamp = disc_file_stamp("/proc/self/mem");
  EXPECT_TRUE(stamp.exists);
  EXPECT_FALSE(stamp.readable);
  EXPECT_NE(stamp, disc_file_stamp("/proc/self/mem"));
}
#endif

// The disc that stays in its drive may go to another file while a frame is
// about to run: the slot's path is the main thread's to change.
TEST_F(DiscSaveTest, ADiscSavedElsewhereInItsDriveIsRenamedByTheMainThread) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  const std::string a = new_disc("a.dsk");
  load(0, a);
  write(0, 39, 77);
  replace_disc(a, "vendor");
  load(1, a);
  EXPECT_EQ(a, CPC.driveA.file);
  ipc_drain_input();  // what the main loop does once per frame
  EXPECT_EQ(fs::path(path("a-2.dsk")), fs::path(CPC.driveA.file));
  EXPECT_EQ(fs::path(path("a-2.dsk")),
            fs::path(media_state(MediaSlot::DriveA).path));
  EXPECT_EQ(a, CPC.driveB.file);
}

TEST_F(DiscSaveTest, ARenameDoesNotOutliveItsDisc) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  const std::string a = new_disc("a.dsk");
  load(0, a);
  write(0, 39, 77);
  replace_disc(a, "vendor");
  load(1, a);
  queue(0, a);
  subcycle_bridge_apply_disc_renames();
  EXPECT_EQ(a, CPC.driveA.file);
}

TEST_F(DiscSaveTest, ARebuildFindsADiscItsRenameHasNotReached) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  const std::string a = new_disc("a.dsk");
  load(0, a);
  write(0, 39, 77);
  replace_disc(a, "vendor");
  load(1, a);
  subcycle_bridge_stop();
  ASSERT_TRUE(subcycle_bridge_start());
  EXPECT_EQ(77, in_drive(0, 39));
}

TEST_F(DiscSaveTest, ANewFileUnderTheDiscsNameIsNotOverwritten) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  const std::string a = new_disc("a.dsk");
  load(0, a);
  write(0, 39, 77);
  replace_disc(a, "vendor");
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
  EXPECT_EQ(fs::path(path("a-2.dsk")),
            fs::path(subcycle_bridge_disc_writes_went(0).saved_as));
  load(0, a);  // the next disc has a story of its own
  eject(0);
  EXPECT_EQ("", subcycle_bridge_disc_writes_went(0).saved_as);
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
  ASSERT_TRUE(flux_save_as(0, SaveFormat::Dsk, path("mine.dsk"), err));
  write(0, 39, 77);
  ASSERT_TRUE(flux_save_as(0, SaveFormat::Dsk, path("mine.dsk"), err));
  write(0, 38, 66);
  eject(0);
  EXPECT_EQ(77, in_file(path("mine.dsk"), 39));
  EXPECT_EQ(66, in_file(path("mine.dsk"), 38));
  EXPECT_EQ(0u, files_in(dir_ / "rescue"));
  EXPECT_EQ(1u, files_in(dir_ / "discs"));
}

TEST_F(DiscSaveTest, ADiscSavedAsSurvivesARebuild) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  ASSERT_EQ("", disk_format_drive('A', "data"));
  write(0, 39, 77);
  std::string err;
  ASSERT_TRUE(flux_save_as(0, SaveFormat::Dsk, path("mine.dsk"), err));
  subcycle_bridge_stop();
  ASSERT_TRUE(subcycle_bridge_start());
  EXPECT_EQ(77, in_drive(0, 39));
  EXPECT_EQ(path("mine.dsk"), CPC.driveA.file);
}

TEST_F(DiscSaveTest, ACopyOfADiscIsNotWrittenToLater) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  ASSERT_EQ("", disk_format_drive('A', "data"));
  std::string err;
  ASSERT_TRUE(flux_save_to_file(0, SaveFormat::Dsk, path("copy.dsk"), err));
  const Bytes copy = read(path("copy.dsk"));
  write(0, 39, 77);
  eject(0);
  EXPECT_EQ(copy, read(path("copy.dsk")));
  EXPECT_EQ(77, in_file((dir_ / "rescue" / "disk-a.dsk").string(), 39));
}

TEST_F(DiscSaveTest, ACopyOverTheDiscsOwnFileStaysItsFile) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  const std::string a = new_disc("a.dsk");
  put(a, [&] {  // longer than the image, so the copy changes the file's size
    Bytes bytes = read(a);
    bytes.resize(bytes.size() + 512);
    return bytes;
  }());
  load(0, a);
  write(0, 39, 77);
  std::string err;
  ASSERT_TRUE(flux_save_to_file(0, SaveFormat::Dsk, a, err)) << err;
  write(0, 38, 66);
  eject(0);
  EXPECT_EQ(66, in_file(a, 38));
  EXPECT_EQ(1u, files_in(dir_ / "discs"));
}

// Nothing can be created beside the disc, so there is no temp file to rename:
// the bytes go over the old ones, and a file that was longer is cut.
TEST_F(DiscSaveTest, AFolderThatTakesNoNewFileStillGetsItsDiscBack) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  for (const size_t extra : {size_t{0}, size_t{512}}) {
    const std::string a = new_disc("a.dsk");
    Bytes bytes = read(a);
    const size_t image = bytes.size();
    bytes.resize(image + extra);
    put(a, bytes);
    load(0, a);
    write(0, 39, 77);
    const fs::path folder = dir_ / "discs";
    fs::permissions(folder, fs::perms::owner_read | fs::perms::owner_exec);
    const bool enforced = !std::ofstream(folder / "probe").is_open();
    if (enforced) eject(0);
    fs::permissions(folder, fs::perms::owner_all);
    if (!enforced) GTEST_SKIP() << "this user writes to read-only folders";
    EXPECT_EQ(77, in_file(a, 39)) << extra;
    EXPECT_EQ(image, fs::file_size(a));
    EXPECT_EQ(1u, files_in(folder));
    EXPECT_EQ(0u, files_in(dir_ / "rescue"));
  }
}

TEST_F(DiscSaveTest, ADiscNoFileTakesIsKeptAndSavedLater) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  load(0, new_disc("a.dsk"));
  write(0, 39, 77);
  unplug_every_folder();
  eject(0);
  EXPECT_TRUE(subcycle_bridge_disc_writes_went(0).unsaved);
  EXPECT_TRUE(driveA.altered) << "a quit must still warn";
  plug_the_discs_back();
  subcycle_bridge_write_back_discs();  // the exit
  EXPECT_EQ(77, in_file(path("a.dsk"), 39));
}

TEST_F(DiscSaveTest, AKcpcEjectSaysThatNoFileTookTheDisc) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  load(0, new_disc("a.dsk"));
  write(0, 39, 77);
  unplug_every_folder();
  kcpc::MediaEjected ejected;
  std::string message;
  EXPECT_EQ(kcpc::Status::kOk,
            kcpc_host_media_eject(
                0, 0, static_cast<uint8_t>(kcpc::MediaSlot::kDriveA), ejected,
                message))
      << message;
  EXPECT_EQ(kcpc::kMediaEjectUnsaved, ejected.flags);
  EXPECT_EQ("", ejected.saved_as);
  plug_the_discs_back();
  subcycle_bridge_write_back_discs();  // or the next test finds the disc kept
}

TEST_F(DiscSaveTest, ADiscNoFileTakesIsTriedAgainWhileTheMachineRuns) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  load(0, new_disc("a.dsk"));
  write(0, 39, 77);
  unplug_every_folder();
  eject(0);
  plug_the_discs_back();
  uint8_t rows[16];
  std::fill(std::begin(rows), std::end(rows), uint8_t{0xFF});
  // Ten seconds of 50 Hz frames.
  for (int i = 0; i < 500; ++i)
    subcycle_bridge_frame(rows, nullptr, /*limit=*/false);
  EXPECT_EQ(77, in_file(path("a.dsk"), 39));
  subcycle_bridge_debug_sync();
  EXPECT_FALSE(driveA.altered);
}

TEST_F(DiscSaveTest, ADiscNoFileTakesSurvivesARebuild) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  const char* const name[] = {"a.dsk", "b.dsk"};
  for (const int unit : {0, 1}) {
    load(unit, new_disc(name[unit]));
    write(unit, 39, static_cast<uint8_t>(77 + unit));
  }
  unplug_every_folder();
  subcycle_bridge_stop();
  plug_the_discs_back();
  ASSERT_TRUE(subcycle_bridge_start());
  for (const int unit : {0, 1}) {
    EXPECT_EQ(77 + unit, in_drive(unit, 39));
    EXPECT_NE(0, fdc_media_dirty_unit(subcycle_bridge_fdc(),
                                      static_cast<uint8_t>(unit)));
    eject(unit);
    EXPECT_EQ(77 + unit, in_file(path(name[unit]), 39));
  }
}

TEST_F(DiscSaveTest, ADiscNoFileTakesIsSavedAtExitAfterAFailedRebuild) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  load(0, new_disc("a.dsk"));
  write(0, 39, 77);
  unplug_every_folder();
  subcycle_bridge_stop();
  plug_the_discs_back();
  const std::string rom_path = CPC.rom_path;
  CPC.rom_path = (dir_ / "blocker").string();  // no ROM there
  EXPECT_FALSE(subcycle_bridge_start());
  CPC.rom_path = rom_path;
  subcycle_bridge_write_back_discs();  // the exit
  EXPECT_EQ(77, in_file(path("a.dsk"), 39));
}

// Loaded or ejected while the machine is paused, then a setting is applied.
TEST_F(DiscSaveTest, ARebuildAppliesWhatIsQueuedForTheDrives) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  const std::string a = new_disc("a.dsk");
  const std::string b = new_disc("b.dsk");
  const std::string c = new_disc("c.dsk");
  load(0, a);
  write(0, 39, 77);
  load(1, b);
  write(1, 39, 66);
  const Bytes blank = read(c);
  queue(0, c);
  dsk_eject(&driveB);
  CPC.driveB.file.clear();
  subcycle_bridge_stop();
  ASSERT_TRUE(subcycle_bridge_start());
  EXPECT_EQ(77, in_file(a, 39));
  EXPECT_EQ(66, in_file(b, 39));
  EXPECT_EQ(0xE5, in_drive(0, 39));
  EXPECT_EQ(-1, in_drive(1, 39));
  EXPECT_EQ(blank, read(c));
  // Nothing stays queued to replace what the next machine starts with.
  queue(0, c);
  subcycle_bridge_stop();
  put(c, read(a));
  ASSERT_TRUE(subcycle_bridge_start());
  EXPECT_EQ(77, in_drive(0, 39));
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

TEST_F(DiscSaveTest, AKeptDiscStaysOutOfTheDriveWhenItsFileWasReplaced) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  const std::string a = new_disc("a.dsk");
  load(0, a);
  write(0, 39, 77);
  unplug_every_folder();
  eject(0);
  EXPECT_TRUE(subcycle_bridge_disc_writes_went(0).unsaved);
  plug_the_discs_back();
  replace_disc(a, "data");
  const Bytes blank = read(a);
  load(0, a);
  EXPECT_EQ(0xE5, in_drive(0, 39));
  subcycle_bridge_write_back_discs();  // the exit
  EXPECT_EQ(blank, read(a));
  EXPECT_EQ(77, in_file(path("a-2.dsk"), 39));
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

TEST_F(DiscSaveTest, ASaveOverTheDiscsOwnFileThatFailsLeavesItWhole) {
  if (!ScopedFileSizeLimit::supported()) GTEST_SKIP() << "no file size limit";
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  const std::string own = new_disc("a.dsk");
  const Bytes before = read(own);
  load(0, own);
  write(0, 5, 55);
  {
    const ScopedFileSizeLimit full(4096);
    ASSERT_TRUE(full.active());
    std::string err;
    EXPECT_FALSE(flux_save_as(0, SaveFormat::Dsk, own, err));
    EXPECT_FALSE(flux_save_to_file(0, SaveFormat::Dsk, own, err));
    EXPECT_FALSE(err.empty());
  }
  EXPECT_EQ(before, read(own));
  EXPECT_EQ(1u, files_in(dir_ / "discs"));
  EXPECT_TRUE(driveA.altered);
  EXPECT_NE(0, fdc_media_dirty_unit(subcycle_bridge_fdc(), 0));
}

// A save says the work is safe, so a quit has nothing to ask. The disc's own
// file still gets it when the disc leaves the drive.
TEST_F(DiscSaveTest, ADiscSavedUnderAnotherNameIsNoLongerUnsaved) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  load(0, new_disc("a.dsk"));
  write(0, 5, 55);
  subcycle_bridge_debug_sync();
  ASSERT_TRUE(driveAltered());
  std::string err;
  ASSERT_TRUE(flux_save_as(0, SaveFormat::Dsk, path("copy.dsk"), err)) << err;
  EXPECT_FALSE(driveAltered());
  subcycle_bridge_debug_sync();
  EXPECT_FALSE(driveAltered());
  write(0, 6, 66);
  subcycle_bridge_debug_sync();
  EXPECT_TRUE(driveAltered()) << "written after the save";
  ASSERT_TRUE(flux_save_to_file(0, SaveFormat::Dsk, path("copy.dsk"), err));
  EXPECT_FALSE(driveAltered());
  eject(0);
  EXPECT_EQ(55, in_file(path("a.dsk"), 5));
  EXPECT_EQ(66, in_file(path("a.dsk"), 6));
}

TEST_F(DiscSaveTest, ARebuildKeepsTheArchivesDiscThatIsInTheDrive) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  load(0, "test/zip/test1.zip");
  const auto image = [] {
    size_t len = 0;
    const uint8_t* p = fdc_media_image_unit(subcycle_bridge_fdc(), 0, len);
    return p == nullptr ? Bytes{} : Bytes(p, p + len);
  };
  const Bytes first = image();
  ASSERT_EQ(0, disc_insert_next(CPC.driveA));
  subcycle_bridge_apply_pending_media();
  const Bytes second = image();
  ASSERT_NE(first, second);
  subcycle_bridge_stop();
  ASSERT_TRUE(subcycle_bridge_start());
  EXPECT_EQ(second, image());
}

TEST_F(DiscSaveTest, ANextDiscThatIsRefusedLeavesTheSlotAlone) {
  CPC.driveA.file = path("gone.zip");
  CPC.driveA.zip_index = 3;
  EXPECT_NE(0, disc_insert_next(CPC.driveA));
  EXPECT_EQ(3u, CPC.driveA.zip_index);
}

// A directory opens for reading and then fails every read: any reader has to
// say so rather than throw or take what it got.
TEST_F(DiscSaveTest, AFileThatFailsToReadIsNoContents) {
  Bytes bytes{1, 2, 3};
  EXPECT_FALSE(disc_read_file((dir_ / "discs").string(), bytes));
  CPC.driveA.file = (dir_ / "discs").string();
  TestBridgeRom rom({0x18, 0xFE});
  EXPECT_TRUE(rom.started());
}

TEST_F(DiscSaveTest, OnlyAMissingFileCountsAsMissing) {
  EXPECT_FALSE(disc_file_stamp(path("none.dsk")).exists);
  EXPECT_FALSE(disc_file_stamp(path("no/folder/none.dsk")).exists);
#ifndef _WIN32
  const std::string own = new_disc("a.dsk");
  fs::permissions(dir_ / "discs", fs::perms::none);
  const DiscFileStamp unknown = disc_file_stamp(own);
  fs::permissions(dir_ / "discs", fs::perms::owner_all);
  if (unknown.readable) GTEST_SKIP() << "permissions do not bind this user";
  EXPECT_TRUE(unknown.exists);
  EXPECT_NE(unknown, unknown) << "what cannot be read matches nothing";
#endif
}

TEST_F(DiscSaveTest, AFileInAFolderThatTakesNoNewOneCanGrow) {
#ifdef _WIN32
  GTEST_SKIP() << "a read-only folder takes new files there";
#else
  put(path("small"), Bytes(10, 1));
  fs::permissions(dir_ / "discs",
                  fs::perms::owner_read | fs::perms::owner_exec);
  const Bytes more(5000, 2);
  const bool ok = disc_replace_file(path("small"), more);
  fs::permissions(dir_ / "discs", fs::perms::owner_all);
  EXPECT_TRUE(ok);
  EXPECT_EQ(more, read(path("small")));
#endif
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

TEST_F(DiscSaveTest, ADumpIsNeverOverwrittenByTheDskKeptForIt) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  const std::string scp = new_disc("f.scp", DiskBacking::Flux);
  const Bytes dump = read(scp);
  load(0, scp);
  write_with_a_read_error();
  unplug_every_folder();
  eject(0);
  plug_the_discs_back();
  load(0, scp);
  EXPECT_EQ(77, in_drive(0, 39));
  eject(0);
  EXPECT_EQ(dump, read(scp));
  EXPECT_EQ(77, in_file(path("f.dsk"), 39));
}

TEST_F(DiscSaveTest, ADumpIsNotOverwrittenByItsDskAfterARebuild) {
  if (!ScopedFileSizeLimit::supported()) GTEST_SKIP() << "no file size limit";
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  const std::string scp = new_disc("f.scp", DiskBacking::Flux);
  const Bytes dump = read(scp);
  load(0, scp);
  write_with_a_read_error();
  {
    const ScopedFileSizeLimit full(4096);
    ASSERT_TRUE(full.active());
    subcycle_bridge_stop();
    ASSERT_TRUE(subcycle_bridge_start());
    subcycle_bridge_write_back_discs();  // the exit, the disk still full
  }
  EXPECT_EQ(dump, read(scp));
  subcycle_bridge_write_back_discs();
  EXPECT_EQ(dump, read(scp));
  EXPECT_EQ(77, in_file(path("f.dsk"), 39));
}

TEST_F(DiscSaveTest, AKeptDumpSavedLaterKeepsTheTracksNobodyWrote) {
  if (!ScopedFileSizeLimit::supported()) GTEST_SKIP() << "no file size limit";
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  const Bytes dump = dump_with_an_odd_track();
  const Bytes odd = flux_of(dump, kOddTrack);
  ASSERT_FALSE(odd.empty());
  put(path("d.scp"), dump);
  load(0, path("d.scp"));
  write_last_track(77);
  only_written(39);
  {
    const ScopedFileSizeLimit full(4096);
    ASSERT_TRUE(full.active());
    subcycle_bridge_stop();
  }
  ASSERT_TRUE(subcycle_bridge_start());
  EXPECT_NE(0, fdc_media_dirty_unit(subcycle_bridge_fdc(), 0));
  eject(0);
  EXPECT_EQ(odd, flux_of(read(path("d.scp")), kOddTrack));
  load(0, path("d.scp"));
  EXPECT_EQ(77, in_drive(0, 39));
  EXPECT_EQ(1u, files_in(dir_ / "discs"));
}

TEST_F(DiscSaveTest, ADumpKeptBecauseItWouldLosePartsStaysLeftAlone) {
  if (!ScopedFileSizeLimit::supported()) GTEST_SKIP() << "no file size limit";
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  std::vector<t_mfm_track> tracks = blank_tracks();
  for (t_mfm_track& track : tracks) track.push_back(track.front());  // 2 revs
  const Bytes dump = scp_from_mfm_tracks(tracks);
  put(path("d.scp"), dump);
  load(0, path("d.scp"));
  write(0, 39, 77);
  fdc_media_mark_dirty_unit(subcycle_bridge_fdc(), 0);  // every track
  {
    const ScopedFileSizeLimit full(4096);
    ASSERT_TRUE(full.active());
    subcycle_bridge_stop();
  }
  ASSERT_TRUE(subcycle_bridge_start());
  eject(0);
  EXPECT_EQ(dump, read(path("d.scp")));
  load(0, path("d-2.scp"));
  EXPECT_EQ(77, in_drive(0, 39));
}

TEST_F(DiscSaveTest, ADumpWhoseWrittenTrackHasNoSectorsIsLeftAlone) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  put(path("d.scp"), dump_with_an_odd_track());
  load(0, path("d.scp"));
  std::string err;
  ASSERT_TRUE(flux_save_to_file(0, SaveFormat::Hfe, path("h.hfe"), err)) << err;
  for (const char* name : {"d.scp", "h.hfe"}) {
    const Bytes dump = read(path(name));
    load(0, path(name));
    write_last_track(77);  // and every other track counts as written
    eject(0);
    EXPECT_EQ(dump, read(path(name))) << name;
  }
  for (const char* name : {"d-2.scp", "h-2.hfe"}) {
    load(0, path(name));
    EXPECT_EQ(77, in_drive(0, 39)) << name;
  }
}

TEST_F(DiscSaveTest, AFormatAfterAQueuedEjectLeavesTheEjectedDisc) {
  TestBridgeRom rom({0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  const std::string a = new_disc("a.dsk");
  load(0, a);
  write(0, 39, 77);
  dsk_eject(&driveA);  // applied at the next frame boundary
  ASSERT_EQ("", disk_format_drive('A', "vendor"));
  eject(0);
  EXPECT_EQ(77, in_file(a, 39));
}

}  // namespace
