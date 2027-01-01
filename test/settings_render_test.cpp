// The Settings window, driven headlessly: widgets are activated by ID, as a
// click or the Enter key would, and what Cancel, Apply and Escape leave behind
// is checked. What is saved goes to a config file of the test's own.

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "argparse.h"
#include "configuration.h"
#include "drive_sounds.h"
#include "headless_imgui.h"
#include "hw_views.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_state.h"
#include "imgui_ui.h"
#include "imgui_ui_host.h"
#include "imgui_ui_testable.h"
#include "ipc_mru.h"
#include "keyboard.h"
#include "koncepcja.h"
#include "m4board.h"
#include "menu_bridge.h"
#include "serial_interface.h"
#include "stuck_z80_thread.h"
#include "subcycle_bridge.h"
#include "symbiface.h"
#include "video_plugin.h"

extern t_CPC CPC;
extern t_CRTC CRTC;
extern video_plugin* vid_plugin;
extern byte* memmap_ROM[256];
extern byte* membank_read[4];
extern byte* pbRAM;
extern byte* membank_write[4];
extern bool g_config_loaded;
extern CapriceArgs args;

namespace {

using koncpc_test::HeadlessImGui;

class SettingsRenderTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // As the app runs: Escape closes a list through ImGui's keyboard use.
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    saved_state_ = imgui_state;
    saved_cpc_ = CPC;
    saved_plugin_ = vid_plugin;
    saved_crtc_ = CRTC.crtc_type;
    saved_m4_path_ = g_m4board.sd_root_path;
    saved_m4_slot_ = g_m4board.rom_slot;
    saved_m4_enabled_ = g_m4board.enabled;
    saved_symbiface_ = g_symbiface.enabled;
    saved_build_ = cpc_machine_build();
    stub_.set_palette = [](HostColor*) {};
    vid_plugin = &stub_;
    imgui_state = ImGuiUIState{};
    imgui_state.show_options = true;
    CPC.model = 2;
    CPC.ram_size = 128;
    CPC.speed = DEF_SPEED_SETTING;
    update_cpc_speed();
    CPC.scr_style = 0;
    CPC.snd_enabled = 0;
    CPC.printer = 0;
    CPC.joysticks = 0;
    CPC.crtc_type = -1;
    CPC.joystick_emulation = JoystickEmulation::None;
    CPC.paused = false;
    note_build();
    dir_ = std::filesystem::temp_directory_path() / "koncepcja-settings-test";
    std::filesystem::create_directories(dir_);
    draw(3);
  }
  void TearDown() override {
    // The window keeps what it captured on opening until it closes.
    if (imgui_state.show_options) press("Cancel");
    printer_stop();
    symbiface_cleanup();
    cpc_run();
    imgui_state = saved_state_;
    CPC = saved_cpc_;
    subcycle_bridge_set_speed(DEF_SPEED_SETTING);
    vid_plugin = saved_plugin_;
    CRTC.crtc_type = saved_crtc_;
    g_m4board.sd_root_path = saved_m4_path_;
    g_m4board.rom_slot = saved_m4_slot_;
    g_m4board.enabled = saved_m4_enabled_;
    g_symbiface.enabled = saved_symbiface_;
    cpc_note_machine_build(saved_build_);
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  // The machine was built from the present settings.
  static void note_build() {
    cpc_note_machine_build(
        {CPC.model, CPC.ram_size, CPC.keyboard, g_m4board.enabled});
  }

  void draw(int frames = 1) {
    for (int i = 0; i < frames; ++i) {
      gui_.frame([] {
        if (imgui_state.show_options) imgui_render_options();
      });
    }
  }

  static ImGuiWindow* window() { return ImGui::FindWindowByName("Settings"); }
  // The scrolling part of the tab drawn last.
  static ImGuiWindow* body() {
    for (ImGuiWindow* w : GImGui->Windows) {
      if (w->WasActive && w->ParentWindow == window() &&
          (w->Flags & ImGuiWindowFlags_ChildWindow) != 0) {
        return w;
      }
    }
    return nullptr;
  }

  // Where the tab's widgets live.
  static ImGuiWindow* contents() {
    return body() != nullptr ? body() : window();
  }

  // Activates a widget of the button row or of the open tab.
  void press(const char* label) {
    ImGui::ActivateItemByID(window()->GetID(label));
    draw(2);
  }
  void press_in_tab(const char* label) {
    ImGui::ActivateItemByID(contents()->GetID(label));
    draw(2);
  }
  // 1 General, 2 ROMs, ... as the menus' deep links number them.
  void open_tab(int tab) {
    koncpc_open_settings_tab(tab);
    draw(3);
  }
  void hit_escape() {
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
    draw(2);
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
    draw(2);
  }

  std::string write_file(const char* name, const std::vector<char>& bytes) {
    std::filesystem::path const path = dir_ / name;
    std::ofstream(path, std::ios::binary)
        .write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return path.string();
  }

  HeadlessImGui gui_;
  video_plugin stub_{};
  std::filesystem::path dir_;
  ImGuiUIState saved_state_;
  t_CPC saved_cpc_;
  video_plugin* saved_plugin_ = nullptr;
  unsigned char saved_crtc_ = 0;
  std::string saved_m4_path_;
  int saved_m4_slot_ = 0;
  bool saved_m4_enabled_ = false;
  bool saved_symbiface_ = false;
  MachineBuild saved_build_;
};

