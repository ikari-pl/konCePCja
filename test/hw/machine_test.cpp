/* machine_test.cpp — the embeddable sub-cycle CPC (src/subcycle/machine.h),
 * the Milestone-B seam's sub-cycle side: boot the real firmware, type through
 * the shadow-matrix key API, and pull video + audio, all through the one
 * object an application loop gets to see. Skipped without rom/cpc6128.rom. */

#include "subcycle/machine.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "hw/crtc.h"
#include "hw/fdc.h"
#include "hw/gate_array.h"
#include "hw/memory.h"
#include "hw/probe.h"
#include "hw/psg.h"

namespace {

std::vector<uint8_t> read_file(const char* path) {
  std::ifstream f(path, std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)),
                              std::istreambuf_iterator<char>());
}

// Tap one packed (row << 4 | bit) key: hold across scans, release with a gap.
void tap(subcycle::Machine& m, uint8_t code) {
  m.key(code, true);
  for (int i = 0; i < 4; ++i) m.run_frame();
  m.key(code, false);
  for (int i = 0; i < 4; ++i) m.run_frame();
}

}  // namespace

TEST(SubcycleMachine, BootsTypesAndSounds) {
  std::vector<uint8_t> rom = read_file("rom/cpc6128.rom");
  if (rom.size() < 0x8000) rom = read_file("../rom/cpc6128.rom");
  if (rom.size() < 0x8000) GTEST_SKIP() << "rom/cpc6128.rom not found";

  subcycle::Machine m;
  ASSERT_TRUE(m.build(rom.data(), rom.size()));
  std::vector<uint8_t> fb(
      static_cast<size_t>(subcycle::kFbWidth) * subcycle::kFbHeight * 3, 0);
  m.attach_framebuffer(fb.data(), subcycle::kFbWidth, subcycle::kFbHeight);

  for (int i = 0; i < 120; ++i) m.run_frame();  // to the Ready screen
  int nonzero = 0;
  for (uint8_t v : fb)
    if (v) nonzero++;
  EXPECT_GT(nonzero, 100000) << "the firmware painted the boot screen";
  EXPECT_EQ(m.audio().size() % 2, 0u) << "stereo interleave";
  EXPECT_NEAR(static_cast<double>(m.audio().size()) / 2,
              subcycle::kAudioHz / 50.0, 5.0)
      << "one frame yields ~882 stereo sample pairs";

  // Type: sound 1,239,50,15 <RETURN> — middle C for half a second. The packed
  // codes come from the keyboard matrix table (s=0x74, o=0x42, u=0x52 ...).
  const uint8_t seq[] = {0x74, 0x42, 0x52, 0x56, 0x75, 0x57,  // "sound "
                         0x80, 0x47,                          // "1,"
                         0x81, 0x71, 0x41, 0x47,              // "239,"
                         0x61, 0x40, 0x47,                    // "50,"
                         0x80, 0x61,                          // "15"
                         0x22};                               // RETURN
  for (uint8_t code : seq) tap(m, code);

  // The PSG must now be singing: measure the peak over the next second.
  int peak = 0;
  for (int i = 0; i < 50; ++i) {
    m.run_frame();
    for (int16_t s : m.audio()) peak = std::max<int>(peak, s < 0 ? -s : s);
  }
  EXPECT_GT(peak, 2000) << "SOUND played through the machine's audio path";

  // The screen changed (the typed line echoed).
  int nonzero2 = 0;
  for (uint8_t v : fb)
    if (v) nonzero2++;
  EXPECT_NE(nonzero2, nonzero) << "typing echoed to the display";

  // Reset boots back to a fresh Ready screen (media/ROMs persist as wiring).
  m.reset();
  for (int i = 0; i < 120; ++i) m.run_frame();
  int nonzero3 = 0;
  for (uint8_t v : fb)
    if (v) nonzero3++;
  EXPECT_GT(nonzero3, 100000) << "reboot reached the Ready screen again";
}

#include <cstdio>
#include <filesystem>

#include "slotshandler.h"

