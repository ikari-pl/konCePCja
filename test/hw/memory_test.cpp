/* memory_test.cpp — the CPC memory map: ROM overlays, banking I/O, and a boot
 * from lower ROM. See docs/hardware/memory-device.md. */

#include "hw/memory.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include "hw/board.h"
#include "hw/z80.h"
#include "subcycle/machine.h"

namespace {

struct MemRig {
  std::vector<uint8_t> mem = std::vector<uint8_t>(mem_state_size());
  Board board;
  Device dev;
};

void make_mem(MemRig& rig) {
  rig.dev = mem_init(rig.mem.data());
  board_init(&rig.board);
  board_add(&rig.board, rig.dev);
  board_reset(&rig.board);
}

uint8_t rd(MemRig& rig, uint16_t addr) {
  rig.board.bus = bus_resting();
  rig.board.bus.cpu.mreq = true;
  rig.board.bus.cpu.rd = true;
  rig.board.bus.cpu.addr = addr;
  board_tick(&rig.board);
  return rig.board.bus.cpu.data;
}
void wr(MemRig& rig, uint16_t addr, uint8_t val) {
  rig.board.bus = bus_resting();
  rig.board.bus.cpu.mreq = true;
  rig.board.bus.cpu.wr = true;
  rig.board.bus.cpu.addr = addr;
  rig.board.bus.cpu.data = val;
  board_tick(&rig.board);
  // RAM commits the latched write on the next cycle (docs §4b) — a real
  // access is always followed by more bus cycles; give the rig one.
  rig.board.bus = bus_resting();
  board_tick(&rig.board);
}
void io(MemRig& rig, uint8_t data) {  // GA banking write
  rig.board.bus = bus_resting();
  rig.board.bus.cpu.iorq = true;
  rig.board.bus.cpu.wr = true;
  rig.board.bus.cpu.addr = 0x7F00;
  rig.board.bus.cpu.data = data;
  board_tick(&rig.board);
}

// Always-on clock for the boot test.
void mclk_tick(void*, const Bus*, Bus* out) { out->clk.cpu = true; }
size_t mclk_size(const void*) { return 1; }
void mclk_save(const void*, void* b) { *static_cast<uint8_t*>(b) = 0; }
void mclk_load(void*, const void*) {}
Device mclk_device() {
  static uint8_t d = 0;
  return Device{&d,        "clk",     mclk_tick, [](void*) {},
                mclk_size, mclk_save, mclk_load};
}

}  // namespace

// An expansion's /RAMDIS settles one tick behind the strobes, so the memory
// Device commits a latched write on the FOLLOWING cycle and lets that late
// /RAMDIS veto it (memory.cpp §4b). And /RAMDIS on a read makes the internal
// RAM decode yield the data bus to the expansion. Previously untested.
TEST(Memory, RamdisVetoesTheLateWriteAndYieldsReads) {
  MemRig rig;
  make_mem(rig);

  // Baseline: an unvetoed write lands in RAM.
  wr(rig, 0x8000, 0xAB);
  EXPECT_EQ(rd(rig, 0x8000), 0xAB);

  // A write whose COMMIT cycle carries /RAMDIS (an expansion claimed it): the
  // one-tick-late latch is vetoed and RAM keeps its old value.
  rig.board.bus = bus_resting();
  rig.board.bus.cpu.mreq = true;
  rig.board.bus.cpu.wr = true;
  rig.board.bus.cpu.addr = 0x8000;
  rig.board.bus.cpu.data = 0xCD;
  board_tick(&rig.board);  // access: latches the write
  rig.board.bus = bus_resting();
  rig.board.bus.cpu.ramdis = true;  // the commit cycle, but /RAMDIS is up
  board_tick(&rig.board);
  EXPECT_EQ(rd(rig, 0x8000), 0xAB) << "the late /RAMDIS vetoed the write";

  // /RAMDIS on a READ: the memory Device must NOT drive the bus (it yields to
  // the expansion), so the data line stays the floating pull-up 0xFF instead of
  // the RAM byte 0xAB it would otherwise drive.
  rig.board.bus = bus_resting();
  rig.board.bus.cpu.mreq = true;
  rig.board.bus.cpu.rd = true;
  rig.board.bus.cpu.ramdis = true;
  rig.board.bus.cpu.addr = 0x8000;
  board_tick(&rig.board);
  EXPECT_EQ(rig.board.bus.cpu.data, 0xFF)
      << "/RAMDIS: internal RAM yields — the bus floats high, not 0xAB";
}

TEST(Memory, RomOverlaysAndBankingIO) {
  MemRig rig;
  make_mem(rig);
  uint8_t lower[0x4000] = {0};
  lower[0] = 0xAA;
  lower[1] = 0xBB;
  uint8_t upper[0x4000] = {0};
  upper[0] = 0xCC;
  mem_load_lower_rom(&rig.dev, lower, sizeof(lower));
  mem_load_upper_rom(&rig.dev, upper, sizeof(upper));

  EXPECT_EQ(rd(rig, 0x0000), 0xAA) << "lower ROM overlays 0x0000 by default";
  EXPECT_EQ(rd(rig, 0xC000), 0xCC) << "upper ROM overlays 0xC000 by default";
  EXPECT_EQ(rd(rig, 0x8000), 0x00) << "middle is RAM";

  wr(rig, 0x0000, 0x11);  // write-through: lands in RAM under the ROM
  EXPECT_EQ(rd(rig, 0x0000), 0xAA) << "ROM still visible after the RAM write";
  io(rig, 0x80 | 0x04);  // mode reg, bit2 = lower-ROM disable
  EXPECT_EQ(rd(rig, 0x0000), 0x11)
      << "RAM revealed when the lower ROM is disabled";
  io(rig, 0x80);  // re-enable lower ROM
  EXPECT_EQ(rd(rig, 0x0000), 0xAA);

  io(rig, 0x80 | 0x08);  // bit3 = upper-ROM disable
  EXPECT_EQ(rd(rig, 0xC000), 0x00)
      << "RAM revealed when the upper ROM is disabled";

  MemRegs mr{};
  mem_peek(&rig.dev, &mr);
  EXPECT_EQ(mr.rom_config & 0x08, 0x08);
}

// A game variable living UNDER the lower ROM must read back as the value the
// program stored, not as the firmware byte overlaying it.
//
// Reported from the GUI against Fruity Frank's lives counter at &1AF1: in the
// CPU-visible view the cell appears to flicker between 3 (the RAM value) and
// &3E (what the 6128 OS ROM actually holds at &1AF1) as the firmware pages the
// lower ROM in and out. mem_peek_ram is the stable view a memory editor needs.
TEST(Memory, PeekRamIgnoresRomOverlaysWhilePeekCpuHonoursThem) {
  MemRig rig;
  make_mem(rig);
  uint8_t lower[0x4000] = {0};
  lower[0x1AF1] = 0x3E;  // the byte the real 6128 OS ROM holds at this address
  mem_load_lower_rom(&rig.dev, lower, sizeof(lower));

  wr(rig, 0x1AF1, 0x03);  // "3 lives" — write-through, lands in RAM under ROM

  // Lower ROM banked in: the CPU sees firmware, the RAM view sees the game.
  EXPECT_EQ(mem_peek_cpu(&rig.dev, 0x1AF1), 0x3E)
      << "CPU view must report what the Z80 would actually read";
  EXPECT_EQ(mem_peek_ram(&rig.dev, 0x1AF1), 0x03)
      << "RAM view must report the byte the program stored";

  // Lower ROM banked out: both views agree.
  io(rig, 0x80 | 0x04);
  EXPECT_EQ(mem_peek_cpu(&rig.dev, 0x1AF1), 0x03);
  EXPECT_EQ(mem_peek_ram(&rig.dev, 0x1AF1), 0x03);

  // ROM back in — the RAM view must NOT have moved. That stability is the bug
  // this test exists for: the value must not flicker with the ROM state.
  io(rig, 0x80);
  EXPECT_EQ(mem_peek_ram(&rig.dev, 0x1AF1), 0x03)
      << "RAM view flickered as the lower ROM was paged back in";
}

// mem_peek_ram is the read counterpart of mem_poke_cpu: both resolve through
// banked_ptr, so a poke followed by a peek at the same address must agree even
// where a ROM overlays that address.
TEST(Memory, PeekRamIsTheReadCounterpartOfPokeCpu) {
  MemRig rig;
  make_mem(rig);
  uint8_t lower[0x4000] = {0};
  lower[0x2000] = 0xFF;
  mem_load_lower_rom(&rig.dev, lower, sizeof(lower));

  mem_poke_cpu(&rig.dev, 0x2000, 0x5A);
  EXPECT_EQ(mem_peek_ram(&rig.dev, 0x2000), 0x5A);
  EXPECT_EQ(mem_peek_cpu(&rig.dev, 0x2000), 0xFF) << "ROM still overlays";
}

TEST(Memory, Z80BootsFromLowerRom) {
  // Program in lower ROM: LD A,0x42 ; LD (0x8000),A ; HALT — proving the Z80
  // fetches and runs code from ROM at reset (PC=0).
  const uint8_t boot[] = {0x3E, 0x42, 0x32, 0x00, 0x80, 0x76};

  std::vector<uint8_t> mmem(mem_state_size());
  Device mdev = mem_init(mmem.data());
  std::vector<uint8_t> zmem(z80_state_size());
  Device zdev = z80_init(zmem.data());
  Board board;
  board_init(&board);
  board_add(&board, mclk_device());
  board_add(&board, mdev);
  board_add(&board, zdev);
  board_reset(&board);
  mem_load_lower_rom(&mdev, boot,
                     sizeof(boot));  // after reset (reset keeps ROM anyway)

  Z80Regs r{};
  for (int tick = 0; tick < 4000; ++tick) {
    board_tick(&board);
    z80_peek(&zdev, &r);
    if (r.halted) break;
  }
  EXPECT_EQ(r.halted, 1) << "the Z80 ran the ROM program to HALT";
  EXPECT_EQ(static_cast<uint8_t>(r.af >> 8), 0x42);
  EXPECT_EQ(mem_read_ram(&mdev, 0x8000), 0x42)
      << "ROM code wrote 0x42 to RAM at 0x8000";
}

// The GA's video fetch port reads RAM even where a ROM overlays the same
// address for CPU reads — on the real board the GA's DRAM access never sees the
// ROMs.
TEST(Memory, VideoFetchPortIgnoresRomOverlays) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> upper(0x4000, 0xAA);
  mem_load_upper_rom(&rig.dev, upper.data(), upper.size());
  mem_write_ram(&rig.dev, 0xC123, 0x55);

  EXPECT_EQ(rd(rig, 0xC123), 0xAA) << "CPU read sees the upper-ROM overlay";

  rig.board.bus = bus_resting();
  rig.board.bus.ram.fetch = true;
  rig.board.bus.ram.addr = 0xC123;
  board_tick(&rig.board);
  EXPECT_EQ(rig.board.bus.ram.data, 0x55) << "the video fetch always reads RAM";
}

