#pragma once

// KCPC binary frontend protocol: constants and the field codec.
//
// The contract is docs/protocol/kcpc-binary-v1.md. This header is the pure
// half of it: opcodes, status codes, capability bits, the 16-byte frame header
// and a bounds-checked reader and writer for the field types of section 4.
// No sockets, no threads, no emulator state, so test_runner covers all of it.
//
// Everything on the wire is little-endian and read or written field by field.
// Nothing here casts a buffer to a struct, so host byte order and compiler
// padding never reach the wire.

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace kcpc {

inline constexpr std::uint8_t kMagic[4] = {0x4B, 0x43, 0x50, 0x43};  // "KCPC"
// Major 0 is the development version: client and server must come from the
// same checkout (section 6).
inline constexpr std::uint8_t kVersionMajor = 0;
inline constexpr std::uint16_t kVersionMinor = 0;

inline constexpr std::size_t kHeaderSize = 16;
// Largest payload a client may send; checked before anything is allocated.
inline constexpr std::uint32_t kMaxRequestPayload = 1U << 20;
// Largest payload the server ever sends, and what max_frame 0 means in HELLO.
inline constexpr std::uint32_t kMaxServerFrame = 16U << 20;
// A client may not ask for less: a 64 KiB memory read is always one reply.
inline constexpr std::uint32_t kMinClientMaxFrame = 128U << 10;

inline constexpr int kDefaultPort = 6545;
inline constexpr int kPortProbeCount = 10;  // 6545..6554
inline constexpr std::size_t kMaxClients = 8;

enum class Kind : std::uint8_t {
  kRequest = 1,
  kResponse = 2,
  kEvent = 3,
};

// Section 13. The numbers are fixed: every client has this table too.
enum class Opcode : std::uint16_t {
  kError = 0x0000,
  kHello = 0x0001,
  kPing = 0x0002,
  kSubscribe = 0x0003,
  kControl = 0x0004,
  kMachineInfo = 0x0005,
  kPause = 0x0100,
  kRun = 0x0101,
  kStep = 0x0102,
  kReset = 0x0103,
  kRunState = 0x0104,
  kRegsGet = 0x0200,
  kRegsSet = 0x0201,
  kMemInfo = 0x0210,
  kMemRead = 0x0211,
  kMemWrite = 0x0212,
  kBpList = 0x0300,
  kBpAdd = 0x0301,
  kBpDel = 0x0302,
  kBpClear = 0x0303,
  kKey = 0x0400,
  kKeysRelease = 0x0401,
  kText = 0x0402,
  kMouse = 0x0403,
  kInputState = 0x0404,
  kChipGet = 0x0500,
  kScopeRead = 0x0501,
  kSymList = 0x0600,
  kSymAdd = 0x0601,
  kSymDel = 0x0602,
  kSymLoad = 0x0603,
  kFbInfo = 0x0700,
  kMediaInsert = 0x0800,
  kMediaEject = 0x0801,
  kMediaInfo = 0x0802,
  kTapeControl = 0x0803,
  kSnapshotSave = 0x0900,
  kSnapshotLoad = 0x0901,
  kConfigGet = 0x0A00,
  kConfigSet = 0x0A01,
  kConfigApply = 0x0A02,
  kGun = 0x0B00,
  kEvtStopped = 0x8001,
  kEvtResumed = 0x8002,
  kEvtReset = 0x8003,
  kEvtFrame = 0x8004,
  kEvtMediaChanged = 0x8005,
  kEvtBreakpointsChanged = 0x8006,
  kEvtSymbolsChanged = 0x8007,
  kEvtMachineChanged = 0x8008,
  kEvtControlChanged = 0x8009,
  kEvtOverrun = 0x800A,
  kEvtShutdown = 0x800B,
};

// Section 5. The wire field is a u16 (encode_error() writes it so), and
// codes are reserved up to there; the 16-bit base type is the protocol.
// NOLINTNEXTLINE(performance-enum-size)
enum class Status : std::uint16_t {
  kOk = 0,
  kBadFrame = 1,
  kUnsupportedVersion = 2,
  kHelloRequired = 3,
  kTooManyClients = 4,
  kUnknownOpcode = 5,
  kBadPayload = 6,
  kNotController = 7,
  kBusy = 8,
  kOutOfRange = 9,
  kTooLarge = 10,
  kNotPresent = 11,
  kNotFound = 12,
  kLimitReached = 13,
  kShuttingDown = 14,
  kInternal = 15,
  kIdleTimeout = 16,
};

enum class Role : std::uint8_t {
  kObserver = 0,
  kController = 1,
};

// Section 6: a bit is set when the server implements the whole group.
inline constexpr std::uint64_t kCapMachineRead = 1ULL << 0;
inline constexpr std::uint64_t kCapMachineWrite = 1ULL << 1;
inline constexpr std::uint64_t kCapRunControl = 1ULL << 2;
inline constexpr std::uint64_t kCapEvents = 1ULL << 3;
inline constexpr std::uint64_t kCapBreakpoints = 1ULL << 4;
inline constexpr std::uint64_t kCapInput = 1ULL << 5;
inline constexpr std::uint64_t kCapChips = 1ULL << 6;
inline constexpr std::uint64_t kCapSymbols = 1ULL << 7;
inline constexpr std::uint64_t kCapFbInfo = 1ULL << 8;
inline constexpr std::uint64_t kCapFbShm = 1ULL << 9;
inline constexpr std::uint64_t kCapMemRom = 1ULL << 10;
inline constexpr std::uint64_t kCapMedia = 1ULL << 11;
inline constexpr std::uint64_t kCapSnapshot = 1ULL << 12;
inline constexpr std::uint64_t kCapConfig = 1ULL << 13;
inline constexpr std::uint64_t kCapGun = 1ULL << 14;
inline constexpr std::uint64_t kCapScopes = 1ULL << 15;

// What this server implements today: the machine reads (slice 2), with the
// ROM spaces, the control role with the machine writes (slice 3), run
// control with the pushed events (slice 4), breakpoints with the steps that
// walk the machine (slice 5), input (slice 6), and the DevTools data: chip
// state with the ASIC's register page, symbols and the description of the
// frame (slice 7), media, snapshots and configuration (slice 9), and the
// light gun (beads-il6h), and the frame ring FB_INFO names (beads-0ir.3;
// announced only while the core publishes it). HELLO, PING and MACHINE_INFO
// need no capability.
inline constexpr std::uint64_t kServerCaps =
    kCapMachineRead | kCapMemRom | kCapMachineWrite | kCapRunControl |
    kCapEvents | kCapBreakpoints | kCapInput | kCapChips | kCapSymbols |
    kCapFbInfo | kCapFbShm | kCapMedia | kCapSnapshot | kCapConfig | kCapGun |
    kCapScopes;

// MACHINE_INFO flags.
inline constexpr std::uint8_t kMachineFlagHeadless = 1U << 0;
inline constexpr std::uint8_t kMachineFlagAsic = 1U << 1;

// Reads fields out of a payload it does not own. Every read is checked against
// the bytes that actually arrived; a failed read reads nothing, sets the
// reader's sticky failure flag and makes every later read fail too, so a
// parser can read a whole payload and test ok() once.
class Reader {
 public:
  Reader(const std::uint8_t* data, std::size_t size)
      : data_(data), size_(size) {}
  explicit Reader(const std::vector<std::uint8_t>& payload)
      : data_(payload.data()), size_(payload.size()) {}

  bool ok() const { return ok_; }
  std::size_t remaining() const { return ok_ ? size_ - pos_ : 0; }

  bool u8(std::uint8_t& out) {
    if (!take(1)) return false;
    out = data_[pos_ - 1];
    return true;
  }
  bool u16(std::uint16_t& out) {
    std::uint64_t v = 0;
    if (!unsigned_le(2, v)) return false;
    out = static_cast<std::uint16_t>(v);
    return true;
  }
  bool u32(std::uint32_t& out) {
    std::uint64_t v = 0;
    if (!unsigned_le(4, v)) return false;
    out = static_cast<std::uint32_t>(v);
    return true;
  }
  bool u64(std::uint64_t& out) { return unsigned_le(8, out); }
  bool i16(std::int16_t& out) {
    std::uint16_t v = 0;
    if (!u16(v)) return false;
    out = static_cast<std::int16_t>(v);
    return true;
  }
  bool i32(std::int32_t& out) {
    std::uint32_t v = 0;
    if (!u32(v)) return false;
    out = static_cast<std::int32_t>(v);
    return true;
  }
  // `str`: a u16 byte count, then that many bytes. The count is checked
  // against what is left before a single byte is copied.
  bool str(std::string& out) {
    std::uint16_t len = 0;
    if (!u16(len)) return false;
    if (!take(len)) return false;
    out.assign(reinterpret_cast<const char*>(data_ + pos_ - len), len);
    return true;
  }
  // `bytes`: the rest of the payload.
  bool bytes(std::vector<std::uint8_t>& out) {
    if (!ok_) return false;
    out.assign(data_ + pos_, data_ + size_);
    pos_ = size_;
    return true;
  }
  // Reserved fields.
  bool skip(std::size_t count) { return take(count); }

 private:
  bool take(std::size_t count) {
    if (!ok_ || count > size_ - pos_) {
      ok_ = false;
      return false;
    }
    pos_ += count;
    return true;
  }
  bool unsigned_le(std::size_t width, std::uint64_t& out) {
    if (!take(width)) return false;
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < width; ++i) {
      v |= static_cast<std::uint64_t>(data_[pos_ - width + i]) << (8 * i);
    }
    out = v;
    return true;
  }

  const std::uint8_t* data_;
  std::size_t size_;
  std::size_t pos_ = 0;
  bool ok_ = true;
};

