/* fast_tier_machine_test.cpp — RunTier::Fast at MACHINE level (F6,
 * beads-dv6r): a full 6128 boots the real firmware and types a SOUND command
 * under the Fast tier, in lockstep with a Wake-tier twin.
 *
 * Equality contract (plan §5, with the F6-documented frame-cut caveat): the
 * two tiers cut frames at different micro-points — per-cycle stops the master
 * video completes a frame on (usually mid-instruction), Fast stops at the
 * first instruction boundary after the frame's VSYNC rise — so per-frame
 * STATE hashes are not comparable. What is exact:
 *   - the FRAMEBUFFER at every frame boundary (the CPU-ahead margin's cells
 *     sit inside VSYNC and paint nothing), and
 *   - the CONCATENATED audio stream (sample values are produced by the
 *     machine-persistent decimation window; only the frame-bucket assignment
 *     of a boundary sample can shift by one).
 */

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <vector>

#include "hw/asic.h"
#include "hw/crtc.h"
#include "hw/psg.h"
#include "subcycle/machine.h"

namespace {

std::vector<uint8_t> read_file(const char* path) {
  std::ifstream f(path, std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)),
                              std::istreambuf_iterator<char>());
}

uint64_t fnv1a(const uint8_t* p, size_t n) {
  uint64_t h = 1469598103934665603ULL;
  for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 1099511628211ULL;
  return h;
}

constexpr size_t kFbLen =
    static_cast<size_t>(subcycle::kFbWidth) * subcycle::kFbHeight * 3;

struct Twin {
  subcycle::Machine m;
  std::vector<uint8_t> fb = std::vector<uint8_t>(kFbLen, 0);
  std::vector<int16_t> audio;  // concatenated across every frame

  void frame() {
    m.run_frame();
    audio.insert(audio.end(), m.audio().begin(), m.audio().end());
  }
};

void boot(Twin& t, const std::vector<uint8_t>& rom,
          subcycle::Machine::RunTier tier) {
  ASSERT_TRUE(t.m.build(rom.data(), rom.size()));
  t.m.attach_framebuffer(t.fb.data(), subcycle::kFbWidth, subcycle::kFbHeight);
  t.m.set_run_tier(tier);
}

// One key tap on BOTH twins, comparing the framebuffer after every frame.
void tap_both(Twin& fast, Twin& wake, uint8_t code, int* frame_no) {
  for (int phase = 0; phase < 2; ++phase) {
    fast.m.key(code, phase == 0);
    wake.m.key(code, phase == 0);
    for (int i = 0; i < 4; ++i) {
      fast.frame();
      wake.frame();
      ++*frame_no;
      ASSERT_EQ(fnv1a(fast.fb.data(), kFbLen), fnv1a(wake.fb.data(), kFbLen))
          << "framebuffer diverged at frame " << *frame_no << " (key "
          << int(code) << ")";
    }
  }
}

}  // namespace

// Memory full of DD never ends an instruction. The frame must still end, and as
// the per-cycle engines run it; a chain that does end goes on as an
// instruction.
TEST(FastTierMachine, PrefixChainsEndTheFrame) {
  for (const int length : {0x8000, 300, 9, 8, 7}) {
    SCOPED_TRACE(length);
    std::vector<uint8_t> rom(0x8000, 0xDD);
    if (length < 0x8000) {
      // ...DD INC IX / JP 0
      const uint8_t tail[] = {0x23, 0xC3, 0x00, 0x00};
      std::copy(std::begin(tail), std::end(tail), rom.begin() + length);
    }
    Twin fast, wake;
    boot(fast, rom, subcycle::Machine::RunTier::Fast);
    boot(wake, rom, subcycle::Machine::RunTier::Wake);
    for (int a = 0x4000; a < 0x10000; ++a) {
      fast.m.poke_mem(static_cast<uint16_t>(a), 0xDD);
      wake.m.poke_mem(static_cast<uint16_t>(a), 0xDD);
    }
    for (int f = 0; f < 6; ++f) {
      fast.frame();
      wake.frame();
      // The batch may end a frame a few microseconds later.
      Twin& behind =
          fast.m.master_cycle() < wake.m.master_cycle() ? fast : wake;
      const uint64_t until =
          std::max(fast.m.master_cycle(), wake.m.master_cycle());
      while (behind.m.master_cycle() < until) board_tick(behind.m.board());
      const auto rf = fast.m.regs();
      const auto rw = wake.m.regs();
      ASSERT_EQ(rf.pc, rw.pc) << f;
      ASSERT_EQ(rf.r, rw.r) << f;
      ASSERT_EQ(rf.ix, rw.ix) << f;
      ASSERT_EQ(fnv1a(fast.fb.data(), kFbLen), fnv1a(wake.fb.data(), kFbLen));
    }
  }
}

