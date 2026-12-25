#pragma once

#include <array>

#include "koncepcja.h"
#include "types.h"

// What the Video State and Audio State windows show, copied out of the host
// views (CRTC, GateArray, PSG, g_psg_scope) that the frame runner rewrites
// every frame.
struct ChipView {
  std::array<byte, 18> crtc_registers{};
  unsigned int screen_mode = 0;
  byte rom_config = 0;
  byte ram_config = 0;
  byte pen = 0;
  decltype(t_PSG::RegisterAY) psg{};
  PsgScopeCapture scope;
};

// For the UI thread, every frame: a copy made between two frames, at most a
// frame old. It never waits for a running machine.
ChipView chip_view();

// The frame runner's half (frame_epilogue()): makes that copy, if wanted.
void chip_view_service_frame();