// Builds a payload, field by field.
class Writer {
 public:
  const std::vector<std::uint8_t>& data() const { return buf_; }
  std::vector<std::uint8_t> take() { return std::move(buf_); }
  std::size_t size() const { return buf_.size(); }

  void u8(std::uint8_t v) { buf_.push_back(v); }
  void u16(std::uint16_t v) { unsigned_le(2, v); }
  void u32(std::uint32_t v) { unsigned_le(4, v); }
  void u64(std::uint64_t v) { unsigned_le(8, v); }
  void i16(std::int16_t v) { u16(static_cast<std::uint16_t>(v)); }
  void i32(std::int32_t v) { u32(static_cast<std::uint32_t>(v)); }
  // A `str` cannot say more than 65535 bytes. A longer one is cut at the
  // limit rather than written with a wrapped count that would desynchronise
  // every field after it; false tells the caller it was cut.
  bool str(const std::string& s) {
    constexpr std::size_t kMaxStr = 0xFFFF;
    std::size_t const len = s.size() < kMaxStr ? s.size() : kMaxStr;
    u16(static_cast<std::uint16_t>(len));
    buf_.insert(buf_.end(), s.begin(),
                s.begin() + static_cast<std::ptrdiff_t>(len));
    return len == s.size();
  }
  void bytes(const std::uint8_t* data, std::size_t size) {
    buf_.insert(buf_.end(), data, data + size);
  }
  void zeros(std::size_t count) { buf_.insert(buf_.end(), count, 0); }

 private:
  void unsigned_le(std::size_t width, std::uint64_t v) {
    for (std::size_t i = 0; i < width; ++i) {
      buf_.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    }
  }

  std::vector<std::uint8_t> buf_;
};

struct FrameHeader {
  std::uint8_t version = kVersionMajor;
  std::uint8_t kind = 0;  // raw: parse_header() has checked it names a Kind
  std::uint16_t opcode = 0;
  std::uint32_t id = 0;
  std::uint32_t length = 0;
};

enum class HeaderError : std::uint8_t {
  kOk,
  kBadMagic,
  kBadVersion,
  kBadKind,
  kTooLarge,
};

// Checks in wire order, so the first thing wrong is the one reported: a
// client on the wrong port fails on the magic, not on whatever its fifth byte
// happened to be. `out` is filled only on kOk.
inline HeaderError parse_header(const std::uint8_t* data,
                                std::uint32_t max_payload, FrameHeader& out) {
  for (std::size_t i = 0; i < sizeof(kMagic); ++i) {
    if (data[i] != kMagic[i]) return HeaderError::kBadMagic;
  }
  Reader r(data + sizeof(kMagic), kHeaderSize - sizeof(kMagic));
  FrameHeader h;
  r.u8(h.version);
  r.u8(h.kind);
  r.u16(h.opcode);
  r.u32(h.id);
  r.u32(h.length);
  if (h.version != kVersionMajor) return HeaderError::kBadVersion;
  if (h.kind < static_cast<std::uint8_t>(Kind::kRequest) ||
      h.kind > static_cast<std::uint8_t>(Kind::kEvent)) {
    return HeaderError::kBadKind;
  }
  if (h.length > max_payload) return HeaderError::kTooLarge;
  out = h;
  return HeaderError::kOk;
}

// The status a header error is reported with (section 5).
inline Status header_error_status(HeaderError e) {
  switch (e) {
    case HeaderError::kOk:
      return Status::kOk;
    case HeaderError::kBadVersion:
      return Status::kUnsupportedVersion;
    case HeaderError::kBadMagic:
    case HeaderError::kBadKind:
    case HeaderError::kTooLarge:
      return Status::kBadFrame;
  }
  return Status::kBadFrame;
}

// One whole frame: header, then the payload.
inline std::vector<std::uint8_t> encode_frame(
    Kind kind, std::uint16_t opcode, std::uint32_t id,
    const std::vector<std::uint8_t>& payload) {
  Writer w;
  w.bytes(kMagic, sizeof(kMagic));
  w.u8(kVersionMajor);
  w.u8(static_cast<std::uint8_t>(kind));
  w.u16(opcode);
  w.u32(id);
  w.u32(static_cast<std::uint32_t>(payload.size()));
  w.bytes(payload.data(), payload.size());
  return w.take();
}

// Every response payload starts with these four bytes (section 5).
inline void write_status(Writer& w, Status status) {
  w.u16(static_cast<std::uint16_t>(status));
  w.u16(0);
}

// A failed response: the status header and a message for logs and humans.
inline std::vector<std::uint8_t> error_payload(Status status,
                                               const std::string& message) {
  Writer w;
  write_status(w, status);
  w.str(message);
  return w.take();
}

// `stamp`: when a read was taken.
struct Stamp {
  std::uint64_t frame = 0;  // completed frames since the core started
  bool paused = false;
};

inline void write_stamp(Writer& w, const Stamp& s) {
  w.u64(s.frame);
  w.u8(s.paused ? 1 : 0);
  w.zeros(3);
}

inline bool read_stamp(Reader& r, Stamp& out) {
  std::uint8_t run_state = 0;
  r.u64(out.frame);
  r.u8(run_state);
  r.skip(3);
  out.paused = run_state != 0;
  return r.ok();
}

// The MACHINE_INFO reply fields (section 10); also the tail of the HELLO reply.
struct MachineInfo {
  std::uint8_t model = 0;           // 0 = 464, 1 = 664, 2 = 6128, 3 = 6128+
  std::uint8_t crtc_type = 0;       // 0-3
  std::uint8_t effective_tier = 0;  // 0 fast, 1 wake, 2 soldered, 3 faithful
  std::uint8_t flags = 0;           // kMachineFlag*
  std::uint32_t ram_bytes = 0;
  std::uint32_t rom_slots = 0;  // bit N = a ROM is fitted in slot N
  Stamp stamp;
};

inline void write_machine_info(Writer& w, const MachineInfo& m) {
  w.u8(m.model);
  w.u8(m.crtc_type);
  w.u8(m.effective_tier);
  w.u8(m.flags);
  w.u32(m.ram_bytes);
  w.u32(m.rom_slots);
  write_stamp(w, m.stamp);
}

inline bool read_machine_info(Reader& r, MachineInfo& out) {
  r.u8(out.model);
  r.u8(out.crtc_type);
  r.u8(out.effective_tier);
  r.u8(out.flags);
  r.u32(out.ram_bytes);
  r.u32(out.rom_slots);
  return read_stamp(r, out.stamp);
}

// The register block (section 12): 32 bytes on the wire.
inline constexpr std::size_t kRegsSize = 32;

struct Regs {
  std::uint16_t af = 0, bc = 0, de = 0, hl = 0, ix = 0, iy = 0, sp = 0, pc = 0;
  std::uint16_t af_alt = 0, bc_alt = 0, de_alt = 0, hl_alt = 0;
  std::uint8_t i = 0, r = 0, iff1 = 0, iff2 = 0, im = 0, halt = 0;
};

