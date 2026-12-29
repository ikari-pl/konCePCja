#include "video_fallback.h"

#include <gtest/gtest.h>

#include <fstream>
#include <string>
#include <vector>

#include "video_plugin.h"

namespace {

std::vector<std::string> style_names() {
  std::vector<std::string> names;
  for (const video_plugin& plugin : video_plugin_list) {
    names.emplace_back(plugin.name);
  }
  return names;
}

TEST(VideoFallbackTest, AShaderThatFailsFallsBackToThePlainGpuStyleFirst) {
  auto const names = style_names();
  auto const order = koncpc::video_fallback_order(names, 18);  // CRT Full
  ASSERT_GE(order.size(), 2u);
  EXPECT_EQ("Direct", names[order[0]]);
  EXPECT_EQ("Direct (SDL)", names[order[1]]);
  // Direct itself failed: no GPU, so only the SDL ones are left.
  EXPECT_EQ("Direct (SDL)", names[koncpc::video_fallback_order(names, 0)[0]]);
}

TEST(VideoFallbackTest, TheConfigurationKeepsTheChosenStyle) {
  koncpc::VideoStyleFallback fallback;
  EXPECT_EQ(18u, fallback.to_save(18));
  fallback.fell_back(18, 11);
  EXPECT_EQ(18u, fallback.to_save(11));
  // The stand-in failed as well later on: the choice is still 18.
  fallback.fell_back(11, 12);
  EXPECT_EQ(18u, fallback.to_save(12));
  // A new choice is saved as it is.
  EXPECT_EQ(4u, fallback.to_save(4));
}

TEST(VideoFallbackTest, TheStandInCanBeChosenForGood) {
  koncpc::VideoStyleFallback fallback;
  fallback.fell_back(18, 0);
  fallback.chosen();  // the user picks 0 itself
  EXPECT_EQ(0u, fallback.to_save(0));

  fallback.fell_back(18, 0);
  fallback.chosen();  // 12, and back to 0
  EXPECT_EQ(12u, fallback.to_save(12));
  fallback.chosen();
  EXPECT_EQ(0u, fallback.to_save(0));

  // 18 again: it fails again, and is the choice again.
  fallback.chosen();
  fallback.fell_back(18, 0);
  EXPECT_EQ(18u, fallback.to_save(0));
}

TEST(VideoFallbackTest, EveryStyleInTheListIsKept) {
  unsigned int const count =
      static_cast<unsigned int>(video_plugin_list.size());
  for (unsigned int s = 0; s < count; ++s) {
    EXPECT_EQ(s, koncpc::migrate_scr_style(s, count)) << s;
  }
  for (unsigned int s = count; s <= 30; ++s) {
    EXPECT_LT(koncpc::migrate_scr_style(s, count), count) << s;
  }
  EXPECT_EQ(99u, koncpc::migrate_scr_style(99, count));
}

// The styles the configuration files list are the ones there are.
TEST(VideoFallbackTest, TheConfigurationTemplatesListTheStyles) {
  auto const names = style_names();
  for (const char* file : {"koncepcja.cfg.tmpl", "koncepcja.cfg.example"}) {
    std::ifstream in(file);
    std::string const text(std::istreambuf_iterator<char>(in), {});
    ASSERT_FALSE(text.empty()) << file;
    for (size_t i = 0; i < names.size(); ++i) {
      std::string const line =
          "#    " + std::to_string(i) + " = " + names[i] + "\n";
      EXPECT_NE(std::string::npos, text.find(line)) << file << ": " << line;
    }
  }
}

}  // namespace
