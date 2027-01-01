// User files in folders the macOS bundle ships (beads-hp2r.15).
#include <gtest/gtest.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include <filesystem>
#include <fstream>
#include <ios>
#include <istream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "config_location.h"
#include "config_test_tree.h"

namespace fs = std::filesystem;
using config_test::TempTree;

namespace {

// One launch with the given [file] settings, as loadConfiguration() and
// start_updater() run it.
struct ShippedTree : TempTree {
  fs::path contents = root / "Test.app/Contents";
  fs::path resources = contents / "Resources";
  fs::path user = root / "user";

  ShippedTree() {
    ship(contents, {"MacOS/koncepcja", "Resources/koncepcja.cfg",
                    "Resources/docs/ipc-protocol.md", "Resources/rom/cpc.rom",
                    "Resources/resources/keymaps/us.map"});
  }

  BundleMigration launch(
      const std::vector<std::pair<std::string, std::string>>& values,
      const std::vector<BundleSettingInPlace>& in_place = {}) const {
    std::vector<BundleSettingMove> settings;
    for (const auto& [key, value] : values) {
      const std::string moved =
          config_relocate_out_of_bundle("file", key, value, resources.string(),
                                        user.string(), contents / "MacOS");
      if (moved == value) continue;
      settings.push_back(
          {bundle_disk_path(value, resources.string(), contents / "MacOS"),
           moved, key});
    }
    BundleMigration migration;
    migrate_bundle_settings(settings, resources, user, migration,
                            (root / "profile").string(), in_place);
    migration.check_sources(contents, user);
    return migration;
  }

  void expect_shipped_files_intact() const {
    for (const char* file :
         {"MacOS/koncepcja", "Resources/koncepcja.cfg", "Resources/rom/cpc.rom",
          "Resources/resources/keymaps/us.map"}) {
      EXPECT_EQ("shipped", read(contents / file)) << file;
    }
  }
};

}  // namespace

TEST(ConfigLocation, UserFolderInsideAShippedOneIsMoved) {
  ShippedTree t;
  t.write(t.resources / "rom/mine/deep/a.sna", "mine");
  t.write(t.resources / "rom/mine/.DS_Store", "finder");
  for (int launch = 0; launch < 2; ++launch) {
    const auto migration = t.launch({{"snap_path", "../Resources/rom/mine"}});
    EXPECT_FALSE(migration.pending()) << migration.problem();
    EXPECT_FALSE(migration.retry("snap_path"));
    EXPECT_EQ("mine", t.read(t.user / "rom/mine/deep/a.sna"));
    EXPECT_FALSE(fs::exists(t.resources / "rom/mine/deep"));
  }
  t.expect_shipped_files_intact();
}

TEST(ConfigLocation, ASignatureFolderNameDoesNotHideUserFiles) {
  ShippedTree t;
  const auto folder = t.resources / "mine/_CodeSignature";
  t.write(folder / "game.sna", "snapshot");
  t.write(folder / "CodeResources", "mine");
  const auto migration = t.launch({{"snap_path", "../Resources/mine"}});
  EXPECT_FALSE(migration.pending()) << migration.problem();
  EXPECT_EQ("snapshot", t.read(t.user / "mine/_CodeSignature/game.sna"));
  EXPECT_EQ("mine", t.read(t.user / "mine/_CodeSignature/CodeResources"));
  EXPECT_FALSE(fs::exists(folder));
}