// The Plus sound DMA reads its lists from RAM. A GX4000 plays a list in RAM
// while a cartridge page is paged over its address (issue #256): the ROM the
// CPU sees there is not what the DMA reads.
TEST(Memory, DmaFetchPortIgnoresRomOverlays) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> cart(2 * 0x4000);
  for (size_t i = 0; i < cart.size(); ++i)
    cart[i] = static_cast<uint8_t>(0xB0 + (i >> 14));
  mem_load_cartridge(&rig.dev, cart.data(), cart.size());
  mem_write_ram(&rig.dev, 0x0123, 0x55);  // under the lower ROM (cart bank 0)
  mem_write_ram(&rig.dev, 0xC123, 0x66);  // under the upper ROM (cart bank 1)

  EXPECT_EQ(rd(rig, 0x0123), 0xB0) << "the CPU sees the cartridge's page";
  EXPECT_EQ(rd(rig, 0xC123), 0xB1) << "the CPU sees the cartridge's page";

  for (auto [addr, ram] : {std::pair<uint16_t, uint8_t>{0x0123, 0x55},
                           std::pair<uint16_t, uint8_t>{0xC123, 0x66}}) {
    rig.board.bus = bus_resting();
    rig.board.bus.dma.fetch = true;
    rig.board.bus.dma.addr = addr;
    board_tick(&rig.board);
    EXPECT_EQ(rig.board.bus.dma.data, ram)
        << "the DMA reads RAM at " << addr << ", not the ROM paged over it";
  }
}

// ---- 6128 PAL RAM banking (docs/hardware/memory-device.md §2b) ----

namespace {
// An I/O write to an arbitrary port (the PAL decodes A15 low; Yarek uses
// A10..A8).
void iow(MemRig& rig, uint16_t port, uint8_t data) {
  rig.board.bus = bus_resting();
  rig.board.bus.cpu.iorq = true;
  rig.board.bus.cpu.wr = true;
  rig.board.bus.cpu.addr = port;
  rig.board.bus.cpu.data = data;
  board_tick(&rig.board);
}
}  // namespace

TEST(Memory, BankingInertWithoutExpansion) {
  MemRig rig;
  make_mem(rig);
  wr(rig, 0x8000, 0x11);
  iow(rig, 0x7F00,
      0xC2);  // config 2 (whole 64K → expansion) — but none attached
  EXPECT_EQ(rd(rig, 0x8000), 0x11) << "no expansion → the PAL latch is inert";
}

TEST(Memory, Config2MapsWholeExpansionBank) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> exp(0x10000, 0);
  mem_attach_expansion(&rig.dev, exp.data(), exp.size());

  iow(rig, 0x7F00, 0xC2);  // config 2: slots 0-3 → expansion pages 4-7
  wr(rig, 0x8000, 0x77);   // slot 2 → page 6 → expansion offset 2*16K
  EXPECT_EQ(exp[0x8000], 0x77) << "write landed in the expansion bank";
  EXPECT_EQ(mem_read_ram(&rig.dev, 0x8000), 0x00) << "base RAM untouched";
  EXPECT_EQ(rd(rig, 0x8000), 0x77) << "read comes back from the expansion";

  iow(rig, 0x7F00, 0xC0);  // back to config 0
  EXPECT_EQ(rd(rig, 0x8000), 0x00) << "base RAM visible again";
}

// Unlike mem_read_ram, which only ever sees the base 64K, mem_peek_ram follows
// RAM banking. This is what made the two engines disagree: engine=1 answered
// the memory-hex "RAM view" with base RAM while the legacy core answered with
// the banked byte.
TEST(Memory, PeekRamFollowsRamBankingUnlikeReadRam) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> exp(0x10000, 0);
  mem_attach_expansion(&rig.dev, exp.data(), exp.size());

  iow(rig, 0x7F00, 0xC2);  // config 2: slots 0-3 -> expansion pages 4-7
  wr(rig, 0x8000, 0x77);   // slot 2 -> expansion, not base RAM

  EXPECT_EQ(mem_read_ram(&rig.dev, 0x8000), 0x00)
      << "mem_read_ram bypasses banking and sees only base RAM";
  EXPECT_EQ(mem_peek_ram(&rig.dev, 0x8000), 0x77)
      << "mem_peek_ram must follow banking into the expansion page";
}

TEST(Memory, Config3AliasesBasePage3IntoSlot1) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> exp(0x10000, 0);
  mem_attach_expansion(&rig.dev, exp.data(), exp.size());

  iow(rig, 0x7F00, 0xC3);  // config 3: slot 1 → base page 3 (the CP/M+ map)
  wr(rig, 0x4123, 0x5A);
  EXPECT_EQ(mem_read_ram(&rig.dev, 0xC123), 0x5A)
      << "slot 1 write surfaced at base 0xC000 (page 3)";
}

TEST(Memory, Configs4To7MapExpansionPagesIntoSlot1) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> exp(0x10000, 0);
  mem_attach_expansion(&rig.dev, exp.data(), exp.size());

  for (uint8_t cfg = 4; cfg <= 7; ++cfg) {
    iow(rig, 0x7F00, static_cast<uint8_t>(0xC0 | cfg));
    wr(rig, 0x4000, static_cast<uint8_t>(0x90 + cfg));
  }
  for (uint8_t cfg = 4; cfg <= 7; ++cfg) {
    EXPECT_EQ(exp[static_cast<size_t>(cfg - 4) << 14], 0x90 + cfg)
        << "config " << int(cfg) << " → expansion page " << int(cfg - 4);
  }
}

TEST(Memory, DkTronicsBankSelectBits3To5) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> exp(8 * 0x10000, 0);  // 512K = 8 banks
  mem_attach_expansion(&rig.dev, exp.data(), exp.size());

  for (uint8_t bank = 0; bank < 8; ++bank) {
    iow(rig, 0x7F00, static_cast<uint8_t>(0xC4 | (bank << 3)));  // cfg 4 + bank
    wr(rig, 0x4000, static_cast<uint8_t>(0xA0 + bank));
  }
  for (uint8_t bank = 0; bank < 8; ++bank) {
    EXPECT_EQ(exp[static_cast<size_t>(bank) * 0x10000], 0xA0 + bank)
        << "bank " << int(bank) << " selected by data bits 3-5";
  }
}

TEST(Memory, YarekExtendedBanksFromInvertedAddressBits) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> exp(16 * 0x10000, 0);  // 1 MB = 16 banks
  mem_attach_expansion(&rig.dev, exp.data(), exp.size());

  // Standard port &7Fxx: A10..A8 = 111 → ext 0 → banks 0-7 (backward
  // compatible).
  iow(rig, 0x7F00, 0xC4);
  wr(rig, 0x4000, 0x11);
  EXPECT_EQ(exp[0x0000], 0x11) << "port &7F00 → ext 0 → bank 0";

  // Port &7Exx: A8 = 0 → ext 1 → banks 8-15.
  iow(rig, 0x7E00, 0xC4);
  wr(rig, 0x4000, 0x22);
  EXPECT_EQ(exp[8u * 0x10000], 0x22) << "port &7E00 → ext 1 → bank 8";

  iow(rig, 0x7E00, static_cast<uint8_t>(0xC4 | (7 << 3)));  // bank 8+7 = 15
  wr(rig, 0x4000, 0x33);
  EXPECT_EQ(exp[15u * 0x10000], 0x33)
      << "ext 1 + bits 111 → bank 15 (the megabyte)";
}

// The documented ports of a 4 MB expansion: &7Fxx, &7Exx ... &78xx are eight
// successive 512K blocks, and A13-A11 take no part in it.
TEST(Memory, YarekPortsReachAllEightBlocks) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> exp(64 * 0x10000, 0);
  mem_attach_expansion(&rig.dev, exp.data(), exp.size());
  for (size_t block = 0; block < 8; ++block) {
    iow(rig, static_cast<uint16_t>(0x7F00 - (block << 8)), 0xC4);
    wr(rig, 0x4000, static_cast<uint8_t>(0x10 + block));
  }
  for (size_t block = 0; block < 8; ++block)
    EXPECT_EQ(exp[block * 8 * 0x10000], 0x10 + block) << "block " << block;
  iow(rig, 0x4700, 0xC4);
  wr(rig, 0x4000, 0x99);
  EXPECT_EQ(exp[0], 0x99) << "A13-A11 low still select the first block";
}

TEST(Memory, SmallExpansionsIgnoreYarekBits) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> exp(8 * 0x10000, 0);  // 512K: 3-bit banks only
  mem_attach_expansion(&rig.dev, exp.data(), exp.size());

  iow(rig, 0x7E00, 0xC4);  // would be bank 8 under Yarek — must stay bank 0
  wr(rig, 0x4000, 0x44);
  EXPECT_EQ(exp[0x0000], 0x44) << "≤512K expansions use only data bits 3-5";
}

TEST(Memory, OutOfRangeBankFallsBackToBank0) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> exp(0x10000, 0);  // one bank only
  mem_attach_expansion(&rig.dev, exp.data(), exp.size());

  iow(rig, 0x7F00, static_cast<uint8_t>(0xC4 | (3 << 3)));  // bank 3 of 1
  wr(rig, 0x4000, 0x66);
  EXPECT_EQ(exp[0x0000], 0x66) << "out-of-range bank select → bank 0";
}

TEST(Memory, VideoFetchIsNeverBanked) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> exp(0x10000, 0xEE);
  mem_attach_expansion(&rig.dev, exp.data(), exp.size());
  mem_write_ram(&rig.dev, 0xC123, 0x33);

  iow(rig, 0x7F00, 0xC2);  // whole 64K banked to the expansion for the CPU...
  rig.board.bus = bus_resting();
  rig.board.bus.ram.fetch = true;
  rig.board.bus.ram.addr = 0xC123;
  board_tick(&rig.board);
  EXPECT_EQ(rig.board.bus.ram.data, 0x33)
      << "...but the GA's video fetch still reads the base 64K";
}

TEST(Memory, RomOverlayWinsOverBankedPage) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> exp(0x10000, 0);
  mem_attach_expansion(&rig.dev, exp.data(), exp.size());
  std::vector<uint8_t> upper(0x4000, 0xAA);
  mem_load_upper_rom(&rig.dev, upper.data(), upper.size());

  iow(rig, 0x7F00,
      0xC2);  // slot 3 → expansion page 7, but the upper ROM is enabled
  EXPECT_EQ(rd(rig, 0xC000), 0xAA)
      << "ROM overlay beats the banked page for reads";
  wr(rig, 0xC000, 0x55);
  EXPECT_EQ(exp[3u << 14], 0x55) << "the write went through to the banked page";
}

