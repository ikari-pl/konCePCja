// The [updates] config section: the updater's consent, the version the user
// chose to skip, when it last checked and how many GUI launches it has seen.
// Every key loadConfiguration reads, saveConfiguration must write back.

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#include "configuration.h"
#include "koncepcja.h"

namespace {

class UpdateConfig : public testing::Test {
 protected:
  void TearDown() override {
    for (const auto& path : paths_) {
      std::error_code ec;
      std::filesystem::remove(path, ec);
    }
  }

  // A fresh, empty file in the system temp directory.
  std::string tmpFile(const std::string& tag) {
    const auto* info = testing::UnitTest::GetInstance()->current_test_info();
    std::filesystem::path path = std::filesystem::temp_directory_path() /
                                 (std::string("koncpc_update_config_") +
                                  info->name() + "_" + tag + ".cfg");
    std::ofstream create(path.string(), std::ios::trunc);
    paths_.push_back(path);
    return path.string();
  }

 private:
  std::vector<std::filesystem::path> paths_;
};

TEST_F(UpdateConfig, RoundTrips) {
  const std::string first = tmpFile("first");
  const std::string second = tmpFile("second");
  {
    std::ofstream cfg(first);
    cfg << "[updates]\n"
        << "check=1\n"
        << "skipped=6.11.0\n"
        << "last_check=1766491200\n"
        << "launches=3\n";
  }

  t_CPC loaded[2];
  loadConfiguration(loaded[0], first);
  ASSERT_TRUE(saveConfiguration(loaded[0], second));
  loadConfiguration(loaded[1], second);

  for (const t_CPC& cpc : loaded) {
    EXPECT_EQ(update::Consent::Yes, cpc.updates.check);
    EXPECT_EQ("6.11.0", cpc.updates.skipped);
    EXPECT_EQ(int64_t{1766491200}, cpc.updates.last_check);
    EXPECT_EQ(3, cpc.updates.launches);
  }
}

// last_check is unix seconds: past 2038 it no longer fits an int, and a
// truncated value would make the updater check on every launch (or never).
TEST_F(UpdateConfig, LastCheckKeepsAllSixtyFourBits) {
  const std::string path = tmpFile("wide");
  t_CPC written;
  written.updates.check = update::Consent::No;
  written.updates.last_check = int64_t{4102444800};  // 2100-01-01
  ASSERT_TRUE(saveConfiguration(written, path));

  config::Config saved;
  saved.parseFile(path);
  EXPECT_EQ("4102444800", saved.getStringValue("updates", "last_check", ""));

  t_CPC read;
  loadConfiguration(read, path);
  EXPECT_EQ(int64_t{4102444800}, read.updates.last_check);
  EXPECT_EQ(update::Consent::No, read.updates.check);
}

TEST_F(UpdateConfig, SkippedSavesEmptyWhenUnset) {
  const std::string path = tmpFile("empty");
  t_CPC written;
  ASSERT_TRUE(saveConfiguration(written, path));

  // The parser reads an empty value as an absent key (as for ide_master), so
  // look at the text: the key is written, with nothing after the '='.
  std::ifstream in(path);
  const std::string text((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());
  EXPECT_NE(std::string::npos, text.find("\nskipped=\n")) << text;
}

// Out-of-range values from a hand-edited file: a consent other than -1, 0
// or 1 means "not asked", and a negative launch count reads as none.
TEST_F(UpdateConfig, OutOfRangeValuesFallBack) {
  const std::string path = tmpFile("range");
  {
    std::ofstream cfg(path);
    cfg << "[updates]\n"
        << "check=2\n"
        << "launches=-5\n";
  }

  t_CPC cpc;
  loadConfiguration(cpc, path);
  EXPECT_EQ(update::Consent::NotAsked, cpc.updates.check);
  EXPECT_EQ(0, cpc.updates.launches);
}

TEST_F(UpdateConfig, DefaultsWhenAbsent) {
  const std::string path = tmpFile("absent");
  {
    std::ofstream cfg(path);
    cfg << "[system]\n"
        << "model=2\n";
  }

  t_CPC cpc;
  loadConfiguration(cpc, path);
  EXPECT_EQ(update::Consent::NotAsked, cpc.updates.check);
  EXPECT_EQ("", cpc.updates.skipped);
  EXPECT_EQ(int64_t{0}, cpc.updates.last_check);
  EXPECT_EQ(0, cpc.updates.launches);
}

}  // namespace
