// PicoGX cartridge save channel, host side (docs/hardware/picogx.md §3): where
// the .SAV lives, and the bridge writing it after a commit - once per commit,
// atomically, never through a planted symlink.

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "autotype.h"
#include "emu_frame.h"
#include "koncepcja.h"
#include "picogx_save_path.h"
#include "slotshandler.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"
#include "z80_view.h"

extern t_CPC CPC;
extern std::unique_ptr<byte[]> pbCartridgeImage;

namespace {
// The path the helpers must return: joined with operator/, in the native
// form (Windows: every separator a backslash). A "/saves/" glued on by
// string concatenation does not match there; the bridge logs this path and
// the bridge tests look for it built the same way (sav_.string()).
std::string native(const std::filesystem::path& dir, const char* name) {
  return (dir / "saves" / name).make_preferred().string();
}
}  // namespace

TEST(PicoGxSavePath, SitsInSavesBesideTheCartridge) {
  EXPECT_EQ(native("/games", "Pinball.SAV"),
            picogx_save_path("/games/Pinball.cpr"));
  EXPECT_EQ(native(".", "game.SAV"), picogx_save_path("game.cpr"));
  EXPECT_EQ(native("C:\\games", "X.SAV"), picogx_save_path("C:\\games\\X.cpr"));
  EXPECT_EQ(native("/a.b", "noext.SAV"), picogx_save_path("/a.b/noext"));
}

// A cartridge in a root directory: the root keeps its separator ("C:" alone
// would be the drive's current directory on Windows).
TEST(PicoGxSavePath, ACartridgeAtARootSavesUnderThatRoot) {
  EXPECT_EQ(native("/", "game.SAV"), picogx_save_path("/game.cpr"));
  EXPECT_EQ(native("C:\\", "game.SAV"), picogx_save_path("C:\\game.cpr"));
}

TEST(PicoGxSavePath, AnArchiveIsNamedAfterItsEntry) {
  EXPECT_EQ(native("/games", "Burnin.SAV"),
            picogx_save_path("/games/pack.zip", "Burnin.cpr"));
  EXPECT_EQ(native("/games", "Pang.SAV"),
            picogx_save_path("/games/pack.zip", "plus/Pang.cpr"));
  EXPECT_NE(picogx_save_path("/g/pack.zip", "a.cpr"),
            picogx_save_path("/g/pack.zip", "b.cpr"));
}

// An archive entry's name is not trusted to stay in the saves directory:
// directories, a drive letter and "..", in either separator, are dropped.
TEST(PicoGxSavePath, AnEntryNameCannotLeaveTheSavesDirectory) {
  for (const char* entry :
       {"D:evil.xpr", "../../evil.xpr", "/abs/evil.cpr", "C:\\dir\\evil.xpr",
        "a\\..\\evil.xpr", "x:y:evil.cpr"}) {
    EXPECT_EQ(native("/games", "evil.SAV"),
              picogx_save_path("/games/pack.zip", entry))
        << entry;
    const std::filesystem::path fallback =
        picogx_fallback_path("/pref", "/games/pack.zip", entry);
    EXPECT_EQ(std::filesystem::path("/pref") / "saves", fallback.parent_path())
        << entry;
    EXPECT_EQ(0u, fallback.filename().string().find("evil-")) << entry;
  }
  // A cartridge on a drive's current directory keeps its name.
  EXPECT_EQ("game", picogx_stem("C:game.cpr"));
}

// The fallback is one directory for every cartridge: its name carries a
// stable hash (FNV-1a) of where the cartridge is.
TEST(PicoGxSavePath, TheFallbackIsNamedPerCartridgeLocation) {
  EXPECT_EQ(native("/pref", "game-a2af2e8f.SAV"),
            picogx_fallback_path("/pref/", "/games/game.cpr"));
  EXPECT_EQ(native("/pref", "game-a2af2e8f.SAV"),
            picogx_fallback_path("/pref", "/games/game.cpr"));
  EXPECT_EQ(native("/pref", "Pang-d81532b2.SAV"),
            picogx_fallback_path("/pref", "/games/pack.zip", "plus/Pang.cpr"));
  // Two same-named cartridges in two directories: two saves.
  EXPECT_NE(picogx_fallback_path("/pref", "/a/game.cpr"),
            picogx_fallback_path("/pref", "/b/game.cpr"));
  EXPECT_NE(picogx_fallback_path("/pref", "/g/pack.zip", "a/x.cpr"),
            picogx_fallback_path("/pref", "/g/pack.zip", "b/x.cpr"));
}

