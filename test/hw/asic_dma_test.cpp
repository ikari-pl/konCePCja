/* asic_dma_test.cpp — the Plus ASIC DMA sound sequencer (increment C-1). The
 * ASIC reads the DMA list via its own banked memory port, never raising
 * BUSRQ, and writes the PSG over the AY bus as the second master, claiming it
 * (Bus.ay_dma) so the PPI yields, once per scanline off the HSYNC leading
 * edge. See docs/hardware/asic-device.md §4. */

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "asic_debug.h"
#include "hw/asic.h"
#include "hw/board.h"
#include "hw/gate_array.h"
#include "hw/psg.h"
#include "hw_views.h"

namespace {

// Flat 64K RAM answering DmaBus and CpuBus requests (banking is the memory
// Device's job; a flat RAM suffices to prove the DMA drives the address and
// reads back).
struct Ram {
  uint8_t cells[0x10000];
};
void ram_tick(void* self, const Bus* in, Bus* out) {
  Ram* r = static_cast<Ram*>(self);
  if (in->dma.fetch) out->dma.data = r->cells[in->dma.addr];
  if (in->cpu.mreq && in->cpu.wr)
    r->cells[in->cpu.addr] = in->cpu.data;
  else if (in->cpu.mreq && in->cpu.rd)
    out->cpu.data = r->cells[in->cpu.addr];
}
void noreset(void*) {}
size_t ram_size(const void*) { return sizeof(Ram); }
void ram_save(const void* s, void* b) { std::memcpy(b, s, sizeof(Ram)); }
void ram_load(void* s, const void* b) { std::memcpy(s, b, sizeof(Ram)); }
Device ram_device(Ram* s) {
  return Device{s, "ram", ram_tick, noreset, ram_size, ram_save, ram_load};
}

// HSYNC generator: a rising edge every `period` master cycles (a "scanline").
struct Hsync {
  int t;
  int period;
  int lines_per_frame = 0;       // 0 = no wrap (frame_line grows monotonically)
  int start = 0;                 // where in the line HSYNC begins
  const Device* asic = nullptr;  // for its raster interrupt's line
};
void hsync_tick(void* self, const Bus*, Bus* out) {
  Hsync* h = static_cast<Hsync*>(self);
  const int at = h->t % h->period;
  out->vid.hsync = at >= h->start && at < h->start + 4;
  // Drive the frame scanline too, and say when it is the raster interrupt's, as
  // the real CRTC does.
  const int lpf = h->lines_per_frame > 0 ? h->lines_per_frame : 1000000;
  out->vid.frame_line = static_cast<uint16_t>((h->t / h->period) % lpf);
  const int pri = h->asic ? asic_vid_pri_line(h->asic) : 0;
  out->vid.raster = pri != 0 && out->vid.frame_line == pri;
  h->t++;
}
size_t hsync_size(const void*) { return sizeof(Hsync); }
void hsync_save(const void* s, void* b) { std::memcpy(b, s, sizeof(Hsync)); }
void hsync_load(void* s, const void* b) { std::memcpy(s, b, sizeof(Hsync)); }
Device hsync_device(Hsync* s) {
  return Device{s,          "hsync",    hsync_tick, noreset,
                hsync_size, hsync_save, hsync_load};
}

// Program the ASIC register page over the bus (unlock knock + memory writes).
void knock(Board* bd, uint8_t val) {
  bd->bus = bus_resting();
  bd->bus.cpu.iorq = true;
  bd->bus.cpu.wr = true;
  bd->bus.cpu.addr = 0xBC00;
  bd->bus.cpu.data = val;
  board_tick(bd);
  bd->bus = bus_resting();
  board_tick(bd);
  bd->bus = bus_resting();
  board_tick(bd);
}
void unlock(Board* bd) {
  const uint8_t seq[17] = {0xFF, 0x00, 0xFF, 0x77, 0xB3, 0x51, 0xA8, 0xD4, 0x62,
                           0x39, 0x9C, 0x46, 0x2B, 0x15, 0x8A, 0xCD, 0x01};
  for (uint8_t b : seq) knock(bd, b);
  // RMR2: page the register page into &4000-&7FFF (Gate-Array fn-2, port &7Fxx,
  // data 10 11 1000 = membank field 3). The knock only enables RMR2; the CPU
  // still has to page the register page in before pgwrite() reaches the ASIC.
  bd->bus = bus_resting();
  bd->bus.cpu.iorq = true;
  bd->bus.cpu.wr = true;
  bd->bus.cpu.addr = 0x7F00;
  bd->bus.cpu.data = 0xB8;
  board_tick(bd);
  bd->bus = bus_resting();
  board_tick(bd);
}
void pgwrite(Board* bd, uint16_t addr, uint8_t val) {
  bd->bus = bus_resting();
  bd->bus.cpu.mreq = true;
  bd->bus.cpu.wr = true;
  bd->bus.cpu.addr = addr;
  bd->bus.cpu.data = val;
  board_tick(bd);
  bd->bus = bus_resting();
  board_tick(bd);
}
// Read a register-page byte back over the bus (mreq+rd; the mapped page drives
// cpu.data).
uint8_t pgread(Board* bd, uint16_t addr) {
  bd->bus = bus_resting();
  bd->bus.cpu.mreq = true;
  bd->bus.cpu.rd = true;
  bd->bus.cpu.addr = addr;
  board_tick(bd);
  return bd->bus.cpu.data;
}

}  // namespace

