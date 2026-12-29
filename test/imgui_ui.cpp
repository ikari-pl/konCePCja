#include <gtest/gtest.h>

#include <string>

#include "imgui_ui_testable.h"

// ─────────────────────────────────────────────────
// parse_hex tests
// ─────────────────────────────────────────────────

TEST(ParseHex, ValidHexLowercase) {
  unsigned long result = 0;
  EXPECT_TRUE(parse_hex("1234", &result, 0xFFFF));
  EXPECT_EQ(0x1234u, result);
}

TEST(ParseHex, ValidHexUppercase) {
  unsigned long result = 0;
  EXPECT_TRUE(parse_hex("ABCD", &result, 0xFFFF));
  EXPECT_EQ(0xABCDu, result);
}

TEST(ParseHex, ValidHexMixedCase) {
  unsigned long result = 0;
  EXPECT_TRUE(parse_hex("AbCd", &result, 0xFFFF));
  EXPECT_EQ(0xABCDu, result);
}

TEST(ParseHex, ValidHexWithPrefix) {
  unsigned long result = 0;
  // Note: strtoul with base 16 doesn't require 0x prefix
  // but also accepts it - this depends on implementation
  EXPECT_TRUE(parse_hex("FF", &result, 0xFFFF));
  EXPECT_EQ(0xFFu, result);
}

TEST(ParseHex, ValidHexMaxValue) {
  unsigned long result = 0;
  EXPECT_TRUE(parse_hex("FFFF", &result, 0xFFFF));
  EXPECT_EQ(0xFFFFu, result);
}

TEST(ParseHex, ValidHexZero) {
  unsigned long result = 999;
  EXPECT_TRUE(parse_hex("0", &result, 0xFFFF));
  EXPECT_EQ(0u, result);
}

TEST(ParseHex, ExceedsMaxValue) {
  unsigned long result = 0;
  EXPECT_FALSE(parse_hex("10000", &result, 0xFFFF));
  EXPECT_EQ(0u, result);  // unchanged on failure
}

TEST(ParseHex, InvalidCharacters) {
  unsigned long result = 0;
  EXPECT_FALSE(parse_hex("12GH", &result, 0xFFFF));
}

TEST(ParseHex, InvalidTrailingSpace) {
  unsigned long result = 0;
  EXPECT_FALSE(parse_hex("1234 ", &result, 0xFFFF));
}

TEST(ParseHex, LeadingSpaceIsSkipped) {
  unsigned long result = 0;
  EXPECT_TRUE(parse_hex(" 1234", &result, 0xFFFF));
  EXPECT_EQ(0x1234u, result);
}

TEST(ParseHex, EmptyString) {
  unsigned long result = 999;
  EXPECT_FALSE(parse_hex("", &result, 0xFFFF));
  EXPECT_EQ(999u, result);  // unchanged on failure
}

TEST(ParseHex, NullString) {
  unsigned long result = 999;
  EXPECT_FALSE(parse_hex(nullptr, &result, 0xFFFF));
  EXPECT_EQ(999u, result);  // unchanged on failure
}

TEST(ParseHex, SingleDigit) {
  unsigned long result = 0;
  EXPECT_TRUE(parse_hex("F", &result, 0xFFFF));
  EXPECT_EQ(0xFu, result);
}

TEST(ParseHex, LargeValue32Bit) {
  unsigned long result = 0;
  EXPECT_TRUE(parse_hex("FFFFFFFF", &result, 0xFFFFFFFF));
  EXPECT_EQ(0xFFFFFFFFu, result);
}

// ─────────────────────────────────────────────────
// safe_read_word / safe_read_dword tests
// ─────────────────────────────────────────────────

TEST(SafeReadWord, ValidRead) {
  byte buffer[] = {0x34, 0x12};  // little-endian: 0x1234
  word result = 0;
  EXPECT_TRUE(safe_read_word(buffer, buffer + sizeof(buffer), 0, result));
  EXPECT_EQ(0x1234u, result);
}

