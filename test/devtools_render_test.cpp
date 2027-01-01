// konCePCja — headless render tests for the DevTools windows.
//
// WHY THIS FILE EXISTS
//
// test/devtools_ui.cpp covers DevToolsUI's *bookkeeping* only — which show_*
// flag a name maps to, what toggle_window() does. It never renders a frame, so
// every render_*() function had zero coverage.
//
// That gap hid a guaranteed segfault: render_symbols() passed a literal
// nullptr as the ImGui::Selectable label. ImGui hashes and measures the label
// before drawing anything (vendor/imgui/imgui_widgets.cpp:7315-7316), so the
// first symbol row dereferenced NULL — EXC_BAD_ACCESS at 0x0 on the main
// thread. It stayed invisible because the row loop does not execute until a
// symbol exists, so the emulator looked healthy until a user added one.
//
// The lesson generalises: UI defects live in the *populated* render path. A
// window rendered with an empty collection exercises almost none of its code.
// So these tests install real RAM, populate the debugger's tables, and only
// then render.

#include <SDL3/SDL_events.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "asic_debug.h"
#include "asm_source.h"
#include "chip_view.h"
#include "data_areas.h"
#include "debug_target.h"
#include "devtools_ui.h"
#include "disk_file_editor.h"
#include "disk_format.h"
#include "drive_sounds.h"
#include "gfx_finder.h"
#include "headless_imgui.h"
#include "hw/asic.h"
#include "hw/flux_synth.h"
#include "hw/probe.h"
#include "hw_views.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_state.h"
#include "imgui_ui.h"
#include "imgui_ui_host.h"
#include "koncepcja.h"
#include "session_recording.h"
#include "slotshandler.h"
#include "startup_manifest.h"
#include "stuck_z80_thread.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"
#include "symfile.h"
#include "test_bridge_rom.h"
#include "workspace_layout.h"
#include "z80_view.h"

extern t_z80regs z80;

extern byte *membank_read[4], *membank_write[4];
extern t_CPC CPC;
extern t_drive driveA;
extern t_CRTC CRTC;
extern t_GateArray GateArray;

namespace {

// Installs 64KB of real RAM behind the four 16KB bank pointers.
//
// Memory reads go through the membank_read/membank_write arrays, but in a test
// binary the individual bank pointers are null, so any window that reads
// emulator memory — disassembly, memory hex, stack, GFX finder — dereferences
// null. That is a harness gap, not an emulator bug: the real app always banks
// memory in before a frame can be drawn.
//
// Saves and restores the previous pointers, because other suites
// (test/z80_disassembly.cpp) install their own small buffers and the runner is
// invoked with --gtest_shuffle.
class TestRam {
 public:
  TestRam() : ram_(0x10000, 0) {
    // Some real Z80 so the disassembler decodes instructions rather than a
    // uniform field of nops: ld a,$10 / dec a / jp nz,$0005 / ret.
    const byte prog[] = {0x3E, 0x10, 0x3D, 0xC2, 0x05, 0x00, 0xC9};
    std::copy(std::begin(prog), std::end(prog), ram_.begin());

    // Bank 0's READ pointer aims at a separate buffer standing in for the lower
    // ROM overlay, while its WRITE pointer stays on RAM. That asymmetry is the
    // whole point: with both pointing at one buffer (as they first did here)
    // the CPU view and the RAM view are byte-identical, so a memory view that
    // read through the ROM overlay -- the bug this suite exists to cover --
    // would pass every assertion. kRomShadowAddr/kRomByte/kRamByte below give
    // the tests a concrete divergence to assert on.
    rom_.assign(0x4000, 0);
    rom_[kRomShadowAddr] = kRomByte;
    ram_[kRomShadowAddr] = kRamByte;

    for (int i = 0; i < 4; i++) {
      saved_read_[i] = membank_read[i];
      saved_write_[i] = membank_write[i];
      membank_read[i] = ram_.data() + (i * 0x4000);
      membank_write[i] = ram_.data() + (i * 0x4000);
    }
    membank_read[0] = rom_.data();  // lower-ROM overlay over bank 0
    saved_resources_ = CPC.resources_path;
    CPC.resources_path = "resources";
  }

  TestRam(const TestRam&) = delete;
  TestRam& operator=(const TestRam&) = delete;
  TestRam(TestRam&&) = delete;
  TestRam& operator=(TestRam&&) = delete;

  ~TestRam() {
    for (int i = 0; i < 4; i++) {
      membank_read[i] = saved_read_[i];
      membank_write[i] = saved_write_[i];
    }
    CPC.resources_path = saved_resources_;
  }

 public:
  // The address the ROM overlay and RAM disagree on, and the two bytes there.
  // Mirrors the reported case: &1AF1 holds &3E in the 6128 OS ROM while the
  // game stores its lives counter underneath.
  static constexpr word kRomShadowAddr = 0x1AF1;
  static constexpr byte kRomByte = 0x3E;
  static constexpr byte kRamByte = 0x03;

 private:
  std::vector<byte> ram_;
  std::vector<byte> rom_;
  byte* saved_read_[4] = {};
  byte* saved_write_[4] = {};
  std::string saved_resources_;
};

using koncpc_test::HeadlessImGui;

// Every window name accepted by DevToolsUI::window_ptr().
const std::vector<std::string>& all_window_names() {
  static const std::vector<std::string> names = {
      "registers",         "disassembly",
      "memory_hex",        "stack",
      "breakpoints",       "symbols",
      "session_recording", "gfx_finder",
      "silicon_disc",      "asic",
      "disc_tools",        "data_areas",
      "disasm_export",     "video_state",
      "audio_state",       "recording_controls",
      "assembler",         "drive_sound_lab"};
  return names;
}

// Base fixture: real RAM, a headless ImGui context, and a private DevToolsUI.
//
// Every render test gets all three, so no test can accidentally render against
// null memory or leak window state into its neighbours.
class DevToolsRenderTest : public ::testing::Test {
 protected:
  void TearDown() override { clear_debug_state(); }

  // Give the debugger windows something to draw. Rendering an empty list
  // exercises almost nothing, which is exactly how the Selectable bug survived.
  static void populate_debug_state() {
    g_symfile.clear();
    g_symfile.addSymbol(0x1AF1, "life");  // François' Fruity Frank symbol
    g_symfile.addSymbol(0x4000, "screen_base");
    g_symfile.addSymbol(0xBB5A, "txt_output");

    z80_clear_breakpoints();
    z80_add_breakpoint(0x0038);
    z80_add_breakpoint(0x4000);

    z80_clear_watchpoints();
    z80_add_watchpoint(0x1AF1, 1, READ);
    z80_add_watchpoint(0xBE80, 2, WRITE);

    g_data_areas.clear_all();
    g_data_areas.mark(0x4000, 0x40FF, DataType::BYTES, "sprite_table");
    g_data_areas.mark(0x5000, 0x50FF, DataType::WORDS, "jump_table");
    g_data_areas.mark(0x6000, 0x603F, DataType::TEXT, "messages");
  }

  static void clear_debug_state() {
    g_symfile.clear();
    z80_clear_breakpoints();
    z80_clear_watchpoints();
    g_data_areas.clear_all();
  }

  TestRam ram_;
  HeadlessImGui gui_;
  DevToolsUI dt_;
};

}  // namespace

// -----------------------------------------------
// Regression test for the crash François reported
// -----------------------------------------------

// A symbol table containing rows must render. Before the fix this segfaulted on
// the first row, every time, on every platform.
TEST_F(DevToolsRenderTest, SymbolsWindowRendersRowsWithoutCrashing) {
  g_symfile.addSymbol(0x1AF1, "life");
  dt_.symtable_mark_dirty();
  dt_.toggle_window("symbols");

  int const vtx = gui_.settled_frames([this] { dt_.render(); });

  EXPECT_GT(vtx, 0)
      << "Symbols window emitted no geometry — the row loop never "
         "ran, so this test would pass even with broken "
         "rendering code.";
}

// Proves the symbol *rows* are what render, not just the window chrome. This is
// the assertion that makes the test above meaningful: if rows were skipped, the
// vertex count would not grow with the number of symbols.
TEST_F(DevToolsRenderTest, SymbolRowsContributeGeometry) {
  dt_.toggle_window("symbols");

  g_symfile.clear();
  dt_.symtable_mark_dirty();
  int const vtx_empty = gui_.settled_frames([this] { dt_.render(); });

  for (int i = 0; i < 16; i++)
    g_symfile.addSymbol(static_cast<word>(0x1000 + (i * 0x10)),
                        "sym_" + std::to_string(i));
  dt_.symtable_mark_dirty();
  int const vtx_rows = gui_.settled_frames([this] { dt_.render(); });

  EXPECT_GT(vtx_rows, vtx_empty)
      << "Adding 16 symbols did not increase emitted geometry (" << vtx_empty
      << " -> " << vtx_rows << "), so the table body is not being drawn and "
      << "this suite is not covering the row path at all.";
}

// Mutating the table between frames is what the row's X button does.
TEST_F(DevToolsRenderTest, SymbolsWindowSurvivesMutationBetweenFrames) {
  dt_.toggle_window("symbols");

  for (int i = 0; i < 8; i++)
    g_symfile.addSymbol(static_cast<word>(0x2000 + (i * 0x10)),
                        "s" + std::to_string(i));
  dt_.symtable_mark_dirty();
  EXPECT_GT(gui_.settled_frames([this] { dt_.render(); }), 0);

  g_symfile.delSymbol("s3");
  dt_.symtable_mark_dirty();
  EXPECT_GT(gui_.settled_frames([this] { dt_.render(); }), 0);

  g_symfile.clear();
  dt_.symtable_mark_dirty();
  gui_.settled_frames([this] { dt_.render(); });
}

// Symbols appear in the breakpoint list too (render_breakpoints looks each
// address up), so a symbol whose name is long or empty must not upset it.
TEST_F(DevToolsRenderTest, BreakpointRowsWithAndWithoutSymbols) {
  z80_clear_breakpoints();
  z80_add_breakpoint(0x0038);  // will have a symbol
  z80_add_breakpoint(0x7FFF);  // will not
  g_symfile.clear();
  g_symfile.addSymbol(0x0038, std::string(120, 'x'));  // overlong label
  dt_.symtable_mark_dirty();

  dt_.toggle_window("breakpoints");
  EXPECT_GT(gui_.settled_frames([this] { dt_.render(); }), 0);
}

// -----------------------------------------------
// Every window, rendered with populated state
// -----------------------------------------------

class DevToolsWindowRender : public DevToolsRenderTest,
                             public ::testing::WithParamInterface<std::string> {
};

// One window per test case, so a crash names the window that caused it instead
// of taking the whole suite down anonymously.
TEST_P(DevToolsWindowRender, RendersWithPopulatedStateWithoutCrashing) {
  populate_debug_state();
  dt_.symtable_mark_dirty();

  dt_.toggle_window(GetParam());
  ASSERT_TRUE(dt_.is_window_open(GetParam()));

  int const vtx = gui_.settled_frames([this] { dt_.render(); });
  EXPECT_GT(vtx, 0) << GetParam() << " emitted no geometry — it is open but "
                    << "drawing nothing, so this case covers nothing.";
}

INSTANTIATE_TEST_SUITE_P(AllWindows, DevToolsWindowRender,
                         ::testing::ValuesIn(all_window_names()),
                         [](const ::testing::TestParamInfo<std::string>& info) {
                           return info.param;
                         });

// All windows at once — catches ID collisions and cross-window state clashes
// that per-window tests cannot see.
TEST_F(DevToolsRenderTest, AllWindowsOpenSimultaneously) {
  populate_debug_state();
  dt_.symtable_mark_dirty();
  for (const auto& name : all_window_names()) dt_.toggle_window(name);

  EXPECT_GT(gui_.settled_frames([this] { dt_.render(); }, 4), 0);
}

// A closed window must draw nothing at all — guards the `shown` gate in
// DevToolsUI::render()'s time_window dispatcher.
TEST_F(DevToolsRenderTest, ClosedWindowsEmitNoGeometry) {
  populate_debug_state();
  dt_.close_all_windows();

  int const vtx = gui_.settled_frames([this] { dt_.render(); });
  EXPECT_EQ(vtx, 0) << "DevTools drew " << vtx
                    << " vertices with every window closed.";
}

// The two memory views must actually disagree where a ROM overlays RAM.
//
// This is the assertion that makes the Memory Hex "CPU view" toggle testable at
// all. Before it, TestRam pointed the read and write banks at one buffer, so
// both views returned the same byte everywhere and the shipped bug -- a toggle
// whose branches called the same function -- passed the whole suite.
TEST_F(DevToolsRenderTest, CpuViewAndRamViewDivergeUnderARomOverlay) {
  EXPECT_EQ(z80_read_mem(TestRam::kRomShadowAddr), TestRam::kRomByte)
      << "CPU view must read through the ROM overlay";
  EXPECT_EQ(z80_read_mem_via_write_bank(TestRam::kRomShadowAddr),
            TestRam::kRamByte)
      << "RAM view must ignore the ROM overlay and show the stored byte";
  EXPECT_NE(z80_read_mem(TestRam::kRomShadowAddr),
            z80_read_mem_via_write_bank(TestRam::kRomShadowAddr))
      << "the two views are indistinguishable, so nothing here can cover the "
         "Memory Hex view toggle";
}

