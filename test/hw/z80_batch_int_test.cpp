/* z80_batch_int_test.cpp — dual-mode equivalence of the interrupt-acceptance
 * paths (beads-95kn, plan §5). The FUSE corpus never asserts INT/NMI, so the
 * batch engine's acceptance sequence (z80_batch_step's boundary logic +
 * MC::IOACK arithmetic) needs its own oracle: run each scenario on the real
 * per-cycle GA board (ticked quantiser, an interrupt-line device) AND through
 * z80_batch_step on the same program, then require identical T-totals, full
 * architectural state, and memory (the stack pushes).
 *
 * Covered: IM0/IM1/IM2 acceptance, NMI (IFF2 preserved), the EI one-
 * instruction shadow, HALT wake-on-interrupt, and the halted R-refresh
 * cadence (one bump per 4 halted T-states) that z80_batch_halt reproduces in
 * closed form.
 */

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "hw/board.h"
#include "hw/crtc.h"
#include "hw/gate_array.h"
#include "hw/z80.h"
#include "subcycle/machine.h"

namespace {

struct Ram {
  uint8_t cells[0x10000];
};
void iram_tick(void* self, const Bus* in, Bus* out) {
  Ram* ram = static_cast<Ram*>(self);
  if (in->cpu.mreq && in->cpu.wr)
    ram->cells[in->cpu.addr] = in->cpu.data;
  else if (in->cpu.mreq && in->cpu.rd)
    out->cpu.data = ram->cells[in->cpu.addr];
}
void ino_reset(void*) {}
size_t iram_size(const void*) { return sizeof(Ram); }
void iram_save(const void* s, void* b) { std::memcpy(b, s, sizeof(Ram)); }
void iram_load(void* s, const void* b) { std::memcpy(s, b, sizeof(Ram)); }
Device iram_device(Ram* s) {
  return Device{s,         "ram",     iram_tick, ino_reset,
                iram_size, iram_save, iram_load};
}

// Interrupt-line driver: asserts INT and/or NMI as levels from tick 0. The
// data bus is left floating during the acknowledge, so the per-cycle engine
// latches the rest-bus 0xFF — the same vector the batch calls pass explicitly
// (the CPC's floating bus).
struct IntLine {
  bool irq = false;
  bool nmi = false;
};
void int_tick(void* self, const Bus*, Bus* out) {
  IntLine* line = static_cast<IntLine*>(self);
  if (line->irq) out->cpu.irq = true;
  if (line->nmi) out->cpu.nmi = true;
}
size_t int_size(const void*) { return sizeof(IntLine); }
void int_save(const void* s, void* b) { std::memcpy(b, s, sizeof(IntLine)); }
void int_load(void* s, const void* b) { std::memcpy(s, b, sizeof(IntLine)); }
Device int_device(IntLine* line) {
  return Device{line, "int", int_tick, ino_reset, int_size, int_save, int_load};
}

constexpr uint16_t kProg = 0x0100;
constexpr uint16_t kIsland = 0x0200;  // HALT for IM2 vectoring
constexpr uint16_t kStack = 0xFF00;

struct IntCase {
  std::string name;
  std::vector<uint8_t> prog;  // at kProg
  Z80Regs init;
  bool irq = false;  // INT level from tick 0 (per-cycle) / every step (batch)
  bool nmi = false;  // NMI edge at tick 0 (per-cycle) / pre-latched (batch)
};

Z80Regs base_init() {
  Z80Regs s{};
  s.sp = kStack;
  s.pc = kProg;
  return s;
}

void seed_ram(Ram* ram, const IntCase& c) {
  std::memset(ram->cells, 0, sizeof(Ram::cells));
  ram->cells[0x0038] = 0x76;  // IM0/IM1 target
  ram->cells[0x0066] = 0x76;  // NMI target
  ram->cells[kIsland] = 0x76;
  // IM2 vector table for I=0x80, floating-bus vector 0xFF → (0x80FF/0x8100).
  ram->cells[0x80FF] = static_cast<uint8_t>(kIsland & 0xFF);
  ram->cells[0x8100] = static_cast<uint8_t>(kIsland >> 8);
  for (size_t i = 0; i < c.prog.size(); ++i) ram->cells[kProg + i] = c.prog[i];
}

// Per-cycle run on the GA board until halted; -1 on hang.
int64_t run_percycle(const IntCase& c, Z80Regs* out_regs, Ram* ram) {
  seed_ram(ram, c);
  std::vector<uint8_t> zmem(z80_state_size());
  Device zdev = z80_init(zmem.data());
  std::vector<uint8_t> gmem(ga_state_size());
  Device gdev = ga_init(gmem.data());
  IntLine line{c.irq, c.nmi};

  Board board;
  board_init(&board);
  board_add(&board, gdev);
  board_add(&board, iram_device(ram));
  board_add(&board, int_device(&line));
  board_add(&board, zdev);
  board_reset(&board);
  z80_poke(&zdev, &c.init);

  Z80Regs r{};
  for (int tick = 0; tick < 200000; ++tick) {
    board_tick(&board);
    z80_peek(&zdev, &r);
    // Stop only at a PARKED halt — one no asserted interrupt can wake
    // (acceptance clears IFF1, so the scenario-terminating HALT qualifies).
    // A protected mid-scenario HALT (EI shadow) is observable as halted for
    // a tick before the wake; breaking there would skip the wake path under
    // test.
    if (r.halted && !(c.irq && r.iff1 != 0)) {
      *out_regs = r;
      return static_cast<int64_t>(r.tstates);
    }
  }
  return -1;
}

uint8_t bmem_read(void* ctx, uint16_t addr, uint64_t) {
  return static_cast<Ram*>(ctx)->cells[addr];
}
void bmem_write(void* ctx, uint16_t addr, uint8_t val, uint64_t) {
  static_cast<Ram*>(ctx)->cells[addr] = val;
}
uint8_t bio_read(void*, uint16_t, uint64_t) { return 0xFF; }
void bio_write(void*, uint16_t, uint8_t, uint64_t) {}

// Batch run (grid on) until halted; -1 on hang. INT stays asserted across
// steps, mirroring the per-cycle level; the terminating HALT is left alone
// (the per-cycle loop stops at its first halted observation too).
int64_t run_batch(const IntCase& c, Z80Regs* out_regs, Ram* ram) {
  seed_ram(ram, c);
  std::vector<uint8_t> zmem(z80_state_size());
  Device zdev = z80_init(zmem.data());
  z80_poke(&zdev, &c.init);
  if (c.nmi) z80_batch_nmi(&zdev);

  const Z80BatchIO bio{ram, bmem_read, bmem_write, bio_read, bio_write};
  Z80Regs r{};
  for (int steps = 0; steps < 50000; ++steps) {
    z80_batch_step(&zdev, &bio, c.irq ? 1 : 0, /*vector=*/0xFF, /*grid=*/1);
    z80_peek(&zdev, &r);
    // Same parked-halt condition as the per-cycle loop: a protected HALT
    // (IFF1 still set, INT asserted) is stepped THROUGH — the next
    // z80_batch_step wakes and accepts, which is the path under test.
    if (r.halted && !(c.irq && r.iff1 != 0)) {
      *out_regs = r;
      return static_cast<int64_t>(r.tstates);
    }
  }
  return -1;
}

std::string diff_regs(const Z80Regs& a, const Z80Regs& b) {
  std::string d;
  auto cmp = [&](const char* n, uint64_t g, uint64_t e) {
    if (g != e) {
      char buf[64];
      std::snprintf(buf, sizeof buf, " %s=%llX!=%llX", n, (unsigned long long)g,
                    (unsigned long long)e);
      d += buf;
    }
  };
  cmp("AF", a.af, b.af);
  cmp("BC", a.bc, b.bc);
  cmp("DE", a.de, b.de);
  cmp("HL", a.hl, b.hl);
  cmp("SP", a.sp, b.sp);
  cmp("PC", a.pc, b.pc);
  cmp("WZ", a.wz, b.wz);
  cmp("I", a.i, b.i);
  cmp("R", a.r, b.r);
  cmp("IM", a.im, b.im);
  cmp("IFF1", a.iff1, b.iff1);
  cmp("IFF2", a.iff2, b.iff2);
  cmp("HALT", a.halted, b.halted);
  cmp("T", a.tstates, b.tstates);
  cmp("IC", a.instr_count, b.instr_count);
  return d;
}

void run_dual(const IntCase& c) {
  auto ram_pc = std::make_unique<Ram>();
  auto ram_b = std::make_unique<Ram>();
  Z80Regs regs_pc{}, regs_b{};
  const int64_t t_pc = run_percycle(c, &regs_pc, ram_pc.get());
  ASSERT_GE(t_pc, 0) << c.name << ": per-cycle never halted";
  const int64_t t_b = run_batch(c, &regs_b, ram_b.get());
  ASSERT_GE(t_b, 0) << c.name << ": batch never halted";
  EXPECT_EQ(t_b, t_pc) << c.name << ": T-total diverges";
  EXPECT_EQ(diff_regs(regs_b, regs_pc), "") << c.name << ": state diverges";
  EXPECT_EQ(std::memcmp(ram_b->cells, ram_pc->cells, sizeof(Ram::cells)), 0)
      << c.name << ": memory (stack pushes) diverges";
}

}  // namespace

