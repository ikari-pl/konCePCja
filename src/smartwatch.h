/* konCePCja - Amstrad CPC Emulator
   Dobbertin SmartWatch - Dallas DS1216 RTC in ROM socket

   The DS1216 is a phantom device between CPU and ROM. It intercepts
   ROM reads using a serial bit-banging protocol:
   1. Read ≥64 bits to reset (auto-handled by state machine)
   2. Write 64-bit pattern by reading from A2=0 addresses, data on A0
   3. Pattern: C5 3A A3 5C C5 3A A3 5C (LSB first per byte)
   4. If matched, next 64 reads (A2=1) return BCD time via D0
*/

#pragma once

#include <cstdint>
#include <ctime>

#include "types.h"

struct SmartWatch {
  bool enabled = false;
  enum State : std::uint8_t { IDLE, MATCHING, READING } state = IDLE;
  int bit_index = 0;         // 0-63
  uint64_t shift_reg = 0;    // accumulated pattern bits
  uint8_t rtc_data[8] = {};  // BCD time snapshot (filled on match)
};

extern SmartWatch g_smartwatch;

void smartwatch_reset();

// The eight BCD bytes the DS1216 sends for `t`, in 24-hour mode.
void smartwatch_encode_time(const std::tm& t, uint8_t out[8]);

// Called on every upper ROM read when SmartWatch is enabled.
// addr = full 16-bit Z80 address, rom_byte = normal ROM data.
// Returns the (possibly modified) byte to deliver to Z80.
byte smartwatch_rom_read(word addr, byte rom_byte);
