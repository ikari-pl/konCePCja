/* snapshot_chunks_test.cpp — the chunks after the RAM dump of an SNA v3
 * (slotshandler.cpp snapshot_save_machine / snapshot_load_machine): the
 * standard "CPC+" chunk (the Plus ASIC state other emulators exchange) and
 * KCDV (this board's own device-state blob, Machine::save_devices). A Plus
 * machine is built from a synthetic cartridge (JR $ at &0000), so no ROM
 * file is needed. Corrupt and foreign chunks must load safely and fall back:
 * KCDV first, then the CPC+ chunk, then the header alone. */

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "hw/asic.h"
#include "hw/gate_array.h"
#include "hw/memory.h"
#include "koncepcja.h"
#include "slotshandler.h"
#include "subcycle/machine.h"

extern t_CPC CPC;

namespace {

// The unlock knock (asic.cpp kLockSeq after a non-zero byte, plus the byte
// that completes it), written to the CRTC register-select port.
constexpr uint8_t kUnlock[17] = {0xFF, 0x00, 0xFF, 0x77, 0xB3, 0x51,
                                 0xA8, 0xD4, 0x62, 0x39, 0x9C, 0x46,
                                 0x2B, 0x15, 0x8A, 0xCD, 0x01};

std::vector<uint8_t> parking_image() {
  std::vector<uint8_t> img(0x8000, 0);
  img[0] = 0x18;  // JR $
  img[1] = 0xFE;
  return img;
}

struct Chunk {
  std::string id;
  size_t at;  // offset of the 8-byte chunk header in the file
  uint32_t len;
};

uint32_t le32(const std::vector<uint8_t>& f, size_t at) {
  return static_cast<uint32_t>(f[at]) |
         (static_cast<uint32_t>(f[at + 1]) << 8) |
         (static_cast<uint32_t>(f[at + 2]) << 16) |
         (static_cast<uint32_t>(f[at + 3]) << 24);
}

void put_le32(std::vector<uint8_t>& f, size_t at, uint32_t v) {
  for (int i = 0; i < 4; ++i) f[at + i] = static_cast<uint8_t>(v >> (8 * i));
}

size_t chunks_start(const std::vector<uint8_t>& f) {
  const size_t rs = offsetof(t_SNA_header, ram_size);
  const size_t kb = (f[rs] | (f[rs + 1] << 8)) & ~0x3fu;
  return sizeof(t_SNA_header) + (kb * 1024);
}

std::vector<Chunk> chunks_of(const std::vector<uint8_t>& f) {
  std::vector<Chunk> out;
  size_t at = chunks_start(f);
  while (at + 8 <= f.size()) {
    const uint32_t len = le32(f, at + 4);
    out.push_back(
        {std::string(reinterpret_cast<const char*>(&f[at]), 4), at, len});
    at += 8 + static_cast<size_t>(len);
  }
  return out;
}

const Chunk* find_chunk(const std::vector<Chunk>& cs, const std::string& id) {
  for (const Chunk& c : cs)
    if (c.id == id) return &c;
  return nullptr;
}

std::vector<uint8_t> without_chunk(const std::vector<uint8_t>& f,
                                   const std::string& id) {
  const std::vector<Chunk> cs = chunks_of(f);
  const Chunk* c = find_chunk(cs, id);
  if (c == nullptr) return f;
  std::vector<uint8_t> out(f.begin(), f.begin() + static_cast<long>(c->at));
  out.insert(out.end(), f.begin() + static_cast<long>(c->at + 8 + c->len),
             f.end());
  return out;
}

class SnapshotChunks : public ::testing::Test {
 protected:
  void SetUp() override {
    saved_model_ = CPC.model;
    dir_ = std::filesystem::temp_directory_path() / "koncpc_sna_chunks";
    std::filesystem::create_directories(dir_);
  }
  void TearDown() override {
    CPC.model = saved_model_;
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  // A 6128+ with the parking cartridge, the ASIC plugged, freshly reset.
  void build_plus(subcycle::Machine& m) {
    CPC.model = 3;
    ASSERT_TRUE(m.build(cart_.data(), cart_.size()));
    m.attach_cartridge(cart_.data(), cart_.size());
    m.set_asic(true);
    m.reset();
  }
  void build_classic(subcycle::Machine& m) {
    CPC.model = 2;
    ASSERT_TRUE(m.build(cart_.data(), cart_.size()));
    m.reset();
  }

  // Knock, then RMR2 = `rmr2` through the Gate Array port (memory + ASIC).
  static void unlock(subcycle::Machine& m, uint8_t rmr2) {
    for (uint8_t b : kUnlock) asic_fast_io_write(m.asic(), 0xBC00, b, -1);
    m.io_write(0x7F00, rmr2);
    asic_fast_io_write(m.asic(), 0x7F00, rmr2, -1);
  }
  static void reg(subcycle::Machine& m, uint16_t addr, uint8_t v) {
    ASSERT_TRUE(asic_fast_mem_write(m.asic(), addr, v, -1)) << std::hex << addr;
  }

  // Distinctive ASIC state: sprites, palette, &6800-&6805, DMA registers.
  static void program(subcycle::Machine& m) {
    unlock(m, 0xB8);       // membank 3: the register page at &4000
    reg(m, 0x4000, 0x05);  // sprite 0, x=0 y=0
    reg(m, 0x4001, 0x0A);  // sprite 0, x=1 y=0
    reg(m, 0x4000 + 0x100 + 0x10 + 3, 0x0C);  // sprite 1, x=3 y=1
    reg(m, 0x6000, 0x23);                     // sprite 0 X = 0x123
    reg(m, 0x6001, 0x01);
    reg(m, 0x6002, 0x45);  // sprite 0 Y = 0x045
    reg(m, 0x6003, 0x00);
    reg(m, 0x6004, 0x0A);  // magnification x2 / x2
    reg(m, 0x6400, 0x5A);  // pen 0: R=5 B=A
    reg(m, 0x6401, 0x03);  //        G=3
    reg(m, 0x6400 + 2 * 17, 0x9C);
    reg(m, 0x6400 + 2 * 17 + 1, 0x07);
    reg(m, 0x6800, 0x2A);  // raster interrupt line
    reg(m, 0x6801, 0x10);  // split line
    reg(m, 0x6802, 0x30);  // split address high
    reg(m, 0x6803, 0x40);  // split address low
    reg(m, 0x6804, 0x35);  // soft scroll: h=5 v=3
    reg(m, 0x6805, 0x51);  // interrupt vector
    reg(m, 0x6C00, 0x34);  // DMA 0 source &1234
    reg(m, 0x6C01, 0x12);
    reg(m, 0x6C02, 0x07);  // DMA 0 prescaler
    reg(m, 0x6C08, 0x00);  // DMA 2 source &8000
    reg(m, 0x6C09, 0x80);
  }

  std::vector<uint8_t> save(subcycle::Machine& m) {
    const std::string path = (dir_ / "save.sna").string();
    EXPECT_EQ(snapshot_save_machine(m, path), 0);
    std::ifstream in(path, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)),
                                std::istreambuf_iterator<char>());
  }
  int load(subcycle::Machine& m, const std::vector<uint8_t>& bytes) {
    const std::string path = (dir_ / "load.sna").string();
    {
      std::ofstream out(path, std::ios::binary | std::ios::trunc);
      out.write(reinterpret_cast<const char*>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
    }
    FILE* f = fopen(path.c_str(), "rb");
    EXPECT_NE(f, nullptr);
    if (f == nullptr) return -1;
    const int rc = snapshot_load_machine(m, f);
    fclose(f);
    return rc;
  }

  // A programmed Plus machine that has run a few frames, and its snapshot.
  std::vector<uint8_t> plus_snapshot(subcycle::Machine& a) {
    build_plus(a);
    program(a);
    for (int i = 0; i < 3; ++i) a.run_frame();
    return save(a);
  }

  static void expect_asic_programmed(subcycle::Machine& b) {
    AsicRegs r{};
    asic_peek(b.asic(), &r);
    EXPECT_EQ(r.locked, 0);
    EXPECT_EQ(r.page_on, 1);
    EXPECT_EQ(r.pri_line, 0x2A);
    EXPECT_EQ(r.split_line, 0x10);
    EXPECT_EQ(r.split_addr, 0x3040);
    EXPECT_EQ(r.hscroll, 5);
    EXPECT_EQ(r.vscroll, 3);
    EXPECT_EQ(asic_vid_sprite_pixel(b.asic(), 0, 0, 0), 0x5);
    EXPECT_EQ(asic_vid_sprite_pixel(b.asic(), 0, 1, 0), 0xA);
    EXPECT_EQ(asic_vid_sprite_pixel(b.asic(), 1, 3, 1), 0xC);
    uint16_t x = 0, y = 0;
    uint8_t mx = 0, my = 0;
    asic_vid_sprite_attr(b.asic(), 0, &x, &y, &mx, &my);
    EXPECT_EQ(x, 0x123);
    EXPECT_EQ(y, 0x045);
    EXPECT_EQ(mx, 2);
    EXPECT_EQ(my, 2);
    EXPECT_EQ(asic_vid_palette(b.asic(), 0), 0x53A);
    EXPECT_EQ(asic_vid_palette(b.asic(), 17), 0x97C);
    uint16_t src = 0;
    uint8_t pre = 0, en = 0;
    asic_dma_regs(b.asic(), 0, &src, &pre, &en);
    EXPECT_EQ(src, 0x1234);
    EXPECT_EQ(pre, 7);
    asic_dma_regs(b.asic(), 2, &src, nullptr, nullptr);
    EXPECT_EQ(src, 0x8000);
    EXPECT_EQ(asic_page_peek(b.asic(), 0x2805), 0x51);
  }

  std::vector<uint8_t> cart_ = parking_image();
  decltype(CPC.model) saved_model_{};
  std::filesystem::path dir_;
};

}  // namespace

