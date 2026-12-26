// The UI shell without a window: file dialog results, the F1 hub, the status
// bar, the Layout menu, the virtual keyboard and the theme.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "autotype.h"
#include "cpc_key_tables.h"
#include "drive_status.h"
#include "errors.h"
#include "headless_imgui.h"
#include "host_state.h"
#include "hw_views.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_state.h"
#include "imgui_ui.h"
#include "imgui_ui_testable.h"
#include "keyboard.h"
#include "koncepcja.h"
#include "media_open.h"
#include "slotshandler.h"
#include "startup_manifest.h"
#include "stuck_z80_thread.h"
#include "subcycle_bridge.h"
#include "vkeyboard_keys.h"

extern t_CPC CPC;
extern t_drive driveA;
extern t_drive driveB;

namespace {

using koncpc_test::HeadlessImGui;
using koncpc_test::StuckZ80Thread;

std::string last_toast() {
  std::vector<ImGuiUIState::Toast> shown;
  imgui_toasts_tick(0.0f, shown);
  return shown.empty() ? "" : shown.back().message;
}

class UiShell : public ::testing::Test {
 protected:
  void SetUp() override {
    saved_state_ = imgui_state;
    saved_cpc_ = CPC;
    imgui_state = ImGuiUIState{};
    dir_ =
        std::filesystem::temp_directory_path() /
        ("koncepcja-ui-shell-" + std::to_string(startup_manifest_self_pid()));
    std::filesystem::create_directories(dir_ / "states");
    CPC.snap_path = dir_.string();
  }
  void TearDown() override {
    imgui_state = saved_state_;
    CPC = saved_cpc_;
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  // Moves the mouse over the display until the item `id` is under it, and
  // leaves it there.
  static bool hover(HeadlessImGui& gui, const std::function<void()>& draw,
                    const char* window, const char* id) {
    for (float y = 4.0f; y < 1000.0f; y += 12.0f) {
      for (float x = 4.0f; x < 1600.0f; x += 24.0f) {
        ImGui::GetIO().AddMousePosEvent(x, y);
        gui.frame(draw);
        ImGuiWindow const* w = ImGui::FindWindowByName(window);
        if (w != nullptr &&
            ImGui::GetCurrentContext()->HoveredId == ImHashStr(id, 0, w->ID)) {
          return true;
        }
      }
    }
    return false;
  }
  static void click(HeadlessImGui& gui, const std::function<void()>& draw) {
    ImGui::GetIO().AddMouseButtonEvent(0, true);
    gui.settled_frames(draw, 2);
    ImGui::GetIO().AddMouseButtonEvent(0, false);
    gui.settled_frames(draw, 2);
  }

  // The F1 menu in Save mode with every slot taken, slot 1 clicked.
  void ask_to_overwrite_slot_1(HeadlessImGui& gui,
                               const std::function<void()>& draw) {
    for (int i = 1; i <= 8; ++i) {
      std::ofstream(state_file(i)) << "mine";
    }
    imgui_state.show_menu = true;
    imgui_state.menu_just_opened = true;
    gui.settled_frames(draw);
    ASSERT_TRUE(hover(gui, draw, "konCePCja", "Save"));
    click(gui, draw);
    ASSERT_TRUE(hover(gui, draw, "konCePCja", "##slot1"));
    click(gui, draw);
    ASSERT_TRUE(ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup));
  }
  void expect_states_untouched() const {
    for (int i = 1; i <= 8; ++i) {
      std::string text;
      std::ifstream(state_file(i)) >> text;
      EXPECT_EQ("mine", text) << i;
    }
  }
  std::filesystem::path state_file(int i) const {
    return dir_ / "states" / ("state" + std::to_string(i) + ".sna");
  }

  std::filesystem::path dir_;
  ImGuiUIState saved_state_;
  t_CPC saved_cpc_;
};

float luminance(ImVec4 const& c) {
  auto lin = [](float v) {
    return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
  };
  return (0.2126f * lin(c.x)) + (0.7152f * lin(c.y)) + (0.0722f * lin(c.z));
}

float contrast(ImVec4 const& a, ImVec4 const& b) {
  float const la = luminance(a);
  float const lb = luminance(b);
  return (std::max(la, lb) + 0.05f) / (std::min(la, lb) + 0.05f);
}

}  // namespace