TEST(SubcycleMachine, SnapshotRoundTripRestoresTheWholeMachine) {
  std::vector<uint8_t> rom = read_file("rom/cpc6128.rom");
  if (rom.size() < 0x8000) rom = read_file("../rom/cpc6128.rom");
  if (rom.size() < 0x8000) GTEST_SKIP() << "rom/cpc6128.rom not found";

  subcycle::Machine a;
  ASSERT_TRUE(a.build(rom.data(), rom.size()));
  for (int i = 0; i < 120; ++i) a.run_frame();  // a real, lived-in state

  // Distinctive state: RAM markers (base + expansion), registers, an ink.
  a.poke_mem(0x4321, 0xA5);
  a.ram_write(0x10000 + 0x123, 0x77);  // expansion bank 0
  Z80Regs regs = a.regs();
  regs.ix = 0xBEEF;
  a.set_regs(regs);
  a.io_write(0x7F00, 0x05);         // pen 5
  a.io_write(0x7F00, 0x40 | 0x0B);  // ink 11
  fdc_poke_mechanics(a.fdc(), 1, 42, 7);

  const std::string path =
      (std::filesystem::temp_directory_path() / "koncpc_sna_test.sna").string();
  ASSERT_EQ(snapshot_save_machine(a, path), 0);

  subcycle::Machine b;
  ASSERT_TRUE(b.build(rom.data(), rom.size()));
  FILE* f = fopen(path.c_str(), "rb");
  ASSERT_NE(f, nullptr);
  ASSERT_EQ(snapshot_load_machine(b, f), 0);
  fclose(f);
  std::filesystem::remove(path);

  EXPECT_EQ(b.regs().ix, 0xBEEF);
  EXPECT_EQ(b.regs().pc, a.regs().pc);
  EXPECT_EQ(b.regs().sp, a.regs().sp);
  EXPECT_EQ(b.peek_mem(0x4321), 0xA5);
  EXPECT_EQ(b.ram_read(0x10000 + 0x123), 0x77);
  GateArrayRegs ga{};
  ga_peek(b.gate_array(), &ga);
  EXPECT_EQ(ga.pen, 5);
  EXPECT_EQ(ga.ink[5], 0x0B);
  FdcRegs fa{}, fb{};
  fdc_peek(a.fdc(), &fa);
  fdc_peek(b.fdc(), &fb);
  EXPECT_EQ(fb.motor, fa.motor);
  EXPECT_EQ(fb.track[0], fa.track[0]);
  EXPECT_EQ(fb.track[1], fa.track[1]);
  // And the restored machine RUNS:
  ASSERT_EQ(probe_add_exec(b.probe(), 0x0038), 0);
  bool hit = false;
  for (int i = 0; i < 20 && !(hit = b.probe_hit(nullptr)); ++i) b.run_frame();
  EXPECT_TRUE(hit) << "the restored machine executes and takes interrupts";
}

namespace {
std::string g_tapped_text;
void collect_txt_output(void* /*ctx*/, uint16_t /*addr*/) {
  // Reading regs needs the machine; the test stores it via the ctx-free
  // global below (single-threaded test).
}
subcycle::Machine* g_tap_machine = nullptr;
void collect_banner(void*, uint16_t) {
  if (g_tap_machine != nullptr)
    g_tapped_text += static_cast<char>(g_tap_machine->regs().af >> 8);
}
}  // namespace

TEST(SubcycleMachine, TxtOutputTapCollectsTheBootBanner) {
  std::vector<uint8_t> rom = read_file("rom/cpc6128.rom");
  if (rom.size() < 0x8000) rom = read_file("../rom/cpc6128.rom");
  if (rom.size() < 0x8000) GTEST_SKIP() << "rom/cpc6128.rom not found";

  subcycle::Machine m;
  ASSERT_TRUE(m.build(rom.data(), rom.size()));
  g_tap_machine = &m;
  g_tapped_text.clear();
  (void)collect_txt_output;
  // The firmware prints its own banner through TXT_OUTPUT (&BB5A): a tap
  // there collects the boot text with the caller's A intact at the fetch.
  ASSERT_TRUE(m.add_tap(0xBB5A, collect_banner, nullptr));
  for (int i = 0; i < 150; ++i) m.run_frame();
  g_tap_machine = nullptr;
  EXPECT_NE(g_tapped_text.find("BASIC 1.1"), std::string::npos)
      << "collected: " << g_tapped_text.substr(0, 120);
}

