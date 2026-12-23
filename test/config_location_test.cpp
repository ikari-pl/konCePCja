// config_location.h: a config read from the macOS app bundle is saved to the
// profile config instead.

#include "config_location.h"

#include <gtest/gtest.h>

namespace {

const std::string kResources = "/Applications/konCePCja.app/Contents/Resources";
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