// An interrupt that comes inside a prefix chain waits for the instruction the
// chain ends in, however many batch steps the chain takes.
TEST(FastTierMachine, PrefixChainsHoldInterruptsOff) {
  constexpr uint16_t kReturnLog = 0xBE00;
  std::vector<uint8_t> rom(0x8000, 0x00);
  // JP &0100, where the CRTC gets the firmware's values: no HSYNC, no INT.
  const uint8_t jump[] = {0xC3, 0x00, 0x01};
  std::copy(std::begin(jump), std::end(jump), rom.begin());
  auto code = rom.begin() + 0x100;
  const uint8_t crtc[] = {63, 40, 46, 0x8E, 38, 0, 25, 30, 0, 7};
  for (uint8_t reg = 0; reg < std::size(crtc); ++reg) {
    // LD BC,&BC00+reg / OUT (C),C / LD BC,&BD00+value / OUT (C),C
    const uint8_t set[] = {0x01, reg,       0xBC, 0xED, 0x49,
                           0x01, crtc[reg], 0xBD, 0xED, 0x49};
    code = std::copy(std::begin(set), std::end(set), code);
  }
  // LD SP,&BF00 / IM 1 / EI / JP &4000
  const uint8_t start[] = {0x31, 0x00, 0xBF, 0xED, 0x56,
                           0xFB, 0xC3, 0x00, 0x40};
  std::copy(std::begin(start), std::end(start), code);
  // POP HL / PUSH HL / LD (&BE00),HL / EI / RET
  const uint8_t handler[] = {0xE1, 0xE5, 0x22, 0x00, 0xBE, 0xFB, 0xC9};
  std::copy(std::begin(handler), std::end(handler), rom.begin() + 0x38);
  const uint8_t loop[] = {0xC3, 0x00, 0x40};  // JP &4000
  for (const auto tier :
       {subcycle::Machine::RunTier::Fast, subcycle::Machine::RunTier::Wake}) {
    SCOPED_TRACE(static_cast<int>(tier));
    Twin t;
    boot(t, rom, tier);
    for (int a = 0x4000; a < 0x8000; ++a)
      t.m.poke_mem(static_cast<uint16_t>(a), 0xDD);
    for (int i = 0; i < 3; ++i)
      t.m.poke_mem(static_cast<uint16_t>(0x8000 + i), loop[i]);
    int served = 0;
    for (int f = 0; f < 12; ++f) {
      t.m.poke_mem(kReturnLog, 0);
      t.m.poke_mem(kReturnLog + 1, 0);
      t.frame();
      const int back =
          t.m.peek_mem(kReturnLog) | (t.m.peek_mem(kReturnLog + 1) << 8);
      if (back == 0) continue;
      ++served;
      ASSERT_EQ(back, 0x4000) << "frame " << f;
    }
    EXPECT_GT(served, 0);
  }
}

// The AY register file must track write-for-write — the first place an AY
// event-relay bug shows, and a far sharper needle than the audio stream.
TEST(FastTierMachine, PsgRegisterFileLockstep) {
  std::vector<uint8_t> rom = read_file("rom/cpc6128.rom");
  if (rom.size() < 0x8000) rom = read_file("../rom/cpc6128.rom");
  if (rom.size() < 0x8000) GTEST_SKIP() << "rom/cpc6128.rom not found";

  Twin fast, wake;
  boot(fast, rom, subcycle::Machine::RunTier::Fast);
  boot(wake, rom, subcycle::Machine::RunTier::Wake);
  for (int f = 0; f < 20; ++f) {
    fast.frame();
    wake.frame();
    PsgRegs pf{}, pw{};
    psg_peek(fast.m.psg(), &pf);
    psg_peek(wake.m.psg(), &pw);
    for (int i = 0; i < 16; ++i)
      ASSERT_EQ(int(pf.reg[i]), int(pw.reg[i]))
          << "AY reg " << i << " diverged at frame " << f;
    ASSERT_EQ(int(pf.sel), int(pw.sel)) << "AY selection diverged, frame " << f;
  }
}