// F8 regression: taps must not gate the Fast tier (the GUI console taps are
// always armed — a tap-gated batch could never engage there), and the batch
// driver must fire them itself at the instruction boundary with the caller's
// registers intact. fast_frames_run() proves the batch actually engaged: the
// tap firing via a wake/faithful fallback would silently pass otherwise.
TEST(SubcycleMachine, TxtOutputTapFiresUnderTheFastTier) {
  std::vector<uint8_t> rom = read_file("rom/cpc6128.rom");
  if (rom.size() < 0x8000) rom = read_file("../rom/cpc6128.rom");
  if (rom.size() < 0x8000) GTEST_SKIP() << "rom/cpc6128.rom not found";

  subcycle::Machine m;
  ASSERT_TRUE(m.build(rom.data(), rom.size()));
  m.set_run_tier(subcycle::Machine::RunTier::Fast);
  g_tap_machine = &m;
  g_tapped_text.clear();
  ASSERT_TRUE(m.add_tap(0xBB5A, collect_banner, nullptr));
  for (int i = 0; i < 150; ++i) m.run_frame();
  g_tap_machine = nullptr;
  EXPECT_NE(g_tapped_text.find("BASIC 1.1"), std::string::npos)
      << "collected: " << g_tapped_text.substr(0, 120);
  EXPECT_GT(m.fast_frames_run(), 0u)
      << "the batch driver never engaged — the tap gate is back?";
}

// Dormant-device exclusion (beads-7qzk): an unplugged peripheral's tick is
// structurally inert (`if (!plugged) return;`), so recompose_active drops it
// from the per-cycle tick list — saving an indirect call per master cycle. The
// exclusion is observation-neutral (DifferentialHarness.ColdBoot guards that);
// this locks the mechanism itself: a stock machine skips its unplugged
// expansions, and plugging one puts exactly it back.
TEST(SubcycleMachine, DormantPeripheralsLeaveTheTickList) {
  std::vector<uint8_t> rom = read_file("rom/cpc6128.rom");
  if (rom.size() < 0x8000) rom = read_file("../rom/cpc6128.rom");
  if (rom.size() < 0x8000) GTEST_SKIP() << "rom/cpc6128.rom not found";

  subcycle::Machine m;
  ASSERT_TRUE(m.build(rom.data(), rom.size()));
  std::vector<uint8_t> fb(
      static_cast<size_t>(subcycle::kFbWidth) * subcycle::kFbHeight * 3, 0);
  m.attach_framebuffer(fb.data(), subcycle::kFbWidth, subcycle::kFbHeight);

  m.run_frame();  // recompose_active runs at frame start
  const int stock = m.active_tick_count();
  EXPECT_LT(stock, 18)
      << "unplugged expansions + the off-model ASIC are skipped";

  m.set_asic(true);  // plug the ASIC (model 3): re-includes exactly one device
  m.run_frame();
  EXPECT_EQ(m.active_tick_count(), stock + 1) << "the ASIC ticks once plugged";

  m.set_asic(false);
  m.run_frame();
  EXPECT_EQ(m.active_tick_count(), stock) << "unplugging drops it back out";

  // A console TAP no longer arms the probe: taps fire from the machine's own
  // fetch-edge check (service_taps), not the per-cycle probe. So a tap-only
  // machine keeps the probe dormant / out of the tick list.
  ASSERT_TRUE(m.add_tap(0x0000, +[](void*, uint16_t) {}, nullptr));
  m.run_frame();
  EXPECT_EQ(m.active_tick_count(), stock)
      << "a tap does not arm the probe (it uses the cheap fetch-edge path)";

  // A real execution breakpoint DOES arm the probe, bringing it back in.
  ASSERT_EQ(probe_add_exec(m.probe(), 0x4000), 0);
  m.run_frame();
  EXPECT_EQ(m.active_tick_count(), stock + 1)
      << "an armed execution breakpoint rejoins the probe to the tick list";
}

