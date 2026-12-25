#include "smartwatch.h"

#include <ctime>

SmartWatch g_smartwatch;

// DS1216 recognition pattern: C5 3A A3 5C C5 3A A3 5C (LSB first per byte)
namespace {
const uint64_t DS1216_PATTERN = 0x5CA33AC55CA33AC5ULL;
}  // namespace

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

namespace {
void smartwatch_snapshot_time() {
  time_t const now = time(nullptr);
  smartwatch_encode_time(*localtime(&now), g_smartwatch.rtc_data);
}
}  // namespace

void smartwatch_reset() {
  g_smartwatch.state = SmartWatch::IDLE;
  g_smartwatch.bit_index = 0;
  g_smartwatch.shift_reg = 0;
}

byte smartwatch_rom_read(word addr, byte rom_byte) {
  bool const a0 = addr & 0x01;  // data bit (for pattern matching)
  bool const a2 = addr & 0x04;  // mode: 0=write(pattern), 1=read(data)

  switch (g_smartwatch.state) {
    case SmartWatch::IDLE:
      // Any read with A2=0 starts pattern matching
      if (!a2) {
        g_smartwatch.state = SmartWatch::MATCHING;
        g_smartwatch.bit_index = 0;
        g_smartwatch.shift_reg = 0;
        // Process this first bit
        g_smartwatch.shift_reg |=
            (static_cast<uint64_t>(a0) << g_smartwatch.bit_index);
        g_smartwatch.bit_index++;
      }
      // A2=1 reads are normal ROM reads, returned unchanged
      return rom_byte;

    case SmartWatch::MATCHING:
      if (!a2) {
        // Accumulate pattern bit from A0
        g_smartwatch.shift_reg |=
            (static_cast<uint64_t>(a0) << g_smartwatch.bit_index);
        g_smartwatch.bit_index++;
        if (g_smartwatch.bit_index == 64) {
          // Check pattern
          if (g_smartwatch.shift_reg == DS1216_PATTERN) {
            // Pattern matched — snapshot time and enter reading mode
            smartwatch_snapshot_time();
            g_smartwatch.state = SmartWatch::READING;
            g_smartwatch.bit_index = 0;
          } else {
            // Pattern didn't match — reset
            g_smartwatch.state = SmartWatch::IDLE;
            g_smartwatch.bit_index = 0;
          }
        }
      } else {
        // A2=1 during matching resets the state machine
        g_smartwatch.state = SmartWatch::IDLE;
        g_smartwatch.bit_index = 0;
      }
      return rom_byte;

    case SmartWatch::READING:
      if (a2) {
        // Return RTC data via D0, rest of bits from ROM
        int const byte_idx = g_smartwatch.bit_index / 8;
        int const bit_idx = g_smartwatch.bit_index % 8;
        byte const rtc_bit = (g_smartwatch.rtc_data[byte_idx] >> bit_idx) & 1;
        g_smartwatch.bit_index++;
        if (g_smartwatch.bit_index >= 64) {
          g_smartwatch.state = SmartWatch::IDLE;
          g_smartwatch.bit_index = 0;
        }
        return (rom_byte & 0xFE) | rtc_bit;  // replace D0
      } else {
        // A2=0 during reading — abort and start new pattern
        g_smartwatch.state = SmartWatch::MATCHING;
        g_smartwatch.bit_index = 0;
        g_smartwatch.shift_reg = 0;
        g_smartwatch.shift_reg |=
            (static_cast<uint64_t>(a0) << g_smartwatch.bit_index);
        g_smartwatch.bit_index++;
        return rom_byte;
      }
  }
  return rom_byte;
}
