// system.ram_fill: parsing every form the option takes, and what each fills.

#include "ram_fill.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace {

std::vector<uint8_t> fill(const std::string& spec, size_t len = 4096) {
  const auto f = ram_fill_parse(spec);
  EXPECT_TRUE(f.has_value()) << spec;
  std::vector<uint8_t> ram(len, 0x77);
  if (f) ram_fill_apply(*f, ram.data(), ram.size());
  return ram;
}

double set_bit_ratio(const std::vector<uint8_t>& ram) {
  size_t bits = 0;
  for (uint8_t const v : ram)
    for (int b = 0; b < 8; ++b) bits += (v >> b) & 1u;
  return static_cast<double>(bits) / static_cast<double>(ram.size() * 8);
}

}  // namespace

TEST(RamFill, Aa55Alternates) {
  const auto ram = fill("aa55");
  for (size_t i = 0; i < ram.size(); ++i)
    ASSERT_EQ(ram[i], (i & 1) ? 0x55 : 0xAA) << "at " << i;
}

TEST(RamFill, NumericBytes) {
  for (const char* spec : {"0xFF", "255", "0XFF"}) {
    const auto ram = fill(spec);
    for (uint8_t const v : ram) ASSERT_EQ(v, 0xFF) << spec;
  }
  const auto zero = fill("0");
  for (uint8_t const v : zero) ASSERT_EQ(v, 0x00);
}

TEST(RamFill, LeadingZeroIsDecimalNotOctal) {
  for (const auto& [spec, want] :
       {std::pair{"010", 10}, std::pair{"0x10", 16}, std::pair{"08", 8},
        std::pair{"09", 9}, std::pair{"0X1f", 31}}) {
    const auto ram = fill(spec);
    for (uint8_t const v : ram) ASSERT_EQ(v, want) << spec;
  }
  EXPECT_FALSE(ram_fill_parse("0x").has_value());
  EXPECT_FALSE(ram_fill_parse("0x100").has_value());
}

TEST(RamFill, RandIsDeterministicPerSeed) {
  const auto a = fill("rand:42");
  EXPECT_EQ(a, fill("rand:42")) << "the same seed fills the same bytes";
  EXPECT_NE(a, fill("rand:43")) << "another seed fills other bytes";
  // Seed 0 is a seed like any other (the generator's state never sticks at 0).
  const auto z = fill("rand:0");
  EXPECT_NE(z, std::vector<uint8_t>(z.size(), 0));
}

TEST(RamFill, SparseSetsAboutTwoPercentOfTheBitsByDefault) {
  const auto ram = fill("sparse:7", 64 * 1024);
  const double r = set_bit_ratio(ram);
  EXPECT_GT(r, 0.015);
  EXPECT_LT(r, 0.025);
  EXPECT_EQ(ram, fill("sparse:7", 64 * 1024));
  EXPECT_NE(ram, fill("sparse:8", 64 * 1024));
}

TEST(RamFill, SparsePerMille) {
  const auto none = fill("sparse:1:0");
  EXPECT_EQ(none, std::vector<uint8_t>(none.size(), 0x00));
  const auto all = fill("sparse:1:1000");
  EXPECT_EQ(all, std::vector<uint8_t>(all.size(), 0xFF));
  const auto clamped = ram_fill_parse("sparse:1:5000");
  ASSERT_TRUE(clamped.has_value());
  EXPECT_EQ(clamped->permille, 1000u);
  EXPECT_EQ(fill("sparse:1:5000"), all);
  const double r = set_bit_ratio(fill("sparse:3:500", 64 * 1024));
  EXPECT_GT(r, 0.48);
  EXPECT_LT(r, 0.52);
}

TEST(RamFill, MalformedValuesAreRejected) {
  for (const char* spec :
       {"FF", "&FF", "", "256", "-1", " 1", "0xFF junk", "rand:", "rand:x",
        "rand:-3", "rand:99999999999", "sparse:", "sparse:xyz",
        "sparse:1:", "sparse:1:abc", "sparse:1:2:3", "AA55", "random"}) {
    EXPECT_FALSE(ram_fill_parse(spec).has_value()) << "'" << spec << "'";
  }
}

TEST(RamFill, Xorshift32SeedZeroDoesNotStick) {
  // 0x9E3779B9 ^ 0x9E3779B9 == 0: the one seed whose mixed state is 0.
  Xorshift32 rng(0x9E3779B9u);
  EXPECT_NE(rng.next(), 0u);
}