TEST(ConfigLocation, LocationsWithoutUserFilesNeedNothing) {
  ShippedTree t;
  t.write(t.resources / "rom/.DS_Store", "finder");
  t.write(t.contents / "_CodeSignature/CodeResources", "signature");
  t.write(t.contents / "CodeResources", "notarisation ticket");
  t.write(t.contents /
              "Frameworks/S.framework/Versions/B/_CodeSignature/CodeResources",
          "signature");
  fs::create_directories(t.resources / "rom/empty");
  for (const char* value :
       {"../Resources/rom", "../Resources/rom/", "../Resources/rom/cpc.rom",
        "../Resources/rom/missing", "../Resources/rom/empty",
        "../Resources/resources", "../Resources/docs", "../Resources", ".",
        "..", "../.."}) {
    const auto migration = t.launch({{"snap_path", value}});
    EXPECT_FALSE(migration.pending()) << value << ": " << migration.problem();
    EXPECT_FALSE(migration.retry("snap_path")) << value;
  }
  EXPECT_FALSE(fs::exists(t.user / ".pending-bundle-moves"));
  t.expect_shipped_files_intact();
}

TEST(ConfigLocation, UserFilesAmongShippedOnesStayAndKeepUpdatesOff) {
  for (const char* value :
       {"../Resources/rom", "../Resources", ".", "..", "../../../Test.app"}) {
    ShippedTree t;
    const auto folder =
        bundle_disk_path(value, t.resources.string(), t.contents / "MacOS");
    t.write(folder / "a.sna", "mine");
    const auto first = t.launch({{"snap_path", value}});
    EXPECT_TRUE(first.pending()) << value;
    EXPECT_TRUE(first.retry("snap_path")) << value;
    EXPECT_FALSE(first.retry("dsk_path")) << value;
    EXPECT_NE(std::string::npos, first.problem().find("a.sna"))
        << first.problem();
    EXPECT_EQ("mine", t.read(folder / "a.sna"));
    // Another config does not name the folder, but the record does.
    const auto other = t.launch({});
    EXPECT_TRUE(other.pending()) << value;
    EXPECT_NE(std::string::npos, other.problem().find("a.sna"))
        << other.problem();
    t.expect_shipped_files_intact();

    fs::rename(folder / "a.sna", t.root / "a.sna");
    const auto resolved = t.launch({{"snap_path", value}});
    EXPECT_FALSE(resolved.pending()) << value << ": " << resolved.problem();
    EXPECT_FALSE(resolved.retry("snap_path")) << value;
  }
}

// The folders inside a mixed location move on their own; what is left then
// decides.
TEST(ConfigLocation, AMixedLocationIsJudgedAfterTheFoldersInsideItMoved) {
  ShippedTree t;
  t.write(t.resources / "snap/old.sna", "old");
  t.write(t.resources / "rom/mine/game.dsk", "game");
  const auto migration = t.launch(
      {{"snap_path", "../Resources"}, {"dsk_path", "../Resources/rom/mine"}});
  EXPECT_FALSE(migration.pending()) << migration.problem();
  EXPECT_EQ("old", t.read(t.user / "snap/old.sna"));
  EXPECT_EQ("game", t.read(t.user / "rom/mine/game.dsk"));
  t.expect_shipped_files_intact();
}

TEST(ConfigLocation, WithoutTheShippedListNothingConfiguredIsMoved) {
  ShippedTree t;
  fs::remove(t.contents / kShippedFilesList);
  const auto migration = t.launch({{"snap_path", "../Resources/rom"}});
  EXPECT_TRUE(migration.pending());
  EXPECT_TRUE(migration.retry("snap_path"));
  const auto rom = t.launch({}, {{"rom.rom_path", t.resources / "rom"}});
  EXPECT_TRUE(rom.pending());
  for (const auto* result : {&migration, &rom}) {
    EXPECT_NE(std::string::npos, result->problem().find(kShippedFilesList));
    EXPECT_EQ(std::string::npos, result->problem().find("cpc.rom"));
  }
  t.expect_shipped_files_intact();
  EXPECT_FALSE(
      t.launch({{"cart_path", "../Resources/none"}}).retry("cart_path"));
}