TEST(FastTierMachine, BootTypesAndSoundsInLockstepWithWake) {
  std::vector<uint8_t> rom = read_file("rom/cpc6128.rom");
  if (rom.size() < 0x8000) rom = read_file("../rom/cpc6128.rom");
  if (rom.size() < 0x8000) GTEST_SKIP() << "rom/cpc6128.rom not found";

  Twin fast, wake;
  boot(fast, rom, subcycle::Machine::RunTier::Fast);
  boot(wake, rom, subcycle::Machine::RunTier::Wake);
  ASSERT_EQ(fast.m.effective_run_tier(), subcycle::Machine::RunTier::Fast)
      << "stock 6128: Fast must not degrade";
  ASSERT_EQ(wake.m.effective_run_tier(), subcycle::Machine::RunTier::Wake);

  int frame_no = 0;
  for (int i = 0; i < 120; ++i) {  // to the Ready screen
    fast.frame();
    wake.frame();
    ++frame_no;
    ASSERT_EQ(fnv1a(fast.fb.data(), kFbLen), fnv1a(wake.fb.data(), kFbLen))
        << "framebuffer diverged at boot frame " << frame_no;
  }
  // Screenshot guard: a doubly-black pair must not pass.
  int nonzero = 0;
  for (uint8_t v : fast.fb)
    if (v) nonzero++;
  ASSERT_GT(nonzero, 100000) << "the Fast tier painted the boot screen";

  // Type: sound 1,239,50,15 <RETURN> — the keyboard path (PPI/PSG events)
  // and then the beep (AY tone through the batch audio pipeline).
  const uint8_t seq[] = {0x74, 0x42, 0x52, 0x56, 0x75, 0x57,  // "sound "
                         0x80, 0x47,                          // "1,"
                         0x81, 0x71, 0x41, 0x47,              // "239,"
                         0x61, 0x40, 0x47,                    // "50,"
                         0x80, 0x61,                          // "15"
                         0x22};                               // RETURN
  for (uint8_t code : seq) tap_both(fast, wake, code, &frame_no);

  int peak = 0;
  for (int i = 0; i < 50; ++i) {  // the note plays for half a second
    // The host's stereo width moves meanwhile, a step every few samples.
    for (Twin* t : {&fast, &wake})
      t->m.set_audio_mix({i < 10 || i >= 20 ? 100 : 30, 100});
    fast.frame();
    wake.frame();
    ++frame_no;
    ASSERT_EQ(fnv1a(fast.fb.data(), kFbLen), fnv1a(wake.fb.data(), kFbLen))
        << "framebuffer diverged at frame " << frame_no;
    for (int16_t s : fast.m.audio()) peak = std::max<int>(peak, s < 0 ? -s : s);
  }
  EXPECT_GT(peak, 2000) << "SOUND played through the Fast audio path";

  // The concatenated audio streams: byte-identical over the common prefix,
  // with at most a boundary sample pair of length skew (the frame-cut
  // bucketing — see the header).
  const size_t common = std::min(fast.audio.size(), wake.audio.size());
  const size_t skew = fast.audio.size() > wake.audio.size()
                          ? fast.audio.size() - wake.audio.size()
                          : wake.audio.size() - fast.audio.size();
  EXPECT_LE(skew, 4u) << "audio stream lengths drifted apart";
  ASSERT_GT(common, 100000u) << "audio streams suspiciously short";
  size_t first_diff = common;
  for (size_t i = 0; i < common; ++i) {
    if (fast.audio[i] != wake.audio[i]) {
      first_diff = i;
      break;
    }
  }
  EXPECT_EQ(first_diff, common)
      << "concatenated audio diverged at sample " << first_diff << " (~frame "
      << first_diff / (2 * 882) << "): fast=" << fast.audio[first_diff]
      << " wake=" << wake.audio[first_diff]
      << " next: fast=" << fast.audio[first_diff + 1]
      << " wake=" << wake.audio[first_diff + 1];
}

