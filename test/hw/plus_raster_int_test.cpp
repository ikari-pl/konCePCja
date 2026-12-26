/* plus_raster_int_test.cpp — the raster interrupts of a Plus, run on a whole
 * machine: the vector and DCSR bit 7 the ASIC gives for the 52-line interrupt,
 * and the mode/ROM register's interrupt reset with the programmable one.
 * Synthetic cartridges, each run by the per-cycle and by the Fast engine.
 * See docs/hardware/asic-device.md. */

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <vector>

#include "subcycle/machine.h"

namespace {

using Tier = subcycle::Machine::RunTier;

constexpr uint16_t kMain = 0x0200;

struct Cart {
  std::vector<uint8_t> rom =
      std::vector<uint8_t>(static_cast<size_t>(32) * 0x4000, 0);
  void put(uint16_t at, const std::vector<uint8_t>& b) {
    std::copy(b.begin(), b.end(), rom.begin() + at);
  }
};

// Start-up: the firmware's CRTC values, the ASIC unlocked with its register
// page at &4000, then JP &0200 with interrupts off and the stack at &C000.
Cart start_up() {
  Cart c;
  c.put(0x0000, {0xF3, 0x31, 0x00, 0xC0, 0x18, 0x5A});  // DI:LD SP:JR &0060
  c.put(0x0060, {0x21, 0x80, 0x01,                      // LD HL,table
                 0x16, 0x0A,                            // LD D,10
                 0x06, 0xBC, 0x7E, 0xED, 0x79, 0x23,    // select a register
                 0x06, 0xBD, 0x7E, 0xED, 0x79, 0x23,    //   write its value
                 0x15, 0x20, 0xF1,                      // DEC D:JR NZ
                 0x01, 0x00, 0xBC, 0x21, 0x00, 0x01,    // unlock
                 0x1E, 0x11,                            // LD E,17
                 0x7E, 0xED, 0x79, 0x23, 0x1D, 0x20, 0xF9,
                 0x01, 0x00, 0x7F, 0x3E, 0xB8, 0xED, 0x79,  // RMR2: page in
                 0xC3, 0x00, 0x02});
  c.put(0x0100, {0xFF, 0x00, 0xFF, 0x77, 0xB3, 0x51, 0xA8, 0xD4, 0x62, 0x39,
                 0x9C, 0x46, 0x2B, 0x15, 0x8A, 0xCD, 0x01});
  c.put(0x0180, {0, 63, 1, 40, 2, 46, 3, 0x8E, 4,  38,
                 5, 0,  6, 25, 7, 30, 9, 7,    12, 0x30});
  return c;
}

struct Result {
  uint8_t ram[16];  // &9000-&900F
  uint32_t fast_frames;
};

Result run(const Cart& c, Tier tier, int frames) {
  subcycle::Machine m;
  EXPECT_TRUE(m.build(c.rom.data(), 0x8000));
  m.attach_cartridge(c.rom.data(), c.rom.size());
  m.set_asic(true);
  std::vector<uint8_t> fb(
      static_cast<size_t>(subcycle::kFbWidth) * subcycle::kFbHeight * 3, 0);
  m.attach_framebuffer(fb.data(), subcycle::kFbWidth, subcycle::kFbHeight);
  m.set_run_tier(tier);
  for (int i = 0; i < frames; ++i) m.run_frame();
  Result r{};
  for (uint16_t i = 0; i < 16; ++i)
    r.ram[i] = m.peek_mem(static_cast<uint16_t>(0x9000 + i));
  r.fast_frames = m.fast_frames_run();
  return r;
}

// Wait past the programmed raster line of the next frame with interrupts off,
// `extra` microseconds longer, reset the interrupt through the mode/ROM
// register, then enable interrupts for a moment. (&9000) counts them.
Cart discard_cart(int extra) {
  Cart c = start_up();
  c.put(0x0038, {0xF5, 0x3A, 0x00, 0x90, 0x3C, 0x32, 0x00, 0x90, 0xF1, 0xC9});
  std::vector<uint8_t> p = {0xED, 0x56,                    // IM 1
                            0x3E, 0x64, 0x32, 0x00, 0x68,  // PRI = 100
                            0xFB, 0x76, 0xFB, 0x76,        // a stale one, 100
                            0xAF, 0x32, 0x00, 0x90,        // (&9000) = 0
                            0x01, 0xD0, 0x0A,              // LD BC,2768
                            0x0B, 0x78, 0xB1, 0x20, 0xFB,  // 7 us each
                            0x01, 0x00, 0x7F, 0x3E, 0x99};
  p.insert(p.end(), static_cast<size_t>(extra), 0x00);  // NOPs
  p.insert(p.end(), {0xED, 0x79,                        // OUT (C),&99
                     0xFB, 0, 0, 0, 0, 0xF3,            // EI .. DI
                     0x3E, 0x01, 0x32, 0x01, 0x90,      // (&9001) = done
                     0x18, 0xFE});
  c.put(kMain, p);
  return c;
}

}  // namespace

