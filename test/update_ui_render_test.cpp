// The update notice, the consent prompt, the Settings "Updates" group and the
// palette entry (design §5.3, §5.4).
//
// What each shows is decided by pure functions in update_ui.h; the render
// tests draw the real ImGui code headlessly with an injected UpdaterView and
// check vertex counts (see headless_imgui.h), since a widget that
// early-returns draws nothing and would pass any "did not crash" test.

#include <gtest/gtest.h>

#include <algorithm>
#include <functional>
#include <string>
#include <vector>

#include "command_palette.h"
#include "headless_imgui.h"
#include "imgui.h"
#include "imgui_ui.h"
#include "update_ui.h"
#include "updater.h"

namespace {

using koncpc_test::HeadlessImGui;

UpdaterView offer_view() {
  UpdaterView v;
  v.enabled = true;
  v.fetch_available = true;
  v.consent = update::Consent::Yes;
  v.state = UpdateStatus::State::Offer;
  v.offered_version = "6.11.2";
  v.link = "https://github.com/ikari-pl/konCePCja/releases/tag/v6.11.2";
  v.notes_link = "https://koncepcja.link/notes/6.11.2.html";
  v.last_check = 1766500000;
  return v;
}

// Draws `body` inside a plain window as wide as the topbar, so the test sees
// what the topbar row would draw.
int draw_in_row(HeadlessImGui& gui, const std::function<void()>& body) {
  return gui.settled_frames([&] {
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(1600, 40));
    ImGui::Begin("##row", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoDecoration);
    body();
    ImGui::End();
  });
}

}  // namespace

TEST(UpdateUi, NoticeTextMatchesSpec) {
  const std::vector<std::string> want = {"konCePCja 6.11.2 is available",
                                         "What's new", "Download",
                                         "Skip this version", "\xe2\x9c\x95"};
  EXPECT_EQ(want, update_notice_parts(offer_view(), false));

  std::vector<std::string> deb = want;
  deb[2] = "Download the .deb";
  EXPECT_EQ(deb, update_notice_parts(offer_view(), true));
}

TEST(UpdateUi, OnlyTheInstallerBuildOffersInstallation) {
  UpdaterView v = offer_view();
  EXPECT_EQ("Download", update_notice_parts(v, false).at(2));
  v.install_update = [] {};
  EXPECT_EQ("Install update", update_notice_parts(v, false).at(2));
  EXPECT_EQ("Download the .deb", update_notice_parts(v, true).at(2));
}

TEST(UpdateUi, NoticeOmitsWhatsNewWithoutNotesLink) {
  UpdaterView v = offer_view();
  v.notes_link.clear();
  const std::vector<std::string> want = {"konCePCja 6.11.2 is available",
                                         "Download", "Skip this version",
                                         "\xe2\x9c\x95"};
  EXPECT_EQ(want, update_notice_parts(v, false));
}

TEST(UpdateUi, NoNoticeWhenDismissedOrNoOffer) {
  UpdaterView dismissed = offer_view();
  dismissed.dismissed = true;
  EXPECT_TRUE(update_notice_parts(dismissed, false).empty());

  UpdaterView none = offer_view();
  none.offered_version.clear();
  none.link.clear();
  none.notes_link.clear();
  none.state = UpdateStatus::State::UpToDate;
  EXPECT_TRUE(update_notice_parts(none, false).empty());
  EXPECT_TRUE(update_notice_parts(UpdaterView{}, true).empty());
}

TEST(UpdateUi, TopbarDrawsNoticeOnlyWithOffer) {
  HeadlessImGui gui;
  const UpdaterView with = offer_view();
  UpdaterView without = offer_view();
  without.offered_version.clear();
  UpdaterView dismissed = offer_view();
  dismissed.dismissed = true;

  const int base = draw_in_row(gui, [] {});
  const int vtx_with =
      draw_in_row(gui, [&] { imgui_render_update_notice(with); });
  const int vtx_without =
      draw_in_row(gui, [&] { imgui_render_update_notice(without); });
  const int vtx_dismissed =
      draw_in_row(gui, [&] { imgui_render_update_notice(dismissed); });

  // The notice is ~60 characters of text plus the ✕ cross: far more than
  // a hundred vertices.
  EXPECT_GT(vtx_with, base + 100) << "the notice drew almost nothing";
  EXPECT_EQ(base, vtx_without);
  EXPECT_EQ(base, vtx_dismissed);
}