// ── File dialogs ────────────────────────────────────────────────────────────

TEST_F(UiShell, ADialogResultRunsOnTheUiThreadNotTheDialogsOwn) {
  std::string picked;
  std::thread::id ran_on;
  std::thread([&] {
    const char* const list[] = {"/games/one.dsk", nullptr};
    imgui_dialog_closed(list, [&](const std::string& path) {
      picked = path;
      ran_on = std::this_thread::get_id();
    });
  }).join();
  EXPECT_EQ("", picked) << "ran in SDL's callback";
  imgui_run_dialog_results();
  EXPECT_EQ("/games/one.dsk", picked);
  EXPECT_EQ(std::this_thread::get_id(), ran_on);
}

TEST_F(UiShell, TwoDialogsClosedInOneFrameBothCount) {
  std::vector<std::string> picked;
  auto keep = [&](const std::string& path) { picked.push_back(path); };
  const char* const a[] = {"a", nullptr};
  const char* const b[] = {"b", nullptr};
  imgui_dialog_closed(a, keep);
  imgui_dialog_closed(b, keep);
  imgui_run_dialog_results();
  EXPECT_EQ((std::vector<std::string>{"a", "b"}), picked);
}

TEST_F(UiShell, ADialogThatCannotOpenSaysSoAndACancelledOneDoesNot) {
  bool ran = false;
  auto mark = [&](const std::string&) { ran = true; };
  const char* const cancelled[] = {nullptr};
  imgui_dialog_closed(cancelled, mark);
  imgui_run_dialog_results();
  EXPECT_EQ("", last_toast());

  imgui_dialog_closed(nullptr, mark);
  imgui_run_dialog_results();
  EXPECT_NE(std::string::npos,
            last_toast().find("Could not open the file dialog"));
  EXPECT_FALSE(ran);
}

TEST(DialogFolders, KeepTheSeparatorThatMakesThemFolders) {
  EXPECT_EQ("/", folder_of("/game.dsk"));
  EXPECT_EQ("C:\\", folder_of("C:\\game.dsk"));
  EXPECT_EQ("/home/a/", folder_of("/home/a/game.dsk"));
  EXPECT_EQ("", folder_of("game.dsk"));

  EXPECT_EQ("/home/a/", dialog_folder("/home/a"));
  EXPECT_EQ("/home/a/", dialog_folder("/home/a/"));
  EXPECT_EQ("C:\\Games\\", dialog_folder("C:\\Games"));
  EXPECT_EQ("", dialog_folder(""));
}

// ── Opening media ───────────────────────────────────────────────────────────

TEST_F(UiShell, ARefusedFileSaysWhyAndStaysOffTheRecentList) {
  CPC.mru_disks.clear();
  MediaOpenResult const missing =
      media_open(MediaKind::DiskA, (dir_ / "gone.dsk").string());
  EXPECT_FALSE(missing.ok);
  EXPECT_NE(std::string::npos, missing.message.find("gone.dsk"));
  EXPECT_NE(std::string::npos,
            missing.message.find(media_error_text(ERR_FILE_NOT_FOUND)));

  std::string const junk = (dir_ / "junk.dsk").string();
  std::ofstream(junk) << "not a disk image";
  MediaOpenResult const invalid = media_open(MediaKind::DiskA, junk);
  EXPECT_FALSE(invalid.ok);
  EXPECT_NE(missing.message, invalid.message);
  EXPECT_TRUE(CPC.mru_disks.empty());
}

TEST_F(UiShell, AFileIsNotLoadedBesideARunningFrame) {
  bool const was_paused = CPC.paused;
  if (!CPC.paused) g_emu_paused.store(false);
  cpc_resume();
  {
    StuckZ80Thread const stuck(30);
    for (MediaKind const kind :
         {MediaKind::DiskA, MediaKind::DiskB, MediaKind::Tape}) {
      EXPECT_NE(std::string::npos,
                media_open(kind, (dir_ / "gone.dsk").string())
                    .message.find(media_error_text(ERR_Z80_NOT_IDLE)));
    }
  }
  if (was_paused) cpc_pause();
}