// ---- Multi-ROM select (&DF) — docs/hardware/memory-device.md §2c ----

TEST(Memory, RomSelectLatchesOnA13LowWrites) {
  MemRig rig;
  make_mem(rig);
  MemRegs r{};

  iow(rig, 0xDF00, 7);  // the conventional port
  mem_peek(&rig.dev, &r);
  EXPECT_EQ(r.rom_select, 7);

  iow(rig, 0x9F00,
      3);  // any A13-low write latches (board logic decodes A13 only)
  mem_peek(&rig.dev, &r);
  EXPECT_EQ(r.rom_select, 3);

  iow(rig, 0xFF00, 5);  // A13 high → not the ROM select
  mem_peek(&rig.dev, &r);
  EXPECT_EQ(r.rom_select, 3) << "A13-high writes must not touch the latch";
}

TEST(Memory, RomSelectSwitchesUpperRomAndFallsBackToBasic) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> basic(0x4000, 0xAA);
  mem_load_upper_rom(&rig.dev, basic.data(), basic.size());  // "BASIC"
  std::vector<uint8_t> amsdos(0x4000, 0xD5);
  mem_attach_rom(&rig.dev, 7, amsdos.data());  // "AMSDOS" at slot 7

  EXPECT_EQ(rd(rig, 0xC000), 0xAA) << "select 0 (reset) = BASIC";
  iow(rig, 0xDF00, 7);
  EXPECT_EQ(rd(rig, 0xC000), 0xD5) << "select 7 = the attached ROM";
  iow(rig, 0xDF00, 42);
  EXPECT_EQ(rd(rig, 0xC000), 0xAA) << "unpopulated select falls back to BASIC";
  iow(rig, 0xDF00, 0);
  EXPECT_EQ(rd(rig, 0xC000), 0xAA) << "select 0 = BASIC again";
}

TEST(Memory, RomSelectRespectsUpperRomEnableAndWrites) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> amsdos(0x4000, 0xD5);
  mem_attach_rom(&rig.dev, 7, amsdos.data());
  iow(rig, 0xDF00, 7);

  io(rig, 0x80 | 0x08);  // GA: disable the upper ROM
  EXPECT_EQ(rd(rig, 0xC000), 0x00)
      << "upper ROM disabled → RAM, whatever is selected";
  io(rig, 0x80);  // re-enable
  EXPECT_EQ(rd(rig, 0xC000), 0xD5);

  wr(rig, 0xC123, 0x66);  // writes pass through the selected ROM into RAM
  EXPECT_EQ(mem_read_ram(&rig.dev, 0xC123), 0x66);
  EXPECT_EQ(rd(rig, 0xC123), 0xD5) << "the ROM still answers reads";
}

// ---------------------------------------------------------------------------
// Fast-tier batch seam (memory.h §batch, beads-f0bq): mem_fast_read/write must
// be VIEW-IDENTICAL to the proven per-cycle decode (mem_peek_cpu / mem_poke_cpu
// resolve through the same helpers) under every banking configuration, and
// mem_fast_io_write must be LATCH-IDENTICAL to the bus-snooped decode.
// ---------------------------------------------------------------------------

namespace {

// Distinguishable content everywhere: base pages 0xA0+page, expansion banks
// 0xE0+bank(+page in low nibble), ROMs 0x10/0x20.
void seed_all(MemRig& rig, std::vector<uint8_t>& expansion) {
  for (uint32_t a = 0; a < 0x10000; ++a)
    mem_write_ram(&rig.dev, static_cast<uint16_t>(a),
                  static_cast<uint8_t>(0xA0 + (a >> 14)));
  for (size_t i = 0; i < expansion.size(); ++i)
    expansion[i] = static_cast<uint8_t>(0xE0 + (i >> 14));
  std::vector<uint8_t> lo(0x4000, 0x10), hi(0x4000, 0x20);
  mem_load_lower_rom(&rig.dev, lo.data(), lo.size());
  mem_load_upper_rom(&rig.dev, hi.data(), hi.size());
  mem_attach_expansion(&rig.dev, expansion.data(), expansion.size());
}

}  // namespace

TEST(Memory, FastSeamMatchesCpuViewAcrossBankingConfigs) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> expansion(128 * 1024);
  seed_all(rig, expansion);

  const uint16_t samples[] = {0x0000, 0x2ABC, 0x3FFF, 0x4000, 0x6DEF,
                              0x7FFF, 0x8000, 0xABCD, 0xC000, 0xFFFF};
  // fn2 ROM enables (bits 2/3) x the eight PAL configs x both dk banks.
  for (uint8_t rom : {0x80, 0x84, 0x88, 0x8C}) {
    for (uint8_t cfg = 0; cfg < 8; ++cfg) {
      for (uint8_t bank = 0; bank < 2; ++bank) {
        io(rig, rom);  // GA fn2 via the snooped bus decode
        io(rig, static_cast<uint8_t>(0xC0 | (bank << 3) | cfg));
        for (uint16_t a : samples) {
          EXPECT_EQ(mem_fast_read(&rig.dev, a), mem_peek_cpu(&rig.dev, a))
              << "rom=" << int(rom) << " cfg=" << int(cfg)
              << " bank=" << int(bank) << " addr=" << a;
        }
      }
    }
  }

  // ROM-overlaid write goes to RAM: with lower ROM enabled, write via the
  // seam, see ROM through both views, then disable the ROM and see the byte.
  io(rig, 0x80);  // both ROMs on
  mem_fast_write(&rig.dev, 0x0123, 0x77);
  EXPECT_EQ(mem_fast_read(&rig.dev, 0x0123), 0x10);  // still the ROM
  EXPECT_EQ(mem_peek_cpu(&rig.dev, 0x0123), 0x10);
  io(rig, 0x8C);  // ROMs off
  EXPECT_EQ(mem_fast_read(&rig.dev, 0x0123), 0x77);
  EXPECT_EQ(mem_peek_cpu(&rig.dev, 0x0123), 0x77);
}

TEST(Memory, FastSeamRomSelectAndYarek) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> expansion(1024 * 1024);  // Yarek needs > 512K
  seed_all(rig, expansion);

  // Upper-ROM select through the fast decode: attach ROM 7, select it, and
  // both views must switch together (and fall back to BASIC on detach).
  std::vector<uint8_t> amsdos(0x4000, 0x70);
  mem_attach_rom(&rig.dev, 7, amsdos.data());
  mem_fast_io_write(&rig.dev, 0xDF00, 7);
  EXPECT_EQ(mem_fast_read(&rig.dev, 0xC500), 0x70);
  EXPECT_EQ(mem_peek_cpu(&rig.dev, 0xC500), 0x70);
  mem_fast_io_write(&rig.dev, 0xDF00, 3);  // unpopulated → BASIC fallback
  EXPECT_EQ(mem_fast_read(&rig.dev, 0xC500), 0x20);
  EXPECT_EQ(mem_peek_cpu(&rig.dev, 0xC500), 0x20);

  // Yarek extended banks ride the write ADDRESS (inverted A10..A8): the same
  // data byte through a different port lands in a different 64K bank. ext=1
  // → bank 8, which the 1 MB expansion actually holds (ext=7 → bank 56 would
  // fall back to bank 0 and prove nothing).
  mem_fast_io_write(&rig.dev, 0x7F00, 0xC2);  // ext = ~111 = 0 → bank 0
  const uint8_t bank0 = mem_fast_read(&rig.dev, 0x4000);
  EXPECT_EQ(bank0, mem_peek_cpu(&rig.dev, 0x4000));
  mem_fast_io_write(&rig.dev, 0x7E00, 0xC2);  // A10..A8=110 → ext 1 → bank 8
  const uint8_t bank8 = mem_fast_read(&rig.dev, 0x4000);
  EXPECT_NE(bank0, bank8) << "Yarek bits must select a different 64K bank";
  EXPECT_EQ(mem_fast_read(&rig.dev, 0x4000), mem_peek_cpu(&rig.dev, 0x4000));
}

TEST(Memory, FastIoWriteDecodeMatchesBusDecode) {
  MemRig bus_rig, fast_rig;
  make_mem(bus_rig);
  make_mem(fast_rig);
  std::vector<uint8_t> exp_a(128 * 1024), exp_b(128 * 1024);
  mem_attach_expansion(&bus_rig.dev, exp_a.data(), exp_a.size());
  mem_attach_expansion(&fast_rig.dev, exp_b.data(), exp_b.size());

  // (port, data) pairs covering every decode arm and its address dependence.
  const struct {
    uint16_t port;
    uint8_t data;
  } writes[] = {
      {0x7F00, 0x8C},  // fn2: both ROMs off
      {0x7F00, 0xC5},  // PAL config 5 (A15 low, A13 high → ext 0)
      {0x1800, 0xC2},  // PAL via a non-canonical A15-low port (Yarek ext=7)
      {0xDF00, 0x07},  // ROM select (A13 low)
      {0x4000, 0x85},  // fn2 via the low fn2 port
      {0x0000, 0xC7},  // PAL, Yarek ext=7
      {0xDFFF, 0x80},  // ROM select again
  };
  for (const auto& w : writes) {
    bus_rig.board.bus = bus_resting();
    bus_rig.board.bus.cpu.iorq = true;
    bus_rig.board.bus.cpu.wr = true;
    bus_rig.board.bus.cpu.addr = w.port;
    bus_rig.board.bus.cpu.data = w.data;
    board_tick(&bus_rig.board);
    mem_fast_io_write(&fast_rig.dev, w.port, w.data);

    MemRegs a{}, b{};
    mem_peek(&bus_rig.dev, &a);
    mem_peek(&fast_rig.dev, &b);
    EXPECT_EQ(a.rom_config, b.rom_config) << "port=" << w.port;
    EXPECT_EQ(a.ram_config, b.ram_config) << "port=" << w.port;
    EXPECT_EQ(a.ram_ext, b.ram_ext) << "port=" << w.port;
    EXPECT_EQ(a.rom_select, b.rom_select) << "port=" << w.port;
  }
}

