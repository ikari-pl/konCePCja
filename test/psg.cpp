// Verify the byte and word layouts of the AY registers (#104, beads-ek9b).
// The two-byte envelope begins at odd offset 11. Passing it by reference
// to GoogleTest or dereferencing a word pointer there is undefined.
#include <gtest/gtest.h>

#include <cstddef>

#include "koncepcja.h"

TEST(PsgTest, RegisterAYAlignment) {
  using Registers = decltype(t_PSG::RegisterAY);
  EXPECT_EQ(sizeof(Registers), 16u);

  EXPECT_EQ(offsetof(Registers, TonALo), 0u);
  EXPECT_EQ(offsetof(Registers, TonAHi), 1u);
  EXPECT_EQ(offsetof(Registers, TonA), 0u);
  EXPECT_EQ(sizeof(Registers::TonA), 2u);

  EXPECT_EQ(offsetof(Registers, TonBLo), 2u);
  EXPECT_EQ(offsetof(Registers, TonBHi), 3u);
  EXPECT_EQ(offsetof(Registers, TonB), 2u);
  EXPECT_EQ(sizeof(Registers::TonB), 2u);

  EXPECT_EQ(offsetof(Registers, TonCLo), 4u);
  EXPECT_EQ(offsetof(Registers, TonCHi), 5u);
  EXPECT_EQ(offsetof(Registers, TonC), 4u);
  EXPECT_EQ(sizeof(Registers::TonC), 2u);

  EXPECT_EQ(offsetof(Registers, EnvelopeLo), 11u);
  EXPECT_EQ(offsetof(Registers, EnvelopeHi), 12u);
  EXPECT_EQ(offsetof(Registers, Envelope), 11u);
  EXPECT_EQ(sizeof(Registers::Envelope), 2u);
}
