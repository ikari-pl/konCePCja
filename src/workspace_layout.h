#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "koncepcja.h"

enum class WorkspacePreset : std::uint8_t { Debug, IDE, Hardware };

// Render the fullscreen dockspace host window (call before other windows).
// Only active when CPC.workspace_layout == 1.
void workspace_render_dockspace();

// Render the CPC Screen as a dockable ImGui window.
// Only active when CPC.workspace_layout == 1.
void workspace_render_cpc_screen();
// The same with the picture given (an ImTextureID and its size in pixels).
void workspace_render_cpc_picture(uintptr_t texture, int tex_w, int tex_h);

// The size the docked CPC Screen draws the picture at in a space of `avail_w` x
// `avail_h`: whole multiples of 768x540, or the largest that fits, whatever
// size the video plugin's texture has. `crt_aspect`: 4:3 (768x576).
void workspace_picture_size(t_CPC::ScreenScale scale, bool crt_aspect,
                            float avail_w, float avail_h, float& w, float& h);

// Apply a preset layout using DockBuilder.
// Resets dockspace splits and docks windows by title.
void workspace_apply_preset(WorkspacePreset preset);

// Request that the dockspace applies the default preset on next render
// (used when switching from classic to docked mode).
void workspace_request_initial_preset();

// Save current window arrangement as a named layout.
bool workspace_save_layout(const std::string& name);

// Load a previously saved layout by name.
bool workspace_load_layout(const std::string& name);

// Delete a saved layout by name.
bool workspace_delete_layout(const std::string& name);

// Return sorted list of saved layout names (stems only, no extension).
std::vector<std::string> workspace_list_layouts();