TEST(AsicDma, FetchesListWritesPsgAdvancesSource) {
  Ram ram;
  std::memset(ram.cells, 0, sizeof(ram.cells));
  // DMA list at 0x8000: LOAD reg 8 = 0x0F (0x080F), then STOP (0x4020).
  ram.cells[0x8000] = 0x0F;
  ram.cells[0x8001] = 0x08;
  ram.cells[0x8002] = 0x20;
  ram.cells[0x8003] = 0x40;

  std::vector<uint8_t> amem(asic_state_size());
  Device adev = asic_init(amem.data());
  std::vector<uint8_t> pmem(psg_state_size());
  Device pdev = psg_init(pmem.data());
  Hsync hs{0, 64};

  Board board;
  board_init(&board);
  board_add(&board, ram_device(&ram));
  board_add(&board, pdev);
  board_add(&board, adev);
  board_add(&board, hsync_device(&hs));
  hs.asic = &adev;
  board_reset(&board);
  asic_set_plugged(&adev, 1);

  unlock(&board);
  pgwrite(&board, 0x6C00, 0x00);  // channel 0 source low
  pgwrite(&board, 0x6C01, 0x80);  // channel 0 source high → 0x8000
  pgwrite(&board, 0x6C0F, 0x01);  // enable channel 0

  bool saw_busrq = false;
  bool saw_claim = false;
  for (int i = 0; i < 300; ++i) {  // ~4.5 scanlines: LOAD then STOP
    board_tick(&board);
    if (board.bus.cpu.busrq) saw_busrq = true;
    if (board.bus.ay_dma) saw_claim = true;
  }

  PsgRegs pr{};
  psg_peek(&pdev, &pr);
  EXPECT_FALSE(saw_busrq) << "the DMA takes no time from the CPU: no BUSRQ";
  EXPECT_TRUE(saw_claim) << "the LOAD claimed the AY bus";
  EXPECT_EQ(pr.reg[8], 0x0F) << "LOAD wrote 0x0F to PSG register 8";

  uint16_t src = 0;
  uint8_t pre = 0, en = 0;
  asic_dma_regs(&adev, 0, &src, &pre, &en);
  EXPECT_EQ(src, 0x8004) << "source advanced past both instructions";
  EXPECT_EQ(en, 0) << "STOP disabled the channel";
}

// PAUSE holds the channel for (N × prescaler+1) scanlines before the next
// fetch.
TEST(AsicDma, PauseDelaysTheNextFetch) {
  Ram ram;
  std::memset(ram.cells, 0, sizeof(ram.cells));
  // list: PAUSE 2 (0x1002), then LOAD reg 8 = 0x0F (0x080F).
  ram.cells[0x8000] = 0x02;
  ram.cells[0x8001] = 0x10;
  ram.cells[0x8002] = 0x0F;
  ram.cells[0x8003] = 0x08;

  std::vector<uint8_t> amem(asic_state_size());
  Device adev = asic_init(amem.data());
  std::vector<uint8_t> pmem(psg_state_size());
  Device pdev = psg_init(pmem.data());
  Hsync hs{0, 64};

  Board board;
  board_init(&board);
  board_add(&board, ram_device(&ram));
  board_add(&board, pdev);
  board_add(&board, adev);
  board_add(&board, hsync_device(&hs));
  hs.asic = &adev;
  board_reset(&board);
  asic_set_plugged(&adev, 1);

  unlock(&board);
  pgwrite(&board, 0x6C00, 0x00);
  pgwrite(&board, 0x6C01, 0x80);
  pgwrite(&board, 0x6C02, 0x00);  // prescaler 0 → 1 scanline per pause tick
  pgwrite(&board, 0x6C0F, 0x01);

  // One scanline: fetch PAUSE 2 (no PSG write yet).
  for (int i = 0; i < 70; ++i) board_tick(&board);
  PsgRegs pr{};
  psg_peek(&pdev, &pr);
  EXPECT_EQ(pr.reg[8], 0x00) << "PAUSE fetched; LOAD not yet reached";

  // Run enough scanlines for the pause to expire and the LOAD to fire.
  for (int i = 0; i < 300; ++i) board_tick(&board);
  psg_peek(&pdev, &pr);
  EXPECT_EQ(pr.reg[8], 0x0F) << "after the pause, LOAD wrote register 8";
}

// Drive an interrupt-acknowledge cycle (m1 + iorq) and return the byte the ASIC
// put on the data bus (the IM2 vector).
uint8_t ack(Board* bd) {
  bd->bus = bus_resting();
  bd->bus.cpu.m1 = true;
  bd->bus.cpu.iorq = true;
  board_tick(bd);
  return bd->bus.cpu.data;
}

// Increment D: a DMA INT opcode raises cpu.irq; the ack drives the IM2 vector
// and clears the source.
TEST(AsicDma, IntOpcodeRaisesIrqAndVectorsOnAck) {
  Ram ram;
  std::memset(ram.cells, 0, sizeof(ram.cells));
  ram.cells[0x8000] = 0x10;  // INT (0x4010)
  ram.cells[0x8001] = 0x40;

  std::vector<uint8_t> amem(asic_state_size());
  Device adev = asic_init(amem.data());
  std::vector<uint8_t> pmem(psg_state_size());
  Device pdev = psg_init(pmem.data());
  Hsync hs{0, 64};

  Board board;
  board_init(&board);
  board_add(&board, ram_device(&ram));
  board_add(&board, pdev);
  board_add(&board, adev);
  board_add(&board, hsync_device(&hs));
  hs.asic = &adev;
  board_reset(&board);
  asic_set_plugged(&adev, 1);

  unlock(&board);
  pgwrite(&board, 0x6805, 0x30);  // IM2 vector (& 0xF8)
  pgwrite(&board, 0x6C00, 0x00);
  pgwrite(&board, 0x6C01, 0x80);
  pgwrite(&board, 0x6C0F, 0x01);

  bool saw_irq = false;
  for (int i = 0; i < 300; ++i) {
    board_tick(&board);
    if (board.bus.cpu.irq) saw_irq = true;
  }
  EXPECT_TRUE(saw_irq) << "the DMA INT opcode raised cpu.irq";

  // DCSR (&6C0F) readback: channel 0 enable = bit 0, channel 0 INT flag =
  // bit 6.
  // The debugger's dump prints the byte the bridge copies out of the page.
  std::vector<byte> page(0x4000);
  page[0x2C0F] = asic_page_peek(&adev, 0x2C0F);
  byte* const saved_page = pbRegisterPage;
  pbRegisterPage = page.data();
  const std::string dump = asic_dump_interrupts();
  pbRegisterPage = saved_page;
  const uint8_t dcsr = pgread(&board, 0x6C0F);
  char want[16];
  std::snprintf(want, sizeof(want), "dcsr: %02X", dcsr);
  EXPECT_NE(dump.find(want), std::string::npos) << dump;
  EXPECT_EQ(dcsr & 0x01, 0x01) << "DCSR bit 0 = channel 0 enabled";
  EXPECT_EQ(dcsr & 0x40, 0x40)
      << "DCSR bit 6 = channel 0 interrupt flag (cpcwiki)";

  EXPECT_EQ(ack(&board), 0x34)
      << "IM2 vector = (0x30 & 0xF8) | 4: DMA channel 0's source code (cpcwiki "
         "ASIC — the low 3 bits identify the source, not just the raw vector)";
  for (int i = 0; i < 4; ++i) board_tick(&board);
  EXPECT_FALSE(board.bus.cpu.irq) << "the ack cleared the interrupt source";
}

