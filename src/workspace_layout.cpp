#include "workspace_layout.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "devtools_ui.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_ui.h"
#include "koncepcja.h"
#include "video_host.h"

extern t_CPC CPC;

// Persistent dockspace ID
namespace {
const ImGuiID DOCKSPACE_ID = ImHashStr("KonCePCjaDockSpace");
}  // namespace

// Track whether we need to apply a preset on next render
namespace {
bool s_need_initial_preset = true;
}  // namespace

void workspace_request_initial_preset() { s_need_initial_preset = true; }

// ─────────────────────────────────────────────────
// Dockspace host window
// ─────────────────────────────────────────────────

void workspace_render_dockspace() {
  if (CPC.workspace_layout != t_CPC::WorkspaceLayoutMode::Docked) return;

  // Auto-apply Debug preset when entering docked mode
  if (s_need_initial_preset) {
    workspace_apply_preset(WorkspacePreset::Debug);
    s_need_initial_preset = false;
  }

  ImGuiViewport const* vp = ImGui::GetMainViewport();

  // Get topbar/bottombar height to offset below/above them
  int const topbar_h = video_get_topbar_height();
  int const bottombar_h = video_get_bottombar_height();
  ImVec2 const pos(vp->Pos.x, vp->Pos.y + topbar_h);
  ImVec2 const size(vp->Size.x, vp->Size.y - topbar_h - bottombar_h);

  ImGui::SetNextWindowPos(pos);
  ImGui::SetNextWindowSize(size);
  ImGui::SetNextWindowViewport(vp->ID);

  ImGuiWindowFlags const flags =
      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
      ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
      ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus |
      ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoDocking;

  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));

  ImGui::Begin("##DockSpaceHost", nullptr, flags);
  ImGui::PopStyleVar(3);

  ImGui::DockSpace(DOCKSPACE_ID, ImVec2(0.0f, 0.0f),
                   ImGuiDockNodeFlags_PassthruCentralNode);

  ImGui::End();
}

// ─────────────────────────────────────────────────
// CPC Screen window (docked mode)
// ─────────────────────────────────────────────────

void workspace_render_cpc_screen() {
  int tex_w, tex_h;
  video_get_cpc_size(tex_w, tex_h);
  workspace_render_cpc_picture(video_get_cpc_texture(), tex_w, tex_h);
}