TEST(Memory, FastSeamMatchesCpuViewWithCartridge) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> expansion(128 * 1024);
  seed_all(rig, expansion);
  // Two-bank synthetic cartridge: bank 0 = 0xB0.., bank 1 = 0xB1..
  std::vector<uint8_t> cart(2 * 0x4000);
  for (size_t i = 0; i < cart.size(); ++i)
    cart[i] = static_cast<uint8_t>(0xB0 + (i >> 14));
  mem_load_cartridge(&rig.dev, cart.data(), cart.size());

  // Boot map: low = bank 0 at slot 0, high = bank 1. (The RMR2 slot remap
  // needs an unlocked ASIC and is proven by construction — the table reads
  // the same cart_lower/cart_lower_slot latches mem_read resolves — plus the
  // Plus boot lockstep at machine level.)
  for (uint16_t a : {0x0000, 0x3FFF, 0x4000, 0x8000, 0xC000, 0xFFFF}) {
    EXPECT_EQ(mem_fast_read(&rig.dev, a), mem_peek_cpu(&rig.dev, a))
        << "cart addr=" << a;
  }
  EXPECT_EQ(mem_fast_read(&rig.dev, 0x0000), 0xB0);
  EXPECT_EQ(mem_fast_read(&rig.dev, 0xC000), 0xB1);
  // ROM select >= 128 maps its low 5 bits — bank 0 here.
  mem_fast_io_write(&rig.dev, 0xDF00, 0x80);
  EXPECT_EQ(mem_fast_read(&rig.dev, 0xC000), 0xB0);
  EXPECT_EQ(mem_peek_cpu(&rig.dev, 0xC000), 0xB0);
}

// Save/load: the bank tables are host-pointer cache, so blobs must stay
// deterministic (used-seam vs never-used-seam machines hash equal) and a
// loaded machine must REBUILD rather than reuse the saver's pointers.
TEST(Memory, FastSeamTablesAreNotState) {
  MemRig used, fresh;
  make_mem(used);
  make_mem(fresh);
  // Same logical state on both; only `used` exercises the seam.
  wr(used, 0x8000, 0x55);
  wr(fresh, 0x8000, 0x55);
  (void)mem_fast_read(&used.dev, 0x8000);  // builds tables on `used` only

  std::vector<uint8_t> blob_used(used.dev.state_size(used.dev.self));
  std::vector<uint8_t> blob_fresh(fresh.dev.state_size(fresh.dev.self));
  ASSERT_EQ(blob_used.size(), blob_fresh.size());
  used.dev.save(used.dev.self, blob_used.data());
  fresh.dev.save(fresh.dev.self, blob_fresh.data());
  EXPECT_EQ(blob_used, blob_fresh)
      << "bank tables leaked host pointers into the save blob";

  // Load the blob into a THIRD machine and use the seam immediately: it must
  // resolve through its own storage (a stale pointer would read the wrong
  // machine's RAM — or worse).
  MemRig third;
  make_mem(third);
  third.dev.load(third.dev.self, blob_used.data());
  EXPECT_EQ(mem_fast_read(&third.dev, 0x8000), 0x55);
  mem_fast_write(&third.dev, 0x8000, 0x66);
  EXPECT_EQ(mem_peek_cpu(&third.dev, 0x8000), 0x66);
  EXPECT_EQ(mem_peek_cpu(&used.dev, 0x8000), 0x55)
      << "the third machine's seam wrote through a stale saver pointer";
}

// The decisive write-path proof: drive TWIN devices through an identical
// script of banking changes + writes — one twin entirely via the fast seam,
// the other via per-cycle bus accesses — then require the ENTIRE store (base
// 64K + expansion) byte-identical. A fast write landing in any wrong cell
// (wrong page, wrong bank, ROM-masked aliasing) diverges the stores even if
// every read-back through the same wrong tables would self-agree.
TEST(Memory, FastSeamWritesLandInTheSameCellsAsTheBusPath) {
  MemRig fast, ref;
  make_mem(fast);
  make_mem(ref);
  std::vector<uint8_t> exp_fast(128 * 1024), exp_ref(128 * 1024);
  seed_all(fast, exp_fast);
  seed_all(ref, exp_ref);

  const uint16_t addrs[] = {0x0123, 0x4123, 0x8123, 0xC123};
  uint8_t val = 1;
  for (uint8_t rom : {0x80, 0x8C}) {
    for (uint8_t cfg = 0; cfg < 8; ++cfg) {
      const uint8_t pal = static_cast<uint8_t>(0xC0 | cfg);
      mem_fast_io_write(&fast.dev, 0x7F00, rom);
      mem_fast_io_write(&fast.dev, 0x7F00, pal);
      io(ref, rom);
      io(ref, pal);
      for (uint16_t a : addrs) {
        mem_fast_write(&fast.dev, a, val);
        wr(ref, a, val);
        ++val;
      }
    }
  }
  for (uint32_t a = 0; a < 0x10000; ++a) {
    ASSERT_EQ(mem_read_ram(&fast.dev, static_cast<uint16_t>(a)),
              mem_read_ram(&ref.dev, static_cast<uint16_t>(a)))
        << "base RAM diverged at " << a;
  }
  ASSERT_EQ(exp_fast, exp_ref) << "expansion RAM diverged";
}

namespace {

// Like seed_all, but no two neighbouring bytes alike, so a copy that starts at
// the wrong offset inside a 16K slot cannot pass.
void seed_distinct(MemRig& rig, std::vector<uint8_t>& expansion) {
  for (uint32_t a = 0; a < 0x10000; ++a)
    mem_write_ram(&rig.dev, static_cast<uint16_t>(a),
                  static_cast<uint8_t>((a * 7) ^ (a >> 8)));
  for (size_t i = 0; i < expansion.size(); ++i)
    expansion[i] = static_cast<uint8_t>((i * 11) ^ (i >> 7) ^ 0x5A);
  std::vector<uint8_t> lo(0x4000), hi(0x4000);
  for (size_t i = 0; i < 0x4000; ++i) {
    lo[i] = static_cast<uint8_t>((i * 3) ^ (i >> 6));
    hi[i] = static_cast<uint8_t>((i * 5) ^ (i >> 5) ^ 0xC3);
  }
  mem_load_lower_rom(&rig.dev, lo.data(), lo.size());
  mem_load_upper_rom(&rig.dev, hi.data(), hi.size());
  mem_attach_expansion(&rig.dev, expansion.data(), expansion.size());
}

// The bulk reads (KCPC MEM_READ) must be byte for byte what the per-byte
// peeks return, in every ROM and banking configuration and for ranges that
// start and end inside a 16K slot.
void expect_ranges_match_peeks(MemRig& rig, const char* what) {
  std::vector<uint8_t> cpu(0x10000), ram(0x10000);
  mem_peek_cpu_range(&rig.dev, 0, cpu.data(), cpu.size());
  mem_peek_ram_range(&rig.dev, 0, ram.data(), ram.size());
  for (uint32_t a = 0; a < 0x10000; ++a) {
    const auto addr = static_cast<uint16_t>(a);
    ASSERT_EQ(cpu[a], mem_peek_cpu(&rig.dev, addr)) << what << " cpu " << a;
    ASSERT_EQ(ram[a], mem_peek_ram(&rig.dev, addr)) << what << " ram " << a;
  }
  // A range that straddles every slot border, and stops short of the top.
  const uint16_t start = 0x3FF0;
  const size_t len = 0x8020;
  std::vector<uint8_t> part(len + 2, 0xEE);
  mem_peek_cpu_range(&rig.dev, start, part.data() + 1, len);
  EXPECT_EQ(part.front(), 0xEE) << what << ": wrote before the buffer";
  EXPECT_EQ(part.back(), 0xEE) << what << ": wrote past the buffer";
  for (size_t i = 0; i < len; ++i) {
    ASSERT_EQ(part[i + 1], cpu[start + i]) << what << " partial " << i;
  }
  // The last byte of the address space, and an empty read.
  uint8_t last = 0;
  mem_peek_ram_range(&rig.dev, 0xFFFF, &last, 1);
  EXPECT_EQ(last, ram[0xFFFF]) << what;
  mem_peek_cpu_range(&rig.dev, 0x1234, &last, 0);
  EXPECT_EQ(last, ram[0xFFFF]) << what << ": an empty read wrote a byte";
}

}  // namespace

TEST(Memory, RangeReadsMatchThePerBytePeeks) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> expansion(128 * 1024);
  seed_distinct(rig, expansion);
  std::vector<uint8_t> amsdos(0x4000);
  for (size_t i = 0; i < amsdos.size(); ++i)
    amsdos[i] = static_cast<uint8_t>((i * 13) ^ 0x77);
  mem_attach_rom(&rig.dev, 7, amsdos.data());

  for (uint8_t select : {0, 7}) {
    mem_fast_io_write(&rig.dev, 0xDF00, select);
    // ROM enables: both in, lower out, upper out, both out.
    for (uint8_t rom : {0x80, 0x84, 0x88, 0x8C}) {
      mem_fast_io_write(&rig.dev, 0x7F00, rom);
      for (uint8_t cfg = 0; cfg < 8; ++cfg) {
        mem_fast_io_write(&rig.dev, 0x7F00, static_cast<uint8_t>(0xC0 | cfg));
        expect_ranges_match_peeks(rig, "classic");
      }
    }
  }
}

TEST(Memory, RangeReadsMatchThePerBytePeeksWithCartridge) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> expansion(128 * 1024);
  seed_distinct(rig, expansion);
  std::vector<uint8_t> cart(4 * 0x4000);
  for (size_t i = 0; i < cart.size(); ++i)
    cart[i] = static_cast<uint8_t>((i * 9) ^ (i >> 14) ^ 0x21);
  mem_load_cartridge(&rig.dev, cart.data(), cart.size());
  for (uint8_t select : {0, 7, 0x82}) {
    mem_fast_io_write(&rig.dev, 0xDF00, select);
    for (uint8_t rom : {0x80, 0x84, 0x88, 0x8C}) {
      mem_fast_io_write(&rig.dev, 0x7F00, rom);
      expect_ranges_match_peeks(rig, "cartridge");
    }
  }
}

// ROM_LOWER / ROM_UPPER: the ROM itself, whether or not it is paged in.
TEST(Memory, RomAccessorsIgnoreTheRomEnables) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> lower(0x4000), basic(0x4000), amsdos(0x4000, 0xA7);
  for (size_t i = 0; i < 0x4000; ++i) {
    lower[i] = static_cast<uint8_t>(i * 3);
    basic[i] = static_cast<uint8_t>(i * 5 + 1);
  }
  mem_load_lower_rom(&rig.dev, lower.data(), lower.size());
  mem_load_upper_rom(&rig.dev, basic.data(), basic.size());
  mem_attach_rom(&rig.dev, 7, amsdos.data());

  for (uint8_t rom : {0x80, 0x8C}) {  // both paged in, both paged out
    mem_fast_io_write(&rig.dev, 0x7F00, rom);
    EXPECT_EQ(std::vector<uint8_t>(mem_lower_rom(&rig.dev),
                                   mem_lower_rom(&rig.dev) + 0x4000),
              lower);
    EXPECT_EQ(std::vector<uint8_t>(mem_upper_rom(&rig.dev, 0),
                                   mem_upper_rom(&rig.dev, 0) + 0x4000),
              basic);
    EXPECT_EQ(mem_upper_rom(&rig.dev, 7), amsdos.data());
    // A number with nothing fitted answers with the onboard BASIC, whatever
    // number is latched at the moment.
    EXPECT_EQ(mem_upper_rom(&rig.dev, 3), mem_upper_rom(&rig.dev, 0));
  }
  // Paged out, the CPU view shows RAM there, not these bytes.
  wr(rig, 0x0000, 0x11);
  EXPECT_EQ(mem_peek_cpu(&rig.dev, 0x0000), 0x11);
  EXPECT_EQ(mem_lower_rom(&rig.dev)[0], lower[0]);
}

