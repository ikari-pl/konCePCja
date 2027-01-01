// config_location.h: a config read from the macOS app bundle is saved to the
// profile config instead.

#include "config_location.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <ios>
#include <istream>
#include <iterator>
#include <sstream>
#include <string>
#include <utility>
#include <vector>
#ifndef _WIN32
#include <unistd.h>
#endif

namespace {

std::string source_dir() {
#ifdef KONCPC_SOURCE_DIR
  return KONCPC_SOURCE_DIR;
#else
  return ".";
#endif
}

const std::string kResources = "/Applications/konCePCja.app/Contents/Resources";
const std::string kMacOS = "/Applications/konCePCja.app/Contents/MacOS";
const std::string kProfile = "/Users/a/.config/koncepcja/koncepcja.cfg";

TEST(ConfigLocation, BundleConfigIsSavedToTheProfile) {
  EXPECT_EQ(kProfile, config_save_path(kResources + "/koncepcja.cfg",
                                       kResources, kProfile));
  // As getConfigurationFilename() spells it: binary dir + "/../Resources".
  EXPECT_EQ(kProfile,
            config_save_path("/Applications/konCePCja.app/Contents/MacOS/../"
                             "Resources/koncepcja.cfg",
                             kResources, kProfile));
  EXPECT_EQ(kProfile, config_save_path(kResources + "/koncepcja.cfg",
                                       kResources + "/", kProfile));
}

TEST(ConfigLocation, OtherConfigsAreSavedWhereTheyWereRead) {
  EXPECT_EQ(kProfile, config_save_path(kProfile, kResources, kProfile));
  EXPECT_EQ("/etc/koncepcja.cfg",
            config_save_path("/etc/koncepcja.cfg", kResources, kProfile));
  EXPECT_EQ("/tmp/my.cfg",
            config_save_path("/tmp/my.cfg", kResources, kProfile));
  // A file in a subdirectory of Resources is not the bundle config.
  EXPECT_EQ(
      kResources + "/x/koncepcja.cfg",
      config_save_path(kResources + "/x/koncepcja.cfg", kResources, kProfile));
}

TEST(ConfigLocation, NoBundleNoProfileOrNoConfigKeepsThePath) {
  const std::string bundle_cfg = kResources + "/koncepcja.cfg";
  EXPECT_EQ(bundle_cfg, config_save_path(bundle_cfg, "", kProfile));
  EXPECT_EQ(bundle_cfg, config_save_path(bundle_cfg, kResources, ""));
  EXPECT_EQ("", config_save_path("", kResources, kProfile));
}

TEST(ConfigLocation, ProfilePathFollowsTheLookupOrder) {
  EXPECT_EQ("/x/koncepcja/koncepcja.cfg", config_profile_path("/x", "/h"));
  EXPECT_EQ("/h/.config/koncepcja/koncepcja.cfg",
            config_profile_path(nullptr, "/h"));
  EXPECT_EQ("/h/.config/koncepcja/koncepcja.cfg",
            config_profile_path("", "/h"));
  EXPECT_EQ("", config_profile_path(nullptr, nullptr));
  EXPECT_EQ("", config_profile_path("", ""));
}

}  // namespace

// ── Writable paths leave the app bundle (config_location.h) ───────────────

namespace {

const std::string kUser =
    "/Users/a/Library/Application Support/konCePCja/konCePCja";

std::string relocate(const std::string& section, const std::string& key,
                     const std::string& value) {
  return config_relocate_out_of_bundle(section, key, value, kResources, kUser,
                                       kMacOS);
}

}  // namespace

TEST(ConfigLocation, KeysAreSortedIntoUserDataAndShipped) {
  for (const char* key : {"snap_path", "sdump_dir", "printer_file", "dsk_path",
                          "tape_path", "cart_path"}) {
    EXPECT_EQ(ConfigPathKind::kUserData, config_path_kind("file", key)) << key;
  }
  EXPECT_EQ(ConfigPathKind::kShipped, config_path_kind("rom", "rom_path"));
  EXPECT_EQ(ConfigPathKind::kShipped,
            config_path_kind("system", "resources_path"));
  EXPECT_EQ(ConfigPathKind::kOther,
            config_path_kind("peripheral", "ide_master"));
  EXPECT_EQ(ConfigPathKind::kNotAPath, config_path_kind("rom", "slot07"));
  EXPECT_EQ(ConfigPathKind::kNotAPath, config_path_kind("system", "model"));
  EXPECT_TRUE(config_key_is_path("peripheral", "m4_sd_path"));
  EXPECT_FALSE(config_key_is_path("file", "fmt02"));
}

TEST(ConfigLocation, InsideTheBundleMovesToTheUserFolder) {
  EXPECT_EQ(kUser + "/snap",
            relocate("file", "snap_path", kResources + "/snap"));
  EXPECT_EQ(kUser + "/snap/",
            relocate("file", "snap_path", kResources + "/snap/"));
  EXPECT_EQ(kUser + "/screenshots/old",
            relocate("file", "sdump_dir", kResources + "/screenshots/old"));
  // The bundle itself, or a folder elsewhere in it, keeps its name.
  EXPECT_EQ(kUser, relocate("file", "dsk_path", kResources));
  EXPECT_EQ(kUser + "/printer.dat",
            relocate("file", "printer_file",
                     "/Applications/konCePCja.app/Contents/MacOS/printer.dat"));
}

