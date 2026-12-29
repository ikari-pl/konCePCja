// Z80 disassembler.
//
// RE-AUTHORED 2026-07-13 (Gate C cutover): rewritten from the inherited
// Caprice32 decode ladder into a table-driven disassembler that reads directly
// from the shared master opcode table (z80_opcode_table.{h,cpp}) — the same
// single source of truth the assembler consumes. There is no second opcode
// table and no per-call std::map rebuild anymore: decode is an O(1) lookup and
// a single formatting pass into stack buffers.
//
// The prefix stream is decoded explicitly (NONE / CB / ED / DD / FD / DDCB /
// FDCB), which also fixes a latent bug in the old byte-accumulator: for DD CB
// and FD CB instructions the displacement byte precedes the final opcode byte,
// so the old code keyed the table on the displacement and produced the wrong
// mnemonic for any non-zero displacement. Output format for every other case
// is preserved byte-for-byte (see test/z80_disassembly.cpp golden
// expectations).

#include "z80_disassembly.h"

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <iomanip>
#include <map>
#include <ostream>
#include <string>
#include <string_view>

#include "log.h"
#include "z80_opcode_table.h"
#include "z80_view.h"

extern t_z80regs z80;

namespace {

// A Z80 instruction is at most 4 bytes: prefix, prefix, displacement, opcode.
constexpr int kMaxInstrLen = 4;

// Result of decoding the raw byte stream at an address, before any text
// formatting. When `op` is null the bytes did not form a known instruction and
// the caller emits a single `db` byte.
struct RawInstr {
  const Z80Opcode* op = nullptr;  // matched table entry, or null (unknown)
  byte length = 1;  // total bytes consumed (1 for the db fallback)
  byte bytes[kMaxInstrLen] = {};  // instruction bytes in memory order
  // Where the immediate/displacement run starts in bytes[]: an index, not a
  // pointer, so a copy of the struct (a return without the copy elided, as
  // MSVC's debug builds do) still points into its own bytes.
  byte operand_offset = 0;
  byte operand_count = 0;  // number of operand bytes from operand_offset
};

// Decode the prefix stream and look the opcode up in the master table. Reads
// only the bytes the instruction actually needs, through `read` (a byte at an
// address): the machine's memory, or a copy of it (beads-3sp.6).
template <typename Read>
RawInstr decode_with(word pos, const Read& read) {
  z80_opcode_table_init();  // idempotent; guarantees the lookup map is built

  RawInstr r;
  const byte b0 = read(pos);
  r.bytes[0] = b0;

  OpcodePrefix prefix;
  byte opcode;
  byte opcode_index;  // index of the opcode byte within bytes[]

  switch (b0) {
    case 0xCB:
      prefix = OpcodePrefix::CB;
      opcode = read(pos + 1);
      opcode_index = 1;
      break;
    case 0xED:
      prefix = OpcodePrefix::ED;
      opcode = read(pos + 1);
      opcode_index = 1;
      break;
    case 0xDD:
    case 0xFD: {
      const byte b1 = read(pos + 1);
      if (b1 == 0xCB) {
        // DD CB disp opcode / FD CB disp opcode — displacement precedes opcode.
        prefix = (b0 == 0xDD) ? OpcodePrefix::DDCB : OpcodePrefix::FDCB;
        opcode = read(pos + 3);
        opcode_index = 3;
      } else {
        prefix = (b0 == 0xDD) ? OpcodePrefix::DD : OpcodePrefix::FD;
        opcode = b1;
        opcode_index = 1;
      }
      break;
    }
    default:
      prefix = OpcodePrefix::NONE;
      opcode = b0;
      opcode_index = 0;
      break;
  }

  const Z80Opcode* entry = z80_opcode_lookup(prefix, opcode);
  if (entry == nullptr) {
    // Unknown encoding: consume a single byte so the caller can resync.
    r.length = 1;
    return r;
  }

  r.op = entry;
  r.length = entry->length;
  for (byte i = 0; i < r.length && i < kMaxInstrLen; ++i)
    r.bytes[i] = read(pos + i);

  r.operand_count = entry->operand_bytes;
  if (prefix == OpcodePrefix::DDCB || prefix == OpcodePrefix::FDCB) {
    // The lone operand is the displacement, sitting *before* the opcode byte.
    r.operand_offset = 2;
  } else {
    r.operand_offset = static_cast<byte>(opcode_index + 1);
  }
  return r;
}

RawInstr decode_at(word pos) {
  return decode_with(pos, [](word a) { return z80_read_mem(a); });
}

// Pack the instruction bytes big-endian into a single value. This mirrors the
// historical `opcode_` encoding that callers and golden tests compare against.
uint64_t pack_bytes(const RawInstr& r) {
  uint64_t packed = 0;
  for (byte i = 0; i < r.length && i < kMaxInstrLen; ++i)
    packed = (packed << 8) | r.bytes[i];
  return packed;
}

// Queue `address` for recursive disassembly if it hasn't been emitted yet.
void add_if_new(word address, const DisassembledCode& result,
                std::vector<dword>& worklist, const char* why, word from) {
  const DisassembledLine probe(address, 0, "");
  if (result.lines.count(probe) == 0) {
    worklist.push_back(address);
    LOG_VERBOSE("Adding " << std::hex << address << " from " << why << " at "
                          << from);
  }
}

// Append the "  ; $xxxx" absolute-target annotation used for relative jumps.
void append_target_comment(std::string& text, word address) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "  ; $%04x", address);
  text += buf;
}

}  // namespace