// system.picogx_busy_ms -> frames of 20 ms: rounded up, never negative, at
// most a uint16_t.
TEST(PicoGxBusyFrames, MillisecondsRoundUpToFrames) {
  EXPECT_EQ(0, picogx_busy_frames(0));
  EXPECT_EQ(1, picogx_busy_frames(1));
  EXPECT_EQ(1, picogx_busy_frames(20));
  EXPECT_EQ(2, picogx_busy_frames(21));
  EXPECT_EQ(5, picogx_busy_frames(100));
  EXPECT_EQ(0, picogx_busy_frames(-1));
  EXPECT_EQ(0, picogx_busy_frames(INT64_MIN));
  EXPECT_EQ(0xFFFF, picogx_busy_frames(0xFFFF * 20));
  EXPECT_EQ(0xFFFF, picogx_busy_frames(0xFFFF * 20 + 1));
  EXPECT_EQ(0xFFFF, picogx_busy_frames(INT64_MAX));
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
    pref_ = dir_ / "pref";
    subcycle_bridge_set_picogx_pref_dir_for_test(pref_.string());
    fallback_ = picogx_fallback_path(
        pref_.string(), std::filesystem::weakly_canonical(CPC.cartridge.file)
                            .lexically_normal()
                            .generic_string());
  }

  void TearDown() override {
    // A commit still on no disk outlives the stop (a rebuild writes it:
    // APendingSaveSurvivesARebuild), so the next test's start() would write
    // this test's buffer over the save that test planted at the same path.
    // Clear the blockers first: the stop's last write lands, nothing stays
    // pending.
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
    if (started_) subcycle_bridge_stop();
    subcycle_bridge_set_picogx_pref_dir_for_test({});
    pbCartridgeImage = std::move(saved_cart_);
    CPC.model = saved_model_;
    CPC.ram_size = saved_ram_;
    CPC.limit_speed = saved_limit_;
    CPC.rom_path = saved_rom_path_;
    CPC.cartridge = saved_slot_;
    CPC.devices.picogx = saved_picogx_;
    CPC.devices.picogx_busy_ms = saved_busy_ms_;
    g_autotype_queue.clear();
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

  // Put a regular file where `p` should be a directory: nothing can be
  // created under it.
  static void block(const std::filesystem::path& p) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream f(p);
    f << "blocker";
  }
  static void fill(const std::filesystem::path& p, size_t n, char v) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    f << std::string(n, v);
  }
  // The stub's commit (11 22 33) over a save that held `n` bytes of `v`.
  static std::vector<uint8_t> expected(size_t n = 0, uint8_t v = 0) {
    std::vector<uint8_t> want(0x4000, 0);
    std::fill(want.begin(), want.begin() + static_cast<std::ptrdiff_t>(n), v);
    want[0] = 0x11;
    want[1] = 0x22;
    want[2] = 0x33;
    return want;
  }

  std::filesystem::path dir_;
  std::filesystem::path sav_;
  std::filesystem::path pref_;
  std::filesystem::path fallback_;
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

// From the zip to the save file: file_load() takes a member of a zip that
// holds a .cpr and a .xpr, the machine boots it, the cartridge commits, and
// the save lands under that member's name with that member's bytes (each
// member stores its own three: test/cartridge/make_zips.py).
TEST_F(PicoGxBridgeTest, ACartridgeInAZipSavesUnderItsOwnName) {
  struct Member {
    unsigned index;
    const char* save;
    uint8_t first;
  };
  const std::filesystem::path zip = dir_ / "pack.zip";
  std::filesystem::copy_file("test/cartridge/cpr_and_xpr.zip", zip);
  for (const Member& m : {Member{1, "b.SAV", 0x44}, Member{0, "a.SAV", 0x11}}) {
    SCOPED_TRACE(m.save);
    CPC.cartridge.file = zip.string();
    CPC.cartridge.zip_index = m.index;
    ASSERT_EQ(0, file_load(CPC.cartridge));
    start();
    frames(3);
    const std::filesystem::path sav = dir_ / "saves" / m.save;
    ASSERT_TRUE(std::filesystem::exists(sav)) << sav;
    const std::vector<uint8_t> got = slurp(sav);
    ASSERT_EQ(0x4000u, got.size());
    EXPECT_EQ(m.first, got[0]) << "the member that was loaded wrote it";
    subcycle_bridge_stop();
    started_ = false;
  }
  size_t saves = 0;
  for (const auto& e : std::filesystem::directory_iterator(dir_ / "saves")) {
    (void)e;
    ++saves;
  }
  EXPECT_EQ(2u, saves) << "one save per member, none under the zip's name";
}

