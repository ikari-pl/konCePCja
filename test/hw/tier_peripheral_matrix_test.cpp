/* tier_peripheral_matrix_test.cpp — which tier a machine runs on with each
 * expansion plugged. Only the M4, which has no wake contract, must take a
 * Fast/Wake request to Faithful.
 */

#include <gtest/gtest.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "subcycle/machine.h"

namespace {

std::vector<uint8_t> read_rom() {
  auto read_file = [](const char* p) {
    std::vector<uint8_t> out;
    FILE* f = fopen(p, "rb");
    if (f == nullptr) return out;
    uint8_t buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
      out.insert(out.end(), buf, buf + n);
    fclose(f);
    return out;
  };
  std::vector<uint8_t> rom = read_file("rom/cpc6128.rom");
  if (rom.size() < 0x8000) rom = read_file("../rom/cpc6128.rom");
  return rom;
}

void boot_fast(subcycle::Machine& m, const std::vector<uint8_t>& rom) {
  ASSERT_TRUE(m.build(rom.data(), rom.size()));
  m.set_run_tier(subcycle::Machine::RunTier::Fast);
  m.run_frame();
}

}  // namespace

TEST(TierPeripheralMatrix, LightGunKeepsFastTier) {
  const std::vector<uint8_t> rom = read_rom();
  if (rom.size() < 0x8000) GTEST_SKIP() << "rom/cpc6128.rom not found";

  subcycle::Machine m;
  boot_fast(m, rom);
  m.set_light_gun(1, 100, 20, false);
  m.run_frame();
  // The light gun carries a wake + Fast batch contract (wake_slot /
  // fs_advance_chars dispatch it), so plugging no longer degrades the tier.
  EXPECT_EQ(m.effective_run_tier(), subcycle::Machine::RunTier::Fast);
  for (int i = 0; i < 5; ++i) m.run_frame();
  EXPECT_EQ(m.effective_run_tier(), subcycle::Machine::RunTier::Fast);
}

TEST(TierPeripheralMatrix, SimpleExpansionsKeepFastTier) {
  const std::vector<uint8_t> rom = read_rom();
  if (rom.size() < 0x8000) GTEST_SKIP() << "rom/cpc6128.rom not found";

  using Plug = void (subcycle::Machine::*)(bool);
  for (Plug plug :
       {&subcycle::Machine::set_amdrum, &subcycle::Machine::set_mf2,
        &subcycle::Machine::set_amx_mouse, &subcycle::Machine::set_smartwatch,
        &subcycle::Machine::set_symbiface}) {
    subcycle::Machine m;
    boot_fast(m, rom);
    (m.*plug)(true);
    m.run_frame();
    EXPECT_EQ(m.effective_run_tier(), subcycle::Machine::RunTier::Fast);
    const auto before = m.fast_frames_run();
    for (int i = 0; i < 5; ++i) m.run_frame();
    EXPECT_GT(m.fast_frames_run(), before);
  }
}

TEST(TierPeripheralMatrix, M4DegradesFastToFaithful) {
  const std::vector<uint8_t> rom = read_rom();
  if (rom.size() < 0x8000) GTEST_SKIP() << "rom/cpc6128.rom not found";

  subcycle::Machine m;
  boot_fast(m, rom);
  m.set_m4(true);
  m.run_frame();
  EXPECT_EQ(m.effective_run_tier(), subcycle::Machine::RunTier::Faithful);
}

// KONCPC_ACTIVE keeps the first N devices running: a count the board does not
// have means all, or none.
TEST(ActiveOverride, StaysWithinTheBoard) {
  const auto set = [](const char* value) {
#ifdef _WIN32
    _putenv_s("KONCPC_ACTIVE", value);
#else
    if (*value != '\0')
      setenv("KONCPC_ACTIVE", value, 1);
    else
      unsetenv("KONCPC_ACTIVE");
#endif
  };
  const char* const before = std::getenv("KONCPC_ACTIVE");
  const std::string saved = before != nullptr ? before : "";
  const std::vector<uint8_t> rom(0x8000, 0);
  subcycle::Machine many;
  subcycle::Machine none;
  set("5000");
  const bool built_many = many.build(rom.data(), rom.size());
  set("-3");
  const bool built_none = none.build(rom.data(), rom.size());
  set(saved.c_str());
  ASSERT_TRUE(built_many && built_none);
  EXPECT_EQ(many.active_tick_count(), many.board()->count);
  EXPECT_EQ(none.active_tick_count(), 0);
}