// ── DisassembledLine ────────────────────────────────────────────────────────

DisassembledLine::DisassembledLine(word address, uint64_t opcode,
                                   std::string&& instruction,
                                   int64_t ref_address)
    : address_(address), opcode_(opcode), instruction_(std::move(instruction)) {
  if (ref_address >= 0) {
    ref_address_ = static_cast<word>(ref_address);
    char buf[8];
    std::snprintf(buf, sizeof(buf), "$%04x", ref_address_);
    ref_address_string_ = buf;
  }
}

int DisassembledLine::Size() const {
  // Byte count is the number of significant bytes in the packed opcode.
  int size = 1;
  for (uint64_t limit = 0x100; opcode_ >= limit && size < 8; limit <<= 8)
    ++size;
  return size;
}

bool operator<(const DisassembledLine& l, const DisassembledLine& r) {
  return l.address_ < r.address_;
}

bool operator==(const DisassembledLine& l, const DisassembledLine& r) {
  return l.address_ == r.address_ && l.opcode_ == r.opcode_ &&
         l.instruction_ == r.instruction_;
}

std::ostream& operator<<(std::ostream& os, const DisassembledLine& line) {
  os << std::setfill('0') << std::setw(4) << std::hex << line.address_ << ": ";
  os << std::setfill(' ') << std::setw(8) << line.opcode_ << " "
     << line.instruction_;
  return os;
}

// ── DisassembledCode ────────────────────────────────────────────────────────

uint64_t DisassembledCode::hash() const {
  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  uint64_t h = 0;
  // clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  // NOLINTNEXTLINE(misc-const-correctness)
  int i = 0;
  for (const auto& line : lines) {
    h += i * (line.address_ + line.opcode_);
    i += 1;
  }
  return h;
}

std::optional<DisassembledLine> DisassembledCode::LineAt(word address) const {
  for (const auto& l : lines) {
    if (l.address_ == address) return l;
  }
  return {};
}

std::ostream& operator<<(std::ostream& os, const DisassembledCode& code) {
  for (const auto& line : code.lines) os << line << "\n";
  return os;
}

// ── Disassembly core ────────────────────────────────────────────────────────