inline void write_regs(Writer& w, const Regs& g) {
  for (std::uint16_t const v : {g.af, g.bc, g.de, g.hl, g.ix, g.iy, g.sp, g.pc,
                                g.af_alt, g.bc_alt, g.de_alt, g.hl_alt}) {
    w.u16(v);
  }
  for (std::uint8_t const v : {g.i, g.r, g.iff1, g.iff2, g.im, g.halt}) {
    w.u8(v);
  }
  w.zeros(2);
}

inline bool read_regs(Reader& r, Regs& out) {
  for (std::uint16_t* const v :
       {&out.af, &out.bc, &out.de, &out.hl, &out.ix, &out.iy, &out.sp, &out.pc,
        &out.af_alt, &out.bc_alt, &out.de_alt, &out.hl_alt}) {
    r.u16(*v);
  }
  for (std::uint8_t* const v :
       {&out.i, &out.r, &out.iff1, &out.iff2, &out.im, &out.halt}) {
    r.u8(*v);
  }
  return r.skip(2);
}

// REGS_SET: bit N of the mask selects the Nth field of the block, in wire
// order (bit 0 = AF, bit 7 = PC, bit 11 = HL', bit 12 = I, bit 16 = IM).
inline constexpr std::uint32_t kRegBitPc = 1U << 7;
inline constexpr std::uint32_t kRegBitIff1 = 1U << 14;
inline constexpr std::uint32_t kRegBitIff2 = 1U << 15;
inline constexpr std::uint32_t kRegBitIm = 1U << 16;
// The 18th field. It can be read and not set: whether the CPU is halted is
// where it is in an instruction, not a register.
inline constexpr std::uint32_t kRegBitHalt = 1U << 17;
inline constexpr std::uint32_t kRegsSettableMask = kRegBitHalt - 1;

struct RegsSetRequest {
  std::uint32_t mask = 0;
  Regs regs;
};

inline void write_regs_set_request(Writer& w, const RegsSetRequest& s) {
  w.u32(s.mask);
  write_regs(w, s.regs);
}

inline bool read_regs_set_request(Reader& r, RegsSetRequest& out) {
  r.u32(out.mask);
  return read_regs(r, out.regs);
}

// Why a REGS_SET cannot be applied, or nullptr when it can. Only the fields
// the mask selects are looked at.
inline const char* regs_set_refusal(const RegsSetRequest& s) {
  if ((s.mask & kRegBitHalt) != 0) return "HALT cannot be set";
  if ((s.mask & ~kRegsSettableMask) != 0) {
    return "the mask selects a field the register block does not have";
  }
  if ((s.mask & kRegBitIm) != 0 && s.regs.im > 2) return "IM must be 0 to 2";
  if (((s.mask & kRegBitIff1) != 0 && s.regs.iff1 > 1) ||
      ((s.mask & kRegBitIff2) != 0 && s.regs.iff2 > 1)) {
    return "IFF1 and IFF2 must be 0 or 1";
  }
  return nullptr;
}

// Section 11: the views one address can be read through.
enum class MemSpace : std::uint8_t {
  kCpu = 0,       // what the Z80 would read now
  kCpuRam = 1,    // the RAM behind that address, ROMs ignored
  kPhysRam = 2,   // physical RAM, flat
  kRomLower = 3,  // the lower ROM, paged in or not
  kRomUpper = 4,  // upper ROM `bank`, paged in or not
  kAsicPage = 5,  // the 6128+ register page (CAP_CHIPS)
};

inline constexpr std::uint32_t kCpuSpaceSize = 0x10000;
inline constexpr std::uint32_t kRomSpaceSize = 0x4000;
inline constexpr std::uint32_t kAsicPageSize = 0x4000;
inline constexpr std::uint16_t kRomSlotCount = 32;

// `addr + len` must not pass the end of the space; nothing wraps. Written so
// that no sum can overflow.
inline bool mem_range_ok(std::uint32_t addr, std::uint32_t len,
                         std::uint64_t space_size) {
  return addr <= space_size && len <= space_size - addr;
}

// MEM_INFO reply.
struct MemInfo {
  std::uint32_t ram_bytes = 0;  // the size of space PHYS_RAM
  std::uint8_t ram_config = 0;  // RAM banking register
  std::uint8_t rom_config = 0;  // bit 2: lower ROM off; bit 3: upper ROM off
  std::uint8_t upper_rom = 0;   // selected upper-ROM slot
  std::uint32_t rom_slots = 0;  // as in MACHINE_INFO
  Stamp stamp;
};

inline void write_mem_info(Writer& w, const MemInfo& m) {
  w.u32(m.ram_bytes);
  w.u8(m.ram_config);
  w.u8(m.rom_config);
  w.u8(m.upper_rom);
  w.u8(0);
  w.u32(m.rom_slots);
  write_stamp(w, m.stamp);
}

inline bool read_mem_info(Reader& r, MemInfo& out) {
  r.u32(out.ram_bytes);
  r.u8(out.ram_config);
  r.u8(out.rom_config);
  r.u8(out.upper_rom);
  r.skip(1);
  r.u32(out.rom_slots);
  return read_stamp(r, out.stamp);
}

struct MemReadRequest {
  std::uint8_t space = 0;  // raw; the server validates it
  std::uint16_t bank = 0;
  std::uint32_t addr = 0;
  std::uint32_t len = 0;
};

inline void write_mem_read_request(Writer& w, const MemReadRequest& m) {
  w.u8(m.space);
  w.u8(0);
  w.u16(m.bank);
  w.u32(m.addr);
  w.u32(m.len);
}

inline bool read_mem_read_request(Reader& r, MemReadRequest& out) {
  r.u8(out.space);
  r.skip(1);
  r.u16(out.bank);
  r.u32(out.addr);
  return r.u32(out.len);
}

// What a MEM_READ reply carries besides the bytes: the status header and the
// stamp. `len` may be anything up to the frame limit less this.
inline constexpr std::uint32_t kMemReadReplyOverhead = 4 + 12;

// MEM_WRITE: these eight bytes, then the bytes to write.
inline constexpr std::size_t kMemWriteHeaderSize = 8;

struct MemWriteRequest {
  std::uint8_t space = 0;  // raw; the server validates it
  std::uint16_t bank = 0;
  std::uint32_t addr = 0;
};

inline void write_mem_write_request(Writer& w, const MemWriteRequest& m) {
  w.u8(m.space);
  w.u8(0);
  w.u16(m.bank);
  w.u32(m.addr);
}

inline bool read_mem_write_request(Reader& r, MemWriteRequest& out) {
  r.u8(out.space);
  r.skip(1);
  r.u16(out.bank);
  return r.u32(out.addr);
}

// Only RAM is written, and only through a view that reads back what was
// written: the CPU view would return the ROM paged over the byte.
inline bool mem_space_writable(std::uint8_t space) {
  return space == static_cast<std::uint8_t>(MemSpace::kCpuRam) ||
         space == static_cast<std::uint8_t>(MemSpace::kPhysRam);
}

// CONTROL (section 12, Session).
inline constexpr std::uint8_t kControlRelease = 0;
inline constexpr std::uint8_t kControlAcquire = 1;
inline constexpr std::uint8_t kControlFlagForce = 1U << 0;

struct ControlRequest {
  std::uint8_t action = 0;  // raw; the server validates it
  std::uint8_t flags = 0;
};

inline void write_control_request(Writer& w, const ControlRequest& c) {
  w.u8(c.action);
  w.u8(c.flags);
  w.zeros(2);
}

inline bool read_control_request(Reader& r, ControlRequest& out) {
  r.u8(out.action);
  r.u8(out.flags);
  return r.skip(2);
}

struct ControlReply {
  Role role = Role::kObserver;   // what the asking client holds now
  std::uint32_t controller = 0;  // the controller's client_id; 0 = nobody
};

inline void write_control_reply(Writer& w, const ControlReply& c) {
  w.u8(static_cast<std::uint8_t>(c.role));
  w.zeros(3);
  w.u32(c.controller);
}

inline bool read_control_reply(Reader& r, ControlReply& out) {
  std::uint8_t role = 0;
  r.u8(role);
  r.skip(3);
  out.role = role == 1 ? Role::kController : Role::kObserver;
  return r.u32(out.controller);
}