// F9 (beads-3wyl): tier switches land at frame boundaries over the SAME
// device state — a machine that alternates Fast and Wake every 20 frames
// stays frame-hash-identical (and audio-identical, concatenated) to a
// pure-Wake twin. This exercises the same state-handoff contract a snapshot
// restore does: the device blobs are tier-agnostic, and a switch is exactly
// a "save here, resume under the other dispatch" at the boundary
// (state_roundtrip_test covers the blobs themselves).
TEST(FastTierMachine, TierSwitchesAtFrameBoundariesMatchPureWake) {
  std::vector<uint8_t> rom = read_file("rom/cpc6128.rom");
  if (rom.size() < 0x8000) rom = read_file("../rom/cpc6128.rom");
  if (rom.size() < 0x8000) GTEST_SKIP() << "rom/cpc6128.rom not found";

  Twin sw, wake;
  boot(sw, rom, subcycle::Machine::RunTier::Fast);
  boot(wake, rom, subcycle::Machine::RunTier::Wake);
  for (int f = 0; f < 120; ++f) {
    if (f % 20 == 0)
      sw.m.set_run_tier((f / 20) % 2 == 0 ? subcycle::Machine::RunTier::Fast
                                          : subcycle::Machine::RunTier::Wake);
    sw.frame();
    wake.frame();
    ASSERT_EQ(fnv1a(sw.fb.data(), kFbLen), fnv1a(wake.fb.data(), kFbLen))
        << "switching twin diverged at frame " << f;
  }
  ASSERT_TRUE(sw.audio == wake.audio)
      << "concatenated audio diverged across tier switches";
}

// Regression guard for the Fast-tier frame bound (fs_char_limit_). Context: a
// Machine→Reset in the GUI wedged the emulator with ~36 GB RSS and PC frozen at
// 0x0000. Root cause was a race — the render thread called emulator_reset()
// without idling the engine=1 Z80 thread (fixed by idling emulator_reset;
// the app-level threaded case isn't reachable from this single-threaded test).
// The *consequence* was in run_frame_fast: with no VSYNC to cut the frame, a
// HALT with interrupts off free-ran the char clock and produced ~20M audio
// samples per "frame". This test exercises the machine-level reset path under
// Fast and asserts the batch stays bounded and the machine recovers — so any
// future change that lets a fast frame run past one frame of chars (the cap's
// invariant) is caught here.
TEST(FastTierMachine, ResetUnderFastDoesNotRunAway) {
  std::vector<uint8_t> rom = read_file("rom/cpc6128.rom");
  if (rom.size() < 0x8000) rom = read_file("../rom/cpc6128.rom");
  if (rom.size() < 0x8000) GTEST_SKIP() << "rom/cpc6128.rom not found";

  Twin t;
  boot(t, rom, subcycle::Machine::RunTier::Fast);
  for (int i = 0; i < 250; ++i) t.frame();  // boot to the BASIC prompt

  t.m.reset();  // the operation that used to hang

  // Every post-reset frame must stay bounded. A real frame is <1000 samples;
  // the pre-fix runaway produced ~20M. A capped-and-bailed frame is a couple
  // thousand at most, so this threshold cleanly separates healthy from runaway.
  constexpr size_t kSaneMaxSamples = 100000;
  for (int i = 0; i < 400; ++i) {
    t.m.run_frame();
    ASSERT_LT(t.m.audio().size(), kSaneMaxSamples)
        << "audio runaway at post-reset frame " << i;
  }

  // Recovered: once the firmware has rebooted, frames VSYNC normally again and
  // audio is back to the ~882-samples/frame steady state.
  t.m.run_frame();
  EXPECT_LT(t.m.audio().size(), 4000u)
      << "machine did not recover to normal framing after reset";
}