TEST(ConfigLocation, LegacyPathsAlsoNeedTheShippedList) {
  ShippedTree t;
  fs::remove(t.contents / kShippedFilesList);
  t.write(t.resources / "snap/test.sna", "snapshot");
  t.write(t.resources / "layouts/test.ini", "layout");
  const auto migration = t.launch({{"snap_path", "../Resources/snap"}});
  EXPECT_TRUE(migration.pending());
  EXPECT_TRUE(migration.retry("snap_path"));
  EXPECT_EQ("snapshot", t.read(t.resources / "snap/test.sna"));
  EXPECT_EQ("layout", t.read(t.resources / "layouts/test.ini"));
  EXPECT_FALSE(fs::exists(t.user / "snap/test.sna"));
  t.expect_shipped_files_intact();
}

TEST(ConfigLocation, AListThatCouldNotBeReadWholeCountsAsNone) {
  // Gives one good line, then fails as a disk error does.
  struct Failing : std::stringbuf {
    using std::stringbuf::stringbuf;
    int_type underflow() override {
      const int_type next = std::stringbuf::underflow();
      if (traits_type::eq_int_type(next, traits_type::eof())) {
        throw std::ios_base::failure("read error");
      }
      return next;
    }
  };
  const std::string whole = std::string(kShippedFilesList) + "\n";
  Failing failing(whole);
  std::istream bad(&failing);
  EXPECT_FALSE(ShippedFiles("Contents", bad).known());
  std::istringstream cut("Resources/rom/cpc.rom\n");
  EXPECT_FALSE(ShippedFiles("Contents", cut).known());
  std::istringstream good(whole);
  EXPECT_TRUE(ShippedFiles("Contents", good).known());
}

// A ROM slot, an IDE image, ... naming a file in a folder would be left
// pointing at nothing if the folder moved.
TEST(ConfigLocation, AFolderAnotherSettingUsesStaysAndKeepsUpdatesOff) {
  ShippedTree t;
  t.write(t.resources / "rom/mine/x.rom", "rom");
  t.write(t.resources / "rom/mine/game.dsk", "game");
  const auto in_rom = [&](const char* file) {
    return t.contents / "MacOS/../Resources/rom" / file;
  };
  const std::vector<std::pair<std::string, std::string>> values{
      {"dsk_path", "../Resources/rom/mine"}};
  for (const auto& path :
       {in_rom("mine/x.rom"), in_rom("mine"), in_rom("mine/")}) {
    const auto migration = t.launch(values, {{"rom.slot07", path}});
    EXPECT_TRUE(migration.pending()) << path;
    EXPECT_TRUE(migration.retry("dsk_path")) << path;
    EXPECT_NE(std::string::npos, migration.problem().find("rom.slot07"))
        << migration.problem();
    EXPECT_EQ("rom", t.read(t.resources / "rom/mine/x.rom"));
    EXPECT_EQ("game", t.read(t.resources / "rom/mine/game.dsk"));
  }
  // Settings that name something else, or nothing that is there, do not
  // hold the folder back.
  const auto migration =
      t.launch(values, {{"rom.rom_path", in_rom("")},
                        {"rom.slot06", in_rom("cpc.rom")},
                        {"rom.slot07", in_rom("mine/gone.rom")}});
  EXPECT_FALSE(migration.pending()) << migration.problem();
  EXPECT_EQ("rom", t.read(t.user / "rom/mine/x.rom"));
  // The folders 6.10.0 used are no different.
  t.write(t.resources / "disk/hd.img", "hd");
  EXPECT_TRUE(
      t.launch({}, {{"peripheral.ide_master", t.resources / "disk/hd.img"}})
          .pending());
  EXPECT_EQ("hd", t.read(t.resources / "disk/hd.img"));
}

TEST(ConfigLocation, AnImageInTheAppKeepsUpdatesOffEvenWithoutAMove) {
  ShippedTree t;
  const auto image = t.resources / "private/hd.img";
  const auto rom = t.resources / "rom/extra.rom";
  t.write(image, "disk");
  t.write(rom, "rom");
  const auto first =
      t.launch({}, {{"peripheral.ide_master", image}, {"rom.slot07", rom}});
  EXPECT_TRUE(first.pending());
  EXPECT_NE(std::string::npos, first.problem().find("ide_master"));
  EXPECT_EQ("disk", t.read(image));
  EXPECT_EQ("rom", t.read(rom));
  fs::remove(image);
  EXPECT_TRUE(t.launch({}).pending()) << "the ROM is still in the app";
  fs::remove(rom);
  EXPECT_FALSE(t.launch({}, {{"rom.slot07", t.resources / "rom/cpc.rom"},
                             {"rom.rom_path", t.resources / "rom"}})
                   .pending());
  t.expect_shipped_files_intact();
}