TEST(MediaOpen, EveryLoadErrorHasItsOwnWords) {
  for (int const rc :
       {ERR_FILE_NOT_FOUND, ERR_FILE_UNZIP_FAILED, ERR_FILE_UNSUPPORTED,
        ERR_SNA_INVALID, ERR_SNA_SIZE, ERR_SNA_CPC_TYPE, ERR_DSK_INVALID,
        ERR_DSK_SIDES, ERR_DSK_SECTORS, ERR_TAP_INVALID, ERR_TAP_UNSUPPORTED,
        ERR_TAP_BAD_VOC, ERR_CPR_INVALID, ERR_Z80_NOT_IDLE}) {
    EXPECT_EQ(std::string::npos, media_error_text(rc).find("error ")) << rc;
  }
  EXPECT_NE(std::string::npos, media_error_text(ERR_SNA_SIZE).find("RAM"));
}

TEST(MediaOpen, TheSlotFollowsTheExtension) {
  EXPECT_EQ(MediaKind::DiskA, media_kind_of("a.DSK"));
  EXPECT_EQ(MediaKind::DiskA, media_kind_of("a.hfe"));
  EXPECT_EQ(MediaKind::Tape, media_kind_of("a.cdt"));
  EXPECT_EQ(MediaKind::Snapshot, media_kind_of("a.sna"));
  EXPECT_EQ(MediaKind::Cartridge, media_kind_of("a.xpr"));
  EXPECT_FALSE(media_kind_of("a.txt").has_value());
  EXPECT_FALSE(media_kind_of("no-such.zip").has_value());
}

TEST_F(UiShell, AZipGoesWhereItsFirstFileBelongs) {
  // A ZIP of one stored file, t.cdt.
  static const unsigned char kZip[] = {
      80,  75,  3,   4,   20,  0,   0,   0,   0,  0, 0,  0, 33,  0, 131, 22,
      220, 140, 1,   0,   0,   0,   1,   0,   0,  0, 5,  0, 0,   0, 116, 46,
      99,  100, 116, 120, 80,  75,  1,   2,   20, 3, 20, 0, 0,   0, 0,   0,
      0,   0,   33,  0,   131, 22,  220, 140, 1,  0, 0,  0, 1,   0, 0,   0,
      5,   0,   0,   0,   0,   0,   0,   0,   0,  0, 0,  0, 128, 1, 0,   0,
      0,   0,   116, 46,  99,  100, 116, 80,  75, 5, 6,  0, 0,   0, 0,   1,
      0,   1,   0,   51,  0,   0,   0,   36,  0,  0, 0,  0, 0};
  std::string const path = (dir_ / "tape.zip").string();
  std::ofstream(path, std::ios::binary)
      .write(reinterpret_cast<const char*>(kZip), sizeof(kZip));
  EXPECT_EQ(MediaKind::Tape, media_kind_of(path));
}

TEST(MediaOpen, WhatNeedsTypingSaysWhat) {
  EXPECT_NE(std::string::npos,
            media_next_step(MediaKind::DiskA, true).find("CAT"));
  EXPECT_NE(std::string::npos,
            media_next_step(MediaKind::Tape, true).find("|TAPE"));
  EXPECT_EQ(std::string::npos,
            media_next_step(MediaKind::Tape, false).find("|TAPE"));
  EXPECT_EQ("", media_next_step(MediaKind::Snapshot, true));
  EXPECT_EQ("", media_next_step(MediaKind::Cartridge, true));
}

// ── The F1 hub's save states ────────────────────────────────────────────────

TEST_F(UiShell, SavingOverAStateAsksFirst) {
  HeadlessImGui gui;
  auto draw = [] { imgui_render_menu(); };
  ASSERT_NO_FATAL_FAILURE(ask_to_overwrite_slot_1(gui, draw));
  expect_states_untouched();
}