// IM1: interrupts enabled at poke, INT asserted from tick 0 — accepted at the
// very first instruction boundary, before anything at kProg runs. 13T ack +
// grid alignment, RST-style vector to 0x38.
TEST(Z80BatchInt, IM1ImmediateAccept) {
  IntCase c;
  c.name = "IM1 immediate";
  c.prog = {0x00, 0x76};  // never reached
  c.init = base_init();
  c.init.im = 1;
  c.init.iff1 = c.init.iff2 = 1;
  c.irq = true;
  run_dual(c);
}

// IM0: the floating-bus 0xFF is executed as RST 38 — same target, distinct
// acceptance arm (int_vec & 0x38).
TEST(Z80BatchInt, IM0FloatingBusRst38) {
  IntCase c;
  c.name = "IM0 immediate";
  c.prog = {0x00, 0x76};
  c.init = base_init();
  c.init.im = 0;
  c.init.iff1 = c.init.iff2 = 1;
  c.irq = true;
  run_dual(c);
}

// IM2: vector through (I<<8 | 0xFF) → the kIsland HALT. Exercises the two
// extra table reads of the 19T sequence.
TEST(Z80BatchInt, IM2VectorTable) {
  IntCase c;
  c.name = "IM2 vector";
  c.prog = {0x00, 0x76};
  c.init = base_init();
  c.init.im = 2;
  c.init.i = 0x80;
  c.init.iff1 = c.init.iff2 = 1;
  c.irq = true;
  run_dual(c);
}

