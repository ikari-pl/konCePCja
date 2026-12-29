/* plotter_view: the plotter's page for the UI and the commands. The Device
 * draws on it while a frame runs, so it is only ever read between two frames
 * (src/plotter_view.h). */

#include "plotter_view.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "headless_imgui.h"
#include "hw/plotter_hp7470a.h"
#include "imgui.h"
#include "imgui_state.h"
#include "imgui_ui.h"
#include "koncepcja.h"
#include "stuck_z80_thread.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"
#include "test_bridge_rom.h"

using koncpc_test::HeadlessImGui;
using koncpc_test::StuckZ80Thread;

namespace {

class PlotterViewTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(rom_.started());
    subcycle_bridge_machine()->set_serial_plotter(true, 9600);
    cpc_pause();
  }
  void TearDown() override {
    if (subcycle::Machine* m = subcycle_bridge_machine())
      m->set_serial_plotter(false, 0);
    cpc_resume();
    plotter_view_service_frame();
  }

  // Sends `hpgl` to a plotter over its serial line.
  static void send(Device plt, const std::string& hpgl) {
    plotter_hp7470a_set_baud_divisor(&plt, 1);
    auto const wire = [&](bool level, int cycles) {
      Bus in = bus_resting();
      in.serial.txd = level;
      for (int i = 0; i < cycles; ++i) {
        Bus out = bus_resting();
        plt.tick(plt.self, &in, &out);
      }
    };
    for (char const c : hpgl) {
      wire(false, 128);
      for (int bit = 0; bit < 8; ++bit) wire(((c >> bit) & 1) != 0, 128);
      wire(true, 128 * 40);
    }
  }

  // Puts a page drawn by `hpgl` into the machine's plotter, as loading a
  // snapshot does.
  static void draw(const std::string& hpgl) {
    std::vector<uint8_t> mem(plotter_hp7470a_state_size());
    Device plt = plotter_hp7470a_init(mem.data());
    plotter_hp7470a_set_plugged(&plt, 1);
    send(plt, hpgl);
    std::vector<uint8_t> blob(plt.state_size(plt.self));
    plt.save(plt.self, blob.data());
    const Device* dev = subcycle_bridge_machine()->plotter();
    dev->load(dev->self, blob.data());
  }

  TestBridgeRom rom_{{0xF3, 0x18, 0xFE}};  // DI : JR $
};

}  // namespace

TEST_F(PlotterViewTest, AStoppedMachineShowsItsPageAtOnce) {
  draw("IN;SP1;PU100,200;PD300,400;LBhi\x03");
  const PlotterPage& page = plotter_view_page();
  ASSERT_EQ(page.segments.size(), 2u);
  EXPECT_EQ(page.segments[0].x2, 300);
  EXPECT_EQ(page.segments[1].text, "hi");
  EXPECT_EQ(page.status.pen, 1);
  EXPECT_TRUE(page.status.pen_down);
  EXPECT_EQ(page.status.segments, 2u);

  // The same number of changes, another page.
  draw("IN;SP2;PU100,200;PD300,500;LBho\x03");
  EXPECT_EQ(plotter_view_page().segments[1].text, "ho");
}

// A window that draws every frame must not reach into a running machine, and
// must not wait for it either: the frame runner brings the copy.
TEST_F(PlotterViewTest, ARunningMachineBringsThePageBetweenFrames) {
  draw("IN;SP1;PU0,0;PD300,400;");
  ASSERT_EQ(plotter_view_page().segments.size(), 1u);
  cpc_resume();
  draw("IN;SP1;PU0,0;PD300,400,500,600;");
  EXPECT_EQ(plotter_view_page().segments.size(), 1u);
  plotter_view_service_frame();
  EXPECT_EQ(plotter_view_page().segments.size(), 2u);
}

TEST_F(PlotterViewTest, CommandsNeverReadBesideARunningFrame) {
  std::string const path =
      (std::filesystem::temp_directory_path() / "koncepcja_plotter_view.svg")
          .string();
  std::filesystem::remove(path);
  draw("IN;SP1;PU0,0;PD300,400;");
  PlotterViewStatus status;
  PlotExportError err;
  cpc_resume();
  {
    StuckZ80Thread const stuck(50);
    EXPECT_FALSE(plotter_view_status(status));
    EXPECT_FALSE(plotter_view_clear());
    EXPECT_FALSE(plotter_view_export_svg(path, err));
    EXPECT_STREQ(err.token(), "machine-busy");
    EXPECT_FALSE(std::filesystem::exists(path));
  }
  cpc_pause();
  ASSERT_TRUE(plotter_view_status(status));
  EXPECT_EQ(status.segments, 1u);
  EXPECT_TRUE(plotter_view_export_svg(path, err)) << err.text();
  EXPECT_TRUE(std::filesystem::exists(path));
  std::filesystem::remove(path);
  EXPECT_TRUE(plotter_view_clear());
  ASSERT_TRUE(plotter_view_status(status));
  EXPECT_EQ(status.segments, 0u);
}