// An expansion ROM the user fits must be readable by the CPC, and removable
// again. attach_rom used to ignore a nullptr, so a slot could be filled but
// never emptied: `rom unload` freed the image while the memory device was
// still pointing at it, and the CPC read freed memory.
TEST(SubcycleMachine, ExpansionRomSlotCanBeFittedAndEmptied) {
  std::vector<uint8_t> rom = read_file("rom/cpc6128.rom");
  if (rom.size() < 0x8000) rom = read_file("../rom/cpc6128.rom");
  if (rom.size() < 0x8000) GTEST_SKIP() << "rom/cpc6128.rom not found";

  subcycle::Machine m;
  ASSERT_TRUE(m.build(rom.data(), rom.size()));

  // Select upper-ROM slot 4 the way the CPC does: RMR (&7Fxx) enables both
  // ROMs, the &DFxx latch picks the slot.
  constexpr int kSlot = 4;
  mem_fast_io_write(m.mem(), 0x7F00, 0x81);
  mem_fast_io_write(m.mem(), 0xDF00, kSlot);

  // An empty slot reads as BASIC — indistinguishable from no board fitted.
  const uint8_t basic0 = mem_peek_cpu(m.mem(), 0xC000);
  const uint8_t basic1 = mem_peek_cpu(m.mem(), 0xC001);

  // A recognisable 16K image; the caller owns it, as the API requires.
  std::vector<uint8_t> fitted(0x4000, 0x00);
  fitted[0] = 0xA5;
  fitted[1] = 0x5A;
  ASSERT_NE(basic0, 0xA5) << "the marker must not collide with BASIC";

  m.attach_rom(kSlot, fitted.data());
  EXPECT_EQ(mem_peek_cpu(m.mem(), 0xC000), 0xA5)
      << "a fitted ROM is not visible to the CPC";
  EXPECT_EQ(mem_peek_cpu(m.mem(), 0xC001), 0x5A);

  m.attach_rom(kSlot, nullptr);
  EXPECT_EQ(mem_peek_cpu(m.mem(), 0xC000), basic0)
      << "an emptied slot must read as BASIC again, not as the freed image";
  EXPECT_EQ(mem_peek_cpu(m.mem(), 0xC001), basic1);
}

// The machine used to allocate a fixed 64K of expansion whatever was asked
// for, so a stock 64K 464 and a 576K Yarek config both booted as a 128K 6128.
TEST(SubcycleMachine, RamSizeFitsTheRequestedExpansion) {
  std::vector<uint8_t> rom = read_file("rom/cpc6128.rom");
  if (rom.size() < 0x8000) rom = read_file("../rom/cpc6128.rom");
  if (rom.size() < 0x8000) GTEST_SKIP() << "rom/cpc6128.rom not found";

  struct Case {
    size_t requested_kb;
    size_t expect_total;
  };
  // 64K has no expansion at all; the rest keep whole 64K banks.
  const Case kCases[] = {{64, 0x10000},
                         {128, 0x20000},
                         {256, 0x40000},
                         {576, 0x90000},
                         {4160, 0x410000}};

  for (const auto& c : kCases) {
    subcycle::Machine m;
    m.set_ram_size(c.requested_kb * 1024);
    ASSERT_TRUE(m.build(rom.data(), rom.size()));
    EXPECT_EQ(m.ram_size(), c.expect_total)
        << c.requested_kb << "K was not fitted";
  }
}

// The Silicon Disc lives in expansion banks 4-7, so it raises the floor —
// but it must not shrink a machine that was asked for more.
TEST(SubcycleMachine, SiliconDiscRaisesTheRamFloorWithoutShrinkingIt) {
  std::vector<uint8_t> rom = read_file("rom/cpc6128.rom");
  if (rom.size() < 0x8000) rom = read_file("../rom/cpc6128.rom");
  if (rom.size() < 0x8000) GTEST_SKIP() << "rom/cpc6128.rom not found";

  subcycle::Machine small;
  small.set_ram_size(128 * 1024);
  ASSERT_TRUE(small.build(rom.data(), rom.size()));
  small.enable_silicon_disc(true);
  EXPECT_GE(small.ram_size(), 0x90000u) << "no room for banks 4-7";

  subcycle::Machine big;
  big.set_ram_size(4160 * 1024);
  ASSERT_TRUE(big.build(rom.data(), rom.size()));
  const size_t before = big.ram_size();
  big.enable_silicon_disc(true);
  EXPECT_EQ(big.ram_size(), before) << "the Silicon Disc shrank the machine";
}