// A kept Plus DMA interrupt cleared by a register-page write.
// With IVR bit 0 = 1 (the power-up value) the acknowledge leaves a DMA
// interrupt asserted until the program writes 1 to its DCSR bit through the
// register page. The Fast tier caches the INT poll up to a horizon; a page
// write that drops the line must re-poll, or the CPU accepts the interrupt it
// just cleared. A synthetic cartridge: raise channel 0's INT with keep=1,
// reset the GA counter, clear DCSR bit 6, EI and count interrupts over eight
// NOPs. Per-cycle (Faithful) takes none; Fast must agree.
namespace {

std::vector<uint8_t> dma_clear_cart() {
  std::vector<uint8_t> c(static_cast<size_t>(32) * 0x4000, 0);
  auto put = [&c](uint16_t at, std::initializer_list<uint8_t> b) {
    for (uint8_t v : b) c[at++] = v;
  };
  put(0x0000, {0xF3, 0xED, 0x56,        // DI : IM 1
               0x31, 0x00, 0xC0,        // LD SP,&C000
               0xC3, 0x00, 0x03});      // JP crtc (no firmware: set up video)
  put(0x0010, {0x01, 0x00, 0xBC,        // unlock: LD BC,&BC00
               0x21, 0x00, 0x01,        // LD HL,sequence
               0x1E, 0x11,              // LD E,17
               0x7E, 0xED, 0x79,        // loop: LD A,(HL) : OUT (C),A
               0x23, 0x1D, 0x20, 0xF9,  // INC HL : DEC E : JR NZ,loop
               0x01, 0x00, 0x7F,        // LD BC,&7F00
               0x3E, 0xB8, 0xED, 0x79,  // RMR2: register page at &4000
               0xC3, 0x00, 0x02});      // JP main
  // crtc: R0-R9 to the firmware's 50 Hz values (HSYNC drives the DMA and
  // the GA counter, VSYNC cuts the frames), then the unlock.
  put(0x0180, {0, 63, 1, 40, 2, 46, 3, 0x8E, 4,  38,
               5, 0,  6, 25, 7, 30, 9, 7,    12, 0x30});
  put(0x0300, {0x21, 0x80, 0x01,                    // LD HL,table
               0x16, 0x0A,                          // LD D,10
               0x06, 0xBC, 0x7E, 0xED, 0x79, 0x23,  // loop: select register
               0x06, 0xBD, 0x7E, 0xED, 0x79, 0x23,  //   write its value
               0x15, 0x20, 0xF1,                    // DEC D : JR NZ,loop
               0xC3, 0x10, 0x00});                  // JP unlock
  // IM 1 handler: count, return with interrupts still off.
  put(0x0038, {0xF5, 0x3A, 0x01, 0x90, 0x3C, 0x32, 0x01, 0x90, 0xF1, 0xC9});
  put(0x0100, {0xFF, 0x00, 0xFF, 0x77, 0xB3, 0x51, 0xA8, 0xD4, 0x62, 0x39, 0x9C,
               0x46, 0x2B, 0x15, 0x8A, 0xCD, 0x01});
  put(0x0200, {0x3E, 0x31, 0x32, 0x05, 0x68,  // IVR = &31 (bit 0 = 1: keep)
               0x21, 0x30, 0x40, 0x22, 0x00, 0x80,  // list at &8000: INT+STOP
               0xAF, 0x32, 0x00, 0x6C,              // SAR0 low = 0
               0x32, 0x02, 0x6C,                    // prescaler 0
               0x3E, 0x80, 0x32, 0x01, 0x6C,        // SAR0 high = &80
               0x3E, 0x01, 0x32, 0x0F, 0x6C,        // DCSR: enable channel 0
               0x3A, 0x0F, 0x6C, 0xE6, 0x40,        // wait: DCSR bit 6
               0x28, 0xF9,                          //   JR Z,wait
               0x32, 0x02, 0x90,                    // (&9002) = flag seen
               0x3A, 0x00, 0x91, 0xB7,              // go: (&9100) set by host
               0x28, 0xFA,                          //   JR Z,go
               0x01, 0x00, 0x7F, 0x3E, 0x99,        // RMR: GA INT counter
               0xED, 0x79,                          //   reset (no GA INT)
               0x3E, 0x40, 0x32, 0x0F, 0x6C,        // DCSR bit 6 = 1: clear
               0xFB,                                // EI
               0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
               0xF3,                                // DI
               0x3A, 0x0F, 0x6C, 0x32, 0x03, 0x90,  // (&9003) = DCSR after
               0x3E, 0x01, 0x32, 0x04, 0x90,        // (&9004) = done
               0x18, 0xFE});                        // JR $
  return c;
}

}  // namespace