TEST(UpdateUi, NoticeFitsTheRoomItIsGiven) {
  HeadlessImGui gui;
  const UpdaterView v = offer_view();
  float full_w = 0.0f;
  float narrow_w = 0.0f;
  draw_in_row(gui, [&] {
    const float x0 = ImGui::GetCursorPosX();
    imgui_render_update_notice(v);
    ImGui::SameLine(0, 0);
    full_w = ImGui::GetCursorPosX() - x0;
  });
  draw_in_row(gui, [&] {
    const float x0 = ImGui::GetCursorPosX();
    imgui_render_update_notice(v, full_w * 0.6f);
    ImGui::SameLine(0, 0);
    narrow_w = ImGui::GetCursorPosX() - x0;
  });
  EXPECT_GT(full_w, 0.0f);
  // The compact notice (sentence, Download, ✕) still draws, inside the room.
  EXPECT_GT(narrow_w, full_w * 0.3f);
  EXPECT_LE(narrow_w, full_w * 0.6f + 1.0f);

  // No room even for the version, Download and ✕: nothing at all, rather
  // than a notice that pushes the topbar's buttons off the window.
  const int base = draw_in_row(gui, [] {});
  const int vtx_tiny =
      draw_in_row(gui, [&] { imgui_render_update_notice(v, 20.0f); });
  EXPECT_EQ(base, vtx_tiny);
}

TEST(UpdateUi, NoticeNeverMovesTheTopbarButtonsOrCoversPause) {
  HeadlessImGui gui;
  UpdateViewCache cache;
  cache.refresh(1, offer_view, false);
  for (const float width : {260.0f, 420.0f, 660.0f, 1500.0f}) {
    SCOPED_TRACE(width);
    float baseline = 0;
    float end = 0;
    const auto row = [&](const UpdateViewCache* notice) {
      return gui.settled_frames([&] {
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(width, 40));
        ImGui::Begin("##topbar", nullptr, ImGuiWindowFlags_NoDecoration);
        ImGui::Button("Pause");
        const float pause_end = ImGui::GetItemRectMax().x;
        const float y = ImGui::GetItemRectMin().y;
        const float reserved = ImGui::CalcTextSize("PAUSED").x + 16.0f;
        imgui_layout_update_row(reserved, notice);
        const float x = ImGui::GetCursorPosX();
        EXPECT_GE(x, pause_end + ImGui::GetStyle().ItemSpacing.x);
        EXPECT_GE(x, ImGui::GetItemRectMax().x);
        if (notice) {
          EXPECT_FLOAT_EQ(x, baseline);
        } else {
          baseline = x;
        }
        ImGui::Button("Fullscreen");
        ImGui::SameLine();
        ImGui::Button("Screenshot");
        ImGui::SameLine();
        ImGui::Button("Layout");
        EXPECT_FLOAT_EQ(y, ImGui::GetItemRectMin().y);
        end = ImGui::GetItemRectMax().x + reserved;
        ImGui::End();
      });
    };
    const int empty = row(nullptr);
    const int offered = row(&cache);
    if (width >= 420) EXPECT_LE(end, width);
    if (width >= 660) {
      EXPECT_GT(offered, empty);
    } else {
      EXPECT_EQ(offered, empty);
    }
  }
}

TEST(UpdateUi, ConsentPromptDrawsOnlyWhenAsked) {
  HeadlessImGui gui;
  UpdaterView ask;
  ask.enabled = true;
  ask.fetch_available = true;
  ask.ask_consent = true;
  UpdaterView quiet = ask;
  quiet.ask_consent = false;

  const int base = draw_in_row(gui, [] {});
  const int vtx_ask =
      draw_in_row(gui, [&] { imgui_render_update_consent(ask); });
  const int vtx_quiet =
      draw_in_row(gui, [&] { imgui_render_update_consent(quiet); });
  EXPECT_GT(vtx_ask, base + 100) << "the consent prompt drew almost nothing";
  EXPECT_EQ(base, vtx_quiet);
  EXPECT_STREQ("Check for new versions automatically?", kUpdateConsentQuestion);
}

TEST(UpdateUi, ControlsAvailableOnlyWithARunningUpdaterThatCanFetch) {
  UpdaterView v = offer_view();
  EXPECT_TRUE(update_controls_available(v));
  v.fetch_available = false;
  EXPECT_FALSE(update_controls_available(v));
  v = offer_view();
  v.enabled = false;
  EXPECT_FALSE(update_controls_available(v));
}