// beads-szc0: on a 6128+ a single step across the firmware's ROM-switching
// OUT (C),C must leave the Gate Array's ROM enables, the memory Device's own
// latch of the same write and the CPU's view of &0000 all agreeing — the
// memory map follows the GA's ROMEN outputs. Synthetic cartridge: bank 0
// disables both ROMs (&7F8D: fn 2, bits 2+3 set) and parks.
TEST(SubcycleMachine, PlusStepAcrossRomSwitchOutKeepsGaAndMemoryAgreeing) {
  std::vector<uint8_t> cart(0x8000, 0);
  const uint8_t prog[] = {0x01, 0x8D, 0x7F,  // LD BC,&7F8D
                          0xED, 0x49,        // OUT (C),C
                          0x18, 0xFE};       // JR $
  std::copy(std::begin(prog), std::end(prog), cart.begin());

  subcycle::Machine m;
  ASSERT_TRUE(m.build(cart.data(), cart.size()));
  m.attach_cartridge(cart.data(), cart.size());
  m.set_asic(true);  // model 3
  m.reset();

  auto expect_agree = [&](uint8_t rom_config, uint8_t cpu_at_0) {
    GateArrayRegs ga{};
    ga_peek(m.gate_array(), &ga);
    MemRegs mr{};
    mem_peek(m.mem(), &mr);
    EXPECT_EQ(rom_config, ga.rom_config) << "PC=" << m.regs().pc;
    EXPECT_EQ(rom_config, mr.rom_config) << "PC=" << m.regs().pc;
    EXPECT_EQ(cpu_at_0, m.peek_mem(0x0000)) << "PC=" << m.regs().pc;
  };

  m.step_instruction();  // LD BC,&7F8D
  ASSERT_EQ(0x0003, m.regs().pc);
  expect_agree(0x00, 0x01);  // both ROMs on: &0000 is the cartridge's LD BC

  m.step_instruction();  // OUT (C),C
  ASSERT_EQ(0x0005, m.regs().pc);
  expect_agree(0x8D, 0x00);  // lower ROM off: &0000 is the RAM underneath
}

// The bulk reads the KCPC server copies whole views with must agree with the
// per-byte accessors on a real, booted machine: the CPU view, the banked RAM
// view, physical RAM across the base/expansion border, and the ROMs.
TEST(SubcycleMachine, BulkReadsMatchThePerByteAccessors) {
  std::vector<uint8_t> rom = read_file("rom/cpc6128.rom");
  if (rom.size() < 0x8000) rom = read_file("../rom/cpc6128.rom");
  if (rom.size() < 0x8000) GTEST_SKIP() << "rom/cpc6128.rom not found";

  subcycle::Machine m;
  m.set_ram_size(128 * 1024);
  ASSERT_TRUE(m.build(rom.data(), rom.size()));
  for (int i = 0; i < 60; ++i) m.run_frame();  // the firmware has drawn
  m.ram_write(0x10000 + 0x123, 0x77);          // expansion bank 0
  m.ram_write(0x1FFFF, 0x99);                  // the very last byte

  std::vector<uint8_t> cpu(0x10000), ram(0x10000);
  m.peek_mem_range(0, cpu.data(), cpu.size());
  m.peek_ram_range(0, ram.data(), ram.size());
  for (uint32_t a = 0; a < 0x10000; ++a) {
    ASSERT_EQ(cpu[a], m.peek_mem(static_cast<uint16_t>(a))) << "cpu " << a;
    ASSERT_EQ(ram[a], mem_peek_ram(m.mem(), static_cast<uint16_t>(a)))
        << "ram " << a;
  }
  EXPECT_NE(cpu, ram) << "after boot a ROM is paged in: the views differ";

  ASSERT_EQ(m.ram_size(), 0x20000U);
  std::vector<uint8_t> phys(m.ram_size());
  m.ram_copy(0, phys.data(), phys.size());
  for (size_t a = 0; a < phys.size(); ++a) {
    ASSERT_EQ(phys[a], m.ram_read(a)) << "phys " << a;
  }
  // A range inside the expansion, and one across the 64K border.
  uint8_t part[0x200];
  m.ram_copy(0x10000 + 0x100, part, sizeof(part));
  EXPECT_EQ(part[0x23], 0x77);
  m.ram_copy(0xFF00, part, sizeof(part));
  for (size_t i = 0; i < sizeof(part); ++i) {
    ASSERT_EQ(part[i], m.ram_read(0xFF00 + i)) << "border " << i;
  }

  // The ROMs as built: firmware below, BASIC above, paged in or not.
  EXPECT_EQ(std::vector<uint8_t>(m.lower_rom(), m.lower_rom() + 0x4000),
            std::vector<uint8_t>(rom.begin(), rom.begin() + 0x4000));
  EXPECT_EQ(std::vector<uint8_t>(m.upper_rom(0), m.upper_rom(0) + 0x4000),
            std::vector<uint8_t>(rom.begin() + 0x4000, rom.begin() + 0x8000));
}

