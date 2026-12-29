// Verify the byte and word layouts of the AY registers (#104, beads-ek9b).
// The two-byte envelope begins at odd offset 11. Passing it by reference
// to GoogleTest or dereferencing a word pointer there is undefined.
#include <gtest/gtest.h>

#include <cstddef>
#include <memory>
#include <vector>

#include "chip_view.h"
#include "koncepcja.h"
#include "subcycle/machine.h"
#include "subcycle/psg_scope.h"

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

TEST(PsgTrace, KeepsEveryEdgeAndNonSilentRangeAcrossWrap) {
  subcycle::PsgTrace trace;
  const uint8_t zero[] = {0, 0, 0};
  const uint8_t high[] = {31, 0, 18};
  const uint8_t low[] = {5, 0, 18};
  trace.append(zero, 39999);
  trace.append(high, 1);
  trace.append(low, 3);
  trace.append(zero, 20000);
  trace.finish_frame(39998);
  EXPECT_EQ(trace.start(0, 20000), 39999u);
  EXPECT_EQ(trace.start(1, 20000), 40003u);
  EXPECT_EQ(trace.level(39999, 0), 31);
  EXPECT_EQ(trace.level(40000, 0), 5);
  EXPECT_EQ(trace.history[0][0].low, 2);
  EXPECT_EQ(trace.history[0][0].high, 15);
  EXPECT_EQ(trace.history[0][1].high, 0);
  EXPECT_EQ(trace.history[0][2].low, 9);
}

TEST(PsgTrace, SameToneOnEveryTierWithoutChangingTheMix) {
  using Tier = subcycle::Machine::RunTier;
  std::vector<uint8_t> rom(32768);
  rom[0] = 0x76;
  subcycle::PsgTrace reference;
  for (auto tier : {Tier::Fast, Tier::Wake, Tier::Soldered, Tier::Faithful}) {
    auto machine = std::make_unique<subcycle::Machine>();
    std::vector<uint8_t> fb(subcycle::kFbWidth * subcycle::kFbHeight * 3);
    auto setup = [&] {
      ASSERT_TRUE(machine->build(rom.data(), rom.size()));
      machine->attach_framebuffer(fb.data(), subcycle::kFbWidth,
                                  subcycle::kFbHeight);
      machine->set_run_tier(tier);
      const uint8_t regs[] = {63, 40, 46, 0x8e, 38, 0, 25, 30, 0, 7};
      for (uint8_t i = 0; i < 10; ++i)
        crtc_poke_reg(machine->crtc(), i, regs[i]);
      machine->psg_poke(0, 62);
      machine->psg_poke(7, 0x3e);
      machine->psg_poke(8, 15);
      machine->run_frame();  // settle past the first VSYNC
    };
    setup();
    subcycle::PsgTrace trace;
    machine->set_psg_trace(&trace);
    machine->run_frame();
    ASSERT_GT(trace.ticks, 19000u);
    if (tier == Tier::Fast) {
      reference = trace;
      auto start = trace.start(0, 5000);
      ASSERT_GT(start, 0u);
      EXPECT_EQ(trace.level(start - 1, 0), 0);
      EXPECT_EQ(trace.level(start, 0), 31);
      EXPECT_EQ(trace.level(start + 496, 0), 0);
    } else {
      EXPECT_EQ(trace.ticks, reference.ticks);
      auto edge = trace.start(0, 15000);
      auto ref_edge = reference.start(0, 15000);
      for (unsigned i = 0; i < 15000; ++i) {
        ASSERT_EQ(trace.level(edge + i, 0), reference.level(ref_edge + i, 0))
            << i;
      }
    }
    const auto audio = machine->audio();
    machine = std::make_unique<subcycle::Machine>();
    setup();
    machine->run_frame();
    EXPECT_EQ(audio, machine->audio());
  }
}

TEST(PsgTrace, AllEnvelopeShapesFollowTheDevice) {
  std::vector<uint8_t> storage(psg_state_size());
  auto chip = psg_init(storage.data());
  psg_poke_reg(&chip, 11, 1);
  psg_poke_reg(&chip, 12, 0);
  for (unsigned shape = 0; shape < 16; ++shape) {
    psg_poke_reg(&chip, 13, static_cast<uint8_t>(shape));
    psg_restart_env(&chip);
    for (unsigned i = 0; i < 64; ++i) {
      PsgRegs ps{};
      psg_peek(&chip, &ps);
      ASSERT_EQ(ps.env_level / 2u, subcycle::envelope_step(shape, i))
          << shape << " at " << i;
      for (int tick = 0; tick < 16; ++tick) psg_batch_step(&chip);
    }
  }
}

TEST(PsgTrace, CaptureSleepsWhenTheWindowCloses) {
  audio_scope_reset();
  audio_scope_request();
  EXPECT_NE(nullptr, audio_scope_begin(100));
  EXPECT_NE(nullptr, audio_scope_begin(599));
  EXPECT_EQ(nullptr, audio_scope_begin(600));
  audio_scope_reset();
}