TEST_F(PlotterViewTest, OnlyTheFirstDroppedSegmentMakesThePageIncomplete) {
  // Start one line short of the limit. Extend a real state blob using its
  // documented count field instead of clocking millions of serial bits.
  const Device* dev = subcycle_bridge_machine()->plotter();
  send(*dev, "IN;SP1;PU0,0;");
  std::vector<uint8_t> blob(dev->state_size(dev->self));
  dev->save(dev->self, blob.data());
  constexpr uint32_t count = PLOTTER_HP7470A_MAX_SEGS - 1;
  std::memcpy(blob.data() + 1, &count, sizeof(count));
  blob.resize(blob.size() + count * sizeof(PlotSeg));
  ASSERT_TRUE(plotter_hp7470a_state_fits(blob.data(), blob.size()));
  dev->load(dev->self, blob.data());

  PlotterViewStatus status;
  send(*dev, "PD100,100;");
  ASSERT_TRUE(plotter_view_status(status));
  EXPECT_EQ(status.segments, PLOTTER_HP7470A_MAX_SEGS);
  EXPECT_FALSE(status.page_overflow);
  EXPECT_FALSE(plotter_view_page().status.page_overflow);

  HeadlessImGui gui;
  // A full sheet spans several 16-bit index buffers in the real renderer.
  ImGui::GetIO().BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
  const auto preview = [&] {
    return gui.settled_frames([] {
      ImGui::SetNextWindowSize(ImVec2(900, 700));
      imgui_render_plotter_preview();
    });
  };
  const int full = preview();
  ASSERT_GT(full, 0);

  // The number of stored segments and the revision stay the same here.
  // The preview must still pick up the warning.
  send(*dev, "PD200,200;");
  ASSERT_TRUE(plotter_view_status(status));
  EXPECT_EQ(status.segments, PLOTTER_HP7470A_MAX_SEGS);
  EXPECT_TRUE(status.page_overflow);
  EXPECT_TRUE(plotter_view_page().status.page_overflow);
  EXPECT_GT(preview(), full) << "the warning must also be drawn";

  ASSERT_TRUE(plotter_view_clear());
  ASSERT_TRUE(plotter_view_status(status));
  EXPECT_FALSE(status.page_overflow);
  EXPECT_EQ(status.segments, 0u);
  EXPECT_FALSE(plotter_view_page().status.page_overflow);
}

TEST_F(PlotterViewTest, WithoutAPlotterThePageIsEmpty) {
  draw("IN;SP1;PU0,0;PD300,400;");
  subcycle_bridge_machine()->set_serial_plotter(false, 0);
  EXPECT_TRUE(plotter_view_page().segments.empty());
  PlotterViewStatus status;
  ASSERT_TRUE(plotter_view_status(status));
  EXPECT_EQ(status.segments, 0u);
  EXPECT_EQ(status.pen, 0);
}

TEST_F(PlotterViewTest, ThePreviewDrawsLineTypes) {
  HeadlessImGui gui;
  auto const vertices = [&](const char* hpgl) {
    draw(hpgl);
    int n = 0;
    for (int i = 0; i < 3; ++i)
      n = gui.frame([] {
        ImGui::SetNextWindowSize(ImVec2(900, 700));
        imgui_render_plotter_preview();
      });
    return n;
  };
  int const solid = vertices("IN;SP1;PU0,3000;PD10000,3000;");
  int const dashed = vertices("IN;SP1;LT2;PU0,3000;PD10000,3000;");
  EXPECT_GT(solid, 0);
  // 20 dashes, of four vertices at least.
  EXPECT_GE(dashed, solid + (19 * 4));
}

// The page of the live plotter, which no snapshot has cut to range.
TEST_F(PlotterViewTest, ThePreviewDrawsAnArcOfManyTurnsAsOneCircle) {
  HeadlessImGui gui;
  auto const vertices = [&](const std::string& arc) {
    EXPECT_TRUE(plotter_view_clear());
    send(*subcycle_bridge_machine()->plotter(),
         "IN;SP1;LT2;PU5000,3000;AA5000,4000," + arc + ";");
    auto const& segments = plotter_view_page().segments;
    // Checked before it is drawn: a longer arc could take forever.
    if (segments.size() != 1 || std::abs(segments[0].sweep_angle) > 360) {
      ADD_FAILURE() << "not one turn: " << arc;
      return 0;
    }
    int n = 0;
    for (int i = 0; i < 3; ++i)
      n = gui.frame([] {
        ImGui::SetNextWindowSize(ImVec2(900, 700));
        imgui_render_plotter_preview();
      });
    return n;
  };
  int const circle = vertices("360");
  EXPECT_GT(circle, 0);
  EXPECT_EQ(vertices("99999999999"), circle);
}