// -----------------------------------------------
// Disassembly: the step group sits in its own menu bar (beads-4i4)
// -----------------------------------------------

namespace {

// Sweep the mouse along the Disassembly menu bar, one frame per position, and
// report whether an item with this label (inside the menu bar's ID scope) ever
// became the hovered item. Hovering proves the button was really submitted in
// that menu bar, where a vertex count could not tell it from the neighbours.
bool disasm_menubar_has_item(HeadlessImGui& gui, DevToolsUI& dt,
                             const char* label) {
  gui.settled_frames([&dt] { dt.render(); });
  ImGuiWindow* win = ImGui::FindWindowByName("Disassembly");
  if (win == nullptr) return false;
  ImRect const bar = win->MenuBarRect();
  ImGuiID const bar_id = ImHashStr("##MenuBar", 0, win->ID);
  ImGuiID const target = ImHashStr(label, 0, bar_id);
  float const y = (bar.Min.y + bar.Max.y) * 0.5f;
  for (float x = bar.Min.x + 1.0f; x < bar.Max.x; x += 4.0f) {
    ImGui::GetIO().AddMousePosEvent(x, y);
    gui.frame([&dt] { dt.render(); });
    if (ImGui::GetCurrentContext()->HoveredId == target) return true;
  }
  return false;
}

// Stops or runs the machine for the test and puts it back. Through
// cpc_pause() / cpc_resume(), not g_emu_paused: the buttons follow the
// announced run state, which a bare flag does not change (beads-wwz8).
// Saves CPC.paused, the flag those two act on: the announced state can
// disagree with it (a test that writes CPC.paused announces nothing), and
// putting that back paused a machine that had been running for every test
// after this one (beads-uykx).
class PausedFlag {
 public:
  explicit PausedFlag(bool paused) : saved_(CPC.paused) { set(paused); }
  PausedFlag(const PausedFlag&) = delete;
  PausedFlag& operator=(const PausedFlag&) = delete;
  PausedFlag(PausedFlag&&) = delete;
  PausedFlag& operator=(PausedFlag&&) = delete;
  ~PausedFlag() { set(saved_); }

 private:
  static void set(bool paused) {
    if (paused) {
      cpc_pause();
    } else {
      cpc_resume();
    }
  }

 private:
  bool saved_;
};

}  // namespace

TEST_F(DevToolsRenderTest, TemporaryLeaseDoesNotUnlockRegisters) {
  PausedFlag const running(false);
  auto& target = dbg::local_debug_target();
  EXPECT_FALSE(target.regs_editable());
  CpcPauseLease lease;
  EXPECT_TRUE(lease.idle());
  EXPECT_FALSE(target.regs_editable());
  lease.restore_run_state();
  PausedFlag const stopped(true);
  EXPECT_TRUE(target.regs_editable());
}

TEST_F(DevToolsRenderTest, DisassemblyMenuBarCarriesTheStepGroup) {
  PausedFlag const paused(true);
  dt_.toggle_window("disassembly");
  EXPECT_TRUE(disasm_menubar_has_item(gui_, dt_, "In"));
  EXPECT_TRUE(disasm_menubar_has_item(gui_, dt_, "Over"));
  EXPECT_TRUE(disasm_menubar_has_item(gui_, dt_, "Out"));
  EXPECT_TRUE(disasm_menubar_has_item(gui_, dt_, "Run"))
      << "paused: the Run-Pause button offers Run";
}

TEST_F(DevToolsRenderTest, DisassemblyRunPauseFollowsTheMachine) {
  PausedFlag const running(false);
  dt_.toggle_window("disassembly");
  EXPECT_TRUE(disasm_menubar_has_item(gui_, dt_, "Pause"));
  EXPECT_FALSE(disasm_menubar_has_item(gui_, dt_, "Run"));
}

// beads-uykx: a running machine whose last announcement was a stop (a test
// that cleared CPC.paused itself announces nothing) must be left running.
// PausedFlag put back the announced state, so it paused the machine for the
// tests after it, and a pause lease test hung for its whole budget.
TEST_F(DevToolsRenderTest, PausedFlagPutsBackTheMachineItFound) {
  bool const saved = CPC.paused;
  cpc_pause();
  CPC.paused = false;
  g_emu_paused.store(false);
  {
    PausedFlag const running(false);
  }
  EXPECT_FALSE(CPC.paused);
  EXPECT_FALSE(g_emu_paused.load());
  if (saved) cpc_pause();
}

// -----------------------------------------------
// Disc Tools: the Files listing follows a disk swap (beads-p5t)
// -----------------------------------------------

namespace {

// Two discs on the host, one file and two files, to swap between.
class SwapDiscs {
 public:
  SwapDiscs() {
    dir_ = std::filesystem::temp_directory_path() / "koncepcja-disc-tools-swap";
    std::filesystem::create_directories(dir_);
    one_ = write_disc("one.dsk", {"ONE.BIN"});
    two_ = write_disc("two.dsk", {"TWO.BIN", "THREE.BIN"});
  }
  SwapDiscs(const SwapDiscs&) = delete;
  SwapDiscs& operator=(const SwapDiscs&) = delete;
  SwapDiscs(SwapDiscs&&) = delete;
  SwapDiscs& operator=(SwapDiscs&&) = delete;
  ~SwapDiscs() {
    dsk_eject_host(&driveA);
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }
  const std::string& one() const { return one_; }
  const std::string& two() const { return two_; }

 private:
  std::string write_disc(const char* name,
                         const std::vector<std::string>& files) {
    dsk_eject_host(&driveA);
    EXPECT_EQ("", disk_format_drive('A', "data"));
    for (const std::string& f : files) {
      EXPECT_EQ("", disk_write_file(&driveA, f, {'x', 'y'}, true));
    }
    std::string const path = (dir_ / name).string();
    EXPECT_EQ(0, dsk_save(path, &driveA));
    dsk_eject_host(&driveA);
    return path;
  }

  std::filesystem::path dir_;
  std::string one_;
  std::string two_;
};

}  // namespace

TEST_F(DevToolsRenderTest, DiscToolsListingFollowsADiskSwap) {
  SwapDiscs const discs;
  dt_.toggle_window("disc_tools");

  ASSERT_EQ(0, dsk_load(discs.one(), &driveA));
  gui_.settled_frames([this] { dt_.render(); });
  ASSERT_EQ(1u, dt_.disc_tools_listed_file_count());

  // The user rebuilds and re-mounts: no Refresh click.
  ASSERT_EQ(0, dsk_load(discs.two(), &driveA));
  gui_.settled_frames([this] { dt_.render(); });
  EXPECT_EQ(2u, dt_.disc_tools_listed_file_count())
      << "Disc Tools still lists the disc that was swapped out";

  dsk_eject(&driveA);
  gui_.settled_frames([this] { dt_.render(); });
  EXPECT_EQ(0u, dt_.disc_tools_listed_file_count())
      << "an ejected drive still shows the old listing";
}