// The programmable raster interrupt fires on scanline pri_line.
TEST(AsicDma, PriRaisesIrqAtScanline) {
  Ram ram;
  std::memset(ram.cells, 0, sizeof(ram.cells));

  std::vector<uint8_t> amem(asic_state_size());
  Device adev = asic_init(amem.data());
  Hsync hs{0, 64};

  Board board;
  board_init(&board);
  board_add(&board, ram_device(&ram));
  board_add(&board, adev);
  board_add(&board, hsync_device(&hs));
  hs.asic = &adev;
  board_reset(&board);
  asic_set_plugged(&adev, 1);

  unlock(&board);
  pgwrite(&board, 0x6800, 3);     // pri_line = 3
  pgwrite(&board, 0x6805, 0x28);  // IM2 vector

  bool saw_irq = false;
  for (int i = 0; i < 300; ++i) {
    board_tick(&board);
    if (board.bus.cpu.irq) saw_irq = true;
  }
  EXPECT_TRUE(saw_irq) << "PRI raised cpu.irq at pri_line";
  EXPECT_EQ(ack(&board), 0x2E)
      << "IM2 vector = (0x28 & 0xF8) | 6: raster interrupt's source code — "
         "distinct from a DMA ack (which would be | 4/2/0)";
  // DCSR bit 7 is "set if last interrupt acknowledge cycle was caused by a
  // raster interrupt" (the ASIC specification; MAME and AceDL latch it at
  // the acknowledge), so it is read after the ack, not from the live request.
  EXPECT_EQ(pgread(&board, 0x6C0F) & 0x80, 0x80)
      << "DCSR bit 7: the last acknowledge was the raster interrupt";
}

// PRI must fire exactly when frame_line reaches pri_line — not before.
TEST(AsicDma, PriFiresAtExactLineNotBefore) {
  Ram ram;
  std::memset(ram.cells, 0, sizeof(ram.cells));
  std::vector<uint8_t> amem(asic_state_size());
  Device adev = asic_init(amem.data());
  Hsync hs{0, 64};
  Board board;
  board_init(&board);
  board_add(&board, ram_device(&ram));
  board_add(&board, adev);
  board_add(&board, hsync_device(&hs));
  hs.asic = &adev;
  board_reset(&board);
  asic_set_plugged(&adev, 1);
  unlock(&board);
  pgwrite(&board, 0x6800, 5);  // pri_line = 5
  hs.t = 0;                    // clean frame counter after the unlock traffic

  bool early = false;
  for (int i = 0; i < 5 * 64; ++i) {  // scanlines 0..4
    board_tick(&board);
    if (board.bus.cpu.irq) early = true;
  }
  EXPECT_FALSE(early) << "PRI must not fire before frame_line reaches pri_line";
  bool fired = false;
  for (int i = 0; i < 64; ++i) {  // scanline 5
    board_tick(&board);
    if (board.bus.cpu.irq) fired = true;
  }
  EXPECT_TRUE(fired) << "PRI fires when frame_line == pri_line (5)";
}

// It fires as the line's HSYNC begins, not at the line's start: on a GX4000 an
// ink written by a raster interrupt handler lands ~47 µs later than the line
// start would give (test/hw/carts/raster_phase, R2 = 46).
TEST(AsicDma, PriFiresAtTheLinesHsync) {
  std::vector<uint8_t> amem(asic_state_size());
  Device adev = asic_init(amem.data());
  Hsync hs{0, 64};
  hs.start = 46;
  Board board;
  board_init(&board);
  board_add(&board, adev);
  board_add(&board, hsync_device(&hs));
  hs.asic = &adev;
  board_reset(&board);
  asic_set_plugged(&adev, 1);
  unlock(&board);
  pgwrite(&board, 0x6800, 5);  // pri_line = 5
  hs.t = 0;

  int at = -1;
  for (int i = 0; i < 7 * 64 && at < 0; ++i) {
    board_tick(&board);
    if (board.bus.cpu.irq) at = i;
  }
  // The generator drives HSYNC in tick 5 * 64 + 46; the ASIC sees it one later.
  EXPECT_EQ(at, (5 * 64) + 46 + 1);
}

// pri_line = 0 disables the ASIC PRI (the Gate Array's fixed 52-line interrupt
// owns the raster interrupt instead).
TEST(AsicDma, PriLineZeroDefersToGateArray) {
  Ram ram;
  std::memset(ram.cells, 0, sizeof(ram.cells));
  std::vector<uint8_t> amem(asic_state_size());
  Device adev = asic_init(amem.data());
  Hsync hs{0, 64};
  Board board;
  board_init(&board);
  board_add(&board, ram_device(&ram));
  board_add(&board, adev);
  board_add(&board, hsync_device(&hs));
  hs.asic = &adev;
  board_reset(&board);
  asic_set_plugged(&adev, 1);
  unlock(&board);  // pri_line stays 0 (never written)

  bool asic_pri = false;
  for (int i = 0; i < 500; ++i) {
    board_tick(&board);
    if (board.bus.cpu.irq) asic_pri = true;
  }
  EXPECT_FALSE(asic_pri) << "pri_line=0 → ASIC drives no PRI (defers to GA-52)";
}

// The PRI re-arms every frame: it fires once, and after the ack it fires again
// when the next frame's scanline reaches pri_line.
TEST(AsicDma, PriReArmsEachFrame) {
  Ram ram;
  std::memset(ram.cells, 0, sizeof(ram.cells));
  std::vector<uint8_t> amem(asic_state_size());
  Device adev = asic_init(amem.data());
  Hsync hs{0, 64, 8};  // 8 scanlines per frame
  Board board;
  board_init(&board);
  board_add(&board, ram_device(&ram));
  board_add(&board, adev);
  board_add(&board, hsync_device(&hs));
  hs.asic = &adev;
  board_reset(&board);
  asic_set_plugged(&adev, 1);
  unlock(&board);
  pgwrite(&board, 0x6800, 3);  // pri_line = 3
  hs.t = 0;

  bool frame1 = false;
  for (int i = 0; i < 8 * 64; ++i) {  // frame 1
    board_tick(&board);
    if (board.bus.cpu.irq) frame1 = true;
  }
  EXPECT_TRUE(frame1) << "PRI fired in frame 1";
  ack(&board);  // acknowledge → clears pri_pending

  bool frame2 = false;
  for (int i = 0; i < 8 * 64; ++i) {  // frame 2 — the scanline wraps to 3 again
    board_tick(&board);
    if (board.bus.cpu.irq) frame2 = true;
  }
  EXPECT_TRUE(frame2) << "PRI re-arms and fires again the next frame";
}

