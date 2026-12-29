// Pure logic behind five UI fixes: the debugger step group (beads-4i4), the
// Disc Tools listing key (beads-p5t), toast placement (beads-ar4), the Options
// button row and its Cancel (beads-3v8, beads-ydkw). The render paths that use
// them are covered in test/devtools_render_test.cpp.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <new>
#include <string>
#include <vector>

#include "imgui_ui_testable.h"
#include "koncepcja.h"

TEST(TapeDisplayBlock, CountsFromOneAndStopsAtTheFinalBlock) {
  EXPECT_EQ(0, tape_display_block(0, 0));
  EXPECT_EQ(1, tape_display_block(0, 260));
  EXPECT_EQ(260, tape_display_block(259, 260));
  EXPECT_EQ(260, tape_display_block(260, 260));
}

// ── Debugger step group ─────────────────────────────────────────────────────

TEST(DebugStepControls, StepsOnlyWhilePausedAndNoWalkIsRunning) {
  EXPECT_TRUE(debug_step_controls(true, false, true).step_enabled);
  EXPECT_FALSE(debug_step_controls(false, false, true).step_enabled)
      << "stepping a running CPU makes no sense";
  EXPECT_FALSE(debug_step_controls(true, true, true).step_enabled)
      << "a step issued during a walk races it over the ephemeral breakpoint";
  // The two surfaces must agree: compact only changes the words.
  for (bool paused : {false, true}) {
    for (bool walking : {false, true}) {
      EXPECT_EQ(debug_step_controls(paused, walking, true).step_enabled,
                debug_step_controls(paused, walking, false).step_enabled);
    }
  }
}

TEST(DebugStepControls, RunPauseSaysWhatAClickWillDo) {
  DebugStepControls const paused = debug_step_controls(true, false, true);
  EXPECT_STREQ("Run", paused.run_pause_label);
  DebugStepControls const running = debug_step_controls(false, false, true);
  EXPECT_STREQ("Pause", running.run_pause_label);
  EXPECT_STREQ("Resume",
               debug_step_controls(true, false, false).run_pause_label);
}

TEST(DebugStepControls, AGreyedOutStepSaysToPauseFirst) {
  auto const says_pause = [](const char* tooltip) {
    return std::string(tooltip).find("Pause first (F5)") != std::string::npos;
  };
  DebugStepControls const running = debug_step_controls(false, false, true);
  DebugStepControls const paused = debug_step_controls(true, false, true);
  DebugStepControls const walking = debug_step_controls(false, true, true);
  for (auto const tooltip : {&DebugStepControls::step_in_tooltip,
                             &DebugStepControls::step_over_tooltip,
                             &DebugStepControls::step_out_tooltip}) {
    EXPECT_TRUE(says_pause(running.*tooltip));
    EXPECT_FALSE(says_pause(paused.*tooltip));
    EXPECT_FALSE(says_pause(walking.*tooltip)) << "the walk ends on its own";
  }
}

TEST(DebugStepControls, CompactLabelsForTheDisassemblyMenuBar) {
  DebugStepControls const c = debug_step_controls(true, false, true);
  EXPECT_STREQ("In", c.step_in_label);
  EXPECT_STREQ("Over", c.step_over_label);
  EXPECT_STREQ("Out", c.step_out_label);
  DebugStepControls const full = debug_step_controls(true, false, false);
  EXPECT_STREQ("Step In", full.step_in_label);
  EXPECT_STREQ("Step Over", full.step_over_label);
  EXPECT_STREQ("Step Out", full.step_out_label);
  EXPECT_STREQ("Stepping out...",
               debug_step_controls(true, true, false).step_out_label);
}