// The slot files are looked up when the menu opens, not in every frame: with
// a slow snapshot folder the menu would stutter.
TEST_F(UiShell, TheMenuReadsTheStateSlotsWhenItOpens) {
  HeadlessImGui gui;
  auto draw = [] { imgui_render_menu(); };
  imgui_state.show_menu = true;
  imgui_state.menu_just_opened = true;
  int const empty = gui.settled_frames(draw);
  for (int i = 1; i <= 8; ++i) {
    std::ofstream(state_file(i)) << "mine";
  }
  EXPECT_EQ(empty, gui.settled_frames(draw)) << "looked at the disk again";
  imgui_state.menu_just_opened = true;
  EXPECT_LT(empty, gui.settled_frames(draw)) << "missed the new states";
}

TEST_F(UiShell, EscapeOnTheOverwriteQuestionClosesOnlyTheQuestion) {
  HeadlessImGui gui;
  auto draw = [] { imgui_render_menu(); };
  bool const was_paused = CPC.paused;
  cpc_pause();
  ASSERT_NO_FATAL_FAILURE(ask_to_overwrite_slot_1(gui, draw));
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
  gui.settled_frames(draw, 60);  // held long enough to repeat
  EXPECT_FALSE(ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup));
  EXPECT_TRUE(imgui_state.show_menu);
  EXPECT_TRUE(CPC.paused);
  expect_states_untouched();

  ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
  gui.settled_frames(draw, 2);
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
  gui.settled_frames(draw, 2);
  EXPECT_FALSE(imgui_state.show_menu) << "a second press closes the menu";
  if (was_paused) {
    cpc_pause();
  } else {
    cpc_resume();
  }
}

TEST_F(UiShell, TheMenusKeysWaitBehindTheOverwriteQuestion) {
  HeadlessImGui gui;
  auto draw = [] { imgui_render_menu(); };
  bool const was_paused = CPC.paused;
  cpc_pause();
  ASSERT_NO_FATAL_FAILURE(ask_to_overwrite_slot_1(gui, draw));
  // A reset would release this key.
  keyboard_matrix[0].store(0xfe);
  for (ImGuiKey const key : {ImGuiKey_R, ImGuiKey_F5, ImGuiKey_Q, ImGuiKey_A}) {
    ImGui::GetIO().AddKeyEvent(key, true);
    gui.settled_frames(draw, 2);
    ImGui::GetIO().AddKeyEvent(key, false);
    gui.settled_frames(draw, 2);
    EXPECT_TRUE(ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup));
    EXPECT_TRUE(imgui_state.show_menu) << ImGui::GetKeyName(key);
    EXPECT_TRUE(CPC.paused) << ImGui::GetKeyName(key);
  }
  EXPECT_EQ(0xfe, keyboard_matrix[0].load());
  EXPECT_FALSE(imgui_state.show_quit_confirm);
  EXPECT_FALSE(imgui_state.show_about);
  keyboard_matrix[0].store(0xff);
  if (!was_paused) cpc_resume();
}

TEST_F(UiShell, AStateSlotCanBeReachedFromTheKeyboard) {
  HeadlessImGui gui;
  ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  auto draw = [] { imgui_render_menu(); };
  imgui_state.show_menu = true;
  gui.settled_frames(draw);
  ASSERT_TRUE(hover(gui, draw, "konCePCja", "Save"));
  click(gui, draw);  // empty slots take no focus in Load mode
  ImGui::GetIO().AddMousePosEvent(1.0f, 1.0f);
  ImGuiID const first =
      ImHashStr("##slot1", 0, ImGui::FindWindowByName("konCePCja")->ID);
  bool reached = false;
  for (int i = 0; i < 40 && !reached; ++i) {
    ImGui::GetIO().AddKeyEvent(ImGuiKey_DownArrow, true);
    gui.frame(draw);
    ImGui::GetIO().AddKeyEvent(ImGuiKey_DownArrow, false);
    gui.settled_frames(draw, 2);
    reached = ImGui::GetCurrentContext()->NavId == first;
  }
  EXPECT_TRUE(reached);
}

// ── The Layout menu ─────────────────────────────────────────────────────────