TEST(Memory, RomAccessorsFollowTheCartridgeMap) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> cart(4 * 0x4000);
  for (size_t i = 0; i < cart.size(); ++i)
    cart[i] = static_cast<uint8_t>(0xB0 + (i >> 14));
  mem_load_cartridge(&rig.dev, cart.data(), cart.size());
  EXPECT_EQ(mem_lower_rom(&rig.dev)[0], 0xB0);     // bank 0: the OS
  EXPECT_EQ(mem_upper_rom(&rig.dev, 0)[0], 0xB1);  // BASIC
  EXPECT_EQ(mem_upper_rom(&rig.dev, 7)[0], 0xB3);  // AMSDOS
  EXPECT_EQ(mem_upper_rom(&rig.dev, 0x82)[0], 0xB2);
  EXPECT_EQ(mem_upper_rom(&rig.dev, 0x9F)[0], 0xB0) << "past the image: 0";
}

// --- PicoGX cartridge save channel (docs/hardware/picogx.md) ---------------
// Every case runs through BOTH execution shapes: mem_fast_read (the Fast
// tier) and the per-cycle bus access (mem_tick: Faithful/Soldered/Wake).

namespace {

enum class PgxPath : uint8_t { Fast, Cycle };

struct PgxRig {
  MemRig rig;
  std::vector<uint8_t> cart = std::vector<uint8_t>(2 * 0x4000);
  std::vector<uint8_t> save = std::vector<uint8_t>(0x4000, 0xEE);
  PgxPath path;

  explicit PgxRig(PgxPath p) : path(p) {
    make_mem(rig);
    // Bank 0 = 0xB0 at every offset, bank 1 = 0xB1: a read that returns 0xB0
    // came from the ROM, anything else from the save.
    for (size_t i = 0; i < cart.size(); ++i)
      cart[i] = static_cast<uint8_t>(0xB0 + (i >> 14));
    mem_load_cartridge(&rig.dev, cart.data(), cart.size());
    mem_attach_picogx(&rig.dev, save.data());
  }

  // One CPU read: low ROM = cart bank 0 at &0000, high ROM = bank 1 at &C000.
  uint8_t read(uint16_t addr, int hold_ticks = 1) {
    if (path == PgxPath::Fast) return mem_fast_read(&rig.dev, addr);
    uint8_t v = 0;
    for (int t = 0; t < hold_ticks; ++t) v = rd(rig, addr);  // strobes held
    rig.board.bus = bus_resting();  // the access ends: strobes released
    board_tick(&rig.board);
    return v;
  }
  void command(uint8_t n) {
    read(0x133C);
    read(0x25C4);
    read(n);
  }
  PgxRegs regs() const {
    PgxRegs r{};
    mem_picogx_peek(&rig.dev, &r);
    return r;
  }
};

const char* name_of(PgxPath p) { return p == PgxPath::Fast ? "fast" : "cycle"; }

constexpr PgxPath kPgxPaths[] = {PgxPath::Fast, PgxPath::Cycle};

}  // namespace

// Write mode then stop: the save ends at the data (the command sequences'
// own #133C / #25C4 / N reads are not stored), and the stop commits once.
TEST(PicoGx, WriteThenStopEndsAtTheDataAndCommitsOnce) {
  for (PgxPath p : kPgxPaths) {
    PgxRig x(p);
    x.command(6);
    for (uint16_t a = 0x10; a < 0x20; ++a)
      EXPECT_EQ(x.read(a), 0xB0) << name_of(p) << ": write mode serves ROM";
    x.command(7);
    for (int i = 0; i < 16; ++i)
      EXPECT_EQ(x.save[i], 0x10 + i) << name_of(p) << " i=" << i;
    EXPECT_EQ(x.save[16], 0xEE) << name_of(p) << ": no 3C/C4/07 after data";
    EXPECT_EQ(x.save[17], 0xEE) << name_of(p);
    EXPECT_EQ(x.save[18], 0xEE) << name_of(p);
    EXPECT_EQ(x.regs().commits, 1u) << name_of(p);
    EXPECT_EQ(x.regs().wpos, 16) << name_of(p);
    EXPECT_EQ(x.regs().mode, 0) << name_of(p);
    // A stop with no write open (read mode, then stop) commits nothing.
    x.command(5);
    x.command(7);
    EXPECT_EQ(x.regs().commits, 1u) << name_of(p);
  }
}

// After a commit the device is busy for picogx_busy_frames: a command is
// ignored (the ROM is served); once the host counted it down, one works.
TEST(PicoGx, CommandsAreIgnoredWhileBusyAfterACommit) {
  for (PgxPath p : kPgxPaths) {
    PgxRig x(p);
    mem_picogx_set_busy_frames(&x.rig.dev, 3);
    x.save[0x20] = 0x77;
    x.command(6);
    x.read(0x0001);
    x.command(7);
    EXPECT_EQ(x.regs().busy, 3) << name_of(p);
    x.command(5);
    EXPECT_EQ(x.regs().mode, 0) << name_of(p) << ": READ taken while busy";
    EXPECT_EQ(x.read(0x0020), 0xB0) << name_of(p);
    for (int f = 0; f < 3; ++f) mem_picogx_frame(&x.rig.dev);
    EXPECT_EQ(x.regs().busy, 0) << name_of(p);
    x.command(5);
    EXPECT_EQ(x.regs().mode, 5) << name_of(p);
    EXPECT_EQ(x.read(0x0020), 0x77) << name_of(p);
    EXPECT_EQ(x.read(0x0000), 0x01) << name_of(p) << ": the written byte";
  }
}

// A sequence broken in write mode was data: the held #133C / #25C4 are
// stored, then the read that broke it.
TEST(PicoGx, ABrokenSequenceInWriteModeStoresTheHeldReads) {
  for (PgxPath p : kPgxPaths) {
    PgxRig x(p);
    x.command(6);
    x.read(0x133C);
    x.read(0x25C4);
    x.read(0x0042);  // not 5/6/7
    x.read(0x133C);
    x.read(0x0011);
    x.read(0x133C);
    x.read(0x133C);  // the second restarts the sequence
    x.read(0x25C4);
    x.read(0x0008);
    const uint8_t want[] = {0x3C, 0xC4, 0x42, 0x3C, 0x11,
                            0x3C, 0x3C, 0xC4, 0x08};
    for (size_t i = 0; i < sizeof(want); ++i)
      EXPECT_EQ(x.save[i], want[i]) << name_of(p) << " i=" << i;
    EXPECT_EQ(x.regs().wpos, sizeof(want)) << name_of(p);
    EXPECT_EQ(x.regs().mode, 6) << name_of(p);
  }
}

// A read of another bank breaks a sequence, in write mode (the held reads
// become data) and in normal mode (no command is issued).
TEST(PicoGx, AnotherBanksReadBreaksASequence) {
  for (PgxPath p : kPgxPaths) {
    PgxRig x(p);
    x.read(0x133C);
    EXPECT_EQ(x.read(0xC000), 0xB1) << name_of(p);
    x.read(0x25C4);
    x.read(0x0005);
    EXPECT_EQ(x.regs().mode, 0) << name_of(p) << ": bank 1 broke it";
    // RAM reads do not break a sequence.
    x.read(0x133C);
    x.read(0x8000);
    x.read(0x25C4);
    x.read(0x4000);
    x.read(0x0006);
    EXPECT_EQ(x.regs().mode, 6) << name_of(p) << ": RAM reads are invisible";
    x.read(0x133C);
    x.read(0x25C4);
    x.read(0xC123);  // bank 1: the held two are data
    EXPECT_EQ(x.save[0], 0x3C) << name_of(p);
    EXPECT_EQ(x.save[1], 0xC4) << name_of(p);
    EXPECT_EQ(x.regs().wpos, 2) << name_of(p) << ": bank 1's read not stored";
  }
}

// After #25C4 in normal or read mode, a read of #133C is the start of a new
// sequence, as in write mode.
TEST(PicoGx, A133CAfter25C4RestartsTheSequence) {
  for (PgxPath p : kPgxPaths) {
    PgxRig x(p);
    x.read(0x133C);
    x.read(0x25C4);
    x.command(5);
    EXPECT_EQ(x.regs().mode, 5) << name_of(p);
    x.read(0x133C);
    x.read(0x25C4);
    x.command(7);
    EXPECT_EQ(x.regs().mode, 0) << name_of(p);
  }
}

// Read mode serves the save at the read's bank-0 offset; bank 1 stays ROM.
// A blank save (what the host hands over without a .SAV) reads zeros.
TEST(PicoGx, ReadModeServesTheSaveAndABlankSaveReadsZeros) {
  for (PgxPath p : kPgxPaths) {
    PgxRig x(p);
    std::fill(x.save.begin(), x.save.end(), 0);
    x.save[0x0123] = 0x99;
    x.save[0x3FFF] = 0x5A;
    x.command(5);
    EXPECT_EQ(x.read(0x0123), 0x99) << name_of(p);
    EXPECT_EQ(x.read(0x3FFF), 0x5A) << name_of(p);
    EXPECT_EQ(x.read(0x0200), 0x00) << name_of(p) << ": blank reads zero";
    EXPECT_EQ(x.read(0xC123), 0xB1) << name_of(p);
    x.command(7);
    EXPECT_EQ(x.read(0x0123), 0xB0) << name_of(p) << ": ROM again";
  }
}

TEST(PicoGx, OpcodeLookaheadDefersToSaveReadsWithoutConsumingCommands) {
  PgxRig x(PgxPath::Fast);
  uint8_t op = 0;
  ASSERT_TRUE(mem_peek_opcode(&x.rig.dev, 0x123, &op));
  EXPECT_EQ(op, 0xB0);
  x.read(0x133C);
  x.read(0x25C4);
  EXPECT_FALSE(mem_peek_opcode(&x.rig.dev, 7, &op));
  x.read(5);  // the peek must leave the read command intact
  EXPECT_FALSE(mem_peek_opcode(&x.rig.dev, 0x123, &op));
  EXPECT_EQ(x.read(0x123), 0xEE);
  ASSERT_TRUE(mem_peek_opcode(&x.rig.dev, 0xC123, &op));
  EXPECT_EQ(op, 0xB1);  // bank 1 still serves ROM
}

