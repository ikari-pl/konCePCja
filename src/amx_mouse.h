/* konCePCja - Amstrad CPC Emulator
   AMX Mouse - Joystick port mouse emulation

   The AMX Mouse connects to the joystick port and appears as keyboard
   matrix row 9 (joystick 0). Direction bits pulse LOW for one mickey
   per read cycle. Software must deselect/reselect row 9 between reads
   to consume motion pulses.

   Row 9 bit mapping:
     Bit 0: Up     (LOW = mouse moved up)
     Bit 1: Down   (LOW = mouse moved down)
     Bit 2: Left   (LOW = mouse moved left)
     Bit 3: Right  (LOW = mouse moved right)
     Bit 4: Fire2  (LOW = left button pressed)
     Bit 5: Fire1  (LOW = right button pressed)
     Bit 6: Fire3  (LOW = middle button pressed)
*/

#pragma once

#include <atomic>
#include <cstdint>

#include "types.h"

struct AMXMouse {
  bool enabled = false;
  float accum_x = 0;  // sub-pixel accumulator X (float for SDL3 deltas)
  float accum_y = 0;  // sub-pixel accumulator Y
  // Whole-pixel mickeys pending for the CPC: the main thread adds, the frame
  // runner takes them (sync_amx_mouse in subcycle_bridge.cpp).
  std::atomic<int> mickey_x{0};
  std::atomic<int> mickey_y{0};
  std::atomic<uint8_t> buttons{0};  // SDL button state (not CPC-inverted)
  bool row9_selected = false;       // true when CPC is selecting row 9
  bool row9_was_deselected =
      false;  // set when row deselected, cleared on reselect
};

extern AMXMouse g_amx_mouse;

void amx_mouse_reset();
void amx_mouse_update(float dx, float dy, uint32_t sdl_buttons);
void amx_mouse_row_select(int line);
byte amx_mouse_get_row9();
void amx_mouse_register_hooks();