TEST_F(SnapshotChunks, PlusChunkHasTheStandardLayout) {
  subcycle::Machine a;
  const std::vector<uint8_t> f = plus_snapshot(a);
  const std::vector<Chunk> cs = chunks_of(f);
  const Chunk* c = find_chunk(cs, "CPC+");
  ASSERT_NE(c, nullptr);
  ASSERT_EQ(c->len, static_cast<uint32_t>(ASIC_PLUS_CHUNK_SIZE));
  ASSERT_NE(find_chunk(cs, "KCDV"), nullptr);
  const uint8_t* p = &f[c->at + 8];
  EXPECT_EQ(p[0x000], 0x5A) << "two pixels a byte, high nibble the even x";
  EXPECT_EQ(p[0x080 + 8 + 1], 0x0C) << "sprite 1 row 1, pixels 2-3";
  EXPECT_EQ(p[0x800], 0x23);  // sprite 0 X, little-endian
  EXPECT_EQ(p[0x801], 0x01);
  EXPECT_EQ(p[0x802], 0x45);
  EXPECT_EQ(p[0x804], 0x0A);
  EXPECT_EQ(p[0x880], 0x5A);
  EXPECT_EQ(p[0x881], 0x03);
  EXPECT_EQ(p[0x8C0], 0x2A) << "&6800, the raster interrupt line";
  EXPECT_EQ(p[0x8C1], 0x10);
  EXPECT_EQ(p[0x8C2], 0x30);
  EXPECT_EQ(p[0x8C3], 0x40);
  EXPECT_EQ(p[0x8C4], 0x35);
  EXPECT_EQ(p[0x8C5], 0x51);
  EXPECT_EQ(p[0x8D0], 0x34);
  EXPECT_EQ(p[0x8D1], 0x12);
  EXPECT_EQ(p[0x8D2], 0x07);
  EXPECT_EQ(p[ASIC_PLUS_CHUNK_RMR2], 0xB8);
  EXPECT_EQ(p[ASIC_PLUS_CHUNK_UNLOCKED], 1);
}