TEST(SafeReadWord, ValidReadWithOffset) {
  byte buffer[] = {0x00, 0x34, 0x12, 0x00};
  word result = 0;
  EXPECT_TRUE(safe_read_word(buffer, buffer + sizeof(buffer), 1, result));
  EXPECT_EQ(0x1234u, result);
}

TEST(SafeReadWord, ReadAtBoundary) {
  byte buffer[] = {0x00, 0x00, 0x34, 0x12};
  word result = 0;
  // offset 2 + sizeof(word)=2 = 4, which is exactly end
  EXPECT_TRUE(safe_read_word(buffer, buffer + 4, 2, result));
  EXPECT_EQ(0x1234u, result);
}

TEST(SafeReadWord, ReadPastEnd) {
  byte buffer[] = {0x34, 0x12};
  word result = 0xFFFF;
  EXPECT_FALSE(safe_read_word(buffer, buffer + sizeof(buffer), 1, result));
  EXPECT_EQ(0xFFFFu, result);  // unchanged on failure
}

TEST(SafeReadWord, ReadPastEndWithOffset) {
  byte buffer[] = {0x00, 0x34};
  word result = 0xFFFF;
  // offset 1 + sizeof(word)=2 = 3 > 2 (end)
  EXPECT_FALSE(safe_read_word(buffer, buffer + 2, 1, result));
}

TEST(SafeReadWord, EmptyBuffer) {
  byte buffer[] = {0x00};
  word result = 0xFFFF;
  EXPECT_FALSE(safe_read_word(buffer, buffer, 0, result));
}

TEST(SafeReadDword, ValidRead) {
  byte buffer[] = {0x78, 0x56, 0x34, 0x12};  // little-endian: 0x12345678
  dword result = 0;
  EXPECT_TRUE(safe_read_dword(buffer, buffer + sizeof(buffer), 0, result));
  EXPECT_EQ(0x12345678u, result);
}

TEST(SafeReadDword, ValidReadWithOffset) {
  byte buffer[] = {0x00, 0x78, 0x56, 0x34, 0x12, 0x00};
  dword result = 0;
  EXPECT_TRUE(safe_read_dword(buffer, buffer + sizeof(buffer), 1, result));
  EXPECT_EQ(0x12345678u, result);
}

TEST(SafeReadDword, ReadPastEnd) {
  byte buffer[] = {0x78, 0x56, 0x34};  // only 3 bytes
  dword result = 0xDEADBEEF;
  EXPECT_FALSE(safe_read_dword(buffer, buffer + sizeof(buffer), 0, result));
  EXPECT_EQ(0xDEADBEEFu, result);  // unchanged on failure
}

TEST(SafeReadDword, ReadAtBoundary) {
  byte buffer[] = {0x00, 0x78, 0x56, 0x34, 0x12};
  dword result = 0;
  // offset 1 + sizeof(dword)=4 = 5, which is exactly end
  EXPECT_TRUE(safe_read_dword(buffer, buffer + 5, 1, result));
  EXPECT_EQ(0x12345678u, result);
}

// ─────────────────────────────────────────────────
// find_ram_index tests
// ─────────────────────────────────────────────────

TEST(FindRamIndex, Find64KB) { EXPECT_EQ(0, find_ram_index(64)); }

TEST(FindRamIndex, Find128KB) { EXPECT_EQ(1, find_ram_index(128)); }

TEST(FindRamIndex, Find192KB) { EXPECT_EQ(2, find_ram_index(192)); }

TEST(FindRamIndex, Find256KB) { EXPECT_EQ(3, find_ram_index(256)); }

TEST(FindRamIndex, Find320KB) { EXPECT_EQ(4, find_ram_index(320)); }

TEST(FindRamIndex, Find512KB) { EXPECT_EQ(5, find_ram_index(512)); }

TEST(FindRamIndex, Find576KB) { EXPECT_EQ(6, find_ram_index(576)); }

TEST(FindRamIndex, Find4160KB) { EXPECT_EQ(7, find_ram_index(4160)); }

TEST(FindRamIndex, InvalidValue) {
  EXPECT_EQ(2, find_ram_index(999));  // defaults to index 2 (192 KB)
}