namespace {
// The text of one decoded instruction; queues jump targets into
// `called_points` as disassemble_one() does.
DisassembledLine format_one(word start, const RawInstr& r,
                            DisassembledCode& result,
                            std::vector<dword>& called_points) {
  if (r.op == nullptr) {
    LOG_VERBOSE("No opcode found at " << std::hex << start);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "db $%x", r.bytes[0]);
    return {start, r.bytes[0], buf};
  }

  const uint64_t opcode = pack_bytes(r);
  std::string text(r.op->mnemonic);
  int64_t ref_address = -1;
  byte oi = 0;  // operand cursor

  const byte* const operands = &r.bytes[r.operand_offset];
  // Word operand `**` (little-endian). Only absolute jp/call targets are
  // recorded for recursive following.
  const size_t word_pos = text.find("**");
  if (word_pos != std::string::npos) {
    const word value = static_cast<word>(operands[0] | (operands[1] << 8));
    oi = 2;
    char buf[8];
    std::snprintf(buf, sizeof(buf), "$%04x", value);
    text.replace(word_pos, 2, buf);
    if (text.rfind("call", 0) == 0 || text.rfind("jp", 0) == 0) {
      add_if_new(value, result, called_points, "call/jp", start);
      ref_address = value;
    }
  }

  // Byte operands `*` (displacement and/or immediate), left to right.
  for (size_t p = text.find('*'); p != std::string::npos; p = text.find('*')) {
    const byte value = operands[oi++];
    char buf[8];
    std::snprintf(buf, sizeof(buf), "$%02x", value);
    text.replace(p, 1, buf);
    if (r.op->is_relative) {
      // JR/DJNZ: the byte is a signed displacement from the next instruction.
      const word target =
          static_cast<word>(start + r.length + static_cast<int8_t>(value));
      append_target_comment(text, target);
      add_if_new(target, result, called_points, "jr/djnz", start);
      ref_address = target;
    }
  }

  return {start, opcode, std::move(text), ref_address};
}
}  // namespace

// external API consumed by other translation units/tests; internal linkage
// would break the link.
// NOLINTNEXTLINE(misc-use-internal-linkage)
DisassembledLine disassemble_one(dword start_address, DisassembledCode& result,
                                 std::vector<dword>& called_points) {
  const word start = static_cast<word>(start_address);
  return format_one(start, decode_at(start), result, called_points);
}

// external API consumed by other translation units/tests; internal linkage
// would break the link.
// NOLINTNEXTLINE(misc-use-internal-linkage)
DisassembledLine disassemble_one(dword start_address, DisassembledCode& result,
                                 std::vector<dword>& called_points,
                                 Z80ByteReader read, const void* context) {
  const word start = static_cast<word>(start_address);
  return format_one(
      start,
      decode_with(start, [read, context](word a) { return read(context, a); }),
      result, called_points);
}

std::string disassembled_source(const DisassembledLine& line) {
  int const size = line.Size();
  byte bytes[kMaxInstrLen] = {};
  for (int i = 0; i < size && i < kMaxInstrLen; ++i)
    bytes[i] = static_cast<byte>(line.opcode_ >> (8 * (size - 1 - i)));
  const RawInstr r = decode_with(
      0, [&bytes](word a) { return a < kMaxInstrLen ? bytes[a] : byte{0}; });
  if (r.op == nullptr) return line.instruction_;

  std::string text(r.op->mnemonic);
  std::string pattern = text;
  for (auto& c : pattern)
    c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
  auto const& same_text = z80_asm_lookup(pattern);
  if (same_text.empty() || same_text[0] != r.op) {
    // Several opcodes share this text and the assembler picks another one.
    std::string db = "db ";
    for (int i = 0; i < size; ++i) {
      char buf[8];
      std::snprintf(buf, sizeof(buf), i == 0 ? "$%02x" : ",$%02x", bytes[i]);
      db += buf;
    }
    return db + "  ; " + line.instruction_;
  }

  if (r.op->is_relative) {
    text.replace(text.find('*'), 1, line.ref_address_string_);
    return text;
  }
  size_t const at = text.find("+*");
  if (at == std::string::npos) return line.instruction_;
  int const displacement = static_cast<int8_t>(r.bytes[r.operand_offset]);
  char buf[8];
  std::snprintf(buf, sizeof(buf), "%c$%02x", displacement < 0 ? '-' : '+',
                displacement < 0 ? -displacement : displacement);
  text.replace(at, 2, buf);
  // `ld (ix+d),n` has an immediate behind the displacement.
  size_t const imm = text.find('*');
  if (imm != std::string::npos) {
    std::snprintf(buf, sizeof(buf), "$%02x", r.bytes[r.operand_offset + 1]);
    text.replace(imm, 1, buf);
  }
  return text;
}