TEST(ConfigLocation, CaptureAndCardCanFillAfterTheStartupCheck) {
  ShippedTree t;
  const auto capture = t.contents / "MacOS/log.bin";
  const auto card = t.resources / "card";
  fs::create_directories(card);
  EXPECT_TRUE(
      t.launch({}, {{"peripheral.serial_output_file", capture}}).pending());
  EXPECT_TRUE(t.launch({}, {{"peripheral.m4_sd_path", card}}).pending());
  // A later launch with a different config must still find both outputs.
  t.write(capture, "serial");
  t.write(card / "save.bin", "card");
  EXPECT_TRUE(t.launch({}).pending());
  fs::remove(capture);
  EXPECT_TRUE(t.launch({}).pending());
  fs::remove(card / "save.bin");
  EXPECT_FALSE(
      t.launch({}, {{"peripheral.serial_input_file", capture},
                    {"peripheral.serial_output_file", t.user / "log.bin"},
                    {"peripheral.m4_sd_path", t.user / "card"}})
          .pending());
}

TEST(ConfigLocation, MigrationKeepsTheFolderForANewOutput) {
  ShippedTree t;
  const auto dir = t.resources / "custom";
  t.write(dir / "a.dsk", "disk");
  const auto migration =
      t.launch({{"dsk_path", "../Resources/custom"}},
               {{"peripheral.serial_output_file", dir / "log.bin"}});
  EXPECT_TRUE(migration.pending());
  EXPECT_TRUE(migration.retry("dsk_path"));
  EXPECT_EQ("disk", t.read(dir / "a.dsk"));
}

TEST(ConfigLocation, AnotherLetterCaseIsTheSameFolder) {
  ShippedTree t;
  if (!fs::exists(t.root / "TEST.APP")) {
    GTEST_SKIP() << "this volume tells letter cases apart";
  }
  const std::string shouted =
      (t.root / "TEST.APP/contents/RESOURCES/ROM").string();
  for (const std::string& value : {std::string("../resources/ROM"), shouted}) {
    const auto shipped_only = t.launch({{"snap_path", value}});
    EXPECT_FALSE(shipped_only.pending()) << shipped_only.problem();
    t.write(t.resources / "rom/Mine/a.sna", "mine");
    EXPECT_TRUE(t.launch({{"snap_path", value}}).retry("snap_path")) << value;
    const auto moved = t.launch({{"snap_path", value + "/MINE"}});
    EXPECT_FALSE(moved.pending()) << moved.problem();
    EXPECT_EQ("mine", t.read(t.user / "rom/Mine/a.sna"));
    fs::remove_all(t.user);
    t.expect_shipped_files_intact();
  }
}

#ifndef _WIN32
TEST(ConfigLocation, FailedInspectionStillRecordsUnrelatedFiles) {
  ShippedTree t;
  const auto rom = t.resources / "private.rom";
  t.write(rom, "rom");
  const auto link = t.resources / "alias";
  fs::create_directory_symlink("docs", link);
  const auto first =
      t.launch({{"snap_path", "../Resources/alias"}}, {{"rom.slot07", rom}});
  EXPECT_TRUE(first.retry("snap_path"));
  fs::remove(link);
  EXPECT_TRUE(t.launch({}).pending());
  EXPECT_EQ("rom", t.read(rom));
  fs::remove(rom);
  EXPECT_FALSE(t.launch({}).pending());
}