// --- Interrupt acknowledge, DMA PSG re-latch, PAUSE end, save versions ------
// (PR #170). The acknowledge has two callers: asic_irq's m1+iorq arm on the
// per-cycle tiers (Faithful, Wake, Soldered) and asic_batch_int_ack on the
// Fast tier, which drops back to per-cycle ticks while DMA runs. Each ack test
// runs both.

namespace {

// One ASIC + PSG + flat RAM + HSYNC rig (the tests above, packed).
struct DmaRig {
  Ram ram{};
  std::vector<uint8_t> amem = std::vector<uint8_t>(asic_state_size());
  std::vector<uint8_t> pmem = std::vector<uint8_t>(psg_state_size());
  Device adev{};
  Device pdev{};
  Hsync hs{0, 64};
  Board board{};

  DmaRig() {
    adev = asic_init(amem.data());
    pdev = psg_init(pmem.data());
    board_init(&board);
    board_add(&board, ram_device(&ram));
    board_add(&board, pdev);
    board_add(&board, adev);
    board_add(&board, hsync_device(&hs));
    hs.asic = &adev;
    board_reset(&board);
    asic_set_plugged(&adev, 1);
    unlock(&board);
  }
  DmaRig(const DmaRig&) = delete;
  DmaRig& operator=(const DmaRig&) = delete;

  void put16(uint16_t addr, uint16_t instr) {
    ram.cells[addr] = static_cast<uint8_t>(instr & 0xFF);
    ram.cells[addr + 1] = static_cast<uint8_t>(instr >> 8);
  }
  // Channel 0 at `src`, prescaler 0, enabled.
  void start_ch0(uint16_t src) {
    pgwrite(&board, 0x6C00, static_cast<uint8_t>(src & 0xFF));
    pgwrite(&board, 0x6C01, static_cast<uint8_t>(src >> 8));
    pgwrite(&board, 0x6C02, 0x00);
    pgwrite(&board, 0x6C0F, 0x01);
  }
  void run(int ticks) {
    for (int i = 0; i < ticks; ++i) board_tick(&board);
  }
  int line() const { return hs.t / hs.period; }
  bool dma_int0() {
    uint8_t irq = 0;
    asic_dma_debug(&adev, 0, nullptr, nullptr, nullptr, nullptr, &irq);
    return irq != 0;
  }
  // The acknowledge as the tier issues it.
  uint8_t ack_on(bool fast) {
    return fast ? asic_batch_int_ack(&adev) : ack(&board);
  }
  // Is the ASIC requesting an interrupt (the Fast tier asks the Device; the
  // per-cycle tiers see cpu.irq on the bus)?
  bool irq_on(bool fast) {
    if (fast) return asic_irq_asserted(&adev) != 0;
    run(4);
    return board.bus.cpu.irq;
  }
};

// A CPU I/O write over the bus (the per-cycle tiers' path to the snoop).
void io_write(Board* bd, uint16_t port, uint8_t val) {
  bd->bus = bus_resting();
  bd->bus.cpu.iorq = true;
  bd->bus.cpu.wr = true;
  bd->bus.cpu.addr = port;
  bd->bus.cpu.data = val;
  board_tick(bd);
  bd->bus = bus_resting();
  board_tick(bd);
}

constexpr uint16_t kIntStop = 0x4030;  // INT + STOP in one instruction

}  // namespace

// IVR bit 0 = 1 (the power-up value): the acknowledge of a DMA interrupt
// leaves its status, DCSR bit 6 and the request in place until software
// writes 1 to the DCSR bit. IVR bit 0 = 0: the acknowledge clears it.
TEST(AsicAck, IvrBit0DecidesWhetherTheAckClearsDmaStatus) {
  for (const bool fast : {false, true}) {
    for (const bool keep : {true, false}) {
      SCOPED_TRACE(std::string(fast ? "fast" : "per-cycle") +
                   (keep ? " keep" : " clear"));
      DmaRig r;
      r.put16(0x8000, kIntStop);
      pgwrite(&r.board, 0x6805, keep ? 0x31 : 0x30);
      r.start_ch0(0x8000);
      r.run(300);
      ASSERT_TRUE(r.dma_int0()) << "the INT opcode raised channel 0's flag";

      EXPECT_EQ(r.ack_on(fast), 0x34) << "(0x30 & 0xF8) | 4: DMA channel 0";
      if (keep) {
        EXPECT_TRUE(r.dma_int0()) << "IVR bit 0 = 1: the ack keeps the status";
        EXPECT_EQ(pgread(&r.board, 0x6C0F) & 0x40, 0x40) << "DCSR bit 6 kept";
        EXPECT_TRUE(r.irq_on(fast)) << "the request stays asserted";
        pgwrite(&r.board, 0x6C0F, 0x40);  // write 1 to bit 6: clear
        EXPECT_FALSE(r.dma_int0());
        EXPECT_EQ(pgread(&r.board, 0x6C0F) & 0x40, 0);
        EXPECT_FALSE(r.irq_on(fast)) << "the DCSR write released the request";
      } else {
        EXPECT_FALSE(r.dma_int0()) << "IVR bit 0 = 0: the ack clears it";
        EXPECT_EQ(pgread(&r.board, 0x6C0F) & 0x40, 0);
        EXPECT_FALSE(r.irq_on(fast));
      }
    }
  }
}