TEST_F(SettingsRenderTest, OpensWithTheTabsAndTheButtonsInView) {
  ASSERT_NE(nullptr, window());
  EXPECT_FLOAT_EQ(0.0f, window()->ScrollMax.y)
      << "the tab bar and the buttons must not scroll away";
  EXPECT_FLOAT_EQ(0.0f, window()->Scroll.y);
  ASSERT_NE(nullptr, body());
  EXPECT_FLOAT_EQ(0.0f, body()->ScrollMax.y)
      << "the General tab must fit the default size";
}

TEST_F(SettingsRenderTest, CancelRestoresBothLiveDriveVolumes) {
  const auto before = g_drive_sounds.output;
  open_tab(4);  // Audio
  ASSERT_GT(ImGui::GetDrawData()->TotalVtxCount, 0);
  const auto nudge = [&](const char* label, int volume) {
    press_in_tab(label);
    const auto key = volume == 100 ? ImGuiKey_LeftArrow : ImGuiKey_RightArrow;
    ImGui::GetIO().AddKeyEvent(key, true);
    draw();
    ImGui::GetIO().AddKeyEvent(key, false);
    draw();
  };
  nudge("Disk volume", before.disk_volume);
  EXPECT_NE(before.disk_volume, g_drive_sounds.output.disk_volume);
  EXPECT_EQ(before.tape_volume, g_drive_sounds.output.tape_volume);
  const int disk = g_drive_sounds.output.disk_volume;
  nudge("Tape hiss volume", before.tape_volume);
  EXPECT_NE(before.tape_volume, g_drive_sounds.output.tape_volume);
  EXPECT_EQ(disk, g_drive_sounds.output.disk_volume);
  press("Cancel");
  EXPECT_EQ(before.disk_volume, g_drive_sounds.output.disk_volume);
  EXPECT_EQ(before.tape_volume, g_drive_sounds.output.tape_volume);
}

TEST_F(SettingsRenderTest, LargeTextDoesNotMakeItWiderThanTheMainWindow) {
  press("Cancel");
  ImGui::GetIO().DisplaySize = ImVec2(768.0f, 576.0f);
  ImGui::GetStyle().FontScaleDpi = 2.0f;
  imgui_state.show_options = true;
  draw(3);
  EXPECT_GE(window()->Pos.x, 0.0f);
  EXPECT_LE(window()->Pos.x + window()->Size.x, 768.0f);
}

TEST(SpeedSlider, ShowsThePaceBesideTheSetting) {
  EXPECT_EQ("%d (100%%)", speed_slider_format(4, DEF_SPEED_SETTING));
  EXPECT_EQ("%d (25%%)", speed_slider_format(1, DEF_SPEED_SETTING));
  EXPECT_EQ("%d (800%%)", speed_slider_format(32, DEF_SPEED_SETTING));
}