namespace {

// Brings the sub-cycle board up on a synthetic 32K system ROM, so Disc Tools
// takes the board path: its pull applies the swap that a load queued while the
// machine is paused, which moves the medium generation a second time.
class LiveBoard {
 public:
  // `rom` is the synthetic 32K system ROM (default: all NOPs).
  explicit LiveBoard(std::vector<char> const& rom = std::vector<char>(0x8000,
                                                                      0)) {
    dir_ =
        std::filesystem::temp_directory_path() / "koncepcja-disc-tools-board";
    std::filesystem::create_directories(dir_);
    std::filesystem::path const rom_file = dir_ / "cpc6128.rom";
    FILE* f = fopen(rom_file.string().c_str(), "wb");
    EXPECT_NE(nullptr, f);
    if (f != nullptr) {
      EXPECT_EQ(rom.size(), fwrite(rom.data(), 1, rom.size(), f));
      EXPECT_EQ(0, fclose(f));
    }
    saved_rom_path_ = CPC.rom_path;
    saved_model_ = CPC.model;
    saved_ram_ = CPC.ram_size;
    CPC.rom_path = dir_.string();
    CPC.model = 2;  // chROMFile[2] == "cpc6128.rom"
    CPC.ram_size = 128;
    started_ = subcycle_bridge_start();
    EXPECT_TRUE(started_);
  }
  LiveBoard(const LiveBoard&) = delete;
  LiveBoard& operator=(const LiveBoard&) = delete;
  LiveBoard(LiveBoard&&) = delete;
  LiveBoard& operator=(LiveBoard&&) = delete;
  ~LiveBoard() {
    if (started_) subcycle_bridge_stop();
    CPC.rom_path = saved_rom_path_;
    CPC.model = saved_model_;
    CPC.ram_size = saved_ram_;
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

 private:
  std::filesystem::path dir_;
  std::string saved_rom_path_;
  unsigned int saved_model_ = 0;
  unsigned int saved_ram_ = 0;
  bool started_ = false;
};

void load_drive_a(const std::string& path) {
  t_slot slot{};
  slot.drive = DRIVE::DSK_A;
  slot.file = path;
  ASSERT_EQ(0, file_load(slot));
}

}  // namespace

TEST_F(DevToolsRenderTest, DiscToolsRelistsOncePerSwapWithTheBoardRunning) {
  SwapDiscs const discs;
  LiveBoard const board;
  dt_.toggle_window("disc_tools");

  load_drive_a(discs.one());
  gui_.settled_frames([this] { dt_.render(); });
  ASSERT_EQ(1u, dt_.disc_tools_listed_file_count());
  uint64_t const after_first = dt_.disc_tools_listing_rebuilds();

  load_drive_a(discs.two());
  gui_.settled_frames([this] { dt_.render(); });
  EXPECT_EQ(2u, dt_.disc_tools_listed_file_count());
  EXPECT_EQ(after_first + 1, dt_.disc_tools_listing_rebuilds())
      << "the listing was keyed on the pre-pull generation, so the swap the "
         "pull applied made it stale again: two directory walks and two "
         "pause/resume cycles for one disc";
}

// -----------------------------------------------
// Registers window: a paused render never writes to the machine (beads-vwwq)
// -----------------------------------------------

TEST_F(DevToolsRenderTest, PausedRegistersWindowLeavesTheMachineAlone) {
  // Every ROM byte is PUSH BC: 11 T-states, SP drops by 2 per instruction. SP
  // comes out of reset at 0xFFFF, so it stays odd as long as every PUSH runs
  // whole. A frame ends wherever the frame boundary falls, which is almost
  // always mid-instruction, and the window then renders against that parked
  // CPU; the check runs once that instruction has finished. The window used
  // to push the host register mirror on every paused frame, and z80_poke()
  // restarts the CPU at a fresh instruction boundary, so a PUSH cut between
  // its two SP decrements left SP even. That is the half-done PUSH BC in the
  // firmware kernel that corrupted the keyboard read (beads-vwwq).
  std::vector<char> rom(0x8000, static_cast<char>(0xC5));  // PUSH BC ...
  rom[0x3FFD] = static_cast<char>(0xC3);  // ... JP &0000: loop for ever,
  rom[0x3FFE] = 0;                        // never touching SP
  rom[0x3FFF] = 0;
  LiveBoard const board(rom);
  subcycle::Machine* m = subcycle_bridge_machine();
  ASSERT_NE(nullptr, m);
  m->set_run_tier(subcycle::Machine::RunTier::Faithful);
  // The window unlocks its editors on an announced stop.
  PausedFlag const paused(true);
  dt_.toggle_window("registers");

  for (int frame = 0; frame < 20; ++frame) {
    m->run_frame();
    ASSERT_EQ(0x0000u, m->regs().pc & 0xC000u)
        << "the CPU left the PUSH BC ROM; the test no longer measures anything";
    gui_.settled_frames([this] { dt_.render(); });
    // The frame may have parked between the two SP decrements, where an even
    // SP is honest. Let the in-flight instruction finish before judging.
    m->step_instruction();
    ASSERT_EQ(1, m->regs().sp & 1) << "frame " << frame
                                   << ": SP went even -- rendering the paused "
                                      "Registers window cut a PUSH BC in half";
  }
}

// -----------------------------------------------
// Register edits never drop or replay the instruction in flight (beads-3yl2)
// -----------------------------------------------

namespace {

// A ROM of PUSH BC (SP drops by 2 per instruction, so from reset's 0xFFFF it
// stays odd while every PUSH runs whole), ending in JP &0000.
std::vector<char> push_bc_rom() {
  std::vector<char> rom(0x8000, static_cast<char>(0xC5));
  rom[0x3FFD] = static_cast<char>(0xC3);
  rom[0x3FFE] = 0;
  rom[0x3FFF] = 0;
  return rom;
}

// Runs frames until one parks between a PUSH's two SP decrements (SP even),
// then publishes the registers the way the per-frame debug sync does.
bool park_mid_push(subcycle::Machine& m) {
  for (int frame = 0; frame < 400; ++frame) {
    m.run_frame();
    if ((m.regs().sp & 1) == 0) {
      subcycle_bridge_sync_regs_view();
      return true;
    }
  }
  return false;
}

}  // namespace

TEST(RegisterEditTest, EditMidInstructionLetsThePushFinish) {
  LiveBoard const board(push_bc_rom());
  subcycle::Machine* m = subcycle_bridge_machine();
  ASSERT_NE(nullptr, m);
  m->set_run_tier(subcycle::Machine::RunTier::Faithful);
  ASSERT_TRUE(park_mid_push(*m)) << "no frame ended between two SP decrements";

  // The DevTools field / IPC `reg set DE` path: edit the host view, push it.
  z80.DE.w.l = 0x1234;
  subcycle_bridge_regs_to_machine();
  EXPECT_EQ(0x1234, m->regs().de) << "the edit never reached the machine";
  EXPECT_EQ(0x1234, z80.DE.w.l) << "the view lost the edit";

  // Let whatever is in flight end, then judge: an edit that restarted the CPU
  // at a fresh boundary dropped the PUSH's second half and left SP even.
  m->step_instruction();
  EXPECT_EQ(1, m->regs().sp & 1)
      << "SP went even -- editing DE cut the PUSH BC in flight in half";
  EXPECT_EQ(0x1234, m->regs().de);
}

TEST(RegisterEditTest, PcEditMidInstructionRedirectsAfterThePushEnds) {
  LiveBoard const board(push_bc_rom());
  subcycle::Machine* m = subcycle_bridge_machine();
  ASSERT_NE(nullptr, m);
  m->set_run_tier(subcycle::Machine::RunTier::Faithful);
  ASSERT_TRUE(park_mid_push(*m)) << "no frame ended between two SP decrements";

  // "Set PC here" / `reg set PC`: the next instruction comes from the new PC,
  // and the half-done PUSH still completes first.
  z80.PC.w.l = 0x0100;
  subcycle_bridge_regs_to_machine();
  EXPECT_EQ(0x0100, m->regs().pc);
  EXPECT_EQ(0x0100, z80.PC.w.l);
  EXPECT_EQ(1, m->regs().sp & 1)
      << "SP is even -- the redirect dropped the second half of the PUSH";
  m->step_instruction();
  EXPECT_EQ(0x0101, m->regs().pc) << "the PUSH at the new PC did not run";
  EXPECT_EQ(1, m->regs().sp & 1);
}

namespace {

// Runs until the probe stops the machine on the exec breakpoint at `addr`,
// then lets the debug sync judge the hit and publish the halted PC.
bool stop_on_breakpoint(subcycle::Machine& m, uint16_t addr) {
  probe_add_exec(m.probe(), addr);
  for (int frame = 0; frame < 20; ++frame) {
    m.run_frame();
    ProbeHit hit{};
    if (m.probe_hit(&hit)) return subcycle_bridge_debug_sync() == 1;
  }
  return false;
}

}  // namespace

TEST(RegisterEditTest, EditAtABreakpointRunsTheShownInstructionOnce) {
  LiveBoard const board(push_bc_rom());
  subcycle::Machine* m = subcycle_bridge_machine();
  ASSERT_NE(nullptr, m);
  m->set_run_tier(subcycle::Machine::RunTier::Faithful);
  PausedFlag const paused(true);  // the stop pauses the emulator
  bool const saved_cpc_paused = CPC.paused;
  ASSERT_TRUE(stop_on_breakpoint(*m, 0x0010));
  ASSERT_EQ(0x0010, z80.PC.w.l) << "the debugger shows the breakpoint address";
  Z80Regs const at_stop = m->regs();
  ASSERT_EQ(0x0011, at_stop.pc) << "the machine parks after the opcode fetch";

  z80.DE.w.l = 0xBEEF;
  subcycle_bridge_regs_to_machine();
  EXPECT_EQ(0xBEEF, m->regs().de);
  EXPECT_EQ(0x0010, z80.PC.w.l) << "the edit lost the halted instruction's PC";
  EXPECT_EQ(at_stop.pc, m->regs().pc)
      << "the edit restarted the instruction at the breakpoint";

  // Resuming carries on with the PUSH that was fetched, with no second fetch,
  // and must not stop on the same breakpoint again: the ROM loops back to
  // &0010 only every ~3 frames, so a whole frame runs without a hit.
  uint64_t const fetched = m->regs().instr_count;
  m->step_instruction();
  EXPECT_EQ(0x0011, m->regs().pc);
  EXPECT_EQ(static_cast<uint16_t>(at_stop.sp - 2), m->regs().sp)
      << "the PUSH at the breakpoint did not run exactly once";
  EXPECT_EQ(fetched + 1, m->regs().instr_count);
  m->run_frame();
  ProbeHit hit{};
  EXPECT_FALSE(m->probe_hit(&hit))
      << "the same breakpoint tripped again right after the edit (hit at &"
      << std::hex << hit.addr << ")";
  probe_clear_exec(m->probe());
  CPC.paused = saved_cpc_paused;
}

TEST(RegisterEditTest, PcEditAtABreakpointDropsTheUnrunInstruction) {
  LiveBoard const board(push_bc_rom());
  subcycle::Machine* m = subcycle_bridge_machine();
  ASSERT_NE(nullptr, m);
  m->set_run_tier(subcycle::Machine::RunTier::Faithful);
  PausedFlag const paused(true);
  bool const saved_cpc_paused = CPC.paused;
  ASSERT_TRUE(stop_on_breakpoint(*m, 0x0010));
  probe_clear_exec(m->probe());
  Z80Regs const at_stop = m->regs();

  // The PUSH at the breakpoint has only been fetched; jumping away from it
  // must not run it.
  z80.PC.w.l = 0x0200;
  subcycle_bridge_regs_to_machine();
  EXPECT_EQ(0x0200, m->regs().pc);
  EXPECT_EQ(0x0200, z80.PC.w.l);
  EXPECT_EQ(at_stop.sp, m->regs().sp) << "the PUSH at the breakpoint ran";
  m->step_instruction();
  EXPECT_EQ(0x0201, m->regs().pc);
  EXPECT_EQ(static_cast<uint16_t>(at_stop.sp - 2), m->regs().sp)
      << "the PUSH at the new PC did not run whole";
  CPC.paused = saved_cpc_paused;
}

// The masked form behind KCPC's REGS_SET (beads-3o1.3). It is told which
// registers to set and sets exactly those, between two instructions.
TEST(RegisterEditTest, MaskedWriteSetsExactlyTheSelectedRegisters) {
  LiveBoard const board(push_bc_rom());
  subcycle::Machine* m = subcycle_bridge_machine();
  ASSERT_NE(nullptr, m);
  m->set_run_tier(subcycle::Machine::RunTier::Faithful);
  ASSERT_TRUE(park_mid_push(*m)) << "no frame ended between two SP decrements";
  Z80Regs before = m->regs();
  ASSERT_EQ(0, before.sp & 1);

  // Every field of this block is junk the mask has to keep out.
  Z80Regs values{};
  values.de = static_cast<uint16_t>(before.de ^ 0xFFFF);
  values.af = static_cast<uint16_t>(before.af ^ 0xFFFF);
  values.sp = 0x1234;

  // Nothing selected: nothing is set, and the PUSH in flight ends.
  subcycle_bridge_write_regs(values, 0);
  EXPECT_EQ(static_cast<uint16_t>(before.sp - 1), m->regs().sp);
  EXPECT_EQ(before.de, m->regs().de);
  EXPECT_EQ(before.af, m->regs().af);
  EXPECT_EQ(before.pc, m->regs().pc);

  // Write SP the value it shows, halfway through a PUSH. A diff of the view
  // sees no edit there and SP ends one lower, where the PUSH left it; the
  // mask says SP, so SP it is.
  ASSERT_TRUE(park_mid_push(*m));
  before = m->regs();
  values.sp = before.sp;
  subcycle_bridge_write_regs(values, kSubcycleRegSP);
  EXPECT_EQ(before.sp, m->regs().sp)
      << "the selected register does not hold the value that was written";
  EXPECT_EQ(before.de, m->regs().de) << "a register the mask left out changed";
  EXPECT_EQ(before.af, m->regs().af);
  EXPECT_EQ(before.pc, m->regs().pc)
      << "the PUSH in flight was dropped or replayed";
  EXPECT_EQ(before.sp, z80.SP.w.l) << "the view was not republished";
}

TEST(RegisterEditTest, ShownRegistersCarryTheBreakpointAddress) {
  LiveBoard const board(push_bc_rom());
  subcycle::Machine* m = subcycle_bridge_machine();
  ASSERT_NE(nullptr, m);
  m->set_run_tier(subcycle::Machine::RunTier::Faithful);
  PausedFlag const paused(true);
  bool const saved_cpc_paused = CPC.paused;
  ASSERT_TRUE(stop_on_breakpoint(*m, 0x0010));
  probe_clear_exec(m->probe());
  Z80Regs const at_stop = m->regs();
  ASSERT_EQ(0x0011, at_stop.pc) << "the machine parks after the opcode fetch";
  EXPECT_EQ(0x0010, subcycle_bridge_shown_regs().pc)
      << "a client would be shown the PC one past the breakpoint";
  EXPECT_EQ(at_stop.sp, subcycle_bridge_shown_regs().sp);

  // Writing back everything that is shown, PC included, is no edit: the
  // fetched instruction is neither dropped nor fetched again.
  subcycle_bridge_write_regs(subcycle_bridge_shown_regs(), kSubcycleRegAll);
  EXPECT_EQ(0x0011, m->regs().pc)
      << "writing the shown PC restarted the instruction at the breakpoint";
  EXPECT_EQ(0x0010, subcycle_bridge_shown_regs().pc);
  uint64_t const fetched = m->regs().instr_count;
  m->step_instruction();
  EXPECT_EQ(0x0011, m->regs().pc);
  EXPECT_EQ(static_cast<uint16_t>(at_stop.sp - 2), m->regs().sp)
      << "the PUSH at the breakpoint did not run exactly once";
  EXPECT_EQ(fetched + 1, m->regs().instr_count);

  // Away from a breakpoint the shown registers are the machine's own.
  subcycle_bridge_sync_regs_view();
  EXPECT_EQ(m->regs().pc, subcycle_bridge_shown_regs().pc);
  CPC.paused = saved_cpc_paused;
}

// The Assembler window mirrors the host-owned source (beads-cv2.4).  Opening
// it loads the text without writing it back, and a later IPC write is picked
// up the same way: an echo would bump the generation and could clobber a
// concurrent IPC 'asm text'.
TEST_F(DevToolsRenderTest, AssemblerMirrorsTheHostSourceWithoutEchoingIt) {
  auto const before = g_asm_source.set("org &4000\nld a,1\nret\n");
  dt_.toggle_window("assembler");

  int const vtx = gui_.settled_frames([this] { dt_.render(); });
  EXPECT_GT(vtx, 0);
  EXPECT_EQ(before, g_asm_source.generation())
      << "loading the text into the editor wrote it back";
  EXPECT_EQ("org &4000\nld a,1\nret\n", g_asm_source.text());

  auto const ipc = g_asm_source.set("nop\n");
  gui_.settled_frames([this] { dt_.render(); });
  EXPECT_EQ(ipc, g_asm_source.generation());
  EXPECT_EQ("nop\n", g_asm_source.text());
  g_asm_source.set("");
}

// -----------------------------------------------
// DevTools writes to memory wait their turn with the machine (beads-tddf)
// -----------------------------------------------

namespace {

// The 64 KiB the CPU sees, read the way the windows read it.
std::vector<byte> memory_image() {
  std::vector<byte> image(0x10000);
  for (unsigned a = 0; a < image.size(); ++a)
    image[a] = z80_read_mem(static_cast<word>(a));
  return image;
}

// Holds the machine on another thread, alone, the way a KCPC write or the
// text IPC's `mem write` holds it, long enough for a write made beside it to
// show. seen() is memory as it was just before this holder let go: a DevTools
// write that waited its turn has not landed in it yet.
class OtherHolder {
 public:
  OtherHolder() {
    thread_ = std::thread([this] {
      CpcPauseLease lease;
      lease.change_alone(
          [this] {
            entered_.store(true);
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            seen_ = memory_image();
          },
          /*timeout_ms=*/1000);
      lease.restore_run_state();
      done_.store(true);
    });
    while (!entered_.load() && !done_.load()) std::this_thread::yield();
  }
  OtherHolder(const OtherHolder&) = delete;
  OtherHolder& operator=(const OtherHolder&) = delete;
  OtherHolder(OtherHolder&&) = delete;
  OtherHolder& operator=(OtherHolder&&) = delete;
  ~OtherHolder() {
    if (thread_.joinable()) thread_.join();
  }

  bool holding() const { return entered_.load(); }
  const std::vector<byte>& seen() {
    if (thread_.joinable()) thread_.join();
    return seen_;
  }

