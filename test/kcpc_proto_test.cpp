// konCePCja — tests for the KCPC binary protocol codec (beads-3o1.1).
//
// The codec is the part of the server that reads bytes a client chose, so the
// property pinned hardest here is that a short, oversized or hostile payload
// is refused without a single read past the bytes that arrived. Buffers are
// heap vectors sized exactly, so AddressSanitizer flags any such read.

#include "kcpc/kcpc_proto.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

namespace {

using kcpc::Reader;
using kcpc::Writer;

std::vector<std::uint8_t> header_bytes(std::uint8_t version, std::uint8_t kind,
                                       std::uint16_t opcode, std::uint32_t id,
                                       std::uint32_t length) {
  Writer w;
  w.bytes(kcpc::kMagic, sizeof(kcpc::kMagic));
  w.u8(version);
  w.u8(kind);
  w.u16(opcode);
  w.u32(id);
  w.u32(length);
  return w.take();
}

}  // namespace

TEST(KcpcCodec, WritesLittleEndian) {
  Writer w;
  w.u8(0x11);
  w.u16(0x2233);
  w.u32(0x44556677);
  w.u64(0x8899AABBCCDDEEFFULL);
  std::vector<std::uint8_t> const expected = {0x11, 0x33, 0x22, 0x77, 0x66,
                                              0x55, 0x44, 0xFF, 0xEE, 0xDD,
                                              0xCC, 0xBB, 0xAA, 0x99, 0x88};
  EXPECT_EQ(w.data(), expected);
}

TEST(KcpcCodec, RoundTripsEveryFieldType) {
  Writer w;
  w.u8(0xFE);
  w.u16(0xBEEF);
  w.u32(0xDEADBEEF);
  w.u64(0x0123456789ABCDEFULL);
  w.i16(-2);
  w.i32(INT32_MIN);
  EXPECT_TRUE(w.str("koncepcja-gui 6.5.0"));
  EXPECT_TRUE(w.str(""));
  const std::uint8_t tail[] = {1, 2, 3};
  w.bytes(tail, sizeof(tail));

  Reader r(w.data());
  std::uint8_t a = 0;
  std::uint16_t b = 0;
  std::uint32_t c = 0;
  std::uint64_t d = 0;
  std::int16_t e = 0;
  std::int32_t f = 0;
  std::string s;
  std::string empty = "x";
  std::vector<std::uint8_t> rest;
  EXPECT_TRUE(r.u8(a));
  EXPECT_TRUE(r.u16(b));
  EXPECT_TRUE(r.u32(c));
  EXPECT_TRUE(r.u64(d));
  EXPECT_TRUE(r.i16(e));
  EXPECT_TRUE(r.i32(f));
  EXPECT_TRUE(r.str(s));
  EXPECT_TRUE(r.str(empty));
  EXPECT_TRUE(r.bytes(rest));
  EXPECT_EQ(a, 0xFE);
  EXPECT_EQ(b, 0xBEEF);
  EXPECT_EQ(c, 0xDEADBEEFU);
  EXPECT_EQ(d, 0x0123456789ABCDEFULL);
  EXPECT_EQ(e, -2);
  EXPECT_EQ(f, INT32_MIN);
  EXPECT_EQ(s, "koncepcja-gui 6.5.0");
  EXPECT_EQ(empty, "");
  EXPECT_EQ(rest, (std::vector<std::uint8_t>{1, 2, 3}));
  EXPECT_TRUE(r.ok());
  EXPECT_EQ(r.remaining(), 0U);
}

// Each integer width, with every possible shortfall: the read fails and the
// output is left alone.
TEST(KcpcCodec, TruncatedIntegersAreRejected) {
  for (std::size_t width : {1U, 2U, 4U, 8U}) {
    for (std::size_t have = 0; have < width; ++have) {
      std::vector<std::uint8_t> const buf(have, 0xFF);
      Reader r(buf);
      std::uint8_t v8 = 0x5A;
      std::uint16_t v16 = 0x5A5A;
      std::uint32_t v32 = 0x5A5A5A5A;
      std::uint64_t v64 = 0x5A5A5A5A5A5A5A5AULL;
      bool ok = true;
      switch (width) {
        case 1:
          ok = r.u8(v8);
          break;
        case 2:
          ok = r.u16(v16);
          break;
        case 4:
          ok = r.u32(v32);
          break;
        default:
          ok = r.u64(v64);
          break;
      }
      EXPECT_FALSE(ok) << "width " << width << " with " << have << " bytes";
      EXPECT_FALSE(r.ok());
      EXPECT_EQ(v8, 0x5A);
      EXPECT_EQ(v16, 0x5A5A);
      EXPECT_EQ(v32, 0x5A5A5A5AU);
      EXPECT_EQ(v64, 0x5A5A5A5A5A5A5A5AULL);
    }
  }
}

// A str whose count says more than the payload holds: the classic length
// field attack. Nothing may be copied.
TEST(KcpcCodec, OversizedStrLengthIsRejected) {
  // Count 0xFFFF, three bytes present.
  std::vector<std::uint8_t> const lying = {0xFF, 0xFF, 'a', 'b', 'c'};
  Reader r(lying);
  std::string s = "untouched";
  EXPECT_FALSE(r.str(s));
  EXPECT_FALSE(r.ok());
  EXPECT_EQ(s, "untouched");

  // Off by one: count 4, three bytes present.
  std::vector<std::uint8_t> const short_by_one = {0x04, 0x00, 'a', 'b', 'c'};
  Reader r2(short_by_one);
  EXPECT_FALSE(r2.str(s));
  EXPECT_EQ(s, "untouched");

  // The count itself is cut in half.
  std::vector<std::uint8_t> const half_count = {0x03};
  Reader r3(half_count);
  EXPECT_FALSE(r3.str(s));
  EXPECT_EQ(s, "untouched");

  // Exactly enough is fine.
  std::vector<std::uint8_t> const exact = {0x03, 0x00, 'a', 'b', 'c'};
  Reader r4(exact);
  EXPECT_TRUE(r4.str(s));
  EXPECT_EQ(s, "abc");
}

// One failed read poisons the reader: a parser can read a whole payload and
// check once, and can never continue from a misaligned position.
TEST(KcpcCodec, FailureIsSticky) {
  std::vector<std::uint8_t> const buf = {0x01, 0x02, 0x03};
  Reader r(buf);
  std::uint32_t big = 0;
  std::uint8_t small = 0x77;
  std::vector<std::uint8_t> rest = {9};
  EXPECT_FALSE(r.u32(big));
  EXPECT_FALSE(r.u8(small)) << "three bytes are left, but the reader failed";
  EXPECT_FALSE(r.skip(1));
  EXPECT_FALSE(r.bytes(rest));
  EXPECT_EQ(small, 0x77);
  EXPECT_EQ(rest, (std::vector<std::uint8_t>{9}));
  EXPECT_EQ(r.remaining(), 0U);
}

TEST(KcpcCodec, EmptyPayloadReadsNothing) {
  Reader r(nullptr, 0);
  std::uint8_t v = 0;
  std::vector<std::uint8_t> rest = {1};
  EXPECT_TRUE(r.bytes(rest)) << "`bytes` of an empty payload is empty";
  EXPECT_TRUE(rest.empty());
  EXPECT_FALSE(r.u8(v));
}

TEST(KcpcCodec, SkipIsBoundsChecked) {
  std::vector<std::uint8_t> const buf(4, 0);
  Reader r(buf);
  EXPECT_TRUE(r.skip(4));
  EXPECT_TRUE(r.skip(0));
  EXPECT_FALSE(r.skip(1));
  // A skip count near SIZE_MAX must not wrap the position.
  Reader r2(buf);
  EXPECT_TRUE(r2.skip(1));
  EXPECT_FALSE(r2.skip(SIZE_MAX));
}

TEST(KcpcCodec, StrLongerThanTheCountCanSayIsCut) {
  Writer w;
  EXPECT_FALSE(w.str(std::string(70000, 'x')));
  EXPECT_EQ(w.size(), 2U + 0xFFFFU);
  Reader r(w.data());
  std::string s;
  EXPECT_TRUE(r.str(s));
  EXPECT_EQ(s.size(), 0xFFFFU);
  EXPECT_EQ(r.remaining(), 0U);
}

