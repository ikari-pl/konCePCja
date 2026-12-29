#include "amx_mouse.h"

AMXMouse g_amx_mouse;

void amx_mouse_reset() {
  g_amx_mouse.accum_x = 0;
  g_amx_mouse.accum_y = 0;
  g_amx_mouse.mickey_x = 0;
  g_amx_mouse.mickey_y = 0;
  g_amx_mouse.buttons = 0;
}

void amx_mouse_update(float dx, float dy, uint32_t sdl_buttons) {
  // Accumulate sub-pixel motion in float space
  g_amx_mouse.accum_x += dx;
  g_amx_mouse.accum_y += dy;

  // Transfer whole-pixel increments to mickey counters
  int const whole_x = static_cast<int>(g_amx_mouse.accum_x);
  int const whole_y = static_cast<int>(g_amx_mouse.accum_y);
  if (whole_x != 0) {
    g_amx_mouse.mickey_x += whole_x;
    g_amx_mouse.accum_x -= whole_x;
  }
  if (whole_y != 0) {
    g_amx_mouse.mickey_y += whole_y;
    g_amx_mouse.accum_y -= whole_y;
  }

  // Store button state (SDL: bit 0=left, bit 1=middle, bit 2=right)
  g_amx_mouse.buttons = static_cast<uint8_t>(sdl_buttons);
}
