#pragma once

/* tier_twins.h — two machines on different run tiers, running one program from
 * power-on out of their own 32K ROM: no firmware, no hand-over, so nothing but
 * the tier can make them differ. */

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <vector>

#include "hw/asic.h"
#include "subcycle/machine.h"

namespace tiertwins {

using Tier = subcycle::Machine::RunTier;

constexpr uint16_t kIsr = 0x0038;
constexpr uint16_t kBody = 0x0200;  // the test's own code

struct Rom {
  std::vector<uint8_t> bytes = std::vector<uint8_t>(0x8000);

  void put(uint16_t at, std::initializer_list<uint8_t> code) {
    std::copy(code.begin(), code.end(), bytes.begin() + at);
  }

  // Sets up a 50 Hz screen in mode 1 with a different ink for every pen and a
  // screenful of varied bytes, then falls into kBody with interrupts off. The
  // interrupt handler changes the border, so that the picture shows when each
  // interrupt was taken.
  Rom() {
    uint32_t lfsr = 0xACE1;  // varied bytes to fill the screen with
    for (size_t i = 0x1000; i < bytes.size(); ++i) {
      lfsr = (lfsr >> 1) ^ ((0U - (lfsr & 1)) & 0xB400);
      bytes[i] = static_cast<uint8_t>(lfsr);
    }
    put(0x0000, {0xF3, 0xED, 0x56,        // DI : IM 1
                 0x31, 0x00, 0xC0,        // LD SP,&C000
                 0xC3, 0x00, 0x01});      // JP &0100
    put(kIsr, {0x08, 0xD9,                // EX AF,AF' : EXX
               0x01, 0x10, 0x7F,          // LD BC,&7F10 (border)
               0xED, 0x49,                // OUT (C),C
               0x1C, 0x7B,                // INC E : LD A,E
               0xE6, 0x0F, 0xF6, 0x40,    // AND 15 : OR &40
               0xED, 0x79,                // OUT (C),A
               0xD9, 0x08, 0xFB, 0xC9});  // EXX : EX AF,AF' : EI : RET
    put(0x0100, {0x21, 0x80, 0x01,        // LD HL,table
                 0x01, 0x00, 0xBC,        // LD BC,&BC00
                 0xED, 0x49, 0x04,        // OUT (C),C : INC B
                 0x7E, 0xED, 0x79,        // LD A,(HL) : OUT (C),A
                 0x23, 0x05, 0x0C, 0x79,  // INC HL : DEC B : INC C : LD A,C
                 0xFE, 0x0E, 0x20, 0xF2,  // CP 14 : JR NZ
                 0x01, 0x10, 0x7F,        // LD BC,&7F10
                 0xED, 0x49, 0x79,        // OUT (C),C : LD A,C
                 0xF6, 0x40, 0xED, 0x79,  // OR &40 : OUT (C),A
                 0x0D, 0xF2, 0x17, 0x01,  // DEC C : JP P
                 0x01, 0x89, 0x7F,        // LD BC,&7F89: mode 1, no upper ROM
                 0xED, 0x49,              // OUT (C),C
                 0x21, 0x00, 0x10,        // LD HL,&1000
                 0x11, 0x00, 0xC0,        // LD DE,&C000
                 0x01, 0x00, 0x30,        // LD BC,&3000
                 0xED, 0xB0,              // LDIR
                 0xC3, 0x00, 0x02});      // JP kBody
    put(0x0180, {63, 40, 46, 0x8E, 38, 0, 25, 30, 0, 7, 0, 0, 0x30, 0});
  }
};

struct Side {
  subcycle::Machine m;
  std::vector<uint8_t> fb = std::vector<uint8_t>(
      static_cast<size_t>(subcycle::kFbWidth) * subcycle::kFbHeight * 3);
  std::vector<int16_t> audio;

  void start(const Rom& rom, Tier tier, bool plus) {
    ASSERT_TRUE(m.build(rom.bytes.data(), rom.bytes.size()));
    m.attach_framebuffer(fb.data(), subcycle::kFbWidth, subcycle::kFbHeight);
    m.set_asic(plus);
    if (plus) asic_set_locked(m.asic(), 0);
    m.set_run_tier(tier);
    m.recompose_active();
    ASSERT_EQ(m.effective_run_tier(), tier);
  }

  void frame() {
    m.run_frame();
    audio.insert(audio.end(), m.audio().begin(), m.audio().end());
  }
};

inline testing::AssertionResult same_picture(const Side& a, const Side& b) {
  const auto diff = std::mismatch(a.fb.begin(), a.fb.end(), b.fb.begin());
  if (diff.first == a.fb.end()) return testing::AssertionSuccess();
  const auto pixel = (diff.first - a.fb.begin()) / 3;
  return testing::AssertionFailure()
         << "first difference at row " << pixel / subcycle::kFbWidth << ", x "
         << pixel % subcycle::kFbWidth;
}

// A frame may end some cycles later on one tier than on another, so the sound
// is compared as one stream.
inline testing::AssertionResult same_sound(const Side& a, const Side& b) {
  const size_t common = std::min(a.audio.size(), b.audio.size());
  const auto end = a.audio.begin() + static_cast<std::ptrdiff_t>(common);
  const auto diff = std::mismatch(a.audio.begin(), end, b.audio.begin());
  if (diff.first == end) return testing::AssertionSuccess();
  return testing::AssertionFailure()
         << "first difference at sample " << diff.first - a.audio.begin();
}

}  // namespace tiertwins