// beads-kxrj: the slider moved CPC.speed and nothing read it.
TEST_F(SettingsRenderTest, TheSpeedSliderPacesTheMachineAndCancelUndoesIt) {
  ASSERT_EQ(4u, subcycle_bridge_speed());
  press_in_tab("Speed");
  for (bool const down : {true, false}) {
    ImGui::GetIO().AddKeyEvent(ImGuiKey_RightArrow, down);
    draw(2);
  }
  EXPECT_EQ(5u, CPC.speed);
  EXPECT_EQ(CPC.speed, subcycle_bridge_speed());

  press("Cancel");
  EXPECT_EQ(4u, CPC.speed);
  EXPECT_EQ(4u, subcycle_bridge_speed());
}

TEST_F(SettingsRenderTest, CancelLeavesTheMediaAndTheRecentFilesAlone) {
  press_in_tab("Limit Speed");
  unsigned int const edited = CPC.limit_speed;
  // Loaded from the Media menu while Settings is open.
  CPC.driveA.file = "new.dsk";
  CPC.tape.file = "new.cdt";
  CPC.mru_disks = {"new.dsk"};
  CPC.current_dsk_path = "/new";

  press("Cancel");

  EXPECT_FALSE(imgui_state.show_options);
  EXPECT_NE(edited, CPC.limit_speed) << "the edit itself is undone";
  EXPECT_EQ("new.dsk", CPC.driveA.file);
  EXPECT_EQ("new.cdt", CPC.tape.file);
  EXPECT_EQ(std::vector<std::string>{"new.dsk"}, CPC.mru_disks);
  EXPECT_EQ("/new", CPC.current_dsk_path);
}

// A file loaded beside open Settings goes into the config file at Cancel, and
// only then: the edits must not go with it.
TEST_F(SettingsRenderTest, CancelSavesTheRecentFileLoadedMeanwhile) {
  bool const was_loaded = g_config_loaded;
  std::string const cfg = write_file("settings.cfg", {'\n'});
  auto const on_disk = [&cfg](const char* section, const char* key) {
    config::Config c;
    c.parseFile(cfg);
    return c.getStringValue(section, key, "none");
  };
  press("Cancel");
  loadConfiguration(CPC, cfg);
  note_build();  // or what the file reset asks for a rebuild at Apply
  CPC.snd_enabled = 0;
  g_config_loaded = true;
  koncpc_capture_config_intent();

  imgui_state.show_options = true;
  draw(3);
  unsigned int const limit = CPC.limit_speed;
  press_in_tab("Limit Speed");
  ASSERT_NE(limit, CPC.limit_speed);
  koncpc_mru_push(CPC.mru_disks, "/games/one.dsk");
  EXPECT_EQ("none", on_disk("file", "mru_disk_00"));
  press("Cancel");
  EXPECT_EQ("/games/one.dsk", on_disk("file", "mru_disk_00"));
  EXPECT_EQ(std::to_string(limit), on_disk("system", "limit_speed"));

  // After Apply the entry waits for the next save: not for a Cancel later on,
  // which would write what was applied.
  imgui_state.show_options = true;
  draw(3);
  press_in_tab("Limit Speed");
  koncpc_mru_push(CPC.mru_disks, "/games/two.dsk");
  press("Apply");
  imgui_state.show_options = true;
  draw(3);
  press("Cancel");
  EXPECT_EQ("/games/one.dsk", on_disk("file", "mru_disk_00"));
  EXPECT_EQ(std::to_string(limit), on_disk("system", "limit_speed"));

  loadConfiguration(CPC, "");  // the baseline and the file of no session
  g_config_loaded = was_loaded;
}

