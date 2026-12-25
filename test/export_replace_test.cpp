/* The one-shot exports (PNG, SVG, instruction trace) replace a file only with
 * a whole new one: a full disk leaves the one that was there.
 */

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <vector>

#include "file_size_limit.h"
#include "plotter.h"
#include "savepng.h"
#include "startup_manifest.h"
#include "trace.h"

namespace {

namespace fs = std::filesystem;

// Not a compressible picture, so that it is larger than the limit below.
bool export_png(const std::string& path) {
  constexpr int kSide = 32;
  std::vector<uint8_t> pixels(static_cast<size_t>(kSide) * kSide * 4);
  uint32_t noise = 1;
  for (uint8_t& p : pixels) {
    noise = (noise * 1103515245U) + 12345U;
    p = static_cast<uint8_t>(noise >> 16);
  }
  std::string error;
  return save_png_rgba32(pixels.data(), kSide, kSide, kSide * 4, path, error) ==
         0;
}

bool export_svg(const std::string& path) {
  PlotExportError err;
  return plotter_export_svg_segments(std::vector<PlotSegment>(200), path, err);
}

bool export_trace(const std::string& path) {
  return TraceRecorder::write_entries(std::vector<TraceEntry>(200), path);
}

class ExportReplaceTest : public testing::Test {
 protected:
  void SetUp() override {
    dir_ = fs::temp_directory_path() /
           ("koncepcja-export-" + std::to_string(startup_manifest_self_pid()));
    fs::create_directories(dir_);
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }

  void check(const std::function<bool(const std::string&)>& write) {
    fs::path const path = dir_ / "file.out";
    std::ofstream(path) << "mine";
    if (ScopedFileSizeLimit::supported()) {
      bool ok = true;
      {
        ScopedFileSizeLimit const limit(256);
        ASSERT_TRUE(limit.active());
        ok = write(path.string());
      }
      EXPECT_FALSE(ok);
      EXPECT_EQ("mine", contents(path));
      EXPECT_EQ(1, files()) << "part of a file was left behind";
    }
    EXPECT_TRUE(write(path.string()));
    EXPECT_GT(contents(path).size(), 256U);
    EXPECT_EQ(1, files());
  }

  static std::string contents(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
  }
  std::ptrdiff_t files() const {
    return std::distance(fs::directory_iterator(dir_), {});
  }

  fs::path dir_;
};

TEST_F(ExportReplaceTest, Png) { check(export_png); }
TEST_F(ExportReplaceTest, Svg) { check(export_svg); }
TEST_F(ExportReplaceTest, Trace) { check(export_trace); }

}  // namespace