void workspace_render_cpc_picture(uintptr_t texture, int tex_w, int tex_h) {
  imgui_state.docked_picture = {};
  imgui_state.docked_picture_hovered = false;
  if (CPC.workspace_layout != t_CPC::WorkspaceLayoutMode::Docked) return;

  ImTextureID const tex = static_cast<ImTextureID>(texture);
  if (!tex || tex_w <= 0 || tex_h <= 0) return;

  // Focus CPC Screen when requested (e.g. after app switch)
  if (imgui_state.request_cpc_screen_focus) {
    ImGui::SetNextWindowFocus();
    imgui_state.request_cpc_screen_focus = false;
  }

  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  bool open = true;
  if (ImGui::Begin(
          "CPC Screen", &open,
          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
    // Track focus for keyboard routing — emulator receives keyboard only
    // when CPC Screen is the active/focused window in the dockspace.
    imgui_state.cpc_screen_focused = ImGui::IsWindowFocused();
    ImVec2 const avail = ImGui::GetContentRegionAvail();

    // CPC aspect ratio
    float const src_aspect =
        static_cast<float>(tex_w) / static_cast<float>(tex_h);

    float draw_w, draw_h;
    if (CPC.cpc_screen_scale == t_CPC::ScreenScale::Fit) {
      // Fit: scale to fill available space preserving aspect ratio
      float const dst_aspect = avail.x / avail.y;
      if (dst_aspect > src_aspect) {
        draw_h = avail.y;
        draw_w = draw_h * src_aspect;
      } else {
        draw_w = avail.x;
        draw_h = draw_w / src_aspect;
      }
    } else {
      // Fixed 1x/2x/3x
      int const scale = static_cast<int>(CPC.cpc_screen_scale);
      draw_w = static_cast<float>(tex_w * scale);
      draw_h = static_cast<float>(tex_h * scale);
    }

    // Center in available space
    float offset_x = (avail.x - draw_w) * 0.5f;
    float offset_y = (avail.y - draw_h) * 0.5f;
    offset_x = std::max(offset_x, 0.0f);
    offset_y = std::max(offset_y, 0.0f);

    // Black background behind the image (for letterboxing)
    ImVec2 const p0 = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddRectFilled(
        p0, ImVec2(p0.x + avail.x, p0.y + avail.y), IM_COL32(0, 0, 0, 255));

    ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPos().x + offset_x,
                               ImGui::GetCursorPos().y + offset_y));
    ImGui::Image(tex, ImVec2(draw_w, draw_h));

    // The light gun aims at the picture where it is drawn, which may be in a
    // window of its own.
    ImGuiViewport const* shown_in = ImGui::GetWindowViewport();
    ImVec2 const drawn = ImGui::GetItemRectMin();
    imgui_state.docked_picture = {
        drawn.x - shown_in->Pos.x, drawn.y - shown_in->Pos.y, draw_w, draw_h,
        static_cast<uint32_t>(
            reinterpret_cast<uintptr_t>(shown_in->PlatformHandle))};
    // Holding the button makes the window the active item; the gun still aims.
    imgui_state.docked_picture_hovered =
        ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);

    // Focus indicator: green border when keyboard routes to CPC
    if (imgui_state.cpc_screen_focused) {
      ImVec2 const wmin = ImGui::GetWindowPos();
      ImVec2 const wmax(wmin.x + ImGui::GetWindowSize().x,
                        wmin.y + ImGui::GetWindowSize().y);
      ImGui::GetWindowDrawList()->AddRect(wmin, wmax, IM_COL32(0, 200, 80, 120),
                                          0, 0, 2.0f);
    } else {
      // "Click to focus" hint at bottom center
      const char* hint = "Click to send keyboard to CPC";
      ImVec2 const tsize = ImGui::CalcTextSize(hint);
      ImVec2 const hpos(p0.x + ((avail.x - tsize.x) * 0.5f),
                        p0.y + avail.y - tsize.y - 4.0f);
      ImGui::GetWindowDrawList()->AddText(hpos, IM_COL32(255, 255, 255, 60),
                                          hint);
    }

    // Right-click context menu for scale mode
    if (ImGui::BeginPopupContextWindow("##CPCScreenCtx")) {
      ImGui::TextUnformatted("Scale Mode");
      ImGui::Separator();
      if (ImGui::RadioButton("Fit",
                             CPC.cpc_screen_scale == t_CPC::ScreenScale::Fit))
        CPC.cpc_screen_scale = t_CPC::ScreenScale::Fit;
      if (ImGui::RadioButton("1x",
                             CPC.cpc_screen_scale == t_CPC::ScreenScale::X1))
        CPC.cpc_screen_scale = t_CPC::ScreenScale::X1;
      if (ImGui::RadioButton("2x",
                             CPC.cpc_screen_scale == t_CPC::ScreenScale::X2))
        CPC.cpc_screen_scale = t_CPC::ScreenScale::X2;
      if (ImGui::RadioButton("3x",
                             CPC.cpc_screen_scale == t_CPC::ScreenScale::X3))
        CPC.cpc_screen_scale = t_CPC::ScreenScale::X3;
      ImGui::EndPopup();
    }
  } else {
    imgui_state.cpc_screen_focused = false;
  }
  ImGui::End();
  ImGui::PopStyleVar();

  // If user closed the CPC Screen window, switch back to classic mode
  if (!open) {
    CPC.workspace_layout = t_CPC::WorkspaceLayoutMode::Classic;
  }
}

// ─────────────────────────────────────────────────
// Preset layouts via DockBuilder
// ─────────────────────────────────────────────────

// Helper: ensure a DevToolsUI window is open by name
namespace {
void ensure_window_open(const char* name) {
  if (!g_devtools_ui.is_window_open(name)) {
    g_devtools_ui.toggle_window(name);
  }
}
}  // namespace

// Helper: close a DevToolsUI window by name (if open)
namespace {
void ensure_window_closed(const char* name) {
  if (g_devtools_ui.is_window_open(name)) {
    g_devtools_ui.toggle_window(name);
  }
}
}  // namespace