// The stereo wiring through the output stage: channel A is heard on the left
// only, C on the right only, B on both at 45 % of it.
TEST(SubcycleMachine, EachPsgChannelReachesItsSideOfTheStereoPair) {
  std::vector<uint8_t> rom = read_file("rom/cpc6128.rom");
  if (rom.size() < 0x8000) rom = read_file("../rom/cpc6128.rom");
  if (rom.size() < 0x8000) GTEST_SKIP() << "rom/cpc6128.rom not found";

  struct Side {
    double left, right;
  };
  auto play = [&rom](int chan) {
    subcycle::Machine m;
    EXPECT_TRUE(m.build(rom.data(), rom.size()));
    // Past the firmware's own PSG set-up.
    for (int i = 0; i < 20; ++i) m.run_frame();
    const Device* psg = m.psg();
    for (uint8_t r = 0; r < 6; ++r) psg_poke_reg(psg, r, r % 2 ? 1 : 0);
    psg_poke_reg(psg, 7, static_cast<uint8_t>(0x3F & ~(1 << chan)));
    for (int c = 0; c < 3; ++c)
      psg_poke_reg(psg, static_cast<uint8_t>(8 + c), c == chan ? 15 : 0);
    for (int i = 0; i < 10; ++i) m.run_frame();  // the DC block settles
    double l = 0, r = 0;
    size_t n = 0;
    for (int i = 0; i < 10; ++i) {
      m.run_frame();
      const std::vector<int16_t>& a = m.audio();
      for (size_t k = 0; k + 1 < a.size(); k += 2, ++n) {
        l += static_cast<double>(a[k]) * a[k];
        r += static_cast<double>(a[k + 1]) * a[k + 1];
      }
    }
    return Side{std::sqrt(l / static_cast<double>(n)),
                std::sqrt(r / static_cast<double>(n))};
  };
  // A square wave at full volume: 8680 peak to peak, RMS 4340.
  const Side a = play(0), b = play(1), c = play(2);
  EXPECT_NEAR(a.left, 4340, 200);
  EXPECT_LT(a.right, 50);
  EXPECT_NEAR(c.right, 4340, 200);
  EXPECT_LT(c.left, 50);
  EXPECT_NEAR(b.left / a.left, 10.0 / 22.0, 0.01);  // 22K against 10K
  EXPECT_NEAR(b.left, b.right, 1);
}

