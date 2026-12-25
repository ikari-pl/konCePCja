/* konCePCja - Amstrad CPC Emulator
   AMX Mouse - Joystick port mouse emulation

   The host side: it collects the motion and the buttons that SDL and IPC
   report, and the bridge hands them to the mouse the CPC sees
   (src/hw/amx.cpp) once a frame.
*/

#pragma once

#include <cstdint>

struct AMXMouse {
  bool enabled = false;
  float accum_x = 0;  // sub-pixel accumulator X (float for SDL3 deltas)
  float accum_y = 0;  // sub-pixel accumulator Y
  int mickey_x = 0;   // whole-pixel mickeys pending for CPC
  int mickey_y = 0;
  uint8_t buttons = 0;  // SDL button state (not CPC-inverted)
};

extern AMXMouse g_amx_mouse;

void amx_mouse_reset();
void amx_mouse_update(float dx, float dy, uint32_t sdl_buttons);