void workspace_apply_preset(WorkspacePreset preset) {
  // Clear existing dockspace layout
  ImGui::DockBuilderRemoveNode(DOCKSPACE_ID);
  ImGui::DockBuilderAddNode(DOCKSPACE_ID, ImGuiDockNodeFlags_DockSpace);

  // Size the dockspace to match the main viewport (minus topbar/bottombar)
  ImGuiViewport const* vp = ImGui::GetMainViewport();
  int const topbar_h = video_get_topbar_height();
  int const bottombar_h = video_get_bottombar_height();
  ImGui::DockBuilderSetNodeSize(
      DOCKSPACE_ID, ImVec2(vp->Size.x, vp->Size.y - topbar_h - bottombar_h));
  ImGui::DockBuilderSetNodePos(DOCKSPACE_ID,
                               ImVec2(vp->Pos.x, vp->Pos.y + topbar_h));

  ImGuiID center = DOCKSPACE_ID;
  ImGuiID left, right, bottom;

  switch (preset) {
    case WorkspacePreset::Debug: {
      // Layout: CPC Screen (center) | right panel (registers top, disasm+stack
      // bottom) Bottom strip for memory hex
      ImGuiID right_top, right_bottom;
      ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.38f, &right,
                                  &center);
      ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.28f, &bottom,
                                  &center);
      ImGui::DockBuilderSplitNode(right, ImGuiDir_Down, 0.55f, &right_bottom,
                                  &right_top);

      ImGui::DockBuilderDockWindow("CPC Screen", center);

      ImGui::DockBuilderDockWindow("Registers", right_top);

      ImGui::DockBuilderDockWindow("Disassembly", right_bottom);
      ImGui::DockBuilderDockWindow("Stack", right_bottom);

      ImGui::DockBuilderDockWindow("Memory Hex", bottom);
      ImGui::DockBuilderDockWindow("Breakpoints & Watchpoints & IO###BPWindow",
                                   bottom);

      // Open the core debugging window set — same list the F12 auto-open path
      // uses, so the two can't drift (beads-igq).
      g_devtools_ui.open_core_debug_windows();
      break;
    }

    case WorkspacePreset::IDE:
      // Split: left 20% | center | right 25%
      ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.20f, &left, &center);
      ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.25f, &right,
                                  &center);

      ImGui::DockBuilderDockWindow("CPC Screen", center);

      ImGui::DockBuilderDockWindow("Disassembly", left);

      ImGui::DockBuilderDockWindow("Symbols (0)###SymbolTable", right);
      ImGui::DockBuilderDockWindow("Breakpoints & Watchpoints & IO###BPWindow",
                                   right);

      ensure_window_open("disassembly");
      ensure_window_open("symbols");
      ensure_window_open("breakpoints");
      break;

    case WorkspacePreset::Hardware:
      // Split: center | right 30%, bottom 30%
      ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.30f, &right,
                                  &center);
      ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.30f, &bottom,
                                  &center);

      ImGui::DockBuilderDockWindow("CPC Screen", center);

      ImGui::DockBuilderDockWindow("Video State", right);
      ImGui::DockBuilderDockWindow("Audio State", right);
      ImGui::DockBuilderDockWindow("ASIC Registers", right);

      ImGui::DockBuilderDockWindow("Disc Tools", bottom);
      ImGui::DockBuilderDockWindow("Silicon Disc", bottom);

      ensure_window_open("video_state");
      ensure_window_open("audio_state");
      ensure_window_open("asic");
      ensure_window_open("disc_tools");
      ensure_window_open("silicon_disc");
      break;
  }

  // Ensure DevTools toolbar is visible so windowed panels render
  imgui_state.show_devtools = true;

  ImGui::DockBuilderFinish(DOCKSPACE_ID);
}

// ─────────────────────────────────────────────────
// Custom layout save/load/delete
// ─────────────────────────────────────────────────

// Layouts directory: same parent as imgui.ini + "/layouts/"
namespace {
std::filesystem::path layouts_dir() {
  static std::filesystem::path dir;
  if (dir.empty()) {
    std::string const cfg = koncpc_config_sidecar_file();
    if (!cfg.empty()) {
      dir = std::filesystem::path(cfg).parent_path() / "layouts";
    }
  }
  return dir;
}
}  // namespace

// Cached layout list — invalidated on save/delete
namespace {
std::vector<std::string> s_layout_cache;
}  // namespace
namespace {
bool s_layout_cache_dirty = true;
}  // namespace

// external API consumed by other translation units/tests; internal linkage
// would break the link.
// NOLINTNEXTLINE(misc-use-internal-linkage)
std::vector<std::string> workspace_list_layouts() {
  if (!s_layout_cache_dirty) return s_layout_cache;

  s_layout_cache.clear();
  auto dir = layouts_dir();
  if (dir.empty() || !std::filesystem::is_directory(dir)) {
    s_layout_cache_dirty = false;
    return s_layout_cache;
  }

  for (auto& entry : std::filesystem::directory_iterator(dir)) {
    if (entry.is_regular_file() && entry.path().extension() == ".ini") {
      s_layout_cache.push_back(entry.path().stem().string());
    }
  }
  std::sort(s_layout_cache.begin(), s_layout_cache.end());
  s_layout_cache_dirty = false;
  return s_layout_cache;
}

