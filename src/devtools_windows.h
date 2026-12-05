#pragma once

// The DevTools windows, once (beads-3sp.6): the key every menu, the text
// IPC (`devtools show <key>`) and saved layouts name a window by, the name
// its render timing shows, and whether its data comes over the wire, so a
// --connect frontend draws it. DevToolsUI's render order is this order.
// UI-free: connect_mode.cpp (in every build) reads it too.

#include <cstring>

struct DevToolsWindowInfo {
  const char* key;
  const char* timing_name;
  bool on_the_wire;
};

inline constexpr DevToolsWindowInfo kDevToolsWindows[] = {
    {"registers", "Registers", true},
    {"disassembly", "Disassembly", true},
    {"memory_hex", "Memory Hex", true},
    {"stack", "Stack", true},
    {"breakpoints", "Breakpoints", false},
    {"symbols", "Symbols", false},
    {"silicon_disc", "Silicon Disc", false},
    {"asic", "ASIC", false},
    {"disc_tools", "Disc Tools", false},
    {"data_areas", "Data Areas", false},
    {"disasm_export", "Disasm Export", false},
    {"session_recording", "Session Rec", false},
    {"gfx_finder", "GFX Finder", false},
    {"video_state", "Video State", false},
    {"audio_state", "Audio State", false},
    {"recording_controls", "Recording", false},
    {"assembler", "Assembler", false},
    {"drive_sound_lab", "Drive Sound Lab", false},
};
inline constexpr int kDevToolsWindowCount =
    static_cast<int>(sizeof(kDevToolsWindows) / sizeof(kDevToolsWindows[0]));

// The window `key` names, or -1.
inline int devtools_window_index(const char* key) {
  if (key == nullptr) return -1;
  for (int i = 0; i < kDevToolsWindowCount; ++i) {
    if (std::strcmp(kDevToolsWindows[i].key, key) == 0) return i;
  }
  return -1;
}
