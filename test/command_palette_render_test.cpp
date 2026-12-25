// The command palette driven as a user drives it: real frames, real key
// events, keyboard navigation on as in the application. The filter and the
// registry themselves are covered by command_palette.cpp.

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

#include "command_palette.h"
#include "devtools_windows.h"
#include "headless_imgui.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_state.h"
#include "imgui_ui.h"
#include "keyboard.h"
#include "koncepcja.h"
#include "menu_actions.h"
#include "menu_bridge.h"
#include "slotshandler.h"

extern t_CPC CPC;
extern t_drive driveA;

namespace {

using koncpc_test::HeadlessImGui;

class CommandPaletteKeys : public ::testing::Test {
 protected:
  void SetUp() override {
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    for (int i = 1; i <= 30; ++i) {
      std::string const name = "cmd" + std::to_string(i);
      palette_.register_command(name, "", "", [this, name]() { ran_ = name; });
    }
    palette_.set_ipc_handler([this](const std::string& cmd) {
      sent_.push_back(cmd);
      return std::string("OK\n");
    });
    palette_.open();
    frames(4);
  }

  void frames(int n) {
    gui_.settled_frames([this] { palette_.render(); }, n);
  }
  void press(ImGuiKey key) {
    ImGui::GetIO().AddKeyEvent(key, true);
    frames(1);
    ImGui::GetIO().AddKeyEvent(key, false);
    frames(2);
  }
  void type(const char* text) {
    ImGui::GetIO().AddInputCharactersUTF8(text);
    frames(2);
  }
  void click(ImVec2 at) {
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(at.x, at.y);
    frames(2);
    io.AddMouseButtonEvent(0, true);
    frames(1);
    io.AddMouseButtonEvent(0, false);
    frames(3);
  }
  static ImGuiWindow* list() {
    for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows) {
      if (std::string(w->Name).find("##CmdList") != std::string::npos) return w;
    }
    return nullptr;
  }

  HeadlessImGui gui_;
  CommandPalette palette_;
  std::string ran_;
  std::vector<std::string> sent_;
};

TEST_F(CommandPaletteKeys, ArrowsThenEnterRunTheHighlightedCommand) {
  // What an empty search lists, in the order it is shown.
  auto const shown = palette_.filter_commands("");
  ASSERT_GE(shown.size(), 4u);
  std::string const fourth = shown[3]->name;
  for (int i = 0; i < 4; ++i) press(ImGuiKey_DownArrow);
  press(ImGuiKey_UpArrow);
  press(ImGuiKey_Enter);
  EXPECT_EQ(fourth, ran_);
  EXPECT_FALSE(palette_.is_open());
}

TEST_F(CommandPaletteKeys, TypingAfterAnArrowStillFilters) {
  press(ImGuiKey_DownArrow);
  type("cmd17");
  press(ImGuiKey_Enter);
  EXPECT_EQ("cmd17", ran_);
}

TEST_F(CommandPaletteKeys, ANewFilterHighlightsItsFirstMatch) {
  for (int i = 0; i < 3; ++i) press(ImGuiKey_DownArrow);
  type("cmd2");
  std::string const best = palette_.filter_commands("cmd2")[0]->name;
  press(ImGuiKey_Enter);
  EXPECT_EQ(best, ran_);
}

TEST_F(CommandPaletteKeys, TheHighlightScrollsIntoView) {
  ASSERT_NE(nullptr, list());
  ASSERT_GT(list()->ScrollMax.y, 0.0f) << "the list must need scrolling";
  EXPECT_EQ(0.0f, list()->Scroll.y);
  for (int i = 0; i < 25; ++i) press(ImGuiKey_DownArrow);
  EXPECT_GT(list()->Scroll.y, 0.0f);
}

TEST_F(CommandPaletteKeys, AClickOnTheScrollbarLeavesTheKeyboardInTheBox) {
  ImGuiWindow const* const w = list();
  ASSERT_NE(nullptr, w);
  ASSERT_TRUE(w->ScrollbarY);
  click(ImVec2(w->Pos.x + w->Size.x - (w->ScrollbarSizes.x / 2),
               w->Pos.y + (w->Size.y / 2)));
  type("cmd17");
  press(ImGuiKey_Enter);
  EXPECT_EQ("cmd17", ran_);
}

TEST_F(CommandPaletteKeys, EnterOnAnUnavailableCommandKeepsTheBoxUsable) {
  palette_.register_command(
      "zzz off", "", "", [this]() { ran_ = "off"; }, [] { return false; },
      "not now");
  type("zzz off");
  press(ImGuiKey_Enter);
  EXPECT_EQ("", ran_);
  ASSERT_TRUE(palette_.is_open());
  frames(3);
  EXPECT_TRUE(ImGui::GetIO().WantTextInput);
}