TEST(FastTierMachine, PlusDmaIntClearedByPageWriteIsNotTakenStale) {
  const std::vector<uint8_t> cart = dma_clear_cart();
  for (const auto tier : {subcycle::Machine::RunTier::Faithful,
                          subcycle::Machine::RunTier::Fast}) {
    const bool fast = tier == subcycle::Machine::RunTier::Fast;
    SCOPED_TRACE(fast ? "Fast" : "Faithful");
    Twin t;
    ASSERT_TRUE(t.m.build(cart.data(), 0x8000));
    t.m.attach_cartridge(cart.data(), cart.size());
    t.m.set_asic(true);
    t.m.attach_framebuffer(t.fb.data(), subcycle::kFbWidth,
                           subcycle::kFbHeight);
    t.m.set_run_tier(tier);
    for (int f = 0; f < 5; ++f) t.frame();
    ASSERT_EQ(t.m.peek_mem(0x9002), 0x40) << "channel 0's INT never raised";

    const uint32_t fast_before = t.m.fast_frames_run();
    t.m.poke_mem(0x9100, 1);
    for (int f = 0; f < 2; ++f) t.frame();
    ASSERT_EQ(t.m.peek_mem(0x9004), 1) << "the program did not finish";
    if (fast)
      ASSERT_GT(t.m.fast_frames_run(), fast_before)
          << "the clear must run under the batch driver";
    EXPECT_EQ(t.m.peek_mem(0x9003) & 0x40, 0) << "DCSR bit 6 cleared";
    EXPECT_EQ(t.m.peek_mem(0x9001), 0)
        << "an interrupt was accepted after the DCSR write released it";
  }
}

// The Plus DMA takes no time from the CPU (a GX4000 runs a timed loop at the
// same speed with the DMA playing or not). A synthetic cartridge: channel 0
// plays REPEAT 4095 / LOAD 8,&0F / LOOP (a LOAD every other line), or is left
// off, while the CPU counts round a fixed loop. The counts after ten frames
// must be the same.
namespace {

std::vector<uint8_t> dma_free_cart(bool play) {
  std::vector<uint8_t> c = dma_clear_cart();  // the same start-up
  auto put = [&c](uint16_t at, std::initializer_list<uint8_t> b) {
    for (uint8_t v : b) c[at++] = v;
  };
  std::fill(c.begin() + 0x0038, c.begin() + 0x0042, 0);  // no handler needed
  std::fill(c.begin() + 0x0200, c.begin() + 0x0300, 0);
  const uint8_t on = play ? 1 : 0;
  put(0x0200, {0x21, 0xFF, 0x2F, 0x22, 0x00, 0x80,  // &8000: REPEAT 4095
               0x21, 0x0F, 0x08, 0x22, 0x02, 0x80,  // &8002: LOAD 8,&0F
               0x21, 0x01, 0x40, 0x22, 0x04, 0x80,  // &8004: LOOP
               0xAF, 0x32, 0x00, 0x6C,              // SAR0 low = 0
               0x32, 0x02, 0x6C,                    // prescaler 0
               0x3E, 0x80, 0x32, 0x01, 0x6C,        // SAR0 high = &80
               0x3E, on,   0x32, 0x0F, 0x6C,        // DCSR: channel 0 or none
               0x21, 0x00, 0x00,                    // LD HL,0
               0x23, 0x22, 0x00, 0x90,              // loop: INC HL
               0x18, 0xFA});                        //   (&9000)=HL : JR loop
  return c;
}

}  // namespace