 private:
  std::thread thread_;
  std::atomic<bool> entered_{false};
  std::atomic<bool> done_{false};
  std::vector<byte> seen_;
};

// Sweeps the mouse over `win`, one frame per position, until the item `id`
// is hovered. Leaves the mouse there; false when it never was.
bool hover_id(HeadlessImGui& gui, DevToolsUI& dt, const char* window,
              const std::function<ImGuiID(ImGuiWindow*)>& id_in) {
  gui.settled_frames([&dt] { dt.render(); });
  ImGuiWindow* win = ImGui::FindWindowByName(window);
  if (win == nullptr) return false;
  ImGuiID const target = id_in(win);
  for (float y = win->Pos.y + 2.0f; y < win->Pos.y + win->Size.y; y += 6.0f) {
    for (float x = win->Pos.x + 2.0f; x < win->Pos.x + win->Size.x; x += 6.0f) {
      ImGui::GetIO().AddMousePosEvent(x, y);
      gui.frame([&dt] { dt.render(); });
      if (ImGui::GetCurrentContext()->HoveredId == target) return true;
    }
  }
  return false;
}

bool hover_item(HeadlessImGui& gui, DevToolsUI& dt, const char* window,
                const char* label) {
  return hover_id(gui, dt, window, [label](ImGuiWindow const* win) {
    return ImHashStr(label, 0, win->ID);
  });
}

// Clicks where the mouse is.
void click(HeadlessImGui& gui, DevToolsUI& dt) {
  for (bool const down : {true, false}) {
    ImGui::GetIO().AddMouseButtonEvent(0, down);
    gui.frame([&dt] { dt.render(); });
  }
  gui.frame([&dt] { dt.render(); });
}

// Double-clicks along the first row of the Memory Hex view until a byte
// opens for editing. False when none did.
bool open_memhex_cell(HeadlessImGui& gui, DevToolsUI& dt) {
  gui.settled_frames([&dt] { dt.render(); });
  ImGuiWindow* hex = ImGui::FindWindowByName("Memory Hex");
  if (hex == nullptr) return false;
  ImGuiWindow* view = nullptr;
  for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows) {
    if (w->ParentWindow == hex && (w->Flags & ImGuiWindowFlags_ChildWindow))
      view = w;
  }
  if (view == nullptr) return false;
  ImGuiIO& io = ImGui::GetIO();
  float const y = view->DC.CursorStartPos.y + ImGui::GetTextLineHeight() / 2;
  auto const render = [&dt] { dt.render(); };
  for (float x = view->Pos.x + 4.0f; x < view->Pos.x + view->Size.x;
       x += 8.0f) {
    io.AddMousePosEvent(x, y);
    for (int click = 0; click < 2; ++click) {
      io.AddMouseButtonEvent(0, true);
      gui.frame(render);
      io.AddMouseButtonEvent(0, false);
      gui.frame(render);
    }
    gui.frame(render);  // the editor takes keyboard focus
    gui.frame(render);
    ImGuiContext const& g = *ImGui::GetCurrentContext();
    if (g.ActiveId != 0 && g.InputTextState.ID == g.ActiveId) return true;
  }
  return false;
}

}  // namespace

TEST_F(DevToolsRenderTest, MemoryHexEditWaitsForAnotherHolder) {
  membank_read[0] = membank_write[0];  // no ROM overlay: row 0 is editable
  dt_.toggle_window("memory_hex");
  ASSERT_TRUE(open_memhex_cell(gui_, dt_)) << "no byte opened for editing";
  ImGui::GetIO().AddInputCharacter('5');
  ImGui::GetIO().AddInputCharacter('A');
  gui_.frame([this] { dt_.render(); });

  std::vector<byte> const before = memory_image();
  OtherHolder other;
  ASSERT_TRUE(other.holding());
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, true);
  gui_.frame([this] { dt_.render(); });
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, false);
  EXPECT_TRUE(before == other.seen())
      << "the edit was written while another holder had the machine alone";
  EXPECT_FALSE(before == memory_image()) << "the edit was never written";
}

namespace {
// The Memory Hex child window the bytes are drawn in, or null.
ImGuiWindow* memhex_view() {
  ImGuiWindow const* const hex = ImGui::FindWindowByName("Memory Hex");
  for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows) {
    if (hex != nullptr && w->ParentWindow == hex &&
        (w->Flags & ImGuiWindowFlags_ChildWindow)) {
      return w;
    }
  }
  return nullptr;
}

void click_at(HeadlessImGui& gui, const std::function<void()>& render,
              ImVec2 at) {
  ImGuiIO& io = ImGui::GetIO();
  io.AddMousePosEvent(at.x, at.y);
  gui.settled_frames(render, 2);
  io.AddMouseButtonEvent(0, true);
  gui.frame(render);
  io.AddMouseButtonEvent(0, false);
  gui.settled_frames(render, 30);  // past the double-click time
}

void type_keys(HeadlessImGui& gui, const std::function<void()>& render,
               const std::string& text) {
  ImGuiIO& io = ImGui::GetIO();
  for (char const c : text) {
    auto const key = static_cast<ImGuiKey>(ImGuiKey_A + (c - 'a'));
    io.AddKeyEvent(key, true);
    io.AddInputCharacter(static_cast<unsigned>(c));
    gui.settled_frames(render, 2);
    io.AddKeyEvent(key, false);
    gui.settled_frames(render, 2);
  }
}
}  // namespace

// A selected byte used to take the first hex digit typed anywhere, and the
// keyboard with it.
TEST_F(DevToolsRenderTest, SelectedByteLeavesDigitsTypedElsewhereAlone) {
  membank_read[0] = membank_write[0];  // no ROM overlay: row 0 is editable
  dt_.toggle_window("memory_hex");
  char other[16] = "";
  ImVec2 other_at;
  auto const render = [&] {
    dt_.render();
    ImGui::SetNextWindowPos(ImVec2(1200, 800));
    ImGui::Begin("Other");
    ImGui::InputText("##other", other, sizeof(other));
    other_at = ImGui::GetItemRectMin();
    other_at.x += 5;
    other_at.y += 5;
    ImGui::End();
  };
  gui_.settled_frames(render);
  ImGuiWindow const* const view = memhex_view();
  ASSERT_NE(nullptr, view);
  ImVec2 const byte_at(
      view->DC.CursorStartPos.x + ImGui::CalcTextSize("0000: 0").x,
      view->DC.CursorStartPos.y + (ImGui::GetTextLineHeight() / 2));

  // Selected and focused: a digit opens the editor (the click hit a byte).
  click_at(gui_, render, byte_at);
  type_keys(gui_, render, "b");
  ASSERT_TRUE(ImGui::GetIO().WantTextInput) << "the click selected no byte";
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
  gui_.frame(render);
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
  gui_.settled_frames(render);

  click_at(gui_, render, byte_at);
  click_at(gui_, render, other_at);
  type_keys(gui_, render, "bed");
  EXPECT_STREQ("bed", other);

  // No window focused, as when the user types into the CPC.
  ImGui::SetWindowFocus(nullptr);
  gui_.settled_frames(render);
  type_keys(gui_, render, "bed");
  EXPECT_FALSE(ImGui::GetIO().WantTextInput)
      << "the byte editor took the keyboard";
}

// Two digits typed on a selected byte are its new value, and the next byte's
// editor does not start with them.
TEST_F(DevToolsRenderTest, DigitsTypedOnAByteReplaceIt) {
  dt_.toggle_window("memory_hex");
  auto const render = [this] { dt_.render(); };
  gui_.settled_frames(render);
  ImGuiWindow const* const view = memhex_view();
  ASSERT_NE(nullptr, view);
  float const y = view->DC.CursorStartPos.y + (ImGui::GetTextLineHeight() / 2);
  auto const byte_at = [&](int col) {
    float const cell =
        ImGui::CalcTextSize("00").x + ImGui::GetStyle().ItemSpacing.x;
    return ImVec2(view->DC.CursorStartPos.x + ImGui::CalcTextSize("0000:").x +
                      ImGui::GetStyle().ItemSpacing.x +
                      (cell * static_cast<float>(col)) + 3,
                  y);
  };
  auto const press = [&](ImGuiKey key) {
    ImGui::GetIO().AddKeyEvent(key, true);
    gui_.frame(render);
    ImGui::GetIO().AddKeyEvent(key, false);
    gui_.settled_frames(render);
  };
  byte* const ram = membank_write[0];  // under the ROM paged in at &0000
  ram[1] = 0x11;
  ram[2] = 0x22;
  EXPECT_FALSE(dt_.takes_hex_digits());
  click_at(gui_, render, byte_at(1));
  EXPECT_TRUE(dt_.takes_hex_digits());
  type_keys(gui_, render, "be");
  EXPECT_TRUE(dt_.takes_hex_digits());
  press(ImGuiKey_Enter);
  EXPECT_EQ(0xBE, ram[1]);
  EXPECT_FALSE(dt_.takes_hex_digits());

  // Double-click, then Enter: the byte keeps its value.
  ImGui::GetIO().AddMousePosEvent(byte_at(2).x, byte_at(2).y);
  gui_.settled_frames(render);
  for (int i = 0; i < 2; i++) {
    for (bool const down : {true, false}) {
      ImGui::GetIO().AddMouseButtonEvent(0, down);
      gui_.frame(render);
    }
  }
  gui_.settled_frames(render);
  ASSERT_TRUE(ImGui::GetIO().WantTextInput) << "the byte did not open";
  press(ImGuiKey_Enter);
  EXPECT_EQ(0x22, ram[2]);
}

// The menu acts on the byte under the mouse, not on the first of its row.
TEST_F(DevToolsRenderTest, MemoryHexMenuIsForTheByteUnderTheMouse) {
  dt_.toggle_window("memory_hex");
  auto const render = [this] { dt_.render(); };
  gui_.settled_frames(render);
  ImGuiWindow const* const view = memhex_view();
  ASSERT_NE(nullptr, view);
  float const spacing = ImGui::GetStyle().ItemSpacing.x;
  ImVec2 const at(
      view->DC.CursorStartPos.x + ImGui::CalcTextSize("0000:").x + spacing +
          (5 * (ImGui::CalcTextSize("00").x + spacing)) + 3,
      view->DC.CursorStartPos.y + ImGui::GetTextLineHeightWithSpacing() + 4);
  ImGui::GetIO().AddMousePosEvent(at.x, at.y);
  gui_.settled_frames(render);
  for (bool const down : {true, false}) {
    ImGui::GetIO().AddMouseButtonEvent(1, down);
    gui_.frame(render);
  }
  gui_.settled_frames(render);
  ImGuiWindow const* const menu = ImGui::GetCurrentContext()->NavWindow;
  ASSERT_NE(nullptr, menu);
  ASSERT_NE(0, menu->Flags & ImGuiWindowFlags_Popup) << "no menu opened";
  // "Disassemble here", the second item under the address and the line.
  ImVec2 item(menu->Pos.x + 20, 0);
  for (float y = menu->Pos.y + menu->Size.y - 4; y > menu->Pos.y; y -= 3) {
    ImGui::GetIO().AddMousePosEvent(item.x, y);
    gui_.frame(render);
    if (ImGui::GetCurrentContext()->HoveredId ==
        ImHashStr("Disassemble here", 0, menu->ID)) {
      item.y = y;
      break;
    }
  }
  ASSERT_GT(item.y, 0.0f);
  click(gui_, dt_);
  EXPECT_EQ(0x0015, dt_.disassembly_anchor());
}

// -----------------------------------------------
// The debugger keys against the emulator's (F5 is also Reset)
// -----------------------------------------------

namespace {
SDL_Event key_down(SDL_Keycode key, SDL_Keymod mod = SDL_KMOD_NONE) {
  SDL_Event ev{};
  ev.type = SDL_EVENT_KEY_DOWN;
  ev.key.key = key;
  ev.key.mod = mod;
  return ev;
}

// The application's DevTools, with only Registers open, beside one window
// that is not DevTools'.
class DebuggerKeys : public ::testing::Test {
 protected:
  void SetUp() override {
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    bool* const shown = g_devtools_ui.window_ptr("registers");
    saved_shown_ = *shown;
    *shown = true;
    frames(3);
  }
  void TearDown() override {
    *g_devtools_ui.window_ptr("registers") = saved_shown_;
    frames(1);
  }
  void frames(int n) {
    gui_.settled_frames(
        [this] {
          g_devtools_ui.render();
          imgui_debugger_shortcuts();
          ImGui::Begin("Not DevTools");
          ImGui::InputText("##text", text_, sizeof(text_));
          ImGui::End();
        },
        n);
  }
  void focus(const char* window) {
    ImGui::SetWindowFocus(window);
    frames(2);
  }
  void press(ImGuiKey key) {
    ImGui::GetIO().AddKeyEvent(key, true);
    frames(1);
    ImGui::GetIO().AddKeyEvent(key, false);
    frames(1);
  }

  TestRam ram_;
  HeadlessImGui gui_;
  ImGuiUiHost host_;
  char text_[8] = "";
  bool saved_shown_ = false;
};
}  // namespace

// The windows the first F12 opens, at 100 % and at 200 %.
TEST(DevToolsPlacement, TheFirstWindowsStandSideBySide) {
  TestRam const ram;
  for (float const scale : {1.0f, 2.0f}) {
    HeadlessImGui gui;
    ImGui::GetIO().DisplaySize = ImVec2(1600.0f * scale, 1000.0f * scale);
    ImGui::GetStyle().FontScaleDpi = scale;
    DevToolsUI dt;
    for (const char* key : {"registers", "disassembly", "stack"}) {
      *dt.window_ptr(key) = true;
    }
    gui.settled_frames([&] { dt.render(); });
    ImGuiWindow const* const regs = ImGui::FindWindowByName("Registers");
    ImGuiWindow const* const code = ImGui::FindWindowByName("Disassembly");
    ImGuiWindow const* const stack = ImGui::FindWindowByName("Stack");
    ASSERT_TRUE(regs != nullptr && code != nullptr && stack != nullptr);
    EXPECT_FALSE(regs->Rect().Overlaps(code->Rect())) << scale;
    EXPECT_FALSE(code->Rect().Overlaps(stack->Rect())) << scale;
    EXPECT_FLOAT_EQ(340.0f * scale, regs->Size.x);
  }
}

