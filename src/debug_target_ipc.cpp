// The frontend's text IPC `remote dbg ...` (beads-3sp.6, decision D-F): what
// the DevTools windows read and do in a --connect frontend, for scripts and
// tests. Reads go through the windows' cache; edits and steps through the
// target's own entry points, the ones the windows' buttons call.

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "debug_target_remote.h"

namespace remote {

namespace {

constexpr int kIpcWaitMs = 8000;
// The limits of the reads (docs/ipc-protocol.md).
constexpr unsigned long kMaxMemLen = 0x10000;
constexpr unsigned long kMaxDisasmCount = 256;

// A number in the text IPC's spellings: decimal, or hex with 0x, $, & or #.
std::optional<unsigned long> parse_ipc_number(const std::string& text) {
  std::string digits = text;
  int base = 10;
  if (digits.rfind("0x", 0) == 0 || digits.rfind("0X", 0) == 0) {
    digits = digits.substr(2);
    base = 16;
  } else if (!digits.empty() &&
             (digits[0] == '$' || digits[0] == '&' || digits[0] == '#')) {
    digits = digits.substr(1);
    base = 16;
  }
  if (digits.empty()) return std::nullopt;
  try {
    std::size_t used = 0;
    unsigned long const value = std::stoul(digits, &used, base);
    if (used != digits.size()) return std::nullopt;
    return value;
  } catch (const std::invalid_argument&) {
    return std::nullopt;
  } catch (const std::out_of_range&) {
    return std::nullopt;
  }
}

std::string hex_bytes(const DebugSnapshot& snap, dbg::View view,
                      std::uint16_t addr, std::uint32_t len) {
  std::string out;
  out.reserve(std::size_t{len} * 2);
  for (std::uint32_t i = 0; i < len; ++i) {
    char buf[4];
    std::snprintf(buf, sizeof(buf), "%02X",
                  snap.at(view, static_cast<std::uint16_t>(addr + i)));
    out += buf;
  }
  return out;
}

const char* anchor_name(dbg::Anchor anchor) {
  switch (anchor) {
    case dbg::Anchor::kPc:
      return "pc";
    case dbg::Anchor::kSp:
      return "sp";
    case dbg::Anchor::kAbsolute:
      break;
  }
  return "abs";
}

// The 16-bit register `name` of a register file, or null.
word* reg16(t_z80regs& z, const std::string& name) {
  struct Named {
    const char* name;
    reg_pair t_z80regs::* pair;
  };
  static const Named kPairs[] = {
      {"AF", &t_z80regs::AF},   {"BC", &t_z80regs::BC},
      {"DE", &t_z80regs::DE},   {"HL", &t_z80regs::HL},
      {"IX", &t_z80regs::IX},   {"IY", &t_z80regs::IY},
      {"SP", &t_z80regs::SP},   {"PC", &t_z80regs::PC},
      {"AF'", &t_z80regs::AFx}, {"BC'", &t_z80regs::BCx},
      {"DE'", &t_z80regs::DEx}, {"HL'", &t_z80regs::HLx},
  };
  for (const Named& n : kPairs) {
    if (name == n.name) return &(z.*n.pair).w.l;
  }
  return nullptr;
}

std::string finish_action(DebugTarget& target, std::uint64_t ticket) {
  std::string error;
  if (!target.wait_action(ticket, kIpcWaitMs, error)) {
    return "ERR 504 timeout the core has not answered\n";
  }
  if (!error.empty()) return "ERR 409 " + error + "\n";
  return "OK\n";
}

std::string step_reply(DebugTarget& target) {
  std::string outcome;
  if (!target.wait_step_done(kIpcWaitMs, outcome)) {
    return "ERR 504 timeout the step has not ended\n";
  }
  if (!outcome.empty()) return "ERR 409 " + outcome + "\n";
  return "OK\n";
}

}  // namespace

// Declared in debug_target_remote.h; connect_mode.cpp calls it.
// NOLINTNEXTLINE(misc-use-internal-linkage)
std::string debug_ipc(DebugTarget& target,
                      const std::vector<std::string>& args) {
  static const char* const kUsage =
      "ERR 400 usage: remote dbg (state | wanted | live on|off | regs | reg set <R> <V> | "
      "mem <addr> <len> [ram] | disasm <addr> <count> | step [in|over|out] | "
      "step to <addr> | poke <addr> <byte>)\n";
  if (args.empty()) return kUsage;
  const std::string& cmd = args[0];
  std::shared_ptr<const DebugSnapshot> snap;
  if (cmd == "state") {
    DebugState const s = target.state();
    const char* why = nullptr;
    bool const control = target.can_control(why);
    char reply[256];
    std::snprintf(reply, sizeof(reply),
                  "OK generation=%llu regs=%d step=%d refreshes=%llu "
                  "breakpoint_stops=%llu failures=%d age_ms=%lld "
                  "refresh_ms=%lld control=%d",
                  static_cast<unsigned long long>(s.generation),
                  s.have_regs ? 1 : 0, s.step_running ? 1 : 0,
                  static_cast<unsigned long long>(s.refreshes),
                  static_cast<unsigned long long>(s.breakpoint_stops),
                  s.failures, static_cast<long long>(s.age_ms),
                  static_cast<long long>(s.refresh_ms), control ? 1 : 0);
    std::string line = reply;
    // why= and last_error= are free text, last on the line.
    if (!s.last_error.empty()) line += " last_error=" + s.last_error;
    if (!control && why != nullptr) line += std::string(" why=") + why;
    return line + "\n";
  }
  if (cmd == "live" && args.size() == 2 &&
      (args[1] == "on" || args[1] == "off")) {
    // As if every open window had its "Live" box ticked (or not).
    target.set_force_live(args[1] == "on");
    return "OK\n";
  }
  if (cmd == "wanted") {
    // What the DevTools windows asked the cache for last frame, and whether
    // the newest refresh holds it: `<view>:<anchor>[+-]<offset>+<len>=<0|1>`.
    std::vector<dbg::Interest> const wanted = target.window_interests();
    snap = target.snapshot();
    std::string line = "OK count=" + std::to_string(wanted.size());
    for (const dbg::Interest& i : wanted) {
      bool const covered = snap != nullptr && snap->covers({i});
      char item[96];
      std::snprintf(item, sizeof(item), " %s:%s%+d+%u=%d",
                    i.view == dbg::View::kCpu ? "cpu" : "ram",
                    anchor_name(i.anchor), i.offset, i.len, covered ? 1 : 0);
      line += item;
    }
    return line + "\n";
  }
  if (cmd == "regs") {
    // What the Registers window shows: a refresh of the cache it draws.
    if (!target.fetch({{dbg::View::kCpu, dbg::Anchor::kPc, 0, 1, false}},
                      kIpcWaitMs, snap) ||
        snap == nullptr || !snap->have_regs) {
      return "ERR 504 timeout no refresh of the core's registers\n";
    }
    const kcpc::Regs& g = snap->regs;
    char reply[256];
    std::snprintf(reply, sizeof(reply),
                  "OK A=%02X F=%02X B=%02X C=%02X D=%02X E=%02X H=%02X L=%02X "
                  "IX=%04X IY=%04X SP=%04X PC=%04X IM=%u HALT=%u\n",
                  g.af >> 8, g.af & 0xFF, g.bc >> 8, g.bc & 0xFF, g.de >> 8,
                  g.de & 0xFF, g.hl >> 8, g.hl & 0xFF, g.ix, g.iy, g.sp, g.pc,
                  g.im, g.halt);
    return reply;
  }
  if (cmd == "reg") {
    // The Registers window's edit: the registers of a fresh refresh, one of
    // them changed, sent as the window's commit sends it (the mask of what
    // differs). Set PC here is `reg set PC <addr>`.
    if (args.size() != 4 || args[1] != "set") {
      return "ERR 400 usage: remote dbg reg set <AF|BC|DE|HL|IX|IY|SP|PC|AF'|"
             "BC'|DE'|HL'|I|R> <value>\n";
    }
    std::string name = args[2];
    std::transform(name.begin(), name.end(), name.begin(), [](char c) {
      return static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    });
    std::optional<unsigned long> const value = parse_ipc_number(args[3]);
    bool const eight = name == "I" || name == "R";
    if (!value || *value > (eight ? 0xFFUL : 0xFFFFUL)) {
      return "ERR 400 bad-args\n";
    }
    t_z80regs probe;
    if (!eight && reg16(probe, name) == nullptr) {
      return "ERR 400 bad-reg " + args[2] + "\n";
    }
    if (!target.fetch({{dbg::View::kCpu, dbg::Anchor::kPc, 0, 1, false}},
                      kIpcWaitMs, snap) ||
        snap == nullptr || !snap->have_regs) {
      return "ERR 504 timeout no refresh of the core's registers\n";
    }
    t_z80regs edited;
    debug_copy_regs(snap->regs, edited);
    if (name == "I") {
      edited.I = static_cast<byte>(*value);
    } else if (name == "R") {
      edited.R = static_cast<byte>(*value);
    } else {
      *reg16(edited, name) = static_cast<word>(*value);
    }
    kcpc::RegsSetRequest request = debug_regs_edit(edited, snap->regs);
    if (request.mask == 0) {
      // Already that value: sent anyway, the register is the user's word.
      request = debug_regs_edit(edited, kcpc::Regs{});
    }
    return finish_action(target, target.submit_regs(request));
  }
  if (cmd == "mem" && args.size() >= 3) {
    std::optional<unsigned long> const addr = parse_ipc_number(args[1]);
    std::optional<unsigned long> const len = parse_ipc_number(args[2]);
    if (!addr || !len || *addr > 0xFFFF || *len == 0 || *len > kMaxMemLen) {
      return "ERR 400 bad-range\n";
    }
    dbg::View const view = args.size() >= 4 && args[3] == "ram"
                               ? dbg::View::kCpuRam
                               : dbg::View::kCpu;
    auto const a = static_cast<std::uint16_t>(*addr);
    auto const n = static_cast<std::uint32_t>(*len);
    if (!target.fetch(
            {{view, dbg::Anchor::kAbsolute, static_cast<int>(a), n, false}},
            kIpcWaitMs, snap) ||
        snap == nullptr || !snap->has(view, a, n)) {
      return "ERR 504 timeout no refresh of that memory\n";
    }
    return "OK " + hex_bytes(*snap, view, a, n) + "\n";
  }
  if (cmd == "disasm" && args.size() >= 3) {
    std::optional<unsigned long> const addr = parse_ipc_number(args[1]);
    std::optional<unsigned long> const count = parse_ipc_number(args[2]);
    if (!addr || !count || *addr > 0xFFFF || *count == 0 ||
        *count > kMaxDisasmCount) {
      return "ERR 400 bad-range\n";
    }
    auto const a = static_cast<std::uint16_t>(*addr);
    auto const n = static_cast<std::uint32_t>(*count * 4);
    if (!target.fetch({{dbg::View::kCpu, dbg::Anchor::kAbsolute,
                        static_cast<int>(a), n, false}},
                      kIpcWaitMs, snap) ||
        snap == nullptr || !snap->has(dbg::View::kCpu, a, n)) {
      return "ERR 504 timeout no refresh of that memory\n";
    }
    // One line, the instructions apart by '|': "OK 0038 jp $b941|...".
    std::string reply = "OK ";
    std::uint16_t pos = a;
    for (unsigned long i = 0; i < *count; ++i) {
      DisassembledLine const line = debug_disassemble(*snap, pos);
      char head[8];
      std::snprintf(head, sizeof(head), "%04X ", pos);
      if (i != 0) reply += '|';
      reply += head + line.instruction_;
      pos = static_cast<std::uint16_t>(pos + std::max(1, line.Size()));
    }
    return reply + "\n";
  }
  if (cmd == "step") {
    // The step buttons' own calls (and Run to here's), then the wait for
    // the step's EVT_STOPPED.
    std::string const mode = args.size() >= 2 ? args[1] : "in";
    if (target.step_running()) return "ERR 409 busy a step is under way\n";
    if (mode == "in") {
      target.step_in();
    } else if (mode == "over") {
      target.step_over();
    } else if (mode == "out") {
      target.step_out();
    } else if (mode == "to") {
      std::optional<unsigned long> const addr =
          args.size() >= 3 ? parse_ipc_number(args[2]) : std::nullopt;
      if (!addr || *addr > 0xFFFF) return "ERR 400 bad-args\n";
      target.run_to(static_cast<word>(*addr));
    } else {
      return kUsage;
    }
    return step_reply(target);
  }
  if (cmd == "poke" && args.size() >= 3) {
    std::optional<unsigned long> const addr = parse_ipc_number(args[1]);
    std::optional<unsigned long> const value = parse_ipc_number(args[2]);
    if (!addr || !value || *addr > 0xFFFF || *value > 0xFF) {
      return "ERR 400 bad-args\n";
    }
    // The Memory Hex window's byte edit (its write() sends this).
    return finish_action(target,
                         target.submit_write(static_cast<word>(*addr),
                                             static_cast<byte>(*value)));
  }
  return kUsage;
}

}  // namespace remote
