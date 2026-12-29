/* koncpc_set_renderer must ignore out-of-range plugin indices (beads-op21):
 * CPC.scr_style is unsigned, so a negative index would wrap to a huge value
 * and the plugin flip would index out of bounds.
 */

#include <gtest/gtest.h>

#include <climits>
#include <vector>

#include "imgui_state.h"
#include "imgui_ui_testable.h"
#include "koncepcja.h"
#include "menu_bridge.h"
#include "video_plugin.h"

extern t_CPC CPC;

namespace {

class RendererBoundsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    saved_list_ = video_plugin_list;
    saved_style_ = CPC.scr_style;
    saved_fallback_ = CPC.style_fallback;
    saved_pending_ = imgui_state.video_reinit_pending;
    video_plugin_list.assign(2, video_plugin{});
    CPC.scr_style = 7;
    imgui_state.video_reinit_pending = false;
  }
  void TearDown() override {
    video_plugin_list = saved_list_;
    CPC.scr_style = saved_style_;
    CPC.style_fallback = saved_fallback_;
    imgui_state.video_reinit_pending = saved_pending_;
  }

  std::vector<video_plugin> saved_list_;
  unsigned int saved_style_;
  koncpc::VideoStyleFallback saved_fallback_;
  bool saved_pending_;
};

TEST_F(RendererBoundsTest, OutOfRangeIndicesAreIgnored) {
  koncpc_set_renderer(-1);
  EXPECT_EQ(CPC.scr_style, 7u);
  EXPECT_FALSE(imgui_state.video_reinit_pending);

  koncpc_set_renderer(2);  // one past the end
  EXPECT_EQ(CPC.scr_style, 7u);
  EXPECT_FALSE(imgui_state.video_reinit_pending);

  koncpc_set_renderer(INT_MAX);  // far past the end
  EXPECT_EQ(CPC.scr_style, 7u);
  EXPECT_FALSE(imgui_state.video_reinit_pending);
}

TEST_F(RendererBoundsTest, ValidIndexIsApplied) {
  koncpc_set_renderer(0);  // low boundary is valid
  EXPECT_EQ(CPC.scr_style, 0u);
  EXPECT_TRUE(imgui_state.video_reinit_pending);

  koncpc_set_renderer(1);  // high boundary (size - 1)
  EXPECT_EQ(CPC.scr_style, 1u);
  EXPECT_TRUE(imgui_state.video_reinit_pending);
}

// Style 1 did not start and 0 stands in for it. Picking 0 makes it the choice
// that is saved; Cancel in Settings makes it a stand-in again.
TEST_F(RendererBoundsTest, PickingTheStandInMakesItTheChoice) {
  CPC.scr_style = 0;
  CPC.style_fallback.fell_back(1, 0);
  t_CPC const before = CPC;

  koncpc_set_renderer(0);
  EXPECT_EQ(CPC.style_fallback.to_save(CPC.scr_style), 0u);

  options_revert_settings(CPC, before);
  EXPECT_EQ(CPC.style_fallback.to_save(CPC.scr_style), 1u);
}

TEST_F(RendererBoundsTest, CancelTakesBackTheTextSize) {
  t_CPC before = CPC;
  before.ui_text_size = 100;
  CPC.ui_text_size = 175;
  options_revert_settings(CPC, before);
  EXPECT_EQ(100u, CPC.ui_text_size);
}

}  // namespace
