/* snapshot_chunks_test.cpp — the chunks after the RAM dump of an SNA v3
 * (slotshandler.cpp snapshot_save_machine / snapshot_load_machine): the
 * standard "CPC+" chunk (the Plus ASIC state other emulators exchange) and
 * KCDV (this board's own device-state blob, Machine::save_devices). A Plus
 * machine is built from a synthetic cartridge (JR $ at &0000), so no ROM
 * file is needed. Corrupt and foreign chunks must load safely and fall back:
 * KCDV first, then the CPC+ chunk, then the header alone. */

#include <gtest/gtest.h>
#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "../file_size_limit.h"
#include "errors.h"
#include "hw/asic.h"
#include "hw/crtc.h"
#include "hw/gate_array.h"
#include "hw/m4.h"
#include "hw/memory.h"
#include "hw/plotter_hp7470a.h"
#include "hw/psg.h"
#include "hw/rs232.h"
#include "hw/symbiface.h"
#include "hw/video.h"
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

// The portable CPC+ chunk has one zoom field per sprite. An emulator
// without KCDV must see the latest write through any of the four aliases.
TEST_F(SnapshotChunks, PlusChunkRestoresMirroredSpriteMagnification) {
  subcycle::Machine a;
  build_plus(a);
  unlock(a, 0xB8);
  reg(a, 0x6004, 0x0A);
  reg(a, 0x6005, 0x07);  // x1, y4
  reg(a, 0x600C, 0x0F);
  reg(a, 0x600E, 0x00);  // disabled
  reg(a, 0x607F, 0x0E);  // sprite 15, x4, y2

  const auto f = without_chunk(save(a), "KCDV");
  const auto chunks = chunks_of(f);
  const Chunk* c = find_chunk(chunks, "CPC+");
  ASSERT_NE(c, nullptr);
  ASSERT_EQ(c->len, static_cast<uint32_t>(ASIC_PLUS_CHUNK_SIZE));
  const uint8_t* p = &f[c->at + 8];
  EXPECT_EQ(p[0x804], 0x07);
  EXPECT_EQ(p[0x80C], 0);
  EXPECT_EQ(p[0x87C], 0x0E);

  subcycle::Machine b;
  build_plus(b);
  ASSERT_EQ(load(b, f), 0);
  uint16_t x = 0, y = 0;
  uint8_t mx = 0, my = 0;
  asic_vid_sprite_attr(b.asic(), 15, &x, &y, &mx, &my);
  EXPECT_EQ(mx, 4);
  EXPECT_EQ(my, 2);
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

// Save after every master clock of a LOAD, including both memory
// round-trips, the claim and the handover to the PPI. Each restored board
// must issue the write exactly as the board that ran straight through.
TEST_F(SnapshotChunks, KcdvResumesEveryDmaPhase) {
  subcycle::Machine a, b;
  build_plus(a);
  build_plus(b);
  a.recompose_active();  // direct board ticks bypass run_frame
  b.recompose_active();
  unlock(a, 0xB8);
  a.poke_mem(0x8000, 0x0F);
  a.poke_mem(0x8001, 0x08);
  reg(a, 0x6C00, 0);
  reg(a, 0x6C01, 0x80);
  reg(a, 0x6C0F, 1);
  a.board()->bus.vid.hsync = true;
  std::vector<std::vector<uint8_t>> states;
  for (int tick = 0; tick < 12; ++tick) {
    states.push_back(a.save_devices());
    board_tick(a.board());
  }
  PsgRegs pr{};
  psg_peek(a.psg(), &pr);
  ASSERT_EQ(pr.reg[8], 0x0F);
  const auto expected = a.save_devices();
  for (size_t tick = 0; tick < states.size(); ++tick) {
    SCOPED_TRACE(tick);
    ASSERT_TRUE(b.load_devices(states[tick]));
    for (size_t j = tick; j < states.size(); ++j) board_tick(b.board());
    EXPECT_TRUE(b.save_devices() == expected);
  }
}

// Captured at 6280d2fa (board v3) before BUSRQ, then after each of 14
// board_tick calls through BUSAK release. A NOP cartridge, PSG register
// 14 selected, DMA 0 at &8000 enabled just before the HSYNC rise. The
// fixture retains GA, CRTC, PPI, PSG, CPU, ASIC and the committed bus.
// Fill memory separately so no ROM or RAM image needs to travel with it.
TEST_F(SnapshotChunks, KcdvV3MigratesTheOldBus) {
  constexpr size_t kSize = 21215;  // one little-endian 64-bit KCDV payload
  constexpr size_t kCount = 15;
  const uint16_t endian = 1;
  if (sizeof(void*) != 8 || *reinterpret_cast<const uint8_t*>(&endian) != 1)
    GTEST_SKIP() << "KCDV v3 is a native-layout snapshot";
  std::ifstream file(std::filesystem::path(KONCPC_SOURCE_DIR) / "test" / "hw" /
                         "asic_dma_v3.kcdv.z",
                     std::ios::binary);
  ASSERT_TRUE(file);
  const std::vector<uint8_t> packed((std::istreambuf_iterator<char>(file)), {});
  std::vector<uint8_t> frames(kSize * kCount);
  uLongf length = static_cast<uLongf>(frames.size());
  ASSERT_EQ(uncompress(frames.data(), &length, packed.data(),
                       static_cast<uLong>(packed.size())),
            Z_OK);
  ASSERT_EQ(length, frames.size());
  std::fill(cart_.begin(), cart_.end(), 0);  // NOP
  subcycle::Machine m;
  build_plus(m);
  m.recompose_active();
  m.poke_mem(0x8000, 0x0B);  // LOAD 8,11
  m.poke_mem(0x8001, 0x08);
  for (size_t tick = 0; tick < kCount; ++tick) {
    SCOPED_TRACE(tick);
    const auto* start = frames.data() + tick * kSize;
    std::vector<uint8_t> old(start, start + kSize);
    old[kSize - 9] = 0xFF;  // arbitrary v3 padding must not claim the AY
    std::string why;
    ASSERT_TRUE(m.load_devices(old, &why)) << why;
    EXPECT_EQ(m.master_cycle(), tick);
    if (tick == 0 || tick == kCount - 1) EXPECT_FALSE(m.board()->bus.ay_dma);
    const auto before = m.regs();
    for (int j = 0; j < 100; ++j) board_tick(m.board());
    EXPECT_GT(m.regs().pc, before.pc);
    EXPECT_FALSE(m.board()->bus.cpu.busak);
    EXPECT_FALSE(m.board()->bus.cpu.busrq);
    EXPECT_FALSE(m.board()->bus.ay_dma);
    PsgRegs p{};
    psg_peek(m.psg(), &p);
    EXPECT_EQ(p.reg[8], 0x0B);
    EXPECT_EQ(p.sel, 14);
    uint16_t source = 0;
    asic_dma_regs(m.asic(), 0, &source, nullptr, nullptr);
    EXPECT_EQ(source, 0x8002);
    old.pop_back();
    EXPECT_FALSE(m.load_devices(old));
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
  // The device count off by one either way.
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
    bad[10] ^= 0x20;  // first device's name
    refused(bad, "renamed device");
  }
  {
    std::vector<uint8_t> bad = blob;
    bad[8] = static_cast<uint8_t>(3 - bad[8]);  // 1 <-> 2
    refused(bad, "other byte order");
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

// ---------------------------------------------------------------------------
// Hostile KCDV values. The device table proves the layout (names, sizes),
// never the values: a crafted file with this build's table reaches every
// Device's load(), which must keep each index, length and enum in range.

namespace {

struct DevRecord {
  std::string name;
  size_t at = 0;    // the device's own blob (its version byte first)
  size_t size = 0;  // including the version byte
};

std::vector<DevRecord> device_records(const std::vector<uint8_t>& blob) {
  std::vector<DevRecord> out;
  const int count = blob[6] | (blob[7] << 8);
  size_t at = 9;  // magic, version, count, byte order
  for (int i = 0; i < count; ++i) {
    const size_t len = blob[at++];
    DevRecord r;
    r.name.assign(blob.begin() + static_cast<std::ptrdiff_t>(at),
                  blob.begin() + static_cast<std::ptrdiff_t>(at + len));
    at += len;
    for (int k = 0; k < 8; ++k)
      r.size |= static_cast<size_t>(blob[at + k]) << (8 * k);
    at += 8;
    r.at = at;
    at += r.size;
    out.push_back(r);
  }
  return out;
}

const DevRecord& record(const std::vector<DevRecord>& recs, const char* name) {
  for (const DevRecord& r : recs)
    if (r.name == name) return r;
  ADD_FAILURE() << "no device " << name;
  return recs.front();
}

void put_u32(std::vector<uint8_t>& blob, size_t at, uint32_t v) {
  std::memcpy(&blob[at], &v, sizeof(v));
}

// `blob` with the plotter's record holding `segs` more (zeroed) segments,
// its count claiming `claim` of them all told, and its size field fixed up.
std::vector<uint8_t> grow_plotter(std::vector<uint8_t> blob, uint32_t segs,
                                  uint32_t claim) {
  const DevRecord r = record(device_records(blob), "plotter-hp7470a");
  const size_t more = static_cast<size_t>(segs) * sizeof(PlotSeg);
  blob.insert(blob.begin() + static_cast<std::ptrdiff_t>(r.at + r.size), more,
              0);
  const uint64_t size = r.size + more;
  for (int k = 0; k < 8; ++k)
    blob[r.at - 8 + k] = static_cast<uint8_t>(size >> (8 * k));
  put_u32(blob, r.at + 1, claim);
  return blob;
}

// The plotter's segment count (bytes 1-4 of its state) sets its record's
// length: framing, like the device table, so hostile() leaves it alone.
size_t framing_bytes(const DevRecord& r) {
  return r.name == "plotter-hp7470a" ? 5 : 1;
}

// `blob` with one device's state (past its framing) overwritten:
// `seed` 0 fills it with `fill`, any other seed with pseudo-random bytes.
std::vector<uint8_t> hostile(std::vector<uint8_t> blob, const DevRecord& r,
                             uint8_t fill, uint32_t seed = 0) {
  std::mt19937 rng(seed);
  for (size_t i = r.at + framing_bytes(r); i < r.at + r.size; ++i)
    blob[i] = seed == 0 ? fill : static_cast<uint8_t>(rng());
  return blob;
}

}  // namespace

// Every device in turn (and all of them at once) loaded with 0xFF, 0x7F and
// random state, then run for a few frames on both execution shapes: nothing
// may crash (run under HARDEN=1 / ASan to see out-of-bounds accesses).
TEST_F(SnapshotChunks, HostileDeviceStateLoadsAndRuns) {
  subcycle::Machine a;
  build_plus(a);
  program(a);
  a.run_frame();
  const std::vector<uint8_t> blob = a.save_devices();
  const std::vector<DevRecord> recs = device_records(blob);
  ASSERT_EQ(recs.size(), 21u);
  for (const auto tier : {subcycle::Machine::RunTier::Faithful,
                          subcycle::Machine::RunTier::Fast}) {
    subcycle::Machine b;
    build_plus(b);
    b.set_run_tier(tier);
    auto run = [&](const std::vector<uint8_t>& bad, const std::string& what) {
      SCOPED_TRACE(what + " tier " + std::to_string(static_cast<int>(tier)));
      ASSERT_TRUE(b.load_devices(bad)) << "the table is this board's";
      for (int f = 0; f < 2; ++f) b.run_frame();
      ASSERT_TRUE(b.load_devices(blob)) << "and a clean blob loads after it";
    };
    for (const DevRecord& r : recs) {
      run(hostile(blob, r, 0xFF), r.name + " 0xFF");
      run(hostile(blob, r, 0x7F), r.name + " 0x7F");
      run(hostile(blob, r, 0, 1), r.name + " seed 1");
    }
    std::vector<uint8_t> all = blob;
    for (const DevRecord& r : recs) all = hostile(all, r, 0xFF);
    run(all, "every device 0xFF");
    for (uint32_t seed = 2; seed < 5; ++seed) {
      all = blob;
      for (const DevRecord& r : recs) all = hostile(all, r, 0, seed + r.at);
      run(all, "every device seed " + std::to_string(seed));
    }
  }
}

namespace {

// A standard single-sided DSK: 40 tracks of 9 x 512-byte sectors, 0xE5.
std::vector<uint8_t> blank_dsk() {
  const int tracks = 40, spt = 9, block = 0x100 + (spt * 512);
  std::vector<uint8_t> d(0x100 + (static_cast<size_t>(tracks) * block), 0);
  std::memcpy(d.data(), "MV - CPCEMU Disk-File\r\nDisk-Info\r\n", 34);
  d[0x30] = tracks;
  d[0x31] = 1;
  d[0x32] = block & 0xFF;
  d[0x33] = block >> 8;
  for (int t = 0; t < tracks; ++t) {
    const size_t base = 0x100 + (static_cast<size_t>(t) * block);
    std::memcpy(&d[base], "Track-Info\r\n", 12);
    d[base + 0x10] = static_cast<uint8_t>(t);
    d[base + 0x14] = 2;
    d[base + 0x15] = spt;
    d[base + 0x16] = 0x4E;
    d[base + 0x17] = 0xE5;
    for (int s = 0; s < spt; ++s) {
      const size_t si = base + 0x18 + (8 * static_cast<size_t>(s));
      d[si] = static_cast<uint8_t>(t);
      d[si + 2] = static_cast<uint8_t>(0xC1 + s);
      d[si + 3] = 2;
    }
    std::memset(&d[base + 0x100], 0xE5, static_cast<size_t>(spt) * 512);
  }
  return d;
}

}  // namespace

// The disc is not part of a KCDV: whatever FDC state a file holds, the CPU
// pushing bytes at the FDC data port afterwards never writes the disc that
// is inserted now. Hostile fills, and one crafted blob: a READ DATA in its
// execution phase with the direction flag claiming CPU-to-FDC.
TEST_F(SnapshotChunks, HostileFdcStateNeverWritesTheInsertedDisc) {
  subcycle::Machine a;
  build_plus(a);
  a.run_frame();
  const std::vector<uint8_t> blob = a.save_devices();
  const std::vector<DevRecord> recs = device_records(blob);
  const DevRecord& fdc = record(recs, "fdc");
  std::vector<std::pair<std::string, std::vector<uint8_t>>> cases;
  cases.emplace_back("0xFF", hostile(blob, fdc, 0xFF));
  cases.emplace_back("0x7F", hostile(blob, fdc, 0x7F));
  for (uint32_t seed = 1; seed < 9; ++seed)
    cases.emplace_back("seed " + std::to_string(seed),
                       hostile(blob, fdc, 0, seed));
  {
    // fdc_state's head: phase, cmd[9], cmd_len, cmd_count, mt/mf/sk, res[7],
    // res_len, res_count, dir_to_cpu ... data_pos (36), remaining (40),
    // trk_begin (44), trk_end (48).
    std::vector<uint8_t> c = hostile(blob, fdc, 0x00);
    uint8_t* st = &c[fdc.at + 1];
    st[0] = 1;                      // PH_EXEC
    st[1] = 0x06;                   // READ DATA
    st[10] = 9;                     // cmd_len
    st[24] = 0;                     // dir_to_cpu: CPU to FDC
    std::memset(&st[40], 0xFF, 4);  // remaining
    std::memset(&st[48], 0xFF, 4);  // trk_end
    cases.emplace_back("EXEC READ DATA, CPU to FDC", c);
  }
  for (const auto tier : {subcycle::Machine::RunTier::Faithful,
                          subcycle::Machine::RunTier::Fast}) {
    for (const auto& [what, bad] : cases) {
      SCOPED_TRACE(what + " tier " + std::to_string(static_cast<int>(tier)));
      subcycle::Machine b;
      build_plus(b);
      b.set_run_tier(tier);
      std::vector<uint8_t> dsk = blank_dsk();
      const std::vector<uint8_t> pristine = dsk;
      ASSERT_TRUE(b.insert_disk(dsk.data(), dsk.size()));
      ASSERT_TRUE(b.load_devices(bad));
      // DI : loop: OUT (C),A : JR loop -- BC = &FB7F, the FDC data port.
      const uint8_t code[] = {0xF3, 0xED, 0x79, 0x18, 0xFC};
      for (size_t i = 0; i < sizeof(code); ++i)
        b.poke_mem(static_cast<uint16_t>(0x8000 + i), code[i]);
      Z80Regs r = b.regs();
      r.pc = 0x8000;
      r.bc = 0xFB7F;
      r.af = 0xA500;
      r.sp = 0xC000;
      r.iff1 = r.iff2 = 0;
      r.halted = 0;
      b.set_regs(r);
      for (int f = 0; f < 3; ++f) b.run_frame();
      EXPECT_FALSE(b.disk_dirty()) << "the inserted disc was written";
      EXPECT_TRUE(dsk == pristine) << "the inserted disc changed";
    }
  }
}

TEST_F(SnapshotChunks, HostileStateIsClampedOnLoad) {
  subcycle::Machine a;
  build_plus(a);
  program(a);
  a.run_frame();
  const std::vector<uint8_t> blob = a.save_devices();
  const std::vector<DevRecord> recs = device_records(blob);
  subcycle::Machine b;
  build_plus(b);

  {  // Gate Array: pen indexes ink[17] on the next ink write
    ASSERT_TRUE(
        b.load_devices(hostile(blob, record(recs, "gate-array"), 0xFF)));
    GateArrayRegs g{};
    ga_peek(b.gate_array(), &g);
    EXPECT_LE(g.pen, 16);
    EXPECT_LE(g.mode, 3);
    EXPECT_LE(g.req_mode, 3);
    for (uint8_t ink : g.ink) EXPECT_LE(ink, 0x1F);
    b.io_write(0x7F00, 0x45);  // an ink write through the loaded pen
  }
  {  // Video: the sprite cull feeds a 16-entry candidate array
    ASSERT_TRUE(b.load_devices(hostile(blob, record(recs, "video"), 0x7F)));
    VideoRegs v{};
    video_peek(b.video(), &v);
    EXPECT_GE(v.sprite_candidates, 0);
    EXPECT_LE(v.sprite_candidates, 16);
  }
  {  // ASIC: sprite pixels are 4-bit palette indices
    ASSERT_TRUE(b.load_devices(hostile(blob, record(recs, "asic"), 0xFF)));
    for (int id = 0; id < 16; ++id)
      for (int x = 0; x < 16; ++x)
        for (int y = 0; y < 16; ++y)
          ASSERT_LE(asic_vid_sprite_pixel(b.asic(), id, x, y), 0x0F);
    for (int id = 0; id < 16; ++id) {
      uint16_t sx = 0, sy = 0;
      uint8_t mx = 0, my = 0;
      asic_vid_sprite_attr(b.asic(), id, &sx, &sy, &mx, &my);
      EXPECT_TRUE(mx == 0 || mx == 1 || mx == 2 || mx == 4) << int{mx};
      EXPECT_TRUE(my == 0 || my == 1 || my == 2 || my == 4) << int{my};
    }
    // Every bool goes back to 0/1. The palette write strobe's edge flag is
    // asic_state's last member, three padding bytes before the end (the
    // uint32_t vid_gen sets the alignment); the blob saves it as loaded.
    const std::vector<uint8_t> saved = b.save_devices();
    const DevRecord asic = record(device_records(saved), "asic");
    EXPECT_LE(saved[asic.at + asic.size - 4], 1) << "pal_wr_prev";
  }
  {  // PSG: a sel above 15 selects no register; levels are 5-bit
    ASSERT_TRUE(b.load_devices(hostile(blob, record(recs, "psg"), 0xFF)));
    PsgRegs p{};
    psg_peek(b.psg(), &p);
    EXPECT_EQ(psg_fast_read(b.psg(), 0, 0xFF), 0xFF);
    EXPECT_LE(p.env_level, 31);
    EXPECT_LE(p.env_step, 31);
    for (uint8_t l : p.chan_level) EXPECT_LE(l, 31);
    // The envelope prescaler phase is reduced below the prescaler (8) on
    // load: blobs from before beads-12ha hold it up to 255. Left out of range
    // it wraps the Fast tier's quiet-step count and envelope steps are lost;
    // in range, the next event is at most 16 steps away (the widest
    // prescaler, noise; every counter in this blob is already past its
    // period, so each expires on its next prescaler tick).
    EXPECT_GE(psg_batch_quiet_steps(b.psg()), 1u);
    EXPECT_LE(psg_batch_quiet_steps(b.psg()), 16u);
  }
  {  // Memory: the banking fields index the expansion / cartridge banks
    ASSERT_TRUE(b.load_devices(hostile(blob, record(recs, "memory"), 0xFF)));
    MemRegs m{};
    mem_peek(b.mem(), &m);
    EXPECT_LE(m.ram_ext, 7);
  }
  {  // Symbiface II: the drive and the mouse FIFO heads index their arrays
    ASSERT_TRUE(b.load_devices(hostile(blob, record(recs, "symbiface"), 0xFF)));
    Sf2Regs s{};
    sf2_peek(b.symbiface(), &s);
    EXPECT_LE(s.active_drive, 1);
    EXPECT_EQ(s.fifo_used, 0);
  }
  for (const uint8_t fill : {0xFF, 0x7F}) {  // plotter: NaN, then 3.4e38
    const std::vector<uint8_t> drawn = grow_plotter(blob, 4, 4);
    ASSERT_TRUE(b.load_devices(hostile(
        drawn, record(device_records(drawn), "plotter-hp7470a"), fill)));
    PlotterRegs p{};
    plotter_hp7470a_peek(b.plotter(), &p);
    // Bit-wise, read through memory: under -ffast-math a float argument is
    // assumed finite, and a test on its bits (or std::isfinite) folds.
    auto finite = [](const float* v) {
      uint32_t bits = 0;
      std::memcpy(&bits, v, sizeof(bits));
      return (bits & 0x7F800000u) != 0x7F800000u;
    };
    for (const float* v : {&p.pen_x, &p.pen_y}) {
      EXPECT_TRUE(finite(v)) << *v;
      EXPECT_LE(std::abs(*v), 32768.0f) << *v;
    }
    const PlotSeg* segs = nullptr;
    const size_t n = plotter_hp7470a_segments(b.plotter(), &segs);
    ASSERT_GT(n, 0u);
    for (size_t i = 0; i < n; ++i)
      for (const float* v :
           {&segs[i].x1, &segs[i].y1, &segs[i].x2, &segs[i].y2, &segs[i].radius,
            &segs[i].start_angle, &segs[i].sweep_angle}) {
        ASSERT_TRUE(finite(v)) << "segment " << i;
        ASSERT_LE(std::abs(*v), 32768.0f) << "segment " << i;
      }
    EXPECT_GE(segs[0].radius, 0.0f);
  }
  {  // RS232: rx_count bounds the RX FIFO
    ASSERT_TRUE(b.load_devices(hostile(blob, record(recs, "rs232"), 0xFF)));
    Rs232Regs r{};
    rs232_peek(b.rs232_card(), &r);
    EXPECT_LE(r.fifo_depth, 3);
  }
}

// The plotter's record is as long as the segments its count claims: a count
// past the record's end (or past the segment store) is refused whole.
TEST_F(SnapshotChunks, PlotterCountBeyondItsRecordIsRefused) {
  subcycle::Machine a;
  build_plus(a);
  a.run_frame();
  const std::vector<uint8_t> blob = a.save_devices();
  subcycle::Machine b;
  build_plus(b);
  const std::vector<uint8_t> before = b.save_devices();
  const uint32_t zero = 0;
  const DevRecord r = record(device_records(blob), "plotter-hp7470a");
  ASSERT_EQ(std::memcmp(&blob[r.at + 1], &zero, 4), 0) << "a fresh page";
  for (const uint32_t claim : {1u, 3u, 16385u, 0xFFFFFFFFu}) {
    SCOPED_TRACE(claim);
    std::vector<uint8_t> bad = grow_plotter(blob, 2, claim);
    std::string why;
    EXPECT_FALSE(b.load_devices(bad, &why));
    EXPECT_NE(why.find("plotter-hp7470a"), std::string::npos) << why;
    EXPECT_EQ(b.save_devices(), before) << "a refused blob changes nothing";
  }
  // Store full: 16384 segments are fine, one more is not (above).
  EXPECT_TRUE(b.load_devices(grow_plotter(blob, 16384, 16384)));
  const PlotSeg* segs = nullptr;
  EXPECT_EQ(plotter_hp7470a_segments(b.plotter(), &segs), 16384u);
}

// Snapshots made while the M4's response window was 0x600 bytes hold a shorter
// record of it, among those of the other devices.
TEST_F(SnapshotChunks, DeviceStateWithTheOlderM4RecordLoads) {
  subcycle::Machine a;
  build_classic(a);
  a.set_m4(true);
  const std::vector<uint8_t> resp(M4_RESPONSE_SIZE, 0xC3);
  a.m4_respond(resp.data(), M4_RESPONSE_SIZE);
  for (int i = 0; i < 3; ++i) a.run_frame();
  std::vector<uint8_t> blob = a.save_devices();

  // The record: its name, a 64-bit size, then the state, version first.
  const uint8_t name[] = {2, 'm', '4'};
  const auto rec =
      std::search(blob.begin(), blob.end(), std::begin(name), std::end(name));
  ASSERT_NE(rec, blob.end());
  const size_t size_at = static_cast<size_t>(rec - blob.begin()) + 3;
  const size_t state_at = size_at + 8;
  ASSERT_EQ(blob[state_at], 3);
  // The older ones end before the socket records.
  size_t const now = le32(blob, size_at);
  size_t older = now - M4_SOCKINFO_SIZE;
  blob[state_at] = 2;
  while (older > 0 && !m4_state_fits(&blob[state_at], older)) --older;
  ASSERT_GT(older, 0u);
  blob.erase(blob.begin() + static_cast<long>(state_at + older),
             blob.begin() + static_cast<long>(state_at + now));
  put_le32(blob, size_at, static_cast<uint32_t>(older));
  const auto window = std::search(blob.begin() + static_cast<long>(state_at),
                                  blob.end(), resp.begin(), resp.end());
  ASSERT_NE(window, blob.end());
  const size_t window_at = static_cast<size_t>(window - blob.begin());
  constexpr size_t kOldWindow = 0x600;
  put_le32(blob, size_at,
           le32(blob, size_at) -
               static_cast<uint32_t>(M4_RESPONSE_SIZE - kOldWindow));
  blob[state_at] = 1;
  blob.erase(blob.begin() + static_cast<long>(window_at + kOldWindow),
             blob.begin() + static_cast<long>(window_at + M4_RESPONSE_SIZE));
  blob[window_at + kOldWindow] = kOldWindow & 0xFF;  // the response's length
  blob[window_at + kOldWindow + 1] = kOldWindow >> 8;

  subcycle::Machine b;
  build_classic(b);
  std::string why;
  ASSERT_TRUE(b.load_devices(blob, &why)) << why;
  M4Regs r{};
  m4_peek(b.m4(), &r);
  EXPECT_EQ(r.response_len, kOldWindow);
  EXPECT_EQ(b.master_cycle(), a.master_cycle());
}

// The .SNA KCDV chunk holds no record for a peripheral that is not plugged
// in, and loading it leaves such a device as the live machine has it.
TEST_F(SnapshotChunks, KcdvLeavesOutUnpluggedDevices) {
  subcycle::Machine a;
  build_classic(a);
  a.run_frame();
  const std::vector<uint8_t> f = save(a);
  const std::vector<Chunk> cs = chunks_of(f);
  const Chunk* c = find_chunk(cs, "KCDV");
  ASSERT_NE(c, nullptr);
  const std::vector<uint8_t> kcdv(
      f.begin() + static_cast<std::ptrdiff_t>(c->at + 8),
      f.begin() + static_cast<std::ptrdiff_t>(c->at + 8 + c->len));
  std::vector<std::string> names;
  size_t state = 0;
  for (const DevRecord& r : device_records(kcdv)) {
    names.push_back(r.name);
    if (r.name != "memory") state += r.size;
  }
  for (const char* gone : {"plotter-hp7470a", "asic", "m4", "mf2", "rs232",
                           "symbiface", "amx", "light-gun"})
    EXPECT_EQ(std::find(names.begin(), names.end(), gone), names.end()) << gone;
  for (const char* kept : {"z80", "crtc", "gate-array", "memory", "fdc"})
    EXPECT_NE(std::find(names.begin(), names.end(), kept), names.end()) << kept;
  EXPECT_LT(state, 64u * 1024) << "a fresh board's state, memory aside";

  subcycle::Machine b;
  build_classic(b);
  plotter_hp7470a_set_plugged(b.plotter(), 1);
  ASSERT_EQ(load(b, f), 0);
  EXPECT_EQ(b.master_cycle(), a.master_cycle()) << "KCDV applied";
  PlotterRegs p{};
  plotter_hp7470a_peek(b.plotter(), &p);
  EXPECT_EQ(p.plugged, 1) << "no record: the live plotter is kept";
}

// The CRTC variant is a strap (a reset keeps it, and the host sets it only
// when it builds the board or from Settings / IPC): a KCDV saved with another
// variant, or a crafted one, never swaps the live machine's 6845. (The
// plugged flags are straps too, but the host re-applies them every frame.)
TEST_F(SnapshotChunks, StateLoadKeepsTheLiveCrtcType) {
  subcycle::Machine a;
  build_plus(a);
  a.set_crtc_type(3);
  a.run_frame();
  const std::vector<uint8_t> blob = a.save_devices();

  subcycle::Machine b;
  build_plus(b);
  b.set_crtc_type(1);
  ASSERT_TRUE(b.load_devices(blob));
  CrtcRegs c{};
  crtc_peek(b.crtc(), &c);
  EXPECT_EQ(c.type, 1) << "the blob swapped the CRTC variant";
  b.reset();
  crtc_peek(b.crtc(), &c);
  EXPECT_EQ(c.type, 1) << "and a reset kept the swap";
}

namespace {

// The packing of a memory chunk: E5 n b is n times b, E5 00 one E5.
std::vector<uint8_t> pack_bank(const uint8_t* bank) {
  std::vector<uint8_t> out;
  for (size_t i = 0; i < 0x10000;) {
    size_t n = 1;
    while (n < 255 && i + n < 0x10000 && bank[i + n] == bank[i]) ++n;
    if (n >= 4 || (bank[i] == 0xE5 && n > 1)) {
      out.insert(out.end(), {0xE5, static_cast<uint8_t>(n), bank[i]});
    } else if (bank[i] == 0xE5) {
      out.insert(out.end(), {0xE5, 0x00});
    } else {
      out.insert(out.end(), n, bank[i]);
    }
    i += n;
  }
  return out;
}

void add_chunk(std::vector<uint8_t>& f, const char* id,
               const std::vector<uint8_t>& data) {
  f.insert(f.end(), id, id + 4);
  const size_t at = f.size();
  f.resize(at + 4);
  put_le32(f, at, static_cast<uint32_t>(data.size()));
  f.insert(f.end(), data.begin(), data.end());
}

// The snapshot's header, with no RAM dump and no chunks.
std::vector<uint8_t> header_only(const std::vector<uint8_t>& f) {
  std::vector<uint8_t> h(f.begin(), f.begin() + sizeof(t_SNA_header));
  h[offsetof(t_SNA_header, ram_size)] = 0;
  h[offsetof(t_SNA_header, ram_size) + 1] = 0;
  return h;
}

}  // namespace

// SNA v3 as WinAPE and RASM write it: no dump, the RAM in packed chunks.
TEST_F(SnapshotChunks, MemoryChunksHoldTheRam) {
  subcycle::Machine a;
  build_classic(a);
  for (size_t i = 0; i < 0x20000; ++i)
    a.ram_write(i, static_cast<uint8_t>((i % 1024) < 700 ? i >> 10 : i * 7));
  for (size_t i = 0x9000; i < 0x9400; i += 3) a.ram_write(i, 0xE5);
  a.ram_write(0x1FFFF, 0xE5);
  std::vector<uint8_t> ram(0x20000);
  a.ram_copy(0, ram.data(), ram.size());
  const std::vector<uint8_t> whole = save(a);

  std::vector<uint8_t> packed = header_only(whole);
  add_chunk(packed, "MEM0", pack_bank(ram.data()));
  add_chunk(packed, "NOTE", {1, 2, 3});
  add_chunk(packed, "MEM1", {ram.begin() + 0x10000, ram.end()});  // unpacked
  // A bank can also follow a dump of the base RAM.
  std::vector<uint8_t> mixed(whole.begin(),
                             whole.begin() + sizeof(t_SNA_header) + 0x10000);
  mixed[offsetof(t_SNA_header, ram_size)] = 64;
  add_chunk(mixed, "MEM1", pack_bank(ram.data() + 0x10000));

  for (const auto* f : {&packed, &mixed}) {
    subcycle::Machine b;
    build_classic(b);
    ASSERT_EQ(load(b, *f), 0);
    std::vector<uint8_t> got(0x20000);
    b.ram_copy(0, got.data(), got.size());
    EXPECT_TRUE(got == ram);
  }
}

// A file whose RAM cannot be had is refused before the machine is touched.
TEST_F(SnapshotChunks, BadMemoryChunksLeaveTheMachineAlone) {
  subcycle::Machine a;
  build_classic(a);
  const std::vector<uint8_t> whole = save(a);
  const std::vector<uint8_t> bank(0x10000, 0x5A);
  const std::vector<uint8_t> good = pack_bank(bank.data());
  std::vector<uint8_t> too_long = good;
  too_long.push_back(0);
  std::vector<uint8_t> cut_code = good;
  cut_code.back() = 0xE5;

  std::vector<std::pair<std::vector<uint8_t>, int>> files;
  const auto with =
      [&](std::initializer_list<std::pair<const char*, std::vector<uint8_t>>>
              chunks,
          int rc) {
        std::vector<uint8_t> f = header_only(whole);
        for (const auto& [id, data] : chunks) add_chunk(f, id, data);
        files.emplace_back(std::move(f), rc);
      };
  with({}, ERR_SNA_INVALID);                             // no RAM at all
  with({{"MEM1", good}}, ERR_SNA_INVALID);               // no base RAM
  with({{"MEM0", {0xE5, 10, 1}}}, ERR_SNA_INVALID);      // short of a bank
  with({{"MEM0", too_long}}, ERR_SNA_INVALID);           // past it
  with({{"MEM0", cut_code}}, ERR_SNA_INVALID);           // ends in a code
  with({{"MEM0", good}, {"MEM2", good}}, ERR_SNA_SIZE);  // a 192K machine's
  with({{"MEM0", good}, {"MX40", good}}, ERR_SNA_SIZE);
  std::vector<uint8_t> truncated = header_only(whole);
  add_chunk(truncated, "MEM0", good);
  truncated.resize(truncated.size() - 9);
  files.emplace_back(std::move(truncated), ERR_SNA_INVALID);

  subcycle::Machine b;
  build_classic(b);
  b.ram_write(0x4321, 0x99);
  b.run_frame();
  const std::vector<uint8_t> before = b.save_devices(true);
  for (size_t i = 0; i < files.size(); ++i) {
    EXPECT_EQ(load(b, files[i].first), files[i].second) << i;
    EXPECT_EQ(b.ram_read(0x4321), 0x99) << i;
    EXPECT_TRUE(b.save_devices(true) == before) << i;
  }
}

// WinAPE keeps RMR2 at 0x8C6 of the chunk, not at the documented 0x8F5.
TEST_F(SnapshotChunks, Rmr2IsReadFromEitherPlace) {
  subcycle::Machine a;
  std::vector<uint8_t> f = without_chunk(plus_snapshot(a), "KCDV");
  const auto chunks = chunks_of(f);
  const Chunk* c = find_chunk(chunks, "CPC+");
  ASSERT_NE(c, nullptr);
  uint8_t* p = &f[c->at + 8];
  EXPECT_EQ(p[ASIC_PLUS_CHUNK_RMR2], 0xB8);
  EXPECT_EQ(p[ASIC_PLUS_CHUNK_RMR2_WINAPE], 0xB8) << "written to both";
  p[ASIC_PLUS_CHUNK_RMR2] = p[ASIC_PLUS_CHUNK_RMR2_WINAPE] = 0xB9;
  for (const int gone : {ASIC_PLUS_CHUNK_RMR2, ASIC_PLUS_CHUNK_RMR2_WINAPE}) {
    std::vector<uint8_t> one = f;
    one[c->at + 8 + static_cast<size_t>(gone)] = 0;
    subcycle::Machine b;
    build_plus(b);
    ASSERT_EQ(load(b, one), 0);
    expect_asic_programmed(b);
    // The memory's half: cartridge page 1. The ASIC has the register page.
    EXPECT_EQ(mem_cart_rmr2(b.memory()), 0xA1) << "without byte " << gone;
  }
}

// The format numbers the 6128 Plus 4; konCePCja up to 6.11 wrote 3.
TEST_F(SnapshotChunks, PlusModelNumbers) {
  subcycle::Machine a;
  std::vector<uint8_t> f = plus_snapshot(a);
  constexpr size_t kModel = offsetof(t_SNA_header, cpc_model);
  EXPECT_EQ(f[kModel], 4);
  for (const uint8_t model : {3, 4, 5, 6}) {
    f[kModel] = model;
    subcycle::Machine b;
    build_plus(b);
    ASSERT_EQ(load(b, f), 0);
    EXPECT_TRUE(a.save_devices(true) == b.save_devices(true))
        << "model " << static_cast<int>(model) << ": KCDV not used";
  }
  subcycle::Machine classic;
  build_classic(classic);
  EXPECT_EQ(save(classic)[kModel], 2);
}

TEST_F(SnapshotChunks, HeaderHoldsTheWholeCrtcState) {
  subcycle::Machine a;
  build_classic(a);
  a.set_crtc_type(1);
  a.io_write(0xBC00, 0);
  a.io_write(0xBD00, 63);
  a.io_write(0xBC00, 5);
  a.io_write(0xBD00, 20);
  crtc_restore_v3(a.crtc(), 0x3000, 300, 10, 38, 2, 0, 0, 0x80, 11);
  std::vector<uint8_t> f = save(a);
  EXPECT_EQ(f[offsetof(t_SNA_header, crtc_type)], 1);
  EXPECT_EQ(f[offsetof(t_SNA_header, crtc_vt_adjust_count)], 11);
  EXPECT_EQ(f[offsetof(t_SNA_header, frame_scanline)], 300 & 0xFF);
  EXPECT_EQ(f[offsetof(t_SNA_header, frame_scanline) + 1], 300 >> 8);

  subcycle::Machine b;
  build_classic(b);
  b.set_crtc_type(1);
  ASSERT_EQ(load(b, without_chunk(f, "KCDV")), 0);
  CrtcRegs r{};
  crtc_peek(b.crtc(), &r);
  EXPECT_EQ(r.vta, 11);
  EXPECT_EQ(r.vcc, 38);

  // The first line of the adjust counts 0, and is one of its lines all the
  // same.
  crtc_restore_v3(a.crtc(), 0x3000, 300, 10, 38, 2, 0, 0, 0x80, 0);
  f = save(a);
  EXPECT_EQ(f[offsetof(t_SNA_header, crtc_flags)] & 0x80, 0x80);
}

// The two bytes at &A2 are the scanline in the frame, whatever the envelope
// does; a file without KCDV starts the envelope R13 names.
TEST_F(SnapshotChunks, HeaderAloneStartsTheEnvelopeAnew) {
  subcycle::Machine a;
  build_classic(a);
  a.psg_poke(11, 200);
  a.psg_poke(12, 0);
  a.psg_poke(13, 0x0D);  // up once, then held at the top
  std::vector<uint8_t> f = without_chunk(save(a), "KCDV");
  f[offsetof(t_SNA_header, frame_scanline)] = 0x37;
  f[offsetof(t_SNA_header, frame_scanline) + 1] = 0x01;
  subcycle::Machine b;
  build_classic(b);
  ASSERT_EQ(load(b, f), 0);
  PsgRegs r{};
  psg_peek(b.psg(), &r);
  EXPECT_EQ(r.reg[13], 0x0D);
  EXPECT_EQ(r.env_level, 0);
  EXPECT_EQ(r.env_direction, 0x01);
  for (int i = 0; i < 12; ++i) b.run_frame();
  psg_peek(b.psg(), &r);
  EXPECT_EQ(r.env_level, 31) << "it runs";
}

// A plain CPC's snapshot says nothing about the Plus: what the machine showed
// before must not stay on the screen, and its inks must reach the ASIC.
TEST_F(SnapshotChunks, ClassicSnapshotOnAUsedPlus) {
  subcycle::Machine a;
  build_classic(a);
  a.io_write(0x7F00, 0x00);  // pen 0
  a.io_write(0x7F00, 0x4B);  // bright white
  const std::vector<uint8_t> f = save(a);

  subcycle::Machine b;
  build_plus(b);
  program(b);
  ASSERT_EQ(load(b, f), 0);
  AsicRegs r{};
  asic_peek(b.asic(), &r);
  EXPECT_EQ(r.pri_line, 0);
  EXPECT_EQ(r.split_line, 0);
  EXPECT_EQ(r.hscroll, 0);
  EXPECT_EQ(r.vscroll, 0);
  EXPECT_EQ(r.page_on, 0);
  EXPECT_EQ(r.locked, 1);
  uint16_t x = 0, y = 0;
  uint8_t mx = 9, my = 9;
  asic_vid_sprite_attr(b.asic(), 0, &x, &y, &mx, &my);
  EXPECT_EQ(mx, 0) << "sprite still shown";
  EXPECT_EQ(asic_vid_palette(b.asic(), 0), 0xFFF);
}

// A save that fails half-way leaves the file that was there.
TEST_F(SnapshotChunks, AFailedSaveKeepsTheOldFile) {
  if (!ScopedFileSizeLimit::supported()) GTEST_SKIP();
  subcycle::Machine a;
  build_classic(a);
  const std::vector<uint8_t> before = save(a);
  a.ram_write(0x4000, 0x77);
  const std::string path = (dir_ / "save.sna").string();
  {
    ScopedFileSizeLimit const limit(50000);
    ASSERT_TRUE(limit.active());
    EXPECT_EQ(snapshot_save_machine(a, path), ERR_SNA_WRITE);
  }
  std::ifstream in(path, std::ios::binary);
  const std::vector<uint8_t> after((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
  EXPECT_TRUE(after == before);
  EXPECT_EQ(std::distance(std::filesystem::directory_iterator(dir_), {}), 1)
      << "a temporary file was left";
}

// The firmware ROMs are configuration: a state blob (from another firmware,
// or a crafted file) never replaces them.
TEST(MemoryStateLoad, KeepsTheLiveFirmware) {
  std::vector<uint8_t> ma(mem_state_size(), 0), mb(mem_state_size(), 0);
  const Device a = mem_init(ma.data());
  const Device b = mem_init(mb.data());
  const std::vector<uint8_t> rom_a(0x4000, 0xAA), rom_b(0x4000, 0x55);
  mem_load_lower_rom(&a, rom_a.data(), rom_a.size());
  mem_load_upper_rom(&a, rom_a.data(), rom_a.size());
  mem_load_lower_rom(&b, rom_b.data(), rom_b.size());
  mem_load_upper_rom(&b, rom_b.data(), rom_b.size());
  std::vector<uint8_t> blob(a.state_size(a.self));
  a.save(a.self, blob.data());
  b.load(b.self, blob.data());
  // Reset state: both ROMs enabled (rom_config 0), so the CPU sees them.
  EXPECT_EQ(mem_peek_cpu(&b, 0x0000), 0x55) << "lower ROM replaced";
  EXPECT_EQ(mem_peek_cpu(&b, 0xC000), 0x55) << "upper ROM replaced";
}

// The same for an older blob (v1, v2: shorter than this build's mem_state):
// its state is taken up to its own size around the ROMs, the expansion RAM
// appended after it is found, and the firmware stays the live one.
TEST(MemoryStateLoad, OlderBlobsKeepTheLiveFirmware) {
  std::vector<uint8_t> ma(mem_state_size(), 0);
  const Device a = mem_init(ma.data());
  const std::vector<uint8_t> rom_a(0x4000, 0xAA), rom_b(0x4000, 0x55);
  mem_load_lower_rom(&a, rom_a.data(), rom_a.size());
  mem_load_upper_rom(&a, rom_a.data(), rom_a.size());
  std::vector<uint8_t> exp_a(0x10000);
  for (size_t i = 0; i < exp_a.size(); ++i)
    exp_a[i] = static_cast<uint8_t>((i * 7) ^ (i >> 8));
  mem_attach_expansion(&a, exp_a.data(), exp_a.size());
  mem_poke_cpu(&a, 0x4000, 0x3C);  // base RAM, under no ROM
  std::vector<uint8_t> v3(a.state_size(a.self));
  a.save(a.self, v3.data());
  ASSERT_EQ(v3[0], 4);
  const size_t s3 = mem_blob_state_size(4);  // the current blob's state

  for (uint8_t ver : {uint8_t{1}, uint8_t{2}, uint8_t{3}}) {
    const size_t sv = mem_blob_state_size(ver);
    ASSERT_LE(sv, s3);  // v3 = v4's size (its fields fill the padding)
    std::vector<uint8_t> old(1 + sv + exp_a.size());
    old[0] = ver;
    std::memcpy(old.data() + 1, v3.data() + 1, sv);
    std::memcpy(old.data() + 1 + sv, v3.data() + 1 + s3, exp_a.size());

    std::vector<uint8_t> mb(mem_state_size(), 0);
    const Device b = mem_init(mb.data());
    mem_load_lower_rom(&b, rom_b.data(), rom_b.size());
    mem_load_upper_rom(&b, rom_b.data(), rom_b.size());
    std::vector<uint8_t> exp_b(0x10000, 0);
    mem_attach_expansion(&b, exp_b.data(), exp_b.size());
    b.load(b.self, old.data());
    EXPECT_EQ(mem_peek_cpu(&b, 0x0000), 0x55) << "v" << int(ver) << " lower";
    EXPECT_EQ(mem_peek_cpu(&b, 0xC000), 0x55) << "v" << int(ver) << " upper";
    EXPECT_EQ(mem_peek_ram(&b, 0x4000), 0x3C) << "v" << int(ver) << " RAM";
    EXPECT_EQ(exp_b, exp_a) << "v" << int(ver) << ": expansion offset";
  }
}
