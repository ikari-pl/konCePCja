// The two [sound] mix settings on their way from CPC to the machine.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <vector>

#include "koncepcja.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"
#include "test_bridge_rom.h"

extern t_CPC CPC;

namespace {

struct Peaks {
  int left = 0;
  int right = 0;
};

class BridgeAudioMixTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(rom_.started());
    CPC.snd_stereo_width = 100;
    CPC.snd_channel_b = 100;
  }
  void TearDown() override {
    CPC.snd_stereo_width = saved_width_;
    CPC.snd_channel_b = saved_channel_b_;
  }

  // A tone at full volume on one channel (0-2), the others silent.
  static void tone_on(int channel) {
    subcycle::Machine& m = *subcycle_bridge_machine();
    m.psg_poke(channel * 2, 100);
    m.psg_poke((channel * 2) + 1, 0);
    m.psg_poke(7, 0x3F & ~(1 << channel));
    m.psg_poke(8 + channel, 15);
  }
  // The last of enough frames for a new mix to be reached and settle.
  static Peaks settled() {
    subcycle::Machine& m = *subcycle_bridge_machine();
    for (int i = 0; i < 60; ++i) {
      subcycle_bridge_debug_sync();
      m.run_frame();
    }
    Peaks p;
    const std::vector<int16_t>& audio = m.audio();
    for (size_t i = 0; i + 1 < audio.size(); i += 2) {
      p.left = std::max(p.left, std::abs(static_cast<int>(audio[i])));
      p.right = std::max(p.right, std::abs(static_cast<int>(audio[i + 1])));
    }
    return p;
  }

  TestBridgeRom rom_{{0xF3, 0x18, 0xFE}};  // DI : JR $
  unsigned int saved_width_ = CPC.snd_stereo_width;
  unsigned int saved_channel_b_ = CPC.snd_channel_b;
};

TEST_F(BridgeAudioMixTest, StereoWidthReachesTheMachine) {
  tone_on(0);
  Peaks const wide = settled();
  ASSERT_GT(wide.left, 2000);
  EXPECT_LT(wide.right, 50) << "A is on the left";

  CPC.snd_stereo_width = 0;
  Peaks const mono = settled();
  EXPECT_NEAR(mono.left, wide.left / 2, wide.left / 20);
  EXPECT_NEAR(mono.right, mono.left, 2);
}

TEST_F(BridgeAudioMixTest, ChannelBReachesTheMachine) {
  tone_on(1);
  Peaks const full = settled();
  ASSERT_GT(full.left, 2000);

  CPC.snd_channel_b = 50;
  Peaks const half = settled();
  EXPECT_NEAR(half.left, full.left / 2, full.left / 20);
  EXPECT_NEAR(half.right, half.left, 2);
}

}  // namespace