// The ASIC always supplies the vector: for the CPC's 52-line interrupt as for
// the programmable one it is the raster source's (IVR | 6), and the
// acknowledge sets DCSR bit 7 (Arnold V specs, "Interrupt service").
TEST(PlusRasterInt, The52LineInterruptHasTheRasterVector) {
  Cart c = start_up();
  // Table at &A000: vector &36 -> &0140, &FF -> &0160.
  c.put(kMain, {0x3E, 0x31, 0x32, 0x05, 0x68,              // IVR = &31
                0x21, 0x40, 0x01, 0x22, 0x36, 0xA0,        // (&A036) = &0140
                0x21, 0x60, 0x01, 0x22, 0xFF, 0xA0,        // (&A0FF) = &0160
                0x3E, 0xA0, 0xED, 0x47, 0xED, 0x5E, 0xFB,  // I = &A0:IM 2:EI
                0x76, 0x18, 0xFD});                        // HALT:JR
  c.put(0x0140, {0x21, 0x00, 0x90, 0x34, 0x3A, 0x0F, 0x6C, 0x32, 0x02, 0x90,
                 0xFB, 0xC9});
  c.put(0x0160, {0x21, 0x01, 0x90, 0x34, 0xFB, 0xC9});
  for (const Tier tier : {Tier::Faithful, Tier::Wake, Tier::Fast}) {
    SCOPED_TRACE(static_cast<int>(tier));
    const Result r = run(c, tier, 6);
    if (tier == Tier::Fast) EXPECT_GT(r.fast_frames, 0U);
    EXPECT_GE(r.ram[0], 24) << "raster vector: six a frame";
    EXPECT_EQ(r.ram[1], 0) << "interrupts taken through a floating bus";
    EXPECT_EQ(r.ram[2], 0x80) << "DCSR bit 7: a raster interrupt";
  }
}

// A programmable raster interrupt that is waiting is dropped by bit 4 of the
// mode/ROM register, as the 52-line one is.
TEST(PlusRasterInt, TheRomRegisterDropsAWaitingInterrupt) {
  for (const Tier tier : {Tier::Faithful, Tier::Wake, Tier::Fast}) {
    SCOPED_TRACE(static_cast<int>(tier));
    const Result r = run(discard_cart(700), tier, 6);
    ASSERT_EQ(r.ram[1], 1) << "the program did not finish";
    EXPECT_EQ(r.ram[0], 0) << "the discarded interrupt was taken";
  }
}

// The same around the microsecond in which the next frame's interrupt comes:
// a reset before it leaves it alone, one after it drops it, and both engines
// put the boundary in the same place.
TEST(PlusRasterInt, TheResetAndTheInterruptMeetInTheSameMicrosecond) {
  int taken = 0;
  for (int extra = 544; extra < 558; ++extra) {
    SCOPED_TRACE(extra);
    const Cart c = discard_cart(extra);
    const Result per_cycle = run(c, Tier::Wake, 5);
    const Result fast = run(c, Tier::Fast, 5);
    ASSERT_EQ(per_cycle.ram[1], 1) << "the program did not finish";
    EXPECT_EQ(fast.ram[0], per_cycle.ram[0]);
    taken += per_cycle.ram[0];
  }
  EXPECT_GT(taken, 0) << "no reset came before the interrupt";
  EXPECT_LT(taken, 14) << "no reset came after it";
}
