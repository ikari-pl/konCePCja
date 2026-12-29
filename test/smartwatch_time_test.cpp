// The host clock as the DS1216's eight BCD bytes
// (docs/hardware/smartwatch-device.md §2): 24-hour mode, so bit 7 of the hour
// stays clear and the hour runs to 23.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <ctime>
#include <iterator>

#include "smartwatch.h"

namespace {

std::tm afternoon(int hour) {
  std::tm t{};
  t.tm_sec = 58;
  t.tm_min = 47;
  t.tm_hour = hour;
  t.tm_mday = 25;
  t.tm_mon = 11;  // December
  t.tm_year = 126;
  t.tm_wday = 5;
  return t;
}

TEST(SmartwatchTime, TheHourIsSentInTwentyFourHourMode) {
  uint8_t out[8];
  smartwatch_encode_time(afternoon(13), out);
  const uint8_t want[8] = {0x00, 0x58, 0x47, 0x13, 0x05, 0x25, 0x12, 0x26};
  EXPECT_TRUE(std::equal(std::begin(out), std::end(out), std::begin(want)));
  // Bit 5 is part of the hour here, not PM.
  smartwatch_encode_time(afternoon(21), out);
  EXPECT_EQ(out[3], 0x21);
  smartwatch_encode_time(afternoon(0), out);
  EXPECT_EQ(out[3], 0x00);
}

TEST(SmartwatchTime, SundayIsDaySeven) {
  std::tm t = afternoon(13);
  t.tm_wday = 0;
  uint8_t out[8];
  smartwatch_encode_time(t, out);
  EXPECT_EQ(out[4], 7);
}

}  // namespace
