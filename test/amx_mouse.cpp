#include "amx_mouse.h"

#include <gtest/gtest.h>

// The host side of the AMX mouse: amx_mouse_update() turns SDL and IPC motion
// into whole mickeys. What the CPC reads of them is test/hw/amx_test.cpp.
class AmxMouseTest : public ::testing::Test {
 protected:
  void SetUp() override { amx_mouse_reset(); }
};

TEST_F(AmxMouseTest, ResetClearsState) {
  amx_mouse_update(5.0f, -3.0f, 0x07);
  amx_mouse_reset();
  EXPECT_EQ(0, g_amx_mouse.mickey_x);
  EXPECT_EQ(0, g_amx_mouse.mickey_y);
  EXPECT_EQ(0, g_amx_mouse.buttons);
  EXPECT_NEAR(0.0f, g_amx_mouse.accum_x, 1e-6f);
  EXPECT_NEAR(0.0f, g_amx_mouse.accum_y, 1e-6f);
}

TEST_F(AmxMouseTest, WholePixelMotionAccumulatesMickeys) {
  amx_mouse_update(5.0f, 3.0f, 0);
  EXPECT_EQ(5, g_amx_mouse.mickey_x);
  EXPECT_EQ(3, g_amx_mouse.mickey_y);
  // Subsequent motion adds to the pending mickey counters.
  amx_mouse_update(-2.0f, -1.0f, 0);
  EXPECT_EQ(3, g_amx_mouse.mickey_x);
  EXPECT_EQ(2, g_amx_mouse.mickey_y);
}

TEST_F(AmxMouseTest, SubPixelMotionAccumulatesUntilWhole) {
  amx_mouse_update(0.4f, 0.0f, 0);
  EXPECT_EQ(0, g_amx_mouse.mickey_x);  // 0.4 — no whole mickey yet
  amx_mouse_update(0.4f, 0.0f, 0);
  EXPECT_EQ(0, g_amx_mouse.mickey_x);  // 0.8 — still none
  amx_mouse_update(0.4f, 0.0f, 0);
  EXPECT_EQ(1, g_amx_mouse.mickey_x);  // 1.2 — one mickey, 0.2 carried over
  EXPECT_NEAR(0.2f, g_amx_mouse.accum_x, 1e-3f);
}
