#include "command_palette.h"

#include <algorithm>
#include <cstring>
#include <string>

#include "imgui.h"
#include "imgui_ui.h"
#include "search_engine.h"

CommandPalette g_command_palette;

void CommandPalette::open() {
  open_ = true;
  focus_input_ = true;
  selected_index_ = 0;
  std::memset(input_buf_, 0, sizeof(input_buf_));
  std::memset(ipc_input_buf_, 0, sizeof(ipc_input_buf_));
  ipc_history_pos_ = -1;
}

void CommandPalette::close() { open_ = false; }

bool CommandPalette::is_open() const { return open_; }

void CommandPalette::toggle() {
  if (open_)
    close();
  else
    open();
}

void CommandPalette::register_command(const std::string& name,
                                      const std::string& description,
                                      const std::string& shortcut,
                                      std::function<void()> action) {
  commands_.push_back({name, description, shortcut, std::move(action), {}, {}});
}

void CommandPalette::register_command(const std::string& name,
                                      const std::string& description,
                                      const std::string& shortcut,
                                      std::function<void()> action,
                                      std::function<bool()> enabled,
                                      const std::string& disabled_note) {
  commands_.push_back({
      name,
      description,
      shortcut,
      std::move(action),
      std::move(enabled),
      disabled_note,
  });
}

bool CommandPalette::run(const CommandEntry& entry) {
  if (!entry.available()) return false;
  // A copy: the action may re-register commands and invalidate `entry`.
  auto const action = entry.action;
  close();
  if (action) action();
  return true;
}

void CommandPalette::clear_commands() { commands_.clear(); }

std::vector<const CommandEntry*> CommandPalette::filter_commands(
    const std::string& query) const {
  std::vector<std::pair<int, const CommandEntry*>> scored;
  for (const auto& cmd : commands_) {
    int const name_score = search_detail::fuzzy_score(query, cmd.name);
    int const desc_score = search_detail::fuzzy_score(query, cmd.description);
    int const best = std::max(name_score, desc_score);
    if (best > 0) {
      scored.emplace_back(best, &cmd);
    }
  }
  std::sort(scored.begin(), scored.end(),
            [](const auto& a, const auto& b) { return a.first > b.first; });

  std::vector<const CommandEntry*> result;
  result.reserve(scored.size());
  for (const auto& s : scored) {
    result.push_back(s.second);
  }
  return result;
}

void CommandPalette::set_ipc_handler(IpcHandler handler) {
  ipc_handler_ = std::move(handler);
}

std::string CommandPalette::execute_ipc(const std::string& command) const {
  if (ipc_handler_) return ipc_handler_(command);
  return "ERR no IPC handler\n";
}

int CommandPalette::on_search_arrow(ImGuiInputTextCallbackData* data) {
  auto* self = static_cast<CommandPalette*>(data->UserData);
  self->selection_step_ = data->EventKey == ImGuiKey_UpArrow ? -1 : 1;
  return 0;
}

int CommandPalette::on_ipc_arrow(ImGuiInputTextCallbackData* data) {
  auto* self = static_cast<CommandPalette*>(data->UserData);
  if (self->ipc_history_.empty()) return 0;
  int const last = static_cast<int>(self->ipc_history_.size()) - 1;
  int& pos = self->ipc_history_pos_;
  if (data->EventKey == ImGuiKey_UpArrow) {
    pos = pos < 0 ? last : std::max(pos - 1, 0);
  } else {
    pos = (pos >= 0 && pos < last) ? pos + 1 : -1;
  }
  data->DeleteChars(0, data->BufTextLen);
  if (pos >= 0) {
    data->InsertChars(0, self->ipc_history_[static_cast<size_t>(pos)].c_str());
  }
  return 0;
}