TEST(ConfigLocation, RelativePathsAreReadInContentsMacOS) {
  // What 6.10.0's bundle config said, and the profile copy made from it.
  EXPECT_EQ(kUser + "/snap",
            relocate("file", "snap_path", "../Resources/snap"));
  EXPECT_EQ(kUser + "/screenshots",
            relocate("file", "sdump_dir", "../Resources/screenshots"));
  EXPECT_EQ(kUser + "/tape/",
            relocate("file", "tape_path", "../Resources/tape/"));
  EXPECT_EQ(kUser + "/printer.dat",
            relocate("file", "printer_file", "./printer.dat"));
  // Up and out of the .app is outside it.
  EXPECT_EQ("../../../snaps", relocate("file", "snap_path", "../../../snaps"));
}

TEST(ConfigLocation, ExternalConfigUsesTheLaunchDirectory) {
  EXPECT_EQ("./printer.dat", config_relocate_out_of_bundle(
                                 "file", "printer_file", "./printer.dat",
                                 kResources, kUser, "/tmp"));
  EXPECT_EQ("../Resources/disk", config_relocate_out_of_bundle(
                                     "file", "dsk_path", "../Resources/disk",
                                     kResources, kUser, "/tmp/run"));
  EXPECT_EQ(kUser + "/custom", config_relocate_out_of_bundle(
                                   "file", "snap_path", kResources + "/custom",
                                   kResources, kUser, "/tmp"));
}

TEST(ConfigLocation, OutsideTheBundleIsLeftAlone) {
  EXPECT_EQ("/Users/a/cpc/snaps",
            relocate("file", "snap_path", "/Users/a/cpc/snaps"));
  EXPECT_EQ(kUser + "/snap", relocate("file", "snap_path", kUser + "/snap"));
  // A sibling whose name starts like the bundle's is not inside it.
  EXPECT_EQ("/Applications/konCePCja.app2/snap",
            relocate("file", "snap_path", "/Applications/konCePCja.app2/snap"));
  EXPECT_EQ("", relocate("file", "snap_path", ""));
}

TEST(ConfigLocation, ShippedAndOtherKeysStayInTheBundle) {
  EXPECT_EQ("../Resources/rom",
            relocate("rom", "rom_path", "../Resources/rom"));
  EXPECT_EQ("../Resources/resources",
            relocate("system", "resources_path", "../Resources/resources"));
  EXPECT_EQ("../Resources/hd.img",
            relocate("peripheral", "ide_master", "../Resources/hd.img"));
}

TEST(ConfigLocation, NoBundleOrNoUserFolderLeavesTheValue) {
  EXPECT_EQ("../Resources/snap",
            config_relocate_out_of_bundle(
                "file", "snap_path", "../Resources/snap", "", kUser, kMacOS));
  EXPECT_EQ("../Resources/snap", config_relocate_out_of_bundle(
                                     "file", "snap_path", "../Resources/snap",
                                     kResources, "", kMacOS));
}

TEST(ConfigLocation, TildeIsTheHomeDirectory) {
  EXPECT_EQ("/Users/a", config_expand_home("~", "/Users/a"));
  EXPECT_EQ("/Users/a/Library/x",
            config_expand_home("~/Library/x", "/Users/a"));
  EXPECT_EQ("~bob/x", config_expand_home("~bob/x", "/Users/a"));
  EXPECT_EQ("~/x", config_expand_home("~/x", ""));
  EXPECT_EQ("a/~/x", config_expand_home("a/~/x", "/Users/a"));
  EXPECT_EQ(kUser, macos_user_data_dir("/Users/a"));
  EXPECT_EQ("", macos_user_data_dir(nullptr));
  EXPECT_EQ("", macos_user_data_dir(""));
}

// The bundle config as `make macos_bundle` stamps it: every user-data key
// lands outside the bundle once "~" is expanded, every shipped key stays in.
TEST(ConfigLocation, TheBundleTemplateKeepsUserDataOutOfTheBundle) {
  std::ifstream f(source_dir() + "/koncepcja.cfg.tmpl");
  ASSERT_TRUE(f) << "could not read koncepcja.cfg.tmpl";
  std::string section, line;
  int user_keys = 0;
  while (std::getline(f, line)) {
    if (line.empty() || line[0] == '#') continue;
    if (line[0] == '[') {
      section = line.substr(1, line.find(']') - 1);
      continue;
    }
    const size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    const std::string key = line.substr(0, eq);
    std::string value = line.substr(eq + 1);
    const ConfigPathKind kind = config_path_kind(section, key);
    if (kind == ConfigPathKind::kUserData) {
      ++user_keys;
      EXPECT_EQ(std::string::npos, value.find("__SHARE_PATH__"))
          << section << "." << key << " is stamped as shipped content";
    }
    if (kind == ConfigPathKind::kShipped) {
      EXPECT_EQ(0u, value.find("__SHARE_PATH__")) << section << "." << key;
    }
    // The macOS bundle's stamping (makefile, macos_bundle).
    for (const auto& [from, to] :
         {std::pair<std::string, std::string>{"__SHARE_PATH__", "../Resources"},
          {"__USER_PATH__",
           "~/Library/Application Support/konCePCja/konCePCja"}}) {
      if (const size_t at = value.find(from); at != std::string::npos) {
        value.replace(at, from.size(), to);
      }
    }
    if (kind == ConfigPathKind::kUserData) {
      const std::string expanded = config_expand_home(value, "/Users/a");
      // printer_file stays "./printer.dat" (the working directory elsewhere)
      // and is moved when the config is read; the folders are stamped out.
      if (key != "printer_file") {
        EXPECT_EQ(expanded, relocate(section, key, expanded))
            << section << "." << key << " lands inside the bundle: " << value;
      }
      EXPECT_NE(std::string::npos,
                relocate(section, key, expanded).find("/Users/a/"))
          << section << "." << key << ": " << expanded;
    }
  }
  EXPECT_EQ(6, user_keys);
}