TEST_F(CommandPaletteKeys, IpcHistoryIsRecalledIntoTheBoxAndSent) {
  ImGuiWindow* const win = ImGui::FindWindowByName("##CommandPalette");
  ASSERT_NE(nullptr, win);
  // The IPC tab is the second one: walk right along the tab row until the
  // list of commands is no longer drawn.
  float const y = win->DC.CursorStartPos.y + (ImGui::GetFrameHeight() / 2);
  for (float x = win->Pos.x + 20.0f; x < win->Pos.x + 300.0f; x += 15.0f) {
    click(ImVec2(x, y));
    if (!list()->Active) break;
  }
  ASSERT_FALSE(list()->Active) << "never reached the IPC tab";
  click(ImVec2(win->Pos.x + 60.0f, y + ImGui::GetFrameHeightWithSpacing() +
                                       ImGui::GetStyle().ItemSpacing.y));
  ASSERT_TRUE(ImGui::GetIO().WantTextInput) << "the IPC box has no keyboard";
  type("first");
  press(ImGuiKey_Enter);
  frames(3);
  type("second");
  press(ImGuiKey_Enter);
  frames(3);
  press(ImGuiKey_UpArrow);
  press(ImGuiKey_UpArrow);
  press(ImGuiKey_Enter);
  EXPECT_EQ((std::vector<std::string>{"first", "second", "first"}), sent_);
}

// -- Where it opens ---------------------------------------------------------

// Multi-viewport with the main window at (1000, 500) on the desktop, as the
// GPU plugins run it. ImGui asks the platform layer for the window's place.
class DesktopWindow {
 public:
  DesktopWindow() {
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;
    io.BackendFlags |= ImGuiBackendFlags_PlatformHasViewports |
                       ImGuiBackendFlags_RendererHasViewports;
    ImGuiPlatformIO& p = ImGui::GetPlatformIO();
    p.Platform_CreateWindow = [](ImGuiViewport*) {};
    p.Platform_DestroyWindow = [](ImGuiViewport*) {};
    p.Platform_ShowWindow = [](ImGuiViewport*) {};
    p.Platform_GetWindowPos = [](ImGuiViewport*) {
      return ImVec2(1000.0f, 500.0f);
    };
    p.Platform_SetWindowPos = [](ImGuiViewport*, ImVec2) {};
    p.Platform_GetWindowSize = [](ImGuiViewport*) {
      return ImGui::GetIO().DisplaySize;
    };
    p.Platform_SetWindowSize = [](ImGuiViewport*, ImVec2) {};
    p.Platform_SetWindowTitle = [](ImGuiViewport*, const char*) {};
    ImGuiPlatformMonitor monitor;
    monitor.MainSize = monitor.WorkSize = ImVec2(4000.0f, 3000.0f);
    p.Monitors.push_back(monitor);
    ImGui::GetMainViewport()->PlatformHandle = this;
  }
  DesktopWindow(const DesktopWindow&) = delete;
  DesktopWindow& operator=(const DesktopWindow&) = delete;
  DesktopWindow(DesktopWindow&&) = delete;
  DesktopWindow& operator=(DesktopWindow&&) = delete;
  ~DesktopWindow() { ImGui::DestroyPlatformWindows(); }
};

TEST(CommandPalettePlace, OpensOverTheMainWindowNotTheDesktopCorner) {
  HeadlessImGui gui;
  DesktopWindow const desktop;
  CommandPalette palette;
  palette.register_command("cmd", "", "", [] {});
  palette.open();
  for (int i = 0; i < 4; ++i) {
    gui.frame([&palette] { palette.render(); });
    ImGui::UpdatePlatformWindows();
  }
  ImGuiViewport* const vp = ImGui::GetMainViewport();
  ASSERT_EQ(1000.0f, vp->Pos.x) << "the stand-in window is not where it should";
  ImGuiWindow const* const win = ImGui::FindWindowByName("##CommandPalette");
  ASSERT_NE(nullptr, win);
  EXPECT_EQ(vp, win->Viewport);
  EXPECT_NEAR(vp->GetCenter().x, win->Pos.x + (win->Size.x / 2), 1.0f);
  EXPECT_GT(win->Pos.y, vp->Pos.y);

  // The backdrop covers the window, corner to corner.
  ImDrawList const* const back = ImGui::GetBackgroundDrawList(vp);
  ASSERT_GT(back->VtxBuffer.Size, 0);
  ImVec2 lo(1e9f, 1e9f);
  ImVec2 hi(-1e9f, -1e9f);
  for (const ImDrawVert& v : back->VtxBuffer) {
    lo = ImMin(lo, v.pos);
    hi = ImMax(hi, v.pos);
  }
  EXPECT_NEAR(vp->Pos.x, lo.x, 1.0f);
  EXPECT_NEAR(vp->Pos.y, lo.y, 1.0f);
  EXPECT_NEAR(vp->Pos.x + vp->Size.x, hi.x, 1.0f);
  EXPECT_NEAR(vp->Pos.y + vp->Size.y, hi.y, 1.0f);
}

