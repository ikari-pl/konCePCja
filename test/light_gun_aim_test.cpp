// The light gun aims at the picture where the window shows it: the main
// window's in the classic layout, the CPC Screen window's in the docked one.

#include <gtest/gtest.h>

#include <optional>

#include "headless_imgui.h"
#include "imgui.h"
#include "imgui_state.h"
#include "imgui_ui_testable.h"
#include "koncepcja.h"
#include "video_plugin.h"
#include "workspace_layout.h"

extern t_CPC CPC;
extern video_plugin* vid_plugin;

namespace {

using koncpc_test::HeadlessImGui;

class LightGunAimTest : public ::testing::Test {
 protected:
  void SetUp() override {
    saved_state_ = imgui_state;
    saved_cpc_ = CPC;
    saved_plugin_ = vid_plugin;
    imgui_state = ImGuiUIState{};
    plugin_.x_offset = 10;
    plugin_.y_offset = 20;
    plugin_.width = 384;
    plugin_.height = 136;
    vid_plugin = &plugin_;
    CPC.workspace_layout = t_CPC::WorkspaceLayoutMode::Docked;
    CPC.cpc_screen_scale = t_CPC::ScreenScale::Fit;
  }
  void TearDown() override {
    imgui_state = saved_state_;
    CPC = saved_cpc_;
    vid_plugin = saved_plugin_;
  }

  // The CPC Screen window at (700, 300), its picture 768x540 pixels.
  void draw() {
    ui_.settled_frames([] {
      ImGui::SetNextWindowPos(ImVec2(700, 300));
      ImGui::SetNextWindowSize(ImVec2(600, 500));
      workspace_render_cpc_picture(1, 768, 540);
    });
  }

  HeadlessImGui ui_;
  video_plugin plugin_{};
  ImGuiUIState saved_state_;
  t_CPC saved_cpc_;
  video_plugin* saved_plugin_ = nullptr;
};

TEST_F(LightGunAimTest, TheDockedPictureIsTheTarget) {
  draw();
  HostPicture const& shown = imgui_state.docked_picture;
  ASSERT_GE(shown.left, 700);
  ASSERT_GE(shown.top, 300);
  ASSERT_FLOAT_EQ(shown.width, 600);

  // Row 204 of 272 is three quarters of the way down, column 192 a quarter
  // across.
  cpc_aim_light_gun(shown.left + (shown.width / 4),
                    shown.top + (shown.height * 3 / 4));
  EXPECT_NEAR(CPC.phazer_x, 192, 1);
  EXPECT_NEAR(CPC.phazer_y, 204, 1);

  // The same point of a window that does not show the picture.
  cpc_aim_light_gun(shown.left, shown.top, shown.window_id + 1);
  EXPECT_NEAR(CPC.phazer_y, 204, 1);

  // One coordinate leaves the other.
  cpc_aim_light_gun(shown.left, std::nullopt);
  EXPECT_EQ(CPC.phazer_x, 0U);
  EXPECT_NEAR(CPC.phazer_y, 204, 1);
}

TEST_F(LightGunAimTest, TheClassicLayoutUsesTheMainWindowsPicture) {
  draw();
  CPC.workspace_layout = t_CPC::WorkspaceLayoutMode::Classic;
  cpc_aim_light_gun(10 + 192, 20 + 68);
  EXPECT_EQ(CPC.phazer_x, 384U);
  EXPECT_NEAR(CPC.phazer_y, 136, 1);
}

// The UI keeps the mouse over its windows; a shot at the docked picture has to
// get past that, one at a window in front of it must not.
TEST_F(LightGunAimTest, OnlyAPointerOnThePictureShootsAtIt) {
  ImGui::GetIO().AddMousePosEvent(1000, 550);
  draw();
  EXPECT_TRUE(imgui_state.docked_picture_hovered);
  EXPECT_TRUE(ImGui::GetIO().WantCaptureMouse);

  ImGui::GetIO().AddMouseButtonEvent(0, true);
  draw();
  EXPECT_TRUE(imgui_state.docked_picture_hovered) << "the button is held";
  ImGui::GetIO().AddMouseButtonEvent(0, false);

  ImGui::GetIO().AddMousePosEvent(100, 100);
  draw();
  EXPECT_FALSE(imgui_state.docked_picture_hovered);
}

// A field being typed in elsewhere keeps the keyboard, not the gun.
TEST_F(LightGunAimTest, ATextFieldInUseDoesNotStopTheShot) {
  char text[8] = "";
  bool focus = false;
  bool typing = false;
  ImGui::GetIO().AddMousePosEvent(1000, 550);
  const auto body = [&] {
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(200, 100));
    ImGui::Begin("Notes");
    if (focus) ImGui::SetKeyboardFocusHere();
    focus = false;
    ImGui::InputText("##note", text, sizeof(text));
    typing = ImGui::IsItemActive();
    ImGui::End();
    ImGui::SetNextWindowPos(ImVec2(700, 300));
    ImGui::SetNextWindowSize(ImVec2(600, 500));
    workspace_render_cpc_picture(1, 768, 540);
  };
  ui_.settled_frames(body);
  focus = true;  // once both windows are there: a new one takes the focus
  ui_.settled_frames(body);
  ASSERT_TRUE(typing);
  EXPECT_TRUE(imgui_state.docked_picture_hovered);
}

TEST(LightGunButtonTest, OnlyTheTriggerPassesTheUi) {
  EXPECT_TRUE(light_gun_takes_button(true, false, true, false));
  EXPECT_FALSE(light_gun_takes_button(true, false, false, false))
      << "a click on another window";
  EXPECT_FALSE(light_gun_takes_button(true, true, true, false))
      << "the picture's menu";
  EXPECT_TRUE(light_gun_takes_button(false, false, false, true))
      << "let go outside the picture";
  EXPECT_FALSE(light_gun_takes_button(false, false, true, false));
}

}  // namespace