// NMI: edge latched before the first boundary; IFF1 cleared, IFF2 PRESERVED;
// 11T ack to 0x0066.
TEST(Z80BatchInt, NmiPreservesIff2) {
  IntCase c;
  c.name = "NMI";
  c.prog = {0x00, 0x76};
  c.init = base_init();
  c.init.im = 1;
  c.init.iff1 = c.init.iff2 = 1;  // IFF2 must survive as 1
  c.nmi = true;
  run_dual(c);
}

// An INT accepted right after LD A,I or LD A,R leaves P/V = 0 on an NMOS Z80,
// although IFF2 was 1; with an instruction in between, or no INT, it reads 1.
TEST(Z80BatchInt, IntRightAfterLdAIClearsParity) {
  for (const uint8_t op : {0x57, 0x5F}) {
    for (const bool irq : {false, true}) {
      for (const bool gap : {false, true}) {
        IntCase c;
        c.name = "LD A,I/R";
        c.prog = {0xFB, 0xED, op, 0x76};  // EI; LD A,I or R; HALT
        // LD; EI; NOP; HALT: the INT comes two instructions later
        if (gap) c.prog = {0xED, op, 0xFB, 0x00, 0x76};
        c.init = base_init();
        c.init.im = 1;
        c.init.i = 0x3F;
        c.init.iff2 = 1;
        c.irq = irq;
        run_dual(c);
        Z80Regs r{};
        auto ram = std::make_unique<Ram>();
        ASSERT_GE(run_batch(c, &r, ram.get()), 0);
        EXPECT_EQ((r.af & 0x04) != 0, !irq || gap)
            << "op " << +op << " irq " << irq << " gap " << gap;
      }
    }
  }
}

// EI shadow: interrupts start disabled; EI enables them but shields exactly
// one following instruction (INC A) before the acceptance.
TEST(Z80BatchInt, EiDelayShadowsOneInstruction) {
  IntCase c;
  c.name = "EI shadow";
  c.prog = {0xFB, 0x3C, 0x76};  // EI; INC A; HALT (HALT never fetched)
  c.init = base_init();
  c.init.im = 1;
  c.irq = true;  // pending the whole time; accepted only after INC A
  run_dual(c);
}