TEST(ConfigLocation, MigrationNeverTouchesShippedFiles) {
  std::ifstream f(source_dir() + "/tools/runtime_files.txt");
  ASSERT_TRUE(f) << "could not read tools/runtime_files.txt";
  std::vector<std::string> shipped;
  for (std::string line; std::getline(f, line);) {
    if (line.empty() || line[0] == '#') continue;
    if (line.rfind("macos: ", 0) == 0) line = line.substr(7);
    shipped.push_back(kResources + "/" + line);
  }
  ASSERT_FALSE(shipped.empty());
  for (const auto& [from, to] : bundle_user_file_moves(
           kResources, kUser, "/Users/a/.config/koncepcja")) {
    for (const std::string& s : shipped) {
      EXPECT_NE(0u, s.rfind(from + "/", 0)) << from << " holds " << s;
      EXPECT_NE(s, from);
    }
  }
}

TEST(ConfigLocation, MigrationListsTheOldFolders) {
  const auto moves = bundle_user_file_moves(kResources, kUser, "/p");
  const auto has = [&](const std::string& from, const std::string& to) {
    for (const auto& m : moves) {
      if (m.first == from && m.second == to) return true;
    }
    return false;
  };
  EXPECT_TRUE(has(kResources + "/snap", kUser + "/snap"));
  EXPECT_TRUE(has(kResources + "/screenshots", kUser + "/screenshots"));
  EXPECT_TRUE(has("/Applications/konCePCja.app/Contents/MacOS/printer.dat",
                  kUser + "/printer.dat"));
  EXPECT_TRUE(has(kResources + "/imgui.ini", "/p/imgui.ini"));
  EXPECT_TRUE(has(kResources + "/layouts", "/p/layouts"));
  EXPECT_TRUE(bundle_user_file_moves("", kUser, "/p").empty());
  EXPECT_EQ(2u, bundle_user_file_moves(kResources, "", "/p").size());
}

// ── move_user_files() on a real tree ──────────────────────────────────────