// No KCDV: the CPC+ chunk alone brings the ASIC back, register page mapped.
TEST_F(SnapshotChunks, PlusChunkAloneRestoresTheAsic) {
  subcycle::Machine a;
  const std::vector<uint8_t> f = without_chunk(plus_snapshot(a), "KCDV");
  ASSERT_EQ(find_chunk(chunks_of(f), "KCDV"), nullptr);
  subcycle::Machine b;
  build_plus(b);
  ASSERT_EQ(load(b, f), 0);
  expect_asic_programmed(b);
  EXPECT_EQ(mem_cart_rmr2(b.memory()), mem_cart_rmr2(a.memory()));
  EXPECT_NE(b.master_cycle(), a.master_cycle()) << "KCDV was not there";
}

// The lock state and RMR2 (cartridge page + low-ROM slot) come back from the
// CPC+ chunk alone, also when the page is locked and not mapped.
TEST_F(SnapshotChunks, PlusChunkAloneRestoresLockAndRmr2) {
  subcycle::Machine a;
  build_plus(a);
  program(a);
  const uint8_t rmr2 = 0xA0 | (2 << 3) | 1;  // membank 2, cartridge page 1
  a.io_write(0x7F00, rmr2);
  asic_fast_io_write(a.asic(), 0x7F00, rmr2, -1);
  // The sequence up to its last byte, then a wrong one, re-locks.
  for (int i = 1; i < 15; ++i)
    asic_fast_io_write(a.asic(), 0xBC00, kUnlock[i], -1);
  asic_fast_io_write(a.asic(), 0xBC00, 0xEE, -1);
  AsicRegs ar{};
  asic_peek(a.asic(), &ar);
  ASSERT_EQ(ar.locked, 1);
  ASSERT_EQ(mem_cart_rmr2(a.memory()), rmr2);
  const std::vector<uint8_t> f = without_chunk(save(a), "KCDV");

  subcycle::Machine b;
  build_plus(b);
  unlock(b, 0xB8);  // the live machine differs: unlocked, page mapped
  ASSERT_EQ(load(b, f), 0);
  AsicRegs br{};
  asic_peek(b.asic(), &br);
  EXPECT_EQ(br.locked, 1);
  EXPECT_EQ(br.page_on, 0);
  EXPECT_EQ(mem_cart_rmr2(b.memory()), rmr2);
  EXPECT_EQ(br.pri_line, 0x2A);
}