// The acknowledge is an IORQ cycle with Tw of its own, not a memory cycle held
// to the µs grid: after an instruction that ends 1 or 2 T-states past the grid
// it starts there, and the interrupt is served 1 µs sooner (a GX4000; the
// instruction alone is not shorter). After one that ends 3 T-states past it,
// or on it, nothing is gained.
TEST(Z80BatchInt, AcceptAfterInternalTStates) {
  struct Op {
    const char* name;
    std::vector<uint8_t> code;
    int us;  // of the instruction before an interrupt
  };
  // EI; op; then the acceptance and the HALT at 0x38.
  const auto total = [](const Op& op) {
    IntCase c;
    c.name = op.name;
    c.prog = {0xFB};
    c.prog.insert(c.prog.end(), op.code.begin(), op.code.end());
    c.prog.push_back(0x76);
    c.init = base_init();
    c.init.im = 1;
    c.irq = true;
    run_dual(c);
    Z80Regs r{};
    auto ram = std::make_unique<Ram>();
    return run_batch(c, &r, ram.get());
  };
  const int64_t nop = total({"NOP", {0x00}, 1});
  for (const Op& op : {Op{"EX (SP),HL", {0xE3}, 5}, Op{"INC HL", {0x23}, 1},
                       Op{"LD SP,HL", {0xF9}, 1}, Op{"ADD HL,DE", {0x19}, 3},
                       Op{"PUSH HL", {0xE5}, 4}, Op{"INC (HL)", {0x34}, 3}})
    EXPECT_EQ(total(op) - nop, 4 * (op.us - 1)) << op.name;
}

// Change INT exactly between an instruction's last T-state and the next
// M1. Check both edges on a grid boundary (NOP) and off it (INC HL).
// The Fast entry poll and a save/load must preserve the sampled level too.
TEST(Z80BatchInt, LastClockDecidesEvenIfIntChangesBeforeM1) {
  for (bool aligned : {false, true}) {
    for (bool pulse : {false, true}) {
      SCOPED_TRACE(::testing::Message()
                   << "aligned " << aligned << " pulse " << pulse);
      std::vector<uint8_t> mem(z80_state_size());
      Device cpu = z80_init(mem.data());
      Z80Regs regs{};
      regs.iff1 = 1;
      regs.im = 1;
      regs.sp = kStack;
      z80_poke(&cpu, &regs);
      Bus in = bus_resting();
      in.clk.cpu = true;
      in.cpu.data = aligned ? 0x00 : 0x23;  // NOP or INC HL
      const int end = aligned ? 4 : 6;
      for (int t = 0; t < end; ++t) {
        in.clk.phase = static_cast<uint8_t>(4 * (t & 3));
        in.cpu.irq = pulse && t == end - 1;
        Bus out = bus_resting();
        cpu.tick(cpu.self, &in, &out);
      }
      ASSERT_TRUE(z80_batch_ready(&cpu));
      std::vector<uint8_t> saved(cpu.state_size(cpu.self));
      cpu.save(cpu.self, saved.data());
      cpu.reset(cpu.self);
      cpu.load(cpu.self, saved.data());
      EXPECT_EQ(z80_batch_will_accept(&cpu, !pulse), pulse);
      in.cpu.irq = !pulse;
      for (int t = end; t <= (pulse ? end : ((end + 3) & ~3)); ++t) {
        in.clk.phase = static_cast<uint8_t>(4 * (t & 3));
        Bus out = bus_resting();
        cpu.tick(cpu.self, &in, &out);
      }
      z80_peek(&cpu, &regs);
      EXPECT_EQ(regs.iff1, pulse ? 0 : 1);
      EXPECT_EQ(regs.pc, pulse ? 1 : 2);

      // Switch to the instruction engine at the same boundary. Its
      // firmware hook poll and the executed instruction must agree.
      cpu.load(cpu.self, saved.data());
      auto ram = std::make_unique<Ram>();
      const Z80BatchIO io{ram.get(), bmem_read, bmem_write, bio_read,
                          bio_write};
      ASSERT_GT(z80_batch_step(&cpu, &io, !pulse, 0xFF, 1), 0u);
      z80_peek(&cpu, &regs);
      EXPECT_EQ(regs.pc, pulse ? 0x38 : 2);

      // A v1 snapshot carried padding here. Ignore either saved level
      // and use the incoming pin until the first instruction completes.
      ASSERT_EQ(saved[0], 3);
      saved[0] = 1;
      cpu.load(cpu.self, saved.data());
      EXPECT_FALSE(z80_batch_will_accept(&cpu, 0));
      EXPECT_TRUE(z80_batch_will_accept(&cpu, 1));
      z80_batch_release_bus(&cpu, pulse);
      EXPECT_EQ(z80_batch_will_accept(&cpu, !pulse), pulse);
    }
  }
}

