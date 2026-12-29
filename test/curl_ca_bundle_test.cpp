#include "curl_ca_bundle.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

namespace {

class CaBundleTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const std::string name =
        ::testing::UnitTest::GetInstance()->current_test_info()->name();
    dir_ = std::filesystem::temp_directory_path() / ("koncpc_ca_" + name);
    std::filesystem::create_directories(dir_);
    present_ = (dir_ / "present.pem").string();
    std::ofstream(present_) << "certificates";
    missing_ = (dir_ / "missing.pem").string();
  }
  void TearDown() override { std::filesystem::remove_all(dir_); }

  std::filesystem::path dir_;
  std::string present_, missing_;
};

TEST_F(CaBundleTest, AMissingBuiltInFileIsReplacedByTheSystemsOwn) {
  EXPECT_EQ(ca_bundle_override("/nowhere/built-in.crt",
                               {missing_.c_str(), present_.c_str()}),
            present_);
}

TEST_F(CaBundleTest, AWorkingBuiltInFileIsLeftAlone) {
  EXPECT_EQ(ca_bundle_override(present_.c_str(), {present_.c_str()}), "");
}

TEST_F(CaBundleTest, NoBuiltInFileOrNoCandidateChangesNothing) {
  EXPECT_EQ(ca_bundle_override(nullptr, {present_.c_str()}), "");
  EXPECT_EQ(ca_bundle_override(missing_.c_str(), {missing_.c_str()}), "");
}

}  // namespace
