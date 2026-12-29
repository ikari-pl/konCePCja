#pragma once

#include <array>

#include "hw/psg.h"
#include "koncepcja.h"
#include "subcycle/psg_scope.h"
#include "types.h"

// What the Video State and Audio State windows show, copied out of the host
// views (CRTC, GateArray, PSG) that the frame runner rewrites
// every frame.
struct ChipView {
  std::array<byte, 18> crtc_registers{};
  unsigned int screen_mode = 0;
  byte rom_config = 0;
  byte ram_config = 0;
  byte pen = 0;
  decltype(t_PSG::RegisterAY) psg{};
};

// For the UI thread, every frame: a copy made between two frames, at most a
// frame old. It never waits for a running machine.
ChipView chip_view();

// The frame runner's half (frame_epilogue()): makes that copy, if wanted.
void chip_view_service_frame();

// Scope capture is independent of Video State. A reader keeps it active
// across frames between refreshes, including a 10 Hz frontend's polls.
struct AudioScope {
  subcycle::PsgTrace trace;
  PsgRegs psg{};
};

AudioScope audio_scope_view();
// Copy inside a KCPC gate callback only, never on a socket thread directly.
const AudioScope& audio_scope_at_boundary();
void audio_scope_request();
// Frame runner only. A null result keeps the hot audio path uninstrumented.
subcycle::PsgTrace* audio_scope_begin(uint64_t now_ms);
void audio_scope_end(const Device* psg, bool completed);
void audio_scope_reset();