// EI followed by EX (SP),HL ends after 25 T-states. Its last T-state
// samples INT at T=24. Make the first HSYNC fall on either side of that
// sample. The stacked PC tells whether INC A ran before the interrupt.
TEST(Z80BatchInt, IrqOnEitherSideOfTheLastTState) {
  std::vector<uint8_t> rom(0x8000, 0);
  rom[0] = 0xFB;  // EI
  rom[1] = 0xE3;  // EX (SP),HL
  rom[2] = 0x3C;  // INC A
  rom[3] = 0x76;  // HALT
  rom[0x38] = 0x76;
  using Tier = subcycle::Machine::RunTier;
  for (const auto tier :
       {Tier::Faithful, Tier::Soldered, Tier::Wake, Tier::Fast}) {
    SCOPED_TRACE(static_cast<int>(tier));
    for (const uint8_t hsync : {4, 5}) {
      SCOPED_TRACE(static_cast<int>(hsync));
      subcycle::Machine m;
      ASSERT_TRUE(m.build(rom.data(), rom.size()));
      m.set_run_tier(tier);
      ASSERT_EQ(m.effective_run_tier(), tier);
      const uint8_t regs[] = {63, 40, hsync, 0x81, 38, 0, 25, 30, 0, 7};
      for (uint8_t i = 0; i < 10; ++i) crtc_poke_reg(m.crtc(), i, regs[i]);
      ga_poke_counters(m.gate_array(), 0, 51, 0);
      Z80Regs cpu{};
      cpu.im = 1;
      cpu.sp = 0xA000;
      z80_poke(m.z80(), &cpu);
      m.run_frame();
      cpu = m.regs();
      ASSERT_TRUE(cpu.halted);
      ASSERT_EQ(cpu.pc, 0x38);
      ASSERT_EQ(cpu.sp, 0x9FFE);
      EXPECT_EQ(m.peek_mem(cpu.sp), hsync == 4 ? 2 : 3);
      EXPECT_EQ(m.peek_mem(cpu.sp + 1), 0);
      EXPECT_EQ(cpu.af >> 8, hsync == 4 ? 0 : 1);
      if (tier == Tier::Fast) EXPECT_GT(m.fast_frames_run(), 0u);
    }
  }
}

// HALT wake: EI's shadow lets the HALT execute despite the asserted INT; the
// halted CPU then wakes at the next boundary and vectors out — the wake tick
// IS the acceptance M1 T1 (no extra T-state), in both engines. The scenario
// ends halted at 0x38's HALT.
TEST(Z80BatchInt, HaltWakeOnInterrupt) {
  IntCase c;
  c.name = "HALT wake";
  c.prog = {0xFB, 0x76};  // EI; HALT
  c.init = base_init();
  c.init.im = 1;
  c.irq = true;
  run_dual(c);
}