// The write position wraps inside the 16K save.
TEST(PicoGx, TheWritePositionWrapsInside16K) {
  for (PgxPath p : kPgxPaths) {
    PgxRig x(p);
    x.command(6);
    for (int i = 0; i < 0x4000 + 2; ++i)
      x.read(static_cast<uint16_t>(0x0100 + (i & 0x7F)));
    EXPECT_EQ(x.save[0], 0x00) << name_of(p) << ": overwritten by #16384";
    EXPECT_EQ(x.save[1], 0x01) << name_of(p);
    EXPECT_EQ(x.save[2], 0x02) << name_of(p) << ": from the first lap";
    EXPECT_EQ(x.save[0x3FFF], 0x7F) << name_of(p);
  }
}

// The per-cycle path steps the recogniser once per ACCESS: a read whose
// strobes are held for several master cycles is one read.
TEST(PicoGx, AHeldReadIsOneAccess) {
  PgxRig x(PgxPath::Cycle);
  x.read(0x133C, 4);
  x.read(0x25C4, 3);
  x.read(0x0006, 5);
  x.read(0x0021, 6);
  EXPECT_EQ(x.regs().mode, 6);
  EXPECT_EQ(x.regs().wpos, 1);
  EXPECT_EQ(x.save[0], 0x21);
}

// A reset is a power-on for the cartridge: bank 0 shows the ROM again, a
// half-seen sequence and the busy time are gone (an SNA load resets too).
TEST(PicoGx, AResetReturnsBank0ToTheRom) {
  for (PgxPath p : kPgxPaths) {
    PgxRig x(p);
    mem_picogx_set_busy_frames(&x.rig.dev, 5);
    std::fill(x.save.begin(), x.save.end(), 0x42);
    x.command(5);
    ASSERT_EQ(x.read(0x0000), 0x42) << name_of(p);
    board_reset(&x.rig.board);
    EXPECT_EQ(x.regs().mode, 0) << name_of(p);
    EXPECT_EQ(x.read(0x0000), 0xB0) << name_of(p) << ": reset serves ROM";

    x.command(6);
    x.command(7);  // a commit: busy for 5 frames
    x.read(0x133C);
    board_reset(&x.rig.board);
    EXPECT_EQ(x.regs().busy, 0) << name_of(p);
    EXPECT_EQ(x.regs().seq, 0) << name_of(p);
    x.command(5);
    EXPECT_EQ(x.regs().mode, 5) << name_of(p);
  }
}

// The same access script through both shapes: identical values, recogniser
// state and save after every read.
TEST(PicoGx, FastAndPerCyclePathsAgree) {
  PgxRig fast(PgxPath::Fast);
  PgxRig cyc(PgxPath::Cycle);
  uint32_t lcg = 12345;
  const uint16_t specials[] = {0x133C, 0x25C4, 0x0005, 0x0006,
                               0x0007, 0xC000, 0x8000, 0x0042};
  for (int i = 0; i < 20000; ++i) {
    lcg = (lcg * 1103515245u) + 12345u;
    const uint16_t a = specials[(lcg >> 16) % 8];
    // Steer into whole commands now and then so every mode is visited.
    if ((lcg >> 8) % 7 == 0) {
      const uint8_t n = static_cast<uint8_t>(5 + ((lcg >> 4) % 3));
      fast.command(n);
      cyc.command(n);
    }
    ASSERT_EQ(fast.read(a), cyc.read(a)) << "i=" << i;
    if ((lcg >> 20) % 50 == 0) {
      mem_picogx_frame(&fast.rig.dev);
      mem_picogx_frame(&cyc.rig.dev);
    }
    const PgxRegs f = fast.regs();
    const PgxRegs c = cyc.regs();
    ASSERT_EQ(f.seq, c.seq) << "i=" << i;
    ASSERT_EQ(f.mode, c.mode) << "i=" << i;
    ASSERT_EQ(f.wpos, c.wpos) << "i=" << i;
    ASSERT_EQ(f.commits, c.commits) << "i=" << i;
  }
  EXPECT_EQ(fast.save, cyc.save);
  EXPECT_GT(fast.regs().commits, 0u);
}

// v3 blobs carry the recogniser mid-sequence and the busy count.
TEST(PicoGx, SaveLoadKeepsAHalfSeenSequenceAndTheBusyTime) {
  for (PgxPath p : kPgxPaths) {
    PgxRig a(p);
    mem_picogx_set_busy_frames(&a.rig.dev, 4);
    a.command(6);
    a.read(0x0033);
    a.read(0x133C);
    a.read(0x25C4);
    std::vector<uint8_t> blob(a.rig.dev.state_size(a.rig.dev.self));
    a.rig.dev.save(a.rig.dev.self, blob.data());
    EXPECT_EQ(blob[0], 4);

    PgxRig b(p);
    mem_picogx_set_busy_frames(&b.rig.dev, 4);
    b.rig.dev.load(b.rig.dev.self, blob.data());
    EXPECT_EQ(b.regs().seq, 2) << name_of(p);
    EXPECT_EQ(b.regs().mode, 6) << name_of(p);
    EXPECT_EQ(b.regs().wpos, 1) << name_of(p);
    std::copy(a.save.begin(), a.save.end(), b.save.begin());  // host-owned
    b.read(0x0007);  // completes the stop
    EXPECT_EQ(b.regs().commits, 1u) << name_of(p);
    EXPECT_EQ(b.regs().busy, 4) << name_of(p);

    std::vector<uint8_t> busy_blob(blob.size());
    b.rig.dev.save(b.rig.dev.self, busy_blob.data());
    PgxRig c(p);
    c.rig.dev.load(c.rig.dev.self, busy_blob.data());
    EXPECT_EQ(c.regs().busy, 4) << name_of(p) << ": mid-busy survives";
    c.command(5);
    EXPECT_EQ(c.regs().mode, 0) << name_of(p) << ": still busy after load";
  }
}

// Older blobs: v1 (no PicoGX tail), v2 (no busy time) and v3 (no .xpr
// block). The expansion RAM appended after the struct is found at the OLD
// struct size, and the recogniser is idle (v1) or carried (v2, v3).
TEST(PicoGx, V1ToV3BlobsStillLoad) {
  ASSERT_GT(mem_blob_state_size(1), 0u);
  ASSERT_GT(mem_blob_state_size(2), mem_blob_state_size(1));
  ASSERT_GT(mem_blob_state_size(3), mem_blob_state_size(2));
  // v4's bytes fit in v3's tail padding: the same size, a later version.
  ASSERT_GE(mem_blob_state_size(4), mem_blob_state_size(3));
  EXPECT_EQ(mem_blob_state_size(5), 0u);

  PgxRig a(PgxPath::Fast);
  std::vector<uint8_t> exp_a(0x10000);
  for (size_t i = 0; i < exp_a.size(); ++i)
    exp_a[i] = static_cast<uint8_t>((i * 7) ^ (i >> 8));
  mem_attach_expansion(&a.rig.dev, exp_a.data(), exp_a.size());
  a.command(6);
  a.read(0x133C);  // mid-sequence in write mode
  std::vector<uint8_t> v3(a.rig.dev.state_size(a.rig.dev.self));
  a.rig.dev.save(a.rig.dev.self, v3.data());
  const size_t s3 = mem_blob_state_size(4);  // the current blob's state

  for (uint8_t ver : {uint8_t{1}, uint8_t{2}, uint8_t{3}}) {
    const size_t sv = mem_blob_state_size(ver);
    std::vector<uint8_t> old(1 + sv + exp_a.size());
    old[0] = ver;
    std::memcpy(old.data() + 1, v3.data() + 1, sv);
    std::memcpy(old.data() + 1 + sv, v3.data() + 1 + s3, exp_a.size());

    PgxRig b(PgxPath::Fast);
    std::vector<uint8_t> exp_b(0x10000, 0);
    mem_attach_expansion(&b.rig.dev, exp_b.data(), exp_b.size());
    mem_picogx_set_busy_frames(&b.rig.dev, 9);
    b.rig.dev.load(b.rig.dev.self, old.data());
    EXPECT_EQ(exp_b, exp_a) << "v" << int(ver) << ": expansion offset";
    EXPECT_EQ(b.regs().busy, 0) << "v" << int(ver);
    if (ver == 1) {
      EXPECT_EQ(b.regs().mode, 0);
      EXPECT_EQ(b.regs().seq, 0);
    } else {
      EXPECT_EQ(b.regs().mode, 6);
      EXPECT_EQ(b.regs().seq, 1);
    }
    // The setting is the host's: a commit still arms it.
    b.command(6);
    b.command(7);
    EXPECT_EQ(b.regs().busy, 9) << "v" << int(ver);
  }
}

