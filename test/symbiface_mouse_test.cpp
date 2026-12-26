/* symbiface_mouse_test.cpp - the host side of the Symbiface II PS/2 mouse:
 * SDL and IPC motion turned into the packets the board's FIFO serves. */
#include <gtest/gtest.h>

#include "symbiface.h"

namespace {

class SymbifaceMouseTest : public testing::Test {
 protected:
  void SetUp() override { g_symbiface.mouse = SF2_Mouse{}; }
  void TearDown() override { g_symbiface.mouse = SF2_Mouse{}; }

  // The motion queued for one axis (mode 1 = X, 2 = Y), summed.
  static int queued(int mode) {
    const SF2_Mouse& m = g_symbiface.mouse;
    int sum = 0;
    for (int i = m.tail; i != m.head; i = (i + 1) % SF2_Mouse::FIFO_SIZE) {
      if ((m.fifo[i] >> 6) != mode) continue;
      const int v = m.fifo[i] & 0x3F;
      sum += v >= 32 ? v - 64 : v;
    }
    return sum;
  }
};

}  // namespace

TEST_F(SymbifaceMouseTest, FastMotionIsSplitNotCut) {
  symbiface_mouse_update(100.0F, 0.0F, 0);
  EXPECT_EQ(queued(1), 100);
  symbiface_mouse_update(-250.0F, 70.0F, 0);
  EXPECT_EQ(queued(1), -150);
  EXPECT_EQ(queued(2), -70) << "SF2 Y points up";
}

TEST_F(SymbifaceMouseTest, SubPixelMotionAddsUp) {
  for (int i = 0; i < 8; ++i) symbiface_mouse_update(0.25F, 0.0F, 0);
  EXPECT_EQ(queued(1), 2);
}