TEST_F(UiShell, TheLayoutMenuStaysOpenForAClickInItsSubmenu) {
  HeadlessImGui gui;
  auto draw = [] { imgui_render_layout_dropdown(); };
  imgui_state.show_layout_dropdown = true;
  gui.settled_frames(draw);
  ASSERT_TRUE(hover(gui, draw, "##LayoutDropdown", "Load Layout"));
  gui.settled_frames(draw, 60);
  ASSERT_TRUE(ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup));
  ImGuiWindow const* sub = nullptr;
  for (ImGuiWindow const* w : ImGui::GetCurrentContext()->Windows) {
    if (w->Active && (w->Flags & ImGuiWindowFlags_ChildMenu) != 0) sub = w;
  }
  ASSERT_NE(nullptr, sub);
  ImGui::GetIO().AddMousePosEvent(sub->Pos.x + (sub->Size.x * 0.5f),
                                  sub->Pos.y + (sub->Size.y * 0.5f));
  gui.settled_frames(draw, 2);
  ImGui::GetIO().AddMouseButtonEvent(0, true);
  gui.frame(draw);
  EXPECT_TRUE(imgui_state.show_layout_dropdown)
      << "closed before the button was let go: the item never ran";
  ImGui::GetIO().AddMouseButtonEvent(0, false);
  gui.settled_frames(draw, 2);

  ImGui::ClosePopupsOverWindow(nullptr, false);
  ImGui::GetIO().AddMousePosEvent(1500.0f, 900.0f);
  gui.settled_frames(draw, 4);
  click(gui, draw);
  if (imgui_state.show_layout_dropdown) click(gui, draw);
  EXPECT_FALSE(imgui_state.show_layout_dropdown) << "a click outside closes it";
}

// ── The virtual keyboard ────────────────────────────────────────────────────

TEST(VKeyboardTap, HoldsWhatIsOnAroundAnyKey) {
  EXPECT_EQ("a", vkeyboard_tap("a", {}));
  EXPECT_EQ("~+SHIFT~a~-SHIFT~", vkeyboard_tap("a", {true, false, false}));
  EXPECT_EQ("~+CTRL~~KP_ENTER~~-CTRL~",
            vkeyboard_tap("~KP_ENTER~", {false, true, false}));
  EXPECT_EQ("~+CTRL~~+SHIFT~~ESC~~-SHIFT~~-CTRL~",
            vkeyboard_tap("~ESC~", {true, true, false}));
  // CAPS LOCK is not SHIFT: it leaves everything but letters alone.
  EXPECT_EQ("~+SHIFT~a~-SHIFT~", vkeyboard_tap("a", {false, false, true}));
  EXPECT_EQ("2", vkeyboard_tap("2", {false, false, true}));
}

TEST(VKeyboardTap, EveryNamedKeyItUsesExists) {
  for (const char* key :
       {"~ESC~", "~CLR~", "~DEL~", "~TAB~", "~COPY~", "~UP~", "~DOWN~",
        "~LEFT~", "~RIGHT~", "~KP_ENTER~", "~KP_DOT~", "~F0~", "~F9~"}) {
    AutoTypeQueue queue;
    EXPECT_EQ("", queue.enqueue(vkeyboard_tap(key, {true, true, false})))
        << key;
    EXPECT_EQ(5u, queue.actions().size()) << key;
  }
  EXPECT_EQ(CPC_ENTER, cpc_key_names().at("KP_ENTER"));
}

TEST(HeldModifiers, StayDownUntilTheyAreLetGo) {
  CPCScancode const ctrl = 0x27;
  CPCScancode const shift = 0x25;
  CPCScancode const esc = 0x82;
  CPCScancode held = autotype_held_modifiers(0, ctrl, true);
  held = autotype_held_modifiers(held, shift, true);
  held = autotype_held_modifiers(held, esc, true);
  held = autotype_held_modifiers(held, esc, false);
  EXPECT_EQ(MOD_CPC_CTRL | MOD_CPC_SHIFT, held);
  held = autotype_held_modifiers(held, shift, false);
  EXPECT_EQ(MOD_CPC_CTRL, held);
}

