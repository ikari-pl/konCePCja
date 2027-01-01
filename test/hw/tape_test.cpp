/* tape_test.cpp — the cassette deck Device (src/hw/tape): a synthesized CDT
 * plays onto the rdata wire; the test DECODES the wire back (pilot count,
 * sync, bit pulse-pairs) and must recover the bytes exactly, with pulse
 * durations matching the spec's 7/32 time base. Line-in mode follows the
 * host level under motor gating. See docs/hardware/tape-device.md. */

#include "hw/tape.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <vector>

#include "hw/board.h"

namespace {

std::vector<uint8_t> cdt_std_block(const std::vector<uint8_t>& payload,
                                   uint16_t pause_ms) {
  std::vector<uint8_t> c = {'Z', 'X', 'T', 'a', 'p', 'e', '!', 0x1a, 1, 20};
  c.push_back(0x10);
  c.push_back(pause_ms & 0xFF);
  c.push_back(pause_ms >> 8);
  c.push_back(payload.size() & 0xFF);
  c.push_back(payload.size() >> 8);
  c.insert(c.end(), payload.begin(), payload.end());
  return c;
}

struct Pulse {
  uint8_t level;
  uint32_t cycles;
};

// Run the deck standalone with the motor relay held on; record the wire.
std::vector<Pulse> record(const Device& dev, long max_cycles) {
  std::vector<Pulse> pulses;
  Bus in = bus_resting();
  in.tape.motor = true;
  uint8_t prev = 0;
  uint32_t run = 0;
  for (long i = 0; i < max_cycles; ++i) {
    Bus out = bus_resting();
    dev.tick(dev.self, &in, &out);
    const uint8_t lv = out.tape.rdata ? 1 : 0;
    if (lv != prev) {
      pulses.push_back(Pulse{prev, run});
      prev = lv;
      run = 0;
    }
    run++;
    TapeRegs r{};
    tape_peek(&dev, &r);
    if (!r.playing && i > 1000) break;  // auto-stopped at end of tape
  }
  return pulses;
}

}  // namespace

TEST(Tape, StandardBlockDecodesBackByteExact) {
  const std::vector<uint8_t> payload = {0xA5, 0x5A, 0xFF, 0x00, 0xCC};
  const std::vector<uint8_t> cdt = cdt_std_block(payload, 0);

  std::vector<uint8_t> mem(tape_state_size());
  Device dev = tape_init(mem.data());
  ASSERT_EQ(tape_attach_cdt(&dev, cdt.data(), cdt.size()), 0);
  tape_play(&dev, 1);

  const std::vector<Pulse> pulses = record(dev, 60'000'000);
  // Flag byte 0xA5 >= 0x80 -> data-block pilot: 3223 pulses of 2168 T-states.
  // 2168 ts * 32/7 = 9910.9 master cycles: integer accumulation gives
  // 9910/9911.
  ASSERT_GE(pulses.size(), 3223u + 2 + payload.size() * 16);
  for (int i = 1; i < 3223; ++i)
    EXPECT_NEAR(pulses[i].cycles, 9911, 2) << "pilot pulse " << i;
  // Sync pair: 667 and 735 ts.
  EXPECT_NEAR(pulses[3223].cycles, 667 * 32 / 7, 2);
  EXPECT_NEAR(pulses[3224].cycles, 735 * 32 / 7, 2);
  // Bits: pulse PAIRS, 855 ts (0) vs 1710 ts (1); threshold between them.
  std::vector<uint8_t> decoded;
  size_t p = 3225;
  for (size_t byte = 0; byte < payload.size(); ++byte) {
    uint8_t v = 0;
    for (int bit = 0; bit < 8; ++bit) {
      ASSERT_LT(p + 1, pulses.size());
      const bool one = pulses[p].cycles > 5800;  // midpoint of 3909/7817
      EXPECT_NEAR(pulses[p].cycles, pulses[p + 1].cycles, 3)
          << "pulse pair symmetric";
      v = static_cast<uint8_t>((v << 1) | (one ? 1 : 0));
      p += 2;
    }
    decoded.push_back(v);
  }
  EXPECT_EQ(decoded, payload) << "the wire carries the bytes, byte-exact";
  TapeRegs r{};
  tape_peek(&dev, &r);
  EXPECT_EQ(r.playing, 0) << "auto-stop at end of tape";
  EXPECT_EQ(r.error, 0);
}

