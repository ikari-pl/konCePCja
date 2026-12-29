/* konCePCja - Amstrad CPC Emulator
   Dobbertin SmartWatch - Dallas DS1216 RTC in ROM socket

   The host side: the switch, and the time in the form the chip sends it. The
   chip itself is src/hw/smartwatch.cpp.
*/

#pragma once

#include <cstdint>
#include <ctime>

struct SmartWatch {
  bool enabled = false;
};

extern SmartWatch g_smartwatch;

// The eight BCD bytes the DS1216 sends for `t`, in 24-hour mode.
void smartwatch_encode_time(const std::tm& t, uint8_t out[8]);