TEST(FindRamIndex, ZeroValue) {
  EXPECT_EQ(2, find_ram_index(0));  // defaults to index 2 (192 KB)
}

// ─────────────────────────────────────────────────
// find_sample_rate_index tests
// ─────────────────────────────────────────────────

TEST(FindSampleRateIndex, Find11025) {
  EXPECT_EQ(0, find_sample_rate_index(11025));
}

TEST(FindSampleRateIndex, Find22050) {
  EXPECT_EQ(1, find_sample_rate_index(22050));
}

TEST(FindSampleRateIndex, Find44100) {
  EXPECT_EQ(2, find_sample_rate_index(44100));
}

TEST(FindSampleRateIndex, Find48000) {
  EXPECT_EQ(3, find_sample_rate_index(48000));
}

TEST(FindSampleRateIndex, Find96000) {
  EXPECT_EQ(4, find_sample_rate_index(96000));
}

TEST(FindSampleRateIndex, InvalidValue) {
  EXPECT_EQ(2, find_sample_rate_index(999));  // defaults to 44100 (index 2)
}

TEST(FindSampleRateIndex, ZeroValue) {
  EXPECT_EQ(2, find_sample_rate_index(0));  // defaults to 44100 (index 2)
}

// ─────────────────────────────────────────────────
// MRU list tests
// ─────────────────────────────────────────────────

TEST(MruList, PushToEmpty) {
  std::vector<std::string> list;
  mru_list_push(list, "/path/a.dsk");
  ASSERT_EQ(1u, list.size());
  EXPECT_EQ("/path/a.dsk", list[0]);
}

TEST(MruList, PushMovesToFront) {
  std::vector<std::string> list = {"/a", "/b", "/c"};
  mru_list_push(list, "/b");
  ASSERT_EQ(3u, list.size());
  EXPECT_EQ("/b", list[0]);
  EXPECT_EQ("/a", list[1]);
  EXPECT_EQ("/c", list[2]);
}

TEST(MruList, PushDeduplicates) {
  std::vector<std::string> list = {"/a", "/b", "/a"};
  mru_list_push(list, "/a");
  ASSERT_EQ(2u, list.size());
  EXPECT_EQ("/a", list[0]);
  EXPECT_EQ("/b", list[1]);
}

TEST(MruList, PushCapsAtMax) {
  std::vector<std::string> list;
  for (int i = 0; i < 12; i++) {
    mru_list_push(list, "/path/" + std::to_string(i), 10);
  }
  EXPECT_EQ(10u, list.size());
  EXPECT_EQ("/path/11", list[0]);  // most recent
  EXPECT_EQ("/path/2", list[9]);   // oldest kept (0 and 1 were evicted)
}

TEST(MruList, PushSameTwiceNoGrowth) {
  std::vector<std::string> list = {"/a"};
  mru_list_push(list, "/a");
  ASSERT_EQ(1u, list.size());
  EXPECT_EQ("/a", list[0]);
}

TEST(MruList, PushNewToFullList) {
  std::vector<std::string> list = {"/a", "/b", "/c"};
  mru_list_push(list, "/d", 3);
  ASSERT_EQ(3u, list.size());
  EXPECT_EQ("/d", list[0]);
  EXPECT_EQ("/a", list[1]);
  EXPECT_EQ("/b", list[2]);
  // "/c" was evicted
}

// ─────────────────────────────────────────────────
// is_valid_ram_size tests
// ─────────────────────────────────────────────────

TEST(IsValidRamSize, AllValidSizes) {
  EXPECT_TRUE(is_valid_ram_size(64));
  EXPECT_TRUE(is_valid_ram_size(128));
  EXPECT_TRUE(is_valid_ram_size(192));
  EXPECT_TRUE(is_valid_ram_size(256));
  EXPECT_TRUE(is_valid_ram_size(320));
  EXPECT_TRUE(is_valid_ram_size(512));
  EXPECT_TRUE(is_valid_ram_size(576));
  EXPECT_TRUE(is_valid_ram_size(4160));
}

