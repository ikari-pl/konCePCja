/* tier_expansion_test.cpp — AmDrum, AMX mouse, SmartWatch, Multiface II and
 * Symbiface on the fast tiers.
 *
 * Each program exercises one expansion for whole frames and puts what it read
 * on the screen and in the sound; Fast and Wake must leave the picture, the
 * sound and the expansion as the per-cycle board does.
 */

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "hw/device.h"
#include "hw/printer.h"
#include "subcycle/machine.h"
#include "tier_twins.h"

namespace {

using namespace tiertwins;  // NOLINT(google-build-using-namespace)

using Setup = std::function<void(subcycle::Machine&)>;
using EachFrame = std::function<void(subcycle::Machine&, int frame)>;

std::vector<uint8_t> state_of(const Device* d) {
  std::vector<uint8_t> blob(d->state_size(d->self));
  d->save(d->self, blob.data());
  return blob;
}

void expect_same_as_per_cycle(const Rom& rom, Tier tier, const Setup& plug,
                              const EachFrame& host, int frames,
                              const Device* (subcycle::Machine::*device)()
                                  const) {
  Side quick, board;
  for (Side* s : {&quick, &board}) {
    s->start(rom, s == &quick ? tier : Tier::Faithful, /*plus=*/false);
    if (testing::Test::HasFatalFailure()) return;
    plug(s->m);
    s->m.recompose_active();
  }
  ASSERT_EQ(quick.m.effective_run_tier(), tier);
  for (int f = 0; f < frames; ++f) {
    for (Side* s : {&quick, &board}) {
      host(s->m, f);
      s->frame();
    }
    ASSERT_TRUE(same_picture(quick, board)) << "frame " << f;
  }
  EXPECT_TRUE(same_sound(quick, board));
  if (tier == Tier::Fast) {  // stands up to an instruction further on
    EXPECT_GT(quick.m.fast_frames_run(), 0U);
  } else {
    EXPECT_EQ(state_of((quick.m.*device)()), state_of((board.m.*device)()));
  }
}

void no_host(subcycle::Machine& /*m*/, int /*frame*/) {}

class TierExpansion : public testing::TestWithParam<Tier> {};

INSTANTIATE_TEST_SUITE_P(Tiers, TierExpansion,
                         testing::Values(Tier::Fast, Tier::Wake),
                         [](const auto& info) {
                           return info.param == Tier::Fast ? "Fast" : "Wake";
                         });

// Bytes sent back to back, with no other I/O write between the strobes.
TEST_P(TierExpansion, ThePrinterGetsEveryByte) {
  Rom rom;
  rom.put(kBody, {0x01, 0x00, 0xEF, 0x3E, 0x41,  // LD BC,&EF00 : LD A,"A"
                  0xED, 0x79, 0xF6, 0x80,        // OUT (C),A : OR &80
                  0xED, 0x79, 0xE6, 0x7F,        // OUT (C),A : AND &7F
                  0xED, 0x79, 0x3C, 0xFE, 0x5B,  // OUT (C),A : INC A : CP "["
                  0x20, 0xF1, 0xF3, 0x76});      // JR NZ : DI : HALT
  Side s;
  s.start(rom, GetParam(), /*plus=*/false);
  if (HasFatalFailure()) return;
  for (int f = 0; f < 6; ++f) s.frame();
  PrinterEvent ev[64];
  const int n = printer_drain_events(s.m.printer(), ev, 64);
  std::string got;
  for (int i = 0; i < n; ++i) got += static_cast<char>(ev[i].byte);
  EXPECT_EQ(got, "ABCDEFGHIJKLMNOPQRSTUVWXYZ");
}

TEST_P(TierExpansion, AmdrumPlaysTheSameSamples) {
  Rom rom;
  rom.put(kBody, {0x21, 0x00, 0x10,  // LD HL,&1000
                  0x01, 0x00, 0xFF,  // LD BC,&FF00
                  0x7E, 0xED, 0x79,  // LD A,(HL) : OUT (C),A
                  0x23, 0xCB, 0xA4,  // INC HL : RES 4,H
                  0xCB, 0xEC,        // SET 5,H
                  0x16, 0x07,        // LD D,7
                  0x15, 0x20, 0xFD,  // DEC D : JR NZ
                  0x18, 0xF1});      // JR LD A,(HL)
  expect_same_as_per_cycle(
      rom, GetParam(), [](subcycle::Machine& m) { m.set_amdrum(true); },
      no_host, 12, &subcycle::Machine::amdrum);
}

// The mouse moves between two frames, and the program waits for the VSYNC that
// begins one before it reads, so both machines read the same movement.
TEST_P(TierExpansion, AmxMouseCountsTheSameSteps) {
  Rom rom;
  rom.put(kBody, {0x01, 0x82, 0xF7, 0xED, 0x49,  // PPI: port A out
                  0x01, 0x0E, 0xF4, 0xED, 0x49,  // AY register 14
                  0x01, 0xC0, 0xF6, 0xED, 0x49,  // latch it
                  0x0E, 0x00, 0xED, 0x49,        // inactive
                  0x01, 0x92, 0xF7, 0xED, 0x49,  // PPI: port A in
                  0x06, 0xF5, 0xED, 0x78,        // loop: IN A,(&F5xx)
                  0x1F, 0x30, 0xF9,              // RRA : JR NC,loop: VSYNC
                  0x21, 0x00, 0xC0,              // LD HL,&C000
                  0x01, 0x49, 0xF6, 0xED, 0x49,  // read row 9
                  0x06, 0xF4, 0xED, 0x78,        // IN A,(C)
                  0x01, 0x48, 0xF6, 0xED, 0x49,  // row 8: the row is released
                  0x77, 0x2C, 0x20, 0xEE,        // LD (HL),A : INC L : JR NZ
                  0x01, 0x10, 0x7F, 0xED, 0x49,  // border
                  0xE6, 0x1F, 0xF6, 0x40, 0xED, 0x79,  // from the last read
                  0x18, 0xD7});                        // JR loop
  expect_same_as_per_cycle(
      rom, GetParam(), [](subcycle::Machine& m) { m.set_amx_mouse(true); },
      [](subcycle::Machine& m, int f) {
        m.amx_mouse_feed((f * 7 % 23) - 11, (f * 5 % 17) - 8,
                         static_cast<uint8_t>(f / 3 % 8));
      },
      20, &subcycle::Machine::amx);
}

TEST_P(TierExpansion, SymbifaceAnswersTheSame) {
  Rom rom;
  rom.put(kBody, {0x21, 0x00, 0xC0,                    // LD HL,&C000
                  0x01, 0x15, 0xFD, 0xED, 0x69,        // loop: CMOS index = L
                  0x0D, 0xED, 0x78, 0x77,              // read it to the screen
                  0xED, 0x61,                          // write H there
                  0x0E, 0x10, 0xED, 0x78,              // mouse
                  0xAE, 0x77,                          // XOR (HL) : LD (HL),A
                  0x0E, 0x0F, 0xED, 0x78,              // IDE status
                  0x01, 0x10, 0x7F, 0xED, 0x49,        // border
                  0xE6, 0x1F, 0xF6, 0x40, 0xED, 0x79,  // from it
                  0x2C, 0x20, 0xDD, 0x18, 0xDB});      // INC L : JR loop
  std::vector<uint8_t> image(512 * 64, 0x5A);
  expect_same_as_per_cycle(
      rom, GetParam(),
      [&](subcycle::Machine& m) {
        m.set_symbiface(true);
        m.symbiface_attach_ide(0, image.data(), image.size());
      },
      [](subcycle::Machine& m, int f) {
        m.symbiface_mouse_packet(static_cast<uint8_t>(0x40 | (f & 0x3F)));
      },
      12, &subcycle::Machine::symbiface);
}

// The DS1216 under the upper ROM: 64 reads that spell its pattern on A0, then
// 64 that return the time on D0.
TEST_P(TierExpansion, SmartwatchReturnsTheSameTime) {
  Rom rom;
  const uint8_t pattern[8] = {0xC5, 0x3A, 0xA3, 0x5C, 0xC5, 0x3A, 0xA3, 0x5C};
  std::copy(std::begin(pattern), std::end(pattern), rom.bytes.begin() + 0x0300);
  rom.put(kBody, {0x01, 0x81, 0x7F, 0xED, 0x49,  // loop: upper ROM on, mode 1
                  0xDD, 0x21, 0x00, 0x03,        // LD IX,pattern
                  0x26, 0xC0, 0x06, 0x08,        // LD H,&C0 : LD B,8
                  0xDD, 0x5E, 0x00, 0xDD, 0x23,  // LD E,(IX) : INC IX
                  0x0E, 0x08,                    // LD C,8
                  0x7B, 0xE6, 0x01, 0x6F, 0x7E,  // A0 = bit : read
                  0xCB, 0x3B, 0x0D, 0x20, 0xF6,  // SRL E : DEC C : JR NZ
                  0x10, 0xED,                    // DJNZ
                  0x11, 0x00, 0xD0,              // LD DE,&D000
                  0x06, 0x40, 0x2E, 0x04,        // LD B,64 : LD L,4
                  0x7E, 0x12, 0x13, 0x10, 0xFB,  // read, store, count
                  0x01, 0x89, 0x7F, 0xED, 0x49,  // upper ROM off
                  0x7E,                          // a RAM read: no clock
                  0x18, 0xCC});                  // JR loop
  const uint8_t time[8] = {0x25, 0x43, 0x21, 0x15, 0x06, 0x25, 0x12, 0x26};
  expect_same_as_per_cycle(
      rom, GetParam(),
      [&](subcycle::Machine& m) {
        m.set_smartwatch(true);
        m.set_smartwatch_time(time);
      },
      no_host, 12, &subcycle::Machine::smartwatch);

  Side s;
  s.start(rom, GetParam(), /*plus=*/false);
  if (HasFatalFailure()) return;
  s.m.set_smartwatch(true);
  s.m.set_smartwatch_time(time);
  for (int f = 0; f < 12; ++f) s.frame();
  uint8_t read[64];
  s.m.peek_ram_range(0xD000, read, sizeof(read));
  for (int i = 0; i < 64; ++i)
    ASSERT_EQ(read[i] & 1, (time[i / 8] >> (i % 8)) & 1) << "bit " << i;
}

// The program pages the cartridge in and out itself, once a frame; the red
// button then stops it in a HALT and the cartridge's handler runs at &0066.
TEST_P(TierExpansion, MultifacePagesInAndOutTheSame) {
  Rom rom;
  rom.put(kBody, {0x21, 0x00, 0x03, 0x11, 0x00, 0x80,  // to RAM: the
                  0x01, 0x40, 0x00, 0xED, 0xB0,        // cartridge covers this
                  0xC3, 0x00, 0x80});
  rom.put(0x0300, {0xFB,                            // EI
                   0x06, 0xF5, 0xED, 0x78,          // loop: IN A,(&F5xx)
                   0x1F, 0x30, 0xF9,                // RRA : JR NC,loop: VSYNC
                   0xF3,                            // DI
                   0x01, 0xE8, 0xFE, 0xED, 0x49,    // page in
                   0x21, 0x00, 0x20, 0x34, 0x7E,    // INC (&2000) : LD A,(HL)
                   0x0E, 0xEA, 0xED, 0x49,          // page out
                   0x46,                            // LD B,(HL): the ROM below
                   0x32, 0x00, 0xC0, 0x78,          // LD (&C000),A : LD A,B
                   0x32, 0x01, 0xC0,                // LD (&C001),A
                   0xFB, 0x76, 0x76, 0x76,          // EI : HALT six times
                   0x76, 0x76, 0x76, 0x18, 0xD9});  // JR loop
  std::vector<uint8_t> cartridge(0x2000, 0);
  const std::vector<uint8_t> nmi = {
      0xF5, 0xC5, 0x01, 0x10, 0x7F, 0xED, 0x49, 0x3A, 0x01, 0x20,
      0x3C, 0x32, 0x01, 0x20, 0xE6, 0x1F, 0xF6, 0x40, 0xED, 0x79,
      0x01, 0xEA, 0xFE, 0xED, 0x49, 0xC1, 0xF1, 0xED, 0x45};
  std::copy(nmi.begin(), nmi.end(), cartridge.begin() + 0x66);
  rom.put(0x007F, {0xC1, 0xF1, 0xED, 0x45});  // POP BC : POP AF : RETN
  expect_same_as_per_cycle(
      rom, GetParam(),
      [&](subcycle::Machine& m) {
        m.attach_mf2_rom(cartridge.data(), cartridge.size());
        m.set_mf2(true);
      },
      [](subcycle::Machine& m, int f) {
        if (f == 9) m.mf2_stop_button();
      },
      30, &subcycle::Machine::mf2);
}

}  // namespace