// -- What the menu actions do -----------------------------------------------

class PaletteActions : public ::testing::Test {
 protected:
  void SetUp() override {
    imgui_register_action_commands(palette_);
    CPC.paused = false;  // applyKeypress() does nothing while paused
    std::fill(std::begin(keyboard_matrix), std::end(keyboard_matrix), 0xFF);
  }
  void TearDown() override {
    CPC.paused = saved_paused_;
    CPC.scr_fps = saved_fps_;
    driveA.altered = saved_altered_;
    imgui_state = saved_ui_;
    std::fill(std::begin(keyboard_matrix), std::end(keyboard_matrix), 0xFF);
  }
  bool run(KONCPC_KEYS action) {
    const char* const title = koncpc_find_action(action)->title;
    auto const& cmds = palette_.commands();
    auto it = std::find_if(cmds.begin(), cmds.end(),
                           [&](const auto& c) { return c.name == title; });
    return it != cmds.end() && palette_.run(*it);
  }

  CommandPalette palette_;
  bool saved_paused_ = CPC.paused;
  decltype(CPC.scr_fps) saved_fps_ = CPC.scr_fps;
  decltype(driveA.altered) saved_altered_ = driveA.altered;
  ImGuiUIState saved_ui_ = imgui_state;
};

TEST_F(PaletteActions, AnActionRunsAndPressesNoCpcKey) {
  auto const before = CPC.scr_fps;
  ASSERT_TRUE(run(KONCPC_FPS));
  EXPECT_NE(before != 0, CPC.scr_fps != 0) << "Show FPS did not toggle";

  imgui_state.fullscreen_request = -1;
  auto const saved_window = CPC.scr_window;
  ASSERT_TRUE(run(KONCPC_FULLSCRN));
  CPC.scr_window = saved_window;
  EXPECT_NE(-1, imgui_state.fullscreen_request) << "Fullscreen asked nothing";

  for (byte const row : keyboard_matrix) EXPECT_EQ(0xFF, row);
}

TEST_F(PaletteActions, EveryMenuActionIsListedAndNoScriptingOne) {
  for (const MenuAction& a : koncpc_menu_actions()) {
    auto const& cmds = palette_.commands();
    bool const listed =
        std::any_of(cmds.begin(), cmds.end(),
                    [&](const auto& c) { return c.name == a.title; });
    bool const scripting =
        a.action == KONCPC_DELAY || a.action == KONCPC_WAITBREAK;
    EXPECT_EQ(!scripting, listed) << a.title;
  }
}

// The menus and the palette are built from the same tables, so nothing can be
// in one and missing from the other.
TEST(UiCommands, ThePaletteOffersWhatTheMenusHold) {
  CommandPalette palette;
  imgui_register_action_commands(palette);
  imgui_register_ui_commands(palette);
  auto const listed = [&](const std::string& name) {
    auto const& cmds = palette.commands();
    return std::count_if(cmds.begin(), cmds.end(),
                         [&](const auto& c) { return c.name == name; });
  };
  for (const WindowMenuItem& w : koncpc_window_menu_items()) {
    EXPECT_EQ(1, listed(w.label)) << w.label;
  }
  for (const SettingsTabItem& t : koncpc_settings_tab_items()) {
    EXPECT_EQ(1, listed(std::string("Settings: ") + t.label)) << t.label;
  }
  EXPECT_EQ(1, listed("Load Tape..."));
  EXPECT_EQ(1, listed("Load Cartridge..."));
  EXPECT_EQ(1, listed("Eject Disk A"));
  EXPECT_EQ(1, listed("Save Disk A As .dsk..."));
  EXPECT_EQ(1, listed("About konCePCja"));
  for (const auto& c : palette.commands()) {
    EXPECT_EQ(1, listed(c.name)) << c.name << " is listed twice";
    EXPECT_NE("Pause", c.shortcut) << c.name << ": no key does that";
  }
}

TEST(UiCommands, TheWindowMenuHasEveryDevToolsWindow) {
  auto const& items = koncpc_window_menu_items();
  for (const DevToolsWindowInfo& w : kDevToolsWindows) {
    EXPECT_EQ(1, std::count_if(items.begin(), items.end(),
                               [&](const WindowMenuItem& it) {
                                 return std::string(it.key) == w.key;
                               }))
        << w.key;
  }
}

TEST(UiCommands, EveryMediaRowIsACommandOrRunsItself) {
  for (const MediaMenuItem& it : koncpc_media_menu_items()) {
    if (it.command != 0) {
      EXPECT_NE(nullptr,
                koncpc_find_action(static_cast<KONCPC_KEYS>(it.command)));
    } else {
      EXPECT_NE(nullptr, it.label);
      EXPECT_NE(nullptr, it.run);
    }
  }
}

}  // namespace
