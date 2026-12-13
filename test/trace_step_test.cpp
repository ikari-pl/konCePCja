// Unit tests for the pure parts of the IPC step-trace (`trace <n>`):
// trace_interrupt_marker() on synthetic before/after register snapshots, and
// format_trace()'s reply header and line format.

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "trace_step_testable.h"

namespace {

// 64K of RAM the marker reads the pushed return address from.
struct FakeRam {
  std::array<uint8_t, 0x10000> bytes{};
  int peeks = 0;
  void push_word(uint16_t sp, uint16_t value) {
    bytes[sp] = static_cast<uint8_t>(value & 0xFF);
    bytes[static_cast<uint16_t>(sp + 1)] = static_cast<uint8_t>(value >> 8);
  }
  auto reader() {
    return [this](uint16_t addr) {
      ++peeks;
      return bytes[addr];
    };
  }
};

// A running CPU at `pc` with interrupts enabled, SP=&C000, mode `im`.
Z80Regs running_at(uint16_t pc, uint8_t im) {
  Z80Regs r{};
  r.pc = pc;
  r.sp = 0xC000;
  r.iff1 = 1;
  r.iff2 = 1;
  r.im = im;
  return r;
}

// The registers right after a maskable acceptance: return address pushed,
// both IFFs cleared, PC at `handler`.
Z80Regs accepted(const Z80Regs& before, uint16_t handler) {
  Z80Regs a = before;
  a.sp = static_cast<uint16_t>(before.sp - 2);
  a.pc = handler;
  a.iff1 = 0;
  a.iff2 = 0;
  a.halted = 0;
  return a;
}

const char* marker(const Z80Regs& before, const Z80Regs& after, FakeRam& ram) {
  return trace_interrupt_marker(before, after, ram.reader());
}

TEST(TraceInterruptMarker, Im1EntryIsMarked) {
  FakeRam ram;
  Z80Regs const before = running_at(0x6000, 1);
  Z80Regs const after = accepted(before, 0x0038);
  ram.push_word(after.sp, 0x6000);
  EXPECT_STREQ(marker(before, after, ram), "<INT IM1>");
}

TEST(TraceInterruptMarker, Im2EntryIsMarked) {
  FakeRam ram;
  Z80Regs const before = running_at(0x6000, 2);
  Z80Regs const after = accepted(before, 0x9A00);  // via the I:vector table
  ram.push_word(after.sp, 0x6000);
  EXPECT_STREQ(marker(before, after, ram), "<INT IM2>");
}

TEST(TraceInterruptMarker, Im0EntryIsMarked) {
  FakeRam ram;
  Z80Regs const before = running_at(0x6000, 0);
  Z80Regs const after = accepted(before, 0x0038);  // RST 38h off the bus
  ram.push_word(after.sp, 0x6000);
  EXPECT_STREQ(marker(before, after, ram), "<INT IM0>");
}

// A halted CPU sits AT its HALT; acceptance pushes the address past it.
TEST(TraceInterruptMarker, AcceptanceFromHaltResumesPastTheHalt) {
  FakeRam ram;
  Z80Regs before = running_at(0x6005, 1);
  before.halted = 1;
  Z80Regs const after = accepted(before, 0x0038);
  ram.push_word(after.sp, 0x6006);
  EXPECT_STREQ(marker(before, after, ram), "<INT IM1>");

  // The HALT's own address is not the return address of a halted CPU.
  ram.push_word(after.sp, 0x6005);
  EXPECT_EQ(marker(before, after, ram), nullptr);
}

// An NMI goes to &0066 and keeps IFF2 (the pre-NMI IFF1) for RETN.
TEST(TraceInterruptMarker, NmiIsMarked) {
  FakeRam ram;
  Z80Regs const before = running_at(0x6000, 1);
  Z80Regs after = before;
  after.sp = static_cast<uint16_t>(before.sp - 2);
  after.pc = 0x0066;
  after.iff1 = 0;
  after.iff2 = 1;
  ram.push_word(after.sp, 0x6000);
  EXPECT_STREQ(marker(before, after, ram), "<NMI>");

  // With interrupts off, an NMI is still an NMI.
  Z80Regs di_before = before;
  di_before.iff1 = 0;
  di_before.iff2 = 0;
  Z80Regs di_after = after;
  di_after.iff2 = 0;
  EXPECT_STREQ(marker(di_before, di_after, ram), "<NMI>");
}

// PUSH HL with HL equal to its own address pushes exactly the PC the step
// started at, but leaves the IFFs alone and PC one byte on.
TEST(TraceInterruptMarker, PushOfTheSameAddressIsNotMarked) {
  FakeRam ram;
  Z80Regs const before = running_at(0x6000, 1);
  Z80Regs after = before;
  after.sp = static_cast<uint16_t>(before.sp - 2);
  after.pc = 0x6001;
  after.hl = 0x6000;
  ram.push_word(after.sp, 0x6000);
  EXPECT_EQ(marker(before, after, ram), nullptr);

  // Same with interrupts disabled throughout.
  Z80Regs di_before = before;
  di_before.iff1 = 0;
  di_before.iff2 = 0;
  Z80Regs di_after = after;
  di_after.iff1 = 0;
  di_after.iff2 = 0;
  EXPECT_EQ(marker(di_before, di_after, ram), nullptr);
}

// CALL &0038 at &6000 pushes &6003, not the address of the CALL.
TEST(TraceInterruptMarker, CallIsNotMarked) {
  FakeRam ram;
  Z80Regs const before = running_at(0x6000, 1);
  Z80Regs after = before;
  after.sp = static_cast<uint16_t>(before.sp - 2);
  after.pc = 0x0038;
  ram.push_word(after.sp, 0x6003);
  EXPECT_EQ(marker(before, after, ram), nullptr);
}

// RST 38h executed as an instruction lands where an IM1 interrupt would, but
// pushes the address after it and leaves the IFFs as they were.
TEST(TraceInterruptMarker, RstInstructionIsNotMarked) {
  FakeRam ram;
  for (uint8_t const iff : {0, 1}) {
    Z80Regs before = running_at(0x6000, 1);
    before.iff1 = iff;
    before.iff2 = iff;
    Z80Regs after = before;
    after.sp = static_cast<uint16_t>(before.sp - 2);
    after.pc = 0x0038;
    ram.push_word(after.sp, 0x6001);
    EXPECT_EQ(marker(before, after, ram), nullptr) << "iff=" << +iff;
  }
}

// Only a step that dropped SP by exactly 2 reads memory at all.
TEST(TraceInterruptMarker, NoStackDropReadsNothing) {
  FakeRam ram;
  Z80Regs const before = running_at(0x6000, 1);
  Z80Regs after = before;
  after.pc = 0x6001;
  EXPECT_EQ(marker(before, after, ram), nullptr);
  after.sp = static_cast<uint16_t>(before.sp + 2);  // POP
  EXPECT_EQ(marker(before, after, ram), nullptr);
  EXPECT_EQ(ram.peeks, 0);
}

TraceRec sample_rec() {
  TraceRec r{};
  r.pc = 0x6006;
  r.bytes[0] = 0xD5;
  r.nbytes = 1;
  r.mnemonic = "push de";
  r.sp = 0xBFFE;
  r.sp_delta = -2;
  r.a = 0x11;
  r.f = 0x44;
  r.bc = 0x0102;
  r.de = 0x0304;
  r.hl = 0x1234;
  r.ix = 0xABCD;
  r.iy = 0xEF01;
  std::strcpy(r.banks[0], "ROMlo");
  std::strcpy(r.banks[1], "RAM1");
  std::strcpy(r.banks[2], "RAM2");
  std::strcpy(r.banks[3], "ROM7");
  return r;
}

TEST(FormatTrace, HeaderCountsTheLines) {
  EXPECT_EQ(format_trace({}, false), "OK count=0\n");
  std::string const out = format_trace({sample_rec(), sample_rec()}, false);
  EXPECT_EQ(out.rfind("OK count=2\n", 0), 0U) << out;
  EXPECT_EQ(out.find("truncated"), std::string::npos) << out;
}

// The wall-clock budget ran out: the header says so, and the lines traced so
// far still follow it.
TEST(FormatTrace, TruncatedHeaderKeepsTheLinesTraced) {
  EXPECT_EQ(format_trace({}, true), "OK count=0 truncated=1\n");
  std::string const out = format_trace({sample_rec()}, true);
  EXPECT_EQ(out.rfind("OK count=1 truncated=1\n", 0), 0U) << out;
  EXPECT_NE(out.find("  6006: D5 "), std::string::npos) << out;
}

TEST(FormatTrace, LineCarriesRegistersSpDeltaAndBanks) {
  std::string const out = format_trace({sample_rec()}, false);
  EXPECT_EQ(out,
            "OK count=1\n"
            "  6006: D5            push de              SP=BFFE (-2) A=11 "
            "F=44 BC=0102 DE=0304 HL=1234 IX=ABCD IY=EF01 "
            "banks[ROMlo,RAM1,RAM2,ROM7]\n");

  // No delta, no note; an interrupt line has no bytes.
  TraceRec r = sample_rec();
  r.sp_delta = 0;
  r.nbytes = 0;
  r.mnemonic = "<INT IM1>";
  std::string const irq = format_trace({r}, false);
  EXPECT_NE(irq.find("  6006:               <INT IM1>            SP=BFFE A=11"),
            std::string::npos)
      << irq;
}

}  // namespace