TEST_F(SnapshotChunks, UnknownChunkBeforeKcdvIsSkipped) {
  subcycle::Machine a;
  std::vector<uint8_t> f = plus_snapshot(a);
  const uint8_t unknown[13] = {'Z', 'Z', 'Z', 'Z', 5, 0, 0, 0, 1, 2, 3, 4, 5};
  f.insert(f.begin() + static_cast<long>(chunks_start(f)), unknown,
           unknown + sizeof(unknown));
  ASSERT_EQ(chunks_of(f).front().id, "ZZZZ");
  subcycle::Machine b;
  build_plus(b);
  ASSERT_EQ(load(b, f), 0);
  EXPECT_EQ(b.master_cycle(), a.master_cycle()) << "KCDV applied";
  expect_asic_programmed(b);
}

// A board restored from KCDV runs on exactly as the original, on both the
// Faithful and the Fast tier.
TEST_F(SnapshotChunks, KcdvResumesIdenticallyOnFaithfulAndFast) {
  for (const auto tier : {subcycle::Machine::RunTier::Faithful,
                          subcycle::Machine::RunTier::Fast}) {
    SCOPED_TRACE(static_cast<int>(tier));
    subcycle::Machine a;
    const std::vector<uint8_t> f = plus_snapshot(a);
    subcycle::Machine b;
    build_plus(b);
    ASSERT_EQ(load(b, f), 0);
    a.set_run_tier(tier);
    b.set_run_tier(tier);
    for (int i = 0; i < 5; ++i) {
      a.run_frame();
      b.run_frame();
    }
    EXPECT_EQ(b.master_cycle(), a.master_cycle());
    EXPECT_EQ(b.save_devices(), a.save_devices());
  }
}