// SUBSCRIBE (section 9): the request, and the reply, which repeats the two
// values as the server accepted them.
inline constexpr std::uint32_t kEventClassRun = 1U << 0;
inline constexpr std::uint32_t kEventClassFrame = 1U << 1;
inline constexpr std::uint32_t kEventClassMedia = 1U << 2;
inline constexpr std::uint32_t kEventClassDebug = 1U << 3;
inline constexpr std::uint32_t kEventClassMachine = 1U << 4;
inline constexpr std::uint32_t kEventClassAll = (1U << 5) - 1;

struct Subscription {
  std::uint32_t classes = 0;
  std::uint32_t frame_interval = 0;  // EVT_FRAME every N frames; 0 = never
};

inline void write_subscription(Writer& w, const Subscription& s) {
  w.u32(s.classes);
  w.u32(s.frame_interval);
}

inline bool read_subscription(Reader& r, Subscription& out) {
  r.u32(out.classes);
  return r.u32(out.frame_interval);
}

// EVT_STOPPED `reason`.
enum class StopReason : std::uint8_t {
  kPaused = 1,
  kBreakpoint = 2,
  kWatchpoint = 3,
  kIoBreakpoint = 4,
  kStepDone = 5,
  kStepTimeout = 6,
  kStepStalled = 7,
};

// EVT_CONTROL_CHANGED `reason`.
inline constexpr std::uint8_t kControlAcquired = 1;  // while it was free
inline constexpr std::uint8_t kControlTaken = 2;     // by force
inline constexpr std::uint8_t kControlReleased = 3;
inline constexpr std::uint8_t kControlLeft = 4;  // disconnected or timed out

// STEP (section 12, Run control).
enum class StepMode : std::uint8_t {
  kIn = 0,
  kOver = 1,
  kOut = 2,
  kTo = 3,
  kFrames = 4,
};

// Step in runs with every pause, resume and lease waiting for it, so one
// request single-steps at most this many instructions (about 10 ms).
inline constexpr std::uint32_t kMaxStepInCount = 4096;
inline constexpr std::uint32_t kMaxStepFrames = 0x7FFFFFFF;

struct StepRequest {
  std::uint8_t mode = 0;  // raw; the server validates it
  std::uint16_t addr = 0;
  std::uint32_t count = 0;  // 0 means 1
  std::uint32_t timeout_ms = 0;
};

inline void write_step_request(Writer& w, const StepRequest& s) {
  w.u8(s.mode);
  w.u8(0);
  w.u16(s.addr);
  w.u32(s.count);
  w.u32(s.timeout_ms);
}

inline bool read_step_request(Reader& r, StepRequest& out) {
  r.u8(out.mode);
  r.skip(1);
  r.u16(out.addr);
  r.u32(out.count);
  return r.u32(out.timeout_ms);
}

// STEP `timeout_ms` 0: the deadline of a step that walks the machine.
inline constexpr std::uint32_t kDefaultStepTimeoutMs = 5000;

// Whether the step runs the machine on a walker thread (over, out, to) and
// so has a deadline.
inline bool step_mode_walks(StepMode mode) {
  return mode == StepMode::kOver || mode == StepMode::kOut ||
         mode == StepMode::kTo;
}

// RESET `flags`.
inline constexpr std::uint8_t kResetFlagStayPaused = 1U << 0;

// Breakpoints (section 12): execution breakpoints, memory watchpoints and
// I/O breakpoints as one family, each entry named by its kind and address
// (and mask, for I/O).
enum class BpKind : std::uint8_t {
  kExec = 0,
  kWatch = 1,
  kIo = 2,
};
// BP_CLEAR `kind`: all three.
inline constexpr std::uint8_t kBpKindAll = 0xFF;

// `access` of a watch or an I/O entry, and of EVT_STOPPED.
inline constexpr std::uint8_t kBpAccessRead = 1;   // a read, or IN
inline constexpr std::uint8_t kBpAccessWrite = 2;  // a write, or OUT
inline constexpr std::uint8_t kBpAccessBoth = 3;

// What the probe can arm at once, per kind (src/hw/probe.h).
inline constexpr std::size_t kMaxExecBreakpoints = 32;
inline constexpr std::size_t kMaxWatchpoints = 16;
inline constexpr std::size_t kMaxIoBreakpoints = 8;

// A pass count is a signed int in the core's lists.
inline constexpr std::uint32_t kMaxBpPassCount = 0x7FFFFFFF;

struct BpEntry {
  std::uint8_t kind = 0;          // raw; bp_entry_refusal() validates it
  std::uint8_t access = 0;        // watch and I/O: 1, 2 or 3. Execution: 0
  std::uint16_t addr = 0;         // address, or port value for I/O
  std::uint16_t len_or_mask = 0;  // watch: length. I/O: port mask
  std::uint32_t pass_count = 0;   // break only after this many hits
  std::uint32_t hit_count = 0;    // ignored in requests
  std::string condition;          // empty = always
};

inline void write_bp_entry(Writer& w, const BpEntry& e) {
  w.u8(e.kind);
  w.u8(e.access);
  w.u16(e.addr);
  w.u16(e.len_or_mask);
  w.zeros(2);
  w.u32(e.pass_count);
  w.u32(e.hit_count);
  w.str(e.condition);
}

inline bool read_bp_entry(Reader& r, BpEntry& out) {
  r.u8(out.kind);
  r.u8(out.access);
  r.u16(out.addr);
  r.u16(out.len_or_mask);
  r.skip(2);
  r.u32(out.pass_count);
  r.u32(out.hit_count);
  return r.str(out.condition);
}

// Why BP_ADD refuses this entry with BAD_PAYLOAD, or nullptr when its fields
// are fine. (A condition that does not parse is the machine's to say.)
inline const char* bp_entry_refusal(const BpEntry& e) {
  if (e.kind > static_cast<std::uint8_t>(BpKind::kIo)) {
    return "unknown breakpoint kind";
  }
  if (e.pass_count > kMaxBpPassCount) return "pass_count is too large";
  auto const kind = static_cast<BpKind>(e.kind);
  if (kind == BpKind::kExec) {
    if (e.access != 0 || e.len_or_mask != 0) {
      return "access and len_or_mask must be 0 for an execution breakpoint";
    }
    return nullptr;
  }
  if (e.access < kBpAccessRead || e.access > kBpAccessBoth) {
    return "access must be 1 (read), 2 (write) or 3 (both)";
  }
  if (kind == BpKind::kWatch && e.len_or_mask == 0) {
    return "a watchpoint covers at least one byte";
  }
  return nullptr;
}

// Whether a watch entry's range stays inside the 64 KiB the Z80 addresses.
inline bool bp_watch_range_ok(const BpEntry& e) {
  return mem_range_ok(e.addr, e.len_or_mask, kCpuSpaceSize);
}

// BP_DEL.
struct BpDelRequest {
  std::uint8_t kind = 0;  // raw
  std::uint16_t addr = 0;
  std::uint16_t len_or_mask = 0;  // the mask, for I/O; ignored otherwise
};

inline void write_bp_del_request(Writer& w, const BpDelRequest& d) {
  w.u8(d.kind);
  w.u8(0);
  w.u16(d.addr);
  w.u16(d.len_or_mask);
  w.zeros(2);
}

inline bool read_bp_del_request(Reader& r, BpDelRequest& out) {
  r.u8(out.kind);
  r.skip(1);
  r.u16(out.addr);
  r.u16(out.len_or_mask);
  return r.skip(2);
}

// Input (section 12). A key is a place in the CPC keyboard matrix: rows 0
// to 9 of 8 keys each. Row 9 is joystick 0.
inline constexpr std::uint8_t kKeyRows = 10;
inline constexpr std::uint8_t kKeyBits = 8;

// INPUT_STATE reply, and how the server remembers what a controller holds:
// one byte per row. On the wire a clear bit is a key that is down, which is
// the matrix's own polarity.
using KeyMatrix = std::array<std::uint8_t, kKeyRows>;

// KEY.
struct KeyRequest {
  std::uint8_t row = 0;  // raw; the server validates all three
  std::uint8_t bit = 0;
  std::uint8_t down = 0;  // 1 press, 0 release
};

inline void write_key_request(Writer& w, const KeyRequest& k) {
  w.u8(k.row);
  w.u8(k.bit);
  w.u8(k.down);
  w.zeros(1);
}

inline bool read_key_request(Reader& r, KeyRequest& out) {
  r.u8(out.row);
  r.u8(out.bit);
  r.u8(out.down);
  return r.skip(1);
}