bool workspace_save_layout(const std::string& name) {
  auto dir = layouts_dir();
  if (dir.empty()) return false;

  std::filesystem::create_directories(dir);

  // Snapshot full ImGui ini state
  //
  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  size_t ini_size = 0;
  const char* ini_data = ImGui::SaveIniSettingsToMemory(&ini_size);
  if (!ini_data || ini_size == 0) return false;

  // Build our custom section
  std::ostringstream extra;
  extra << "\n[KonCePCja]\n";
  extra << "show_devtools=" << (imgui_state.show_devtools ? 1 : 0) << "\n";
  extra << "workspace_layout=" << static_cast<int>(CPC.workspace_layout)
        << "\n";
  extra << "cpc_screen_scale=" << static_cast<int>(CPC.cpc_screen_scale)
        << "\n";

  // Record which DevToolsUI windows are open
  int count = 0;
  const char* const* keys = DevToolsUI::all_window_keys(&count);
  extra << "windows=";
  bool first = true;
  for (int i = 0; i < count; i++) {
    if (g_devtools_ui.is_window_open(keys[i])) {
      if (!first) extra << ",";
      extra << keys[i];
      first = false;
    }
  }
  extra << "\n";

  // Write to file
  auto path = dir / (name + ".ini");
  std::ofstream out(path, std::ios::binary);
  if (!out) return false;
  out.write(ini_data, ini_size);
  out << extra.str();
  out.close();

  s_layout_cache_dirty = true;
  return true;
}

bool workspace_load_layout(const std::string& name) {
  auto dir = layouts_dir();
  if (dir.empty()) return false;

  auto path = dir / (name + ".ini");
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in) return false;

  auto size = in.tellg();
  if (size <= 0) return false;
  in.seekg(0);
  std::string data(static_cast<size_t>(size), '\0');
  in.read(data.data(), size);
  in.close();

  // Parse our [KonCePCja] section
  bool restore_devtools = true;
  int restore_workspace = -1;
  int restore_scale = -1;
  std::vector<std::string> open_windows;

  auto section_pos = data.find("\n[KonCePCja]");
  if (section_pos != std::string::npos) {
    std::istringstream ss(data.substr(section_pos));
    // clang-tidy FP — variable is mutated
    // (out-param/compound-assign/loop/reference)
    // NOLINTNEXTLINE(misc-const-correctness)
    std::string line;
    while (std::getline(ss, line)) {
      if (line.rfind("show_devtools=", 0) == 0) {
        restore_devtools = (line.substr(14) != "0");
      } else if (line.rfind("workspace_layout=", 0) == 0) {
        try {
          restore_workspace = std::stoi(line.substr(17));
        } catch (const std::exception&) {
        }
      } else if (line.rfind("cpc_screen_scale=", 0) == 0) {
        try {
          restore_scale = std::stoi(line.substr(17));
        } catch (const std::exception&) {
        }
      } else if (line.rfind("windows=", 0) == 0) {
        std::string const wlist = line.substr(8);
        std::istringstream ws(wlist);
        std::string w;
        while (std::getline(ws, w, ',')) {
          if (!w.empty()) open_windows.push_back(w);
        }
      }
    }
  }

  // Close all DevToolsUI windows first
  int count = 0;
  const char* const* keys = DevToolsUI::all_window_keys(&count);
  for (int i = 0; i < count; i++) {
    ensure_window_closed(keys[i]);
  }

  // Restore ImGui ini state (dock tree, window positions)
  ImGui::LoadIniSettingsFromMemory(data.c_str(), data.size());

  // Restore our metadata
  imgui_state.show_devtools = restore_devtools;
  if (restore_workspace >= 0)
    CPC.workspace_layout = (restore_workspace == 1)
                               ? t_CPC::WorkspaceLayoutMode::Docked
                               : t_CPC::WorkspaceLayoutMode::Classic;
  if (restore_scale >= 0 && restore_scale <= 3)
    CPC.cpc_screen_scale = static_cast<t_CPC::ScreenScale>(restore_scale);

  // Open the windows that were saved
  for (auto& w : open_windows) {
    ensure_window_open(w.c_str());
  }

  return true;
}

bool workspace_delete_layout(const std::string& name) {
  auto dir = layouts_dir();
  if (dir.empty()) return false;

  auto path = dir / (name + ".ini");
  bool const ok = std::filesystem::remove(path);
  s_layout_cache_dirty = true;
  return ok;
}