TEST(IsValidRamSize, InvalidSizes) {
  EXPECT_FALSE(is_valid_ram_size(0));
  EXPECT_FALSE(is_valid_ram_size(1));
  EXPECT_FALSE(is_valid_ram_size(63));
  EXPECT_FALSE(is_valid_ram_size(65));
  EXPECT_FALSE(is_valid_ram_size(100));
  EXPECT_FALSE(is_valid_ram_size(1024));
  EXPECT_FALSE(is_valid_ram_size(4096));
  EXPECT_FALSE(is_valid_ram_size(99999));
}

// ─────────────────────────────────────────────────
// Constants consistency checks
// ─────────────────────────────────────────────────

TEST(Constants, RamSizeCountMatchesArray) {
  EXPECT_EQ(RAM_SIZE_COUNT, 8);
  EXPECT_EQ(RAM_SIZES[0], 64u);
  EXPECT_EQ(RAM_SIZES[RAM_SIZE_COUNT - 1], 4160u);
}

TEST(Constants, SampleRateCountMatchesArray) {
  EXPECT_EQ(SAMPLE_RATE_COUNT, 5);
  EXPECT_EQ(SAMPLE_RATES[0], 11025u);
  EXPECT_EQ(SAMPLE_RATES[SAMPLE_RATE_COUNT - 1], 96000u);
}

TEST(Constants, SampleRatesAreMonotonicallyIncreasing) {
  for (int i = 1; i < SAMPLE_RATE_COUNT; i++) {
    EXPECT_GT(SAMPLE_RATES[i], SAMPLE_RATES[i - 1])
        << "SAMPLE_RATES[" << i << "] should be > SAMPLE_RATES[" << (i - 1)
        << "]";
  }
}

TEST(Constants, RamSizesAreMonotonicallyIncreasing) {
  for (int i = 1; i < RAM_SIZE_COUNT; i++) {
    EXPECT_GT(RAM_SIZES[i], RAM_SIZES[i - 1])
        << "RAM_SIZES[" << i << "] should be > RAM_SIZES[" << (i - 1) << "]";
  }
}

// ─────────────────────────────────────────────────
// snd_playback_rate index bug documentation
// ─────────────────────────────────────────────────
// BUG: The Options dialog in imgui_ui.cpp writes raw frequency values
// (e.g. 44100) to CPC.snd_playback_rate instead of an index (0-4).
//
// The rest of the codebase (psg.cpp, kon_cpc_ja.cpp) uses
// CPC.snd_playback_rate as an INDEX into freq_table[5].
//
// The dialog does:
//   CPC.snd_playback_rate = sample_rate_values[rate_idx];  // writes 44100!
//
// But psg.cpp does:
//   freq_table[CPC.snd_playback_rate]  // OOB access with freq_table[44100]
//
// Additionally, find_sample_rate_index() takes a frequency value, but
// CPC.snd_playback_rate is normally an index. It "works" for the default
// index 2 because find_sample_rate_index(2) returns the default of 2.

TEST(SndPlaybackRateBug, IndexValuesAreValidIndices) {
  // CPC.snd_playback_rate should be an index 0..4 into freq_table[5].
  // Verify all valid index values are within bounds.
  for (int i = 0; i < SAMPLE_RATE_COUNT; i++) {
    EXPECT_LT(i, 5) << "Index " << i
                    << " would be out of bounds for freq_table[5]";
  }
}

TEST(SndPlaybackRateBug, RawFrequencyIsNotValidIndex) {
  // This documents the bug: if the Options dialog writes a raw frequency
  // (e.g. 44100) to CPC.snd_playback_rate, it's way out of bounds for
  // freq_table[5]. Any value >= 5 is invalid as an index.
  for (int i = 0; i < SAMPLE_RATE_COUNT; i++) {
    unsigned int raw_freq = SAMPLE_RATES[i];
    EXPECT_GE(raw_freq, 5u) << "Raw frequency " << raw_freq
                            << " would be an invalid index into freq_table[5]";
  }
}