// Bank zero serves DD at &3FFD, then selects block 2. Only that block
// holds the ED at &3FFE that makes &3FFF another opcode fetch.
TEST(SubcycleMachine, FastBreakpointFollowsXprBlockSwitchDuringPrefixes) {
  using Tier = subcycle::Machine::RunTier;
  std::vector<uint8_t> cart(96 * 0x4000);
  cart[0x200] = 0xC3;  // NOPs, then JP &3FFD
  cart[0x201] = 0xFD;
  cart[0x202] = 0x3F;
  cart[0x3FFD] = 0xDD;
  cart[64 * 0x4000 + 0x3FFE] = 0xED;
  cart[32 * 0x4000 + 0x3FFF] = 0x44;
  uint64_t stopped = 0;
  for (const auto tier : {Tier::Wake, Tier::Fast}) {
    SCOPED_TRACE(static_cast<int>(tier));
    subcycle::Machine machine;
    ASSERT_TRUE(machine.build(cart.data(), 0x8000));
    machine.attach_cartridge(cart.data(), cart.size());
    machine.set_asic(true);
    // Give both tiers a full frame before the first VSYNC.
    const uint8_t regs[] = {63, 40, 46, 0x8E, 38, 0, 25, 30, 0, 7};
    for (uint8_t i = 0; i < 10; ++i) crtc_poke_reg(machine.crtc(), i, regs[i]);
    machine.set_run_tier(tier);
    ASSERT_EQ(machine.effective_run_tier(), tier);
    ASSERT_EQ(probe_add_exec(machine.probe(), 0x3FFF), 0);
    machine.run_frame();
    ProbeHit hit{};
    ASSERT_TRUE(machine.probe_hit(&hit));
    EXPECT_EQ(hit.addr, 0x3FFF);
    if (tier == Tier::Wake)
      stopped = machine.master_cycle();
    else
      EXPECT_EQ(machine.master_cycle(), stopped);
  }
}