// A debugger that moves PC while the CPU is halted runs from the new address,
// with interrupts off as well as on; an edit that leaves PC alone does not
// wake it.
TEST(Z80BatchInt, NewPcEndsHalt) {
  for (const bool ei : {false, true}) {
    for (const bool per_cycle : {false, true}) {
      SCOPED_TRACE(::testing::Message() << "ei " << ei << " cyc " << per_cycle);
      auto ram = std::make_unique<Ram>();
      ram->cells[kProg] = 0x76;
      ram->cells[kIsland] = 0x3C;  // INC A
      ram->cells[kIsland + 1] = 0x76;
      ram->cells[0x38] = 0xFB;  // EI; RET
      ram->cells[0x39] = 0xC9;
      std::vector<uint8_t> zmem(z80_state_size());
      Device cpu = z80_init(zmem.data());
      Z80Regs r = base_init();
      r.im = 1;
      r.iff1 = r.iff2 = ei ? 1 : 0;
      z80_poke(&cpu, &r);
      const Z80BatchIO io{ram.get(), bmem_read, bmem_write, bio_read,
                          bio_write};
      z80_batch_step(&cpu, &io, 0, 0xFF, 1);
      z80_peek(&cpu, &r);
      ASSERT_EQ(r.halted, 1);
      r.bc = 0x1234;
      z80_poke_regfile(&cpu, &r);
      EXPECT_EQ(z80_batch_halted(&cpu), 1) << "PC unchanged: still halted";
      r.pc = kIsland;
      z80_poke_regfile(&cpu, &r);
      EXPECT_EQ(z80_batch_halted(&cpu), 0);
      if (per_cycle) {
        std::vector<uint8_t> gmem(ga_state_size());
        IntLine line{ei, false};
        Board board;
        board_init(&board);
        board_add(&board, ga_init(gmem.data()));
        board_add(&board, iram_device(ram.get()));
        board_add(&board, int_device(&line));
        board_add(&board, cpu);
        for (int i = 0; i < 16; ++i) board_tick(&board);
        line.irq = false;
        for (int i = 0; i < 1000; ++i) board_tick(&board);
      } else {
        z80_batch_step(&cpu, &io, ei ? 1 : 0, 0xFF, 1);
        for (int i = 0; i < 8; ++i) z80_batch_step(&cpu, &io, 0, 0xFF, 1);
      }
      z80_peek(&cpu, &r);
      EXPECT_EQ(r.pc, kIsland + 1);
      EXPECT_EQ(r.af >> 8, 1) << "the first instruction ran, once";
    }
  }
}

// A chain too long for one batch step holds off both interrupts until its
// instruction has run.
TEST(Z80BatchInt, ALongPrefixChainHoldsInterruptsOff) {
  constexpr int kChain = 20;
  for (const bool nmi : {false, true}) {
    SCOPED_TRACE(nmi);
    auto ram = std::make_unique<Ram>();
    std::fill_n(&ram->cells[kProg], kChain, uint8_t{0xDD});
    ram->cells[kProg + kChain] = 0x23;  // INC IX
    std::vector<uint8_t> zmem(z80_state_size());
    Device cpu = z80_init(zmem.data());
    Z80Regs r = base_init();
    r.im = 1;
    r.iff1 = r.iff2 = 1;
    z80_poke(&cpu, &r);
    const uint16_t ix = r.ix;
    const Z80BatchIO io{ram.get(), bmem_read, bmem_write, bio_read, bio_write};
    z80_batch_step(&cpu, &io, 0, 0xFF, 1);
    ASSERT_FALSE(z80_batch_ready(&cpu));
    if (nmi) z80_batch_nmi(&cpu);
    const int irq = nmi ? 0 : 1;
    for (int i = 0; i < kChain && !z80_batch_ready(&cpu); ++i) {
      EXPECT_FALSE(z80_batch_will_accept(&cpu, irq));
      z80_batch_step(&cpu, &io, irq, 0xFF, 1);
    }
    z80_peek(&cpu, &r);
    EXPECT_EQ(r.pc, kProg + kChain + 1);
    EXPECT_EQ(r.ix, static_cast<uint16_t>(ix + 1));
    EXPECT_TRUE(z80_batch_will_accept(&cpu, irq));
    z80_batch_step(&cpu, &io, irq, 0xFF, 1);
    z80_peek(&cpu, &r);
    EXPECT_EQ(r.pc, nmi ? 0x66 : 0x38);
  }
}

// Between a DD/FD prefix and its opcode no instruction has finished: a debugger
// edit of PC there would run the new address's first opcode with the prefix.
TEST(Z80BatchInt, APrefixAloneIsNoInstructionBoundary) {
  for (const uint8_t prefix : {0xDD, 0xFD}) {
    SCOPED_TRACE(static_cast<int>(prefix));
    auto ram = std::make_unique<Ram>();
    ram->cells[kProg] = prefix;
    ram->cells[kProg + 1] = 0x23;  // INC IX / INC IY
    const auto init = base_init();
    std::vector<uint8_t> zmem(z80_state_size());
    Device cpu = z80_init(zmem.data());
    Board board;
    board_init(&board);
    board_add(&board, iram_device(ram.get()));
    board_add(&board, cpu);
    board_reset(&board);
    z80_poke(&cpu, &init);
    EXPECT_EQ(z80_at_instruction_boundary(&cpu), 1);
    Z80Regs r{};
    bool between = false;
    for (int i = 0; i < 100 && r.instr_count == 0; ++i) {
      board.bus.clk.cpu = true;
      board_tick(&board);
      z80_peek(&cpu, &r);
      if (r.instr_count == 0 && r.pc == kProg + 1) {
        between = true;
        EXPECT_EQ(z80_at_instruction_boundary(&cpu), 0);
      }
    }
    EXPECT_TRUE(between);
    EXPECT_EQ(z80_at_instruction_boundary(&cpu), 1);
  }
}