// Without windows of their own they start inside the main window, however small
// it is. Wayland lacks the platform's half; the SDL_Renderer styles leave the
// feature off, though the platform could do it.
TEST(DevToolsPlacement, AWindowThatCannotLeaveTheMainOneStartsInsideIt) {
  TestRam const ram;
  for (bool const platform_could : {false, true}) {
    HeadlessImGui gui;
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(768.0f, 480.0f);
    if (platform_could) {
      io.BackendFlags |= ImGuiBackendFlags_PlatformHasViewports;
    } else {
      io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;
      io.BackendFlags |= ImGuiBackendFlags_RendererHasViewports;
    }
    DevToolsUI dt;
    for (const char* key : {"stack", "symbols"}) {
      *dt.window_ptr(key) = true;
    }
    gui.settled_frames([&] { dt.render(); });
    for (const char* name : {"Stack", "###SymbolTable"}) {
      ImGuiWindow const* const w = ImGui::FindWindowByName(name);
      ASSERT_NE(nullptr, w) << name;
      EXPECT_LE(w->Pos.x + w->Size.x, 768.0f) << name << platform_could;
      EXPECT_LE(w->Pos.y + w->Size.y, 480.0f) << name << platform_could;
    }
  }
}

TEST(TextSize, ScalesTheInterfaceOnTopOfTheDisplayScale) {
  HeadlessImGui const gui;
  ImGuiUiHost host;
  unsigned const saved = CPC.ui_text_size;
  CPC.ui_text_size = 150;
  host.set_display_scale(2.0f);
  EXPECT_FLOAT_EQ(3.0f, ImGui::GetStyle().FontScaleDpi);
  CPC.ui_text_size = 100;
  host.set_display_scale(2.0f);
  EXPECT_FLOAT_EQ(2.0f, ImGui::GetStyle().FontScaleDpi);
  CPC.ui_text_size = saved;
}

TEST_F(DebuggerKeys, AreKeptFromTheEmulatorWhileDevToolsHasTheKeyboard) {
  focus("Registers");
  EXPECT_TRUE(host_.debugger_takes_key(key_down(SDLK_F5)));
  EXPECT_TRUE(host_.debugger_takes_key(key_down(SDLK_F7)));
  EXPECT_TRUE(host_.debugger_takes_key(key_down(SDLK_F7, SDL_KMOD_LSHIFT)));
  EXPECT_TRUE(host_.debugger_takes_key(key_down(SDLK_F11, SDL_KMOD_RSHIFT)));
  // Caps Lock is a modifier to SDL, not to the user.
  EXPECT_TRUE(host_.debugger_takes_key(key_down(SDLK_F5, SDL_KMOD_CAPS)));

  // Everything else still reaches the emulator, F11 (Paste) included.
  EXPECT_FALSE(host_.debugger_takes_key(key_down(SDLK_F11)));
  EXPECT_FALSE(host_.debugger_takes_key(key_down(SDLK_F5, SDL_KMOD_LSHIFT)));
  EXPECT_FALSE(host_.debugger_takes_key(key_down(SDLK_F5, SDL_KMOD_LCTRL)));
  EXPECT_FALSE(host_.debugger_takes_key(key_down(SDLK_F12)));
  EXPECT_FALSE(host_.debugger_takes_key(key_down(SDLK_A)));
  SDL_Event up = key_down(SDLK_F5);
  up.type = SDL_EVENT_KEY_UP;
  EXPECT_FALSE(host_.debugger_takes_key(up));
}

// The digit that opens the byte editor comes before the editor has the
// keyboard: it typed into the CPC as well.
TEST_F(DebuggerKeys, ADigitForTheSelectedByteStaysOutOfTheCpc) {
  *g_devtools_ui.window_ptr("memory_hex") = true;
  frames(3);
  ImGuiWindow const* const view = memhex_view();
  ASSERT_NE(nullptr, view);
  EXPECT_FALSE(host_.debugger_takes_key(key_down(SDLK_B)));
  click_at(
      gui_, [] { g_devtools_ui.render(); },
      ImVec2(view->DC.CursorStartPos.x + ImGui::CalcTextSize("0000: 0").x,
             view->DC.CursorStartPos.y + (ImGui::GetTextLineHeight() / 2)));
  EXPECT_TRUE(host_.debugger_takes_key(key_down(SDLK_B)));
  EXPECT_TRUE(host_.debugger_takes_key(key_down(SDLK_7)));
  EXPECT_FALSE(host_.debugger_takes_key(key_down(SDLK_G)));
  EXPECT_FALSE(host_.debugger_takes_key(key_down(SDLK_B, SDL_KMOD_LCTRL)));
  ImGui::SetWindowFocus(nullptr);
  frames(2);
  EXPECT_FALSE(host_.debugger_takes_key(key_down(SDLK_B)));
  *g_devtools_ui.window_ptr("memory_hex") = false;
}

// Hiding DevTools closed its windows for good: shown again, by F12 or by a
// breakpoint, there was only its bar.
TEST_F(DebuggerKeys, DevToolsShownAgainHasTheWindowsItWasHiddenWith) {
  host_.set_debugger_visible(false);
  host_.set_debugger_visible(false);
  EXPECT_FALSE(g_devtools_ui.any_window_open());
  host_.set_debugger_visible(true);
  EXPECT_TRUE(g_devtools_ui.is_window_open("registers"));
  EXPECT_FALSE(g_devtools_ui.is_window_open("stack"));
  // One the user closed while DevTools was shown stays closed.
  *g_devtools_ui.window_ptr("registers") = false;
  host_.set_debugger_visible(false);
  host_.set_debugger_visible(true);
  EXPECT_FALSE(g_devtools_ui.any_window_open());
  imgui_state.show_devtools = false;
}

// A preset chosen while DevTools is hidden shows its own windows, not the ones
// DevTools was hidden with as well.
TEST_F(DebuggerKeys, APresetReplacesTheWindowsDevToolsWasHiddenWith) {
  ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_DockingEnable;
  host_.set_debugger_visible(true);
  *g_devtools_ui.window_ptr("assembler") = true;
  host_.set_debugger_visible(false);
  gui_.frame([] { workspace_apply_preset(WorkspacePreset::IDE); });
  EXPECT_TRUE(imgui_state.show_devtools);
  g_devtools_ui.reopen_hidden_windows();  // the next frame's bar does this
  EXPECT_TRUE(g_devtools_ui.is_window_open("symbols"));
  EXPECT_FALSE(g_devtools_ui.is_window_open("assembler"));
  g_devtools_ui.close_all_windows();
  imgui_state.show_devtools = false;
}

TEST_F(DevToolsRenderTest, NewWindowsOpenBelowTheBars) {
  bool const was = imgui_state.show_devtools;
  imgui_state.show_devtools = true;
  dt_.toggle_window("registers");
  gui_.settled_frames([this] { dt_.render(); });
  ImGuiWindow const* const win = ImGui::FindWindowByName("Registers");
  ASSERT_NE(nullptr, win);
  EXPECT_GE(win->Pos.y, static_cast<float>(imgui_topbar_height()) +
                            ImGui::GetFrameHeight());
  imgui_state.show_devtools = was;
}

TEST(WorkspacePicture, SizeIsTheMachinesNotTheTextures) {
  using Scale = t_CPC::ScreenScale;
  float w = 0;
  float h = 0;
  workspace_picture_size(Scale::X1, false, 100, 100, w, h);
  EXPECT_EQ(768, w);
  EXPECT_EQ(540, h);
  workspace_picture_size(Scale::X2, true, 100, 100, w, h);
  EXPECT_EQ(1536, w);
  EXPECT_EQ(1152, h);
  workspace_picture_size(Scale::Fit, true, 800, 300, w, h);
  EXPECT_FLOAT_EQ(400, w);
  EXPECT_FLOAT_EQ(300, h);
}

TEST_F(DebuggerKeys, StayTheEmulatorsWhenDevToolsIsOnlyOpen) {
  PausedFlag const running(false);
  focus("Not DevTools");
  EXPECT_FALSE(host_.debugger_takes_key(key_down(SDLK_F5)));
  press(ImGuiKey_F5);
  EXPECT_FALSE(cpc_announced_stopped());

  ImGui::SetWindowFocus(nullptr);
  frames(2);
  EXPECT_FALSE(host_.debugger_takes_key(key_down(SDLK_F5)));
}

TEST_F(DebuggerKeys, F5PausesAndRunsTheMachine) {
  PausedFlag const running(false);
  focus("Registers");
  press(ImGuiKey_F5);
  EXPECT_TRUE(cpc_announced_stopped());
  press(ImGuiKey_F5);
  EXPECT_FALSE(cpc_announced_stopped());
}

namespace {
// Records which run-control commands it is given; there is no machine behind.
class RecordingTarget final : public dbg::IDebugTarget {
 public:
  bool controllable = true;
  bool is_stopped = true;
  bool is_stepping = false;
  std::vector<std::string> commands;

  bool can_control(const char*& why) const override {
    if (!controllable) why = "another client controls the core";
    return controllable;
  }
  bool stopped() const override { return is_stopped; }
  bool step_running() const override { return is_stepping; }
  void step_in() override { commands.emplace_back("in"); }
  void step_over() override { commands.emplace_back("over"); }
  void step_out() override { commands.emplace_back("out"); }
  void run() override { commands.emplace_back("run"); }
  void pause() override { commands.emplace_back("pause"); }
  void run_to(word) override { commands.emplace_back("run_to"); }
  void run_pause_toggle() override { commands.emplace_back("toggle"); }

  bool has_local_state() const override { return false; }
  bool has_trace() const override { return false; }
  bool has_live_refresh() const override { return false; }
  bool can_edit_breakpoints() const override { return false; }
  bool may_lack_bytes() const override { return true; }
  bool has_state(const char*& why) const override {
    why = "nothing to show";
    return false;
  }
  t_z80regs& regs() override { return regs_; }
  bool regs_editable() const override { return false; }
  const char* regs_locked_hint() const override { return ""; }
  void commit_regs() override {}
  void set_pc(word) override {}
  bool tstates(std::uint64_t&) const override { return false; }
  byte read(dbg::View, word) const override { return 0; }
  bool write(word, byte) override { return false; }
  bool slot_in_rom(int) const override { return false; }
  byte ram_config() const override { return 0; }
  byte rom_config() const override { return 0; }
  byte ram_bank() const override { return 0; }
  DisassembledLine disassemble(dword addr, DisassembledCode&,
                               std::vector<dword>&) override {
    return {static_cast<word>(addr), 0, "nop"};
  }
  std::uint64_t breakpoint_generation() const override { return 0; }
  void breakpoint_snapshots(std::vector<BreakpointSnapshot>&,
                            std::vector<WatchpointSnapshot>&,
                            std::vector<IOBreakpointSnapshot>&) override {}
  void add_breakpoint(word) override {}
  void del_breakpoint(word) override {}
  bool add_breakpoint_cond(word, const std::string&, int, std::string&,
                           dbg::EditTicket&) override {
    return false;
  }
  bool add_watchpoint(word, word, WatchpointType, std::string&,
                      dbg::EditTicket&) override {
    return false;
  }
  void del_watchpoint(int, const WatchpointSnapshot&) override {}
  bool add_io_breakpoint(word, word, IOBreakpointDir, std::string&,
                         dbg::EditTicket&) override {
    return false;
  }
  void del_io_breakpoint(int, const IOBreakpointSnapshot&) override {}
  void clear_breakpoints(dbg::BpList) override {}
  std::uint64_t symbol_generation() const override { return 0; }
  std::string symbol_at(word) const override { return {}; }
  bool symbol_address(const std::string&, word&) const override {
    return false;
  }
  std::vector<std::pair<word, std::string>> symbols(
      const std::string&) const override {
    return {};
  }
  dbg::EditTicket add_symbol(word, const std::string&) override { return 0; }
  void del_symbol(const std::string&) override {}
  bool load_symbols(const std::string&, std::string&) override { return true; }
  bool save_symbols(const std::string&) override { return false; }
  void poll_step_outcome() override {}

 private:
  t_z80regs regs_{};
};

class DebuggerStepKeys : public DebuggerKeys {
 protected:
  void SetUp() override {
    DebuggerKeys::SetUp();
    g_devtools_ui.set_debug_target(&target_);
    focus("Registers");
  }
  void TearDown() override {
    g_devtools_ui.set_debug_target(nullptr);
    DebuggerKeys::TearDown();
  }
  void press_shifted(ImGuiKey key) {
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, true);
    press(key);
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, false);
    frames(1);
  }
  std::vector<std::string> press_every_key() {
    target_.commands.clear();
    press(ImGuiKey_F7);
    press_shifted(ImGuiKey_F7);
    press_shifted(ImGuiKey_F11);
    press(ImGuiKey_F5);
    return target_.commands;
  }

  RecordingTarget target_;
};
}  // namespace