// Per-cycle tiers only: a frame with the DMA on runs per cycle even under
// Fast, and a batched frame ends with the CPU a step ahead, so a Fast run of
// the DMA-off cart would count one more without any time taken.
TEST(FastTierMachine, PlusDmaTakesNoTimeFromTheCpu) {
  for (const auto tier : {subcycle::Machine::RunTier::Faithful,
                          subcycle::Machine::RunTier::Wake}) {
    SCOPED_TRACE(tier == subcycle::Machine::RunTier::Wake ? "Wake"
                                                          : "Faithful");
    int count[2] = {0, 0};
    for (const bool play : {false, true}) {
      const std::vector<uint8_t> cart = dma_free_cart(play);
      Twin t;
      ASSERT_TRUE(t.m.build(cart.data(), 0x8000));
      t.m.attach_cartridge(cart.data(), cart.size());
      t.m.set_asic(true);
      t.m.attach_framebuffer(t.fb.data(), subcycle::kFbWidth,
                             subcycle::kFbHeight);
      t.m.set_run_tier(tier);
      for (int f = 0; f < 10; ++f) t.frame();
      PsgRegs pr{};
      psg_peek(t.m.psg(), &pr);
      EXPECT_EQ(pr.reg[8], play ? 0x0F : 0x00) << "the DMA played or not";
      count[play ? 1 : 0] = t.m.peek_mem(0x9000) | (t.m.peek_mem(0x9001) << 8);
    }
    EXPECT_GT(count[0], 1000) << "the CPU's loop ran";
    EXPECT_EQ(count[1], count[0]) << "the DMA took time from the CPU";
  }
}

// Drive PPI cycles at a precise offset from the committed claim, with the
// CPU parked in HALT. Read the joystick through the real PPI and PSG in
// one slot, switch to another keyboard row during the next LOAD.
TEST(FastTierMachine, PlusDmaHandsTheAyBusBackToThePpi) {
  using Tier = subcycle::Machine::RunTier;
  for (auto tier : {Tier::Faithful, Tier::Wake}) {
    SCOPED_TRACE(static_cast<int>(tier));
    std::vector<uint8_t> rom(0x8000, 0x76);  // HALT
    Twin t;
    boot(t, rom, tier);
    auto& m = t.m;
    m.set_asic(true);
    m.recompose_active();
    ASSERT_EQ(m.effective_run_tier(), tier);
    const uint8_t regs[] = {63, 40, 46, 0x8E, 38, 0, 25, 30, 0, 7};
    for (uint8_t i = 0; i < 10; ++i) crtc_poke_reg(m.crtc(), i, regs[i]);
    m.set_key_row(9, 0xDE);
    m.set_key_row(8, 0x7E);
    m.psg_select(14);
    m.io_write(0xF700, 0x92);
    m.io_write(0xF600, 0x49);
    const Device* asic = m.asic();
    asic_set_locked(asic, 0);
    asic_fast_io_write(asic, 0x7F00, 0xB8, -1);
    asic_fast_io_write(asic, 0xF700, 0x82, -1);
    asic_fast_io_write(asic, 0xF400, 14, -1);
    asic_fast_io_write(asic, 0xF600, 0xC0, -1);
    asic_fast_io_write(asic, 0xF600, 0x49, -1);
    asic_fast_io_write(asic, 0xF700, 0x92, -1);
    m.poke_mem(0x8000, 0x0F);  // LOAD 8,15
    m.poke_mem(0x8001, 8);
    m.poke_mem(0x8002, 0x0B);  // LOAD 9,11
    m.poke_mem(0x8003, 9);
    m.poke_mem(0x8004, 0x20);  // STOP
    m.poke_mem(0x8005, 0x40);
    ASSERT_TRUE(asic_fast_mem_write(asic, 0x6C00, 0, -1));
    ASSERT_TRUE(asic_fast_mem_write(asic, 0x6C01, 0x80, -1));
    ASSERT_TRUE(asic_fast_mem_write(asic, 0x6C0F, 1, -1));

    struct Probe {
      Board* board;
      int slot = 0;
      int tick = -1;
      uint8_t samples[12]{};
    } probe{m.board()};
    m.set_cycle_hook(
        [](void* ctx, uint64_t) {
          auto& p = *static_cast<Probe*>(ctx);
          auto& bus = p.board->bus;
          if (bus.ay_dma && !bus.dma.ay_drive) {
            ++p.slot;
            p.tick = 0;
          }
          if (p.tick < 0 || p.tick > 12) return;
          if (p.slot == 1 && p.tick > 0) p.samples[p.tick - 1] = bus.cpu.data;
          if (p.tick++ == 12) return;
          bus.cpu.iorq = true;
          bus.cpu.rd = p.slot == 1;
          bus.cpu.wr = p.slot == 2;
          bus.cpu.addr = bus.cpu.rd ? 0xF400 : 0xF600;
          if (bus.cpu.wr) bus.cpu.data = 0x48;
        },
        &probe);
    t.frame();
    m.set_cycle_hook(nullptr, nullptr);
    ASSERT_EQ(probe.slot, 2);
    for (uint8_t v : probe.samples) EXPECT_EQ(v, 0xDE);
    EXPECT_EQ(m.board()->bus.ay.kbd_row, 8);
    EXPECT_EQ(m.board()->bus.ay.da, 0x7E);
    PsgRegs pr{};
    psg_peek(m.psg(), &pr);
    EXPECT_EQ(pr.sel, 14);
    EXPECT_EQ(pr.reg[8], 15);
    EXPECT_EQ(pr.reg[9], 11);
  }
}