// TEXT. The flags byte was added after the text: a client may leave it out.
inline constexpr std::uint8_t kTextFlagReplace = 1U << 0;

inline void write_text_request(Writer& w, const std::string& text,
                               std::uint8_t flags) {
  w.str(text);
  if (flags != 0) w.u8(flags);
}

inline bool read_text_request(Reader& r, std::string& text,
                              std::uint8_t& flags) {
  flags = 0;
  r.str(text);
  if (r.remaining() > 0) r.u8(flags);
  return r.ok();
}

// MOUSE. The button bits are SDL's, which the mouse devices take.
inline constexpr std::uint8_t kMouseButtonLeft = 1U << 0;
inline constexpr std::uint8_t kMouseButtonMiddle = 1U << 1;
inline constexpr std::uint8_t kMouseButtonRight = 1U << 2;
inline constexpr std::uint8_t kMouseButtonsAll = 0x07;
// `buttons` is to be applied; without it the buttons stay as they are.
inline constexpr std::uint8_t kMouseFlagButtons = 1U << 0;

struct MouseRequest {
  std::int16_t dx = 0;
  std::int16_t dy = 0;
  std::uint8_t buttons = 0;
  std::uint8_t flags = 0;
};

inline void write_mouse_request(Writer& w, const MouseRequest& m) {
  w.i16(m.dx);
  w.i16(m.dy);
  w.u8(m.buttons);
  w.u8(m.flags);
}

inline bool read_mouse_request(Reader& r, MouseRequest& out) {
  r.i16(out.dx);
  r.i16(out.dy);
  r.u8(out.buttons);
  return r.u8(out.flags);
}

// GUN. The aim is in pixels of the machine's frame, the one FB_INFO
// describes, so a frontend aims at what it shows whatever the core's own
// window looks like.
inline constexpr std::uint16_t kGunFrameWidth = 768;
inline constexpr std::uint16_t kGunFrameHeight = 272;
// `x` and `y` are to be applied; without it the aim stays where it is.
inline constexpr std::uint8_t kGunFlagAim = 1U << 0;
// `trigger` is to be applied; without it the trigger stays as it is.
inline constexpr std::uint8_t kGunFlagTrigger = 1U << 1;

struct GunRequest {
  std::uint16_t x = 0;
  std::uint16_t y = 0;
  std::uint8_t trigger = 0;  // 1 pulled, 0 let go
  std::uint8_t flags = 0;
};

inline void write_gun_request(Writer& w, const GunRequest& g) {
  w.u16(g.x);
  w.u16(g.y);
  w.u8(g.trigger);
  w.u8(g.flags);
}

inline bool read_gun_request(Reader& r, GunRequest& out) {
  r.u16(out.x);
  r.u16(out.y);
  r.u8(out.trigger);
  return r.u8(out.flags);
}

// RUN_STATE reply.
struct RunState {
  Stamp stamp;
  bool walk_active = false;      // a step is in progress
  std::uint32_t controller = 0;  // the controller's client_id; 0 = nobody
};

inline void write_run_state(Writer& w, const RunState& s) {
  write_stamp(w, s.stamp);
  w.u8(s.walk_active ? 1 : 0);
  w.zeros(3);
  w.u32(s.controller);
}

inline bool read_run_state(Reader& r, RunState& out) {
  std::uint8_t walk = 0;
  read_stamp(r, out.stamp);
  r.u8(walk);
  r.skip(3);
  out.walk_active = walk != 0;
  return r.u32(out.controller);
}

// Chip state (section 12): CHIP_GET. Each chip has a block of its own, with
// a layout number that only ever grows by appended fields.
enum class Chip : std::uint8_t {
  kCrtc = 1,
  kGateArray = 2,
  kPsg = 3,
  kFdc = 4,
  kAsic = 5,
};

inline constexpr std::uint16_t kChipLayoutCrtc = 1;
inline constexpr std::uint16_t kChipLayoutGateArray = 1;
inline constexpr std::uint16_t kChipLayoutPsg = 1;
inline constexpr std::uint16_t kChipLayoutFdc = 1;
// Layout 2: the DevTools ASIC window shows the lock sequence, the scroll
// register, the interrupt vector and the DMA channels' counters, and none of
// the counters is in the register page.
inline constexpr std::uint16_t kChipLayoutAsic = 2;

inline constexpr std::size_t kCrtcRegisters = 18;
inline constexpr std::size_t kGateArrayInks = 17;  // pens 0-15, then border
inline constexpr std::size_t kPsgRegisters = 16;
inline constexpr std::size_t kFdcDrives = 2;
inline constexpr std::size_t kAsicDmaChannels = 3;
inline constexpr std::size_t kAsicSprites = 16;

struct CrtcState {
  std::uint8_t type = 0;
  std::uint8_t reg_select = 0;
  std::array<std::uint8_t, kCrtcRegisters> reg{};
  std::uint8_t hcc = 0;  // horizontal character counter
  std::uint8_t vcc = 0;  // character line counter
  std::uint8_t ra = 0;   // raster line within the character
  std::uint8_t hsw = 0;  // HSYNC width counter
  std::uint8_t vsw = 0;  // VSYNC width counter
  std::uint8_t vta = 0;  // vertical total adjust counter
  std::uint16_t ma = 0;  // memory address
  std::uint16_t scanline = 0;
};

struct GateArrayState {
  std::uint8_t mode = 0;
  std::uint8_t requested_mode = 0;
  std::uint8_t pen = 0;
  std::uint8_t rom_config = 0;
  std::uint8_t ram_config = 0;
  std::uint8_t upper_rom = 0;
  std::uint8_t sl_count = 0;  // the 6-bit HSYNC counter of the raster interrupt
  std::uint8_t hs_count = 0;  // interrupt delay
  std::array<std::uint8_t, kGateArrayInks> ink{};
};

struct PsgState {
  std::array<std::uint8_t, kPsgRegisters> reg{};
  std::uint8_t reg_select = 0;
};

struct FdcState {
  std::uint8_t motor = 0;
  std::array<std::uint8_t, kFdcDrives> track{};    // physical head position
  std::array<std::uint8_t, kFdcDrives> present{};  // a medium is in the drive
  std::array<std::uint64_t, kFdcDrives> generation{};
};

struct AsicDmaState {
  std::uint16_t source = 0;       // the address the channel reads next
  std::uint16_t loop_addr = 0;    // where a LOOP instruction returns to
  std::uint16_t loops = 0;        // iterations of the loop still to run
  std::uint16_t pause_ticks = 0;  // what is left of a PAUSE
  std::uint16_t tick_cycles = 0;  // the prescaler's own counter
  std::uint8_t prescaler = 0;
  std::uint8_t enabled = 0;
  std::uint8_t irq = 0;  // the channel's interrupt flag
};

struct AsicSpriteState {
  std::uint16_t x = 0;
  std::uint16_t y = 0;
  std::uint8_t mag_x = 0;  // 0 (off), 1, 2 or 4
  std::uint8_t mag_y = 0;
};

struct AsicState {
  // Layout 1.
  std::uint8_t unlocked = 0;
  std::uint8_t pri_line = 0;  // programmable raster interrupt line; 0 = off
  // Layout 2.
  std::uint8_t lock_pos = 0;  // how far into the unlock sequence
  std::uint8_t page_on = 0;   // the register page is paged in at &4000
  std::uint8_t hscroll = 0;
  std::uint8_t vscroll = 0;
  std::uint8_t extend_border = 0;
  std::uint8_t int_vector = 0;
  std::uint8_t split_line = 0;
  std::uint16_t split_addr = 0;
  std::array<AsicDmaState, kAsicDmaChannels> dma{};
  std::array<AsicSpriteState, kAsicSprites> sprite{};
};

// What CHIP_GET answers with. Only the block of `chip` is filled in. Plain
// data of fixed size: the frame runner fills it in without allocating.
struct ChipState {
  std::uint8_t chip = 0;  // raw; the server validates it
  Stamp stamp;
  CrtcState crtc;
  GateArrayState gate_array;
  PsgState psg;
  FdcState fdc;
  AsicState asic;
};

inline bool chip_known(std::uint8_t chip) {
  return chip >= static_cast<std::uint8_t>(Chip::kCrtc) &&
         chip <= static_cast<std::uint8_t>(Chip::kAsic);
}