// `pos` is a dword so we can detect running off the top of memory.
namespace {
void disassemble_from(dword pos, DisassembledCode& result,
                      std::vector<dword>& to_disassemble_from) {
  while (pos <= 0xFFFF) {
    auto line = disassemble_one(pos, result, to_disassemble_from);
    pos += line.Size();
    const bool is_ret = line.instruction_ == "ret";
    result.lines.insert(std::move(line));
    if (is_ret) return;
  }
}
}  // namespace

// external API consumed by other translation units/tests; internal linkage
// would break the link.
// NOLINTNEXTLINE(misc-use-internal-linkage)
DisassembledCode disassemble(const std::vector<word>& entry_points) {
  DisassembledCode code;
  std::vector<dword> to_disassemble_from(entry_points.begin(),
                                         entry_points.end());
  while (!to_disassemble_from.empty()) {
    const auto next_pos = to_disassemble_from.back();
    to_disassemble_from.pop_back();
    disassemble_from(next_pos, code, to_disassemble_from);
  }
  return code;
}

// ── konCePCja debug helpers ─────────────────────────────────────────────────
//
// These no longer format any text — they decode straight off the table, which
// makes the DevTools stepper / memory navigator hot paths allocation-free.

int z80_instruction_length(word pc) { return decode_at(pc).length; }

Z80StepClass z80_classify_at(word pc) {
  Z80StepClass c;
  const RawInstr r = decode_at(pc);
  if (r.op == nullptr) return c;
  c.length = r.length;
  const std::string_view m(r.op->mnemonic);
  c.is_call = m.rfind("call", 0) == 0;
  c.is_rst = m.rfind("rst", 0) == 0;
  c.is_ret = m.rfind("ret", 0) == 0;
  c.is_indirect_jump = m == "jp (hl)" || m == "jp (ix)" || m == "jp (iy)";
  return c;
}

bool z80_is_call(word pc) {
  const RawInstr r = decode_at(pc);
  if (r.op == nullptr) return false;
  return std::string_view(r.op->mnemonic).rfind("call", 0) == 0;
}

bool z80_is_rst(word pc) {
  const RawInstr r = decode_at(pc);
  if (r.op == nullptr) return false;
  return std::string_view(r.op->mnemonic).rfind("rst", 0) == 0;
}

bool z80_is_ret(word pc) {
  // One prefix covers the family: "ret", the eight "ret cc" forms, "reti"
  // and every "retn" alias (ED 45/55/5D/65/6D/75/7D as well as ED 4D/45).
  const RawInstr r = decode_at(pc);
  if (r.op == nullptr) return false;
  return std::string_view(r.op->mnemonic).rfind("ret", 0) == 0;
}

bool z80_is_indirect_jump(word pc) {
  // JP (HL)/(IX)/(IY). Z80 has no "return" instruction beyond RET, so the
  // `POP HL : JP (HL)` idiom is how hand-written code returns to a computed
  // address — a step-out that only watched for RET would sail straight past
  // it and finish one frame too high.
  const RawInstr r = decode_at(pc);
  if (r.op == nullptr) return false;
  const std::string_view m(r.op->mnemonic);
  return m == "jp (hl)" || m == "jp (ix)" || m == "jp (iy)";
}