// The drives come first: the hint at the right edge gives way in a narrow
// window.
TEST_F(UiShell, TheLoadHintDoesNotCoverTheDrives) {
  // The hint is for a machine with nothing in it, whatever ran before.
  dsk_eject(&driveA);
  dsk_eject(&driveB);
  subcycle_bridge_apply_pending_media();
  tape_eject();
  media_note(MediaSlot::Cartridge, false, "");
  ASSERT_FALSE(drive_medium(0).present);
  ASSERT_FALSE(drive_medium(1).present);
  ASSERT_FALSE(media_state(MediaSlot::Tape).present);
  auto const vertices = [](float width) {
    HeadlessImGui gui;
    ImGui::GetIO().DisplaySize = ImVec2(width, 1000.0f);
    return gui.settled_frames([] { imgui_render_statusbar(); });
  };
  EXPECT_LT(vertices(520.0f) + 100, vertices(1600.0f));
}

TEST_F(UiShell, TheVirtualKeyboardGrowsWithTheDpiScale) {
  auto width = [](float scale) {
    HeadlessImGui gui;
    ImGui::GetStyle().FontScaleDpi = scale;
    gui.settled_frames([] { imgui_render_vkeyboard(); }, 4);
    return ImGui::FindWindowByName("CPC 6128 Keyboard")->ContentSize.x;
  };
  float const at_1 = width(1.0f);
  EXPECT_GT(at_1, 400.0f);
  EXPECT_GT(width(2.0f), at_1 * 1.9f);
}

// ── The serial terminal ─────────────────────────────────────────────────────

TEST(KeepNewest, DropsTheOldestWholeRows) {
  std::vector<std::uint8_t> log;
  for (int i = 0; i < 4097; ++i) log.push_back(static_cast<uint8_t>(i / 16));
  keep_newest(log, 4096);
  EXPECT_EQ(4097u - 16u, log.size());
  EXPECT_EQ(1, log.front());
  EXPECT_EQ(static_cast<uint8_t>(4096 / 16), log.back());
  keep_newest(log, 4096);
  EXPECT_EQ(4097u - 16u, log.size());
}

// ── Tape blocks ─────────────────────────────────────────────────────────────

TEST(TapeBlockCount, FollowsTheScan) {
  extern std::vector<byte> pbTapeImage;
  extern byte* pbTapeImageEnd;
  auto const saved = pbTapeImage;
  pbTapeImage = {0x20, 0x10, 0x00, 0x20, 0x20, 0x00};  // two pauses
  pbTapeImageEnd = pbTapeImage.data() + pbTapeImage.size();
  tape_scan_blocks();
  EXPECT_EQ(2, host_tape_block_count());
  pbTapeImage = saved;
  pbTapeImageEnd =
      saved.empty() ? nullptr : pbTapeImage.data() + pbTapeImage.size();
  tape_scan_blocks();
  EXPECT_EQ(static_cast<int>(g_host_tape.block_offsets.size()),
            host_tape_block_count());
}

// ── The theme ───────────────────────────────────────────────────────────────

TEST_F(UiShell, ControlsStandOutFromWhatIsBehindThem) {
  HeadlessImGui const gui;
  imgui_apply_theme();
  ImGuiStyle const& style = ImGui::GetStyle();
  ImVec4 const& window = style.Colors[ImGuiCol_WindowBg];
  ImVec4 const& frame = style.Colors[ImGuiCol_FrameBg];
  // 3:1 for marks and sliders, 4.5:1 for text (WCAG 2.1 AA).
  EXPECT_GE(contrast(style.Colors[ImGuiCol_CheckMark], frame), 3.0f);
  EXPECT_GE(contrast(style.Colors[ImGuiCol_SliderGrab], frame), 3.0f);
  EXPECT_GE(style.FrameBorderSize, 1.0f);
  // Visible, but softer than the controls: it also draws every window's edge.
  EXPECT_GE(contrast(style.Colors[ImGuiCol_Border], window), 1.75f);
  EXPECT_LE(contrast(style.Colors[ImGuiCol_Border], window), 2.5f);
  EXPECT_GE(contrast(style.Colors[ImGuiCol_TextDisabled], window), 4.5f);
}