// Breakpoints keep the Fast tier: its batch hands over before an instruction
// whose opcode fetches hit an exec breakpoint, and the per-cycle remainder
// latches the hit. Fast and Wake twins must stop at the same master cycle with
// the same registers: at the second opcode byte after CB and ED, at the CB of
// DD CB d op (not at its opcode byte, a plain read), and at 0x0038 when the
// interrupt is taken, and have painted the same frame so far. A breakpoint
// that is never reached must leave the frames batched.
TEST(SubcycleMachine, FastStopsAtBreakpointsWhereWakeDoes) {
  std::vector<uint8_t> rom = read_file("rom/cpc6128.rom");
  if (rom.size() < 0x8000) rom = read_file("../rom/cpc6128.rom");
  if (rom.size() < 0x8000) GTEST_SKIP() << "rom/cpc6128.rom not found";

  struct Side {
    subcycle::Machine m;
    std::vector<uint8_t> fb = std::vector<uint8_t>(
        static_cast<size_t>(subcycle::kFbWidth) * subcycle::kFbHeight * 3);
  };
  Side fast, wake;
  for (Side* s : {&fast, &wake}) {
    ASSERT_TRUE(s->m.build(rom.data(), rom.size()));
    s->m.attach_framebuffer(s->fb.data(), subcycle::kFbWidth,
                            subcycle::kFbHeight);
  }
  fast.m.set_run_tier(subcycle::Machine::RunTier::Fast);
  wake.m.set_run_tier(subcycle::Machine::RunTier::Wake);
  for (int f = 0; f < 100; ++f)
    for (Side* s : {&fast, &wake}) s->m.run_frame();  // to BASIC's Ready

  // Armed but never reached: the Fast twin still batches its frames.
  for (Side* s : {&fast, &wake})
    ASSERT_EQ(probe_add_exec(s->m.probe(), 0x7000), 0);
  const uint32_t batched = fast.m.fast_frames_run();
  for (int f = 0; f < 10; ++f)
    for (Side* s : {&fast, &wake}) s->m.run_frame();
  EXPECT_GE(fast.m.fast_frames_run(), batched + 9);
  EXPECT_FALSE(fast.m.probe_hit(nullptr));
  EXPECT_EQ(fast.fb, wake.fb);

  const uint8_t prog[] = {
      0xDD, 0x21, 0x00, 0x90,  // 8000 LD IX,#9000
      0xCB, 0x47,              // 8004 BIT 0,A       (M1 at 8004, 8005)
      0xDD, 0xCB, 0x00, 0x46,  // 8006 BIT 0,(IX+0)  (M1 at 8006, 8007 only)
      0xED, 0x44,              // 800A NEG           (M1 at 800A, 800B)
      0x06, 0x40,              // 800C LD B,#40
      0x10, 0xFE,              // 800E DJNZ $
      0xDD, 0xFD, 0xDD, 0xFD,  // 8010 redundant prefixes
      0xDD, 0xFD, 0xED, 0x44,  // 8014 NEG (M1 at 8017)
      0x18, 0xE6,              // 8018 JR #8000
  };
  // As PlusCartBoot.FastTierMatchesWakeOnMidFrameModeSplits: the side that
  // would begin first gets NOPs before the program.
  const auto start = [](const Side* s) {
    const uint64_t t = s->m.regs().tstates;
    return (t & 3) == 0 ? t : (t | 3) + 5;
  };
  const uint64_t begin = std::max(start(&fast), start(&wake));
  for (Side* s : {&fast, &wake}) {
    const uint64_t nops = (begin - start(s)) / 4;
    ASSERT_LT(nops, 16u);
    const uint16_t entry = static_cast<uint16_t>(0x8000 - nops);
    for (uint16_t a = entry; a < 0x8000; ++a) s->m.poke_mem(a, 0x00);
    for (size_t i = 0; i < sizeof(prog); ++i)
      s->m.poke_mem(static_cast<uint16_t>(0x8000 + i), prog[i]);
    Z80Regs r = s->m.regs();
    r.pc = entry;
    s->m.set_regs(r);
    for (uint16_t a : {0x8005, 0x8007, 0x8009, 0x800B, 0x8017, 0x0038})
      ASSERT_EQ(probe_add_exec(s->m.probe(), a), 0);
  }

  struct Stop {
    uint16_t addr;
    uint64_t master;
    Z80Regs r;
    std::vector<uint8_t> fb;  // the frame painted so far
  };
  const auto stops = [](Side* s, int n) {
    std::vector<Stop> out;
    for (int f = 0; f < 4000 && static_cast<int>(out.size()) < n; ++f) {
      s->m.run_frame();
      ProbeHit hit{};
      if (!s->m.probe_hit(&hit)) continue;
      out.push_back({hit.addr, s->m.master_cycle(), s->m.regs(), s->fb});
      s->m.probe_resume();
    }
    return out;
  };
  const std::vector<Stop> a = stops(&fast, 40);
  const std::vector<Stop> b = stops(&wake, 40);
  ASSERT_EQ(a.size(), 40u);
  ASSERT_EQ(b.size(), 40u);
  bool seen[5] = {};
  for (size_t i = 0; i < a.size(); ++i) {
    EXPECT_EQ(a[i].addr, b[i].addr) << "stop " << i;
    EXPECT_EQ(a[i].master, b[i].master) << "stop " << i;
    // tstates is left out: set_regs zeroed it at the two sides' own
    // starting points (a µs apart at most).
    const Z80Regs& x = a[i].r;
    const Z80Regs& y = b[i].r;
    EXPECT_TRUE(x.pc == y.pc && x.sp == y.sp && x.af == y.af && x.bc == y.bc &&
                x.de == y.de && x.hl == y.hl && x.ix == y.ix && x.iy == y.iy &&
                x.r == y.r && x.iff1 == y.iff1 &&
                x.instr_count - a[0].r.instr_count ==
                    y.instr_count - b[0].r.instr_count)
        << "stop " << i << " at " << a[i].addr;
    EXPECT_TRUE(a[i].fb == b[i].fb) << "stop " << i << ": the frame so far";
    EXPECT_NE(a[i].addr, 0x8009) << "an operand read is not a fetch";
    if (a[i].addr == 0x8005) seen[0] = true;
    if (a[i].addr == 0x8007) seen[1] = true;
    if (a[i].addr == 0x800B) seen[2] = true;
    if (a[i].addr == 0x0038) seen[3] = true;
    if (a[i].addr == 0x8017) seen[4] = true;
  }
  EXPECT_TRUE(seen[0] && seen[1] && seen[2] && seen[3] && seen[4]);
}
