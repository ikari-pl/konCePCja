// Paths in the program are UTF-8 on every system: SDL gives them that way. On
// Windows the C library and std::filesystem agree only because the application
// manifest (resources/koncepcja.manifest, in test_runner too) makes UTF-8 the
// process code page.

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "configuration.h"
#include "koncepcja_ipc_server.h"
#include "m4board.h"
#include "startup_manifest.h"
#include "utf8.h"

namespace {

// "Zolw" with a Polish Z, o and l: no Western European code page has them.
const std::string kTurtle = "\xC5\xBB\xC3\xB3\xC5\x82w";
// A byte no UTF-8 text holds on its own; the CPC sends it for its pound sign.
const std::string kNotUtf8 = "\xA3";

class Utf8Paths : public ::testing::Test {
 protected:
  std::filesystem::path dir_;

  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() /
           ("koncpc_utf8_paths_test-" +
            std::to_string(startup_manifest_self_pid()));
    std::filesystem::remove_all(dir_);
    std::filesystem::create_directories(dir_);
  }
  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }
};

TEST_F(Utf8Paths, FopenAndFilesystemReadANarrowPathAsUtf8) {
  // u8path() takes UTF-8 whatever the code page is.
  std::filesystem::path const file =
      dir_ / std::filesystem::u8path(kTurtle + ".dsk");
  EXPECT_EQ(file, dir_ / (kTurtle + ".dsk"));

  std::string const narrow = dir_.string() + "/" + kTurtle + ".dsk";
  FILE* f = fopen(narrow.c_str(), "wb");
  ASSERT_NE(nullptr, f);
  EXPECT_EQ(0, fclose(f));
  EXPECT_TRUE(std::filesystem::exists(file));
}

// With UTF-8 as the code page, Microsoft's std::filesystem throws on a name
// that is not UTF-8. A CPC program and a network client can both send one.
TEST_F(Utf8Paths, ANameThatIsNotUtf8IsAnErrorNotAnException) {
  constexpr uint8_t kCdLow = 0x08;
  constexpr uint8_t kCopyFileLow = 0x2A;
  constexpr uint8_t kCmdHigh = 0x43;
  bool const was_enabled = g_m4board.enabled;
  std::string const old_root = g_m4board.sd_root_path;
  m4board_cleanup();
  m4board_reset();
  g_m4board.enabled = true;
  g_m4board.sd_root_path = dir_.string();
  for (uint8_t const cmd : {kCdLow, kCopyFileLow}) {
    std::string const args = kNotUtf8 + '\0' + "copy" + '\0';
    g_m4board.cmd_buf = {static_cast<uint8_t>(args.size() + 2), cmd, kCmdHigh};
    g_m4board.cmd_buf.insert(g_m4board.cmd_buf.end(), args.begin(), args.end());
    EXPECT_NO_THROW(m4board_execute());
    EXPECT_NE(0, g_m4board.response[0]) << static_cast<int>(cmd);
  }
  m4board_cleanup();
  g_m4board.enabled = was_enabled;
  g_m4board.sd_root_path = old_root;

  EXPECT_NO_THROW(ipc_is_safe_path(kNotUtf8 + ".dsk"));
  EXPECT_TRUE(ipc_is_safe_path(kTurtle + ".dsk"));
}

#ifdef _WIN32
// Versions without the manifest saved paths in the ANSI code page.
TEST_F(Utf8Paths, AConfigInTheOldCodePageIsReadAsUtf8) {
  config::Config conf;
  conf.parseString("[file]\nmru_disk_00=C:\\" + kNotUtf8 + ".dsk\n");
  std::string const value = conf.getStringValue("file", "mru_disk_00", "");
  EXPECT_NE("", value);
  EXPECT_TRUE(utf8_is_valid(value));
}
#endif

}  // namespace