// Each corrupt file loads (rc 0, no crash, no hang) and falls back to the
// CPC+ chunk, which precedes KCDV in the file.
TEST_F(SnapshotChunks, CorruptKcdvFallsBackToThePlusChunk) {
  subcycle::Machine a;
  const std::vector<uint8_t> good = plus_snapshot(a);
  const Chunk kcdv = *find_chunk(chunks_of(good), "KCDV");

  std::vector<std::pair<std::string, std::vector<uint8_t>>> cases;
  // Truncated: the file ends inside the KCDV payload.
  cases.emplace_back("truncated",
                     std::vector<uint8_t>(good.begin(), good.end() - 100));
  // A record whose size field is wrong (the first device's, after the
  // 8-byte blob header and its name).
  {
    std::vector<uint8_t> f = good;
    const size_t rec = kcdv.at + 8 + 8;
    const size_t size_at = rec + 1 + f[rec];
    f[size_at] = static_cast<uint8_t>(f[size_at] - 1);
    cases.emplace_back("record size", f);
  }
  // A chunk length of 0xFFFFFFF8.
  {
    std::vector<uint8_t> f = good;
    put_le32(f, kcdv.at + 4, 0xFFFFFFF8u);
    cases.emplace_back("huge length", f);
  }
  // One device fewer / more than the board in the device count.
  for (const int delta : {-1, 1}) {
    std::vector<uint8_t> f = good;
    const size_t count_at = kcdv.at + 8 + 6;
    f[count_at] = static_cast<uint8_t>(f[count_at] + delta);
    cases.emplace_back(delta < 0 ? "one device fewer" : "one device more", f);
  }
  for (const auto& [name, bytes] : cases) {
    SCOPED_TRACE(name);
    subcycle::Machine b;
    build_plus(b);
    ASSERT_EQ(load(b, bytes), 0);
    EXPECT_NE(b.master_cycle(), a.master_cycle()) << "KCDV must be refused";
    expect_asic_programmed(b);  // from the CPC+ chunk
  }
}

// An unknown chunk with a huge length, or a CPC+ chunk of the wrong length,
// loads safely: the chunk is not applied and the header state stands.
TEST_F(SnapshotChunks, BadChunkLengthsLoadSafely) {
  subcycle::Machine a;
  const std::vector<uint8_t> good = plus_snapshot(a);
  const std::vector<Chunk> cs = chunks_of(good);
  const Chunk plus = *find_chunk(cs, "CPC+");
  std::vector<std::pair<std::string, std::vector<uint8_t>>> cases;
  {
    std::vector<uint8_t> f = good;
    const uint8_t hdr[8] = {'Z', 'Z', 'Z', 'Z', 0xF8, 0xFF, 0xFF, 0xFF};
    f.insert(f.begin() + static_cast<long>(plus.at), hdr, hdr + 8);
    cases.emplace_back("unknown chunk 0xFFFFFFF8", f);
  }
  {
    std::vector<uint8_t> f = without_chunk(good, "KCDV");
    put_le32(f, plus.at + 4, ASIC_PLUS_CHUNK_SIZE - 1);
    cases.emplace_back("short CPC+", f);
  }
  {
    std::vector<uint8_t> f = without_chunk(good, "KCDV");
    put_le32(f, plus.at + 4, ASIC_PLUS_CHUNK_SIZE + 1);
    cases.emplace_back("long CPC+", f);
  }
  for (const auto& [name, bytes] : cases) {
    SCOPED_TRACE(name);
    subcycle::Machine b;
    build_plus(b);
    ASSERT_EQ(load(b, bytes), 0);
    AsicRegs r{};
    asic_peek(b.asic(), &r);
    EXPECT_EQ(r.pri_line, 0) << "no ASIC state applied";
    EXPECT_EQ(r.locked, 1);
    EXPECT_EQ(b.regs().pc, a.regs().pc) << "the header still loads";
  }
}