TEST_F(SettingsRenderTest, ASaveThatCannotWriteTheFileIsSaid) {
  bool const was_loaded = g_config_loaded;
  std::string const file = args.cfgFilePath;
  // A folder of that name: nothing can be written there.
  std::filesystem::path const cfg = dir_ / "folder.cfg";
  std::filesystem::create_directories(cfg);
  args.cfgFilePath = cfg.string();
  g_config_loaded = true;
  unsigned int const limit = CPC.limit_speed;
  press_in_tab("Limit Speed");

  imgui_state.toasts.clear();
  press("Save");
  ASSERT_FALSE(imgui_state.toasts.empty());
  EXPECT_NE(std::string::npos,
            imgui_state.toasts.back().message.find("folder.cfg"));
  EXPECT_NE(limit, CPC.limit_speed) << "in use all the same";

  args.cfgFilePath = file;
  g_config_loaded = was_loaded;
}

// A client's `config set` while Settings is open is not an edit to undo.
TEST_F(SettingsRenderTest, CancelLeavesWhatAClientSetMeanwhile) {
  g_m4board.enabled = false;
  CRTC.crtc_type = 0;
  press("Cancel");
  imgui_state.show_options = true;
  draw(3);
  g_m4board.enabled = true;
  CRTC.crtc_type = 2;
  CPC.ram_size = 256;
  ImGuiUiHost host;
  host.settings_baseline_set(SettingsNumber::M4Enabled, 1);
  host.settings_baseline_set(SettingsNumber::CrtcType, 2);
  host.settings_baseline_set(SettingsNumber::RamSize, 256);
  press("Cancel");
  EXPECT_TRUE(g_m4board.enabled);
  EXPECT_EQ(2, CRTC.crtc_type);
  EXPECT_EQ(256u, CPC.ram_size);
}

// A client's `config set model` and `config apply` while Settings is open.
TEST_F(SettingsRenderTest, CancelKeepsTheCrtcOfAMachineRebuiltMeanwhile) {
  CRTC.crtc_type = 1;
  press("Cancel");
  imgui_state.show_options = true;
  draw(3);
  CPC.model = 3;
  CRTC.crtc_type = 3;
  note_build();
  ImGuiUiHost().settings_machine_rebuilt();
  press("Cancel");
  EXPECT_EQ(3u, CPC.model);
  EXPECT_EQ(3, CRTC.crtc_type);
}

// A client's `config apply` builds the edits not yet applied, too.
TEST_F(SettingsRenderTest, CancelKeepsTheEditsAClientHadBuilt) {
  CPC.model = 1;
  CPC.ram_size = 512;
  CPC.keyboard = CPC.keyboard == 0 ? 1 : 0;
  g_m4board.enabled = !g_m4board.enabled;
  MachineBuild const built{CPC.model, CPC.ram_size, CPC.keyboard,
                           g_m4board.enabled};
  note_build();
  ImGuiUiHost().settings_machine_rebuilt();
  press("Cancel");
  EXPECT_EQ(built.model, CPC.model);
  EXPECT_EQ(built.ram_size, CPC.ram_size);
  EXPECT_EQ(built.keyboard, CPC.keyboard);
  EXPECT_EQ(built.m4_enabled, g_m4board.enabled);
}

// ... and a `config set` with no `config apply`: Apply has to do the rebuild.
TEST_F(SettingsRenderTest, ApplyRebuildsForWhatAClientStaged) {
  ImGuiUiHost host;
  CPC.ram_size = 256;
  host.settings_baseline_set(SettingsNumber::RamSize, 256);
  {
    // A machine that does not stop refuses the rebuild, which is said.
    koncpc_test::StuckZ80Thread const stuck(30);
    imgui_state.toasts.clear();
    press("Apply");
  }
  EXPECT_FALSE(imgui_state.toasts.empty());
  EXPECT_TRUE(imgui_state.show_options);

  note_build();
  host.settings_machine_rebuilt();
  imgui_state.toasts.clear();
  press("Apply");
  EXPECT_TRUE(imgui_state.toasts.empty()) << "nothing left to rebuild";
  EXPECT_FALSE(imgui_state.show_options);
}