// A reset puts IVR bit 0 back to 1 (MAME's machine_reset: dma_clear = 1): a
// program that cleared it, then a reset, and the ack keeps DMA status again.
TEST(AsicAck, ResetRestoresTheKeepStatusDefault) {
  DmaRig r;
  pgwrite(&r.board, 0x6805, 0x30);  // IVR bit 0 = 0
  board_reset(&r.board);
  unlock(&r.board);  // the reset re-locked the page; IVR is NOT rewritten
  r.put16(0x8000, kIntStop);
  r.start_ch0(0x8000);
  r.run(300);
  ASSERT_TRUE(r.dma_int0());
  EXPECT_EQ(ack(&r.board) & 0x07, 4);
  EXPECT_TRUE(r.dma_int0()) << "after reset IVR bit 0 is 1 again: status kept";
}

// A DMA interrupt pending at reset does not survive it (MAME machine_reset:
// dma_status = 0): with IVR bit 0 = 1 the acknowledge never clears it, so a
// surviving one would hold the firmware in an endless interrupt after F5. The
// reset stops the channel too, so it raises no new INT on the following lines.
TEST(AsicAck, ResetClearsPendingDmaInterruptAndStopsChannels) {
  for (const bool fast : {false, true}) {
    SCOPED_TRACE(fast ? "fast" : "per-cycle");
    DmaRig r;
    // A channel that stays enabled and keeps raising INT:
    // REPEAT 4095 / INT / PAUSE 2 / LOOP.
    r.put16(0x8000, 0x2FFF);
    r.put16(0x8002, 0x4010);
    r.put16(0x8004, 0x1002);
    r.put16(0x8006, 0x4001);
    pgwrite(&r.board, 0x6805, 0x31);  // IVR bit 0 = 1: the ack keeps status
    r.start_ch0(0x8000);
    r.run(300);
    ASSERT_TRUE(r.dma_int0());
    ASSERT_EQ(pgread(&r.board, 0x6C0F) & 0x41, 0x41) << "enabled, INT raised";
    EXPECT_EQ(r.ack_on(fast), 0x34);
    ASSERT_TRUE(r.dma_int0()) << "keep-status: the ack left it pending";

    board_reset(&r.board);
    EXPECT_EQ(asic_irq_asserted(&r.adev), 0) << "the reset dropped the request";
    EXPECT_FALSE(r.dma_int0());
    EXPECT_EQ(asic_page_peek(&r.adev, 0x2C0F), 0) << "DCSR reads 0";
    EXPECT_EQ(asic_dma_active(&r.adev), 0) << "no channel left enabled";
    EXPECT_FALSE(r.irq_on(fast));

    r.run(50 * 64);  // fifty more scanlines
    EXPECT_FALSE(r.dma_int0()) << "no new DMA INT after the reset";
    EXPECT_EQ(asic_page_peek(&r.adev, 0x2C0F), 0);
    EXPECT_FALSE(r.irq_on(fast));
  }
}

// Channels 1 and 2: their vectors ((int_vector & 0xF8) | 2 and | 0), the
// ch2 > ch1 > ch0 order when several are pending, and that a DCSR write of
// 0x20 / 0x10 clears only channel 1's / channel 2's status.
TEST(AsicAck, Channels1And2VectorsOrderAndDcsrClear) {
  auto int_of = [](DmaRig& r, int c) {
    uint8_t irq = 0;
    asic_dma_debug(&r.adev, c, nullptr, nullptr, nullptr, nullptr, &irq);
    return irq != 0;
  };
  // INT+STOP lists at distinct sources, all three channels enabled.
  auto raise_all = [](DmaRig& r, uint8_t ivr) {
    r.put16(0x8000, kIntStop);
    r.put16(0x8100, kIntStop);
    r.put16(0x8200, kIntStop);
    pgwrite(&r.board, 0x6805, ivr);
    for (int c = 0; c < 3; ++c) {
      const auto base = static_cast<uint16_t>(0x6C00 + c * 4);
      pgwrite(&r.board, base, 0x00);
      pgwrite(&r.board, base + 1, static_cast<uint8_t>(0x80 + c));
      pgwrite(&r.board, base + 2, 0x00);
    }
    pgwrite(&r.board, 0x6C0F, 0x07);
    r.run(600);
  };
  // A fresh acknowledge cycle (the previous one ended first).
  auto next_ack = [](DmaRig& r, bool fast) {
    r.board.bus = bus_resting();
    board_tick(&r.board);
    return r.ack_on(fast);
  };

  for (const bool fast : {false, true}) {
    SCOPED_TRACE(fast ? "fast" : "per-cycle");
    {
      DmaRig r;  // IVR bit 0 = 0: each ack clears the source it served
      raise_all(r, 0x30);
      ASSERT_TRUE(int_of(r, 0) && int_of(r, 1) && int_of(r, 2));
      EXPECT_EQ(pgread(&r.board, 0x6C0F) & 0x70, 0x70) << "DCSR bits 6-4";
      EXPECT_EQ(next_ack(r, fast), 0x30) << "channel 2 first: | 0";
      EXPECT_FALSE(int_of(r, 2));
      EXPECT_TRUE(int_of(r, 1) && int_of(r, 0));
      EXPECT_EQ(next_ack(r, fast), 0x32) << "then channel 1: | 2";
      EXPECT_FALSE(int_of(r, 1));
      EXPECT_TRUE(int_of(r, 0));
      EXPECT_EQ(next_ack(r, fast), 0x34) << "then channel 0: | 4";
      EXPECT_FALSE(int_of(r, 0));
      EXPECT_FALSE(r.irq_on(fast));
    }
    {
      DmaRig r;  // IVR bit 0 = 1: only the DCSR write clears a status
      raise_all(r, 0x31);
      ASSERT_TRUE(int_of(r, 0) && int_of(r, 1) && int_of(r, 2));
      pgwrite(&r.board, 0x6C0F, 0x20);  // write 1 to bit 5: channel 1
      EXPECT_TRUE(int_of(r, 2));
      EXPECT_FALSE(int_of(r, 1)) << "0x20 clears channel 1 only";
      EXPECT_TRUE(int_of(r, 0));
      EXPECT_EQ(pgread(&r.board, 0x6C0F) & 0x70, 0x50);
      EXPECT_EQ(next_ack(r, fast), 0x30) << "channel 2 still served first";
      pgwrite(&r.board, 0x6C0F, 0x10);  // write 1 to bit 4: channel 2
      EXPECT_FALSE(int_of(r, 2)) << "0x10 clears channel 2 only";
      EXPECT_TRUE(int_of(r, 0));
      EXPECT_EQ(pgread(&r.board, 0x6C0F) & 0x70, 0x40);
      EXPECT_EQ(next_ack(r, fast), 0x34) << "channel 0 is all that is left";
      EXPECT_TRUE(r.irq_on(fast)) << "keep-status: channel 0 still requests";
    }
  }
}

