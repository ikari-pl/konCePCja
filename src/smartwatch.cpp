#include "smartwatch.h"

#include <ctime>

SmartWatch g_smartwatch;

namespace {
uint8_t to_bcd(int val) {
  return static_cast<uint8_t>(((val / 10) << 4) | (val % 10));
}
}  // namespace

// DS1216 register map (8 bytes BCD, LSB first in the serial stream):
//   0  hundredths of seconds (00: the host clock is read in whole seconds)
//   1  seconds
//   2  minutes
//   3  hours: bit 7 set = 12h mode (bit 5 = PM), clear = 24h mode
//   4  day of week 1-7 (bits 4-5: the OSC and RST flags, clear)
//   5  day of month
//   6  month 1-12
//   7  year 00-99
void smartwatch_encode_time(const std::tm& t, uint8_t out[8]) {
  out[0] = 0x00;
  out[1] = to_bcd(t.tm_sec);
  out[2] = to_bcd(t.tm_min);
  out[3] = to_bcd(t.tm_hour);
  out[4] = static_cast<uint8_t>(t.tm_wday == 0 ? 7 : t.tm_wday);
  out[5] = to_bcd(t.tm_mday);
  out[6] = to_bcd(t.tm_mon + 1);
  out[7] = to_bcd(t.tm_year % 100);
}