inline std::uint16_t chip_layout(Chip chip) {
  switch (chip) {
    case Chip::kCrtc:
      return kChipLayoutCrtc;
    case Chip::kGateArray:
      return kChipLayoutGateArray;
    case Chip::kPsg:
      return kChipLayoutPsg;
    case Chip::kFdc:
      return kChipLayoutFdc;
    case Chip::kAsic:
      return kChipLayoutAsic;
  }
  return 0;
}

template <std::size_t N>
inline void write_u8s(Writer& w, const std::array<std::uint8_t, N>& a) {
  w.bytes(a.data(), a.size());
}

template <std::size_t N>
inline bool read_u8s(Reader& r, std::array<std::uint8_t, N>& out) {
  for (std::uint8_t& v : out) r.u8(v);
  return r.ok();
}

inline void write_crtc_state(Writer& w, const CrtcState& c) {
  w.u8(c.type);
  w.u8(c.reg_select);
  write_u8s(w, c.reg);
  w.u8(c.hcc);
  w.u8(c.vcc);
  w.u8(c.ra);
  w.u8(c.hsw);
  w.u8(c.vsw);
  w.u8(c.vta);
  w.u16(c.ma);
  w.u16(c.scanline);
}

inline bool read_crtc_state(Reader& r, CrtcState& out) {
  r.u8(out.type);
  r.u8(out.reg_select);
  read_u8s(r, out.reg);
  r.u8(out.hcc);
  r.u8(out.vcc);
  r.u8(out.ra);
  r.u8(out.hsw);
  r.u8(out.vsw);
  r.u8(out.vta);
  r.u16(out.ma);
  return r.u16(out.scanline);
}

inline void write_gate_array_state(Writer& w, const GateArrayState& g) {
  w.u8(g.mode);
  w.u8(g.requested_mode);
  w.u8(g.pen);
  w.u8(g.rom_config);
  w.u8(g.ram_config);
  w.u8(g.upper_rom);
  w.u8(g.sl_count);
  w.u8(g.hs_count);
  write_u8s(w, g.ink);
}

inline bool read_gate_array_state(Reader& r, GateArrayState& out) {
  r.u8(out.mode);
  r.u8(out.requested_mode);
  r.u8(out.pen);
  r.u8(out.rom_config);
  r.u8(out.ram_config);
  r.u8(out.upper_rom);
  r.u8(out.sl_count);
  r.u8(out.hs_count);
  return read_u8s(r, out.ink);
}

inline void write_psg_state(Writer& w, const PsgState& p) {
  write_u8s(w, p.reg);
  w.u8(p.reg_select);
}

inline bool read_psg_state(Reader& r, PsgState& out) {
  read_u8s(r, out.reg);
  return r.u8(out.reg_select);
}

inline void write_fdc_state(Writer& w, const FdcState& f) {
  w.u8(f.motor);
  write_u8s(w, f.track);
  write_u8s(w, f.present);
  w.zeros(3);
  for (std::uint64_t const generation : f.generation) w.u64(generation);
}

inline bool read_fdc_state(Reader& r, FdcState& out) {
  r.u8(out.motor);
  read_u8s(r, out.track);
  read_u8s(r, out.present);
  r.skip(3);
  for (std::uint64_t& generation : out.generation) r.u64(generation);
  return r.ok();
}

inline void write_asic_state(Writer& w, const AsicState& a) {
  w.u8(a.unlocked);
  w.u8(a.pri_line);
  w.zeros(2);
  // Layout 2 from here.
  w.u8(a.lock_pos);
  w.u8(a.page_on);
  w.u8(a.hscroll);
  w.u8(a.vscroll);
  w.u8(a.extend_border);
  w.u8(a.int_vector);
  w.u8(a.split_line);
  w.zeros(1);
  w.u16(a.split_addr);
  w.zeros(2);
  for (const AsicDmaState& d : a.dma) {
    w.u16(d.source);
    w.u16(d.loop_addr);
    w.u16(d.loops);
    w.u16(d.pause_ticks);
    w.u16(d.tick_cycles);
    w.u8(d.prescaler);
    w.u8(d.enabled);
    w.u8(d.irq);
    w.zeros(1);
  }
  for (const AsicSpriteState& s : a.sprite) {
    w.u16(s.x);
    w.u16(s.y);
    w.u8(s.mag_x);
    w.u8(s.mag_y);
  }
}

inline bool read_asic_state(Reader& r, AsicState& out) {
  r.u8(out.unlocked);
  r.u8(out.pri_line);
  r.skip(2);
  r.u8(out.lock_pos);
  r.u8(out.page_on);
  r.u8(out.hscroll);
  r.u8(out.vscroll);
  r.u8(out.extend_border);
  r.u8(out.int_vector);
  r.u8(out.split_line);
  r.skip(1);
  r.u16(out.split_addr);
  r.skip(2);
  for (AsicDmaState& d : out.dma) {
    r.u16(d.source);
    r.u16(d.loop_addr);
    r.u16(d.loops);
    r.u16(d.pause_ticks);
    r.u16(d.tick_cycles);
    r.u8(d.prescaler);
    r.u8(d.enabled);
    r.u8(d.irq);
    r.skip(1);
  }
  for (AsicSpriteState& s : out.sprite) {
    r.u16(s.x);
    r.u16(s.y);
    r.u8(s.mag_x);
    r.u8(s.mag_y);
  }
  return r.ok();
}

// The CHIP_GET reply after the status header: stamp, chip, a reserved byte,
// the layout of the block, the block. `c.chip` must be a known chip.
inline void write_chip_reply(Writer& w, const ChipState& c) {
  auto const chip = static_cast<Chip>(c.chip);
  write_stamp(w, c.stamp);
  w.u8(c.chip);
  w.u8(0);
  w.u16(chip_layout(chip));
  switch (chip) {
    case Chip::kCrtc:
      write_crtc_state(w, c.crtc);
      break;
    case Chip::kGateArray:
      write_gate_array_state(w, c.gate_array);
      break;
    case Chip::kPsg:
      write_psg_state(w, c.psg);
      break;
    case Chip::kFdc:
      write_fdc_state(w, c.fdc);
      break;
    case Chip::kAsic:
      write_asic_state(w, c.asic);
      break;
  }
}

// False when the reply is short, names a chip this code does not know, or
// has a layout older than the one this code reads.
inline bool read_chip_reply(Reader& r, ChipState& out, std::uint16_t& layout) {
  read_stamp(r, out.stamp);
  r.u8(out.chip);
  r.skip(1);
  if (!r.u16(layout) || !chip_known(out.chip)) return false;
  auto const chip = static_cast<Chip>(out.chip);
  if (layout < chip_layout(chip)) return false;
  switch (chip) {
    case Chip::kCrtc:
      return read_crtc_state(r, out.crtc);
    case Chip::kGateArray:
      return read_gate_array_state(r, out.gate_array);
    case Chip::kPsg:
      return read_psg_state(r, out.psg);
    case Chip::kFdc:
      return read_fdc_state(r, out.fdc);
    case Chip::kAsic:
      return read_asic_state(r, out.asic);
  }
  return false;
}

// Symbols (section 12).
struct Symbol {
  std::uint16_t addr = 0;
  std::string name;
};

inline constexpr std::size_t kMaxSymbolName = 255;

// Why a symbol's name is refused, or nullptr. A name is one token of a symbol
// file line, so it has no blanks and no control characters, and it is not
// empty.
inline const char* symbol_name_refusal(const std::string& name) {
  if (name.empty()) return "a symbol needs a name";
  if (name.size() > kMaxSymbolName) return "the name is longer than 255 bytes";
  for (char const c : name) {
    auto const byte = static_cast<unsigned char>(c);
    if (byte <= ' ' || byte == 0x7F) {
      return "a symbol name has no blanks and no control characters";
    }
    if (c == ';') return "a symbol name has no ';': it starts a comment";
  }
  return nullptr;
}

inline void write_symbol(Writer& w, const Symbol& s) {
  w.u16(s.addr);
  w.str(s.name);
}

inline bool read_symbol(Reader& r, Symbol& out) {
  r.u16(out.addr);
  return r.str(out.name);
}

// FB_INFO reply (section 12): the machine's canonical frame.
inline constexpr std::uint8_t kFbFormatRgb24 = 1;
inline constexpr std::uint8_t kFbTransportNone = 0;
// The frame ring, docs/protocol/fb-ring-v1.md.
inline constexpr std::uint8_t kFbTransportShm = 1;