// Raster and DMA pending together: the raster is served first (vector | 6,
// DCSR bit 7 set), the DMA on the next ack (| 4, DCSR bit 7 reset).
TEST(AsicAck, RasterFirstThenDmaOnTheNextAck) {
  for (const bool fast : {false, true}) {
    SCOPED_TRACE(fast ? "fast" : "per-cycle");
    DmaRig r;
    r.put16(0x8000, kIntStop);
    pgwrite(&r.board, 0x6805, 0x30);
    pgwrite(&r.board, 0x6800, static_cast<uint8_t>(r.line() + 4));
    r.start_ch0(0x8000);
    r.run(8 * 64);
    ASSERT_TRUE(r.dma_int0());

    EXPECT_EQ(r.ack_on(fast), 0x36) << "raster first";
    EXPECT_EQ(asic_page_peek(&r.adev, 0x2C0F) & 0x80, 0x80) << "DCSR bit 7";
    EXPECT_TRUE(r.dma_int0()) << "the DMA source is still pending";
    EXPECT_TRUE(r.irq_on(fast)) << "and still requesting";
    EXPECT_EQ(r.ack_on(fast), 0x34) << "then DMA channel 0";
    EXPECT_EQ(asic_page_peek(&r.adev, 0x2C0F) & 0x80, 0)
        << "a DMA ack resets DCSR bit 7";
    EXPECT_FALSE(r.irq_on(fast));
  }
}

// The Gate Array's 52-line interrupt is a raster source too: with a DMA
// interrupt waiting beside it, the acknowledge serves the raster (vector | 6,
// DCSR bit 7) and leaves the DMA one, so neither is lost.
TEST(AsicAck, The52LineRequestIsServedBeforeADma) {
  for (const bool fast : {false, true}) {
    SCOPED_TRACE(fast ? "fast" : "per-cycle");
    std::vector<uint8_t> gmem(ga_state_size());
    Device gdev = ga_init(gmem.data());
    DmaRig r;
    ga_attach_asic(&gdev, &r.adev);
    // The Gate Array before the ASIC, as on the machine's board.
    board_init(&r.board);
    board_add(&r.board, ram_device(&r.ram));
    board_add(&r.board, gdev);
    board_add(&r.board, r.pdev);
    board_add(&r.board, r.adev);
    r.put16(0x8000, kIntStop);
    pgwrite(&r.board, 0x6805, 0x31);
    r.start_ch0(0x8000);
    // One HSYNC by hand runs the list; then the 52-line request.
    r.board.bus.vid.hsync = true;
    r.run(40);
    ASSERT_TRUE(r.dma_int0());
    ga_poke_counters(&gdev, 0, 0, 1);
    auto acknowledge = [&]() -> uint8_t {
      if (!fast) return ack(&r.board);
      ga_batch_int_ack(&gdev);
      return asic_batch_int_ack(&r.adev);
    };
    EXPECT_EQ(acknowledge(), 0x36) << "raster first";
    EXPECT_EQ(asic_page_peek(&r.adev, 0x2C0F) & 0x80, 0x80);
    EXPECT_TRUE(r.dma_int0()) << "the DMA source still waits";
    r.board.bus = bus_resting();
    r.run(2);
    EXPECT_EQ(acknowledge(), 0x34) << "then DMA channel 0";
    EXPECT_EQ(asic_page_peek(&r.adev, 0x2C0F) & 0x80, 0);
  }
}

// The Z80's acknowledge holds m1+iorq for several master ticks: one source is
// served, and every tick of the cycle drives the same vector.
TEST(AsicAck, MultiTickAckCycleServesOneSource) {
  DmaRig r;
  r.put16(0x8000, kIntStop);
  pgwrite(&r.board, 0x6805, 0x30);
  pgwrite(&r.board, 0x6800, static_cast<uint8_t>(r.line() + 4));
  r.start_ch0(0x8000);
  r.run(8 * 64);
  ASSERT_TRUE(r.dma_int0());

  for (int i = 0; i < 4; ++i) {
    r.board.bus = bus_resting();
    r.board.bus.cpu.m1 = true;
    r.board.bus.cpu.iorq = true;
    board_tick(&r.board);
    EXPECT_EQ(r.board.bus.cpu.data, 0x36) << "tick " << i << " of the cycle";
  }
  EXPECT_TRUE(r.dma_int0()) << "the DMA source was not served by that cycle";
  r.board.bus = bus_resting();
  board_tick(&r.board);  // the cycle ends
  EXPECT_EQ(ack(&r.board), 0x34) << "the next cycle serves the DMA source";
}

namespace {

// How the CPU selected its PSG register before the DMA ran.
enum class Select { kBusPortC, kFastPortC, kBusBitSet, kFastBitSet };

void cpu_select_psg(DmaRig& r, Select how, uint8_t reg) {
  const bool bus = how == Select::kBusPortC || how == Select::kBusBitSet;
  auto out = [&](uint16_t port, uint8_t val) {
    if (bus)
      io_write(&r.board, port, val);
    else
      asic_fast_io_write(&r.adev, port, val, -1);
  };
  out(0xF700, 0x82);  // port A an output
  out(0xF400, reg);   // PPI port A = the register number
  if (how == Select::kBusPortC || how == Select::kFastPortC) {
    out(0xF600, 0xC0);  // port C: BDIR = BC1 = 1, latch
    out(0xF600, 0x00);  // inactive
  } else {
    out(0xF700, 0x0F);  // control word: set port C bit 7 (BDIR)
    out(0xF700, 0x0D);  // set port C bit 6 (BC1): latch
    out(0xF700, 0x0C);  // reset both: inactive
    out(0xF700, 0x0E);
  }
}

struct PsgRestoreGuard {
  ~PsgRestoreGuard() { asic_set_dma_psg_restore(1); }
};

}  // namespace