// Staged before Settings opened, it is no less in need of the rebuild.
TEST_F(SettingsRenderTest, ApplyRebuildsForWhatWasStagedBeforeOpening) {
  auto const apply_is_refused = [this] {
    imgui_state.show_options = true;
    draw(3);
    koncpc_test::StuckZ80Thread const stuck(30);
    imgui_state.toasts.clear();
    press("Apply");
    return !imgui_state.toasts.empty();
  };
  press("Cancel");
  CPC.ram_size = 512;
  EXPECT_TRUE(apply_is_refused());
  press("Cancel");
  EXPECT_EQ(512u, CPC.ram_size) << "the client's, not an edit";
  EXPECT_TRUE(apply_is_refused()) << "opened again";
  press("Cancel");

  CPC.ram_size = 128;
  g_m4board.enabled = !g_m4board.enabled;
  EXPECT_TRUE(apply_is_refused()) << "the M4";
}

// A client's `serial config set` and `config set m4_sd_path` while Settings is
// open: no button puts the old values back, and an edit of another field does
// not take them along.
TEST_F(SettingsRenderTest, NoButtonUndoesWhatAClientSetMeanwhile) {
  SerialConfig const saved = g_serial_interface.get_config();
  g_m4board.enabled = false;
  note_build();
  for (char const* const button : {"Cancel", "Apply"}) {
    SCOPED_TRACE(button);
    press("Cancel");
    g_serial_interface.set_config(SerialConfig{});
    g_m4board.sd_root_path = "old";
    g_m4board.rom_slot = 6;
    imgui_state.show_options = true;
    draw(3);

    SerialConfig client;
    client.baud_rate = 19200;
    g_serial_interface.set_config(client);
    g_m4board.sd_root_path = "client";
    draw();
    imgui_state.options_m4_rom_slot = 7;
    imgui_state.toasts.clear();
    press(button);
    EXPECT_TRUE(imgui_state.toasts.empty()) << "nothing to rebuild";
    EXPECT_FALSE(imgui_state.show_options);
    EXPECT_EQ(19200u, g_serial_interface.get_config().baud_rate);
    EXPECT_EQ("client", g_m4board.sd_root_path.get());
    EXPECT_EQ(std::string_view(button) == "Apply" ? 7 : 6, g_m4board.rom_slot);
  }
  g_serial_interface.set_config(saved);
}

// Real rebuilds: one fails for want of a ROM, after the old machine is gone.
class SettingsRebuildTest : public SettingsRenderTest {
 protected:
  void SetUp() override {
    if (!std::filesystem::exists("rom/cpc6128.rom")) {
      GTEST_SKIP() << "run from the source folder";
    }
    std::copy_n(membank_read, 4, banks_read_);
    std::copy_n(membank_write, 4, banks_write_);
    SettingsRenderTest::SetUp();
    press("Cancel");
    for (std::string& rom : CPC.rom_file) rom.clear();
    CPC.mf2 = 0;
    g_m4board.enabled = false;
    CPC.rom_path = "rom";
    CPC.resources_path = "resources";
    CPC.InputMapper = &mapper_;
    ASSERT_EQ(0, emulator_init());
    ASSERT_TRUE(subcycle_bridge_start(pbRAM, cpc_host_ram_bytes()));
    note_build();
    imgui_state.show_options = true;
    draw(3);

    CPC.model = 1;
    CPC.rom_path = dir_.string();  // no cpc664.rom here
    imgui_state.toasts.clear();
    press("Apply");
    ASSERT_FALSE(imgui_state.toasts.empty());
    ASSERT_TRUE(imgui_state.show_options);
    ASSERT_FALSE(subcycle_bridge_active());
    imgui_state.toasts.clear();
  }
  void TearDown() override {
    if (IsSkipped()) return;
    SettingsRenderTest::TearDown();
    subcycle_bridge_stop();
    emulator_shutdown();
    std::copy_n(banks_read_, 4, membank_read);
    std::copy_n(banks_write_, 4, membank_write);
  }

  InputMapper mapper_{&CPC};
  byte* banks_read_[4] = {};
  byte* banks_write_[4] = {};
};

