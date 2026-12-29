/* plotter_export_svg_segments() error reporting (beads-5os).
 *
 * The SVG writer is the live export path behind IPC 'plotter export' and the
 * UI's Save SVG button. It used to return true whenever fopen() succeeded,
 * so a full disk left a truncated file behind an "exported SVG" message.
 */

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "file_size_limit.h"
#include "plotter.h"

namespace {

std::vector<PlotSegment> some_lines(int n) {
  std::vector<PlotSegment> segs;
  for (int i = 0; i < n; ++i) {
    PlotSegment s;
    s.x1 = static_cast<float>(i);
    s.y1 = 0;
    s.x2 = static_cast<float>(i);
    s.y2 = 1000;
    s.pen = 1 + (i % 2);
    segs.push_back(s);
  }
  return segs;
}

class PlotterSvgExportTest : public testing::Test {
 protected:
  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove(path_, ec);
  }
  std::string svg_of(const std::vector<PlotSegment>& segs) {
    PlotExportError err;
    EXPECT_TRUE(plotter_export_svg_segments(segs, path_.string(), err));
    std::ifstream in(path_);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
  }
  std::filesystem::path path_ =
      std::filesystem::temp_directory_path() / "koncepcja_plotter_export.svg";
};

}  // namespace

TEST_F(PlotterSvgExportTest, WritesCompleteDocument) {
  PlotExportError err;
  ASSERT_TRUE(plotter_export_svg_segments(some_lines(10), path_.string(), err));
  EXPECT_EQ(err.kind, PlotExportError::Kind::None);
  std::ifstream in(path_);
  std::stringstream ss;
  ss << in.rdbuf();
  EXPECT_NE(ss.str().find("</svg>"), std::string::npos);
}

TEST_F(PlotterSvgExportTest, FullAndLargeArcsAreDrawn) {
  PlotSegment arc;
  arc.type = PlotPrimitive::Arc;
  arc.x1 = arc.y1 = 1000;
  arc.radius = 500;
  arc.sweep_angle = -360;
  // As a path it would start and end in one point, and draw nothing.
  EXPECT_NE(svg_of({arc}).find("<circle cx=\"1000.0\" cy=\"6650.0\" "
                               "r=\"500.0\"/>"),
            std::string::npos);
  arc.sweep_angle = 270;
  EXPECT_NE(svg_of({arc}).find("M1500.0,6650.0 A500.0,500.0 0 0,0 646.4,6296.4 "
                               "A500.0,500.0 0 0,0 1000.0,7150.0\""),
            std::string::npos)
      << svg_of({arc});
}

TEST_F(PlotterSvgExportTest, LabelsKeepTheirSizeDirectionAndLegalText) {
  PlotSegment a;
  a.type = PlotPrimitive::Label;
  a.x1 = 100;
  a.y1 = 650;
  a.char_height = 0.5f;
  a.start_angle = 90;
  a.text =
      "a<\x01\x1b"
      "b";
  PlotSegment b = a;
  b.char_height = 1;
  b.start_angle = 0;
  std::string const svg = svg_of({a, b});
  EXPECT_NE(svg.find("font-size=\"200.0\""), std::string::npos) << svg;
  EXPECT_NE(svg.find("font-size=\"400.0\""), std::string::npos) << svg;
  EXPECT_NE(svg.find("transform=\"rotate(-90.00 100.0 7000.0)\">a&lt;b</text>"),
            std::string::npos)
      << svg;
  EXPECT_NE(svg.find("stroke=\"none\">a&lt;b</text>"), std::string::npos)
      << svg;
}

TEST_F(PlotterSvgExportTest, LineTypesBecomeDashes) {
  PlotSegment s;
  s.x2 = 250;
  EXPECT_EQ(svg_of({s}).find("dash"), std::string::npos);  // solid
  s.line_type = 3;
  s.pattern_len = 100;
  PlotSegment next = s;  // goes on where the first ends: so does the pattern
  next.x1 = 250;
  next.x2 = 300;
  std::string svg = svg_of({s, next});
  EXPECT_NE(svg.find("x2=\"250.0\" y2=\"7650.0\" stroke-dasharray=\"70.00 "
                     "30.00\" stroke-dashoffset=\"0.00\"/>"),
            std::string::npos)
      << svg;
  EXPECT_NE(svg.find("stroke-dashoffset=\"50.00\"/>"), std::string::npos)
      << svg;
  s.line_type = 0;  // a dot at each end
  svg = svg_of({s});
  EXPECT_NE(svg.find("stroke-dasharray=\"0.00 249.75\""), std::string::npos)
      << svg;
}

TEST_F(PlotterSvgExportTest, UnopenablePathFails) {
  // A directory cannot be opened for writing.
  PlotExportError err;
  err.kind = PlotExportError::Kind::WriteError;  // stale state must be cleared
  err.reason = "stale";
  EXPECT_FALSE(plotter_export_svg_segments(
      some_lines(1), std::filesystem::temp_directory_path().string(), err));
  EXPECT_EQ(err.kind, PlotExportError::Kind::CannotOpen);
  EXPECT_STREQ(err.token(), "cannot-open");
  EXPECT_FALSE(err.reason.empty()) << "failure must carry the OS-level reason";
  EXPECT_NE(err.reason, "stale");
  EXPECT_EQ(err.text().rfind("cannot open: ", 0), 0u);
}

TEST_F(PlotterSvgExportTest, WriteErrorAfterOpenFails) {
  if (!ScopedFileSizeLimit::supported()) {
    GTEST_SKIP() << "no per-process file size limit on this platform";
  }
  bool ok = true;
  PlotExportError err;
  {
    // Opens fine, then runs out of room a few hundred bytes in.
    ScopedFileSizeLimit const limit(256);
    ASSERT_TRUE(limit.active());
    ok = plotter_export_svg_segments(some_lines(200), path_.string(), err);
  }
  EXPECT_FALSE(ok) << "a truncated SVG was reported as exported";
  EXPECT_EQ(err.kind, PlotExportError::Kind::WriteError);
  EXPECT_STREQ(err.token(), "write-error");
  EXPECT_FALSE(err.reason.empty()) << "failure must carry the OS-level reason";
  EXPECT_EQ(err.text().rfind("write error: ", 0), 0u);
}