TEST(SndPlaybackRateBug, FindSampleRateIndexDefaultMasksTheBug) {
  // find_sample_rate_index() expects a frequency, but CPC.snd_playback_rate
  // is normally an index. When the index is 2, find_sample_rate_index(2)
  // doesn't find 2 in {11025, 22050, 44100, 48000, 96000}, so it returns
  // the default of 2 -- which happens to be correct by coincidence.
  EXPECT_EQ(2, find_sample_rate_index(2));  // "works" by accident

  // For other index values, the result is always 2 (the default),
  // which means the combo always shows "44100" regardless of actual setting.
  EXPECT_EQ(2, find_sample_rate_index(0));  // should show 11025, shows 44100
  EXPECT_EQ(2, find_sample_rate_index(1));  // should show 22050, shows 44100
  EXPECT_EQ(2, find_sample_rate_index(3));  // should show 48000, shows 44100
  EXPECT_EQ(2, find_sample_rate_index(4));  // should show 96000, shows 44100
}

TEST(SndPlaybackRateBug, AfterDialogWritesFreqOtherCodeBreaks) {
  // After the dialog writes a raw frequency, any code using
  // CPC.snd_playback_rate as an index would access out-of-bounds memory.
  // Example: freq_table[44100] when freq_table has only 5 entries.
  //
  // We can't test the actual OOB access, but we verify that the raw
  // frequency values from sample_rate_values[] are never valid indices.
  int sample_rate_values[] = {11025, 22050, 44100, 48000, 96000};
  for (int i = 0; i < 5; i++) {
    EXPECT_GE(sample_rate_values[i], SAMPLE_RATE_COUNT)
        << "After Options dialog writes " << sample_rate_values[i]
        << " to snd_playback_rate, freq_table[" << sample_rate_values[i]
        << "] is out-of-bounds (freq_table has " << SAMPLE_RATE_COUNT
        << " entries)";
  }
}

// ─────────────────────────────────────────────────
// MRU list: additional edge cases
// ─────────────────────────────────────────────────

TEST(MruList, MaxSizeOne) {
  std::vector<std::string> list;
  mru_list_push(list, "/a", 1);
  mru_list_push(list, "/b", 1);
  ASSERT_EQ(1u, list.size());
  EXPECT_EQ("/b", list[0]);
}

TEST(MruList, EmptyPathIsAllowed) {
  std::vector<std::string> list;
  mru_list_push(list, "");
  ASSERT_EQ(1u, list.size());
  EXPECT_EQ("", list[0]);
}

TEST(MruList, ExistingItemMovedToFrontPreservesOrder) {
  std::vector<std::string> list = {"/a", "/b", "/c", "/d", "/e"};
  mru_list_push(list, "/d");
  ASSERT_EQ(5u, list.size());
  EXPECT_EQ("/d", list[0]);
  EXPECT_EQ("/a", list[1]);
  EXPECT_EQ("/b", list[2]);
  EXPECT_EQ("/c", list[3]);
  EXPECT_EQ("/e", list[4]);
}

// ─────────────────────────────────────────────────
// parse_hex: additional edge cases
// ─────────────────────────────────────────────────

TEST(ParseHex, MaxValueBoundaryExact) {
  unsigned long result = 0;
  // Exactly at max_val should succeed
  EXPECT_TRUE(parse_hex("100", &result, 0x100));
  EXPECT_EQ(0x100u, result);
}

TEST(ParseHex, MaxValueBoundaryOneOver) {
  unsigned long result = 0;
  // One over max_val should fail
  EXPECT_FALSE(parse_hex("101", &result, 0x100));
}

TEST(ParseHex, MaxValueZero) {
  unsigned long result = 999;
  // max_val=0: only "0" should be valid
  EXPECT_TRUE(parse_hex("0", &result, 0));
  EXPECT_EQ(0u, result);

  EXPECT_FALSE(parse_hex("1", &result, 0));
}

// ─────────────────────────────────────────────────
// safe_read: zero-offset edge cases
// ─────────────────────────────────────────────────

TEST(SafeReadWord, ZeroLengthBuffer) {
  byte b = 0x42;
  word result = 0xFFFF;
  // Buffer is zero length (start == end)
  EXPECT_FALSE(safe_read_word(&b, &b, 0, result));
  EXPECT_EQ(0xFFFFu, result);
}