TEST_F(DebuggerStepKeys, EachKeyGivesItsOwnCommand) {
  EXPECT_EQ((std::vector<std::string>{"in", "over", "out", "run"}),
            press_every_key());
}

TEST_F(DebuggerStepKeys, OnlyPauseWorksWhileTheMachineRunsOrAStepIsUnderWay) {
  std::vector<std::string> const only_pause{"pause"};
  target_.is_stepping = true;
  EXPECT_EQ(only_pause, press_every_key());
  target_.is_stepping = false;
  target_.is_stopped = false;
  EXPECT_EQ(only_pause, press_every_key());
}

TEST_F(DebuggerStepKeys, NothingWorksWhileAnotherClientHasControl) {
  target_.controllable = false;
  EXPECT_TRUE(press_every_key().empty());
}

TEST_F(DevToolsRenderTest, GraphicsFinderPaintWaitsForAnotherHolder) {
  dt_.toggle_window("gfx_finder");
  ASSERT_TRUE(hover_item(gui_, dt_, "Graphics Finder", "##gfxcanvas"));

  std::vector<byte> const before = memory_image();
  OtherHolder other;
  ASSERT_TRUE(other.holding());
  ImGui::GetIO().AddMouseButtonEvent(0, true);
  gui_.frame([this] { dt_.render(); });
  ImGui::GetIO().AddMouseButtonEvent(0, false);
  EXPECT_TRUE(before == other.seen())
      << "the paint was written while another holder had the machine alone";
  EXPECT_FALSE(before == memory_image()) << "the paint was never written";
}

// With a ROM paged in over the address the finder showed the ROM and painted
// the RAM under it.
TEST_F(DevToolsRenderTest, GraphicsFinderShowsAndPaintsTheRam) {
  dt_.toggle_window("gfx_finder");
  dt_.navigate_to(TestRam::kRomShadowAddr, NavTarget::GFX);
  ASSERT_TRUE(hover_item(gui_, dt_, "Graphics Finder", "##gfxcanvas"));
  click(gui_, dt_);
  // Mode 1, pen 1 on one of the byte's four pixels, the RAM's others kept.
  byte const painted = membank_write[0][TestRam::kRomShadowAddr];
  EXPECT_NE(TestRam::kRamByte, painted);
  bool from_ram = false;
  for (int px = 0; px < 4; px++) {
    byte const mask = static_cast<byte>(0x88 >> px);
    byte const pen1 = static_cast<byte>(0x80 >> px);
    from_ram |= painted == ((TestRam::kRamByte & ~mask) | pen1);
  }
  EXPECT_TRUE(from_ram) << static_cast<int>(painted);
}

namespace {

// Moves the mouse to the X of the first file Disc Tools lists.
bool hover_delete(HeadlessImGui& gui, DevToolsUI& dt) {
  return hover_id(gui, dt, "Disc Tools", [](ImGuiWindow* win) {
    int const row = 0;
    auto& tables = ImGui::GetCurrentContext()->Tables;
    ImGuiID table = 0;
    for (int n = 0; n < tables.GetMapSize() && table == 0; n++) {
      ImGuiTable const* const t = tables.TryGetMapData(n);
      if (t != nullptr && t->OuterWindow == win) table = t->ID;
    }
    return ImHashStr("X", 0, ImHashData(&row, sizeof(row), table));
  });
}

}  // namespace

// Format and the listing's X did it at once: a click beside Save and the file
// was gone.
TEST_F(DevToolsRenderTest, DiscToolsAsksBeforeADiscLosesAnything) {
  SwapDiscs const discs;
  ASSERT_EQ(0, dsk_load(discs.two(), &driveA));
  dt_.toggle_window("disc_tools");
  auto const files = [this] {
    gui_.settled_frames([this] { dt_.render(); });
    std::string err;
    return disk_list_files(&driveA, err).size();
  };
  ASSERT_EQ(2u, files());
  auto const answer = [this](const char* button) {
    return hover_item(gui_, dt_, "Change the disc?", button);
  };
  ASSERT_TRUE(hover_delete(gui_, dt_));
  click(gui_, dt_);
  EXPECT_EQ(2u, files());
  ASSERT_TRUE(answer("Cancel"));
  click(gui_, dt_);
  EXPECT_EQ(2u, files());
  ASSERT_TRUE(hover_delete(gui_, dt_));
  click(gui_, dt_);
  ASSERT_TRUE(answer("Delete it"));
  click(gui_, dt_);
  EXPECT_EQ(1u, files());

  ASSERT_TRUE(hover_item(gui_, dt_, "Disc Tools", "Format Disc"));
  click(gui_, dt_);
  ASSERT_TRUE(hover_item(gui_, dt_, "Disc Tools", "Format"));
  click(gui_, dt_);
  EXPECT_EQ(1u, files());
  ASSERT_TRUE(answer("Format it"));
  click(gui_, dt_);
  EXPECT_EQ(0u, files());
}

// A flux disc fills the host's sector view only when a tool pulls it, which
// the closed Files section does not.
TEST_F(DevToolsRenderTest, DiscToolsAsksBeforeFormattingAFluxDisc) {
  std::filesystem::path const file =
      std::filesystem::temp_directory_path() /
      ("koncepcja-flux-" + std::to_string(startup_manifest_self_pid()) +
       ".scp");
  std::vector<uint8_t> const scp =
      fluxsynth::scp_from_sectors(fluxsynth::amsdos_content(2));
  std::ofstream(file, std::ios::binary)
      .write(reinterpret_cast<const char*>(scp.data()),
             static_cast<std::streamsize>(scp.size()));
  LiveBoard const board;
  dsk_eject(&driveA);
  dt_.toggle_window("disc_tools");
  ASSERT_TRUE(hover_item(gui_, dt_, "Disc Tools", "Files"));
  click(gui_, dt_);
  ASSERT_TRUE(hover_item(gui_, dt_, "Disc Tools", "Format Disc"));
  click(gui_, dt_);

  load_drive_a(file.string());
  ASSERT_EQ(0u, driveA.tracks);
  ASSERT_TRUE(hover_item(gui_, dt_, "Disc Tools", "Format"));
  EXPECT_EQ(0u, driveA.tracks) << "Files is open: this measures nothing";
  click(gui_, dt_);
  EXPECT_NE(nullptr, ImGui::GetTopMostPopupModal());
  dsk_eject(&driveA);
  std::error_code ec;
  std::filesystem::remove(file, ec);
}

// The question is about the disc it was asked for: one that came into the drive
// meanwhile keeps its files.
TEST_F(DevToolsRenderTest, DiscToolsLeavesADiscSwappedInWhileItAskedAlone) {
  SwapDiscs const discs;
  dt_.toggle_window("disc_tools");
  auto const render = [this] { gui_.settled_frames([this] { dt_.render(); }); };
  std::vector<std::string> const both = {"THREE.BIN", "TWO.BIN"};
  auto const names = [] {
    std::string err;
    std::vector<std::string> out;
    for (auto const& f : disk_list_files(&driveA, err))
      out.push_back(f.display_name);
    std::sort(out.begin(), out.end());
    return out;
  };
  auto const swap_and_confirm = [&](const char* button) {
    ASSERT_NE(nullptr, ImGui::GetTopMostPopupModal());
    ASSERT_EQ(0, dsk_load(discs.two(), &driveA));
    ASSERT_EQ(both, names());
    imgui_state.toasts.clear();
    ASSERT_TRUE(hover_item(gui_, dt_, "Change the disc?", button));
    click(gui_, dt_);
    EXPECT_EQ(nullptr, ImGui::GetTopMostPopupModal());
    EXPECT_EQ(both, names());
    ASSERT_EQ(1u, imgui_state.toasts.size());
    EXPECT_EQ("Another disc is in the drive now: nothing was done",
              imgui_state.toasts.front().message);
    imgui_state.toasts.clear();
  };

  // A copy of the same disc, so that it has a file of that name to lose.
  ASSERT_EQ(0, dsk_load(discs.two(), &driveA));
  render();
  ASSERT_TRUE(hover_delete(gui_, dt_));
  click(gui_, dt_);
  swap_and_confirm("Delete it");

  ASSERT_EQ(0, dsk_load(discs.one(), &driveA));
  render();
  ASSERT_TRUE(hover_item(gui_, dt_, "Disc Tools", "Format Disc"));
  click(gui_, dt_);
  ASSERT_TRUE(hover_item(gui_, dt_, "Disc Tools", "Format"));
  click(gui_, dt_);
  swap_and_confirm("Format it");
}

TEST_F(DevToolsRenderTest, LoadingSymbolsSaysWhatItDid) {
  dbg::IDebugTarget& target = dbg::local_debug_target();
  std::filesystem::path const file =
      std::filesystem::temp_directory_path() /
      ("koncepcja-sym-" + std::to_string(startup_manifest_self_pid()) + ".sym");
  std::string told;
  EXPECT_FALSE(target.load_symbols(file.string(), told));
  EXPECT_EQ("Cannot read " + file.string(), told);
  ASSERT_TRUE(target.save_symbols(file.string()));
  EXPECT_FALSE(target.load_symbols(file.string(), told));
  EXPECT_EQ("No symbols in " + file.string(), told);
  target.add_symbol(0x8000, "start");
  ASSERT_TRUE(target.save_symbols(file.string()));
  EXPECT_TRUE(target.load_symbols(file.string(), told));
  EXPECT_EQ("Loaded 1 symbol from " + file.string(), told);
  std::filesystem::remove(file);
  g_symfile.clear();
}

// On a Plus the pens' colours are the ASIC's, whichever port set them.
TEST(GfxPalette, IsTheAsicsOnAPlus) {
  TestBridgeRom const rom({0xF3, 0x18, 0xFE});  // DI : JR $
  ASSERT_TRUE(rom.started());
  uint16_t rgb = 0;
  EXPECT_FALSE(gfx_read_plus_palette().plus);
  EXPECT_FALSE(gfx_read_plus_palette().colour(3, rgb));
  subcycle::Machine* const m = subcycle_bridge_machine();
  m->set_asic(true);
  asic_fast_io_write(m->asic(), 0x7FFF, 0x03, 0);         // pen 3
  asic_fast_io_write(m->asic(), 0x7FFF, 0x40 | 0x0C, 0);  // bright red
  GfxPlusPalette const colours = gfx_read_plus_palette();
  ASSERT_TRUE(colours.plus);
  ASSERT_TRUE(colours.colour(3, rgb));
  EXPECT_EQ(0xF00, rgb);
  EXPECT_FALSE(colours.colour(GfxPlusPalette::kEntries, rgb));
  unsigned int const saved_intensity = CPC.scr_intensity;
  CPC.scr_intensity = 10;
  uint32_t palette[16];
  gfx_get_palette_rgba(colours, palette, 16);
  CPC.scr_intensity = saved_intensity;
  EXPECT_EQ(0u, (palette[3] >> 8) & 0xFFFF);
  EXPECT_EQ(255u, palette[3] & 0xFF);
}

// A window that draws every frame must not read a running machine: the frame
// runner brings the copy.
TEST(GfxPalette, ARunningMachineBringsTheColoursBetweenFrames) {
  TestBridgeRom const rom({0xF3, 0x18, 0xFE});  // DI : JR $
  ASSERT_TRUE(rom.started());
  cpc_pause();
  Device const* const asic_dev = subcycle_bridge_machine()->asic();
  subcycle_bridge_machine()->set_asic(true);
  auto const set_pen_3 = [asic_dev](uint8_t ink) {
    asic_fast_io_write(asic_dev, 0x7FFF, 0x03, 0);
    asic_fast_io_write(asic_dev, 0x7FFF, 0x40 | ink, 0);
  };
  uint16_t rgb = 0;
  set_pen_3(0x0C);  // bright red
  EXPECT_TRUE(gfx_plus_palette_view().colour(3, rgb));
  EXPECT_EQ(0xF00, rgb) << "a stopped machine shows its colours at once";
  cpc_resume();
  set_pen_3(0x14);  // black
  EXPECT_TRUE(gfx_plus_palette_view().colour(3, rgb));
  EXPECT_EQ(0xF00, rgb);
  gfx_palette_service_frame();
  EXPECT_TRUE(gfx_plus_palette_view().colour(3, rgb));
  EXPECT_EQ(0x000, rgb);
}

// The ASIC window as well, and the inks both windows show on every model.
TEST(AsicView, ARunningMachineBringsItBetweenFrames) {
  TestBridgeRom const rom({0xF3, 0x18, 0xFE});  // DI : JR $
  ASSERT_TRUE(rom.started());
  cpc_pause();
  Device const* const asic_dev = subcycle_bridge_machine()->asic();
  subcycle_bridge_machine()->set_asic(true);
  t_GateArray const saved_ga = GateArray;
  asic_t const saved_asic = asic;
  AsicRegs regs{};
  asic_peek(asic_dev, &regs);
  bool const locked = regs.locked != 0;
  asic.locked = !locked;  // what a window that reads the shared view would see
  GateArray.ink_values[2] = 12;
  EXPECT_EQ(locked, asic_view().locked)
      << "a stopped machine shows its state at once";
  EXPECT_EQ(12, gfx_plus_palette_view().ink[2]);

  cpc_resume();
  asic.locked = !locked;
  GateArray.ink_values[2] = 20;
  EXPECT_EQ(locked, asic_view().locked);
  EXPECT_EQ(!locked, asic.locked) << "the UI thread refreshed the shared view";
  EXPECT_EQ(12, gfx_plus_palette_view().ink[2]);
  asic_view_service_frame();
  gfx_palette_service_frame();
  EXPECT_EQ(locked, asic.locked) << "the frame runner did not refresh it";
  EXPECT_EQ(20, gfx_plus_palette_view().ink[2]);
  asic = saved_asic;
  GateArray = saved_ga;
}