// Halted time: with no interrupt ever arriving, the per-cycle engine burns
// T-states in place, bumping R once per 4 (the halt_t cadence).
// An earlier bus grant can leave the CPU timestamp off the board grid.
// A maskable acknowledge stretches to the same /WAIT release as an I/O.
TEST(Z80BatchInt, AcknowledgeUsesTheBoardGridAfterBusGrant) {
  for (uint64_t origin = 0; origin < 4; ++origin) {
    SCOPED_TRACE(origin);
    auto ram = std::make_unique<Ram>();
    ram->cells[kProg] = 0x00;  // NOP
    auto init = base_init();
    init.im = 1;
    init.iff1 = init.iff2 = 1;
    std::vector<uint8_t> zmem(z80_state_size());
    Device cpu = z80_init(zmem.data());
    z80_poke(&cpu, &init);
    const Z80BatchIO io{ram.get(), bmem_read, bmem_write, bio_read,
                        bio_write, nullptr,   origin};
    z80_batch_step(&cpu, &io, 0, 0xFF, 1);
    ASSERT_EQ(z80_batch_tstates(&cpu), origin + 4);
    // 1T for acceptance, a 6T acknowledge plus 2T wait, then aligned
    // stack writes at relative T=16 and T=20.
    z80_batch_step(&cpu, &io, 1, 0xFF, 1);
    EXPECT_EQ(z80_batch_pc(&cpu), 0x38);
    EXPECT_EQ(z80_batch_tstates(&cpu), origin + 23);
  }
}

// z80_batch_halt must reproduce the same R and tstates in closed form,
// including a cadence remainder (target deliberately not a multiple of 4).
TEST(Z80BatchInt, HaltedRefreshCadence) {
  IntCase c;
  c.name = "halted cadence";
  c.prog = {0x76};
  c.init = base_init();

  // Per-cycle: run the GA board for a while, then read tstates as the target.
  auto ram_pc = std::make_unique<Ram>();
  seed_ram(ram_pc.get(), c);
  std::vector<uint8_t> zmem(z80_state_size());
  Device zdev = z80_init(zmem.data());
  std::vector<uint8_t> gmem(ga_state_size());
  Device gdev = ga_init(gmem.data());
  Board board;
  board_init(&board);
  board_add(&board, gdev);
  board_add(&board, iram_device(ram_pc.get()));
  board_add(&board, zdev);
  board_reset(&board);
  z80_poke(&zdev, &c.init);
  for (int tick = 0; tick < 4001; ++tick) board_tick(&board);
  Z80Regs regs_pc{};
  z80_peek(&zdev, &regs_pc);
  ASSERT_TRUE(regs_pc.halted);
  ASSERT_GT(regs_pc.tstates, 8u);  // sanity: well past the HALT fetch

  // Batch: execute the HALT, then burn exactly to the same target.
  auto ram_b = std::make_unique<Ram>();
  seed_ram(ram_b.get(), c);
  std::vector<uint8_t> zmem_b(z80_state_size());
  Device zdev_b = z80_init(zmem_b.data());
  z80_poke(&zdev_b, &c.init);
  const Z80BatchIO bio{ram_b.get(), bmem_read, bmem_write, bio_read, bio_write};
  z80_batch_step(&zdev_b, &bio, 0, 0xFF, 1);  // the HALT instruction
  Z80Regs regs_b{};
  z80_peek(&zdev_b, &regs_b);
  ASSERT_TRUE(regs_b.halted);
  ASSERT_LT(regs_b.tstates, regs_pc.tstates);
  EXPECT_EQ(z80_batch_step(&zdev_b, &bio, 0, 0xFF, 1), 0u)
      << "halted with no interrupt must consume nothing";
  z80_batch_halt(&zdev_b,
                 static_cast<uint32_t>(regs_pc.tstates - regs_b.tstates));
  z80_peek(&zdev_b, &regs_b);
  EXPECT_EQ(diff_regs(regs_b, regs_pc), "") << c.name << ": state diverges";
}