// Whole instructions on a 6128+ with the PicoGX plugged, under the Fast tier
// (mem_fast_read) and the per-cycle tiers (mem_tick): instructions with
// several cartridge reads (LDIR from bank 0, INC (HL) - a read-modify-write
// - and LD A,(nn)) must step the recogniser identically.
TEST(PicoGx, MachineTiersAgreeOnRealInstructions) {
  // Cartridge bank 0: DI ; LD SP,&C000 ; JP &8000 (the test runs from RAM so
  // no code fetch from bank 0 breaks a sequence).
  std::vector<uint8_t> cart(2 * 0x4000, 0);
  const uint8_t boot[] = {0xF3, 0x31, 0x00, 0xC0, 0xC3, 0x00, 0x80};
  std::copy(std::begin(boot), std::end(boot), cart.begin());
  const uint8_t prog[] = {
      0x3A, 0x3C, 0x13, 0x3A, 0xC4, 0x25, 0x3A, 0x06, 0x00,  // write mode
      0x21, 0x10, 0x00, 0x11, 0x00, 0x90, 0x01, 0x10, 0x00,  // HL DE BC
      0xED, 0xB0,                                            // LDIR
      0x21, 0x40, 0x00, 0x34,                                // INC (&0040)
      0x3A, 0x3C, 0x13, 0x3A, 0xC4, 0x25, 0x3A, 0x55, 0x00,  // broken: data
      0x7E,                                                  // LD A,(HL)
      0x3A, 0x3C, 0x13, 0x3A, 0xC4, 0x25, 0x3A, 0x07, 0x00,  // stop: commit
      0x3A, 0x3C, 0x13, 0x3A, 0xC4, 0x25, 0x3A, 0x05, 0x00,  // read mode
      0x3A, 0x02, 0x00, 0x32, 0x00, 0x91,                    // (&9100)=save[2]
      0x3A, 0x3C, 0x13, 0x3A, 0xC4, 0x25, 0x3A, 0x07, 0x00,  // stop
      0x18, 0xFE,                                            // JR $
  };
  using Tier = subcycle::Machine::RunTier;
  struct Run {
    std::vector<uint8_t> save = std::vector<uint8_t>(0x4000, 0xEE);
    PgxRegs regs{};
    uint8_t ram9100 = 0;
    std::vector<uint8_t> ldir_dst;
  };
  auto run = [&](Tier tier) {
    Run r;
    subcycle::Machine m;
    EXPECT_TRUE(m.build(cart.data(), 0x8000));
    m.attach_cartridge(cart.data(), cart.size());
    m.set_asic(true);
    std::vector<uint8_t> fb(
        static_cast<size_t>(subcycle::kFbWidth) * subcycle::kFbHeight * 3, 0);
    m.attach_framebuffer(fb.data(), subcycle::kFbWidth, subcycle::kFbHeight);
    m.attach_picogx(r.save.data());
    for (size_t i = 0; i < sizeof(prog); ++i) m.ram_write(0x8000 + i, prog[i]);
    m.set_run_tier(tier);
    for (int f = 0; f < 3; ++f) m.run_frame();
    EXPECT_EQ(m.effective_run_tier(), tier) << "the tier did not engage";
    mem_picogx_peek(m.mem(), &r.regs);
    r.ram9100 = m.ram_read(0x9100);
    for (size_t i = 0; i < 16; ++i)
      r.ldir_dst.push_back(m.ram_read(0x9000 + i));
    m.attach_picogx(nullptr);
    return r;
  };
  const Run fast = run(Tier::Fast);
  const Run faithful = run(Tier::Faithful);
  const Run wake = run(Tier::Wake);

  std::vector<uint8_t> want(0x4000, 0xEE);
  for (int i = 0; i < 16; ++i) want[i] = static_cast<uint8_t>(0x10 + i);
  const uint8_t tail[] = {0x40, 0x3C, 0xC4, 0x55, 0x40};
  std::copy(std::begin(tail), std::end(tail), want.begin() + 16);
  for (const Run* r : {&fast, &faithful, &wake}) {
    const char* n = r == &fast ? "fast" : r == &faithful ? "faithful" : "wake";
    EXPECT_EQ(r->save, want) << n;
    EXPECT_EQ(r->regs.commits, 1u) << n;
    EXPECT_EQ(r->regs.mode, 0) << n;
    EXPECT_EQ(r->regs.seq, 0) << n;
    EXPECT_EQ(r->regs.wpos, 21) << n;
    EXPECT_EQ(r->ram9100, 0x12) << n << ": read mode served save[2]";
    EXPECT_EQ(r->ldir_dst, std::vector<uint8_t>(16, 0))
        << n << ": write mode serves the ROM to the CPU";
  }
}

// mem_slot_source: the 16K-slot labels the IPC step-trace prints. RAM pages
// follow the PAL table for all eight configurations, and agree with what a CPU
// read of the slot actually returns (seed_all marks base pages 0xA0+page,
// expansion pages 0xE0+page-4).
TEST(Memory, SlotSourceFollowsThePalTableForEveryConfig) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> expansion(64 * 1024);
  seed_all(rig, expansion);
  mem_fast_io_write(&rig.dev, 0x7F00, 0x8C);  // both ROMs off
  // The 6128 PAL slot->page table, written out independently of memory.cpp.
  static constexpr uint8_t kPalPages[8][4] = {
      {0, 1, 2, 3}, {0, 1, 2, 7}, {4, 5, 6, 7}, {0, 3, 2, 7},
      {0, 4, 2, 3}, {0, 5, 2, 3}, {0, 6, 2, 3}, {0, 7, 2, 3}};
  for (uint8_t cfg = 0; cfg < 8; ++cfg) {
    mem_fast_io_write(&rig.dev, 0x7F00, static_cast<uint8_t>(0xC0 | cfg));
    for (uint8_t slot = 0; slot < 4; ++slot) {
      MemSlotSource const src = mem_slot_source(&rig.dev, slot);
      uint8_t const page = kPalPages[cfg][slot];
      EXPECT_EQ(src.kind, MEM_SLOT_RAM) << "cfg=" << +cfg << " slot=" << +slot;
      EXPECT_EQ(src.number, page) << "cfg=" << +cfg << " slot=" << +slot;
      uint8_t const want = page < 4 ? static_cast<uint8_t>(0xA0 + page)
                                    : static_cast<uint8_t>(0xE0 + page - 4);
      EXPECT_EQ(mem_peek_cpu(&rig.dev, static_cast<uint16_t>(slot << 14)), want)
          << "cfg=" << +cfg << " slot=" << +slot;
    }
  }
}

TEST(Memory, SlotSourceWithoutExpansionIsAlwaysTheBasePages) {
  MemRig rig;
  make_mem(rig);
  mem_fast_io_write(&rig.dev, 0x7F00, 0x8C);
  mem_fast_io_write(&rig.dev, 0x7F00, 0xC2);  // inert: no expansion attached
  for (uint8_t slot = 0; slot < 4; ++slot) {
    EXPECT_EQ(mem_slot_source(&rig.dev, slot).kind, MEM_SLOT_RAM);
    EXPECT_EQ(mem_slot_source(&rig.dev, slot).number, slot);
  }
}

TEST(Memory, SlotSourceNamesTheRomServingEachSlot) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> expansion(64 * 1024);
  seed_all(rig, expansion);
  std::vector<uint8_t> amsdos(0x4000, 0xA7);
  mem_attach_rom(&rig.dev, 7, amsdos.data());

  mem_fast_io_write(&rig.dev, 0x7F00, 0x80);  // both ROMs on
  mem_fast_io_write(&rig.dev, 0x7F00, 0xC1);  // slot 3 RAM page 7 under ROM
  EXPECT_EQ(mem_slot_source(&rig.dev, 0).kind, MEM_SLOT_LOWER_ROM);
  EXPECT_EQ(mem_slot_source(&rig.dev, 1).kind, MEM_SLOT_RAM);
  EXPECT_EQ(mem_slot_source(&rig.dev, 3).kind, MEM_SLOT_UPPER_ROM);
  EXPECT_EQ(mem_slot_source(&rig.dev, 3).number, 0);  // built-in upper ROM
  mem_fast_io_write(&rig.dev, 0xDF00, 7);
  EXPECT_EQ(mem_slot_source(&rig.dev, 3).kind, MEM_SLOT_UPPER_ROM);
  EXPECT_EQ(mem_slot_source(&rig.dev, 3).number, 7);
  mem_fast_io_write(&rig.dev, 0xDF00, 3);  // unpopulated: BASIC answers
  EXPECT_EQ(mem_slot_source(&rig.dev, 3).number, 0);

  mem_fast_io_write(&rig.dev, 0x7F00, 0x88);  // upper ROM off
  EXPECT_EQ(mem_slot_source(&rig.dev, 0).kind, MEM_SLOT_LOWER_ROM);
  EXPECT_EQ(mem_slot_source(&rig.dev, 3).kind, MEM_SLOT_RAM);
  EXPECT_EQ(mem_slot_source(&rig.dev, 3).number, 7);
  mem_fast_io_write(&rig.dev, 0x7F00, 0x84);  // lower ROM off, upper on
  EXPECT_EQ(mem_slot_source(&rig.dev, 0).kind, MEM_SLOT_RAM);
  EXPECT_EQ(mem_slot_source(&rig.dev, 0).number, 0);
  EXPECT_EQ(mem_slot_source(&rig.dev, 3).kind, MEM_SLOT_UPPER_ROM);
}

TEST(Memory, SlotSourceNamesCartridgeBanksOnAPlus) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> expansion(64 * 1024);
  seed_all(rig, expansion);
  std::vector<uint8_t> cart(4 * 0x4000, 0xCC);
  mem_load_cartridge(&rig.dev, cart.data(), cart.size());
  mem_fast_io_write(&rig.dev, 0x7F00, 0x80);
  EXPECT_EQ(mem_slot_source(&rig.dev, 0).kind, MEM_SLOT_CART);
  EXPECT_EQ(mem_slot_source(&rig.dev, 0).number, 0);  // boot: OS bank
  EXPECT_EQ(mem_slot_source(&rig.dev, 3).kind, MEM_SLOT_CART);
  EXPECT_EQ(mem_slot_source(&rig.dev, 3).number, 1);  // boot: BASIC bank
  mem_fast_io_write(&rig.dev, 0xDF00, 7);             // AMSDOS -> bank 3
  EXPECT_EQ(mem_slot_source(&rig.dev, 3).number, 3);
}

// A ROM board fitted for the selected number answers over the cartridge page
// of the same number, in every view and both execution shapes; every other
// number keeps its cartridge page.
TEST(Memory, ExpansionRomWinsOverPlusCartridgePage) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> cart(4 * 0x4000);
  for (size_t i = 0; i < cart.size(); ++i)
    cart[i] = static_cast<uint8_t>(0xB0 + (i >> 14));
  mem_load_cartridge(&rig.dev, cart.data(), cart.size());
  const std::vector<uint8_t> board(0x4000, 0x66);
  mem_attach_rom(&rig.dev, 6, board.data());
  const auto expect_upper = [&rig](uint8_t n, uint8_t byte) {
    SCOPED_TRACE(static_cast<int>(n));
    iow(rig, 0xDF00, n);
    EXPECT_EQ(rd(rig, 0xC010), byte);
    EXPECT_EQ(mem_fast_read(&rig.dev, 0xC010), byte);
    EXPECT_EQ(mem_peek_cpu(&rig.dev, 0xC010), byte);
    uint8_t range = 0;
    mem_peek_cpu_range(&rig.dev, 0xC010, &range, 1);
    EXPECT_EQ(range, byte);
    EXPECT_EQ(mem_upper_rom(&rig.dev, n)[0x10], byte);
  };
  expect_upper(6, 0x66);
  EXPECT_EQ(mem_slot_source(&rig.dev, 3).kind, MEM_SLOT_UPPER_ROM);
  EXPECT_EQ(mem_slot_source(&rig.dev, 3).number, 6);
  expect_upper(7, 0xB3);
  EXPECT_EQ(mem_slot_source(&rig.dev, 3).kind, MEM_SLOT_CART);
  expect_upper(0, 0xB1);
  mem_attach_rom(&rig.dev, 6, nullptr);
  expect_upper(6, 0xB1);
}