struct FbInfo {
  std::uint16_t width = 0;
  std::uint16_t height = 0;
  std::uint8_t format = kFbFormatRgb24;
  std::uint8_t transport = kFbTransportNone;
  std::uint32_t stride = 0;  // bytes from one row to the next
  std::uint64_t fb_seq = 0;  // the ring's latest frame; 0 without a ring
  std::string shm_name;      // the ring's OS name; empty without a ring
};

inline void write_fb_info(Writer& w, const FbInfo& f) {
  w.u16(f.width);
  w.u16(f.height);
  w.u8(f.format);
  w.u8(f.transport);
  w.zeros(2);
  w.u32(f.stride);
  w.u64(f.fb_seq);
  w.str(f.shm_name);
}

inline bool read_fb_info(Reader& r, FbInfo& out) {
  r.u16(out.width);
  r.u16(out.height);
  r.u8(out.format);
  r.u8(out.transport);
  r.skip(2);
  r.u32(out.stride);
  r.u64(out.fb_seq);
  return r.str(out.shm_name);
}

// The slots of EVT_MEDIA_CHANGED (and of the media requests of slice 9).
enum class MediaSlot : std::uint8_t {
  kDriveA = 0,
  kDriveB = 1,
  kTape = 2,
  kCartridge = 3,
};
inline constexpr std::size_t kMediaSlots = 4;

// Media (section 12). A request that names a slot starts with it.
inline bool media_slot_known(std::uint8_t slot) { return slot < kMediaSlots; }

struct MediaInsertRequest {
  std::uint8_t slot = 0;
  std::uint8_t flags = 0;  // reserved: must be 0
  std::string path;
};

inline void write_media_insert_request(Writer& w, const MediaInsertRequest& m) {
  w.u8(m.slot);
  w.u8(m.flags);
  w.zeros(2);
  w.str(m.path);
}

inline bool read_media_insert_request(Reader& r, MediaInsertRequest& out) {
  r.u8(out.slot);
  r.u8(out.flags);
  r.skip(2);
  return r.str(out.path);
}

// MEDIA_EJECT and MEDIA_INFO: the slot and three reserved bytes.
inline void write_media_slot_request(Writer& w, std::uint8_t slot) {
  w.u8(slot);
  w.zeros(3);
}

inline bool read_media_slot_request(Reader& r, std::uint8_t& slot) {
  r.u8(slot);
  return r.skip(3);
}

// MEDIA_EJECT reply flags.
inline constexpr std::uint8_t kMediaEjectUnsaved = 1U << 0;

struct MediaEjected {
  std::uint64_t generation = 0;
  std::uint8_t flags = 0;
  std::string saved_as;  // the disc's writes went here, not to its own file
};

inline void write_media_ejected(Writer& w, const MediaEjected& m) {
  w.u64(m.generation);
  w.u8(m.flags);
  w.zeros(3);
  w.str(m.saved_as);
}

inline bool read_media_ejected(Reader& r, MediaEjected& out) {
  out = MediaEjected{};
  if (!r.u64(out.generation)) return false;
  if (r.remaining() == 0) return true;  // an older core
  r.u8(out.flags);
  r.skip(3);
  return r.str(out.saved_as);
}

// The tape deck: the last fields of MEDIA_INFO for the tape slot, and the
// whole reply to TAPE_CONTROL.
struct TapeState {
  std::uint8_t playing = 0;  // PLAY is pressed
  std::uint8_t motor = 0;    // the motor relay is closed
  std::uint32_t block = 0;   // the block the deck is at
  std::uint32_t blocks = 0;  // blocks in the image
};

inline void write_tape_state(Writer& w, const TapeState& t) {
  w.u8(t.playing);
  w.u8(t.motor);
  w.zeros(2);
  w.u32(t.block);
  w.u32(t.blocks);
}

inline bool read_tape_state(Reader& r, TapeState& out) {
  r.u8(out.playing);
  r.u8(out.motor);
  r.skip(2);
  r.u32(out.block);
  return r.u32(out.blocks);
}

// SCOPE_READ returns bounded snapshots ordered oldest to newest. Each
// sequence is the next sample number, so a short reply still has a time axis.
enum class Scope : std::uint8_t { kPsg = 1, kTape = 2 };
struct ScopeRequest {
  Scope kind = Scope::kPsg;
  std::uint16_t limit = 0;  // 0 takes the full ring
  std::uint32_t first_block = 0;
};
inline void write_scope_request(Writer& w, const ScopeRequest& q) {
  w.u8(static_cast<std::uint8_t>(q.kind));
  w.u8(0);
  w.u16(q.limit);
  w.u32(q.first_block);
}
inline bool read_scope_request(Reader& r, ScopeRequest& q) {
  std::uint8_t id = 0, flags = 0;
  if (!r.u8(id) || !r.u8(flags) || !r.u16(q.limit) || !r.u32(q.first_block) ||
      r.remaining() || flags)
    return false;
  q.kind = static_cast<Scope>(id);
  return q.kind == Scope::kTape || (q.kind == Scope::kPsg && !q.first_block);
}
inline constexpr unsigned kScopePage = 256;
struct ScopeReply {
  Stamp stamp;
  Scope kind = Scope::kPsg;
  std::uint64_t end = 0, other_end = 0;
  // PSG: 1 MHz packed levels, 6 bytes of ranges per frame (min,max for A,B,C).
  std::array<std::uint8_t, 16> regs{};
  std::uint8_t level = 0, step = 0, attack = 0, direction = 0;
  std::vector<std::uint16_t> wave;
  std::vector<std::uint8_t> history;
  // Tape: 50 Hz levels, decoded bits and one page of CDT block offsets.
  TapeState deck;
  std::uint32_t first_block = 0;
  std::vector<std::uint32_t> offsets;
  std::vector<std::uint8_t> raw, bits;
};

inline void write_scope_reply(Writer& w, const ScopeReply& s) {
  write_stamp(w, s.stamp);
  w.u8(static_cast<std::uint8_t>(s.kind));
  w.u64(s.end);
  w.u64(s.other_end);
  if (s.kind == Scope::kPsg) {
    w.bytes(s.regs.data(), s.regs.size());
    w.u8(s.level);
    w.u8(s.step);
    w.u8(s.attack);
    w.u8(s.direction);
    w.u16(static_cast<std::uint16_t>(s.wave.size()));
    w.u16(static_cast<std::uint16_t>(s.history.size() / 6));
    for (auto v : s.wave) w.u16(v);
    for (auto v : s.history) w.u8(v);
  } else {
    write_tape_state(w, s.deck);
    w.u32(s.first_block);
    w.u16(static_cast<std::uint16_t>(s.offsets.size()));
    w.u16(static_cast<std::uint16_t>(s.raw.size()));
    w.u16(static_cast<std::uint16_t>(s.bits.size()));
    for (auto v : s.offsets) w.u32(v);
    for (auto v : s.raw) w.u8(v);
    for (auto v : s.bits) w.u8(v);
  }
}

inline bool read_scope_reply(Reader& r, const ScopeRequest& q, ScopeReply& s) {
  std::uint8_t id = 0;
  if (!read_stamp(r, s.stamp) || !r.u8(id) ||
      id != static_cast<std::uint8_t>(q.kind) || !r.u64(s.end) ||
      !r.u64(s.other_end))
    return false;
  s.kind = q.kind;
  std::uint16_t n = 0, m = 0;
  const auto fits = [&] {
    return n <= s.end && m <= s.other_end &&
           (!q.limit || (n <= q.limit && m <= q.limit));
  };
  if (q.kind == Scope::kPsg) {
    for (auto& v : s.regs) r.u8(v);
    r.u8(s.level);
    r.u8(s.step);
    r.u8(s.attack);
    r.u8(s.direction);
    if (!r.u16(n) || !r.u16(m) || n > 40000 || m > 512 || !fits() ||
        s.level > 31 || s.step > 31 || s.attack > 1 ||
        (s.direction > 1 && s.direction != 255))
      return false;
    s.wave.resize(n);
    s.history.resize(6u * m);
    for (auto& v : s.wave)
      if (!r.u16(v) || v > 32767) return false;
    for (auto& v : s.history)
      if (!r.u8(v) || v > 15) return false;
  } else {
    std::uint16_t count = 0;
    if (!read_tape_state(r, s.deck) || !r.u32(s.first_block) ||
        s.first_block != q.first_block || !r.u16(count) || count > kScopePage ||
        s.first_block > s.deck.blocks ||
        count > s.deck.blocks - s.first_block || !r.u16(n) || !r.u16(m) ||
        n > 128 || m > 200 || !fits() || s.deck.motor > 1 ||
        s.deck.playing > 1 ||
        (s.deck.blocks ? s.deck.block >= s.deck.blocks : s.deck.block != 0))
      return false;
    s.offsets.resize(count);
    s.raw.resize(n);
    s.bits.resize(m);
    for (auto& v : s.offsets)
      if (!r.u32(v)) return false;
    for (auto& v : s.raw)
      if (!r.u8(v)) return false;
    for (auto& v : s.bits)
      if (!r.u8(v) || v > 1) return false;
  }
  return !r.remaining();
}