TEST(KcpcHeader, RoundTrips) {
  std::vector<std::uint8_t> const payload = {0xAA, 0xBB, 0xCC};
  std::vector<std::uint8_t> const frame =
      kcpc::encode_frame(kcpc::Kind::kResponse, 0x0211, 0xCAFEF00D, payload);
  ASSERT_EQ(frame.size(), kcpc::kHeaderSize + payload.size());
  // The magic is the ASCII text a hexdump shows.
  EXPECT_EQ(std::string(frame.begin(), frame.begin() + 4), "KCPC");

  kcpc::FrameHeader h;
  ASSERT_EQ(kcpc::parse_header(frame.data(), kcpc::kMaxRequestPayload, h),
            kcpc::HeaderError::kOk);
  EXPECT_EQ(h.version, kcpc::kVersionMajor);
  EXPECT_EQ(h.kind, static_cast<std::uint8_t>(kcpc::Kind::kResponse));
  EXPECT_EQ(h.opcode, 0x0211);
  EXPECT_EQ(h.id, 0xCAFEF00DU);
  EXPECT_EQ(h.length, 3U);
}

// The byte-by-byte example of the design document, section 14: a PING request
// with id 2.
TEST(KcpcHeader, MatchesTheDocumentedBytes) {
  std::vector<std::uint8_t> const expected = {
      0x4B, 0x43, 0x50, 0x43, 0x00, 0x01, 0x02, 0x00,
      0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
  EXPECT_EQ(kcpc::encode_frame(kcpc::Kind::kRequest,
                               static_cast<std::uint16_t>(kcpc::Opcode::kPing),
                               2, {}),
            expected);
}

TEST(KcpcHeader, RejectsBadMagic) {
  // What a text IPC client would send to this port by mistake.
  const char* const text = "ping\nping\nping\n.";
  kcpc::FrameHeader h;
  h.id = 77;
  EXPECT_EQ(kcpc::parse_header(reinterpret_cast<const std::uint8_t*>(text),
                               kcpc::kMaxRequestPayload, h),
            kcpc::HeaderError::kBadMagic);
  EXPECT_EQ(h.id, 77U) << "the header is filled only on success";
}

TEST(KcpcHeader, RejectsWrongMajor) {
  kcpc::FrameHeader h;
  std::vector<std::uint8_t> const raw = header_bytes(1, 1, 2, 1, 0);
  EXPECT_EQ(kcpc::parse_header(raw.data(), kcpc::kMaxRequestPayload, h),
            kcpc::HeaderError::kBadVersion);
  EXPECT_EQ(kcpc::header_error_status(kcpc::HeaderError::kBadVersion),
            kcpc::Status::kUnsupportedVersion);
}

TEST(KcpcHeader, RejectsUnknownKind) {
  kcpc::FrameHeader h;
  for (std::uint8_t kind : {0, 4, 255}) {
    std::vector<std::uint8_t> const raw = header_bytes(0, kind, 2, 1, 0);
    EXPECT_EQ(kcpc::parse_header(raw.data(), kcpc::kMaxRequestPayload, h),
              kcpc::HeaderError::kBadKind)
        << "kind " << static_cast<int>(kind);
  }
  EXPECT_EQ(kcpc::header_error_status(kcpc::HeaderError::kBadKind),
            kcpc::Status::kBadFrame);
}

// A length above 1 MiB is refused from the header alone, before anyone
// allocates or reads a payload.
TEST(KcpcHeader, RejectsLengthAboveOneMebibyte) {
  kcpc::FrameHeader h;
  std::vector<std::uint8_t> const at_limit = header_bytes(0, 1, 2, 1, 1U << 20);
  EXPECT_EQ(kcpc::parse_header(at_limit.data(), kcpc::kMaxRequestPayload, h),
            kcpc::HeaderError::kOk);
  for (std::uint32_t length : {(1U << 20) + 1, 0x7FFFFFFFU, 0xFFFFFFFFU}) {
    std::vector<std::uint8_t> const raw = header_bytes(0, 1, 2, 1, length);
    EXPECT_EQ(kcpc::parse_header(raw.data(), kcpc::kMaxRequestPayload, h),
              kcpc::HeaderError::kTooLarge)
        << "length " << length;
  }
  EXPECT_EQ(kcpc::header_error_status(kcpc::HeaderError::kTooLarge),
            kcpc::Status::kBadFrame);
}

// The first thing wrong is the one reported: bad magic wins over everything
// after it, so a client on the wrong port is told so.
TEST(KcpcHeader, ReportsTheFirstFault) {
  std::vector<std::uint8_t> raw = header_bytes(9, 9, 2, 1, 0xFFFFFFFFU);
  kcpc::FrameHeader h;
  EXPECT_EQ(kcpc::parse_header(raw.data(), kcpc::kMaxRequestPayload, h),
            kcpc::HeaderError::kBadVersion);
  raw[0] = 'X';
  EXPECT_EQ(kcpc::parse_header(raw.data(), kcpc::kMaxRequestPayload, h),
            kcpc::HeaderError::kBadMagic);
}

TEST(KcpcPayloads, ErrorPayloadIsStatusThenMessage) {
  std::vector<std::uint8_t> const p =
      kcpc::error_payload(kcpc::Status::kTooManyClients, "full");
  std::vector<std::uint8_t> const expected = {0x04, 0x00, 0x00, 0x00, 0x04,
                                              0x00, 'f',  'u',  'l',  'l'};
  EXPECT_EQ(p, expected);
}

TEST(KcpcPayloads, StampIsTwelveBytes) {
  Writer w;
  kcpc::write_stamp(w, {298, true});
  std::vector<std::uint8_t> const expected = {0x2A, 0x01, 0, 0, 0, 0,
                                              0,    0,    1, 0, 0, 0};
  EXPECT_EQ(w.data(), expected);
  Reader r(w.data());
  kcpc::Stamp s;
  EXPECT_TRUE(kcpc::read_stamp(r, s));
  EXPECT_EQ(s.frame, 298U);
  EXPECT_TRUE(s.paused);
}

TEST(KcpcPayloads, HelloRequestRoundTripsAndRejectsEveryTruncation) {
  kcpc::HelloRequest in;
  in.client_minor = 0;
  in.role = 1;
  in.max_frame = 1U << 20;
  in.want_caps = kcpc::kCapMachineRead | kcpc::kCapEvents;
  in.client_name = "py";
  Writer w;
  kcpc::write_hello_request(w, in);
  // Section 14 shows this payload as 20 bytes.
  ASSERT_EQ(w.size(), 20U);

  Reader r(w.data());
  kcpc::HelloRequest out;
  ASSERT_TRUE(kcpc::read_hello_request(r, out));
  EXPECT_EQ(out.role, 1);
  EXPECT_EQ(out.max_frame, 1U << 20);
  EXPECT_EQ(out.want_caps, in.want_caps);
  EXPECT_EQ(out.client_name, "py");

  for (std::size_t cut = 0; cut < w.size(); ++cut) {
    std::vector<std::uint8_t> const part(w.data().begin(),
                                         w.data().begin() + cut);
    Reader short_reader(part);
    kcpc::HelloRequest ignored;
    EXPECT_FALSE(kcpc::read_hello_request(short_reader, ignored))
        << "HELLO cut to " << cut << " bytes was accepted";
  }
}

TEST(KcpcPayloads, HelloReplyRoundTrips) {
  kcpc::HelloReply in;
  in.max_frame = 123456;
  in.caps = kcpc::kCapMachineRead;
  in.client_id = 7;
  in.pid = 4242;
  in.server_version = "v6.5.0";
  in.machine.model = 3;
  in.machine.crtc_type = 3;
  in.machine.effective_tier = 1;
  in.machine.flags = kcpc::kMachineFlagHeadless | kcpc::kMachineFlagAsic;
  in.machine.ram_bytes = 576U * 1024U;
  in.machine.rom_slots = 0x81;
  in.machine.stamp = {1000, false};
  Writer w;
  kcpc::write_hello_reply(w, in);

  Reader r(w.data());
  kcpc::HelloReply out;
  ASSERT_TRUE(kcpc::read_hello_reply(r, out));
  EXPECT_EQ(r.remaining(), 0U);
  EXPECT_EQ(out.role, kcpc::Role::kObserver);
  EXPECT_EQ(out.max_frame, 123456U);
  EXPECT_EQ(out.caps, kcpc::kCapMachineRead);
  EXPECT_EQ(out.client_id, 7U);
  EXPECT_EQ(out.pid, 4242U);
  EXPECT_EQ(out.server_version, "v6.5.0");
  EXPECT_EQ(out.machine.model, 3);
  EXPECT_EQ(out.machine.crtc_type, 3);
  EXPECT_EQ(out.machine.effective_tier, 1);
  EXPECT_EQ(out.machine.flags, 3);
  EXPECT_EQ(out.machine.ram_bytes, 576U * 1024U);
  EXPECT_EQ(out.machine.rom_slots, 0x81U);
  EXPECT_EQ(out.machine.stamp.frame, 1000U);
  EXPECT_FALSE(out.machine.stamp.paused);
}

// A later minor version may append fields; a reader must ignore what follows
// the fields it knows (section 4, "Growing a payload").
TEST(KcpcPayloads, TrailingBytesAreIgnored) {
  Writer w;
  kcpc::MachineInfo in;
  in.model = 2;
  in.ram_bytes = 128U * 1024U;
  kcpc::write_machine_info(w, in);
  w.u32(0xFEEDFACE);  // a field from the future
  Reader r(w.data());
  kcpc::MachineInfo out;
  EXPECT_TRUE(kcpc::read_machine_info(r, out));
  EXPECT_EQ(out.ram_bytes, 128U * 1024U);
  EXPECT_EQ(r.remaining(), 4U);
}

// ---- Slice 2: the machine reads (beads-3o1.2) ----------------------------

// Section 12: twelve 16-bit registers, six bytes, two reserved zero bytes.
TEST(KcpcProto, RegisterBlockIs32BytesInWireOrder) {
  kcpc::Regs in;
  in.af = 0x0102;
  in.bc = 0x0304;
  in.de = 0x0506;
  in.hl = 0x0708;
  in.ix = 0x090A;
  in.iy = 0x0B0C;
  in.sp = 0x0D0E;
  in.pc = 0x0F10;
  in.af_alt = 0x1112;
  in.bc_alt = 0x1314;
  in.de_alt = 0x1516;
  in.hl_alt = 0x1718;
  in.i = 0x19;
  in.r = 0x1A;
  in.iff1 = 0x1B;
  in.iff2 = 0x1C;
  in.im = 0x1D;
  in.halt = 0x1E;
  kcpc::Writer w;
  kcpc::write_regs(w, in);
  ASSERT_EQ(w.size(), kcpc::kRegsSize);
  // Every field is one more than the one before, low byte first, so the block
  // reads 02 01 04 03 ... 18 17, then 19 .. 1E, then the two reserved zeros.
  for (std::size_t field = 0; field < 12; ++field) {
    EXPECT_EQ(w.data()[field * 2], 2 * field + 2) << "field " << field;
    EXPECT_EQ(w.data()[(field * 2) + 1], 2 * field + 1) << "field " << field;
  }
  for (std::size_t i = 24; i < 30; ++i) EXPECT_EQ(w.data()[i], i + 1);
  EXPECT_EQ(w.data()[30], 0);
  EXPECT_EQ(w.data()[31], 0);

  kcpc::Reader r(w.data());
  kcpc::Regs out;
  ASSERT_TRUE(kcpc::read_regs(r, out));
  EXPECT_EQ(r.remaining(), 0U);
  EXPECT_EQ(out.af, in.af);
  EXPECT_EQ(out.iy, in.iy);
  EXPECT_EQ(out.pc, in.pc);
  EXPECT_EQ(out.af_alt, in.af_alt);
  EXPECT_EQ(out.hl_alt, in.hl_alt);
  EXPECT_EQ(out.i, in.i);
  EXPECT_EQ(out.r, in.r);
  EXPECT_EQ(out.iff1, in.iff1);
  EXPECT_EQ(out.iff2, in.iff2);
  EXPECT_EQ(out.im, in.im);
  EXPECT_EQ(out.halt, in.halt);

  kcpc::Reader cut(w.data().data(), kcpc::kRegsSize - 1);
  EXPECT_FALSE(kcpc::read_regs(cut, out));
}

TEST(KcpcProto, MemInfoRoundTrips) {
  kcpc::MemInfo in;
  in.ram_bytes = 0x00090000;
  in.ram_config = 0xC4;
  in.rom_config = 0x8D;
  in.upper_rom = 7;
  in.rom_slots = 0x80000081;
  in.stamp = {0x0102030405060708ULL, true};
  kcpc::Writer w;
  kcpc::write_mem_info(w, in);
  ASSERT_EQ(w.size(), 24U);  // u32, 3 x u8, reserved, u32, stamp
  EXPECT_EQ(w.data()[7], 0) << "reserved";
  kcpc::Reader r(w.data());
  kcpc::MemInfo out;
  ASSERT_TRUE(kcpc::read_mem_info(r, out));
  EXPECT_EQ(out.ram_bytes, in.ram_bytes);
  EXPECT_EQ(out.ram_config, in.ram_config);
  EXPECT_EQ(out.rom_config, in.rom_config);
  EXPECT_EQ(out.upper_rom, in.upper_rom);
  EXPECT_EQ(out.rom_slots, in.rom_slots);
  EXPECT_EQ(out.stamp.frame, in.stamp.frame);
  EXPECT_TRUE(out.stamp.paused);
}

TEST(KcpcProto, MemReadRequestIs12Bytes) {
  kcpc::MemReadRequest in;
  in.space = 4;
  in.bank = 0x0107;
  in.addr = 0x00012345;
  in.len = 0x00ABCDEF;
  kcpc::Writer w;
  kcpc::write_mem_read_request(w, in);
  const std::vector<std::uint8_t> expected = {
      0x04, 0x00, 0x07, 0x01, 0x45, 0x23, 0x01, 0x00, 0xEF, 0xCD, 0xAB, 0x00};
  EXPECT_EQ(w.data(), expected);
  kcpc::Reader r(w.data());
  kcpc::MemReadRequest out;
  ASSERT_TRUE(kcpc::read_mem_read_request(r, out));
  EXPECT_EQ(out.space, in.space);
  EXPECT_EQ(out.bank, in.bank);
  EXPECT_EQ(out.addr, in.addr);
  EXPECT_EQ(out.len, in.len);
  kcpc::Reader cut(w.data().data(), 11);
  EXPECT_FALSE(kcpc::read_mem_read_request(cut, out));
}

// addr + len must not pass the end of the space, and the check itself must
// not wrap for any pair of 32-bit values.
TEST(KcpcProto, MemRangeNeverWraps) {
  EXPECT_TRUE(kcpc::mem_range_ok(0, 0x10000, 0x10000));
  EXPECT_TRUE(kcpc::mem_range_ok(0xFFFF, 1, 0x10000));
  EXPECT_TRUE(kcpc::mem_range_ok(0x10000, 0, 0x10000)) << "empty, at the end";
  EXPECT_FALSE(kcpc::mem_range_ok(0xFFFF, 2, 0x10000));
  EXPECT_FALSE(kcpc::mem_range_ok(0x10001, 0, 0x10000));
  EXPECT_FALSE(kcpc::mem_range_ok(0, 0x10001, 0x10000));
  EXPECT_FALSE(kcpc::mem_range_ok(0xFFFFFFFF, 0xFFFFFFFF, 0x10000));
  EXPECT_FALSE(kcpc::mem_range_ok(0xFFFFFFFF, 2, 0x10000));
  EXPECT_FALSE(kcpc::mem_range_ok(1, 0xFFFFFFFF, 0x410000));
  EXPECT_TRUE(kcpc::mem_range_ok(0x400000, 0x10000, 0x410000));
}

// -- slice 3: control and writes (beads-3o1.3) ------------------------------

TEST(KcpcPayloads, ControlRequestAndReplyRoundTrip) {
  Writer w;
  kcpc::write_control_request(w,
                              {kcpc::kControlAcquire, kcpc::kControlFlagForce});
  std::vector<std::uint8_t> const expected = {1, 1, 0, 0};
  EXPECT_EQ(w.data(), expected);
  Reader r(w.data());
  kcpc::ControlRequest request;
  ASSERT_TRUE(kcpc::read_control_request(r, request));
  EXPECT_EQ(request.action, kcpc::kControlAcquire);
  EXPECT_EQ(request.flags, kcpc::kControlFlagForce);
  for (std::size_t cut = 0; cut < w.size(); ++cut) {
    Reader short_reader(w.data().data(), cut);
    kcpc::ControlRequest ignored;
    EXPECT_FALSE(kcpc::read_control_request(short_reader, ignored)) << cut;
  }

  Writer reply;
  kcpc::write_control_reply(reply, {kcpc::Role::kController, 0x01020304});
  std::vector<std::uint8_t> const reply_bytes = {1, 0, 0, 0, 4, 3, 2, 1};
  EXPECT_EQ(reply.data(), reply_bytes);
  Reader rr(reply.data());
  kcpc::ControlReply out;
  ASSERT_TRUE(kcpc::read_control_reply(rr, out));
  EXPECT_EQ(out.role, kcpc::Role::kController);
  EXPECT_EQ(out.controller, 0x01020304U);
}

TEST(KcpcPayloads, RegsSetRequestIsTheMaskThenTheBlock) {
  kcpc::RegsSetRequest in;
  in.mask = kcpc::kRegBitPc | 1U;
  in.regs.af = 0x1122;
  in.regs.pc = 0x4000;
  in.regs.im = 2;
  Writer w;
  kcpc::write_regs_set_request(w, in);
  ASSERT_EQ(w.size(), 4U + kcpc::kRegsSize);
  EXPECT_EQ(w.data()[0], 0x81);
  EXPECT_EQ(w.data()[4], 0x22) << "AF is the first field of the block";
  EXPECT_EQ(w.data()[4 + 14], 0x00) << "PC is the eighth: bit 7";
  EXPECT_EQ(w.data()[4 + 15], 0x40);

  Reader r(w.data());
  kcpc::RegsSetRequest out;
  ASSERT_TRUE(kcpc::read_regs_set_request(r, out));
  EXPECT_EQ(out.mask, in.mask);
  EXPECT_EQ(out.regs.af, 0x1122);
  EXPECT_EQ(out.regs.pc, 0x4000);
  EXPECT_EQ(out.regs.im, 2);
  for (std::size_t cut = 0; cut < w.size(); ++cut) {
    Reader short_reader(w.data().data(), cut);
    kcpc::RegsSetRequest ignored;
    EXPECT_FALSE(kcpc::read_regs_set_request(short_reader, ignored)) << cut;
  }
}

TEST(KcpcPayloads, RegsSetRefusalLooksOnlyAtSelectedFields) {
  kcpc::RegsSetRequest s;
  EXPECT_EQ(kcpc::regs_set_refusal(s), nullptr) << "an empty mask";
  s.mask = kcpc::kRegsSettableMask;
  s.regs.im = 2;
  s.regs.iff1 = 1;
  EXPECT_EQ(kcpc::regs_set_refusal(s), nullptr) << "all 17 settable fields";
  EXPECT_EQ(kcpc::kRegsSettableMask, 0x1FFFFU);

  s.mask = kcpc::kRegBitHalt;
  EXPECT_NE(kcpc::regs_set_refusal(s), nullptr) << "HALT is read-only";
  s.mask = 1U << 18;
  EXPECT_NE(kcpc::regs_set_refusal(s), nullptr) << "no such field";
  s.mask = 1U << 31;
  EXPECT_NE(kcpc::regs_set_refusal(s), nullptr);

  s.regs.im = 3;
  s.regs.iff1 = 2;
  s.regs.iff2 = 0xFF;
  s.mask = 1;  // AF only: the bad values are not selected
  EXPECT_EQ(kcpc::regs_set_refusal(s), nullptr);
  for (std::uint32_t const bit :
       {kcpc::kRegBitIm, kcpc::kRegBitIff1, kcpc::kRegBitIff2}) {
    s.mask = bit;
    EXPECT_NE(kcpc::regs_set_refusal(s), nullptr) << "bit " << bit;
  }
}

TEST(KcpcPayloads, MemWriteRequestIsEightBytesThenTheData) {
  kcpc::MemWriteRequest in;
  in.space = static_cast<std::uint8_t>(kcpc::MemSpace::kPhysRam);
  in.bank = 0x0201;
  in.addr = 0x00012345;
  Writer w;
  kcpc::write_mem_write_request(w, in);
  std::vector<std::uint8_t> const expected = {2,    0,    0x01, 0x02,
                                              0x45, 0x23, 0x01, 0x00};
  EXPECT_EQ(w.data(), expected);
  EXPECT_EQ(w.size(), kcpc::kMemWriteHeaderSize);
  Reader r(w.data());
  kcpc::MemWriteRequest out;
  ASSERT_TRUE(kcpc::read_mem_write_request(r, out));
  EXPECT_EQ(out.space, in.space);
  EXPECT_EQ(out.bank, 0x0201);
  EXPECT_EQ(out.addr, 0x00012345U);
  EXPECT_EQ(r.remaining(), 0U);
  for (std::size_t cut = 0; cut < w.size(); ++cut) {
    Reader short_reader(w.data().data(), cut);
    kcpc::MemWriteRequest ignored;
    EXPECT_FALSE(kcpc::read_mem_write_request(short_reader, ignored)) << cut;
  }
}

TEST(KcpcPayloads, OnlyTheTwoRamSpacesAreWritable) {
  for (unsigned space = 0; space < 256; ++space) {
    bool const ram = space == 1 || space == 2;
    EXPECT_EQ(kcpc::mem_space_writable(static_cast<std::uint8_t>(space)), ram)
        << "space " << space;
  }
}

TEST(KcpcPayloads, ServerCapsAnnounceTheWrites) {
  EXPECT_NE(kcpc::kServerCaps & kcpc::kCapMachineWrite, 0U);
  EXPECT_EQ(static_cast<std::uint16_t>(kcpc::Status::kIdleTimeout), 16);
}

// -- slice 4 ---------------------------------------------------------------

TEST(KcpcCodec, SubscriptionRoundTrips) {
  Writer w;
  kcpc::write_subscription(w,
                           {kcpc::kEventClassRun | kcpc::kEventClassFrame, 5});
  ASSERT_EQ(w.size(), 8U);
  Reader r(w.data());
  kcpc::Subscription s;
  ASSERT_TRUE(kcpc::read_subscription(r, s));
  EXPECT_EQ(s.classes, 3U);
  EXPECT_EQ(s.frame_interval, 5U);

  Reader cut(w.data().data(), 7);
  EXPECT_FALSE(kcpc::read_subscription(cut, s));
}

TEST(KcpcCodec, StepRequestIsTwelveBytes) {
  Writer w;
  kcpc::StepRequest step;
  step.mode = static_cast<std::uint8_t>(kcpc::StepMode::kTo);
  step.addr = 0xBB5A;
  step.count = 0x01020304;
  step.timeout_ms = 2500;
  kcpc::write_step_request(w, step);
  ASSERT_EQ(w.size(), 12U);
  EXPECT_EQ(w.data()[0], 3);
  EXPECT_EQ(w.data()[1], 0) << "reserved";
  EXPECT_EQ(w.data()[2], 0x5A);
  EXPECT_EQ(w.data()[3], 0xBB);
  Reader r(w.data());
  kcpc::StepRequest out;
  ASSERT_TRUE(kcpc::read_step_request(r, out));
  EXPECT_EQ(out.mode, 3);
  EXPECT_EQ(out.addr, 0xBB5A);
  EXPECT_EQ(out.count, 0x01020304U);
  EXPECT_EQ(out.timeout_ms, 2500U);

  Reader cut(w.data().data(), 11);
  EXPECT_FALSE(kcpc::read_step_request(cut, out));
}

TEST(KcpcCodec, RunStateRoundTrips) {
  Writer w;
  kcpc::RunState state;
  state.stamp = {123456789012ULL, true};
  state.walk_active = true;
  state.controller = 0xCAFE;
  kcpc::write_run_state(w, state);
  ASSERT_EQ(w.size(), 20U);
  Reader r(w.data());
  kcpc::RunState out;
  ASSERT_TRUE(kcpc::read_run_state(r, out));
  EXPECT_EQ(out.stamp.frame, 123456789012ULL);
  EXPECT_TRUE(out.stamp.paused);
  EXPECT_TRUE(out.walk_active);
  EXPECT_EQ(out.controller, 0xCAFEU);
}

TEST(KcpcCodec, TheServerAnnouncesRunControlAndEvents) {
  EXPECT_NE(kcpc::kServerCaps & kcpc::kCapRunControl, 0U);
  EXPECT_NE(kcpc::kServerCaps & kcpc::kCapEvents, 0U);
  EXPECT_NE(kcpc::kServerCaps & kcpc::kCapBreakpoints, 0U);
}

// -- slice 6: input ----------------------------------------------------------

TEST(KcpcCodec, TheServerAnnouncesInput) {
  EXPECT_NE(kcpc::kServerCaps & kcpc::kCapInput, 0U);
}

TEST(KcpcCodec, AKeyRequestRoundTrips) {
  Writer w;
  kcpc::KeyRequest in;
  in.row = 8;
  in.bit = 5;
  in.down = 1;
  kcpc::write_key_request(w, in);
  EXPECT_EQ(w.data(), (std::vector<std::uint8_t>{8, 5, 1, 0}));
  Reader r(w.data());
  kcpc::KeyRequest out;
  ASSERT_TRUE(kcpc::read_key_request(r, out));
  EXPECT_EQ(out.row, 8);
  EXPECT_EQ(out.bit, 5);
  EXPECT_EQ(out.down, 1);

  std::vector<std::uint8_t> const cut = {8, 5, 1};
  Reader short_reader(cut);
  EXPECT_FALSE(kcpc::read_key_request(short_reader, out));
}

TEST(KcpcCodec, AMouseRequestCarriesSignedDeltas) {
  Writer w;
  kcpc::MouseRequest in;
  in.dx = -300;
  in.dy = 7;
  in.buttons = kcpc::kMouseButtonLeft | kcpc::kMouseButtonRight;
  in.flags = kcpc::kMouseFlagButtons;
  kcpc::write_mouse_request(w, in);
  // -300 is 0xFED4, little-endian.
  EXPECT_EQ(w.data(),
            (std::vector<std::uint8_t>{0xD4, 0xFE, 0x07, 0x00, 0x05, 0x01}));
  Reader r(w.data());
  kcpc::MouseRequest out;
  ASSERT_TRUE(kcpc::read_mouse_request(r, out));
  EXPECT_EQ(out.dx, -300);
  EXPECT_EQ(out.dy, 7);
  EXPECT_EQ(out.buttons, 0x05);
  EXPECT_EQ(out.flags, kcpc::kMouseFlagButtons);

  std::vector<std::uint8_t> const cut = {0xD4, 0xFE, 0x07, 0x00, 0x05};
  Reader short_reader(cut);
  EXPECT_FALSE(kcpc::read_mouse_request(short_reader, out));
}

TEST(KcpcCodec, AGunRequestCarriesTheAimAndTheTrigger) {
  EXPECT_EQ(static_cast<int>(kcpc::Opcode::kGun), 0x0B00);
  EXPECT_NE(kcpc::kServerCaps & kcpc::kCapGun, 0U);
  Writer w;
  kcpc::GunRequest in;
  in.x = 767;
  in.y = 271;
  in.trigger = 1;
  in.flags = kcpc::kGunFlagAim | kcpc::kGunFlagTrigger;
  kcpc::write_gun_request(w, in);
  EXPECT_EQ(w.data(),
            (std::vector<std::uint8_t>{0xFF, 0x02, 0x0F, 0x01, 0x01, 0x03}));
  Reader r(w.data());
  kcpc::GunRequest out;
  ASSERT_TRUE(kcpc::read_gun_request(r, out));
  EXPECT_EQ(out.x, 767);
  EXPECT_EQ(out.y, 271);
  EXPECT_EQ(out.trigger, 1);
  EXPECT_EQ(out.flags, kcpc::kGunFlagAim | kcpc::kGunFlagTrigger);

  std::vector<std::uint8_t> const cut = {0xFF, 0x02, 0x0F, 0x01, 0x01};
  Reader short_reader(cut);
  EXPECT_FALSE(kcpc::read_gun_request(short_reader, out));
}

TEST(KcpcCodec, TheMatrixHasTenRowsOfEightKeys) {
  EXPECT_EQ(kcpc::KeyMatrix{}.size(), 10U);
  EXPECT_EQ(kcpc::kKeyRows, 10);
  EXPECT_EQ(kcpc::kKeyBits, 8);
}

// -- slice 5: breakpoints ----------------------------------------------------

TEST(KcpcCodec, ABreakpointEntryRoundTrips) {
  kcpc::BpEntry in;
  in.kind = static_cast<std::uint8_t>(kcpc::BpKind::kIo);
  in.access = kcpc::kBpAccessWrite;
  in.addr = 0x7F00;
  in.len_or_mask = 0xFF00;
  in.pass_count = 7;
  in.hit_count = 3;
  in.condition = "value = 0x10";
  kcpc::Writer w;
  kcpc::write_bp_entry(w, in);
  // kind, access, addr, len_or_mask, 2 reserved, pass, hits, str.
  ASSERT_EQ(w.size(), 16U + 2U + in.condition.size());
  EXPECT_EQ(w.data()[2], 0x00);
  EXPECT_EQ(w.data()[3], 0x7F) << "little-endian";
  EXPECT_EQ(w.data()[6], 0) << "reserved";
  EXPECT_EQ(w.data()[7], 0) << "reserved";

  kcpc::Reader r(w.data());
  kcpc::BpEntry out;
  ASSERT_TRUE(kcpc::read_bp_entry(r, out));
  EXPECT_EQ(r.remaining(), 0U);
  EXPECT_EQ(out.kind, in.kind);
  EXPECT_EQ(out.access, in.access);
  EXPECT_EQ(out.addr, in.addr);
  EXPECT_EQ(out.len_or_mask, in.len_or_mask);
  EXPECT_EQ(out.pass_count, in.pass_count);
  EXPECT_EQ(out.hit_count, in.hit_count);
  EXPECT_EQ(out.condition, in.condition);

  // Every shorter payload is refused, wherever it was cut.
  for (std::size_t cut = 0; cut < w.size(); ++cut) {
    kcpc::Reader shorter(w.data().data(), cut);
    kcpc::BpEntry ignored;
    EXPECT_FALSE(kcpc::read_bp_entry(shorter, ignored)) << "cut at " << cut;
  }
}

TEST(KcpcCodec, ABreakpointEntryIsRefusedForItsFields) {
  kcpc::BpEntry exec;
  EXPECT_EQ(kcpc::bp_entry_refusal(exec), nullptr);
  exec.pass_count = kcpc::kMaxBpPassCount;
  EXPECT_EQ(kcpc::bp_entry_refusal(exec), nullptr);
  exec.pass_count = kcpc::kMaxBpPassCount + 1;
  EXPECT_NE(kcpc::bp_entry_refusal(exec), nullptr);
  exec.pass_count = 0;
  exec.access = kcpc::kBpAccessRead;
  EXPECT_NE(kcpc::bp_entry_refusal(exec), nullptr);
  exec.access = 0;
  exec.len_or_mask = 1;
  EXPECT_NE(kcpc::bp_entry_refusal(exec), nullptr);
  exec.len_or_mask = 0;
  exec.kind = 3;
  EXPECT_NE(kcpc::bp_entry_refusal(exec), nullptr) << "no such kind";

  kcpc::BpEntry watch;
  watch.kind = static_cast<std::uint8_t>(kcpc::BpKind::kWatch);
  watch.len_or_mask = 1;
  for (std::uint8_t access = 0; access <= 4; ++access) {
    watch.access = access;
    EXPECT_EQ(kcpc::bp_entry_refusal(watch) == nullptr,
              access >= 1 && access <= 3)
        << "access " << int{access};
  }
  watch.access = kcpc::kBpAccessBoth;
  watch.len_or_mask = 0;
  EXPECT_NE(kcpc::bp_entry_refusal(watch), nullptr) << "no bytes to watch";
  watch.addr = 0xFFFF;
  watch.len_or_mask = 1;
  EXPECT_TRUE(kcpc::bp_watch_range_ok(watch));
  watch.len_or_mask = 2;
  EXPECT_FALSE(kcpc::bp_watch_range_ok(watch)) << "nothing wraps at 64 KiB";

  kcpc::BpEntry io;
  io.kind = static_cast<std::uint8_t>(kcpc::BpKind::kIo);
  io.access = kcpc::kBpAccessRead;
  EXPECT_EQ(kcpc::bp_entry_refusal(io), nullptr) << "mask 0 matches any port";
}

TEST(KcpcCodec, ABreakpointDeleteRoundTrips) {
  kcpc::BpDelRequest in;
  in.kind = static_cast<std::uint8_t>(kcpc::BpKind::kIo);
  in.addr = 0xBC00;
  in.len_or_mask = 0xFF00;
  kcpc::Writer w;
  kcpc::write_bp_del_request(w, in);
  ASSERT_EQ(w.size(), 8U);
  kcpc::Reader r(w.data());
  kcpc::BpDelRequest out;
  ASSERT_TRUE(kcpc::read_bp_del_request(r, out));
  EXPECT_EQ(out.kind, in.kind);
  EXPECT_EQ(out.addr, 0xBC00U);
  EXPECT_EQ(out.len_or_mask, 0xFF00U);
  kcpc::Reader shorter(w.data().data(), 7);
  EXPECT_FALSE(kcpc::read_bp_del_request(shorter, out));
}

TEST(KcpcCodec, OnlyOverOutAndToWalk) {
  EXPECT_FALSE(kcpc::step_mode_walks(kcpc::StepMode::kIn));
  EXPECT_TRUE(kcpc::step_mode_walks(kcpc::StepMode::kOver));
  EXPECT_TRUE(kcpc::step_mode_walks(kcpc::StepMode::kOut));
  EXPECT_TRUE(kcpc::step_mode_walks(kcpc::StepMode::kTo));
  EXPECT_FALSE(kcpc::step_mode_walks(kcpc::StepMode::kFrames));
}

// -- slice 7: chip state, symbols, FB_INFO -----------------------------------

TEST(KcpcCodec, TheServerAnnouncesChipsSymbolsAndTheFrame) {
  EXPECT_NE(kcpc::kServerCaps & kcpc::kCapChips, 0U);
  EXPECT_NE(kcpc::kServerCaps & kcpc::kCapSymbols, 0U);
  EXPECT_NE(kcpc::kServerCaps & kcpc::kCapFbInfo, 0U);
  EXPECT_NE(kcpc::kServerCaps & kcpc::kCapFbShm, 0U)
      << "FB_INFO names the frame ring (beads-0ir.3)";
  EXPECT_EQ(kcpc::kFbTransportShm, 1);
}

TEST(KcpcCodec, TheCrtcBlockIsThirtyBytesInWireOrder) {
  kcpc::ChipState in;
  in.chip = static_cast<std::uint8_t>(kcpc::Chip::kCrtc);
  in.stamp.frame = 5;
  in.crtc.type = 1;
  in.crtc.reg_select = 12;
  for (std::size_t i = 0; i < in.crtc.reg.size(); ++i) {
    in.crtc.reg[i] = static_cast<std::uint8_t>(0x40 + i);
  }
  in.crtc.hcc = 0xA1;
  in.crtc.vcc = 0xA2;
  in.crtc.ra = 0xA3;
  in.crtc.hsw = 0xA4;
  in.crtc.vsw = 0xA5;
  in.crtc.vta = 0xA6;
  in.crtc.ma = 0x3012;
  in.crtc.scanline = 0x0138;
  Writer w;
  kcpc::write_chip_reply(w, in);
  const std::vector<std::uint8_t>& b = w.data();
  ASSERT_EQ(b.size(), 12U + 4U + 30U);
  EXPECT_EQ(b[12], 1) << "chip";
  EXPECT_EQ(b[13], 0) << "reserved";
  EXPECT_EQ(b[14], 1) << "layout, low byte";
  EXPECT_EQ(b[15], 0);
  EXPECT_EQ(b[16], 1) << "type";
  EXPECT_EQ(b[17], 12) << "reg_select";
  EXPECT_EQ(b[18], 0x40) << "R0";
  EXPECT_EQ(b[35], 0x51) << "R17";
  EXPECT_EQ(b[36], 0xA1) << "hcc";
  EXPECT_EQ(b[41], 0xA6) << "vta";
  EXPECT_EQ(b[42], 0x12) << "ma, little-endian";
  EXPECT_EQ(b[43], 0x30);
  EXPECT_EQ(b[44], 0x38) << "scanline";
  EXPECT_EQ(b[45], 0x01);

  Reader r(b);
  kcpc::ChipState out;
  std::uint16_t layout = 0;
  ASSERT_TRUE(kcpc::read_chip_reply(r, out, layout));
  EXPECT_EQ(layout, kcpc::kChipLayoutCrtc);
  EXPECT_EQ(out.crtc.reg, in.crtc.reg);
  EXPECT_EQ(out.crtc.ma, 0x3012);
  EXPECT_EQ(out.crtc.scanline, 0x0138);
  EXPECT_EQ(out.stamp.frame, 5U);
}

TEST(KcpcCodec, EveryChipBlockRoundTripsAtItsDocumentedSize) {
  kcpc::ChipState in;
  in.gate_array.mode = 1;
  in.gate_array.requested_mode = 2;
  in.gate_array.pen = 16;
  in.gate_array.rom_config = 0x8C;
  in.gate_array.ram_config = 0xC4;
  in.gate_array.upper_rom = 7;
  in.gate_array.sl_count = 51;
  in.gate_array.hs_count = 2;
  in.gate_array.ink[0] = 0x04;
  in.gate_array.ink[16] = 0x14;
  in.psg.reg[7] = 0x3F;
  in.psg.reg[15] = 0xEE;
  in.psg.reg_select = 14;
  in.fdc.motor = 1;
  in.fdc.track = {39, 2};
  in.fdc.present = {1, 0};
  in.fdc.generation = {0x1122334455667788ULL, 9};
  in.asic.unlocked = 1;
  in.asic.pri_line = 200;
  in.asic.lock_pos = 17;
  in.asic.page_on = 1;
  in.asic.hscroll = 15;
  in.asic.vscroll = 7;
  in.asic.extend_border = 1;
  in.asic.int_vector = 0xF8;
  in.asic.split_line = 100;
  in.asic.split_addr = 0x2000;
  in.asic.dma[2] = {0x8000, 0x8010, 3, 500, 63, 255, 1, 1};
  in.asic.sprite[0] = {0x3FF, 0x1FF, 4, 2};
  in.asic.sprite[15] = {1, 2, 1, 1};

  struct Case {
    kcpc::Chip chip;
    std::size_t size;
    std::uint16_t layout;
  };
  for (const Case& c :
       {Case{kcpc::Chip::kGateArray, 25, 1}, Case{kcpc::Chip::kPsg, 17, 1},
        Case{kcpc::Chip::kFdc, 24, 1}, Case{kcpc::Chip::kAsic, 154, 2}}) {
    in.chip = static_cast<std::uint8_t>(c.chip);
    Writer w;
    kcpc::write_chip_reply(w, in);
    EXPECT_EQ(w.size(), 12U + 4U + c.size) << "chip " << int{in.chip};
    Reader r(w.data());
    kcpc::ChipState out;
    std::uint16_t layout = 0;
    ASSERT_TRUE(kcpc::read_chip_reply(r, out, layout));
    EXPECT_EQ(layout, c.layout);
    EXPECT_EQ(r.remaining(), 0U);
    switch (c.chip) {
      case kcpc::Chip::kGateArray:
        EXPECT_EQ(out.gate_array.requested_mode, 2);
        EXPECT_EQ(out.gate_array.upper_rom, 7);
        EXPECT_EQ(out.gate_array.hs_count, 2);
        EXPECT_EQ(out.gate_array.ink, in.gate_array.ink);
        break;
      case kcpc::Chip::kPsg:
        EXPECT_EQ(out.psg.reg, in.psg.reg);
        EXPECT_EQ(out.psg.reg_select, 14);
        break;
      case kcpc::Chip::kFdc:
        EXPECT_EQ(out.fdc.motor, 1);
        EXPECT_EQ(out.fdc.track, in.fdc.track);
        EXPECT_EQ(out.fdc.present, in.fdc.present);
        EXPECT_EQ(out.fdc.generation, in.fdc.generation);
        break;
      case kcpc::Chip::kAsic:
        EXPECT_EQ(out.asic.unlocked, 1);
        EXPECT_EQ(out.asic.pri_line, 200);
        EXPECT_EQ(out.asic.lock_pos, 17);
        EXPECT_EQ(out.asic.int_vector, 0xF8);
        EXPECT_EQ(out.asic.split_addr, 0x2000);
        EXPECT_EQ(out.asic.dma[2].loop_addr, 0x8010);
        EXPECT_EQ(out.asic.dma[2].pause_ticks, 500);
        EXPECT_EQ(out.asic.dma[2].irq, 1);
        EXPECT_EQ(out.asic.dma[0].enabled, 0);
        EXPECT_EQ(out.asic.sprite[0].x, 0x3FF);
        EXPECT_EQ(out.asic.sprite[0].mag_x, 4);
        EXPECT_EQ(out.asic.sprite[15].y, 2);
        break;
      case kcpc::Chip::kCrtc:
        break;
    }
  }
}

// The ASIC's block starts with layout 1's four bytes, so a client that knows
// only that layout still reads them.
TEST(KcpcCodec, TheAsicBlockStartsWithLayoutOne) {
  kcpc::ChipState in;
  in.chip = static_cast<std::uint8_t>(kcpc::Chip::kAsic);
  in.asic.unlocked = 1;
  in.asic.pri_line = 0x37;
  in.asic.lock_pos = 0xAA;
  Writer w;
  kcpc::write_chip_reply(w, in);
  const std::vector<std::uint8_t>& b = w.data();
  EXPECT_EQ(b[14], 2) << "layout";
  EXPECT_EQ(b[16], 1) << "unlocked";
  EXPECT_EQ(b[17], 0x37) << "pri_line";
  EXPECT_EQ(b[18], 0);
  EXPECT_EQ(b[19], 0);
  EXPECT_EQ(b[20], 0xAA) << "layout 2 begins here";
}

TEST(KcpcCodec, AChipReplyThatIsShortOrUnknownIsRefused) {
  kcpc::ChipState in;
  in.chip = static_cast<std::uint8_t>(kcpc::Chip::kPsg);
  Writer w;
  kcpc::write_chip_reply(w, in);
  std::vector<std::uint8_t> bytes = w.data();
  kcpc::ChipState out;
  std::uint16_t layout = 0;
  {
    std::vector<std::uint8_t> cut(bytes.begin(), bytes.end() - 1);
    Reader r(cut);
    EXPECT_FALSE(kcpc::read_chip_reply(r, out, layout));
  }
  {
    std::vector<std::uint8_t> unknown = bytes;
    unknown[12] = 9;
    Reader r(unknown);
    EXPECT_FALSE(kcpc::read_chip_reply(r, out, layout));
  }
  {
    // A later layout appends: the start still reads.
    std::vector<std::uint8_t> later = bytes;
    later[14] = 5;
    later.push_back(0xFF);
    Reader r(later);
    EXPECT_TRUE(kcpc::read_chip_reply(r, out, layout));
    EXPECT_EQ(layout, 5);
    EXPECT_EQ(r.remaining(), 1U);
  }
  EXPECT_FALSE(kcpc::chip_known(0));
  EXPECT_TRUE(kcpc::chip_known(1));
  EXPECT_TRUE(kcpc::chip_known(5));
  EXPECT_FALSE(kcpc::chip_known(6));
}

TEST(KcpcCodec, ASymbolNameIsOneTokenOfASymbolFile) {
  EXPECT_EQ(kcpc::symbol_name_refusal("start"), nullptr);
  EXPECT_EQ(kcpc::symbol_name_refusal("TXT_OUTPUT.2"), nullptr);
  EXPECT_EQ(kcpc::symbol_name_refusal("za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87"),
            nullptr)
      << "UTF-8 is a name";
  EXPECT_EQ(kcpc::symbol_name_refusal(std::string(255, 'a')), nullptr);
  EXPECT_NE(kcpc::symbol_name_refusal(""), nullptr);
  EXPECT_NE(kcpc::symbol_name_refusal(std::string(256, 'a')), nullptr);
  EXPECT_NE(kcpc::symbol_name_refusal("a b"), nullptr);
  EXPECT_NE(kcpc::symbol_name_refusal("a\nb"), nullptr);
  EXPECT_NE(kcpc::symbol_name_refusal(std::string("a\0b", 3)), nullptr);
  EXPECT_NE(kcpc::symbol_name_refusal("a\x7F"), nullptr);
  EXPECT_NE(kcpc::symbol_name_refusal("a;b"), nullptr);
}

TEST(KcpcCodec, ASymbolAndFbInfoRoundTrip) {
  Writer w;
  kcpc::write_symbol(w, kcpc::Symbol{0xBB5A, "TXT_OUTPUT"});
  EXPECT_EQ(w.size(), 2U + 2U + 10U);
  Reader r(w.data());
  kcpc::Symbol symbol;
  ASSERT_TRUE(kcpc::read_symbol(r, symbol));
  EXPECT_EQ(symbol.addr, 0xBB5A);
  EXPECT_EQ(symbol.name, "TXT_OUTPUT");

  Writer f;
  kcpc::FbInfo in;
  in.width = 768;
  in.height = 272;
  in.stride = 2304;
  kcpc::write_fb_info(f, in);
  const std::vector<std::uint8_t>& b = f.data();
  ASSERT_EQ(b.size(), 22U);
  EXPECT_EQ(b[0], 0x00) << "768, little-endian";
  EXPECT_EQ(b[1], 0x03);
  EXPECT_EQ(b[2], 0x10) << "272";
  EXPECT_EQ(b[3], 0x01);
  EXPECT_EQ(b[4], 1) << "RGB24";
  EXPECT_EQ(b[5], 0) << "no transport";
  EXPECT_EQ(b[8], 0x00) << "stride 2304";
  EXPECT_EQ(b[9], 0x09);
  Reader fr(b);
  kcpc::FbInfo out;
  ASSERT_TRUE(kcpc::read_fb_info(fr, out));
  EXPECT_EQ(out.stride, 2304U);
  EXPECT_TRUE(out.shm_name.empty());

  // The ring: transport 1, the live sequence number and the OS name.
  Writer g;
  in.transport = kcpc::kFbTransportShm;
  in.fb_seq = 0x0102030405060708ULL;
  in.shm_name = "/kcpc-fb-4242";
  kcpc::write_fb_info(g, in);
  const std::vector<std::uint8_t>& c = g.data();
  ASSERT_EQ(c.size(), 22U + 13U);
  EXPECT_EQ(c[5], 1) << "shared-memory ring";
  EXPECT_EQ(c[12], 0x08) << "fb_seq, little-endian";
  EXPECT_EQ(c[19], 0x01);
  Reader gr(c);
  kcpc::FbInfo ring;
  ASSERT_TRUE(kcpc::read_fb_info(gr, ring));
  EXPECT_EQ(ring.transport, kcpc::kFbTransportShm);
  EXPECT_EQ(ring.fb_seq, 0x0102030405060708ULL);
  EXPECT_EQ(ring.shm_name, "/kcpc-fb-4242");
}

TEST(KcpcCodec, TheServerAnnouncesMediaSnapshotsAndConfiguration) {
  EXPECT_NE(kcpc::kServerCaps & kcpc::kCapMedia, 0U);
  EXPECT_NE(kcpc::kServerCaps & kcpc::kCapSnapshot, 0U);
  EXPECT_NE(kcpc::kServerCaps & kcpc::kCapConfig, 0U);
  EXPECT_EQ(static_cast<int>(kcpc::Opcode::kMediaInsert), 0x0800);
  EXPECT_EQ(static_cast<int>(kcpc::Opcode::kTapeControl), 0x0803);
  EXPECT_EQ(static_cast<int>(kcpc::Opcode::kSnapshotLoad), 0x0901);
  EXPECT_EQ(static_cast<int>(kcpc::Opcode::kConfigApply), 0x0A02);
}

TEST(KcpcCodec, MediaRequestsHaveTheLayoutOfSection12) {
  Writer w;
  kcpc::write_media_insert_request(
      w, kcpc::MediaInsertRequest{1, 0, "/d/game.dsk"});
  const std::vector<std::uint8_t>& b = w.data();
  ASSERT_EQ(b.size(), 4U + 2U + 11U);
  EXPECT_EQ(b[0], 1) << "slot";
  EXPECT_EQ(b[1], 0) << "flags";
  EXPECT_EQ(b[4], 11) << "the path's length, after two reserved bytes";
  EXPECT_EQ(b[6], '/');
  Reader r(b);
  kcpc::MediaInsertRequest insert;
  ASSERT_TRUE(kcpc::read_media_insert_request(r, insert));
  EXPECT_EQ(insert.slot, 1);
  EXPECT_EQ(insert.path, "/d/game.dsk");
  // Cut one byte short, it does not parse.
  Reader cut(b.data(), b.size() - 1);
  EXPECT_FALSE(kcpc::read_media_insert_request(cut, insert));

  Writer s;
  kcpc::write_media_slot_request(s, 2);
  ASSERT_EQ(s.size(), 4U);
  std::uint8_t slot = 0;
  Reader sr(s.data());
  ASSERT_TRUE(kcpc::read_media_slot_request(sr, slot));
  EXPECT_EQ(slot, 2);
  Reader none(s.data().data(), 3);
  EXPECT_FALSE(kcpc::read_media_slot_request(none, slot));

  EXPECT_TRUE(kcpc::media_slot_known(3));
  EXPECT_FALSE(kcpc::media_slot_known(4));
  EXPECT_TRUE(kcpc::tape_action_known(3));
  EXPECT_FALSE(kcpc::tape_action_known(4));

  Writer t;
  kcpc::write_tape_control_request(t, kcpc::TapeControlRequest{3, 0x01020304});
  ASSERT_EQ(t.size(), 8U);
  EXPECT_EQ(t.data()[0], 3);
  EXPECT_EQ(t.data()[4], 0x04) << "the block, little-endian, at offset 4";
  EXPECT_EQ(t.data()[7], 0x01);
  Reader tr(t.data());
  kcpc::TapeControlRequest control;
  ASSERT_TRUE(kcpc::read_tape_control_request(tr, control));
  EXPECT_EQ(control.action, 3);
  EXPECT_EQ(control.block, 0x01020304U);
}

// A core from before the flags and the path answers with the generation alone.
TEST(KcpcCodec, AnEjectReplyIsReadInItsOldAndItsFullForm) {
  Writer w;
  kcpc::write_media_ejected(
      w, kcpc::MediaEjected{0x0102030405060708ULL, kcpc::kMediaEjectUnsaved,
                            "/d/a-2.dsk"});
  const std::vector<std::uint8_t>& b = w.data();
  ASSERT_EQ(b.size(), 8U + 4U + 2U + 10U);
  Reader r(b);
  kcpc::MediaEjected full;
  ASSERT_TRUE(kcpc::read_media_ejected(r, full));
  EXPECT_EQ(full.generation, 0x0102030405060708ULL);
  EXPECT_EQ(full.flags, kcpc::kMediaEjectUnsaved);
  EXPECT_EQ(full.saved_as, "/d/a-2.dsk");

  kcpc::MediaEjected old = full;  // what it held must not show through
  Reader alone(b.data(), 8);
  ASSERT_TRUE(kcpc::read_media_ejected(alone, old));
  EXPECT_EQ(old.generation, 0x0102030405060708ULL);
  EXPECT_EQ(old.flags, 0);
  EXPECT_EQ(old.saved_as, "");

  for (std::size_t size = 0; size < b.size(); ++size) {
    if (size == 8) continue;
    Reader cut(b.data(), size);
    EXPECT_FALSE(kcpc::read_media_ejected(cut, old)) << size;
  }
}

TEST(KcpcCodec, MediaInfoEndsWithTheDeckForTheTapeSlotOnly) {
  kcpc::MediaInfo drive;
  drive.slot = 0;
  drive.present = 1;
  drive.flags = kcpc::kMediaFlagUnsaved | kcpc::kMediaFlagFlux;
  drive.generation = 0x0102030405060708ULL;
  drive.path = "a.hfe";
  drive.tape.blocks = 99;  // not a tape: not sent
  Writer w;
  kcpc::write_media_info(w, drive);
  const std::vector<std::uint8_t>& b = w.data();
  ASSERT_EQ(b.size(), 4U + 8U + 2U + 5U);
  EXPECT_EQ(b[1], 1) << "present";
  EXPECT_EQ(b[2], 0x06) << "unsaved and flux";
  EXPECT_EQ(b[4], 0x08) << "generation, little-endian";
  EXPECT_EQ(b[11], 0x01);
  Reader r(b);
  kcpc::MediaInfo out;
  ASSERT_TRUE(kcpc::read_media_info(r, out));
  EXPECT_EQ(r.remaining(), 0U);
  EXPECT_EQ(out.generation, drive.generation);
  EXPECT_EQ(out.path, "a.hfe");
  EXPECT_EQ(out.tape.blocks, 0U);

  kcpc::MediaInfo deck;
  deck.slot = static_cast<std::uint8_t>(kcpc::MediaSlot::kTape);
  deck.present = 1;
  deck.path = "t.cdt";
  deck.tape = kcpc::TapeState{1, 1, 7, 12};
  Writer t;
  kcpc::write_media_info(t, deck);
  ASSERT_EQ(t.size(), 4U + 8U + 2U + 5U + 12U);
  Reader tr(t.data());
  ASSERT_TRUE(kcpc::read_media_info(tr, out));
  EXPECT_EQ(tr.remaining(), 0U);
  EXPECT_EQ(out.tape.playing, 1);
  EXPECT_EQ(out.tape.motor, 1);
  EXPECT_EQ(out.tape.block, 7U);
  EXPECT_EQ(out.tape.blocks, 12U);
  EXPECT_EQ(out.cart.block, 0) << "a tape reply carries no cartridge fields";
  EXPECT_EQ(out.cart.banks, 0);
  // A tape reply without its deck is too short.
  Reader cut(t.data().data(), t.size() - 12);
  EXPECT_FALSE(kcpc::read_media_info(cut, out));
}

TEST(KcpcCodec, MediaInfoEndsWithTheCartridgeForTheCartSlotOnly) {
  kcpc::MediaInfo cart;
  cart.slot = static_cast<std::uint8_t>(kcpc::MediaSlot::kCartridge);
  cart.present = 1;
  cart.path = "game.xpr";
  cart.cart = kcpc::CartridgeState{2, 96, 0};
  Writer w;
  kcpc::write_media_info(w, cart);
  ASSERT_EQ(w.size(), 4U + 8U + 2U + 8U + 4U);
  const std::vector<std::uint8_t>& b = w.data();
  EXPECT_EQ(b[b.size() - 4], 2) << "block is the first tail byte";
  EXPECT_EQ(b[b.size() - 3], 96) << "banks is the second";
  Reader r(w.data());
  kcpc::MediaInfo out;
  ASSERT_TRUE(kcpc::read_media_info(r, out));
  EXPECT_EQ(r.remaining(), 0U);
  EXPECT_EQ(out.path, "game.xpr");
  EXPECT_EQ(out.cart.block, 2);
  EXPECT_EQ(out.cart.banks, 96);
  // A cartridge reply cut anywhere inside its 4-byte tail is too short.
  for (std::size_t cut = 1; cut <= 4; ++cut) {
    Reader truncated(b.data(), b.size() - cut);
    EXPECT_FALSE(kcpc::read_media_info(truncated, out)) << "cut " << cut;
  }

  // Another slot does not carry it.
  kcpc::MediaInfo drive;
  drive.slot = 0;
  drive.present = 1;
  drive.path = "a.dsk";
  drive.cart = kcpc::CartridgeState{1, 32, 0};  // not a cart: not sent
  Writer d;
  kcpc::write_media_info(d, drive);
  ASSERT_EQ(d.size(), 4U + 8U + 2U + 5U);
  Reader dr(d.data());
  ASSERT_TRUE(kcpc::read_media_info(dr, out));
  EXPECT_EQ(dr.remaining(), 0U);
  EXPECT_EQ(out.cart.block, 0);
  EXPECT_EQ(out.cart.banks, 0);
}

TEST(KcpcCodec, SnapshotAndConfigurationPayloadsRoundTrip) {
  Writer w;
  kcpc::write_snapshot_load_request(
      w, kcpc::SnapshotLoadRequest{kcpc::kSnapshotFlagStayPaused, "s.sna"});
  ASSERT_EQ(w.size(), 4U + 2U + 5U);
  EXPECT_EQ(w.data()[0], 1) << "stay paused";
  Reader r(w.data());
  kcpc::SnapshotLoadRequest load;
  ASSERT_TRUE(kcpc::read_snapshot_load_request(r, load));
  EXPECT_EQ(load.flags, kcpc::kSnapshotFlagStayPaused);
  EXPECT_EQ(load.path, "s.sna");

  Writer s;
  kcpc::write_config_set_request(s, kcpc::ConfigSetRequest{"model", "3"});
  ASSERT_EQ(s.size(), 2U + 5U + 2U + 1U);
  Reader sr(s.data());
  kcpc::ConfigSetRequest set;
  ASSERT_TRUE(kcpc::read_config_set_request(sr, set));
  EXPECT_EQ(set.key, "model");
  EXPECT_EQ(set.value, "3");
  Reader key_only(s.data().data(), 7);
  EXPECT_FALSE(kcpc::read_config_set_request(key_only, set));

  kcpc::ConfigValue staged;
  staged.value = "2";
  staged.has_pending = true;
  staged.pending = "3";
  Writer v;
  kcpc::write_config_value(v, staged);
  ASSERT_EQ(v.size(), 4U + 3U + 3U);
  EXPECT_EQ(v.data()[0], kcpc::kConfigFlagPending);
  Reader vr(v.data());
  kcpc::ConfigValue out;
  ASSERT_TRUE(kcpc::read_config_value(vr, out));
  EXPECT_TRUE(out.has_pending);
  EXPECT_EQ(out.value, "2");
  EXPECT_EQ(out.pending, "3");

  // Nothing staged: the flag is clear and `pending` is sent empty, whatever
  // the struct holds.
  staged.has_pending = false;
  Writer n;
  kcpc::write_config_value(n, staged);
  ASSERT_EQ(n.size(), 4U + 3U + 2U);
  EXPECT_EQ(n.data()[0], 0);
  Reader nr(n.data());
  ASSERT_TRUE(kcpc::read_config_value(nr, out));
  EXPECT_FALSE(out.has_pending);
  EXPECT_TRUE(out.pending.empty());
}

TEST(KcpcCodec, ScopeRepliesRespectTheRequestAndDeviceLimits) {
  kcpc::ScopeRequest q;
  kcpc::ScopeReply s;
  s.end = 40000;
  s.wave.resize(40000, 0x7fff);
  s.other_end = 512;
  s.history.resize(6 * 512, 15);
  auto accepts = [&] {
    kcpc::Writer w;
    kcpc::write_scope_reply(w, s);
    EXPECT_LE(w.data().size() + 4, kcpc::kMinClientMaxFrame);
    kcpc::Reader truncated(w.data().data(), w.data().size() - 1);
    kcpc::ScopeReply out;
    EXPECT_FALSE(kcpc::read_scope_reply(truncated, q, out));
    kcpc::Reader r(w.data());
    return kcpc::read_scope_reply(r, q, out);
  };
  EXPECT_TRUE(accepts());
  q.limit = 20;
  EXPECT_FALSE(accepts());
  q.limit = 0;
  s.wave.back() = 0x8000;
  EXPECT_FALSE(accepts());
  s.wave.clear();
  s.history.back() = 16;
  EXPECT_FALSE(accepts());
  s = {};
  s.kind = q.kind = kcpc::Scope::kTape;
  s.deck.blocks = 2;
  s.deck.block = 1;
  s.offsets = {0, 3};
  s.other_end = 1;
  s.bits = {1};
  EXPECT_TRUE(accepts());
  s.bits = {2};
  EXPECT_FALSE(accepts());
  s.bits.clear();
  s.deck.block = 2;  // End of tape after playing the last block.
  EXPECT_TRUE(accepts());
  s.deck.block = 3;
  EXPECT_FALSE(accepts());
  s = {};
  s.kind = kcpc::Scope::kTape;
  EXPECT_TRUE(accepts());
  s.deck.block = 1;
  EXPECT_FALSE(accepts());
}