// A real Z80 write every eight characters, including the displayed area.
// Rewriting the same value leaves the sprite solid except for bus contention.
TEST(FastTierMachine, PlusSpriteWriteLosesTheSameQuarterAsWake) {
  using Tier = subcycle::Machine::RunTier;
  std::vector<uint8_t> rom(0x8000, 0);
  const uint8_t loop[] = {0xF3, 0x3E, 1,      // DI : LD A,1
                          0x32, 0x55, 0x40,   // LD (&4055),A
                          0x00, 0x18, 0xFA};  // NOP : JR back to LD
  std::copy(std::begin(loop), std::end(loop), rom.begin());
  Twin fast, wake;
  for (Twin* t : {&fast, &wake}) {
    boot(*t, rom, t == &fast ? Tier::Fast : Tier::Wake);
    auto& m = t->m;
    m.set_asic(true);
    const uint8_t regs[] = {63, 40, 46, 0x8E, 38, 0, 25, 30, 0, 7};
    for (uint8_t i = 0; i < 10; ++i) crtc_poke_reg(m.crtc(), i, regs[i]);
    const Device* asic = m.asic();
    asic_set_locked(asic, 0);
    asic_fast_io_write(asic, 0x7F00, 0xB8, -1);
    for (uint16_t i = 0; i < 256; ++i)
      ASSERT_TRUE(asic_fast_mem_write(asic, 0x4000 + i, 1, -1));
    ASSERT_TRUE(asic_fast_mem_write(asic, 0x6000, 192, -1));
    ASSERT_TRUE(asic_fast_mem_write(asic, 0x6002, 40, -1));
    ASSERT_TRUE(asic_fast_mem_write(asic, 0x6004, 0x0F, -1));  // 64 x 64
    for (uint16_t pen = 0; pen < 16; ++pen)
      ASSERT_TRUE(asic_fast_mem_write(asic, 0x6400 + 2 * pen, 0, -1));
    ASSERT_TRUE(asic_fast_mem_write(asic, 0x6422, 0x0F, -1));  // blue
    t->frame();
    t->frame();
  }
  ASSERT_EQ(fast.m.fast_frames_run(), 2u);
  ASSERT_EQ(fast.fb, wake.fb);
  // Sprite (192,40) starts at monitor pixel (256,76). Each 64-character
  // scanline puts a write in character 18, hiding pixels 4 through 7.
  for (int y = 76; y < 140; ++y) {
    for (int x = 256; x < 320; ++x) {
      const auto blue = fast.fb[(y * subcycle::kFbWidth + x) * 3 + 2];
      ASSERT_EQ(blue, x >= 292 && x < 296 ? 0 : 255) << x << "," << y;
    }
  }
}