// What a GX4000 reads back (a photo): not always what was written.
TEST(AsicReadBack, AsAGx4000) {
  DmaRig r;
  const auto expect_read = [&r](uint16_t addr, int expected) {
    SCOPED_TRACE(addr);
    uint8_t fast = 0;
    EXPECT_EQ(pgread(&r.board, addr), expected);
    ASSERT_EQ(asic_fast_mem_read(&r.adev, addr, &fast), 1);
    EXPECT_EQ(fast, expected);
  };
  const auto check = [&r, &expect_read](uint16_t addr,
                                        std::initializer_list<int> written,
                                        std::initializer_list<int> read) {
    uint16_t a = addr;
    for (const int v : written) pgwrite(&r.board, a++, static_cast<uint8_t>(v));
    a = addr;
    for (const int v : read) expect_read(a++, v);
  };
  check(0x6000, {0x23, 0xFD, 0x45, 0xFF, 0x00},
        {0x23, 0x01, 0x45, 0xFF, 0x23, 0x01, 0x45, 0xFF});
  check(0x6008, {0x67, 0x02, 0x89, 0x01},
        {0x67, 0x02, 0x89, 0xFF, 0x67, 0x02, 0x89, 0xFF});
  check(0x6400, {0xC3, 0xF9, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC},
        {0xC3, 0x09, 0x12, 0x04, 0x56, 0x08, 0x9A, 0x0C});
  check(0x6800, {0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE, 0xFF},
        {0, 0, 0, 0, 0, 0, 0, 0});
  EXPECT_EQ(asic_page_peek(&r.adev, 0x2800), 0x12);  // debugger sees the write
  check(0x6808, {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88},
        {0x3F, 0x3F, 0x3F, 0x3F, 0x3F, 0x00, 0x3F, 0x00});
  // Enable channels 0 and 2. Every byte must return their status, even
  // where the underlying page contains the DMA address or prescaler.
  pgwrite(&r.board, 0x6C00, 0x10);
  pgwrite(&r.board, 0x6C01, 0x82);
  pgwrite(&r.board, 0x6C02, 0x03);
  pgwrite(&r.board, 0x6C0F, 0x05);
  for (uint16_t a = 0x6C00; a < 0x6C10; ++a) expect_read(a, 0x05);
  EXPECT_EQ(asic_page_peek(&r.adev, 0x2C01), 0x82);
  // Where there is no register, what was written does not come back.
  for (const uint16_t a : {0x5000, 0x5FFF, 0x6080, 0x63FF, 0x6440, 0x67FF,
                           0x6810, 0x6BFF, 0x6C10, 0x7FFF})
    check(a, {0xA5}, {0});
}

// After a DMA LOAD the AY bus's last cycle latches the CPU's register again,
// so the CPU's selection survives sound DMA. asic_set_dma_psg_restore(0)
// drops that cycle (the LOAD's register stays latched).
TEST(AsicDmaPsg, LoadReLatchesTheCpuRegister) {
  const PsgRestoreGuard guard;
  for (const Select how : {Select::kBusPortC, Select::kFastPortC,
                           Select::kBusBitSet, Select::kFastBitSet}) {
    for (const bool restore : {true, false}) {
      SCOPED_TRACE(::testing::Message()
                   << "select path " << static_cast<int>(how)
                   << (restore ? " restore" : " off"));
      asic_set_dma_psg_restore(restore ? 1 : 0);
      DmaRig r;
      r.put16(0x8000, 0x080F);  // LOAD reg 8 = 0x0F
      r.put16(0x8002, 0x4020);  // STOP
      cpu_select_psg(r, how, 14);
      r.start_ch0(0x8000);

      int latches = 0;
      uint8_t last_latch = 0xFF;
      for (int i = 0; i < 300; ++i) {
        board_tick(&r.board);
        const AyBus& ay = r.board.bus.ay;
        if (ay.bdir && ay.bc1) {
          ++latches;
          last_latch = ay.da;
        }
      }
      PsgRegs pr{};
      psg_peek(&r.pdev, &pr);
      EXPECT_EQ(pr.reg[8], 0x0F) << "the LOAD itself landed";
      if (restore) {
        EXPECT_EQ(latches, 2) << "the LOAD's latch, then the CPU's";
        EXPECT_EQ(last_latch, 14) << "the last AY cycle re-selects reg 14";
        EXPECT_EQ(pr.sel, 14);
      } else {
        EXPECT_EQ(latches, 1) << "no re-latch cycle";
        EXPECT_EQ(pr.sel, 8) << "the LOAD's register stays latched";
      }
    }
  }
}

// The Plus's PPI keeps port A over a mode set, and gives &FF there as an input
// (Arnold V specs). The DMA's re-latch cycle replays what the PSG then latched.
TEST(AsicDmaPsg, ModeSetLeavesPortAForTheReLatch) {
  for (const int i : {0, 1, 2, 3}) {
    const bool bus = (i & 1) == 0;
    const bool input = (i & 2) != 0;
    SCOPED_TRACE(bus ? "bus" : "fast");
    const PsgRestoreGuard guard;
    asic_set_dma_psg_restore(1);
    DmaRig r;
    r.put16(0x8000, 0x080F);  // LOAD reg 8 = 0x0F
    r.put16(0x8002, 0x4020);  // STOP
    auto out = [&](uint16_t port, uint8_t val) {
      if (bus)
        io_write(&r.board, port, val);
      else
        asic_fast_io_write(&r.adev, port, val, -1);
    };
    out(0xF400, 14);  // port A = 14
    out(0xF700, input ? 0x92 : 0x82);
    out(0xF700, 0x0F);  // bit-set BDIR
    out(0xF700, 0x0D);  // bit-set BC1: latch port A
    out(0xF700, 0x0C);
    out(0xF700, 0x0E);
    r.start_ch0(0x8000);

    uint8_t last_latch = 0xFF;
    for (int i = 0; i < 300; ++i) {
      board_tick(&r.board);
      if (r.board.bus.ay.bdir && r.board.bus.ay.bc1)
        last_latch = r.board.bus.ay.da;
    }
    EXPECT_EQ(last_latch, input ? 0xFF : 14);
  }
}

