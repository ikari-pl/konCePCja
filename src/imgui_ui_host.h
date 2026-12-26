// ImGuiUiHost — concrete IUiHost implementation backed by Dear ImGui
// and the SDL3 platform backend.  Compiled only in MODERN_UI builds.
//
// A thin wrapper around the functions of imgui_ui.cpp and the ImGui back
// ends, so the main loop never calls ImGui itself. install_imgui_ui_host()
// puts it in place of NullUiHost at startup.

#pragma once

#include <string>

#include "iui_host.h"

class ImGuiUiHost final : public IUiHost {
 public:
  void process_event(const SDL_Event& ev) override;
  bool wants_capture_keyboard() const override;
  bool wants_capture_mouse() const override;
  bool any_keyboard_ui_active() const override;
  bool debugger_takes_key(const SDL_Event& ev) const override;
  void toast(UiToastLevel level, const std::string& message) override;
  int topbar_height() const override;
  void set_display_scale(float scale) override;

  bool has_debugger_ui() const override { return true; }
  void set_debugger_visible(bool visible) override;
  bool set_debugger_window_open(const std::string& name, bool open) override;
  void debugger_memory_changed() override;
  void debugger_symbols_changed() override;

  bool fullscreen_request_pending() const override;
  void request_fullscreen(unsigned scr_window) override;
  void settings_baseline_set_kbd_layout(const std::string& name) override;
  void settings_baseline_set_scr_window(unsigned scr_window) override;
  void settings_baseline_set(SettingsNumber which, int value) override;
  void settings_baseline_set_profile(const NamedSettings& named) override;
  void settings_machine_rebuilt() override;

  void toggle_command_palette() override;
  void request_file_dialog(FileDialogAction action) override;
  void release_video_textures() override;
  void await_background_work() override;

  bool gpu_attach(SDL_Window* window, bool viewports,
                  float display_scale) override;
  void gpu_prepare_frame(SDL_GPUCommandBuffer* cmd) override;
  void gpu_draw(SDL_GPUCommandBuffer* cmd, SDL_GPURenderPass* pass) override;
  void render_detached_windows() override;
  void gpu_detach() override;

  bool renderer_attach(SDL_Window* window, SDL_Renderer* renderer,
                       float display_scale) override;
  bool renderer_prepare_frame(SDL_Texture* background,
                              const SDL_FRect& dst) override;
  void renderer_draw(SDL_Renderer* renderer) override;
  void renderer_detach() override;

 private:
  void follow_text_size();

  float display_scale_ = 1.0F;
  unsigned text_size_ = 100;  // CPC.ui_text_size as last applied
};

// Install the ImGuiUiHost as the process-wide IUiHost.  Call once, early in
// koncpc_main(), before any ui_host() use.  Idempotent.
//
// koncepcja_lib is a STATIC library, and a linker pulls a member object out
// of one only to resolve a referenced symbol.  koncpc_main() calling this by
// name is what keeps imgui_ui_host.obj in the link, and therefore what makes
// ui_host() return this host on MSVC.
void install_imgui_ui_host();
