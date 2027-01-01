// Scratch tree shared by the configuration and bundle migration tests.
#pragma once
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#include "config_location.h"

namespace config_test {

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

}  // namespace config_test