// The Video State and Audio State windows show a copy too.
TEST(ChipView, ARunningMachineBringsItBetweenFrames) {
  byte const saved_register = CRTC.registers[1];
  unsigned int const saved_mode = GateArray.scr_mode;
  cpc_pause();
  CRTC.registers[1] = 40;
  GateArray.scr_mode = 1;
  EXPECT_EQ(40, chip_view().crtc_registers[1])
      << "a stopped machine shows its state at once";
  EXPECT_EQ(1u, chip_view().screen_mode);

  cpc_resume();
  CRTC.registers[1] = 32;
  GateArray.scr_mode = 2;
  EXPECT_EQ(40, chip_view().crtc_registers[1])
      << "read while the frame runner may be writing it";
  chip_view_service_frame();
  EXPECT_EQ(32, chip_view().crtc_registers[1]);
  EXPECT_EQ(2u, chip_view().screen_mode);
  CRTC.registers[1] = saved_register;
  GateArray.scr_mode = saved_mode;
}

// Drawing the window leaves the shared view to the frame runner.
TEST_F(DevToolsRenderTest, TheAsicWindowDoesNotTouchARunningMachine) {
  TestBridgeRom const rom({0xF3, 0x18, 0xFE});  // DI : JR $
  ASSERT_TRUE(rom.started());
  dt_.toggle_window("asic");
  cpc_resume();
  asic_t const saved = asic;
  asic.lockSeqPos = 1234;
  gui_.frame([this] { dt_.render(); });
  EXPECT_EQ(1234, asic.lockSeqPos);
  asic = saved;
}

TEST_F(DevToolsRenderTest, AssembleWaitsForAnotherHolder) {
  g_asm_source.set("org &8000\nld a,&42\nld (&c000),a\nret\n");
  dt_.toggle_window("assembler");
  ASSERT_TRUE(hover_item(gui_, dt_, "Assembler##devtools", "Assemble"));
  ImGui::GetIO().AddMouseButtonEvent(0, true);
  gui_.frame([this] { dt_.render(); });

  std::vector<byte> const before = memory_image();
  OtherHolder other;
  ASSERT_TRUE(other.holding());
  ImGui::GetIO().AddMouseButtonEvent(0, false);  // a button fires on release
  gui_.frame([this] { dt_.render(); });
  EXPECT_TRUE(before == other.seen())
      << "the program was written while another holder had the machine alone";
  EXPECT_EQ(0x3E, z80_read_mem(0x8000)) << "the program was never written";
  EXPECT_EQ(0x42, z80_read_mem(0x8001));
  g_asm_source.set("");
}

// The register fields fill their columns, which leaves the columns without a
// width of their own; sharing the window out by that width divides zero by
// zero, and the result reaches ImGui's integer sizes.
TEST_F(DevToolsRenderTest, RegisterTablesHaveAFiniteWidthFromTheFirstFrame) {
  // The build uses -ffast-math: std::isnan() is always false, and a float
  // passed by value is assumed to be a number. Hence the bits, by reference.
  auto const finite = [](const float& value) {
    std::uint32_t bits = 0;
    memcpy(&bits, &value, sizeof(bits));
    return (bits & 0x7F800000u) != 0x7F800000u;
  };
  for (const auto& name : all_window_names()) dt_.toggle_window(name);
  int seen = 0;
  for (int frame = 0; frame < 4; frame++) {
    gui_.frame([this] { dt_.render(); });
    auto& tables = ImGui::GetCurrentContext()->Tables;
    for (int n = 0; n < tables.GetMapSize(); n++) {
      ImGuiTable const* const table = tables.TryGetMapData(n);
      if (table == nullptr) continue;
      seen++;
      EXPECT_TRUE(finite(table->ColumnsAutoFitWidth))
          << table->OuterWindow->Name << ", frame " << frame;
      for (int c = 0; c < table->ColumnsCount; c++)
        EXPECT_TRUE(finite(table->Columns[c].StretchWeight))
            << table->OuterWindow->Name << ", frame " << frame;
    }
  }
  EXPECT_GT(seen, 0);
}

// One rectangle for a run of equal pixels, and none for what is scrolled away.
TEST_F(DevToolsRenderTest, GraphicsFinderDrawsRunsOfPixelsThatAreInView) {
  t_GateArray const saved = GateArray;
  GateArray.ink_values[0] = 20;  // black
  GateArray.ink_values[1] = 11;  // white
  unsigned int const saved_intensity = CPC.scr_intensity;
  CPC.scr_intensity = 10;
  gfx_plus_palette_view();
  gfx_palette_service_frame();
  dt_.toggle_window("gfx_finder");
  dt_.navigate_to(0x4000, NavTarget::GFX);
  // How many more vertices a picture without two equal neighbours takes than
  // a plain one.
  auto const extra = [this] {
    memset(membank_write[1], 0x00, 0x100);
    int const plain = gui_.settled_frames([this] { dt_.render(); });
    memset(membank_write[1], 0xA0, 0x100);  // pens 1 0 1 0 in mode 1
    return gui_.settled_frames([this] { dt_.render(); }) - plain;
  };
  int const whole = extra();
  // 2 bytes by 16 rows: 8 pixels in a row that one rectangle could cover.
  EXPECT_EQ(16 * (8 - 1) * 4, whole);
  ImGuiWindow const* const win = ImGui::FindWindowByName("Graphics Finder");
  ASSERT_NE(nullptr, win);
  // Cut the window off in the middle of the picture.
  float const canvas_end = win->DC.CursorMaxPos.y - win->Pos.y;
  float height = canvas_end;
  int cut = whole;
  while (height > 60.0f && cut == whole) {
    height -= 20.0f;
    ImGui::SetWindowSize("Graphics Finder", ImVec2(500, height));
    cut = extra();
  }
  EXPECT_LT(cut, whole);
  GateArray = saved;
  CPC.scr_intensity = saved_intensity;
}

// The preview showed bare addresses where the file has labels.
TEST_F(DevToolsRenderTest, DisassemblyExportPreviewShowsTheLabels) {
  dt_.toggle_window("disasm_export");
  int const without = gui_.settled_frames([this] { dt_.render(); });
  g_symfile.addSymbol(z80.PC.w.l, "start_of_it_all");
  dt_.symtable_mark_dirty();
  // Long enough for the preview to look again.
  int const with = gui_.settled_frames([this] { dt_.render(); }, 30);
  EXPECT_GT(with, without);
}

// Format lines up columns and capitalises operations and registers. It must
// not change anything in quotes, which is the program's data.
TEST_F(DevToolsRenderTest, AssemblerFormatLeavesQuotedTextAlone) {
  struct Case {
    const char* typed;
    const char* formatted;
  };
  const Case cases[] = {
      {"  db \"press a key, i said\"",
       "                DB      \"press a key, i said\""},
      {"msg:    db \"vitamin c or b\",a",
       "msg             DB      \"vitamin c or b\",A"},
      {"db \"hello  world\",0", "                DB      \"hello  world\",0"},
      {"msg:db \"a b\"", "msg             DB      \"a b\""},
      {"  db\"hello a\"", "                DB      \"hello a\""},
      {"  db \"a ; b\" ; c", "                DB      \"a ; b\"         ; c"},
      {"  ld a,'a'", "                LD      A,'a'"},
      {"  ld a,';'", "                LD      A,';'"},
      {"  ld a,'b : ld c,e", "                LD      A,'b : ld C,E"},
      {"  db 'press a key'", "                DB      'press a key'"},
      {"  ex af,af' ; load a now",
       "                EX      AF,AF'          ; load a now"},
      {"loop ld a,b", "loop            LD      A,B"},
      {"  \"a b\"", "  \"a b\""},
      {"\"a b\"", "\"a b\""},
      {"ret", "                RET"},
      {"inc: ld a,b", "inc:            LD      A,B"},
      {"macro foo", "                MACRO   foo"},
      {"read ld a,b", "read            LD      A,B"},
      {"text ld a,b", "text            LD      A,B"},
      {"text: db 1", "text            DB      1"},
      {"text \"a b\"", "                TEXT    \"a b\""},
      {"msg: foo b", "msg:            FOO     B"},
      {".loop : ld a,b", ".loop           LD      A,B"},
      {"done:", "done:"},
      {"done : ; c", "done:                                   ; c"},
      {"done", "done"},
      {".done:", ".done"},
  };
  std::string typed;
  std::string want;
  for (const Case& c : cases) {
    typed += std::string(c.typed) + "\n";
    want += std::string(c.formatted) + "\n";
  }
  g_asm_source.set(typed);
  dt_.toggle_window("assembler");
  // Twice: formatted text must not change when formatted again.
  for (int pass = 0; pass < 2; ++pass) {
    ASSERT_TRUE(hover_item(gui_, dt_, "Assembler##devtools", "Format"));
    click(gui_, dt_);
    std::string got = g_asm_source.text();
    while (!got.empty() && got.back() == '\n') got.pop_back();
    EXPECT_EQ(want.substr(0, want.size() - 1), got) << "pass " << pass;
  }
  g_asm_source.set("");
}

// Record beside a frame that does not end: refused, not a torn snapshot.
TEST_F(DevToolsRenderTest, SessionRecordNeedsTheMachineHeld) {
  std::filesystem::path const ksr =
      std::filesystem::temp_directory_path() /
      ("koncepcja_dt_session-" + std::to_string(startup_manifest_self_pid()) +
       ".ksr");
  std::filesystem::remove(ksr);
  TestBridgeRom const rom({0xF3, 0x18, 0xFE});  // DI : JR $
  ASSERT_TRUE(rom.started());
  dt_.toggle_window("session_recording");
  ASSERT_TRUE(hover_item(gui_, dt_, "Session Recording", "##srpath"));
  click(gui_, dt_);
  ImGui::GetIO().AddInputCharactersUTF8(ksr.string().c_str());
  gui_.settled_frames([this] { dt_.render(); });
  ASSERT_TRUE(hover_item(gui_, dt_, "Session Recording", "Record"));
  {
    koncpc_test::StuckZ80Thread const stuck(30);
    click(gui_, dt_);
  }
  EXPECT_EQ(SessionState::IDLE, g_session.state());
  EXPECT_FALSE(std::filesystem::exists(ksr));

  click(gui_, dt_);
  EXPECT_EQ(SessionState::RECORDING, g_session.state());
  EXPECT_TRUE(std::filesystem::exists(ksr));
  EXPECT_TRUE(session_stop());
  std::filesystem::remove(ksr);
}

// -----------------------------------------------
// The DevTools data seam (beads-3sp.6) changes nothing in-process
// -----------------------------------------------

namespace {

// A fixed register file, so every number the Registers window prints, and
// with it the vertex count, is the same on every run.
void pin_registers() {
  z80.AF.w.l = 0x1234;
  z80.BC.w.l = 0x5678;
  z80.DE.w.l = 0x9ABC;
  z80.HL.w.l = 0xDEF0;
  z80.AFx.w.l = 0x1111;
  z80.BCx.w.l = 0x2222;
  z80.DEx.w.l = 0x3333;
  z80.HLx.w.l = 0x4444;
  z80.IX.w.l = 0x5555;
  z80.IY.w.l = 0x6666;
  z80.SP.w.l = 0x0010;
  z80.PC.w.l = 0x0002;
  z80.I = 0x77;
  z80.R = 0x08;
  z80.IFF1 = 1;
  z80.IFF2 = 0;
  z80.IM = 1;
  z80.HALT = 0;
  g_tstate_counter = 123456;
}

}  // namespace

// The vertices each core window draws for one fixed machine state, measured
// on master before the windows read through IDebugTarget. The local target
// makes the same calls, so the windows must draw exactly what they drew.
TEST_F(DevToolsRenderTest, CoreWindowsDrawWhatTheyDrewBeforeTheSeam) {
  populate_debug_state();
  pin_registers();
  PausedFlag const paused(true);
  struct Case {
    const char* window;
    int vertices;
  };
  const Case cases[] = {
      {"registers", 784},
      {"disassembly", 1252},
      {"memory_hex", 4156},
      {"stack", 960},
      // Measured on master before beads-3sp.7 moved them onto the target.
      {"breakpoints", 1054},
      {"symbols", 580},
  };
  for (const Case& c : cases) {
    DevToolsUI dt;
    dt.toggle_window(c.window);
    int const vtx = gui_.settled_frames([&dt] { dt.render(); }, 4);
    EXPECT_EQ(c.vertices, vtx) << c.window;
  }
}

// -----------------------------------------------
// The local IDebugTarget hands the windows this process's machine, value for
// value (beads-3sp.6)
// -----------------------------------------------