TEST(DebugStepControls, BothSurfacesGetTheSameTooltips) {
  // The hover text used to be hand-written at each of the two call sites and
  // had already drifted ("Step In: one instruction..." in the Disassembly menu
  // bar vs "Execute one instruction..." in the DevTools toolbar). It now comes
  // from here, so the compact and full groups describe the action identically.
  for (bool paused : {false, true}) {
    for (bool walking : {false, true}) {
      DebugStepControls const compact =
          debug_step_controls(paused, walking, true);
      DebugStepControls const full =
          debug_step_controls(paused, walking, false);
      ASSERT_NE(nullptr, compact.step_in_tooltip);
      EXPECT_STREQ(compact.step_in_tooltip, full.step_in_tooltip);
      EXPECT_STREQ(compact.step_over_tooltip, full.step_over_tooltip);
      EXPECT_STREQ(compact.step_out_tooltip, full.step_out_tooltip);
      EXPECT_STREQ(compact.run_pause_tooltip, full.run_pause_tooltip);
    }
  }
  DebugStepControls const c = debug_step_controls(true, false, true);
  // Each tooltip names its own key, so a copy-paste slip is caught here.
  EXPECT_NE(std::string::npos, std::string(c.step_in_tooltip).find("(F7)"));
  EXPECT_NE(std::string::npos,
            std::string(c.step_over_tooltip).find("(Shift+F7)"));
  EXPECT_NE(std::string::npos,
            std::string(c.step_out_tooltip).find("(Shift+F11)"));
  EXPECT_NE(std::string::npos, std::string(c.run_pause_tooltip).find("(F5)"));
}

// ── Disc Tools listing key ──────────────────────────────────────────────────

TEST(DiscToolsListing, StaleWhenTheDriveOrItsMediumChanges) {
  DiscToolsMediaKey const listed{0, 7};
  EXPECT_FALSE(disc_tools_listing_stale(listed, {0, 7}));
  EXPECT_TRUE(disc_tools_listing_stale(listed, {0, 8})) << "disk swapped";
  EXPECT_TRUE(disc_tools_listing_stale(listed, {1, 7})) << "other drive";
}

TEST(DiscToolsListing, NeverListedIsAlwaysStale) {
  // The member starts at drive -1 so the first frame lists, whatever the
  // generation happens to be.
  DiscToolsMediaKey const never{-1, 0};
  EXPECT_TRUE(disc_tools_listing_stale(never, {0, 0}));
  EXPECT_TRUE(disc_tools_listing_stale(never, {1, 0}));
}

// ── ASIC sprites ─────────────────────────────────────────────────────────────

TEST(AsicSprites, AreDrawnWhenTheyHaveASizeBothWays) {
  EXPECT_FALSE(asic_sprite_drawn(0, 0));
  EXPECT_FALSE(asic_sprite_drawn(1, 0));
  EXPECT_FALSE(asic_sprite_drawn(0, 4));
  EXPECT_TRUE(asic_sprite_drawn(1, 1));
  EXPECT_TRUE(asic_sprite_drawn(4, 2));
}

// ── Toast placement ─────────────────────────────────────────────────────────

TEST(ToastPos, AnchorsBottomRightOfTheWorkRect) {
  // A 1000x800 viewport at (2000, 100), e.g. a DevTools window on the second
  // monitor. 16px right margin, 40px from the bottom.
  ToastPos const r = toast_pos(2000, 100, 1000, 800, 200, 30, 40, 16);
  EXPECT_FLOAT_EQ(2000 + 1000 - 200 - 16, r.x);
  EXPECT_FLOAT_EQ(100 + 800 - 40 - 30, r.y);
}

TEST(ToastPos, StacksUpwardWithTheOffset) {
  ToastPos const first = toast_pos(0, 0, 800, 600, 200, 30, 40, 16);
  ToastPos const second = toast_pos(0, 0, 800, 600, 200, 30, 40 + 34, 16);
  EXPECT_FLOAT_EQ(first.y - 34, second.y);
  EXPECT_FLOAT_EQ(first.x, second.x);
}

TEST(ToastPos, ClampsIntoASmallViewport) {
  // A narrow floating window: the toast is wider than it. Keep the left edge
  // (the start of the message) inside rather than hanging off to the left.
  ToastPos const wide = toast_pos(500, 300, 150, 400, 300, 30, 40, 16);
  EXPECT_FLOAT_EQ(500, wide.x);
  // A short window with many toasts stacked: the top ones pin to the top.
  ToastPos const tall = toast_pos(500, 300, 400, 100, 200, 30, 90, 16);
  EXPECT_FLOAT_EQ(300, tall.y);
}