namespace {

namespace fs = std::filesystem;

struct TempTree {
  fs::path root;
  TempTree() {
    root =
        fs::temp_directory_path() /
        ("koncpc-move-" +
         std::to_string(::testing::UnitTest::GetInstance()->random_seed()) +
         "-" + ::testing::UnitTest::GetInstance()->current_test_info()->name());
    fs::remove_all(root);
    fs::create_directories(root);
  }
  ~TempTree() {
    std::error_code ec;
    fs::permissions(root / "ro", fs::perms::owner_all, fs::perm_options::add,
                    ec);
    fs::remove_all(root, ec);
  }
  void write(const fs::path& p, const std::string& text) const {
    fs::create_directories((root / p).parent_path());
    std::ofstream(root / p, std::ios::binary) << text;
  }
  // Writes the files a bundle ships and its list of them, as `make
  // macos_bundle` does.
  void ship(const fs::path& contents,
            const std::vector<std::string>& files) const {
    std::string list = std::string(kShippedFilesList) + "\n";
    for (const std::string& file : files) {
      write(contents / file, "shipped");
      list += file + "\n";
    }
    write(contents / kShippedFilesList, list);
  }
  std::string read(const fs::path& p) const {
    std::ifstream f(root / p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
  }
};

}  // namespace

TEST(ConfigLocation, CustomDirectoriesMigrateWithoutTouchingTheBundlePayload) {
  TempTree tree;
  const auto resources = tree.root / "Test.app/Contents/Resources";
  const auto macos = resources.parent_path() / "MacOS";
  const auto user = tree.root / "user";
  tree.write(resources / "mysnaps/nested/game.sna", "snapshot");
  tree.write(macos / "custom.dat", "printer");
  tree.ship(resources.parent_path(),
            {"Resources/rom/cpc.rom", "MacOS/koncepcja"});
  const ShippedFiles shipped(resources.parent_path());
  for (const auto& source :
       {resources / "rom", resources / "rom/cpc.rom", macos / "koncepcja",
        resources / "missing", tree.root}) {
    EXPECT_EQ(BundleSource::Skip,
              bundle_user_source(source, resources, shipped))
        << source;
  }
  UserFileMoves report;
  for (const auto& source : {resources / "mysnaps", macos / "custom.dat"}) {
    ASSERT_EQ(BundleSource::Move,
              bundle_user_source(source, resources, shipped));
    const auto target = config_relocate_out_of_bundle(
        "file", source == macos / "custom.dat" ? "printer_file" : "snap_path",
        source.string(), resources.string(), user.string(), macos);
    move_user_files(source, target, report);
  }
  EXPECT_TRUE(report.failed.empty());
  EXPECT_EQ("snapshot", tree.read(user / "mysnaps/nested/game.sna"));
  EXPECT_EQ("printer", tree.read(user / "custom.dat"));
#ifndef _WIN32
  fs::create_directory_symlink(resources / "rom", resources / "alias");
  EXPECT_EQ(
      BundleSource::Pending,
      bundle_user_source(resources / "alias/cpc.rom", resources, shipped));
#endif
}

TEST(ConfigLocation, NestedMacOSSettingsAgreeInEitherOrder) {
  TempTree t;
  const auto contents = t.root / "Test.app/Contents";
  const auto resources = contents / "Resources";
  const auto cwd = contents / "MacOS";
  t.ship(contents, {"MacOS/koncepcja"});
  for (bool parent_first : {true, false}) {
    const auto user = t.root / (parent_first ? "first" : "last");
    t.write(cwd / "foo/bar/game.cpr", "cart");
    t.write(cwd / "foo/a.sna", "snap");
    BundleMigration migration;
    std::vector<BundleSettingMove> settings;
    for (bool parent : {parent_first, !parent_first}) {
      const auto* key = parent ? "snap_path" : "cart_path";
      const auto* value = parent ? "foo" : "foo/bar";
      const auto target = config_relocate_out_of_bundle(
          "file", key, value, resources.string(), user.string(), cwd);
      EXPECT_EQ(user / value, fs::path(target));
      settings.push_back({cwd / value, target, key});
    }
    migrate_bundle_settings(settings, resources, user, migration);
    EXPECT_FALSE(migration.pending());
    EXPECT_EQ("cart", t.read(user / "foo/bar/game.cpr"));
    EXPECT_EQ("snap", t.read(user / "foo/a.sna"));
  }
}

#ifndef _WIN32
TEST(ConfigLocation, PendingParentProtectsNestedTargetsInEitherOrder) {
  for (bool parent_first : {true, false}) {
    TempTree t;
    const auto resources = t.root / "Contents/Resources";
    const auto user = t.root / "user";
    const auto foo = resources / "foo";
    t.ship(resources.parent_path(), {"MacOS/koncepcja"});
    t.write(foo / "bar/game.cpr", "cart");
    fs::create_directory_symlink("bar", foo / "alias");
    t.write(resources / "foobar/file", "other");
    std::vector<BundleSettingMove> settings{
        {foo, user / "foo", "snap_path"},
        {foo / "bar", user / "foo/bar", "cart_path"},
        {resources / "foobar", user / "foobar", "tape_path"}};
    if (!parent_first) std::swap(settings[0], settings[1]);
    BundleMigration first;
    migrate_bundle_settings(settings, resources, user, first);
    first.check_sources(resources.parent_path(), user);
    EXPECT_TRUE(first.retry("snap_path"));
    EXPECT_TRUE(first.retry("cart_path"));
    EXPECT_TRUE(first.retry("tape_path"));
    EXPECT_EQ("other", t.read(resources / "foobar/file"));
    EXPECT_EQ("cart", t.read(foo / "alias/game.cpr"));
    EXPECT_FALSE(fs::exists(user / "foo"));

    fs::remove(foo / "alias");
    BundleMigration next;
    migrate_bundle_settings(settings, resources, user, next);
    next.check_sources(resources.parent_path(), user);
    EXPECT_FALSE(next.pending());
    EXPECT_EQ("other", t.read(user / "foobar/file"));
    EXPECT_EQ("cart", t.read(user / "foo/bar/game.cpr"));
  }
}

TEST(ConfigLocation, PendingLegacyTreeProtectsNestedCustomSetting) {
  TempTree t;
  const auto resources = t.root / "Contents/Resources";
  const auto user = t.root / "user";
  const auto disk = resources / "disk";
  t.write(disk / "games/game.dsk", "disk");
  fs::create_directory_symlink("games", disk / "alias");
  BundleMigration migration;
  migrate_bundle_settings({{disk / "games", user / "disk/games", "dsk_path"}},
                          resources, user, migration);
  EXPECT_TRUE(migration.retry("dsk_path"));
  EXPECT_EQ("disk", t.read(disk / "alias/game.dsk"));
  EXPECT_FALSE(fs::exists(user / "disk"));
}

TEST(ConfigLocation, LinkedSourceProtectsSeparateTargetsAcrossConfigs) {
  for (const auto* target : {"data", "disk"}) {
    TempTree t;
    const auto resources = t.root / "Contents/Resources";
    const auto user = t.root / "user";
    t.ship(resources.parent_path(), {"MacOS/koncepcja"});
    t.write(resources / target / "game.dsk", "game");
    fs::create_directory_symlink(target, resources / "alias");
    const BundleSettingMove disk{resources / target, user / target, "dsk_path"};
    const BundleSettingMove alias{resources / "alias", user / "alias",
                                  "cart_path"};
    BundleMigration first;
    migrate_bundle_settings({disk, alias}, resources, user, first);
    first.check_sources(resources.parent_path(), user);
    EXPECT_TRUE(first.retry("dsk_path"));
    EXPECT_TRUE(first.retry("cart_path"));
    EXPECT_EQ("game", t.read(resources / "alias/game.dsk"));
    BundleMigration other;
    migrate_bundle_settings({disk}, resources, user, other);
    EXPECT_TRUE(other.retry("dsk_path"));
    EXPECT_EQ("game", t.read(resources / "alias/game.dsk"));
    fs::remove(resources / "alias");
    BundleMigration resolved;
    migrate_bundle_settings({disk}, resources, user, resolved);
    resolved.check_sources(resources.parent_path(), user);
    EXPECT_FALSE(resolved.pending());
    EXPECT_EQ("game", t.read(user / target / "game.dsk"));
  }
}

TEST(ConfigLocation, AbsentLegacySourceDoesNotRequireWritableDestination) {
  TempTree t;
  const auto resources = t.root / "Contents/Resources";
  const auto user = t.root / "user";
  fs::create_directories(user);
  fs::create_directory_symlink("elsewhere", user / "disk");
  BundleMigration migration;
  migrate_bundle_settings({}, resources, user, migration);
  EXPECT_FALSE(migration.pending());
}

TEST(ConfigLocation, LinkedSettingsStayPendingAcrossConfigChanges) {
  TempTree t;
  const auto contents = t.root / "Test.app/Contents";
  const auto resources = contents / "Resources";
  const auto user = t.root / "user";
  t.write(resources / "data/games/game.dsk", "disk");
  fs::create_directory_symlink("data", resources / "alias");
  for (const auto* name : {"alias", "alias/games"}) {
    BundleMigration first;
    const auto src = resources / name;
    const auto dst = config_relocate_out_of_bundle(
        "file", "dsk_path", src.string(), resources.string(), user.string(),
        contents / "MacOS");
    migrate_bundle_settings({{src, dst, "dsk_path"}}, resources, user, first);
    first.check_sources(contents, user);
    EXPECT_TRUE(first.retry("dsk_path"));
    EXPECT_TRUE(first.pending());
    EXPECT_EQ("disk", t.read(resources / "alias/games/game.dsk"));
    EXPECT_FALSE(fs::exists(dst));
  }
  BundleMigration next;
  next.check_sources(contents, user);
  EXPECT_TRUE(next.pending());
  fs::remove(resources / "alias");
  fs::rename(resources / "data", user / "alias");
  BundleMigration resolved;
  resolved.check_sources(contents, user);
  EXPECT_FALSE(resolved.pending());
  EXPECT_EQ("disk", t.read(user / "alias/games/game.dsk"));
}

TEST(ConfigLocation, NestedSettingsNeverMoveThroughALinkedDestination) {
  TempTree t;
  const auto contents = t.root / "Test.app/Contents";
  const auto src = contents / "MacOS/foo/bar";
  const auto user = t.root / "user";
  t.ship(contents, {"MacOS/koncepcja"});
  t.write(src / "cart.cpr", "mine");
  fs::create_directories(user);
  fs::create_directories(t.root / "other");
  fs::create_directory_symlink(t.root / "other", user / "foo");
  BundleMigration migration;
  migrate_bundle_settings({{src, user / "foo/bar/", "cart_path"}},
                          contents / "Resources", user, migration);
  EXPECT_TRUE(migration.pending());
  EXPECT_NE(std::string::npos,
            migration.problem().find("linked or inaccessible destination"))
      << migration.problem();
  EXPECT_TRUE(migration.retry("cart_path"));
  EXPECT_EQ("mine", t.read(src / "cart.cpr"));
  EXPECT_TRUE(fs::is_empty(t.root / "other"));
}

TEST(ConfigLocation, InaccessibleCustomSourceKeepsItsKey) {
  if (geteuid() == 0) GTEST_SKIP() << "root searches anything";
  TempTree t;
  const auto resources = t.root / "Contents/Resources";
  t.write(resources / "private/snap/a.sna", "data");
  fs::permissions(resources / "private", fs::perms::none);
  BundleMigration first;
  migrate_bundle_settings(
      {{resources / "private/snap", t.root / "user/snap", "snap_path"}},
      resources, t.root / "user", first);
  fs::permissions(resources / "private", fs::perms::owner_all);
  EXPECT_TRUE(first.pending());
  EXPECT_TRUE(first.retry("snap_path"));
  EXPECT_EQ("data", t.read(resources / "private/snap/a.sna"));
}
#endif

// ── The user's files in a folder the bundle ships (beads-hp2r.15) ─────────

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

TEST(MoveUserFiles, MovesAFolderTreeAndRemovesTheSource) {
  TempTree t;
  t.write("app/snap/a.sna", "A");
  t.write("app/snap/states/state1.sna", "S1");
  UserFileMoves r;
  move_user_files(t.root / "app/snap", t.root / "user/snap", r);
  EXPECT_EQ("A", t.read("user/snap/a.sna"));
  EXPECT_EQ("S1", t.read("user/snap/states/state1.sna"));
  EXPECT_FALSE(fs::exists(t.root / "app/snap"));
  EXPECT_EQ(2u, r.moved.size());
  EXPECT_TRUE(r.kept.empty());
  EXPECT_TRUE(r.failed.empty());
}

TEST(MoveUserFiles, NeverReplacesAFileAtTheDestination) {
  TempTree t;
  t.write("app/screenshots/s.png", "old");
  t.write("app/screenshots/t.png", "T");
  t.write("user/screenshots/s.png", "new");
  t.write("app/imgui.ini", "bundle");
  t.write("profile/imgui.ini", "profile");
  UserFileMoves r;
  move_user_files(t.root / "app/screenshots", t.root / "user/screenshots", r);
  move_user_files(t.root / "app/imgui.ini", t.root / "profile/imgui.ini", r);
  EXPECT_EQ("new", t.read("user/screenshots/s.png"));
  EXPECT_EQ("T", t.read("user/screenshots/t.png"));
  EXPECT_EQ("old", t.read("app/screenshots/s.png"));  // left where it was
  EXPECT_EQ("profile", t.read("profile/imgui.ini"));
  EXPECT_EQ("bundle", t.read("app/imgui.ini"));
  EXPECT_EQ(2u, r.kept.size());
  EXPECT_EQ(1u, r.moved.size());
}

TEST(MoveUserFiles, OnlyCompletedRelocationsCanBeSavedBeforeAnUpdate) {
  TempTree t;
  t.write("app/custom/a.sna", "original");
  t.write("app/custom/b.sna", "second");
  t.write("user/custom/a.sna", "existing");
  auto const migrate = [&] {
    BundleMigration migration;
    UserFileMoves report;
    move_user_files(t.root / "app/custom", t.root / "user/custom", report);
    migration.record(report, "snap_path");
    return migration;
  };
  auto const first = migrate();
  EXPECT_TRUE(first.pending());
  EXPECT_TRUE(first.retry("snap_path"));
  EXPECT_FALSE(first.retry("cart_path"));
  EXPECT_EQ("original", t.read("app/custom/a.sna"));
  EXPECT_EQ("existing", t.read("user/custom/a.sna"));
  EXPECT_EQ("second", t.read("user/custom/b.sna"));
  fs::rename(t.root / "user/custom/a.sna", t.root / "user/custom/other.sna");
  auto const second = migrate();
  EXPECT_FALSE(second.pending());
  EXPECT_FALSE(second.retry("snap_path"));
  EXPECT_EQ("original", t.read("user/custom/a.sna"));
}

TEST(MoveUserFiles, SwitchingConfigsDoesNotHideStrandedFiles) {
  TempTree t;
  const auto contents = t.root / "app/Contents";
  const auto user = t.root / "user";
  const auto source = contents / "Resources/my snaps";
  t.write(source / "one.sna", "original");
  t.write(user / "my snaps/one.sna", "existing");
  UserFileMoves report;
  move_user_files(source, user / "my snaps", report);
  BundleMigration first;
  first.record(report, "snap_path", source);
  first.check_sources(contents, user);
  ASSERT_TRUE(first.pending());

  BundleMigration other;
  other.check_sources(contents, user);
  EXPECT_TRUE(other.pending());
  EXPECT_FALSE(other.retry("snap_path"));
  EXPECT_EQ("original", t.read(source / "one.sna"));
  fs::rename(source / "one.sna", user / "recovered.sna");
  BundleMigration resolved;
  resolved.check_sources(contents, user);
  EXPECT_FALSE(resolved.pending());
}

TEST(MoveUserFiles, AnUnreadableOrTruncatedRecordKeepsUpdatesOff) {
  TempTree t;
  const auto contents = t.root / "app/Contents";
  const auto user = t.root / "user";
  const auto record = user / ".pending-bundle-moves";
  BundleMigration clean;
  clean.check_sources(contents, user);
  EXPECT_FALSE(clean.pending());
  EXPECT_FALSE(fs::exists(record));
  fs::create_directories(record);
  BundleMigration unreadable;
  unreadable.check_sources(contents, user);
  EXPECT_TRUE(unreadable.pending());
  fs::remove(record);
  t.write(record, "Resources/part");
  BundleMigration truncated;
  truncated.check_sources(contents, user);
  EXPECT_TRUE(truncated.pending());
}

TEST(MoveUserFiles, RunningAgainIsANoOp) {
  TempTree t;
  t.write("app/MacOS/printer.dat", "P");
  t.write("app/layouts/one.ini", "L");
  for (int run = 0; run < 2; ++run) {
    UserFileMoves r;
    move_user_files(t.root / "app/MacOS/printer.dat",
                    t.root / "user/printer.dat", r);
    move_user_files(t.root / "app/layouts", t.root / "profile/layouts", r);
    EXPECT_EQ(run == 0 ? 2u : 0u, r.moved.size()) << "run " << run;
    EXPECT_TRUE(r.kept.empty());
    EXPECT_TRUE(r.failed.empty());
  }
  EXPECT_EQ("P", t.read("user/printer.dat"));
  EXPECT_EQ("L", t.read("profile/layouts/one.ini"));
  UserFileMoves r;
  move_user_files(t.root / "missing", t.root / "user/missing", r);
  EXPECT_TRUE(r.moved.empty() && r.kept.empty() && r.failed.empty());
  EXPECT_FALSE(fs::exists(t.root / "user/missing"));
}

#ifndef _WIN32
TEST(MoveUserFiles, AnUnwritableDestinationIsReportedAndKeepsTheSource) {
  if (geteuid() == 0) GTEST_SKIP() << "root writes anywhere";
  TempTree t;
  t.write("app/snap/a.sna", "A");
  fs::create_directories(t.root / "ro");
  fs::permissions(t.root / "ro", fs::perms::owner_read | fs::perms::owner_exec);
  UserFileMoves r;
  move_user_files(t.root / "app/snap", t.root / "ro/snap", r);
  EXPECT_EQ(1u, r.failed.size());
  EXPECT_EQ("A", t.read("app/snap/a.sna"));
}

TEST(WritableDir, FallsBackWhenTheFolderCannotBeWritten) {
  if (geteuid() == 0) GTEST_SKIP() << "root writes anywhere";
  TempTree t;
  fs::create_directories(t.root / "ro");
  fs::permissions(t.root / "ro", fs::perms::owner_read | fs::perms::owner_exec);
  const std::string pref = (t.root / "pref").string();
  const auto pref_dir = [&pref] { return pref; };
  EXPECT_EQ(pref, writable_dir_or((t.root / "ro").string(), pref_dir));
  EXPECT_EQ(pref, writable_dir_or((t.root / "ro/sub").string(), pref_dir));
  EXPECT_EQ(pref, writable_dir_or("", pref_dir));
  // A missing folder that can be made is made and used.
  const std::string fresh = (t.root / "user/screenshots").string();
  EXPECT_EQ(fresh, writable_dir_or(fresh, pref_dir));
  EXPECT_TRUE(fs::is_directory(fresh));
  EXPECT_FALSE(fs::exists(fs::path(fresh) / ".koncepcja-write-probe"));
}
#endif

// ── Follow-up: lazy fallback, cached answer, safer moves ──────────────────

#ifndef _WIN32
TEST(WritableDir, AsksForTheFallbackOnlyWhenNeededAndNeverAnswersDot) {
  if (geteuid() == 0) GTEST_SKIP() << "root writes anywhere";
  TempTree t;
  int asked = 0;
  const auto pref = [&] {
    ++asked;
    return (t.root / "pref").string();
  };
  const std::string ok = (t.root / "ok").string();
  EXPECT_EQ(ok, writable_dir_or(ok, pref));
  EXPECT_EQ(0, asked);
  fs::create_directories(t.root / "ro");
  fs::permissions(t.root / "ro", fs::perms::owner_read | fs::perms::owner_exec);
  EXPECT_EQ((t.root / "pref").string(),
            writable_dir_or((t.root / "ro").string(), pref));
  EXPECT_EQ(1, asked);
  // Neither: nowhere, not "." (Contents/MacOS inside a bundle).
  EXPECT_EQ("", writable_dir_or((t.root / "ro").string(),
                                [] { return std::string(); }));
  EXPECT_EQ("", writable_dir_or((t.root / "ro").string(), [&] {
              return (t.root / "ro" / "sub").string();
            }));
}
#endif

TEST(WritableDirCache, ResolvesOncePerKey) {
  WritableDirCache cache;
  int resolved = 0;
  const auto resolve = [&](const std::string& key) {
    ++resolved;
    return key + "/states/";
  };
  // The save-state grid: 8 slots a frame, many frames.
  for (int frame = 0; frame < 60; ++frame) {
    for (int slot = 1; slot <= 8; ++slot) {
      EXPECT_EQ("/a/snap/states/", cache.get("/a/snap", resolve));
    }
  }
  EXPECT_EQ(1, resolved);
  EXPECT_EQ("/b/states/", cache.get("/b", resolve));
  EXPECT_EQ(2, resolved);
  cache.reset();
  cache.get("/b", resolve);
  EXPECT_EQ(3, resolved);
}

TEST(MoveUserFiles, DestinationCanItselfHaveATemporaryName) {
  TempTree t;
  t.write("app/snap/.koncepcja-move-0", "mine");
  UserFileMoves r;
  move_user_files(t.root / "app/snap", t.root / "user/snap", r);
  ASSERT_EQ(1u, r.moved.size());
  EXPECT_EQ("mine", t.read("user/snap/.koncepcja-move-0"));
  EXPECT_FALSE(fs::exists(t.root / "app/snap"));
}

TEST(MoveUserFiles, TemporaryNamesAlreadyInUseArePreserved) {
  TempTree t;
  t.write("app/imgui.ini", "whole");
  t.write("profile/imgui.ini.koncepcja-tmp", "mine");
  t.write("profile/.koncepcja-move-0/copy", "other launch");
  UserFileMoves r;
  move_user_files(t.root / "app/imgui.ini", t.root / "profile/imgui.ini", r);
  EXPECT_EQ("whole", t.read("profile/imgui.ini"));
  EXPECT_EQ("mine", t.read("profile/imgui.ini.koncepcja-tmp"));
  EXPECT_EQ("other launch", t.read("profile/.koncepcja-move-0/copy"));
  EXPECT_FALSE(fs::exists(t.root / "profile/.koncepcja-move-1"));
  EXPECT_FALSE(fs::exists(t.root / "app/imgui.ini"));
  EXPECT_EQ(1u, r.moved.size());
}

#ifndef _WIN32
TEST(MoveUserFiles, RelativeLinksKeepTheirTreeAndBlockUpdatesUntilResolved) {
  TempTree t;
  const auto contents = t.root / "Test.app/Contents";
  const auto src = contents / "Resources/custom";
  const auto user = t.root / "user";
  const auto dst = user / "custom";
  t.write(src.parent_path() / "target.dsk", "outside");
  t.write(src / "sibling.dsk", "inside");
  fs::create_directories(src / "nested");
  fs::create_symlink("../../target.dsk", src / "nested/game.dsk");
  fs::create_symlink("sibling.dsk", src / "other.dsk");
  UserFileMoves report;
  move_user_files(src, dst, report);
  EXPECT_TRUE(report.moved.empty());
  EXPECT_EQ("outside", t.read(src / "nested/game.dsk"));
  EXPECT_EQ("inside", t.read(src / "other.dsk"));
  EXPECT_FALSE(fs::exists(dst));
  BundleMigration first;
  first.record(report, "dsk_path", src);
  first.check_sources(contents, user);
  EXPECT_TRUE(first.pending());
  EXPECT_TRUE(first.retry("dsk_path"));
  BundleMigration later;
  later.check_sources(contents, user);
  EXPECT_TRUE(later.pending());

  fs::remove(src / "nested/game.dsk");
  fs::remove(src / "other.dsk");
  UserFileMoves retry;
  move_user_files(src, dst, retry);
  EXPECT_EQ("inside", t.read(dst / "sibling.dsk"));
  BundleMigration resolved;
  resolved.check_sources(contents, user);
  EXPECT_FALSE(resolved.pending());
}

TEST(MoveUserFiles, AFailedCopyLeavesNothingAtTheDestination) {
  if (geteuid() == 0) GTEST_SKIP() << "root reads anything";
  TempTree t;
  t.write("app/snap/a.sna", "A");
  fs::permissions(t.root / "app/snap/a.sna", fs::perms::none);
  UserFileMoves r;
  move_user_files(t.root / "app/snap", t.root / "user/snap", r);
  fs::permissions(t.root / "app/snap/a.sna",
                  fs::perms::owner_read | fs::perms::owner_write);
  EXPECT_EQ(1u, r.failed.size());
  EXPECT_FALSE(fs::exists(t.root / "user/snap/a.sna"));
  EXPECT_TRUE(fs::is_empty(t.root / "user/snap"));
  BundleMigration migration;
  migration.record(r, "snap_path");
  EXPECT_TRUE(migration.pending());
  EXPECT_TRUE(migration.retry("snap_path"));
  EXPECT_EQ("A", t.read("app/snap/a.sna"));  // still there, to try again
  // The next launch moves it once it can be read.
  UserFileMoves again;
  move_user_files(t.root / "app/snap", t.root / "user/snap", again);
  EXPECT_EQ(1u, again.moved.size());
  EXPECT_EQ("A", t.read("user/snap/a.sna"));
}

TEST(MoveUserFiles, AnErrorLookingAtTheSourceIsReported) {
  if (geteuid() == 0) GTEST_SKIP() << "root searches anything";
  TempTree t;
  t.write("ro/snap/a.sna", "A");
  fs::permissions(t.root / "ro", fs::perms::none);  // no search permission
  UserFileMoves r;
  move_user_files(t.root / "ro/snap", t.root / "user/snap", r);
  fs::permissions(t.root / "ro", fs::perms::owner_all);
  ASSERT_EQ(1u, r.failed.size());
  EXPECT_NE(std::string::npos, r.failed[0].find("ro/snap"));
  EXPECT_TRUE(r.moved.empty());
}
#endif

// Windows: the settings live in the user's profile, and those a user already
// has beside the program are the ones the first save copies there.
TEST(ConfigLocation, WindowsKeepsTheSettingsInTheUsersProfile) {
  EXPECT_EQ("", config_windows_profile_path(nullptr));
  EXPECT_EQ("", config_windows_profile_path(""));
  std::string const profile = config_windows_profile_path("C:/Users/a/Roaming");
  EXPECT_EQ("C:/Users/a/Roaming/konCePCja/koncepcja.cfg", profile);
  EXPECT_EQ(profile, config_save_path("C:/konCePCja/koncepcja.cfg",
                                      "C:/konCePCja", profile));
  EXPECT_EQ(profile, config_save_path(profile, "C:/konCePCja", profile));
  EXPECT_EQ("D:/mine.cfg",
            config_save_path("D:/mine.cfg", "C:/konCePCja", profile));
}

// The program's folder, reached by another name, is still that folder.
TEST(ConfigLocation, AnotherNameForTheProgramFolderIsRecognised) {
  namespace fs = std::filesystem;
  fs::path const dir = fs::temp_directory_path() / "koncpc-config-same-folder";
  fs::remove_all(dir);
  fs::create_directories(dir / "program");
  std::error_code ec;
  fs::create_directory_symlink(dir / "program", dir / "link", ec);
  if (ec) {
    fs::remove_all(dir);
    GTEST_SKIP() << "no links here: " << ec.message();
  }
  EXPECT_EQ("profile.cfg",
            config_save_path((dir / "link" / "koncepcja.cfg").string(),
                             (dir / "program").string(), "profile.cfg"));
  fs::remove_all(dir);
}

TEST(ConfigLocation, SidecarsComeAlongAndReplaceNothing) {
  namespace fs = std::filesystem;
  fs::path const dir = fs::temp_directory_path() / "koncpc-config-sidecars";
  fs::remove_all(dir);
  fs::create_directories(dir / "old" / "layouts");
  fs::create_directories(dir / "new" / "layouts");
  auto const write = [&](const char* name, const char* text) {
    std::ofstream(dir / name) << text;
  };
  auto const read = [&](const char* name) {
    std::ifstream f(dir / name);
    std::string s;
    std::getline(f, s);
    return s;
  };
  write("old/imgui.ini", "windows");
  write("old/layouts/a.ini", "old a");
  write("old/layouts/b.ini", "old b");
  write("new/layouts/a.ini", "new a");
  copy_config_sidecars(dir / "old", dir / "new");
  EXPECT_EQ("windows", read("new/imgui.ini"));
  EXPECT_EQ("new a", read("new/layouts/a.ini"));
  EXPECT_EQ("old b", read("new/layouts/b.ini"));
  EXPECT_EQ("windows", read("old/imgui.ini"));
  copy_config_sidecars(dir / "none", dir / "new");  // nothing there: nothing
  fs::remove_all(dir);
}