TEST_F(DevToolsRenderTest, LocalTargetReadsTheMachineOfThisProcess) {
  dbg::IDebugTarget& t = dbg::local_debug_target();
  pin_registers();
  EXPECT_EQ(&t.regs(), &z80) << "the register file is the z80 view itself";
  EXPECT_FALSE(t.may_lack_bytes());
  EXPECT_TRUE(t.has_local_state());
  EXPECT_TRUE(t.has_trace());
  EXPECT_FALSE(t.has_live_refresh());
  EXPECT_TRUE(t.can_edit_breakpoints());
  for (word const a : {word{0x0000}, word{0x0002}, TestRam::kRomShadowAddr,
                       word{0x4000}, word{0xC123}}) {
    EXPECT_EQ(t.read(dbg::View::kCpu, a), z80_read_mem(a)) << a;
    EXPECT_EQ(t.read(dbg::View::kCpuRam, a), z80_read_mem_via_write_bank(a))
        << a;
  }
  EXPECT_EQ(t.read(dbg::View::kCpu, TestRam::kRomShadowAddr),
            TestRam::kRomByte);
  EXPECT_EQ(t.read(dbg::View::kCpuRam, TestRam::kRomShadowAddr),
            TestRam::kRamByte);
  for (int slot = 0; slot < 4; ++slot) {
    EXPECT_EQ(t.slot_in_rom(slot), membank_read[slot] != membank_write[slot])
        << slot;
  }
  EXPECT_TRUE(t.slot_in_rom(0)) << "TestRam overlays a ROM on slot 0";
  std::uint64_t ts = 0;
  ASSERT_TRUE(t.tstates(ts));
  EXPECT_EQ(ts, g_tstate_counter);
  for (dword const a : {dword{0x0000}, dword{0x0002}, dword{0x0003}}) {
    DisassembledCode c1;
    DisassembledCode c2;
    std::vector<dword> e1;
    std::vector<dword> e2;
    DisassembledLine const mine = t.disassemble(a, c1, e1);
    DisassembledLine const theirs = disassemble_one(a, c2, e2);
    EXPECT_EQ(mine.instruction_, theirs.instruction_) << a;
    EXPECT_EQ(mine.Size(), theirs.Size()) << a;
  }
  z80_clear_breakpoints();
  std::uint64_t const g0 = t.breakpoint_generation();
  t.add_breakpoint(0x1234);
  EXPECT_NE(t.breakpoint_generation(), g0);
  std::vector<BreakpointSnapshot> bps;
  std::vector<WatchpointSnapshot> wps;
  std::vector<IOBreakpointSnapshot> iobps;
  t.breakpoint_snapshots(bps, wps, iobps);
  ASSERT_EQ(bps.size(), 1u);
  EXPECT_EQ(bps[0].address, 0x1234u);
  t.del_breakpoint(0x1234);
  t.breakpoint_snapshots(bps, wps, iobps);
  EXPECT_TRUE(bps.empty());
}

// A client may resume the core while the GUI is still drawing its stop.
// The draw must keep the bytes and registers it began with (beads-xl9c).
TEST(ThreadedDebugTarget, DrawKeepsThePublishedFrameAcrossResume) {
  LiveBoard const board;
  PausedFlag const paused(true);
  auto& t = dbg::threaded_debug_target();
  subcycle_bridge_sync_regs_view();
  t.set_pc(0x8000);
  ASSERT_TRUE(t.write(0x8000, 0x00));  // NOP
  t.begin_frame();
  ASSERT_TRUE(t.regs_editable());
  cpc_run();
  EXPECT_FALSE(t.regs_editable());
  t.set_pc(0x8123);
  ASSERT_TRUE(t.write(0x8000, 0xC9));  // RET
  EXPECT_EQ(t.regs().PC.w.l, 0x8000);
  EXPECT_EQ(t.read(dbg::View::kCpuRam, 0x8000), 0);
  DisassembledCode code;
  std::vector<dword> calls;
  EXPECT_EQ(t.disassemble(0x8000, code, calls).instruction_, "nop");
  t.begin_frame();  // request the next frame
  dbg::publish_local_debug_frame();
  ASSERT_TRUE(t.write(0x8000, 0xFF));
  t.begin_frame();
  EXPECT_EQ(t.regs().PC.w.l, 0x8123);
  EXPECT_EQ(t.read(dbg::View::kCpu, 0x8000), 0xC9);
  cpc_pause();
  t.begin_frame();
  EXPECT_EQ(t.read(dbg::View::kCpu, 0x8000), 0xFF);
}

TEST(ThreadedDebugTarget, AnEditOnlyUpdatesItsOwnFieldAtTheSameStop) {
  LiveBoard const board;
  PausedFlag const paused(true);
  auto& t = dbg::threaded_debug_target();
  subcycle_bridge_sync_regs_view();
  t.begin_frame();
  ASSERT_TRUE(t.regs_editable());
  t.set_pc(0x7000);  // another writer after the snapshot
  t.regs().HL.w.l = 0xBEEF;
  t.commit_regs();
  EXPECT_EQ(subcycle_bridge_machine()->regs().hl, 0xBEEF);
  EXPECT_EQ(subcycle_bridge_machine()->regs().pc, 0x7000);
  cpc_run();
  cpc_pause();
  t.regs().HL.w.l = 0xCAFE;
  t.commit_regs();
  EXPECT_EQ(subcycle_bridge_machine()->regs().hl, 0xBEEF);
}

TEST(ThreadedDebugTarget, TogglingCarryKeepsANewerAccumulator) {
  LiveBoard const board;
  PausedFlag const paused(true);
  auto& t = dbg::threaded_debug_target();
  subcycle_bridge_sync_regs_view();
  t.begin_frame();
  ASSERT_TRUE(t.regs_editable());
  byte const newer = t.regs().AF.b.h ^ 0xFF;
  z80.AF.b.h = newer;  // IPC reg set A between the draw and the commit
  subcycle_bridge_regs_to_machine();
  t.regs().AF.b.l ^= 1;
  t.commit_regs();
  EXPECT_EQ(subcycle_bridge_machine()->regs().af,
            (newer << 8) | t.regs().AF.b.l);
}

TEST(LocalDebugTargetWrites, EditsLandOnTheMachine) {
  LiveBoard const board;
  subcycle::Machine* m = subcycle_bridge_machine();
  ASSERT_NE(nullptr, m);
  PausedFlag const paused(true);
  dbg::IDebugTarget& t = dbg::local_debug_target();
  subcycle_bridge_sync_regs_view();
  t.regs().HL.w.l = 0xBEEF;
  t.commit_regs();
  EXPECT_EQ(m->regs().hl, 0xBEEF);
  t.set_pc(0x4321);
  EXPECT_EQ(m->regs().pc, 0x4321);
  EXPECT_TRUE(t.write(0x8000, 0x5A));
  EXPECT_EQ(z80_read_mem(0x8000), 0x5A);
  EXPECT_EQ(t.read(dbg::View::kCpuRam, 0x8000), 0x5A);
}

// The Disassembly gutter adds and removes a breakpoint through the target,
// on the machine of this process (z80's list).
// An instruction, or a data area's line, that runs across PC used to hide the
// one at PC: there was no line there to mark or to scroll to.
TEST_F(DevToolsRenderTest, DisassemblyAlwaysHasALineAtThePc) {
  gui_.frame([this] { dt_.render(); });
  g_data_areas.clear_all();
  // LD BC,&3E01: the &3E is where PC is, so decoding from before it swallows
  // the LD A,&10 there.
  word const pc = 0x8001;
  membank_write[2][0] = 0x01;
  membank_write[2][1] = 0x3E;
  membank_write[2][2] = 0x10;
  auto const line_at = [this](word at) {
    for (const auto& line : dt_.disassembly_lines(at, 48))
      if (line.addr == at) return line.text;
    return std::string("no line");
  };
  EXPECT_EQ("ld a,$10", line_at(pc));
  g_data_areas.mark(0x7FFD, 0x8000, DataType::BYTES);
  EXPECT_EQ("ld a,$10", line_at(pc));
  g_data_areas.mark(0x7FF8, 0x8010, DataType::TEXT);
  auto const lines = dt_.disassembly_lines(pc, 48);
  EXPECT_TRUE(std::any_of(lines.begin(), lines.end(),
                          [pc](const auto& line) { return line.addr == pc; }));
  g_data_areas.clear_all();
}

// The cache keeps what PC ran over; code written there since shows as it is.
TEST_F(DevToolsRenderTest, DisassemblyFollowsCodeThatChanged) {
  z80.PC.w.l = 0x8000;
  membank_write[2][0] = 0x3E;
  membank_write[2][1] = 0x10;
  dt_.toggle_window("disassembly");
  gui_.settled_frames([this] { dt_.render(); });
  auto const at_pc = [this] {
    for (const auto& line : dt_.disassembly_lines(0x8000, 48))
      if (line.addr == 0x8000) return line.text;
    return std::string("no line");
  };
  EXPECT_EQ("ld a,$10", at_pc());
  z80.PC.w.l = 0x9000;  // moved on, the line stays in view
  gui_.settled_frames([this] { dt_.render(); });
  membank_write[2][1] = 0x20;
  EXPECT_EQ("ld a,$20", at_pc());
  membank_write[2][0] = 0xC9;
  EXPECT_EQ("ret", at_pc());
}

TEST_F(DevToolsRenderTest, DisassemblyScrollsOnThroughMemory) {
  z80.PC.w.l = 0x8000;
  dt_.toggle_window("disassembly");
  gui_.settled_frames([this] { dt_.render(); });
  ImGuiWindow* const win = ImGui::FindWindowByName("Disassembly");
  ASSERT_NE(win, nullptr);
  ImGui::GetIO().AddMousePosEvent(win->Pos.x + (win->Size.x * 0.5f),
                                  win->Pos.y + (win->Size.y * 0.7f));
  auto const wheel = [this](float dy, int times) {
    for (int i = 0; i < times; i++) {
      ImGui::GetIO().AddMouseWheelEvent(0, dy);
      gui_.frame([this] { dt_.render(); });
      gui_.frame([this] { dt_.render(); });
    }
  };
  EXPECT_EQ(0x8000, dt_.disassembly_anchor());
  wheel(-1, 100);
  word const down = dt_.disassembly_anchor();
  EXPECT_GT(down, 0x8080);
  EXPECT_LT(down, 0xA000);
  wheel(1, 200);
  EXPECT_LT(dt_.disassembly_anchor(), 0x8000);
  EXPECT_GT(dt_.disassembly_anchor(), 0x4000);

  dt_.navigate_disassembly(0x8000);
  gui_.settled_frames([this] { dt_.render(); });
  EXPECT_EQ(0x8000, dt_.disassembly_anchor());
  for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
    if (std::string(w->Name).find("##disasm_scroll") != std::string::npos)
      ImGui::FocusWindow(w);
  gui_.settled_frames([this] { dt_.render(); });
  auto const key = [this](ImGuiKey k) {
    for (bool const down_now : {true, false}) {
      ImGui::GetIO().AddKeyEvent(k, down_now);
      gui_.frame([this] { dt_.render(); });
    }
    gui_.settled_frames([this] { dt_.render(); });
  };
  key(ImGuiKey_PageDown);
  word const paged = dt_.disassembly_anchor();
  EXPECT_GT(paged, 0x8000);
  key(ImGuiKey_PageUp);
  EXPECT_LT(dt_.disassembly_anchor(), paged);
}

TEST_F(DevToolsRenderTest, DisassemblyGutterTogglesALocalBreakpoint) {
  z80_clear_breakpoints();
  pin_registers();
  dt_.toggle_window("disassembly");
  gui_.settled_frames([this] { dt_.render(); });
  ImGuiWindow* win = ImGui::FindWindowByName("Disassembly");
  ASSERT_NE(win, nullptr);
  auto click = [this](float x, float y) {
    ImGui::GetIO().AddMousePosEvent(x, y);
    gui_.frame([this] { dt_.render(); });
    ImGui::GetIO().AddMouseButtonEvent(0, true);
    gui_.frame([this] { dt_.render(); });
    ImGui::GetIO().AddMouseButtonEvent(0, false);
    gui_.frame([this] { dt_.render(); });
  };
  // Down the gutter column until a click lands on a line's gutter.
  // The window's padding, the child's, then the middle of the gutter.
  float const x = win->WorkRect.Min.x + ImGui::GetStyle().WindowPadding.x +
                  (ImGui::GetFrameHeight() * 0.5f);
  float hit_y = -1;
  for (float y = win->InnerRect.Min.y + 40; y < win->InnerRect.Max.y - 4;
       y += 4) {
    click(x, y);
    if (!z80_breakpoints_snapshot().empty()) {
      hit_y = y;
      break;
    }
  }
  ASSERT_GE(hit_y, 0.0f) << "no click on the gutter added a breakpoint "
                         << win->InnerRect.Min.x << "," << win->InnerRect.Min.y
                         << " " << win->InnerRect.Max.x << ","
                         << win->InnerRect.Max.y;
  ASSERT_EQ(z80_breakpoints_snapshot().size(), 1u);
  click(x, hit_y);
  EXPECT_TRUE(z80_breakpoints_snapshot().empty())
      << "a second click on the same gutter did not remove it";
}