// A Plus snapshot on a classic 6128: neither chunk applies. The CPC+ chunk's
// RMR2 replay would rewrite the Gate Array's mode and ROM enables, and KCDV
// would plug the ASIC in.
TEST_F(SnapshotChunks, PlusSnapshotOnAClassicMachineKeepsTheGateArray) {
  subcycle::Machine a;
  build_plus(a);
  program(a);
  a.io_write(0x7F00, 0x81);  // mode 1, both ROMs enabled
  GateArrayRegs saved{};
  ga_peek(a.gate_array(), &saved);
  const std::vector<uint8_t> f = save(a);

  for (const bool with_kcdv : {true, false}) {
    SCOPED_TRACE(with_kcdv ? "with KCDV" : "CPC+ only");
    subcycle::Machine b;
    build_classic(b);
    ASSERT_EQ(load(b, with_kcdv ? f : without_chunk(f, "KCDV")), 0);
    GateArrayRegs ga{};
    ga_peek(b.gate_array(), &ga);
    EXPECT_EQ(ga.rom_config, saved.rom_config);
    AsicRegs r{};
    asic_peek(b.asic(), &r);
    EXPECT_EQ(r.plugged, 0);
    EXPECT_EQ(r.pri_line, 0);
  }
}

// Machine::load_devices checks the whole blob before it changes anything.
TEST_F(SnapshotChunks, LoadDevicesRefusesAForeignDeviceTable) {
  subcycle::Machine a;
  build_plus(a);
  program(a);
  a.run_frame();
  const std::vector<uint8_t> blob = a.save_devices();
  ASSERT_EQ(blob.size(), a.devices_blob_size());

  subcycle::Machine b;
  build_plus(b);
  const std::vector<uint8_t> before = b.save_devices();
  auto refused = [&](std::vector<uint8_t> bad, const char* what) {
    SCOPED_TRACE(what);
    std::string why;
    EXPECT_FALSE(b.load_devices(bad, &why));
    EXPECT_FALSE(why.empty());
    EXPECT_EQ(b.save_devices(), before) << "a refused blob changes nothing";
  };
  // Drop the last device record: the count says one fewer.
  {
    std::vector<uint8_t> bad = blob;
    bad[6] = static_cast<uint8_t>(bad[6] - 1);
    refused(bad, "one device fewer");
  }
  {
    std::vector<uint8_t> bad = blob;
    bad[6] = static_cast<uint8_t>(bad[6] + 1);
    refused(bad, "one device more");
  }
  {
    std::vector<uint8_t> bad = blob;
    bad[9] ^= 0x20;  // first device's name
    refused(bad, "renamed device");
  }
  refused(std::vector<uint8_t>(blob.begin(), blob.end() - 1), "short tail");
  {
    std::vector<uint8_t> bad = blob;
    bad.push_back(0);
    refused(bad, "long tail");
  }
  {
    std::vector<uint8_t> bad = blob;
    bad[0] = 'X';
    refused(bad, "magic");
  }
  EXPECT_TRUE(b.load_devices(blob));
  EXPECT_EQ(b.save_devices(), blob);
}