// The cartridge port: the last fields of MEDIA_INFO for the cartridge slot.
struct CartridgeState {
  std::uint8_t block = 0;  // the .xpr block the cartridge banks index (0-2;
                           // .cpr or when nothing is loaded)
  std::uint8_t banks = 0;  // pages the image was allocated with: 0 when none,
                           // 32 for a .cpr or a one-block .xpr, 96 for a
                           // larger one
  std::uint16_t reserved = 0;
};

inline void write_cartridge_state(Writer& w, const CartridgeState& c) {
  w.u8(c.block);
  w.u8(c.banks);
  w.zeros(2);
}

inline bool read_cartridge_state(Reader& r, CartridgeState& out) {
  r.u8(out.block);
  r.u8(out.banks);
  return r.skip(2);
}

// MEDIA_INFO flags.
inline constexpr std::uint8_t kMediaFlagWriteProtected = 1U << 0;
inline constexpr std::uint8_t kMediaFlagUnsaved = 1U << 1;
inline constexpr std::uint8_t kMediaFlagFlux = 1U << 2;

struct MediaInfo {
  std::uint8_t slot = 0;
  std::uint8_t present = 0;
  std::uint8_t flags = 0;
  std::uint64_t generation = 0;
  std::string path;     // empty if unknown
  TapeState tape;       // on the wire for the tape slot only
  CartridgeState cart;  // on the wire for the cartridge slot only
};

inline void write_media_info(Writer& w, const MediaInfo& m) {
  w.u8(m.slot);
  w.u8(m.present);
  w.u8(m.flags);
  w.u8(0);
  w.u64(m.generation);
  w.str(m.path);
  if (m.slot == static_cast<std::uint8_t>(MediaSlot::kTape)) {
    write_tape_state(w, m.tape);
  }
  if (m.slot == static_cast<std::uint8_t>(MediaSlot::kCartridge)) {
    write_cartridge_state(w, m.cart);
  }
}

inline bool read_media_info(Reader& r, MediaInfo& out) {
  r.u8(out.slot);
  r.u8(out.present);
  r.u8(out.flags);
  r.skip(1);
  r.u64(out.generation);
  if (!r.str(out.path)) return false;
  // The slot-specific fields a reply does not carry read back zeroed, not
  // left over from whatever the struct held.
  out.tape = TapeState{};
  out.cart = CartridgeState{};
  if (out.slot == static_cast<std::uint8_t>(MediaSlot::kTape)) {
    if (!read_tape_state(r, out.tape)) return false;
  }
  if (out.slot == static_cast<std::uint8_t>(MediaSlot::kCartridge)) {
    if (!read_cartridge_state(r, out.cart)) return false;
  }
  return true;
}

enum class TapeAction : std::uint8_t {
  kStop = 0,
  kPlay = 1,
  kRewind = 2,
  kSeek = 3,
};

inline bool tape_action_known(std::uint8_t action) {
  return action <= static_cast<std::uint8_t>(TapeAction::kSeek);
}

struct TapeControlRequest {
  std::uint8_t action = 0;  // raw; the server checks it names a TapeAction
  std::uint32_t block = 0;  // kSeek: the block to go to
};

inline void write_tape_control_request(Writer& w, const TapeControlRequest& t) {
  w.u8(t.action);
  w.zeros(3);
  w.u32(t.block);
}

inline bool read_tape_control_request(Reader& r, TapeControlRequest& out) {
  r.u8(out.action);
  r.skip(3);
  return r.u32(out.block);
}

// Snapshots (section 12).
inline constexpr std::uint8_t kSnapshotFlagStayPaused = 1U << 0;

struct SnapshotLoadRequest {
  std::uint8_t flags = 0;
  std::string path;
};

inline void write_snapshot_load_request(Writer& w,
                                        const SnapshotLoadRequest& s) {
  w.u8(s.flags);
  w.zeros(3);
  w.str(s.path);
}

inline bool read_snapshot_load_request(Reader& r, SnapshotLoadRequest& out) {
  r.u8(out.flags);
  r.skip(3);
  return r.str(out.path);
}

// Configuration (section 12).
inline constexpr std::uint8_t kConfigFlagPending = 1U << 0;

struct ConfigValue {
  bool has_pending = false;  // a different value is staged
  std::string value;
  std::string pending;  // empty unless has_pending
};

inline void write_config_value(Writer& w, const ConfigValue& c) {
  w.u8(c.has_pending ? kConfigFlagPending : 0);
  w.zeros(3);
  w.str(c.value);
  w.str(c.has_pending ? c.pending : std::string());
}

inline bool read_config_value(Reader& r, ConfigValue& out) {
  std::uint8_t flags = 0;
  r.u8(flags);
  r.skip(3);
  r.str(out.value);
  out.has_pending = (flags & kConfigFlagPending) != 0;
  return r.str(out.pending);
}

// What a CONFIG_SET did.
enum class ConfigEffect : std::uint8_t {
  kNow = 0,        // applied
  kNextFrame = 1,  // the main loop applies it on its next frame
  kStaged = 2,     // waits for CONFIG_APPLY
};

struct ConfigSetRequest {
  std::string key;
  std::string value;
};

inline void write_config_set_request(Writer& w, const ConfigSetRequest& c) {
  w.str(c.key);
  w.str(c.value);
}

inline bool read_config_set_request(Reader& r, ConfigSetRequest& out) {
  r.str(out.key);
  return r.str(out.value);
}

struct HelloRequest {
  std::uint16_t client_minor = 0;
  std::uint8_t role = 0;        // raw; the server validates it
  std::uint32_t max_frame = 0;  // 0 = kMaxServerFrame
  std::uint64_t want_caps = 0;
  std::string client_name;
};

inline bool read_hello_request(Reader& r, HelloRequest& out) {
  r.u16(out.client_minor);
  r.u8(out.role);
  r.skip(1);
  r.u32(out.max_frame);
  r.u64(out.want_caps);
  return r.str(out.client_name);
}

inline void write_hello_request(Writer& w, const HelloRequest& h) {
  w.u16(h.client_minor);
  w.u8(h.role);
  w.u8(0);
  w.u32(h.max_frame);
  w.u64(h.want_caps);
  w.str(h.client_name);
}

struct HelloReply {
  std::uint16_t server_minor = kVersionMinor;
  Role role = Role::kObserver;
  std::uint32_t max_frame = kMaxServerFrame;
  std::uint64_t caps = kServerCaps;
  std::uint32_t client_id = 0;
  std::uint32_t pid = 0;
  std::string server_version;
  MachineInfo machine;
};

inline void write_hello_reply(Writer& w, const HelloReply& h) {
  w.u16(h.server_minor);
  w.u8(static_cast<std::uint8_t>(h.role));
  w.u8(0);
  w.u32(h.max_frame);
  w.u64(h.caps);
  w.u32(h.client_id);
  w.u32(h.pid);
  w.str(h.server_version);
  write_machine_info(w, h.machine);
}

inline bool read_hello_reply(Reader& r, HelloReply& out) {
  std::uint8_t role = 0;
  r.u16(out.server_minor);
  r.u8(role);
  r.skip(1);
  r.u32(out.max_frame);
  r.u64(out.caps);
  r.u32(out.client_id);
  r.u32(out.pid);
  r.str(out.server_version);
  out.role = role == 1 ? Role::kController : Role::kObserver;
  return read_machine_info(r, out.machine);
}

}  // namespace kcpc