TEST(ToastViewport, FocusedViewportElseMain) {
  auto pick = [](std::vector<bool> focused) {
    return toast_viewport_index(static_cast<int>(focused.size()),
                                [&focused](int i) { return focused[i]; });
  };
  EXPECT_EQ(0, pick({}));
  EXPECT_EQ(0, pick({false, false, false}));
  EXPECT_EQ(2, pick({false, false, true}));
  EXPECT_EQ(0, pick({true, false, true}));
}

// ── Options dialog ──────────────────────────────────────────────────────────

TEST(OptionsButtonRow, MacOrderCancelApplySaveWithSaveDefault) {
  const std::vector<OptionsButtonSpec>& row = options_button_row();
  ASSERT_EQ(3u, row.size());
  EXPECT_EQ(OptionsButton::Cancel, row[0].id);
  EXPECT_EQ(OptionsButton::Apply, row[1].id);
  EXPECT_EQ(OptionsButton::Save, row[2].id);
  EXPECT_STREQ("Cancel", row[0].label);
  EXPECT_STREQ("Apply", row[1].label);
  EXPECT_STREQ("Save", row[2].label);
  int defaults = 0;
  for (const OptionsButtonSpec& b : row) defaults += b.is_default ? 1 : 0;
  EXPECT_EQ(1, defaults);
  EXPECT_TRUE(row.back().is_default) << "the default commit sits on the right";
}

TEST(OptionsButtonRow, TooltipsSaySaveWritesTheFileAndApplyDoesNot) {
  const std::vector<OptionsButtonSpec>& row = options_button_row();
  ASSERT_NE(nullptr, row[1].tooltip);
  ASSERT_NE(nullptr, row[2].tooltip);
  std::string const apply = row[1].tooltip;
  std::string const save = row[2].tooltip;
  EXPECT_NE(std::string::npos, apply.find("without saving"));
  EXPECT_NE(std::string::npos, save.find("config file"));
}

TEST(TextSize, APercentageBetweenTwoSizesShowsTheNearest) {
  EXPECT_EQ("100%", text_size_label(text_size_index(100)));
  EXPECT_EQ("125%", text_size_label(text_size_index(130)));
  EXPECT_EQ("200%", text_size_label(text_size_index(200)));
}

TEST(DevToolsConfinedHint, OnlyWaylandKeepsTheWindowsInside) {
  EXPECT_NE(nullptr, devtools_confined_hint("wayland"));
  EXPECT_EQ(nullptr, devtools_confined_hint("x11"));
  EXPECT_EQ(nullptr, devtools_confined_hint("cocoa"));
  EXPECT_EQ(nullptr, devtools_confined_hint(nullptr));
}

TEST(OptionsRevertPlan, CancelResizesTheWindowBackWhenScaleWasPreviewed) {
  OptionsRevertPlan const plan =
      options_revert_plan(3, 1, 1, 1, "keymap_us.map", "keymap_us.map");
  EXPECT_TRUE(plan.rescale_window);
  EXPECT_FALSE(plan.restore_window_size);
  EXPECT_FALSE(plan.reinit_video);
  EXPECT_FALSE(plan.reload_host_keymap);
}

TEST(OptionsRevertPlan, CancelBackToFitRestoresTheSavedWindowSize) {
  // Fit (0) has no derived size: apply_scr_scale(0) resizes nothing, so
  // rescaling "back to Fit" left the window at the previewed 3x size.
  OptionsRevertPlan const plan =
      options_revert_plan(4, 0, 1, 1, "keymap_us.map", "keymap_us.map");
  EXPECT_FALSE(plan.rescale_window);
  EXPECT_TRUE(plan.restore_window_size);
}