TEST_F(PicoGxBridgeTest, ACommitWritesTheSaveOnce) {
  start();
  frames(3);
  ASSERT_TRUE(std::filesystem::exists(sav_)) << sav_;
  EXPECT_EQ(slurp(sav_), expected());
  for (const auto& e : std::filesystem::directory_iterator(sav_.parent_path()))
    EXPECT_NE(".tmp", e.path().extension()) << e.path();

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
  fill(target, 0x4000, '\xAA');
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

// Counts the lines of std::cerr (where LOG_ERROR goes) that contain a text.
class CerrCapture {
 public:
  CerrCapture() : old_(std::cerr.rdbuf(buf_.rdbuf())) {}
  ~CerrCapture() { std::cerr.rdbuf(old_); }
  CerrCapture(const CerrCapture&) = delete;
  CerrCapture& operator=(const CerrCapture&) = delete;
  int count(const std::string& needle) const {
    const std::string all = buf_.str();
    int n = 0;
    for (size_t at = all.find(needle); at != std::string::npos;
         at = all.find(needle, at + needle.size()))
      ++n;
    return n;
  }
  std::string text() const { return buf_.str(); }

 private:
  std::ostringstream buf_;
  std::streambuf* old_;
};

// The .SAV already there is the save: the commit overwrites bytes 0-2 and
// keeps the rest of what was loaded.
TEST_F(PicoGxBridgeTest, AnExistingSaveIsLoaded) {
  fill(sav_, 0x4000, '\xAA');
  start();
  frames(3);
  EXPECT_EQ(slurp(sav_), expected(0x4000, 0xAA));
}

// A short .SAV loads what it has; the rest of the 16K stays blank.
TEST_F(PicoGxBridgeTest, AShortSaveLoadsWhatItHas) {
  fill(sav_, 0x100, '\xAA');
  start();
  frames(3);
  EXPECT_EQ(slurp(sav_), expected(0x100, 0xAA));
}

// A fallback is there only when the last write could not reach the primary
// (a primary write removes it): it is the save, whatever the mtimes say, and
// the next primary write removes it so the primary is the save again.
TEST_F(PicoGxBridgeTest, AFallbackWinsOverThePrimaryEvenWhenOlder) {
  fill(sav_, 0x4000, '\xAA');
  fill(fallback_, 0x4000, '\xBB');
  const auto now = std::filesystem::file_time_type::clock::now();
  std::filesystem::last_write_time(sav_, now);
  std::filesystem::last_write_time(fallback_, now - std::chrono::hours(1));
  start();
  frames(3);
  EXPECT_EQ(slurp(sav_), expected(0x4000, 0xBB));
  EXPECT_FALSE(std::filesystem::exists(fallback_)) << "stale twin kept";
}

TEST_F(PicoGxBridgeTest, AFallbackWinsOverThePrimaryWhenNewer) {
  fill(sav_, 0x4000, '\xAA');
  fill(fallback_, 0x4000, '\xBB');
  const auto now = std::filesystem::file_time_type::clock::now();
  std::filesystem::last_write_time(sav_, now - std::chrono::hours(1));
  std::filesystem::last_write_time(fallback_, now);
  start();
  frames(3);
  EXPECT_EQ(slurp(sav_), expected(0x4000, 0xBB));
  EXPECT_FALSE(std::filesystem::exists(fallback_)) << "stale twin kept";
}

// The same cartridge reached through a symlinked directory names the same
// fallback: the save written one way is the one found the other way.
TEST_F(PicoGxBridgeTest, ASymlinkedDirectoryNamesTheSameFallback) {
  const std::filesystem::path link = dir_ / "link";
  std::error_code ec;
  std::filesystem::create_directory_symlink(dir_, link, ec);
  if (ec) GTEST_SKIP() << "cannot create a symlink here: " << ec.message();
  CPC.cartridge.file = (link / "game.cpr").string();
  block(dir_ / "saves");  // link/saves too: the primary cannot be written
  start();
  frames(3);
  EXPECT_EQ(slurp(fallback_), expected()) << fallback_;
}

// The primary cannot be written: the save goes to the pref path, under a
// name of this cartridge's own.
TEST_F(PicoGxBridgeTest, AnUnwritablePrimaryFallsBackToThePrefPath) {
  block(dir_ / "saves");
  start();
  frames(3);
  EXPECT_EQ(slurp(fallback_), expected());
}

// Neither can be written: one error per failing commit (not one a frame),
// a retry about once a second, and the save lands once the way is clear.
TEST_F(PicoGxBridgeTest, AFailingWriteRetriesOnceASecondAndLogsOnce) {
  block(dir_ / "saves");
  block(pref_);
  {
    CerrCapture log;
    start();
    frames(3);
    frames(40);
    EXPECT_EQ(1, log.count("the save is not on disk")) << log.text();
    EXPECT_EQ(1, log.count("cannot write " + sav_.string() + "; trying"))
        << log.text();
  }
  std::filesystem::remove(dir_ / "saves");
  frames(5);  // 48 frames in: the ~50-frame retry has not come yet
  EXPECT_FALSE(std::filesystem::exists(sav_)) << "retried every frame";
  frames(10);
  EXPECT_EQ(slurp(sav_), expected());
}

// A commit on no disk is written before a cartridge swap drops its buffer.
TEST_F(PicoGxBridgeTest, APendingSaveIsWrittenBeforeACartridgeSwap) {
  block(dir_ / "saves");
  block(pref_);
  start();
  frames(3);
  std::filesystem::remove(dir_ / "saves");
  subcycle_bridge_attach_cartridge();
  EXPECT_EQ(slurp(sav_), expected());
}

// ...and before a rebuild replaces it, even when the stop could not write.
TEST_F(PicoGxBridgeTest, APendingSaveSurvivesARebuild) {
  block(dir_ / "saves");
  block(pref_);
  start();
  frames(3);
  subcycle_bridge_stop();
  started_ = false;
  ASSERT_FALSE(std::filesystem::exists(sav_));
  std::filesystem::remove(dir_ / "saves");
  start();  // the new machine has run no frame: this is the old commit
  EXPECT_EQ(slurp(sav_), expected());
}

// A save that cannot be written before its buffer goes is reported loudly.
TEST_F(PicoGxBridgeTest, ALostSaveIsReportedByName) {
  block(dir_ / "saves");
  block(pref_);
  start();
  frames(3);
  subcycle_bridge_stop();
  started_ = false;
  CPC.devices.picogx = false;
  CerrCapture log;
  start();
  EXPECT_EQ(1, log.count("SAVE LOST")) << log.text();
  EXPECT_NE(std::string::npos, log.text().find(sav_.string()));
}

// Every exit writes a commit still on no disk, as it writes back a dirty
// disc (subcycle_bridge_write_back_discs: IPC quit, -E, SIGTERM, a window
// close): the way is clear again, so the save lands.
TEST_F(PicoGxBridgeTest, AnExitWritesAPendingSave) {
  block(dir_ / "saves");
  block(pref_);
  start();
  frames(3);
  ASSERT_FALSE(std::filesystem::exists(sav_));
  std::filesystem::remove(dir_ / "saves");
  subcycle_bridge_write_back_discs();
  EXPECT_EQ(slurp(sav_), expected());
}

// A commit made by debugger steps (IPC step, DevTools Step In/Over/Out) never
// runs debug_sync, so nothing has seen it: the exit must still write it.
TEST_F(PicoGxBridgeTest, AnExitWritesACommitMadeWhileStepping) {
  start();
  subcycle::Machine* m = subcycle_bridge_machine();
  ASSERT_NE(nullptr, m);
  for (int i = 0; i < 200000 && m->picogx_commits() == 0; ++i)
    z80_step_instruction();
  ASSERT_NE(0u, m->picogx_commits()) << "the stub never committed";
  ASSERT_FALSE(std::filesystem::exists(sav_));
  subcycle_bridge_write_back_discs();
  EXPECT_EQ(slurp(sav_), expected());
}

// ...and when it still cannot be written, the exit says the save is lost.
TEST_F(PicoGxBridgeTest, AnExitThatCannotWriteReportsTheLostSave) {
  block(dir_ / "saves");
  block(pref_);
  start();
  frames(3);
  CerrCapture log;
  subcycle_bridge_write_back_discs();
  EXPECT_EQ(1, log.count("SAVE LOST")) << log.text();
  EXPECT_NE(std::string::npos, log.text().find(sav_.string()));
}

}  // namespace