TEST(SafeReadDword, ZeroLengthBuffer) {
  byte b = 0x42;
  dword result = 0xDEADBEEF;
  EXPECT_FALSE(safe_read_dword(&b, &b, 0, result));
  EXPECT_EQ(0xDEADBEEFu, result);
}

TEST(SafeReadDword, ExactFourBytes) {
  byte buffer[4] = {0x01, 0x02, 0x03, 0x04};
  dword result = 0;
  EXPECT_TRUE(safe_read_dword(buffer, buffer + 4, 0, result));
  EXPECT_EQ(0x04030201u, result);
}

// ─────────────────────────────────────────────────
// options_needs_restart: no-change vs each-field-change
// ─────────────────────────────────────────────────

TEST(OptionsNeedsRestart, NoChangeDoesNotRestart) {
  EXPECT_FALSE(
      options_needs_restart(2, 2, 128, 128, 0, 0, false, false, false, false));
}

TEST(OptionsNeedsRestart, ModelChangeRestarts) {
  EXPECT_TRUE(
      options_needs_restart(2, 3, 128, 128, 0, 0, false, false, false, false));
}

TEST(OptionsNeedsRestart, RamSizeChangeRestarts) {
  EXPECT_TRUE(
      options_needs_restart(2, 2, 128, 256, 0, 0, false, false, false, false));
}

TEST(OptionsNeedsRestart, KeyboardChangeRestarts) {
  EXPECT_TRUE(
      options_needs_restart(2, 2, 128, 128, 0, 1, false, false, false, false));
}

TEST(OptionsNeedsRestart, M4EnableChangeRestarts) {
  EXPECT_TRUE(
      options_needs_restart(2, 2, 128, 128, 0, 0, false, true, false, false));
}

TEST(OptionsNeedsRestart, SerialConfigChangeAloneRestarts) {
  // The bug this guards: enabling serial without a rebuild leaves the RSX
  // ROM unmapped even though nothing else in the machine's ROM map changed.
  EXPECT_TRUE(
      options_needs_restart(2, 2, 128, 128, 0, 0, false, false, false, true));
}

// ─────────────────────────────────────────────────
// capture_toggle_values / restore_toggle_values
// ─────────────────────────────────────────────────

TEST(ToggleValues, CaptureThenRestoreRoundTrips) {
  bool a = true, b = false, c = true;
  bool* const toggles[] = {&a, &b, &c};
  bool old_values[3] = {};

  capture_toggle_values(toggles, old_values, 3);
  EXPECT_EQ(old_values[0], true);
  EXPECT_EQ(old_values[1], false);
  EXPECT_EQ(old_values[2], true);

  // Simulate the user flipping every toggle in the dialog.
  a = false;
  b = true;
  c = false;

  restore_toggle_values(toggles, old_values, 3);
  EXPECT_EQ(a, true);
  EXPECT_EQ(b, false);
  EXPECT_EQ(c, true);
}

TEST(ToggleValues, RestoreIsNoOpWhenNothingChanged) {
  bool a = true, b = false;
  bool* const toggles[] = {&a, &b};
  bool old_values[2] = {};

  capture_toggle_values(toggles, old_values, 2);
  restore_toggle_values(toggles, old_values, 2);

  EXPECT_EQ(a, true);
  EXPECT_EQ(b, false);
}

// A rebuild refused because the Z80 thread would not stop is not a ROM
// problem; the Options/SD-folder toasts must not send the user hunting there.
TEST(RebuildFailureText, NotIdleIsNotReportedAsAMissingRom) {
  EXPECT_EQ("Z80 thread is not responding; nothing was changed",
            rebuild_failure_text(ERR_Z80_NOT_IDLE, "check the ROM paths"));
  EXPECT_EQ("check the ROM paths",
            rebuild_failure_text(ERR_CPC_ROM_MISSING, "check the ROM paths"));
}

TEST(SettingsSaveFailureText, SaysWhenThereIsNoFile) {
  EXPECT_EQ("Could not save the settings to a.cfg; they last until you quit",
            settings_save_failure_text("a.cfg"));
  EXPECT_NE(std::string::npos,
            settings_save_failure_text("").find("no configuration file"));
}