TEST(ConfigLocation, SearchPermissionAloneCannotVerifyTheSpelling) {
  ShippedTree t;
  if (geteuid() == 0 || !fs::exists(t.resources / "DOCS"))
    GTEST_SKIP() << "needs an unprivileged user and a case-insensitive volume";
  const auto saved = fs::status(t.resources).permissions();
  fs::permissions(t.resources, fs::perms::owner_exec);
  const auto first = t.launch({{"snap_path", "../Resources/DOCS"}});
  fs::permissions(t.resources, saved);
  EXPECT_TRUE(first.pending());
  EXPECT_TRUE(first.retry("snap_path"));
  EXPECT_EQ("shipped", t.read(t.resources / "docs/ipc-protocol.md"));
  EXPECT_FALSE(t.launch({}).pending());
  t.expect_shipped_files_intact();
}

TEST(ConfigLocation, ProtectBothAnOutputAliasAndItsTargetInsideTheApp) {
  ShippedTree t;
  fs::create_directories(t.user);
  fs::create_directory_symlink(t.user, t.resources / "out");
  fs::create_directory_symlink(t.resources, t.user / "in");
  EXPECT_TRUE(t.launch({}, {{"peripheral.serial_output_file",
                             t.resources / "out/log.bin"}})
                  .pending());
  const auto alias = t.user / "in/card";
  EXPECT_TRUE(t.launch({}, {{"peripheral.m4_sd_path", alias}}).pending());
  fs::remove(t.resources / "out");
  EXPECT_FALSE(t.launch({}).pending());
  t.write(alias / "save.bin", "data");
  EXPECT_TRUE(t.launch({}).pending());
}

// On a volume that tells letter cases apart, ROM/ beside rom/ is the user's.
TEST(ConfigLocation, AFolderThatOnlyLooksShippedIsMoved) {
  ShippedTree t;
  if (fs::exists(t.root / "TEST.APP")) {
    GTEST_SKIP() << "this volume ignores letter case";
  }
  t.write(t.resources / "ROM/cpc.rom", "mine");
  EXPECT_FALSE(t.launch({{"snap_path", "../Resources/ROM"}}).pending());
  EXPECT_EQ("mine", t.read(t.user / "ROM/cpc.rom"));
  t.expect_shipped_files_intact();
}

TEST(ConfigLocation, LinksInAShippedFolderAreNeverFollowed) {
  ShippedTree t;
  t.write(t.resources / "data/game.dsk", "game");
  fs::create_directory_symlink("../data", t.resources / "rom/alias");
  for (const char* value : {"../Resources/rom", "../Resources/rom/alias",
                            "../Resources/rom/alias/"
                            "game.dsk"}) {
    const auto migration =
        t.launch({{"snap_path", value}, {"dsk_path", "../Resources/data"}});
    EXPECT_TRUE(migration.pending()) << value;
    EXPECT_TRUE(migration.retry("snap_path")) << value;
    // The link points into it, so it waits as well.
    EXPECT_TRUE(migration.retry("dsk_path")) << value;
    EXPECT_EQ("game", t.read(t.resources / "rom/alias/game.dsk"));
  }
  t.expect_shipped_files_intact();
}

// Sparkle.framework is full of links; they are the bundle's own.
TEST(ConfigLocation, ShippedLinksAreNotTheUsers) {
  ShippedTree t;
  t.write(t.contents / "Frameworks/S.framework/Versions/B/S", "shipped");
  fs::create_directory_symlink(
      "B", t.contents / "Frameworks/S.framework/Versions/Current");
  std::ofstream(t.contents / kShippedFilesList, std::ios::app)
      << "Frameworks/S.framework/Versions/B/S\n"
         "Frameworks/S.framework/Versions/Current\n";
  EXPECT_FALSE(t.launch({{"snap_path", ".."}}).pending());
  t.write(t.contents / "a.sna", "mine");
  const auto migration = t.launch({{"snap_path", ".."}});
  EXPECT_NE(std::string::npos, migration.problem().find("a.sna"))
      << migration.problem();
}
#endif
