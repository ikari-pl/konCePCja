// The frontend's text IPC `remote dbg ...` (beads-3sp.6, decision D-F): what
// the DevTools windows read and do in a --connect frontend, for scripts and
// tests. Reads go through the windows' cache; edits and steps through the
// target's own entry points, the ones the windows' buttons call.

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "debug_target_remote.h"
#include "user_export_dir.h"

namespace remote {

namespace {

constexpr int kIpcWaitMs = 8000;
// The limits of the reads (docs/ipc-protocol.md).
constexpr unsigned long kMaxMemLen = 0x10000;
constexpr unsigned long kMaxDisasmCount = 256;

// A number as the core's text IPC reads one, for every `remote dbg`
// command (parse_number in koncepcja_ipc_server.cpp): $, & or # hex; else 0x
// hex, a leading 0 octal or decimal; else bare hex ("C004").
std::optional<unsigned long> parse_core_number(const std::string& text) {
  if (text.empty()) return std::nullopt;
  auto whole = [](const std::string& digits,
                  int base) -> std::optional<unsigned long> {
    if (digits.empty()) return std::nullopt;
    try {
      std::size_t used = 0;
      unsigned long const value = std::stoul(digits, &used, base);
      if (used == digits.size()) return value;
    } catch (const std::invalid_argument&) {
    } catch (const std::out_of_range&) {
    }
    return std::nullopt;
  };
  if (text[0] == '$' || text[0] == '&' || text[0] == '#') {
    return whole(text.substr(1), 16);
  }
  if (std::optional<unsigned long> const v = whole(text, 0)) return v;
  return whole(text, 16);
}

// `text` in double quotes: a quote or backslash in it escaped with one, a
// line break as \n or \r, so a reply is always one line.
std::string quoted(const std::string& text) {
  std::string out = "\"";
  for (char const c : text) {
    if (c == '\n') {
      out += "\\n";
    } else if (c == '\r') {
      out += "\\r";
    } else {
      if (c == '"' || c == '\\') out += '\\';
      out += c;
    }
  }
  return out + "\"";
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

// Text from the core (a refusal, a read's error) as it goes into a reply:
// a line break becomes a blank, so a reply is always one line.
std::string one_line(std::string text) {
  for (char& c : text) {
    if (c == '\n' || c == '\r') c = ' ';
  }
  return text;
}

std::string finish_action(DebugTarget& target, std::uint64_t ticket) {
  std::string error;
  if (!target.wait_action(ticket, kIpcWaitMs, error)) {
    // Sent (or queued) and not answered: it may still be applied.
    return "ERR 504 timeout the core has not answered (the edit may still "
           "be applied)\n";
  }
  if (!error.empty()) return "ERR 409 " + one_line(error) + "\n";
  return "OK\n";
}

// A fetch of a list that brought no copy, by how it ended: the failed read's
// reason (503), no connection (503), or a timeout (504).
std::string no_copy_reply(DebugTarget::Fetched fetched, const std::string& why,
                          bool symbols) {
  if (fetched == DebugTarget::Fetched::kOffline) {
    return "ERR 503 not-connected\n";
  }
  if (fetched == DebugTarget::Fetched::kFailed) {
    return "ERR 503 list-read-failed " + one_line(why) + "\n";
  }
  return symbols ? "ERR 504 timeout no copy of the core's symbols\n"
                 : "ERR 504 timeout no copy of the core's breakpoints\n";
}

// One entry of `bp list`: "bp 0038 hits=0 pass=0", "wp BE80 len=2 w ...",
// "io 7F00 mask=FF00 out ...", then " if <condition>" when it has one.
std::string bp_entry_text(const kcpc::BpEntry& e) {
  static const char* const kAccess[] = {"-", "r", "w", "rw"};
  const char* const access = kAccess[e.access & 3];
  char head[80];
  switch (static_cast<kcpc::BpKind>(e.kind)) {
    case kcpc::BpKind::kExec:
      std::snprintf(head, sizeof(head), "bp %04X", e.addr);
      break;
    case kcpc::BpKind::kWatch:
      std::snprintf(head, sizeof(head), "wp %04X len=%u %s", e.addr,
                    e.len_or_mask, access);
      break;
    case kcpc::BpKind::kIo:
      std::snprintf(head, sizeof(head), "io %04X mask=%04X %s", e.addr,
                    e.len_or_mask, access);
      break;
    default:
      std::snprintf(head, sizeof(head), "kind%u %04X", e.kind, e.addr);
      break;
  }
  std::string out = head;
  out += " hits=" + std::to_string(e.hit_count) +
         " pass=" + std::to_string(e.pass_count);
  // A condition another client stored may hold a line break.
  if (!e.condition.empty()) out += " if " + one_line(e.condition);
  return out;
}

std::string lower(std::string text) {
  for (char& c : text) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return text;
}

// The tail of a core `bp add` / `wp add` / `iobp add` line: `if <expr>` and
// `pass <N>` in either order (the keywords in any case; the expression runs
// to `pass` or the end), and the other words, for the caller. False on a
// pass count that is not a number.
struct AddTail {
  std::string condition;
  std::uint32_t pass = 0;
  std::vector<std::string> words;
};

bool parse_add_tail(const std::vector<std::string>& args, std::size_t from,
                    bool pass_ends_expr, AddTail& out) {
  bool in_expr = false;
  for (std::size_t i = from; i < args.size(); ++i) {
    std::string const kw = lower(args[i]);
    if (kw == "if") {
      in_expr = true;
      continue;
    }
    if (kw == "pass" && i + 1 < args.size() && (pass_ends_expr || !in_expr)) {
      std::optional<unsigned long> const n = parse_core_number(args[i + 1]);
      if (!n || *n > kcpc::kMaxBpPassCount) return false;
      out.pass = static_cast<std::uint32_t>(*n);
      in_expr = false;
      ++i;
      continue;
    }
    if (in_expr) {
      if (!out.condition.empty()) out.condition += ' ';
      out.condition += args[i];
    } else {
      out.words.push_back(args[i]);
    }
  }
  return true;
}

// " edit=1", or " edit=0" when this frontend may not edit the core's lists
// (`remote dbg state` says why).
std::string edit_flag(DebugTarget& target) {
  return target.state().control ? " edit=1" : " edit=0";
}

const char* const kListUsage =
    "ERR 400 usage: remote dbg bp (list | add <addr> [if <expr>] [pass <N>] "
    "| del <addr> | clear [all]) | wp (add <addr> [len] [r|w|rw] [if <expr>] "
    "[pass <N>] | del <addr> | clear) | iobp (add <port> [mask] "
    "[in|out|both] [if <expr>] | del <port> [mask] | clear)\n";

// `remote dbg bp|wp|iobp ...`: what the Breakpoints window lists and its
// buttons send, in the core's own grammar where it has one. A delete names
// the entry by its address (and an I/O one by its mask): that is all KCPC
// names one by, so it removes every entry of that name.
std::string list_ipc(DebugTarget& target,
                     const std::vector<std::string>& args) {
  const std::string& cmd = args[0];
  if (args.size() < 2) return kListUsage;
  const std::string& sub = args[1];
  kcpc::BpKind kind = kcpc::BpKind::kExec;
  if (cmd == "wp") kind = kcpc::BpKind::kWatch;
  if (cmd == "iobp") kind = kcpc::BpKind::kIo;
  auto const kind_byte = static_cast<std::uint8_t>(kind);
  if (sub == "list" && cmd == "bp") {
    std::shared_ptr<const DebugLists> lists;
    std::string why;
    DebugTarget::Fetched const fetched =
        target.fetch_breakpoints(kIpcWaitMs, lists, why);
    if (fetched != DebugTarget::Fetched::kOk || lists == nullptr) {
      return no_copy_reply(fetched, why, false);
    }
    // "OK count=N generation=G edit=0|1 bp 0038 hits=0 pass=0|wp ...".
    std::string reply =
        "OK count=" + std::to_string(lists->entries.size()) +
        " generation=" + std::to_string(lists->core_generation) +
        edit_flag(target);
    for (std::size_t i = 0; i < lists->entries.size(); ++i) {
      reply += i == 0 ? " " : "|";
      reply += bp_entry_text(lists->entries[i]);
    }
    return reply + "\n";
  }
  if (sub == "clear") {
    // As the core's `bp clear`, `wp clear` and `iobp clear`: one list;
    // `bp clear all` is the three.
    bool const all = cmd == "bp" && args.size() == 3 && lower(args[2]) == "all";
    // Another word is a mistake, not "clear the execution list".
    if (args.size() > 3 || (args.size() == 3 && !all)) return kListUsage;
    return finish_action(
        target, target.submit_bp_clear(all ? kcpc::kBpKindAll : kind_byte));
  }
  if ((sub != "add" && sub != "del") || args.size() < 3) return kListUsage;
  // The address, or for I/O the port (with the core's "BCXX" shorthand: X a
  // nibble the mask leaves out).
  std::uint16_t addr = 0;
  std::uint16_t mask = 0xFFFF;
  bool shorthand = false;
  const std::string& where = args[2];
  if (kind == kcpc::BpKind::kIo && where.size() == 4 &&
      lower(where).find('x') != std::string::npos) {
    shorthand = true;
    mask = 0;
    for (int n = 0; n < 4; ++n) {
      char const ch =
          static_cast<char>(std::tolower(static_cast<unsigned char>(where[n])));
      int const shift = (3 - n) * 4;
      if (ch == 'x') continue;
      int nibble = -1;
      if (ch >= '0' && ch <= '9') nibble = ch - '0';
      if (ch >= 'a' && ch <= 'f') nibble = ch - 'a' + 10;
      if (nibble < 0) return "ERR 400 bad-args\n";
      addr = static_cast<std::uint16_t>(addr | (nibble << shift));
      mask = static_cast<std::uint16_t>(mask | (0xF << shift));
    }
  } else {
    std::optional<unsigned long> const a = parse_core_number(where);
    if (!a || *a > 0xFFFF) return kListUsage;
    addr = static_cast<std::uint16_t>(*a);
  }
  AddTail tail;
  // `bp` and `wp` end an expression at `pass`, as the core does; `iobp`
  // takes the rest of the line after `if`, and has no pass count.
  if (!parse_add_tail(args, 3, kind != kcpc::BpKind::kIo, tail)) {
    return "ERR 400 bad-args\n";
  }
  if (sub == "del") {
    if (kind == kcpc::BpKind::kIo && !shorthand && !tail.words.empty()) {
      std::optional<unsigned long> const m = parse_core_number(tail.words[0]);
      if (!m || *m > 0xFFFF) return "ERR 400 bad-args\n";
      mask = static_cast<std::uint16_t>(*m);
    }
    kcpc::BpDelRequest request;
    request.kind = kind_byte;
    request.addr = addr;
    request.len_or_mask = kind == kcpc::BpKind::kIo ? mask : 0;
    // As the window's X: the copy there is says whether more than one
    // entry goes; the delete has the whole budget.
    std::shared_ptr<const DebugLists> const lists = target.breakpoint_list();
    return finish_action(target, target.submit_bp_del(request, lists.get()));
  }
  kcpc::BpEntry entry;
  entry.kind = kind_byte;
  entry.addr = addr;
  entry.condition = tail.condition;
  entry.pass_count = tail.pass;
  if (kind == kcpc::BpKind::kExec) {
    if (!tail.words.empty()) return "ERR 400 bad-args\n";
  } else if (kind == kcpc::BpKind::kWatch) {
    entry.access = kcpc::kBpAccessBoth;
    entry.len_or_mask = 1;
    for (const std::string& w : tail.words) {
      std::string const lw = lower(w);
      if (lw == "r") {
        entry.access = kcpc::kBpAccessRead;
      } else if (lw == "w") {
        entry.access = kcpc::kBpAccessWrite;
      } else if (lw == "rw") {
        entry.access = kcpc::kBpAccessBoth;
      } else {
        std::optional<unsigned long> const len = parse_core_number(w);
        if (!len || *len == 0 || *len > 0xFFFF) return "ERR 400 bad-args\n";
        entry.len_or_mask = static_cast<std::uint16_t>(*len);
      }
    }
  } else {
    entry.access = kcpc::kBpAccessBoth;
    for (const std::string& w : tail.words) {
      std::string const lw = lower(w);
      if (lw == "in") {
        entry.access = kcpc::kBpAccessRead;
      } else if (lw == "out") {
        entry.access = kcpc::kBpAccessWrite;
      } else if (lw == "both") {
        entry.access = kcpc::kBpAccessBoth;
      } else {
        std::optional<unsigned long> const m = parse_core_number(w);
        if (!m || *m > 0xFFFF) return "ERR 400 bad-args\n";
        mask = static_cast<std::uint16_t>(*m);
      }
    }
    entry.len_or_mask = mask;
  }
  // As the window's add: always sent, its note decided from the copy there
  // is (no read first: the add has the whole budget).
  DebugTarget::AddSent const sent =
      target.submit_bp_add_noted(entry, /*watched=*/false);
  std::string reply = finish_action(target, sent.ticket);
  if (reply != "OK\n") return reply;
  // The window's note, for a script.
  if (sent.note == DebugTarget::AddNote::kReplaced) return "OK replaced=1\n";
  if (sent.note == DebugTarget::AddNote::kMayHaveReplaced) {
    return "OK may-have-replaced=1\n";
  }
  return reply;
}

std::string step_reply(DebugTarget& target) {
  std::string outcome;
  // Longer than the step's own deadline: a step without a stop ends as
  // given up, not as a timeout here with the step still marked running.
  if (!target.wait_step_done(target.step_wait_ms(), outcome)) {
    return "ERR 504 timeout the step has not ended\n";
  }
  if (!outcome.empty()) return "ERR 409 " + one_line(outcome) + "\n";
  return "OK\n";
}

}  // namespace

// Declared in debug_target_remote.h; connect_mode.cpp calls it.
// NOLINTNEXTLINE(misc-use-internal-linkage)
std::string debug_ipc(DebugTarget& target,
                      const std::vector<std::string>& args) {
  static const char* const kUsage =
      "ERR 400 usage: remote dbg (state | wanted | live on|off | regs | reg "
      "set <R> <V> | "
      "mem <addr> <len> [ram] | disasm <addr> <count> [labels] | "
      "step [in|over|out] | step to <addr> | poke <addr> <byte> | "
      "bp ... | wp ... | iobp ... | sym list [filter] | "
      "sym lookup <addr|name> | sym add <addr> <name> | sym del <name> | "
      "sym load <path> | sym save <name>)\n";
  if (args.empty()) return kUsage;
  const std::string& cmd = args[0];
  std::shared_ptr<const DebugSnapshot> snap;
  if (cmd == "state") {
    DebugState const s = target.state();
    bool const control = s.control;
    char reply[384];
    std::snprintf(
        reply, sizeof(reply),
        "OK generation=%llu regs=%d step=%d refreshes=%llu "
        "breakpoint_stops=%llu failures=%d age_ms=%lld "
        "refresh_ms=%lld requests=%d control=%d list_reads=%llu "
        "bp_generation=%llu sym_generation=%llu bp_list=%s sym_list=%s",
        static_cast<unsigned long long>(s.generation), s.have_regs ? 1 : 0,
        s.step_running ? 1 : 0, static_cast<unsigned long long>(s.refreshes),
        static_cast<unsigned long long>(s.breakpoint_stops), s.failures,
        static_cast<long long>(s.age_ms), static_cast<long long>(s.refresh_ms),
        s.refresh_requests, control ? 1 : 0,
        static_cast<unsigned long long>(s.list_reads),
        static_cast<unsigned long long>(s.bp_generation),
        static_cast<unsigned long long>(s.sym_generation), s.bp_list.c_str(),
        s.sym_list.c_str());
    std::string line = reply;
    // The free-text fields, last and quoted ("..." with \" and \\), so the
    // line splits on blanks outside quotes.
    if (!s.last_error.empty()) line += " last_error=" + quoted(s.last_error);
    if (!s.list_error.empty()) line += " list_error=" + quoted(s.list_error);
    if (!control) line += " why=" + quoted(s.why);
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
    // A register edit, as the Registers window and Set PC here send it.
    if (args.size() != 4 || args[1] != "set") {
      return "ERR 400 usage: remote dbg reg set <AF|BC|DE|HL|IX|IY|SP|PC|AF'|"
             "BC'|DE'|HL'|I|R> <value>\n";
    }
    std::string name = args[2];
    for (char& c : name) {
      if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    std::optional<unsigned long> const value = parse_core_number(args[3]);
    bool const eight = name == "I" || name == "R";
    if (!value || *value > (eight ? 0xFFUL : 0xFFFFUL)) {
      return "ERR 400 bad-args\n";
    }
    // Only the named register: the mask selects its one field, whatever
    // the others hold now (a running core, another client's edit).
    int bit = -1;
    if (name == "I") bit = 12;
    if (name == "R") bit = 13;
    if (bit < 0) {
      static const char* const kOrder[] = {"AF",  "BC",  "DE",  "HL",
                                           "IX",  "IY",  "SP",  "PC",
                                           "AF'", "BC'", "DE'", "HL'"};
      for (int i = 0; i < 12; ++i) {
        if (name == kOrder[i]) bit = i;
      }
    }
    if (bit < 0) return "ERR 400 bad-reg " + args[2] + "\n";
    kcpc::RegsSetRequest request;
    request.mask = 1U << bit;
    std::uint16_t* const fields[] = {
        &request.regs.af,     &request.regs.bc,     &request.regs.de,
        &request.regs.hl,     &request.regs.ix,     &request.regs.iy,
        &request.regs.sp,     &request.regs.pc,     &request.regs.af_alt,
        &request.regs.bc_alt, &request.regs.de_alt, &request.regs.hl_alt};
    if (bit == 12) {
      request.regs.i = static_cast<std::uint8_t>(*value);
    } else if (bit == 13) {
      request.regs.r = static_cast<std::uint8_t>(*value);
    } else {
      *fields[bit] = static_cast<std::uint16_t>(*value);
    }
    return finish_action(target, target.submit_regs(request));
  }
  if (cmd == "mem" && args.size() >= 3) {
    std::optional<unsigned long> const addr = parse_core_number(args[1]);
    std::optional<unsigned long> const len = parse_core_number(args[2]);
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
    std::optional<unsigned long> const addr = parse_core_number(args[1]);
    std::optional<unsigned long> const count = parse_core_number(args[2]);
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
    // With `labels`, the symbol the Disassembly window puts above a line,
    // from the same copy of the core's table: "OK 8000 entry: nop|...".
    std::shared_ptr<const DebugSymbols> syms;
    bool const labels = args.size() >= 4 && args[3] == "labels";
    if (labels) {
      std::string why;
      DebugTarget::Fetched const fetched =
          target.fetch_symbols(kIpcWaitMs, syms, why);
      if (fetched != DebugTarget::Fetched::kOk) {
        return no_copy_reply(fetched, why, true);
      }
    }
    // One line, the instructions apart by '|': "OK 0038 jp $b941|...".
    std::string reply = "OK ";
    std::uint16_t pos = a;
    for (unsigned long i = 0; i < *count; ++i) {
      DisassembledLine const line = debug_disassemble(*snap, pos);
      char head[8];
      std::snprintf(head, sizeof(head), "%04X ", pos);
      if (i != 0) reply += '|';
      reply += head;
      if (syms != nullptr) {
        auto const label = syms->by_addr.find(pos);
        if (label != syms->by_addr.end()) {
          reply += one_line(label->second) + ": ";
        }
      }
      reply += line.instruction_;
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
          args.size() >= 3 ? parse_core_number(args[2]) : std::nullopt;
      if (!addr || *addr > 0xFFFF) return "ERR 400 bad-args\n";
      target.run_to(static_cast<word>(*addr));
    } else {
      return kUsage;
    }
    return step_reply(target);
  }
  if (cmd == "poke" && args.size() >= 3) {
    std::optional<unsigned long> const addr = parse_core_number(args[1]);
    std::optional<unsigned long> const value = parse_core_number(args[2]);
    if (!addr || !value || *addr > 0xFFFF || *value > 0xFF) {
      return "ERR 400 bad-args\n";
    }
    // The Memory Hex window's byte edit (its write() sends this).
    return finish_action(target,
                         target.submit_write(static_cast<word>(*addr),
                                             static_cast<byte>(*value)));
  }
  if (cmd == "bp" || cmd == "wp" || cmd == "iobp") {
    return list_ipc(target, args);
  }
  if (cmd == "sym" && args.size() >= 2) {
    // What the Symbols window lists and its buttons send, and what the
    // Disassembly, Stack and Breakpoints windows label addresses with.
    const std::string& sub = args[1];
    if (sub == "list" || sub == "lookup") {
      std::shared_ptr<const DebugSymbols> syms;
      std::string why;
      DebugTarget::Fetched const fetched =
          target.fetch_symbols(kIpcWaitMs, syms, why);
      if (fetched != DebugTarget::Fetched::kOk || syms == nullptr) {
        return no_copy_reply(fetched, why, true);
      }
      if (sub == "lookup") {
        if (args.size() != 3) return "ERR 400 bad-args\n";
        // As the core's `sym lookup`: an address first, then a name.
        std::optional<unsigned long> const addr = parse_core_number(args[2]);
        if (addr && *addr <= 0xFFFF) {
          auto const by_addr = syms->by_addr.find(static_cast<word>(*addr));
          if (by_addr != syms->by_addr.end()) {
            return "OK " + one_line(by_addr->second) + "\n";
          }
        }
        auto const by_name = syms->by_name.find(args[2]);
        if (by_name != syms->by_name.end()) {
          char reply[16];
          std::snprintf(reply, sizeof(reply), "OK %04X\n", by_name->second);
          return reply;
        }
        return "ERR 404 no-symbol\n";
      }
      // "OK count=N generation=G edit=0|1 4000 screen_base|BB5A txt_output".
      std::string const filter = args.size() >= 3 ? args[2] : std::string();
      std::vector<std::string> items;
      for (const auto& [addr, name] : syms->by_addr) {
        if (!filter.empty() && name.find(filter) == std::string::npos) {
          continue;
        }
        char head[8];
        std::snprintf(head, sizeof(head), "%04X ", addr);
        items.push_back(head + one_line(name));  // a CRLF .sym keeps its \r
      }
      std::string reply =
          "OK count=" + std::to_string(items.size()) +
          " generation=" + std::to_string(syms->core_generation) +
          edit_flag(target);
      for (std::size_t i = 0; i < items.size(); ++i) {
        reply += i == 0 ? " " : "|";
        reply += items[i];
      }
      return reply + "\n";
    }
    if (sub == "add" && args.size() == 4) {
      std::optional<unsigned long> const addr = parse_core_number(args[2]);
      if (!addr || *addr > 0xFFFF) return "ERR 400 bad-args\n";
      return finish_action(
          target, target.submit_sym_add(static_cast<word>(*addr), args[3]));
    }
    if (sub == "del" && args.size() == 3) {
      return finish_action(target, target.submit_sym_del(args[2]));
    }
    if ((sub == "load" || sub == "save") && args.size() >= 3) {
      // A path with blanks arrives in pieces.
      std::string path = args[2];
      for (std::size_t i = 3; i < args.size(); ++i) path += ' ' + args[i];
      // The window's guard, before anything else touches the path.
      if (dbg::path_has_traversal(path)) {
        return "ERR 403 path-traversal-blocked\n";
      }
      if (sub == "load") {
        return finish_action(target, target.submit_sym_load(path));
      }
      // Save: a file name under the dump directory (the user-exports rule),
      // nothing outside it, so a script cannot write where it likes.
      std::filesystem::path const name(path);
      if (name.is_absolute() || name.has_root_name() ||
          name.has_root_directory()) {
        return "ERR 403 path-traversal-blocked\n";
      }
      std::filesystem::path const export_dir = koncpc_user_export_dir();
      if (export_dir.empty()) {
        return "ERR 409 cannot write: no dump directory can be written\n";
      }
      std::error_code ec;
      std::filesystem::path const dir =
          std::filesystem::absolute(export_dir, ec);
      std::filesystem::path const file =
          ((ec ? export_dir : dir) / name).lexically_normal();
      std::shared_ptr<const DebugSymbols> syms;
      std::string why;
      DebugTarget::Fetched const fetched =
          target.fetch_symbols(kIpcWaitMs, syms, why);
      if (fetched != DebugTarget::Fetched::kOk || syms == nullptr) {
        return no_copy_reply(fetched, why, true);
      }
      if (!debug_save_symbols(*syms, file.string())) {
        return "ERR 409 cannot write " + one_line(file.string()) + "\n";
      }
      return "OK saved=" + std::to_string(syms->by_addr.size()) +
             " path=" + one_line(file.string()) + "\n";
    }
    return "ERR 400 usage: remote dbg sym (list [filter] | lookup "
           "<addr|name> | add <addr> <name> | del <name> | load <path> | "
           "save <name>)\n";
  }
  return kUsage;
}

}  // namespace remote
