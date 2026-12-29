#include <gtest/gtest.h>

#include <set>
#include <string>
#include <vector>

#include "ipc_config_save_testable.h"

namespace {
// A fake filesystem: the paths that exist and the paths that are writable,
// plus a log of every writability probe so a test can see what was checked.
struct FakeFs {
  std::set<std::string> existing;
  std::set<std::string> writable;
  std::vector<std::string> probed;

  ConfigSavePreflight check(const std::string& path,
                            bool parents_created = false) {
    return config_save_preflight(
        path, [this](const std::string& p) { return existing.count(p) > 0; },
        [this](const std::string& p) {
          probed.push_back(p);
          return writable.count(p) > 0;
        },
        parents_created);
  }
};
}  // namespace

// No config file at all (nothing loaded, no -c): ERR 404, and nothing on
// disk is probed.
TEST(ConfigSavePreflight, EmptyPathIsNoConfigFile) {
  FakeFs fs;
  EXPECT_EQ(fs.check(""), ConfigSavePreflight::NoConfigFile);
  EXPECT_TRUE(fs.probed.empty());
}

TEST(ConfigSavePreflight, ExistingWritableFileIsOk) {
  FakeFs fs;
  fs.existing = {"/home/u/k.cfg", "/home/u"};
  fs.writable = {"/home/u/k.cfg"};
  EXPECT_EQ(fs.check("/home/u/k.cfg"), ConfigSavePreflight::Ok);
  EXPECT_EQ(fs.probed, std::vector<std::string>{"/home/u/k.cfg"});
}

// An existing read-only file in a writable directory is still refused: the
// save rewrites the file in place.
TEST(ConfigSavePreflight, ExistingReadOnlyFileIsNotWritable) {
  FakeFs fs;
  fs.existing = {"/home/u/k.cfg", "/home/u"};
  fs.writable = {"/home/u"};
  EXPECT_EQ(fs.check("/home/u/k.cfg"), ConfigSavePreflight::NotWritable);
  EXPECT_EQ(fs.probed, std::vector<std::string>{"/home/u/k.cfg"});
}

// A -c file that does not exist yet: the save creates it, so the directory
// is what must be writable.
TEST(ConfigSavePreflight, MissingFileChecksItsDirectory) {
  FakeFs fs;
  fs.existing = {"/home/u"};
  fs.writable = {"/home/u"};
  EXPECT_EQ(fs.check("/home/u/new.cfg"), ConfigSavePreflight::Ok);
  EXPECT_EQ(fs.probed, std::vector<std::string>{"/home/u"});
}

TEST(ConfigSavePreflight, MissingFileInUnwritableDirectoryIsNotWritable) {
  FakeFs fs;
  fs.existing = {"/ro"};
  EXPECT_EQ(fs.check("/ro/new.cfg"), ConfigSavePreflight::NotWritable);
  EXPECT_EQ(fs.probed, std::vector<std::string>{"/ro"});
}

// A bare relative name has no parent path: it is created in the working
// directory, so "." is probed (an empty string would fail every access()).
TEST(ConfigSavePreflight, MissingBareRelativeNameChecksWorkingDirectory) {
  FakeFs fs;
  fs.writable = {"."};
  EXPECT_EQ(fs.check("new.cfg"), ConfigSavePreflight::Ok);
  EXPECT_EQ(fs.probed, std::vector<std::string>{"."});
}

TEST(ConfigSavePreflight, MissingRelativeNameWithDirectoryChecksThatDirectory) {
  FakeFs fs;
  fs.writable = {"sub"};
  EXPECT_EQ(fs.check("sub/new.cfg"), ConfigSavePreflight::Ok);
  EXPECT_EQ(fs.probed, std::vector<std::string>{"sub"});
}

// A bundle config saved to the profile path for the first time: the save
// creates ~/.config/koncepcja, so the nearest existing directory is probed.
TEST(ConfigSavePreflight, CreatedParentsCheckTheNearestExistingDirectory) {
  FakeFs fs;
  fs.existing = {"/home/u"};
  fs.writable = {"/home/u"};
  EXPECT_EQ(fs.check("/home/u/.config/koncepcja/koncepcja.cfg", true),
            ConfigSavePreflight::Ok);
  EXPECT_EQ(fs.probed, std::vector<std::string>{"/home/u"});

  FakeFs ro;
  ro.existing = {"/home/u"};
  EXPECT_EQ(ro.check("/home/u/.config/koncepcja/koncepcja.cfg", true),
            ConfigSavePreflight::NotWritable);
  EXPECT_EQ(ro.probed, std::vector<std::string>{"/home/u"});
}

// Without it, only the file's own directory counts, as before.
TEST(ConfigSavePreflight, WithoutCreatedParentsOnlyTheDirectoryCounts) {
  FakeFs fs;
  fs.existing = {"/home/u"};
  fs.writable = {"/home/u"};
  EXPECT_EQ(fs.check("/home/u/.config/koncepcja/koncepcja.cfg"),
            ConfigSavePreflight::NotWritable);
  EXPECT_EQ(fs.probed, std::vector<std::string>{"/home/u/.config/koncepcja"});
}