TEST(UpdateUi, StatusTextNamesCheckStateOfferAndError) {
  UpdaterView v = offer_view();
  EXPECT_EQ("Last checked: Dec 23 14:05 \xc2\xb7 konCePCja 6.11.2 is available",
            update_status_text(v, "Dec 23 14:05"));

  v.state = UpdateStatus::State::UpToDate;
  v.offered_version.clear();
  EXPECT_EQ("Last checked: Dec 23 14:05 \xc2\xb7 Up to date",
            update_status_text(v, "Dec 23 14:05"));

  v.state = UpdateStatus::State::CouldNotCheck;
  v.error = "timeout";
  v.last_check = 0;
  EXPECT_EQ("Last checked: never \xc2\xb7 Could not check: timeout",
            update_status_text(v, ""));

  // An offer survives a failed recheck; the status says both.
  v.offered_version = "6.11.2";
  EXPECT_EQ(
      "Last checked: never \xc2\xb7 Could not check: timeout \xc2\xb7 "
      "konCePCja 6.11.2 is available",
      update_status_text(v, ""));

  v = UpdaterView{};
  v.enabled = true;
  v.state = UpdateStatus::State::Checking;
  EXPECT_EQ("Last checked: never \xc2\xb7 Checking...",
            update_status_text(v, ""));
}

TEST(UpdateUi, OpenTargetKeepsOnlyAllowListedLinks) {
  const std::string good =
      "https://github.com/ikari-pl/konCePCja/releases/tag/v6.11.2";
  EXPECT_EQ(good, update_open_target(good, "6.11.2"));
  const std::string bad = update_open_target("https://evil.example/", "6.11.2");
  EXPECT_NE("https://evil.example/", bad);
  EXPECT_EQ(update::safe_link("https://evil.example/", {6, 11, 2}), bad);
}

TEST(UpdateUi, SettingsGroupDrawsEnabledAndDisabled) {
  HeadlessImGui gui;
  UpdaterView off;  // updater_off: nothing runs
  const int base = draw_in_row(gui, [] {});
  const int vtx_off = gui.settled_frames([&] {
    ImGui::SetNextWindowSize(ImVec2(800, 400));
    ImGui::Begin("##settings");
    imgui_render_update_settings(off);
    ImGui::End();
  });
  const int vtx_on = gui.settled_frames([&] {
    ImGui::SetNextWindowSize(ImVec2(800, 400));
    ImGui::Begin("##settings");
    imgui_render_update_settings(offer_view());
    ImGui::End();
  });
  EXPECT_GT(vtx_off, base + 100) << "the disabled group drew almost nothing";
  EXPECT_GT(vtx_on, base + 100) << "the enabled group drew almost nothing";
  EXPECT_NE(vtx_off, vtx_on);
}

TEST(UpdateUi, PaletteEntryFollowsTheDisabledRule) {
  CommandPalette palette;
  imgui_register_update_command(palette);
  const auto& cmds = palette.commands();
  auto it = std::find_if(cmds.begin(), cmds.end(), [](const CommandEntry& c) {
    return c.name == "Check for updates now";
  });
  ASSERT_NE(cmds.end(), it);
  // The test build links updater_off.cpp: no updater runs.
  EXPECT_EQ(update_controls_available(updater_view()), it->available());
  EXPECT_FALSE(it->available());
  EXPECT_EQ(kUpdateNotAvailable, it->disabled_note);
}

TEST(UpdateUi, ViewCacheRebuildsOnlyWhenTheGenerationMoves) {
  int fetches = 0;
  UpdaterView next = offer_view();
  auto fetch = [&] {
    ++fetches;
    return next;
  };
  UpdateViewCache cache;
  // Nothing cached yet: even generation 0 fetches.
  EXPECT_TRUE(cache.refresh(0, fetch, false));
  EXPECT_EQ(1, fetches);
  EXPECT_EQ(5u, cache.notice_parts().size());

  // Same generation: no fetch, nothing rebuilt.
  next.dismissed = true;
  EXPECT_FALSE(cache.refresh(0, fetch, false));
  EXPECT_EQ(1, fetches);
  EXPECT_FALSE(cache.view().dismissed);
  EXPECT_EQ(5u, cache.notice_parts().size());

  // The generation moved: view and parts follow.
  EXPECT_TRUE(cache.refresh(1, fetch, false));
  EXPECT_EQ(2, fetches);
  EXPECT_TRUE(cache.view().dismissed);
  EXPECT_TRUE(cache.notice_parts().empty());

  // The .deb wording is part of what is cached.
  next.dismissed = false;
  EXPECT_TRUE(cache.refresh(2, fetch, true));
  ASSERT_EQ(5u, cache.notice_parts().size());
  EXPECT_EQ("Download the .deb", cache.notice_parts()[2]);
}

TEST(UpdateUi, OffBackEndGenerationMatchesItsView) {
  // The test build links updater_off.cpp.
  EXPECT_EQ(updater_view().generation, updater_generation());
}
