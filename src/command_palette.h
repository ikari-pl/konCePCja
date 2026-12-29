#pragma once

#include <functional>
#include <string>
#include <vector>

struct ImGuiInputTextCallbackData;

struct CommandEntry {
  std::string name;
  std::string description;
  std::string shortcut;
  std::function<void()> action;
  // Empty means always available. When it answers false the entry is
  // listed greyed out, with `disabled_note` in place of the description,
  // and choosing it does nothing.
  std::function<bool()> enabled;
  std::string disabled_note;

  bool available() const { return !enabled || enabled(); }
};

class CommandPalette {
 public:
  void open();
  void close();
  bool is_open() const;
  void toggle();

  // Called each frame from ImGui render loop
  void render();

  // Register a command
  void register_command(const std::string& name, const std::string& description,
                        const std::string& shortcut,
                        std::function<void()> action);
  // An entry that is available only while `enabled` answers true.
  void register_command(const std::string& name, const std::string& description,
                        const std::string& shortcut,
                        std::function<void()> action,
                        std::function<bool()> enabled,
                        const std::string& disabled_note);

  // Closes the palette and runs `entry`, if it is available. Returns false,
  // leaving the palette open, when it is not.
  bool run(const CommandEntry& entry);

  // Clear all registered commands
  void clear_commands();

  // Get filtered commands based on query (for testing)
  std::vector<const CommandEntry*> filter_commands(
      const std::string& query) const;

  // Execute IPC command and return response (for testing)
  using IpcHandler = std::function<std::string(const std::string&)>;
  void set_ipc_handler(IpcHandler handler);
  std::string execute_ipc(const std::string& command) const;

  // Access commands (for testing)
  const std::vector<CommandEntry>& commands() const { return commands_; }

 private:
  bool open_ = false;
  int mode_ = 0;  // 0 = Commands, 1 = IPC
  char input_buf_[512] = {};
  int selected_index_ = 0;
  bool focus_input_ = false;
  bool scroll_to_selected_ = false;
  // Up/Down pressed in the search box this frame: -1, +1, or 0. Both input
  // boxes claim those keys through these callbacks; otherwise ImGui's
  // keyboard navigation takes the focus out of the box.
  int selection_step_ = 0;
  static int on_search_arrow(ImGuiInputTextCallbackData* data);
  static int on_ipc_arrow(ImGuiInputTextCallbackData* data);

  // IPC mode state
  std::vector<std::string> ipc_history_;
  std::vector<std::string> ipc_output_lines_;
  int ipc_history_pos_ = -1;
  char ipc_input_buf_[512] = {};

  std::vector<CommandEntry> commands_;
  IpcHandler ipc_handler_;
};

// Global command palette instance
extern CommandPalette g_command_palette;
