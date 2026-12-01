// trace_step_testable.h - the pure parts of the IPC step-trace (`trace <n>`):
// the interrupt-entry classifier and the reply formatter. No lease, no
// machine: koncepcja_ipc_server.cpp feeds them, test/trace_step_test.cpp
// feeds them synthetic register snapshots.

#pragma once

#include <cstdint>
#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

#include "hw/z80.h"

// The step that just retired was an interrupt entry, not the instruction at
// PC: the return address pushed is the PC the step started at (an executed
// CALL/RST/PUSH pushes something else), and a maskable acceptance clears both
// IFFs where an NMI keeps IFF2 and goes to &0066. nullptr when it was an
// ordinary instruction. `peek(addr)` returns the RAM byte at addr; it is only
// called when SP dropped by exactly 2.
template <typename PeekByte>
const char* trace_interrupt_marker(const Z80Regs& before, const Z80Regs& after,
                                   PeekByte peek) {
  if (static_cast<uint16_t>(before.sp - after.sp) != 2) return nullptr;
  auto const pushed = static_cast<uint16_t>(
      peek(after.sp) | (peek(static_cast<uint16_t>(after.sp + 1)) << 8));
  // A halted CPU sits AT its HALT; acceptance resumes past it.
  auto const resume =
      static_cast<uint16_t>(before.pc + (before.halted ? 1 : 0));
  if (pushed != resume) return nullptr;
  if (before.iff1 && !after.iff1 && !after.iff2) {
    if (after.im == 2) return "<INT IM2>";
    return after.im == 1 ? "<INT IM1>" : "<INT IM0>";
  }
  if (after.pc == 0x0066 && !after.iff1) return "<NMI>";
  return nullptr;
}

// One retired step, copied under the pause lease and formatted after it.
struct TraceRec {
  uint16_t pc;
  uint8_t bytes[4];
  uint8_t nbytes;
  std::string mnemonic;
  uint16_t sp;
  int16_t sp_delta;
  uint8_t a, f;
  uint16_t bc, de, hl, ix, iy;
  char banks[4][8];
};

// The `trace <n>` reply: `OK count=N[ truncated=1]`, then one line per record.
inline std::string format_trace(const std::vector<TraceRec>& recs,
                                bool truncated) {
  std::ostringstream resp;
  resp << "OK count=" << recs.size();
  if (truncated) resp << " truncated=1";
  resp << "\n";
  for (TraceRec const& r : recs) {
    char bytes[16] = "";
    for (int j = 0; j < r.nbytes; j++) {
      std::snprintf(bytes + (j * 3), sizeof(bytes) - (j * 3), "%02X ",
                    r.bytes[j]);
    }
    char sp_note[16] = "";
    if (r.sp_delta != 0)
      std::snprintf(sp_note, sizeof(sp_note), " (%+d)", r.sp_delta);
    char buf[320];
    std::snprintf(buf, sizeof(buf),
                  "  %04X: %-14s%-20s SP=%04X%s A=%02X F=%02X BC=%04X "
                  "DE=%04X HL=%04X IX=%04X IY=%04X banks[%s,%s,%s,%s]\n",
                  static_cast<unsigned>(r.pc), bytes, r.mnemonic.c_str(),
                  static_cast<unsigned>(r.sp), sp_note,
                  static_cast<unsigned>(r.a), static_cast<unsigned>(r.f),
                  static_cast<unsigned>(r.bc), static_cast<unsigned>(r.de),
                  static_cast<unsigned>(r.hl), static_cast<unsigned>(r.ix),
                  static_cast<unsigned>(r.iy), r.banks[0], r.banks[1],
                  r.banks[2], r.banks[3]);
    resp << buf;
  }
  return resp.str();
}