void CommandPalette::render() {
  if (!open_) return;

  // The main window, not the desktop: with viewports on, ImGui positions are
  // desktop coordinates.
  ImGuiViewport* const viewport = ImGui::GetMainViewport();
  ImVec2 const origin = viewport->Pos;
  ImVec2 const display_size = viewport->Size;

  float const palette_w = std::min(ui_dpi_px(600.0f), display_size.x * 0.8f);
  float const palette_h = std::min(ui_dpi_px(400.0f), display_size.y * 0.7f);
  ImVec2 const pos(origin.x + ((display_size.x - palette_w) * 0.5f),
                   origin.y + (display_size.y * 0.15f));
  ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(palette_w, palette_h), ImGuiCond_Always);
  ImGui::SetNextWindowViewport(viewport->ID);

  ImGuiWindowFlags const flags =
      ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
      ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar;

  ImGui::GetBackgroundDrawList(viewport)->AddRectFilled(
      origin, ImVec2(origin.x + display_size.x, origin.y + display_size.y),
      ImGui::ColorConvertFloat4ToU32(ImVec4(0.0f, 0.0f, 0.0f, 0.5f)));

  if (!ImGui::Begin("##CommandPalette", &open_, flags)) {
    ImGui::End();
    return;
  }

  if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
    close();
    ImGui::End();
    return;
  }

  if (ImGui::BeginTabBar("##PaletteModes")) {
    if (ImGui::BeginTabItem("Commands")) {
      mode_ = 0;
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("IPC")) {
      mode_ = 1;
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }

  if (mode_ == 0) {
    if (focus_input_) {
      ImGui::SetKeyboardFocusHere();
      focus_input_ = false;
    }
    selection_step_ = 0;
    bool const enter_pressed =
        ImGui::InputText("##CmdSearch", input_buf_, sizeof(input_buf_),
                         ImGuiInputTextFlags_EnterReturnsTrue |
                             ImGuiInputTextFlags_CallbackHistory,
                         &CommandPalette::on_search_arrow, this);
    if (ImGui::IsItemEdited()) {
      selected_index_ = 0;
      scroll_to_selected_ = true;
    }
    // Enter lets go of the box, and so does a click elsewhere in the palette
    // (the scrollbar): put the keyboard back, or typing goes nowhere.
    if (enter_pressed ||
        (!ImGui::IsItemActive() && ImGui::IsMouseReleased(0) &&
         ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows))) {
      focus_input_ = true;
    }

    auto filtered = filter_commands(input_buf_);

    if (selection_step_ != 0) {
      int const last = std::max(static_cast<int>(filtered.size()) - 1, 0);
      selected_index_ = std::clamp(selected_index_ + selection_step_, 0, last);
      scroll_to_selected_ = true;
    }

    if (enter_pressed && !filtered.empty() && selected_index_ >= 0 &&
        selected_index_ < static_cast<int>(filtered.size()) &&
        run(*filtered[static_cast<size_t>(selected_index_)])) {
      ImGui::End();
      return;
    }

    ImGui::BeginChild("##CmdList", ImVec2(0, 0), ImGuiChildFlags_None);
    for (size_t i = 0; i < filtered.size(); i++) {
      const auto* cmd = filtered[i];
      bool const is_selected = (static_cast<int>(i) == selected_index_);

      bool const available = cmd->available();

      ImGui::PushID(static_cast<int>(i));
      ImGui::BeginDisabled(!available);
      if (ImGui::Selectable("##cmd", is_selected, 0,
                            ImVec2(0, ui_dpi_px(24.0f))) &&
          run(*cmd)) {
        ImGui::EndDisabled();
        ImGui::PopID();
        ImGui::EndChild();
        ImGui::End();
        return;
      }
      if (is_selected && scroll_to_selected_) {
        ImGui::SetScrollHereY();
        scroll_to_selected_ = false;
      }
      ImGui::SameLine();
      ImGui::Text("%s", cmd->name.c_str());
      if (!cmd->shortcut.empty()) {
        float const shortcut_w = ImGui::CalcTextSize(cmd->shortcut.c_str()).x;
        float const avail = ImGui::GetContentRegionAvail().x;
        if (avail > shortcut_w) {
          ImGui::SameLine(ImGui::GetCursorPosX() + avail - shortcut_w);
          ImGui::TextDisabled("%s", cmd->shortcut.c_str());
        }
      }
      const std::string& note =
          available ? cmd->description : cmd->disabled_note;
      if (!note.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled(" - %s", note.c_str());
      }
      ImGui::EndDisabled();
      ImGui::PopID();
    }
    ImGui::EndChild();
  } else {
    if (focus_input_) {
      ImGui::SetKeyboardFocusHere();
      focus_input_ = false;
    }

    ImGuiInputTextFlags const ipc_flags = ImGuiInputTextFlags_EnterReturnsTrue |
                                          ImGuiInputTextFlags_CallbackHistory;
    bool const ipc_enter =
        ImGui::InputText("##IpcInput", ipc_input_buf_, sizeof(ipc_input_buf_),
                         ipc_flags, &CommandPalette::on_ipc_arrow, this);

    if (ipc_enter && ipc_input_buf_[0] != '\0') {
      std::string const cmd(ipc_input_buf_);
      ipc_history_.push_back(cmd);
      ipc_history_pos_ = -1;

      ipc_output_lines_.push_back("> " + cmd);
      std::string response = execute_ipc(cmd);
      while (!response.empty() && response.back() == '\n') response.pop_back();
      ipc_output_lines_.push_back(response);

      std::memset(ipc_input_buf_, 0, sizeof(ipc_input_buf_));
      ImGui::SetKeyboardFocusHere(-1);
    }

    ImGui::BeginChild("##IpcOutput", ImVec2(0, 0), ImGuiChildFlags_Borders);
    for (const auto& line : ipc_output_lines_) {
      if (line.size() > 1 && line[0] == '>') {
        ImGui::TextColored(ImVec4(0.93f, 0.74f, 0.25f, 1.0f), "%s",
                           line.c_str());
      } else {
        ImGui::TextWrapped("%s", line.c_str());
      }
    }
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 20.0f) {
      ImGui::SetScrollHereY(1.0f);
    }
    ImGui::EndChild();
  }

  ImGui::End();
}