// LOOP goes back to the instruction right after REPEAT, so every pass runs the
// whole body: REPEAT 3 / LOAD R8,15 / LOAD R8,0 / LOOP / STOP is a square wave.
// With the target one instruction further, R8 is 15 only once.
TEST(AsicDmaLoop, GoesBackToTheInstructionAfterRepeat) {
  // At &FFFE the first instruction of the body wraps to address zero.
  for (const uint16_t start : {0x8000, 0xFFFE}) {
    SCOPED_TRACE(start);
    DmaRig r;
    const auto body = static_cast<uint16_t>(start + 2);
    r.put16(start, 0x2003);
    r.put16(body, 0x080F);
    r.put16(body + 2, 0x0800);
    r.put16(body + 4, 0x4001);
    r.put16(body + 6, 0x4020);
    r.start_ch0(start);

    uint16_t target = 0;
    int rises = 0;
    int falls = 0;
    uint8_t was = 0;
    for (int i = 0; i < 40 * 64; ++i) {
      board_tick(&r.board);
      PsgRegs pr;
      psg_peek(&r.pdev, &pr);
      const uint8_t vol = pr.reg[8];
      rises += (vol == 15 && was != 15) ? 1 : 0;
      falls += (vol == 0 && was == 15) ? 1 : 0;
      was = vol;
    }
    asic_dma_debug(&r.adev, 0, &target, nullptr, nullptr, nullptr, nullptr);
    EXPECT_EQ(target, body);
    EXPECT_EQ(asic_dma_active(&r.adev), 0) << "the list came to its STOP";
    EXPECT_GT(rises, 1) << "the first LOAD of the body runs on every pass";
    EXPECT_EQ(rises, falls);
  }
}

// PAUSE ends on its last line: the line the countdown reaches 0 fetches the
// next instruction. LOAD + PAUSE 37 + INT is 39 lines, the step a GX4000
// shows (PR #170: 39, 39, 40 measured on the console; 40 before the fix).
// A straight list, so the step does not depend on REPEAT/LOOP.
TEST(AsicDmaPause, NextFetchLandsOnThePausesLastLine) {
  DmaRig r;
  uint16_t at = 0x8000;
  for (int i = 0; i < 4; ++i) {
    r.put16(at, 0x080F);      // LOAD reg 8 = 0x0F
    r.put16(at + 2, 0x1025);  // PAUSE 37
    r.put16(at + 4, 0x4010);  // INT
    at = static_cast<uint16_t>(at + 6);
  }
  r.put16(at, 0x4020);  // STOP
  pgwrite(&r.board, 0x6805, 0x30);
  r.start_ch0(0x8000);

  std::vector<int> int_lines;
  for (int i = 0; i < 64 * 200 && int_lines.size() < 4; ++i) {
    board_tick(&r.board);
    if (r.dma_int0()) {
      int_lines.push_back(r.line());
      asic_batch_int_ack(&r.adev);  // IVR bit 0 = 0: the ack clears it
    }
  }
  ASSERT_EQ(int_lines.size(), 4u);
  for (size_t i = 1; i < int_lines.size(); ++i)
    EXPECT_EQ(int_lines[i] - int_lines[i - 1], 39) << "step " << i;
}

// REPEAT n runs the body n times, not n + 1 (a GX4000 draws nine stripes for
// REPEAT 9, a video); 0 and 1 both once.
TEST(AsicDmaLoop, RepeatCountsThePasses) {
  for (const int n : {0, 1, 2, 9}) {
    DmaRig r;
    r.put16(0x8000, static_cast<uint16_t>(0x2000 | n));
    r.put16(0x8002, 0x080F);  // LOAD R8,15
    r.put16(0x8004, 0x4010);  // INT
    r.put16(0x8006, 0x1002);  // PAUSE 2
    r.put16(0x8008, 0x4001);  // LOOP
    r.put16(0x800A, 0x4020);  // STOP
    pgwrite(&r.board, 0x6805, 0x30);
    r.start_ch0(0x8000);
    int passes = 0;
    for (int i = 0; i < 64 * 100; ++i) {
      board_tick(&r.board);
      if (r.dma_int0()) {
        ++passes;
        asic_batch_int_ack(&r.adev);  // IVR bit 0 = 0: the ack clears it
      }
    }
    EXPECT_EQ(passes, n == 0 ? 1 : n) << "REPEAT " << n;
    EXPECT_EQ(asic_dma_active(&r.adev), 0);
  }
}

// A v2 or v3 save blob predates the newer state: those fields take their
// power-up values (and, for v2, IVR bit 0 comes from the blob's IVR byte),
// never what the live machine held before the load.
TEST(AsicSave, OlderBlobsLoadNewerFieldsAtPowerUp) {
  for (const uint8_t version : {uint8_t{2}, uint8_t{3}}) {
    SCOPED_TRACE(::testing::Message() << "v" << static_cast<int>(version));
    DmaRig r;
    r.put16(0x8000, 0x080F);  // LOAD reg 8 = 0x0F
    r.put16(0x8002, kIntStop);
    pgwrite(&r.board, 0x6805, 0x30);  // IVR bit 0 = 0 in the blob
    pgwrite(&r.board, 0x6C00, 0x00);
    pgwrite(&r.board, 0x6C01, 0x80);
    cpu_select_psg(r, Select::kFastPortC, 14);

    std::vector<uint8_t> blob(r.adev.state_size(r.adev.self));
    r.adev.save(r.adev.self, blob.data());
    blob[0] = version;

    // The live machine moves on: IVR bit 0 = 1, and a raster acknowledge.
    pgwrite(&r.board, 0x6805, 0x31);
    pgwrite(&r.board, 0x6800, static_cast<uint8_t>(r.line() + 2));
    r.run(4 * 64);
    ASSERT_EQ(asic_batch_int_ack(&r.adev), 0x36);
    ASSERT_EQ(asic_page_peek(&r.adev, 0x2C0F) & 0x80, 0x80);

    r.adev.load(r.adev.self, blob.data());

    pgwrite(&r.board, 0x6C0F, 0x01);  // enable channel 0 (DCSR recomposed)
    EXPECT_EQ(pgread(&r.board, 0x6C0F) & 0x80, 0)
        << "no raster acknowledge in the blob's machine";
    r.run(300);
    PsgRegs pr{};
    psg_peek(&r.pdev, &pr);
    EXPECT_EQ(pr.reg[8], 0x0F);
    EXPECT_EQ(pr.sel, 0) << "the CPU's PSG selection is the power-up 0, not "
                            "the live machine's 14";
    ASSERT_TRUE(r.dma_int0());
    EXPECT_EQ(asic_batch_int_ack(&r.adev), 0x34);
    EXPECT_FALSE(r.dma_int0()) << "IVR bit 0 = 0 as the blob had it";
  }
}