// ---- PicoGX .xpr carts: the block switch (docs/hardware/picogx.md §6,
// measured on a GX4000 + PicoGX: test/cartridge/xpr/). Every byte of bank
// k of block b reads 32b + k, so a byte names its block and bank. (RMR2's
// low-ROM slots need the ASIC; xpr_test.xpr covers them on the board.)
namespace {

std::vector<uint8_t> xpr_image(int banks) {
  std::vector<uint8_t> cart(static_cast<size_t>(banks) * 0x4000);
  for (size_t i = 0; i < cart.size(); ++i)
    cart[i] = static_cast<uint8_t>(i >> 14);
  return cart;
}

// One whole read access, then a resting tick (the strobes drop between
// accesses on a real bus; the cartridge counts one switch per access).
uint8_t rd1(MemRig& rig, uint16_t addr) {
  const uint8_t v = rd(rig, addr);
  rig.board.bus = bus_resting();
  board_tick(&rig.board);
  return v;
}

void io_at(MemRig& rig, uint16_t port, uint8_t data) {
  rig.board.bus = bus_resting();
  rig.board.bus.cpu.iorq = true;
  rig.board.bus.cpu.wr = true;
  rig.board.bus.cpu.addr = port;
  rig.board.bus.cpu.data = data;
  board_tick(&rig.board);
  rig.board.bus = bus_resting();
  board_tick(&rig.board);
}

}  // namespace

TEST(Memory, XprReadOfBank0TopSelectsTheBlock) {
  MemRig rig;
  make_mem(rig);
  EXPECT_EQ(mem_cart_banks(&rig.dev), 0) << "no cartridge loaded";
  EXPECT_EQ(mem_cart_block(&rig.dev), 0);
  std::vector<uint8_t> cart = xpr_image(96);
  mem_load_cartridge(&rig.dev, cart.data(), cart.size());
  EXPECT_EQ(mem_cart_banks(&rig.dev), 96);
  EXPECT_EQ(mem_cart_block(&rig.dev), 0);
  EXPECT_EQ(rd1(rig, 0x0000), 0) << "power-on: the first block";
  EXPECT_EQ(rd1(rig, 0xC000), 1);

  EXPECT_EQ(rd1(rig, 0x3FFE), 0) << "the trigger: the old block's byte";
  EXPECT_EQ(mem_cart_block(&rig.dev), 1);
  EXPECT_EQ(mem_slot_source(&rig.dev, 0).number, 32) << "names the page";
  EXPECT_EQ(mem_slot_source(&rig.dev, 3).number, 33);
  EXPECT_EQ(rd1(rig, 0x0000), 32) << "the next read: the second block";
  EXPECT_EQ(rd1(rig, 0xC000), 33);

  EXPECT_EQ(rd1(rig, 0x3FFD), 32);
  EXPECT_EQ(rd1(rig, 0x0000), 64) << "0x3FFD: the third block";
  EXPECT_EQ(rd1(rig, 0x3FFC), 64);
  EXPECT_EQ(mem_cart_block(&rig.dev), 2) << "0x3FFC: no change";
  EXPECT_EQ(rd1(rig, 0x3FFF), 64);
  EXPECT_EQ(rd1(rig, 0x0000), 0) << "0x3FFF: the first block";
}

TEST(Memory, XprSwitchesThroughTheUpperRomOnlyForBank0) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> cart = xpr_image(96);
  mem_load_cartridge(&rig.dev, cart.data(), cart.size());
  io_at(rig, 0xDF00, 0x81);  // bank 1 as the upper ROM
  EXPECT_EQ(rd1(rig, 0xFFFE), 1);
  EXPECT_EQ(mem_cart_block(&rig.dev), 0) << "bank 1 never switches";
  io_at(rig, 0xDF00, 0x80);  // bank 0 as the upper ROM
  EXPECT_EQ(rd1(rig, 0xFFFE), 0);
  EXPECT_EQ(mem_cart_block(&rig.dev), 1) << "the cartridge's address, not "
                                            "the CPU's";
  EXPECT_EQ(rd1(rig, 0x0000), 32);
}

TEST(Memory, XprWritesAndPeeksNeverSwitch) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> cart = xpr_image(96);
  mem_load_cartridge(&rig.dev, cart.data(), cart.size());
  wr(rig, 0x3FFE, 0x55);
  EXPECT_EQ(mem_cart_block(&rig.dev), 0) << "a write never reaches the cart";
  EXPECT_EQ(mem_peek_cpu(&rig.dev, 0x3FFE), 0);
  uint8_t range[4];
  mem_peek_cpu_range(&rig.dev, 0x3FFC, range, sizeof(range));
  EXPECT_EQ(mem_cart_block(&rig.dev), 0) << "debugger reads are not bus reads";
}

TEST(Memory, XprHoldsTheOldByteForTheWholeAccess) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> cart = xpr_image(96);
  mem_load_cartridge(&rig.dev, cart.data(), cart.size());
  for (int t = 0; t < 4; ++t) {  // one access held over several ticks
    EXPECT_EQ(rd(rig, 0x3FFE), 0) << "tick " << t;  // strobes kept up
  }
  EXPECT_EQ(mem_cart_block(&rig.dev), 1) << "switched once, on the first";
  rig.board.bus = bus_resting();
  board_tick(&rig.board);
  EXPECT_EQ(rd1(rig, 0x3FFE), 32) << "a new access: the new block";
}

TEST(Memory, XprFastSeamSwitchesAsTheBusPath) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> cart = xpr_image(96);
  mem_load_cartridge(&rig.dev, cart.data(), cart.size());
  EXPECT_EQ(mem_fast_read(&rig.dev, 0x3FFD), 0) << "the old block's byte";
  EXPECT_EQ(mem_fast_read(&rig.dev, 0x0000), 64);
  EXPECT_EQ(mem_fast_read(&rig.dev, 0xC000), 65);
  for (uint16_t a : {0x0000, 0x3FFB, 0xC000, 0xFFFF})
    EXPECT_EQ(mem_fast_read(&rig.dev, a), mem_peek_cpu(&rig.dev, a)) << a;
  mem_fast_io_write(&rig.dev, 0xDF00, 0x81);
  EXPECT_EQ(mem_fast_read(&rig.dev, 0xFFFF), 65);
  EXPECT_EQ(mem_cart_block(&rig.dev), 2) << "bank 1 never switches";
  mem_fast_io_write(&rig.dev, 0xDF00, 0x80);
  EXPECT_EQ(mem_fast_read(&rig.dev, 0xFFFF), 64);
  EXPECT_EQ(mem_fast_read(&rig.dev, 0x0000), 0) << "0xFFFF = bank 0's 0x3FFF";
  mem_fast_write(&rig.dev, 0x3FFE, 0x55);
  EXPECT_EQ(mem_cart_block(&rig.dev), 0) << "writes never switch";
}

TEST(Memory, XprOfOneBlockOrACprNeverSwitches) {
  for (int banks : {32, 4}) {
    MemRig rig;
    make_mem(rig);
    std::vector<uint8_t> cart = xpr_image(banks);
    mem_load_cartridge(&rig.dev, cart.data(), cart.size());
    EXPECT_EQ(rd1(rig, 0x3FFE), 0);
    EXPECT_EQ(mem_fast_read(&rig.dev, 0x3FFD), 0);
    EXPECT_EQ(mem_cart_block(&rig.dev), 0) << banks << " banks";
    EXPECT_EQ(rd1(rig, 0xC000), 1);
  }
}

// On both paths: mem_fast_read and mem_tick each have their own copy of the
// "not in the read or write mode" rule.
TEST(Memory, XprNoSwitchInTheSaveChannelsReadOrWriteMode) {
  for (const bool fast : {false, true}) {
    SCOPED_TRACE(fast ? "fast" : "cycle");
    MemRig rig;
    make_mem(rig);
    std::vector<uint8_t> cart = xpr_image(96);
    std::vector<uint8_t> save(0x4000, 0x00);
    mem_load_cartridge(&rig.dev, cart.data(), cart.size());
    mem_attach_picogx(&rig.dev, save.data());
    auto read = [&](uint16_t addr) {
      return fast ? mem_fast_read(&rig.dev, addr) : rd1(rig, addr);
    };
    auto cmd = [&](uint16_t n) {
      read(0x133C);
      read(0x25C4);
      read(n);
    };
    cmd(6);  // write mode
    read(0x0042);
    read(0x3FFE);  // data: stored, no switch (measured)
    EXPECT_EQ(mem_cart_block(&rig.dev), 0) << "write mode";
    cmd(7);  // stop: commit
    EXPECT_EQ(save[0], 0x42);
    EXPECT_EQ(save[1], 0xFE) << "the 0x3FFE read was stored as data";
    cmd(5);  // read mode
    EXPECT_EQ(read(0x0001), 0xFE);
    read(0x3FFE);
    EXPECT_EQ(mem_cart_block(&rig.dev), 0) << "read mode";
    cmd(7);
    EXPECT_EQ(mem_cart_block(&rig.dev), 0) << "nor after the stop";
    read(0x3FFE);
    EXPECT_EQ(mem_cart_block(&rig.dev), 1) << "normal mode: it switches";
  }
}

TEST(Memory, XprBlockIsStateResetAndBlobV4) {
  MemRig rig;
  make_mem(rig);
  std::vector<uint8_t> cart = xpr_image(96);
  mem_load_cartridge(&rig.dev, cart.data(), cart.size());
  rd1(rig, 0x3FFD);
  ASSERT_EQ(mem_cart_block(&rig.dev), 2);
  std::vector<uint8_t> blob(rig.dev.state_size(rig.dev.self));
  rig.dev.save(rig.dev.self, blob.data());
  EXPECT_EQ(blob[0], 4);

  MemRig other;
  make_mem(other);
  mem_load_cartridge(&other.dev, cart.data(), cart.size());
  other.dev.load(other.dev.self, blob.data());
  EXPECT_EQ(mem_cart_block(&other.dev), 2);
  EXPECT_EQ(rd1(other, 0x0000), 64);
  EXPECT_EQ(mem_fast_read(&other.dev, 0xC000), 65);

  blob[0] = 3;  // a v3 blob predates the block: the first
  other.dev.load(other.dev.self, blob.data());
  EXPECT_EQ(mem_cart_block(&other.dev), 0);
  EXPECT_EQ(rd1(other, 0x0000), 0);

  // A blob can come from a file: one saved in the third block of a 1.5 MB
  // .xpr, loaded with a 512K cart in the port, stays inside that cart.
  MemRig small;
  make_mem(small);
  std::vector<uint8_t> cpr = xpr_image(32);
  mem_load_cartridge(&small.dev, cpr.data(), cpr.size());
  EXPECT_EQ(mem_cart_banks(&small.dev), 32);
  blob[0] = 4;
  small.dev.load(small.dev.self, blob.data());
  EXPECT_EQ(mem_cart_banks(&small.dev), 32)
      << "a blob load keeps the live image";
  EXPECT_EQ(mem_cart_block(&small.dev), 0);
  EXPECT_EQ(rd1(small, 0x0000), 0);
  EXPECT_EQ(mem_fast_read(&small.dev, 0xC000), 1);

  board_reset(&rig.board);  // konCePCja's reset stands for the power-on
  EXPECT_EQ(mem_cart_block(&rig.dev), 0);
  EXPECT_EQ(rd1(rig, 0x0000), 0);
}