TEST_F(SettingsRebuildTest, ApplyOfTheOldModelBuildsItAgain) {
  CPC.rom_path = "rom";
  CPC.model = 2;
  press("Apply");
  EXPECT_FALSE(imgui_state.show_options);
  EXPECT_TRUE(subcycle_bridge_active());
  EXPECT_FALSE(CPC.paused) << "it ran before the rebuild that failed";
}

TEST_F(SettingsRebuildTest, CancelBuildsTheOldMachineAgain) {
  CPC.rom_path = "rom";
  press("Cancel");
  EXPECT_EQ(2u, CPC.model);
  EXPECT_FALSE(imgui_state.show_options);
  EXPECT_TRUE(subcycle_bridge_active());
  EXPECT_FALSE(CPC.paused);
}

TEST_F(SettingsRebuildTest, CancelSaysThatTheOldMachineCannotBeBuilt) {
  press("Cancel");
  EXPECT_FALSE(imgui_state.toasts.empty());
  EXPECT_FALSE(subcycle_bridge_active());
  EXPECT_TRUE(CPC.paused);
}

TEST_F(SettingsRenderTest, ClosingLeavesABreakpointStopAlone) {
  cpc_pause();
  press("Cancel");
  EXPECT_FALSE(imgui_state.show_options);
  EXPECT_TRUE(CPC.paused) << "Cancel";

  imgui_state.show_options = true;
  draw(3);
  press("Apply");
  EXPECT_FALSE(imgui_state.show_options);
  EXPECT_TRUE(CPC.paused) << "Apply";
}

TEST_F(SettingsRenderTest, ClosingEndsThePauseOfAMenuClosedMeanwhile) {
  imgui_open_menu();
  draw();
  imgui_close_menu();  // leaves the pause to Settings
  ASSERT_TRUE(CPC.paused);
  press("Cancel");
  EXPECT_FALSE(CPC.paused);
}

TEST_F(SettingsRenderTest, AStopAfterTheMenusPauseWasEndedIsLeftAlone) {
  imgui_open_menu();
  draw();
  imgui_close_menu();
  cpc_run();  // the topbar's Resume
  draw();
  cpc_pause();  // a breakpoint
  press("Cancel");
  EXPECT_TRUE(CPC.paused);
}

TEST_F(SettingsRenderTest, EscapeClosesAnOpenListAndNotTheWindow) {
  press_in_tab("CPC Model");
  ASSERT_TRUE(ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup));
  hit_escape();
  EXPECT_FALSE(ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup));
  EXPECT_TRUE(imgui_state.show_options) << "the list took the key";
  hit_escape();
  EXPECT_FALSE(imgui_state.show_options) << "nothing else to close";
}

TEST_F(SettingsRenderTest, TheM4FolderAndSlotWaitForApply) {
  g_m4board.sd_root_path = "old";
  g_m4board.rom_slot = 6;
  press("Cancel");
  imgui_state.show_options = true;
  draw(3);
  EXPECT_EQ("old", imgui_state.options_m4_sd_path);

  imgui_state.options_m4_sd_path = "new";
  imgui_state.options_m4_rom_slot = 7;
  draw();
  EXPECT_EQ("old", g_m4board.sd_root_path.get());
  EXPECT_EQ(6, g_m4board.rom_slot);
  press("Cancel");
  EXPECT_EQ("old", g_m4board.sd_root_path.get());
  EXPECT_EQ(6, g_m4board.rom_slot);

  // With the board off there is nothing to restart.
  g_m4board.enabled = false;
  imgui_state.show_options = true;
  draw(3);
  imgui_state.options_m4_sd_path = "new";
  imgui_state.options_m4_rom_slot = 7;
  press("Apply");
  EXPECT_EQ("new", g_m4board.sd_root_path.get());
  EXPECT_EQ(7, g_m4board.rom_slot);
}