TEST(OptionsRevertPlan, NothingToUndoWhenNothingWasPreviewed) {
  OptionsRevertPlan const plan =
      options_revert_plan(2, 2, 4, 4, "keymap_uk.map", "keymap_uk.map");
  EXPECT_FALSE(plan.rescale_window);
  EXPECT_FALSE(plan.restore_window_size);
  EXPECT_FALSE(plan.reinit_video);
  EXPECT_FALSE(plan.reload_host_keymap);
}

TEST(OptionsRevertPlan, StyleAndKeymapPreviewsAreUndoneToo) {
  OptionsRevertPlan const plan =
      options_revert_plan(1, 1, 5, 1, "keymap_fr.map", "keymap_us.map");
  EXPECT_FALSE(plan.rescale_window);
  EXPECT_TRUE(plan.reinit_video);
  EXPECT_TRUE(plan.reload_host_keymap);
}

// Cancel copies the settings back, but not [updates]: the updater writes it
// on the main thread while Settings is open (a check's time, a skip, a
// consent answer), and the snapshot taken when Settings opened is older.
TEST(OptionsRevertSettings, KeepsTheLiveUpdateSettings) {
  // static, so zeroed first, as the program's own settings are.
  static t_CPC live;
  static t_CPC saved;
  saved.model = 2;
  saved.updates = {update::Consent::NotAsked, "", 100, 1};
  live.model = 3;  // an edit Cancel must undo
  live.updates = {update::Consent::Yes, "6.11.0", 200, 2};

  options_revert_settings(live, saved);

  EXPECT_EQ(2u, live.model);
  EXPECT_EQ(update::Consent::Yes, live.updates.check);
  EXPECT_EQ("6.11.0", live.updates.skipped);
  EXPECT_EQ(int64_t{200}, live.updates.last_check);
  EXPECT_EQ(2, live.updates.launches);
}

// Settings copies the whole t_CPC, also one that was never a global: none of
// it may be whatever the memory held.
TEST(OptionsRevertSettings, ANewCpcHoldsNoLeftovers) {
  alignas(t_CPC) unsigned char memory[sizeof(t_CPC)];
  std::fill(std::begin(memory), std::end(memory), std::uint8_t{0xAA});
  t_CPC* const cpc = new (memory) t_CPC;
  EXPECT_EQ(0u, cpc->model);
  EXPECT_FALSE(cpc->phazer_pressed);
  EXPECT_FALSE(cpc->snd_ready);
  EXPECT_EQ(0u, cpc->driveA.zip_index);
  EXPECT_EQ(nullptr, cpc->InputMapper);
  cpc->~t_CPC();
}

// The rest of the program goes on while Settings is open. What it changed is
// not an edit to undo.
TEST(OptionsRevertSettings, UndoesEditsAndLeavesTheRestOfTheMachineAlone) {
  t_CPC saved;
  saved.model = 2;
  saved.scr_tube = 0;
  saved.crtc_type = -1;
  saved.joysticks = 1;
  t_CPC live = saved;
  EXPECT_EQ(100u, live.snd_stereo_width) << "a machine with no config";
  live.snd_stereo_width = 0;
  live.snd_channel_b = 50;
  live.model = 3;
  live.scr_tube = 1;
  live.crtc_type = 2;
  live.joysticks = 0;
  live.paused = !saved.paused;
  live.driveB.file = "new.dsk";
  live.rom_file[5] = "new.rom";
  live.mru_snaps = {"new.sna"};

  options_revert_settings(live, saved);

  EXPECT_EQ(2u, live.model);
  EXPECT_EQ(0u, live.scr_tube);
  EXPECT_EQ(-1, live.crtc_type);
  EXPECT_EQ(1, live.joysticks);
  EXPECT_EQ(100u, live.snd_stereo_width);
  EXPECT_EQ(100u, live.snd_channel_b);
  EXPECT_NE(saved.paused, live.paused);
  EXPECT_EQ("new.dsk", live.driveB.file);
  EXPECT_EQ("new.rom", live.rom_file[5]) << "the window restores slots itself";
  EXPECT_EQ(std::vector<std::string>{"new.sna"}, live.mru_snaps);
}