// An unknown block id must LATCH the error flag and stop — the deck never
// guesses a block length (tape.cpp start_block default, spec §3). Currently
// only the 0x10 path was exercised.
TEST(Tape, UnknownBlockLatchesErrorAndStops) {
  std::vector<uint8_t> cdt = {'Z', 'X', 'T', 'a', 'p', 'e', '!', 0x1a, 1, 20};
  cdt.push_back(0x99);  // no such block id
  cdt.push_back(0x00);
  cdt.push_back(0x00);
  std::vector<uint8_t> mem(tape_state_size());
  Device dev = tape_init(mem.data());
  ASSERT_EQ(tape_attach_cdt(&dev, cdt.data(), cdt.size()), 0);
  tape_play(&dev, 1);
  record(dev, 100'000);  // a few ticks: start_block runs and bails
  TapeRegs r{};
  tape_peek(&dev, &r);
  EXPECT_EQ(r.error, 1) << "unknown block latched the error";
  EXPECT_EQ(r.playing, 0) << "and stopped the deck";
}

// A 0x20 pause block with ms == 0 is the TZX "Stop the tape" marker: clean
// halt, NOT an error (distinguishes it from the unknown-block path above).
TEST(Tape, StopBlockHaltsWithoutError) {
  std::vector<uint8_t> cdt = {'Z', 'X', 'T', 'a', 'p', 'e', '!', 0x1a, 1, 20};
  cdt.push_back(0x20);  // pause/stop
  cdt.push_back(0x00);  // ms = 0 → stop
  cdt.push_back(0x00);
  std::vector<uint8_t> mem(tape_state_size());
  Device dev = tape_init(mem.data());
  ASSERT_EQ(tape_attach_cdt(&dev, cdt.data(), cdt.size()), 0);
  tape_play(&dev, 1);
  record(dev, 100'000);
  TapeRegs r{};
  tape_peek(&dev, &r);
  EXPECT_EQ(r.playing, 0) << "the stop marker halted the deck";
  EXPECT_EQ(r.error, 0) << "a clean stop is not an error";
}

// A 0x11 turbo-speed block carries its own timings; the wire must honour them.
// Build one with the standard pilot period (2168 ts) and a short pilot, then
// confirm it plays (pilot pulses at 2168 ts ≈ 9911 master cycles), error-free.
TEST(Tape, TurboBlockHonoursItsOwnTimings) {
  auto w16 = [](std::vector<uint8_t>& c, uint16_t v) {
    c.push_back(v & 0xFF);
    c.push_back(v >> 8);
  };
  std::vector<uint8_t> cdt = {'Z', 'X', 'T', 'a', 'p', 'e', '!', 0x1a, 1, 20};
  cdt.push_back(0x11);
  w16(cdt, 2168);    // pilot pulse length
  w16(cdt, 667);     // sync1
  w16(cdt, 735);     // sync2
  w16(cdt, 855);     // bit-0 pulse
  w16(cdt, 1710);    // bit-1 pulse
  w16(cdt, 200);     // pilot pulse count
  cdt.push_back(8);  // last-byte used bits
  w16(cdt, 0);       // pause after
  cdt.push_back(1);  // data length (3 bytes, little-endian)
  cdt.push_back(0);
  cdt.push_back(0);
  cdt.push_back(0xFF);  // one data byte

  std::vector<uint8_t> mem(tape_state_size());
  Device dev = tape_init(mem.data());
  ASSERT_EQ(tape_attach_cdt(&dev, cdt.data(), cdt.size()), 0);
  tape_play(&dev, 1);
  const std::vector<Pulse> pulses = record(dev, 20'000'000);
  ASSERT_GE(pulses.size(), 200u) << "the turbo pilot tone played";
  for (int i = 1; i < 50; ++i)
    EXPECT_NEAR(pulses[i].cycles, 2168 * 32 / 7, 2)
        << "pilot pulse honours the block's own 2168-ts period";
  TapeRegs r{};
  tape_peek(&dev, &r);
  EXPECT_EQ(r.error, 0) << "the turbo block decoded without error";
}

namespace {
void w16(std::vector<uint8_t>& c, uint16_t v) {
  c.push_back(v & 0xFF);
  c.push_back(v >> 8);
}
std::vector<uint8_t> tzx_header() {
  return {'Z', 'X', 'T', 'a', 'p', 'e', '!', 0x1a, 1, 20};
}
std::vector<Pulse> play(const std::vector<uint8_t>& cdt, Device& dev,
                        std::vector<uint8_t>& mem) {
  mem.assign(tape_state_size(), 0);
  dev = tape_init(mem.data());
  EXPECT_EQ(tape_attach_cdt(&dev, cdt.data(), cdt.size()), 0);
  tape_play(&dev, 1);
  return record(dev, 20'000'000);
}
}  // namespace

// A 0x12 pure-tone block: pilot_count pulses of the given period, no data.
TEST(Tape, PureToneBlockPlaysThePilotCount) {
  std::vector<uint8_t> cdt = tzx_header();
  cdt.push_back(0x12);
  w16(cdt, 2168);  // tone pulse length
  w16(cdt, 50);    // number of pulses
  std::vector<uint8_t> mem;
  Device dev{};
  const std::vector<Pulse> pulses = play(cdt, dev, mem);
  ASSERT_GE(pulses.size(), 50u) << "the pure tone played its pulses";
  for (int i = 1; i < 40; ++i)
    EXPECT_NEAR(pulses[i].cycles, 2168 * 32 / 7, 2) << "tone period honoured";
  TapeRegs r{};
  tape_peek(&dev, &r);
  EXPECT_EQ(r.error, 0);
}

// A 0x13 pulse-sequence block: explicit per-pulse lengths appear on the wire.
TEST(Tape, PulseSequenceBlockEmitsEachExplicitPulse) {
  std::vector<uint8_t> cdt = tzx_header();
  cdt.push_back(0x13);
  cdt.push_back(3);  // three pulses
  w16(cdt, 1000);
  w16(cdt, 2000);
  w16(cdt, 3000);
  std::vector<uint8_t> mem;
  Device dev{};
  const std::vector<Pulse> pulses = play(cdt, dev, mem);
  ASSERT_GE(pulses.size(), 3u);
  EXPECT_NEAR(pulses[0].cycles, 1000 * 32 / 7, 2);
  EXPECT_NEAR(pulses[1].cycles, 2000 * 32 / 7, 2);
  EXPECT_NEAR(pulses[2].cycles, 3000 * 32 / 7, 2);
  TapeRegs r{};
  tape_peek(&dev, &r);
  EXPECT_EQ(r.error, 0);
}

// A 0x14 pure-data block: straight into data bits (no pilot/sync). One 0xFF
// byte → eight '1' bits, each a pulse pair of the bit-1 period.
TEST(Tape, PureDataBlockClocksBitsWithoutAPilot) {
  std::vector<uint8_t> cdt = tzx_header();
  cdt.push_back(0x14);
  w16(cdt, 855);     // bit-0 pulse
  w16(cdt, 1710);    // bit-1 pulse
  cdt.push_back(8);  // last-byte used bits
  w16(cdt, 0);       // pause
  cdt.push_back(1);  // data length = 1 (3 bytes LE)
  cdt.push_back(0);
  cdt.push_back(0);
  cdt.push_back(0xFF);  // 8 one-bits
  std::vector<uint8_t> mem;
  Device dev{};
  const std::vector<Pulse> pulses = play(cdt, dev, mem);
  ASSERT_GE(pulses.size(), 16u) << "8 one-bits × 2 pulses each, no pilot";
  EXPECT_NEAR(pulses[0].cycles, 1710 * 32 / 7, 2) << "first bit is a '1'";
  EXPECT_NEAR(pulses[1].cycles, pulses[0].cycles, 3) << "the pair is symmetric";
  TapeRegs r{};
  tape_peek(&dev, &r);
  EXPECT_EQ(r.error, 0);
}

TEST(Tape, MotorGatesPlaybackAndLineInFollowsHostLevel) {
  const std::vector<uint8_t> cdt = cdt_std_block({0x00}, 0);
  std::vector<uint8_t> mem(tape_state_size());
  Device dev = tape_init(mem.data());
  ASSERT_EQ(tape_attach_cdt(&dev, cdt.data(), cdt.size()), 0);
  tape_play(&dev, 1);

  // Motor OFF: the timeline must not advance (firmware owns the relay).
  Bus in = bus_resting();
  in.tape.motor = false;
  Bus out = bus_resting();
  TapeRegs before{}, after{};
  tape_peek(&dev, &before);
  for (int i = 0; i < 100000; ++i) dev.tick(dev.self, &in, &out);
  tape_peek(&dev, &after);
  EXPECT_EQ(before.level, after.level) << "no pulses while the relay is off";

  // Stop partway through a high pilot pulse (about 9911 cycles per pulse).
  in.tape.motor = true;
  for (int i = 0; i < 12000; ++i) dev.tick(dev.self, &in, &out);
  ASSERT_TRUE(out.tape.rdata);

  // Line-in: rdata follows the host level, still motor-gated.
  tape_line_mode(&dev, 1);
  tape_line_level(&dev, 1);
  dev.tick(dev.self, &in, &out);
  EXPECT_TRUE(out.tape.rdata) << "line level passes through with motor on";
  in.tape.motor = false;
  dev.tick(dev.self, &in, &out);
  EXPECT_FALSE(out.tape.rdata) << "a real deck wired to the DIN goes quiet";

  // Hold low for longer than a pulse. The CDT resumes where it stopped.
  in.tape.motor = true;
  tape_line_level(&dev, 0);
  for (int i = 0; i < 12000; ++i) dev.tick(dev.self, &in, &out);
  tape_peek(&dev, &after);
  EXPECT_EQ(0, after.level);
  tape_line_mode(&dev, 0);
  tape_peek(&dev, &after);
  EXPECT_EQ(1, after.level);
  int remaining = 0;
  do {
    dev.tick(dev.self, &in, &out);
    ++remaining;
  } while (out.tape.rdata && remaining < 12000);
  EXPECT_NEAR(remaining, 2 * 9911 - 12000, 2);
}

TEST(Tape, DirectRecordingBlockDrivesLevelsSampleExact) {
  // 0x15 direct recording (the .voc mirror path): each data bit IS the line
  // level, held for the block's t-states-per-sample — no pulse pairs.
  std::vector<uint8_t> cdt = {'Z', 'X', 'T', 'a', 'p', 'e', '!', 0x1a, 1, 20};
  const uint16_t tst = 500;
  const std::vector<uint8_t> samples = {0xF0, 0xAA};  // 11110000 10101010
  cdt.push_back(0x15);
  cdt.push_back(tst & 0xFF);
  cdt.push_back(tst >> 8);
  cdt.push_back(0);  // no trailing pause
  cdt.push_back(0);
  cdt.push_back(8);  // all bits of the last byte used
  cdt.push_back(samples.size() & 0xFF);
  cdt.push_back(0);
  cdt.push_back(0);
  cdt.insert(cdt.end(), samples.begin(), samples.end());

  std::vector<uint8_t> mem(tape_state_size());
  Device dev = tape_init(mem.data());
  ASSERT_EQ(tape_attach_cdt(&dev, cdt.data(), cdt.size()), 0);
  tape_play(&dev, 1);

  const std::vector<Pulse> pulses = record(dev, 1'000'000);
  TapeRegs r{};
  tape_peek(&dev, &r);
  EXPECT_EQ(r.error, 0) << "0x15 must play, not stop the deck in error";

  const uint32_t one = tst * 32 / 7;  // one sample on the wire
  ASSERT_GE(pulses.size(), 10u);
  EXPECT_EQ(pulses[1].level, 1);  // 1111 — one long high run
  EXPECT_NEAR(pulses[1].cycles, 4 * one, 12);
  EXPECT_EQ(pulses[2].level, 0);  // 0000 — one long low run
  EXPECT_NEAR(pulses[2].cycles, 4 * one, 12);
  for (int i = 3; i < 10; ++i) {  // 10101010 alternates sample by sample
    EXPECT_EQ(pulses[i].level, (i % 2) ? 1 : 0) << "sample " << i;
    EXPECT_NEAR(pulses[i].cycles, one, 6) << "sample " << i;
  }
}

namespace {

TapeRegs deck(const Device& dev) {
  TapeRegs r{};
  tape_peek(&dev, &r);
  return r;
}

// Clock the deck, motor on, for `cycles`; the level it ends at.
uint8_t run_deck(const Device& dev, long cycles) {
  Bus in = bus_resting();
  in.tape.motor = true;
  Bus out = bus_resting();
  for (long i = 0; i < cycles; ++i) dev.tick(dev.self, &in, &out);
  return out.tape.rdata ? 1 : 0;
}

void tone(std::vector<uint8_t>& c, uint16_t length, uint16_t count) {
  c.push_back(0x12);
  w16(c, length);
  w16(c, count);
}

constexpr uint32_t cycles_of(uint32_t tstates) { return tstates * 32 / 7; }

}  // namespace

// The edge that ends a block's last pulse is one the loader waits for: a pause
// holds the level it leads to for 1 ms, and only then is the line low.
TEST(Tape, PauseKeepsTheLastEdgeForOneMillisecond) {
  std::vector<uint8_t> cdt = tzx_header();
  tone(cdt, 1000, 1);  // one low pulse, then the edge up
  cdt.push_back(0x20);
  w16(cdt, 10);
  tone(cdt, 1000, 2);
  std::vector<uint8_t> mem;
  Device dev{};
  const std::vector<Pulse> pulses = play(cdt, dev, mem);
  ASSERT_GE(pulses.size(), 3u);
  EXPECT_NEAR(pulses[0].cycles, cycles_of(1000), 3);
  EXPECT_EQ(pulses[1].level, 1);
  EXPECT_NEAR(pulses[1].cycles, 16000, 3) << "the edge must be heard";
  EXPECT_EQ(pulses[2].level, 0);
  EXPECT_NEAR(pulses[2].cycles, (9 * 16000) + cycles_of(1000), 6)
      << "low for the rest of the pause, and the next block starts low";
}

// The pause after a block's data is part of that block.
TEST(Tape, ABlockCountsUntilItsPauseEnds) {
  std::vector<uint8_t> cdt = cdt_std_block({0xFF}, 10);
  tone(cdt, 1000, 50);
  std::vector<uint8_t> mem(tape_state_size());
  Device dev = tape_init(mem.data());
  ASSERT_EQ(tape_attach_cdt(&dev, cdt.data(), cdt.size()), 0);
  tape_play(&dev, 1);
  // Pilot, sync, eight one bits, then half the pause.
  run_deck(dev, static_cast<long>(
                    cycles_of((3223 * 2168) + 667 + 735 + (16 * 1710))) +
                    (5 * 16000));
  EXPECT_EQ(deck(dev).block, 0u) << "still in its pause";
  run_deck(dev, 6 * 16000);
  EXPECT_EQ(deck(dev).block, 1u);
}

// A pause block as well, and the one that stops the tape is left behind.
TEST(Tape, PauseBlocksCountOnce) {
  std::vector<uint8_t> cdt = tzx_header();
  cdt.push_back(0x20);
  w16(cdt, 2);
  cdt.push_back(0x20);
  w16(cdt, 0);
  tone(cdt, 1000, 4);
  std::vector<uint8_t> mem(tape_state_size());
  Device dev = tape_init(mem.data());
  ASSERT_EQ(tape_attach_cdt(&dev, cdt.data(), cdt.size()), 0);
  tape_play(&dev, 1);
  run_deck(dev, 16000);
  EXPECT_EQ(deck(dev).block, 0u);
  run_deck(dev, 2 * 16000);
  EXPECT_EQ(deck(dev).playing, 0);
  EXPECT_EQ(deck(dev).block, 2u) << "PLAY goes on after the stop block";
}

// The host's PLAY button follows a deck that stopped by itself.
TEST(Tape, ADeckThatStopsByItselfSaysSo) {
  std::vector<uint8_t> cdt = tzx_header();
  cdt.push_back(0x20);  // stop the tape
  w16(cdt, 0);
  tone(cdt, 1000, 4);
  std::vector<uint8_t> mem(tape_state_size());
  Device dev = tape_init(mem.data());
  ASSERT_EQ(tape_attach_cdt(&dev, cdt.data(), cdt.size()), 0);
  EXPECT_EQ(deck(dev).ended, 0);
  tape_play(&dev, 1);
  run_deck(dev, 10);
  EXPECT_EQ(deck(dev).ended, 1) << "a stop block";
  tape_play(&dev, 0);
  EXPECT_EQ(deck(dev).ended, 0);
  tape_play(&dev, 1);
  EXPECT_EQ(deck(dev).ended, 0) << "PLAY pressed again goes on after it";
  run_deck(dev, static_cast<long>(cycles_of(5000)));
  EXPECT_EQ(deck(dev).playing, 0);
  EXPECT_EQ(deck(dev).ended, 1) << "the end of the tape";
  tape_rewind(&dev);
  EXPECT_EQ(deck(dev).ended, 0);
  tape_seek(&dev, 1);
  tape_play(&dev, 1);
  run_deck(dev, 10);
  tape_play(&dev, 0);
  EXPECT_EQ(deck(dev).ended, 0) << "the user stopped it";
}

TEST(Tape, ALoadedDeckHasNotRunOut) {
  std::vector<uint8_t> cdt = tzx_header();
  tone(cdt, 1000, 4);
  std::vector<uint8_t> mem(tape_state_size());
  Device dev = tape_init(mem.data());
  ASSERT_EQ(tape_attach_cdt(&dev, cdt.data(), cdt.size()), 0);
  tape_play(&dev, 1);
  std::vector<uint8_t> saved(dev.state_size(dev.self));
  dev.save(dev.self, saved.data());
  run_deck(dev, static_cast<long>(cycles_of(5000)));
  ASSERT_EQ(deck(dev).ended, 1);
  dev.load(dev.self, saved.data());
  EXPECT_EQ(deck(dev).playing, 1);
  EXPECT_EQ(deck(dev).ended, 0);
}

// The control and information blocks that are not sound.
TEST(Tape, ControlBlocksDoNotStopTheTape) {
  std::vector<uint8_t> cdt = tzx_header();
  const std::vector<std::vector<uint8_t>> blocks = {
      {0x28, 3, 0, 0xAA, 0xBB, 0xCC},  // select
      {0x2A, 0, 0, 0, 0},              // stop in 48K mode
      {0x34, 0, 0, 0, 0, 0, 0, 0, 0},  // emulation info
      {0x35, 'K', 'e', 'y', ' ', ' ', ' ', ' ', ' ', ' ',  ' ', ' ',
       ' ',  ' ', ' ', ' ', ' ', 2,   0,   0,   0,   0xAA, 0xBB},  // custom
                                                                   // info
      {0x40, 0, 2, 0, 0, 0xAA, 0xBB},                              // snapshot
      {0x5A, 'X', 'T', 'a', 'p', 'e', '!', 0x1A, 1, 20}            // glue
  };
  for (const auto& b : blocks) cdt.insert(cdt.end(), b.begin(), b.end());
  tone(cdt, 1000, 3);
  std::vector<uint8_t> mem;
  Device dev{};
  const std::vector<Pulse> pulses = play(cdt, dev, mem);
  EXPECT_EQ(deck(dev).error, 0);
  ASSERT_GE(pulses.size(), 3u);
  EXPECT_NEAR(pulses[0].cycles, cycles_of(1000), 3);
  EXPECT_EQ(deck(dev).block, 7u);
}

TEST(Tape, ALevelBlockSetsTheSignal) {
  std::vector<uint8_t> cdt = tzx_header();
  for (const uint8_t b : {0x2B, 1, 0, 0, 0, 1}) cdt.push_back(b);
  tone(cdt, 1000, 2);
  std::vector<uint8_t> mem;
  Device dev{};
  const std::vector<Pulse> pulses = play(cdt, dev, mem);
  EXPECT_EQ(deck(dev).error, 0);
  ASSERT_GE(pulses.size(), 2u);
  EXPECT_EQ(pulses[1].level, 1);
  EXPECT_NEAR(pulses[1].cycles, cycles_of(1000), 4) << "high first";
}

TEST(Tape, ALoopPlaysItsBlocksTheGivenNumberOfTimes) {
  std::vector<uint8_t> cdt = tzx_header();
  cdt.push_back(0x24);
  w16(cdt, 300);  // needs both bytes
  tone(cdt, 1000, 1);
  cdt.push_back(0x25);
  tone(cdt, 3000, 1);
  std::vector<uint8_t> mem;
  Device dev{};
  const std::vector<Pulse> pulses = play(cdt, dev, mem);
  EXPECT_EQ(deck(dev).error, 0);
  ASSERT_EQ(pulses.size(), 301u);
  for (size_t i = 0; i < 300; ++i)
    ASSERT_NEAR(pulses[i].cycles, cycles_of(1000), 3) << i;
  EXPECT_NEAR(pulses[300].cycles, cycles_of(3000), 3) << "then what follows";
  EXPECT_EQ(deck(dev).block, 4u);
}

// A loop round nothing audible has no sound to repeat: no hang.
TEST(Tape, ASilentLoopEnds) {
  std::vector<uint8_t> cdt = tzx_header();
  cdt.push_back(0x24);
  w16(cdt, 0xFFFF);
  cdt.push_back(0x21);
  cdt.push_back(1);
  cdt.push_back('x');
  cdt.push_back(0x25);
  cdt.push_back(0x25);  // and an end without a start
  std::vector<uint8_t> mem;
  Device dev{};
  play(cdt, dev, mem);
  EXPECT_EQ(deck(dev).playing, 0);
  EXPECT_EQ(deck(dev).error, 0);
  EXPECT_EQ(deck(dev).block, 4u);
}

// A pulse starts where the last one ended, not on the next whole cycle: over a
// long tone the times still add up.
TEST(Tape, ALongToneDoesNotDrift) {
  std::vector<uint8_t> cdt = tzx_header();
  tone(cdt, 1000, 2001);  // 1000 T-states are 4571.43 cycles
  tone(cdt, 3000, 1);
  std::vector<uint8_t> mem;
  Device dev{};
  const std::vector<Pulse> pulses = play(cdt, dev, mem);
  ASSERT_GE(pulses.size(), 2001u);
  uint64_t total = 0;
  for (size_t i = 1; i < 2001; ++i) total += pulses[i].cycles;
  EXPECT_NEAR(static_cast<double>(total), 2000 * 1000 * 32 / 7.0, 2.0);
}

// A count of zero means none, not 65536 or one.
TEST(Tape, ACountOfZeroPlaysNothing) {
  std::vector<uint8_t> cdt = tzx_header();
  tone(cdt, 1000, 0);
  cdt.insert(cdt.end(), {0x13, 0});
  // Pure data, 8 used bits, no pause, no bytes.
  cdt.insert(cdt.end(), {0x14, 100, 0, 200, 0, 8, 0, 0, 0, 0, 0});
  // Turbo: pilot 100, syncs 500 and 600, bits 100/200, no pilot pulse, no byte.
  cdt.push_back(0x11);
  for (int v : {100, 500, 600, 100, 200, 0}) w16(cdt, static_cast<uint16_t>(v));
  cdt.insert(cdt.end(), {8, 0, 0, 0, 0, 0});
  tone(cdt, 3000, 2);
  std::vector<uint8_t> mem;
  Device dev{};
  const std::vector<Pulse> pulses = play(cdt, dev, mem);
  EXPECT_EQ(deck(dev).error, 0);
  ASSERT_GE(pulses.size(), 3u);
  EXPECT_NEAR(pulses[0].cycles, cycles_of(500), 3);
  EXPECT_NEAR(pulses[1].cycles, cycles_of(600), 3);
  EXPECT_NEAR(pulses[2].cycles, cycles_of(3000), 3);
}

// No bits used in the last byte, or more than it has: all of them.
TEST(Tape, UsedBitsOutsideAByteMeanAllOfThem) {
  for (const uint8_t used : {0, 9, 255}) {
    std::vector<uint8_t> cdt = tzx_header();
    cdt.insert(cdt.end(),
               {0x14, 232, 3, 208, 7, used, 0, 0, 2, 0, 0, 0xF0, 0x0F});
    tone(cdt, 3000, 2);
    std::vector<uint8_t> mem;
    Device dev{};
    const std::vector<Pulse> pulses = play(cdt, dev, mem);
    ASSERT_GE(pulses.size(), 33u) << int{used};
    for (size_t i = 0; i < 32; ++i) {
      const bool one = i < 8 || i >= 24;
      EXPECT_NEAR(pulses[i].cycles, cycles_of(one ? 2000 : 1000), 3) << i;
    }
    EXPECT_NEAR(pulses[32].cycles, cycles_of(3000), 3);
  }
}

TEST(Tape, JumpsAndCallsGoWhereTheySay) {
  std::vector<uint8_t> cdt = tzx_header();
  cdt.insert(cdt.end(), {0x26, 2, 0, 3, 0, 5, 0});  // 0: call blocks 3 and 5
  tone(cdt, 1000, 1);                               // 1
  cdt.insert(cdt.end(), {0x23, 5, 0});              // 2: on to block 7
  tone(cdt, 2000, 1);                               // 3
  cdt.push_back(0x27);                              // 4
  tone(cdt, 3000, 1);                               // 5
  cdt.push_back(0x27);                              // 6
  tone(cdt, 4000, 1);                               // 7
  tone(cdt, 5000, 1);                               // 8
  std::vector<uint8_t> mem;
  Device dev{};
  const std::vector<Pulse> pulses = play(cdt, dev, mem);
  EXPECT_EQ(deck(dev).error, 0);
  EXPECT_EQ(deck(dev).block, 9u);
  ASSERT_GE(pulses.size(), 4u);
  EXPECT_NEAR(pulses[0].cycles, cycles_of(2000), 3);
  EXPECT_NEAR(pulses[1].cycles, cycles_of(3000), 3);
  EXPECT_NEAR(pulses[2].cycles, cycles_of(1000), 3);
  EXPECT_NEAR(pulses[3].cycles, cycles_of(4000), 3);
}

// Jumps that lead nowhere, or round and round in silence, stop the deck.
TEST(Tape, JumpsThatCannotBePlayedStopTheDeck) {
  const std::vector<std::vector<uint8_t>> tapes = {
      {0x23, 0, 0},              // to itself
      {0x22, 0x23, 0xFF, 0xFF},  // back and forth
      {0x23, 0xFE, 0xFF},        // before the first block
      {0x23, 9, 0},              // past the last
      {0x26, 1, 0, 0, 0},        // a call to itself
      {0x26, 0xFF, 0xFF},        // more calls than the file holds
  };
  for (size_t i = 0; i < tapes.size(); ++i) {
    std::vector<uint8_t> cdt = tzx_header();
    cdt.insert(cdt.end(), tapes[i].begin(), tapes[i].end());
    std::vector<uint8_t> mem;
    Device dev{};
    play(cdt, dev, mem);
    EXPECT_EQ(deck(dev).playing, 0) << i;
    EXPECT_EQ(deck(dev).error, 1) << i;
  }
}

// The deck and the host's block table walk a file by the same lengths.
TEST(Tape, ControlBlockLengths) {
  const auto len = [](std::vector<uint8_t> b) {
    b.resize(64, 0);
    return tape_cdt_block_len(b.data(), static_cast<uint32_t>(b.size()), 0);
  };
  EXPECT_EQ(len({0x23, 1, 0}), 3u);
  EXPECT_EQ(len({0x24, 2, 0}), 3u);
  EXPECT_EQ(len({0x25}), 1u);
  EXPECT_EQ(len({0x26, 2, 0, 1, 0, 2, 0}), 7u);
  EXPECT_EQ(len({0x27}), 1u);
  EXPECT_EQ(len({0x28, 5, 0}), 8u);
}