TEST_F(SettingsRenderTest, CancelPutsAnUnloadedRomBack) {
  constexpr int kSlot = 7;
  ASSERT_EQ(nullptr, memmap_ROM[kSlot]);
  std::vector<char> rom(16384, 0x5A);
  rom[0] = 1;
  std::string const path = write_file("slot.rom", rom);
  press("Cancel");
  CPC.rom_file[kSlot] = path;
  ASSERT_EQ(0, load_expansion_rom_slot(kSlot, path));
  imgui_state.show_options = true;
  draw(3);

  open_tab(2);
  // The X of the slot's row: table, then the row's PushID(slot).
  ImGuiID const table = contents()->GetID("rom_slots");
  ImGuiTable* t = ImGui::TableFindByID(table);
  ASSERT_NE(nullptr, t);
  ImGuiID const row =
      ImHashData(&kSlot, sizeof(kSlot), ImGui::TableGetInstanceID(t, 0));
  ImGui::ActivateItemByID(ImHashStr("X", 0, row));
  draw(2);
  ASSERT_EQ(nullptr, memmap_ROM[kSlot]);
  EXPECT_EQ("", CPC.rom_file[kSlot]);

  press("Cancel");
  EXPECT_EQ(path, CPC.rom_file[kSlot]);
  ASSERT_NE(nullptr, memmap_ROM[kSlot]) << "the name is back, the ROM is not";
  EXPECT_EQ(0x5A, memmap_ROM[kSlot][100]);

  cpc_defer_free(memmap_ROM[kSlot]);
  memmap_ROM[kSlot] = nullptr;
}

TEST_F(SettingsRenderTest, PrinterCaptureStartsWithApply) {
  CPC.printer_file = (dir_ / "printer.dat").string();
  press_in_tab("Printer Capture");
  EXPECT_EQ(1u, CPC.printer);
  press("Apply");
  EXPECT_NE(nullptr, pfoPrinter);
  EXPECT_TRUE(std::filesystem::exists(CPC.printer_file));

  imgui_state.show_options = true;
  draw(3);
  press_in_tab("Printer Capture");
  press("Apply");
  EXPECT_EQ(nullptr, pfoPrinter);
}

TEST_F(SettingsRenderTest, APrinterFileThatCannotBeOpenedIsSaidAndUnticked) {
  CPC.printer_file = (dir_ / "no" / "such" / "folder.dat").string();
  press_in_tab("Printer Capture");
  press("Apply");
  EXPECT_EQ(0u, CPC.printer);
  EXPECT_FALSE(imgui_state.toasts.empty());
}

TEST_F(SettingsRenderTest, SwitchingTheSymbifaceOnOpensItsImages) {
  g_symbiface.enabled = false;
  press("Cancel");
  std::string const image = write_file("disc.img", std::vector<char>(1024, 0));
  CPC.devices.ide_master = image;
  CPC.devices.ide_slave.clear();
  imgui_state.show_options = true;
  draw(3);
  press_in_tab("Symbiface II");
  press("Apply");
  EXPECT_TRUE(g_symbiface.ide_master.present);
  EXPECT_EQ(image, g_symbiface.ide_master.image_path);
  EXPECT_EQ(2u, g_symbiface.ide_master.total_sectors);
}

// It opens over the main window and can be dragged out of it.
TEST_F(SettingsRenderTest, CanBeDraggedOutOfTheMainWindow) {
  press("Cancel");
  ASSERT_FALSE(imgui_state.show_options);
  // ImGui wants the last frame's windows done before viewports come on.
  ImGui::UpdatePlatformWindows();
  {
    koncpc_test::DesktopWindow const desktop;
    auto const frames = [&] {
      for (int i = 0; i < 4; ++i) {
        draw();
        ImGui::UpdatePlatformWindows();
      }
    };
    frames();
    imgui_state.show_options = true;
    frames();
    ASSERT_NE(nullptr, window());
    EXPECT_EQ(ImGui::GetMainViewport(), window()->Viewport);
    ImGui::SetWindowPos(window(), ImVec2(20.0f, 20.0f));  // left of it
    frames();
    EXPECT_NE(ImGui::GetMainViewport(), window()->Viewport);
    EXPECT_FLOAT_EQ(20.0f, window()->Pos.x);
    // Closed here: what it captured on opening must not reach another test.
    ImGui::SetWindowFocus("Settings");
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
    frames();
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
    frames();
    EXPECT_FALSE(imgui_state.show_options);
  }
}

}  // namespace
