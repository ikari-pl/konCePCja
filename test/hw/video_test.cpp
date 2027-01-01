/* video_test.cpp — the Gate Array pixel path: address mapping, per-mode decode,
 * palette, and an active-line render. Golden data. See
 * docs/hardware/video-device.md. */

#include "hw/video.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <set>
#include <utility>
#include <vector>

#include "frame_dump.h"

namespace {
// A mode-0 byte whose two pixels are both `pen` (4-bit). Real GA plane layout
// (matches the legacy M0Map): pen bit 0 (LSB) is carried on byte bits 7/6, pen
// bit 1 on 3/2, pen bit 2 on 5/4, pen bit 3 (MSB) on 1/0.
uint8_t mode0_solid(uint8_t pen) {
  const uint8_t p3 = (pen >> 3) & 1, p2 = (pen >> 2) & 1, p1 = (pen >> 1) & 1,
                p0 = pen & 1;
  return static_cast<uint8_t>((p0 << 7) | (p0 << 6) | (p2 << 5) | (p2 << 4) |
                              (p1 << 3) | (p1 << 2) | (p3 << 1) | p3);
}
}  // namespace

TEST(Video, AddressMapping) {
  EXPECT_EQ(vid_byte_addr(0x3000, 0, 0), 0xC000)
      << "screen base MA 0x3000 → RAM 0xC000";
  EXPECT_EQ(vid_byte_addr(0x3000, 0, 1), 0xC001) << "byte 1 of the character";
  EXPECT_EQ(vid_byte_addr(0x3000, 1, 0), 0xC800)
      << "RA=1 → +0x800 (2K scanline stride)";
  EXPECT_EQ(vid_byte_addr(0x3000, 7, 0), 0xF800) << "RA=7 → +7*0x800";
  EXPECT_EQ(vid_byte_addr(0x3001, 0, 0), 0xC002) << "MA+1 → +2 bytes";
}

TEST(Video, ModeDecode) {
  uint8_t pens[8];
  // Mode 0: 0xAA = 10101010 → px0 = (1,1,1,1)=15, px1 = (0,0,0,0)=0.
  EXPECT_EQ(vid_decode(0, 0xAA, pens), 2);
  EXPECT_EQ(pens[0], 15);
  EXPECT_EQ(pens[1], 0);
  // Mode 1: 0xA7 → 1,2,3,2 (real GA plane order: high plane = bit3-k, low =
  // bit7-k).
  EXPECT_EQ(vid_decode(1, 0xA7, pens), 4);
  EXPECT_EQ(pens[0], 1);
  EXPECT_EQ(pens[1], 2);
  EXPECT_EQ(pens[2], 3);
  EXPECT_EQ(pens[3], 2);
  // Mode 2: 0x81 = 10000001 → 1,0,0,0,0,0,0,1 (MSB first).
  EXPECT_EQ(vid_decode(2, 0x81, pens), 8);
  EXPECT_EQ(pens[0], 1);
  EXPECT_EQ(pens[7], 1);
  for (int i = 1; i < 7; ++i) EXPECT_EQ(pens[i], 0);
}

// Hardware-exact mode-0 pen bit assignment (matches the legacy M0Map / real
// Gate Array): for pixel 0 the pen bits are byte bit7 → P0, bit3 → P1, bit5 →
// P2, bit1 → P3 (pixel 1 uses bits 6/2/4/0). A regression swapped bit3↔bit5
// (pen bits 1↔2), which decoded e.g. 0xF3 to pen 11 instead of pen 13 — turning
// Burnin' Rubber's grey mode-0 fence fill black. These expected values come
// straight from src/crtc.cpp's M0Map lookup table (the oracle).
TEST(Video, ModeDecode0Hardware) {
  uint8_t p[8];
  auto pens0 = [&](uint8_t b) {
    vid_decode(0, b, p);
    return std::pair<int, int>(p[0], p[1]);
  };
  EXPECT_EQ(pens0(0xF3), (std::pair<int, int>(13, 13)));  // fence fill = grey
  EXPECT_EQ(pens0(0x9F), (std::pair<int, int>(11, 14)));
  EXPECT_EQ(pens0(0x08), (std::pair<int, int>(2, 0)));  // bit3 → pen bit1
  EXPECT_EQ(pens0(0x20), (std::pair<int, int>(4, 0)));  // bit5 → pen bit2
  EXPECT_EQ(pens0(0x80), (std::pair<int, int>(1, 0)));
  EXPECT_EQ(pens0(0xAA), (std::pair<int, int>(15, 0)));
}

// Mode 3 (undocumented, gate-array.md §"Mode 3"): 2 px/byte at mode 0's width,
// but only pens 0-3 — mode 1's P0/P1 bits, with mode 0's P2/P3 planes IGNORED.
// Literal-byte ground truth (not a re-derivation of the decode).
TEST(Video, ModeDecode3Hardware) {
  uint8_t p[8];
  auto pens3 = [&](uint8_t b) {
    const int n = vid_decode(3, b, p);
    EXPECT_EQ(n, 2) << "mode 3 emits 2 pixels per byte";
    return std::pair<int, int>(p[0], p[1]);
  };
  EXPECT_EQ(pens3(0x00), (std::pair<int, int>(0, 0)));
  EXPECT_EQ(pens3(0x88), (std::pair<int, int>(3, 0)));  // bit7|bit3 → px0 = 3
  EXPECT_EQ(pens3(0x44), (std::pair<int, int>(0, 3)));  // bit6|bit2 → px1 = 3
  EXPECT_EQ(pens3(0x80), (std::pair<int, int>(1, 0)));
  EXPECT_EQ(pens3(0x08), (std::pair<int, int>(2, 0)));
  EXPECT_EQ(pens3(0xCC), (std::pair<int, int>(3, 3)));
  // The discriminator: bits 5 and 1 are mode 0's P2/P3 — mode 3 must DROP them,
  // so a byte that would light high pens in mode 0 decodes to pen 0 here.
  EXPECT_EQ(pens3(0x22), (std::pair<int, int>(0, 0)))
      << "mode 3 has no P2/P3: inks stay in 0-3";
  EXPECT_EQ(vid_px_per_char(3), 4) << "mode 3 is 160 px wide, like mode 0";
}

// vid_decode_lut must be byte-identical to vid_decode over the WHOLE input
// domain — it reads the table every painter of the Device draws from. Modes 0-3
// are the real 2-bit register values; 4-7 exercise the "mode > 3 folds to
// mode 2" arm both functions share.
TEST(VideoDecodeLut, MatchesScalarOverWholeDomain) {
  for (unsigned mode = 0; mode < 8; ++mode) {
    for (int byte = 0; byte < 256; ++byte) {
      uint8_t ref[8] = {0}, lut[8] = {0};
      const int n_ref = vid_decode(static_cast<uint8_t>(mode),
                                   static_cast<uint8_t>(byte), ref);
      const int n_lut = vid_decode_lut(static_cast<uint8_t>(mode),
                                       static_cast<uint8_t>(byte), lut);
      ASSERT_EQ(n_lut, n_ref)
          << "count differs at mode " << mode << " byte " << byte;
      for (int p = 0; p < n_ref; ++p)
        ASSERT_EQ(lut[p], ref[p]) << "pen differs at mode " << mode << " byte "
                                  << byte << " px " << p;
    }
  }
}

// The 32-entry hardware colour table: 27 distinct colours with 5 documented
// duplicate index pairs, and the 0.5-level (128) rung really present. Anchored
// to literal RGB values, independent of the palette packer.
TEST(Video, PaletteHardwareColoursAndDuplicates) {
  auto rgb = [](uint8_t idx) {
    uint8_t r, g, b;
    vid_hw_rgb(idx, &r, &g, &b);
    return std::array<uint8_t, 3>{r, g, b};
  };
  // The 5 duplicate pairs (same RGB, different index):
  EXPECT_EQ(rgb(0), rgb(1));   // 0x00,0x01 → grey (128,128,128)
  EXPECT_EQ(rgb(2), rgb(17));  // 0x02,0x11 → sea green (0,255,128)
  EXPECT_EQ(rgb(3), rgb(9));   // 0x03,0x09 → pastel yellow (255,255,128)
  EXPECT_EQ(rgb(4), rgb(16));  // 0x04,0x10 → blue (0,0,128)
  EXPECT_EQ(rgb(5), rgb(8));   // 0x05,0x08 → magenta (255,0,128)
  EXPECT_EQ(rgb(0), (std::array<uint8_t, 3>{128, 128, 128}));
  EXPECT_EQ(rgb(11), (std::array<uint8_t, 3>{255, 255, 255})) << "bright white";
  EXPECT_EQ(rgb(20), (std::array<uint8_t, 3>{0, 0, 0})) << "black";
  EXPECT_EQ(rgb(6), (std::array<uint8_t, 3>{0, 128, 128}))
      << "half-level (0.5 = 128) channels are real";
  // Exactly 27 distinct colours across the 32 indices (three levels per RGB).
  std::set<std::array<uint8_t, 3>> distinct;
  for (int i = 0; i < 32; ++i) distinct.insert(rgb(static_cast<uint8_t>(i)));
  EXPECT_EQ(distinct.size(), 27u) << "3×3×3 = 27 hardware colours";
}

TEST(Video, Palette) {
  uint8_t r, g, b;
  vid_hw_rgb(20, &r, &g, &b);
  EXPECT_EQ(r, 0);
  EXPECT_EQ(g, 0);
  EXPECT_EQ(b, 0);  // black
  vid_hw_rgb(11, &r, &g, &b);
  EXPECT_EQ(r, 255);
  EXPECT_EQ(g, 255);
  EXPECT_EQ(b, 255);  // white
  vid_hw_rgb(18, &r, &g, &b);
  EXPECT_EQ(r, 0);
  EXPECT_EQ(g, 255);
  EXPECT_EQ(b, 0);  // bright green
  vid_hw_rgb(12, &r, &g, &b);
  EXPECT_EQ(r, 255);
  EXPECT_EQ(g, 0);
  EXPECT_EQ(b, 0);  // bright red
  vid_hw_rgb(21, &r, &g, &b);
  EXPECT_EQ(r, 0);
  EXPECT_EQ(g, 0);
  EXPECT_EQ(b, 255);  // bright blue
}

TEST(Video, RenderActiveLine) {
  std::vector<uint8_t> ram(0x10000, 0);
  ram[vid_byte_addr(0x3000, 0, 0)] = 0xA7;  // mode-1 pens 2,1,3,1
  ram[vid_byte_addr(0x3000, 0, 1)] = 0x00;  // pens 0,0,0,0
  // ink[pen] = hardware colour: 0→black, 1→red, 2→green, 3→white.
  const uint8_t ink[17] = {20, 12, 18, 11};
  uint8_t out[8 * 3] = {0};
  const int px =
      vid_render_line(ram.data(), 1, ink, 0x3000, 0, /*chars=*/1, out);
  EXPECT_EQ(px, 8) << "one char in mode 1 = 2 bytes * 4 px";
  // First 4 pixels (byte 0 = 0xA7 → pens 1,2,3,2 → red,green,white,green):
  EXPECT_EQ(out[0], 255);
  EXPECT_EQ(out[1], 0);
  EXPECT_EQ(out[2], 0);  // px0 red
  EXPECT_EQ(out[3], 0);
  EXPECT_EQ(out[4], 255);
  EXPECT_EQ(out[5], 0);  // px1 green
  EXPECT_EQ(out[6], 255);
  EXPECT_EQ(out[7], 255);
  EXPECT_EQ(out[8], 255);  // px2 white
  EXPECT_EQ(out[9], 0);
  EXPECT_EQ(out[10], 255);
  EXPECT_EQ(out[11], 0);  // px3 green
  // Next 4 (byte 1 = 0x00 → pens 0,0,0,0 → black):
  EXPECT_EQ(out[12], 0);
  EXPECT_EQ(out[13], 0);
  EXPECT_EQ(out[14], 0);  // px4 black
}

TEST(Video, RenderFrameColourBands) {
  // GEOMETRY / pipeline test: band layout, frame dimensions, and MA addressing.
  // The bands are encoded with mode0_solid and read back with vid_render, which
  // share the pen-decode convention — so this is NOT a decode oracle (see
  // Video.ModeDecode0Hardware, which feeds literal bytes). The raw-byte block
  // at the end guards the render path's decode with independent ground truth.
  //
  // Mode 0 (16 colours, 160x200). 40 chars/row; column c shows pen (c % 16), so
  // the frame is 16 vertical colour bands. Distinct inks for the 16 pens.
  const uint8_t ink[17] = {20, 4,  21, 6,  22, 18, 19, 11, 12,
                           24, 13, 14, 15, 10, 30, 2,  0};
  std::vector<uint8_t> ram(0x10000, 0);
  const uint8_t r0mode = 0, r1 = 40, r6 = 25, r9 = 7;
  const uint16_t ma_start = 0x3000;
  for (uint8_t row = 0; row < r6; ++row) {
    const uint16_t ma_base = static_cast<uint16_t>(ma_start + row * r1);
    for (uint8_t ra = 0; ra <= r9; ++ra)
      for (uint8_t ch = 0; ch < r1; ++ch) {
        const uint8_t byte = mode0_solid(static_cast<uint8_t>(ch % 16));
        ram[vid_byte_addr(static_cast<uint16_t>(ma_base + ch), ra, 0)] = byte;
        ram[vid_byte_addr(static_cast<uint16_t>(ma_base + ch), ra, 1)] = byte;
      }
  }
  const int width = r1 * vid_px_per_char(r0mode);  // 40*4 = 160
  const int height = r6 * (r9 + 1);                // 25*8 = 200
  std::vector<uint8_t> fb(static_cast<size_t>(width) * height * 3, 0);
  vid_render_frame(ram.data(), r0mode, ink, ma_start, r1, r6, r9, fb.data());

  EXPECT_EQ(width, 160);
  EXPECT_EQ(height, 200);
  // Pixel 0 = pen 0 = ink 20 = black; pixels 8..9 (char 1) = pen 1 = ink 4 =
  // {0,0,128}.
  EXPECT_EQ(fb[0], 0);
  EXPECT_EQ(fb[1], 0);
  EXPECT_EQ(fb[2], 0);
  const int px_ch1 = 4;  // char 1 starts at pixel 4 (4 px/char in mode 0)
  EXPECT_EQ(fb[px_ch1 * 3 + 2], 128) << "char 1 = pen 1 = ink 4 = blue";

  // Independent decode guard: overwrite char 0 with the RAW literal byte 0xAA
  // and char 1 with 0x00 — bypassing mode0_solid entirely. Ground truth from
  // Video.ModeDecode0Hardware: 0xAA → pens (15, 0), 0x00 → pens (0, 0). So the
  // rendered pixels must satisfy pen equalities without knowing any RGB value:
  // char0.px1, char1.px0, char1.px1 are all pen 0 (equal colour), and
  // char0.px0 (pen 15) differs from them.
  for (uint8_t ra = 0; ra <= r9; ++ra) {
    ram[vid_byte_addr(ma_start + 0, ra, 0)] = 0xAA;
    ram[vid_byte_addr(ma_start + 0, ra, 1)] = 0xAA;
    ram[vid_byte_addr(ma_start + 1, ra, 0)] = 0x00;
    ram[vid_byte_addr(ma_start + 1, ra, 1)] = 0x00;
  }
  vid_render_frame(ram.data(), r0mode, ink, ma_start, r1, r6, r9, fb.data());
  auto px = [&](int c, int k) {  // RGB triple of char c, sub-pixel k, top row
    const int i = (c * vid_px_per_char(r0mode) + k) * 3;
    return std::array<uint8_t, 3>{fb[i], fb[i + 1], fb[i + 2]};
  };
  EXPECT_EQ(px(1, 0), px(1, 1)) << "0x00 → pens (0,0): both sub-pixels equal";
  EXPECT_EQ(px(0, 1), px(1, 0)) << "char0.px1 and char1.px0 are both pen 0";
  EXPECT_NE(px(0, 0), px(0, 1)) << "0xAA → pen 15 (px0) ≠ pen 0 (px1)";

  dump_frame("cpc_frame", fb, width, height);
}

// ---- Live video Device: GA + CRTC + memory + video on a board ----

#include "hw/board.h"
#include "hw/crtc.h"
#include "hw/gate_array.h"
#include "hw/memory.h"

namespace {
// Injects a scripted sequence of Gate Array register writes over the first
// ticks, then idles — sets mode/palette on a running board without disturbing
// the clock.
struct Injector {
  const uint8_t* seq;
  int len;
  int tick;
};
void inj_tick(void* self, const Bus*, Bus* out) {
  Injector* j = static_cast<Injector*>(self);
  if (j->tick < j->len) {
    out->cpu.iorq = true;
    out->cpu.wr = true;
    out->cpu.addr = 0x7F00;
    out->cpu.data = j->seq[j->tick];
  }
  j->tick++;
}
size_t inj_size(const void*) { return sizeof(Injector); }
void inj_sl(const void*, void*) {}
Device inj_device(Injector* j) {
  return Device{j,
                "inj",
                inj_tick,
                [](void*) {},
                inj_size,
                [](const void*, void*) {},
                [](void*, const void*) {}};
}
}  // namespace

TEST(Video, LiveDeviceRendersActiveAndBorder) {
  // GA setup: mode 1; pen 0 → ink 20 (the whole active area, since RAM = 0 →
  // pen 0); the border pen (16) → ink 6. Bytes are raw GA-port writes: 0x81 =
  // mode 1; 0x00/0x54 = pen 0 ink 20; 0x10/0x46 = border pen ink 6.
  const uint8_t seq[] = {0x81, 0x00, 0x54, 0x10, 0x46};

  std::vector<uint8_t> gmem(ga_state_size());
  Device gdev = ga_init(gmem.data());
  std::vector<uint8_t> cmem(crtc_state_size());
  Device cdev = crtc_init(cmem.data());
  std::vector<uint8_t> mmem(mem_state_size());
  Device mdev = mem_init(mmem.data());
  std::vector<uint8_t> vmem(video_state_size());
  Device vdev = video_init(vmem.data());
  Injector inj{seq, static_cast<int>(sizeof(seq)), 0};

  Board board;
  board_init(&board);
  board_add(&board, gdev);
  board_add(&board, inj_device(&inj));
  board_add(&board, cdev);
  board_add(&board, mdev);
  board_add(&board, vdev);
  board_reset(&board);

  const uint8_t std_regs[10] = {63, 40, 46, 0x8E, 38, 0, 25, 30, 0, 7};
  for (uint8_t i = 0; i < 10; ++i) crtc_poke_reg(&cdev, i, std_regs[i]);
  crtc_poke_reg(&cdev, 12, 0x30);
  // Screen RAM left at 0 → every active pixel decodes to pen 0.

  const int w = 768, h = 272;  // the full monitor window
  std::vector<uint8_t> fb(static_cast<size_t>(w) * h * 3, 0);
  video_attach(&vdev, &gdev, fb.data(), w, h);

  VideoRegs vr{};
  for (int tick = 0; tick < 1400000 && vr.frames < 3; ++tick) {  // a few frames
    board_tick(&board);
    video_peek(&vdev, &vr);
  }
  ASSERT_GE(vr.frames, 2u) << "the live renderer completed frames";

  auto rgb = [](uint8_t colour) {
    uint8_t r, g, b;
    vid_hw_rgb(colour, &r, &g, &b);
    return std::vector<uint8_t>{r, g, b};
  };
  auto at = [&](int x, int y) {
    const size_t o = (static_cast<size_t>(y) * w + x) * 3;
    return std::vector<uint8_t>{fb[o], fb[o + 1], fb[o + 2]};
  };

  // Corners are border (pen 16 → ink 6); the centre is active display (pen 0 →
  // ink 20).
  EXPECT_EQ(at(2, 2), rgb(6)) << "top-left is border colour";
  EXPECT_EQ(at(w - 3, h - 3), rgb(6)) << "bottom-right is border colour";
  EXPECT_EQ(at(w / 2, h / 2), rgb(20)) << "centre is active display (pen 0)";
}

// ---- Plus mode: 12-bit palette + per-beam sprite compositing ----

#include "hw/asic.h"

namespace {
void bus_idle(Board* bd, int n = 1) {
  for (int i = 0; i < n; ++i) {
    bd->bus = bus_resting();
    board_tick(bd);
  }
}
// The ASIC unlock knock is sent to the CRTC register-select port (&BCxx).
void bus_knock(Board* bd, uint8_t val) {
  bd->bus = bus_resting();
  bd->bus.cpu.iorq = true;
  bd->bus.cpu.wr = true;
  bd->bus.cpu.addr = 0xBC00;
  bd->bus.cpu.data = val;
  board_tick(bd);
  bus_idle(bd, 2);
}
void bus_unlock(Board* bd) {
  const uint8_t seq[17] = {0xFF, 0x00, 0xFF, 0x77, 0xB3, 0x51, 0xA8, 0xD4, 0x62,
                           0x39, 0x9C, 0x46, 0x2B, 0x15, 0x8A, 0xCD, 0x01};
  for (uint8_t b : seq) bus_knock(bd, b);
  // RMR2: page the register page into &4000-&7FFF (Gate-Array fn-2, port &7Fxx,
  // data 10 11 1000 → membank field 3). The knock only enables RMR2; the CPU
  // must page the register page in before bus_pgwrite() reaches the ASIC.
  bd->bus = bus_resting();
  bd->bus.cpu.iorq = true;
  bd->bus.cpu.wr = true;
  bd->bus.cpu.addr = 0x7F00;
  bd->bus.cpu.data = 0xB8;
  board_tick(bd);
  bus_idle(bd, 1);
}
// A register-page memory write (edge-triggered decode; idle resets the edge).
void bus_pgwrite(Board* bd, uint16_t addr, uint8_t val) {
  bd->bus = bus_resting();
  bd->bus.cpu.mreq = true;
  bd->bus.cpu.wr = true;
  bd->bus.cpu.addr = addr;
  bd->bus.cpu.data = val;
  board_tick(bd);
  bus_idle(bd, 1);
}
// Program a 12-bit palette entry: even byte RRRR_BBBB, odd byte 0000_GGGG.
void bus_set_palette(Board* bd, int entry, uint8_t r, uint8_t g, uint8_t b) {
  const uint16_t base = static_cast<uint16_t>(0x6400 + entry * 2);
  bus_pgwrite(bd, base, static_cast<uint8_t>((r << 4) | b));
  bus_pgwrite(bd, base + 1, g);
}
}  // namespace

TEST(Video, PlusPaletteAndSpriteCompositing) {
  const uint8_t seq[] = {0x81};  // GA: mode 1 (only the mode matters in Plus)

  std::vector<uint8_t> gmem(ga_state_size());
  Device gdev = ga_init(gmem.data());
  std::vector<uint8_t> cmem(crtc_state_size());
  Device cdev = crtc_init(cmem.data());
  std::vector<uint8_t> mmem(mem_state_size());
  Device mdev = mem_init(mmem.data());
  std::vector<uint8_t> vmem(video_state_size());
  Device vdev = video_init(vmem.data());
  std::vector<uint8_t> amem(asic_state_size());
  Device adev = asic_init(amem.data());
  // Start the injector spent (silent) so it does not stomp the programming bus;
  // rewind it to 0 just before the render loop to replay the GA mode-set.
  Injector inj{seq, static_cast<int>(sizeof(seq)),
               static_cast<int>(sizeof(seq))};

  Board board;
  board_init(&board);
  board_add(&board, gdev);
  board_add(&board, inj_device(&inj));
  board_add(&board, cdev);
  board_add(&board, mdev);
  board_add(&board, adev);
  board_add(&board, vdev);
  board_reset(&board);
  asic_set_plugged(&adev, 1);  // model 3: the ASIC is on the board

  const uint8_t std_regs[10] = {63, 40, 46, 0x8E, 38, 0, 25, 30, 0, 7};
  for (uint8_t i = 0; i < 10; ++i) crtc_poke_reg(&cdev, i, std_regs[i]);
  crtc_poke_reg(&cdev, 12, 0x30);

  // Program the ASIC (register page persists after re-lock): background pen 0 →
  // magenta, border pen 16 → cyan, sprite colour 1 → yellow.
  bus_unlock(&board);
  bus_set_palette(&board, 0, 0xF, 0x0, 0xF);   // entry 0  magenta (255,0,255)
  bus_set_palette(&board, 16, 0x0, 0xF, 0xF);  // entry 16 cyan    (0,255,255)
  bus_set_palette(&board, 17, 0xF, 0xF, 0x0);  // entry 17 yellow  (255,255,0)
  // Sprite 0: fill its 16×16 with colour index 1, at active (0,0), mag 1×1.
  for (int y = 0; y < 16; ++y)
    for (int x = 0; x < 16; ++x)
      bus_pgwrite(&board, static_cast<uint16_t>(0x4000 | (y << 4) | x), 1);
  bus_pgwrite(&board, 0x6000 + 0, 0x00);  // sprite 0 X low
  bus_pgwrite(&board, 0x6000 + 1, 0x00);  // sprite 0 X high
  bus_pgwrite(&board, 0x6000 + 2, 0x00);  // sprite 0 Y low
  bus_pgwrite(&board, 0x6000 + 3, 0x00);  // sprite 0 Y high
  bus_pgwrite(&board, 0x6000 + 4, 0x05);  // magnification x=1, y=1

  const int w = 768, h = 272;
  std::vector<uint8_t> fb(static_cast<size_t>(w) * h * 3, 0);
  video_attach(&vdev, &gdev, fb.data(), w, h);
  video_attach_asic(&vdev, &adev);
  inj.tick = 0;  // replay the GA mode-set on the running board

  VideoRegs vr{};
  for (int tick = 0; tick < 1400000 && vr.frames < 3; ++tick) {
    board_tick(&board);
    video_peek(&vdev, &vr);
  }
  ASSERT_GE(vr.frames, 2u) << "the Plus renderer completed frames";

  auto at = [&](int x, int y) {
    const size_t o = (static_cast<size_t>(y) * w + x) * 3;
    return std::vector<uint8_t>{fb[o], fb[o + 1], fb[o + 2]};
  };
  const std::vector<uint8_t> magenta{255, 0, 255}, cyan{0, 255, 255},
      yellow{255, 255, 0};

  // Background is the 12-bit palette entry 0; the border is entry 16.
  EXPECT_EQ(at(w / 2, h / 2), magenta) << "centre = 12-bit palette pen 0";
  EXPECT_EQ(at(2, 2), cyan) << "corner = 12-bit border (entry 16)";

  // The sprite composited over the background: yellow pixels exist somewhere.
  int yellows = 0;
  for (int i = 0; i < w * h; ++i)
    if (fb[i * 3] == 255 && fb[i * 3 + 1] == 255 && fb[i * 3 + 2] == 0)
      yellows++;
  EXPECT_GT(yellows, 0) << "sprite 0 composited (entry 17 = yellow)";
  EXPECT_LT(yellows, 16 * 16 + 32) << "sprite is ~256 px (16x16 at mag 1)";
}

// Two overlapping sprites straddling a 16px cell boundary exercise the per-cell
// sprite cull's every subtle path: priority order (sprite 0 wins where opaque),
// transparency fall-through (sprite 1 shows through sprite 0's holes), a live
// lower-priority candidate that must NOT be culled away, and a sprite collected
// as a candidate in BOTH cells it spans. A cull bug in any of these changes the
// composited colours below.
TEST(Video, PlusSpriteOverlapPriorityCull) {
  const uint8_t seq[] = {0x81};  // GA mode 1 (only the mode matters in Plus)
  std::vector<uint8_t> gmem(ga_state_size());
  Device gdev = ga_init(gmem.data());
  std::vector<uint8_t> cmem(crtc_state_size());
  Device cdev = crtc_init(cmem.data());
  std::vector<uint8_t> mmem(mem_state_size());
  Device mdev = mem_init(mmem.data());
  std::vector<uint8_t> vmem(video_state_size());
  Device vdev = video_init(vmem.data());
  std::vector<uint8_t> amem(asic_state_size());
  Device adev = asic_init(amem.data());
  Injector inj{seq, static_cast<int>(sizeof(seq)),
               static_cast<int>(sizeof(seq))};

  Board board;
  board_init(&board);
  board_add(&board, gdev);
  board_add(&board, inj_device(&inj));
  board_add(&board, cdev);
  board_add(&board, mdev);
  board_add(&board, adev);
  board_add(&board, vdev);
  board_reset(&board);
  asic_set_plugged(&adev, 1);

  const uint8_t std_regs[10] = {63, 40, 46, 0x8E, 38, 0, 25, 30, 0, 7};
  for (uint8_t i = 0; i < 10; ++i) crtc_poke_reg(&cdev, i, std_regs[i]);
  crtc_poke_reg(&cdev, 12, 0x30);

  bus_unlock(&board);
  bus_set_palette(&board, 0, 0xF, 0x0, 0xF);   // background pen 0 → magenta
  bus_set_palette(&board, 16, 0x0, 0xF, 0xF);  // border → cyan
  bus_set_palette(&board, 17, 0xF, 0xF, 0x0);  // sprite colour 1 → yellow
  bus_set_palette(&board, 18, 0x0, 0xF, 0x0);  // sprite colour 2 → green

  // Sprite 0 (highest priority): left 8 columns opaque colour 1 (yellow), right
  // 8 columns transparent (colour 0). Placed at active (10,10) so it spans the
  // cell boundary at active x=16.
  for (int y = 0; y < 16; ++y)
    for (int x = 0; x < 16; ++x)
      bus_pgwrite(&board, static_cast<uint16_t>(0x4000 | (y << 4) | x),
                  x < 8 ? 1 : 0);
  bus_pgwrite(&board, 0x6000 + 0, 10);  // sprite 0 X = 10 (crosses x=16)
  bus_pgwrite(&board, 0x6000 + 1, 0x00);
  bus_pgwrite(&board, 0x6000 + 2, 10);  // sprite 0 Y = 10
  bus_pgwrite(&board, 0x6000 + 3, 0x00);
  bus_pgwrite(&board, 0x6000 + 4, 0x05);  // magnification 1×1

  // Sprite 1 (lower priority): fully opaque colour 2 (green), exactly under 0.
  for (int y = 0; y < 16; ++y)
    for (int x = 0; x < 16; ++x)
      bus_pgwrite(&board, static_cast<uint16_t>(0x4100 | (y << 4) | x), 2);
  bus_pgwrite(&board, 0x6008 + 0, 10);
  bus_pgwrite(&board, 0x6008 + 1, 0x00);
  bus_pgwrite(&board, 0x6008 + 2, 10);
  bus_pgwrite(&board, 0x6008 + 3, 0x00);
  bus_pgwrite(&board, 0x6008 + 4, 0x05);  // magnification 1×1

  const int w = 768, h = 272;
  std::vector<uint8_t> fb(static_cast<size_t>(w) * h * 3, 0);
  video_attach(&vdev, &gdev, fb.data(), w, h);
  video_attach_asic(&vdev, &adev);
  inj.tick = 0;

  VideoRegs vr{};
  for (int tick = 0; tick < 1400000 && vr.frames < 3; ++tick) {
    board_tick(&board);
    video_peek(&vdev, &vr);
  }
  ASSERT_GE(vr.frames, 2u) << "the Plus renderer completed frames";

  int yellow = 0, green = 0;
  for (int i = 0; i < w * h; ++i) {
    const uint8_t r = fb[i * 3], g = fb[i * 3 + 1], b = fb[i * 3 + 2];
    if (r == 255 && g == 255 && b == 0)
      yellow++;  // sprite 0 opaque, won priority
    else if (r == 0 && g == 255 && b == 0)
      green++;  // sprite 1 shown through sprite 0's hole
  }
  // Sprite 0's opaque left half beats sprite 1: yellow present.
  EXPECT_GT(yellow, 0) << "sprite 0 (higher priority) wins where it is opaque";
  // Sprite 1 shows through sprite 0's transparent right half: if the cull had
  // dropped the lower-priority candidate, this would be 0.
  EXPECT_GT(green, 0)
      << "lower-priority sprite 1 falls through, not culled away";
  // Each half is 8×16 = 128 px at mag 1; a cell-boundary clip would shrink
  // them.
  EXPECT_NEAR(yellow, 128, 40) << "opaque half rendered across the cell edge";
  EXPECT_NEAR(green, 128, 40) << "transparent half filled by the lower sprite";
}

TEST(Video, PlusSplitScreenSwapsDisplayBase) {
  std::vector<uint8_t> gmem(ga_state_size());
  Device gdev = ga_init(gmem.data());
  std::vector<uint8_t> cmem(crtc_state_size());
  Device cdev = crtc_init(cmem.data());
  std::vector<uint8_t> mmem(mem_state_size());
  Device mdev = mem_init(mmem.data());
  std::vector<uint8_t> amem(asic_state_size());
  Device adev = asic_init(amem.data());

  Board board;
  board_init(&board);
  board_add(&board, gdev);  // the GA generates the 1 MHz CRTC clock
  board_add(&board, cdev);
  board_add(&board, mdev);
  board_add(&board, adev);
  board_reset(&board);
  crtc_attach_asic(&cdev, &adev);
  asic_set_plugged(&adev, 1);

  const uint8_t std_regs[10] = {63, 40, 46, 0x8E, 38, 0, 25, 30, 0, 7};
  for (uint8_t i = 0; i < 10; ++i) crtc_poke_reg(&cdev, i, std_regs[i]);
  crtc_poke_reg(&cdev, 12, 0x30);  // display base 0x3000
  crtc_poke_reg(&cdev, 13, 0x00);

  // Plus split: at frame scanline 100 the display base swaps to 0x2000.
  bus_unlock(&board);
  bus_pgwrite(&board, 0x6801, 100);   // split_line
  bus_pgwrite(&board, 0x6802, 0x20);  // split_addr high → 0x2000
  bus_pgwrite(&board, 0x6803, 0x00);  // split_addr low

  CrtcRegs cr{};
  int frame_idx = 0;
  uint16_t prev_sl = 0;
  int before_min = 0xFFFF, before_max = 0, after_min = 0xFFFF, after_max = 0;
  bool before_any = false, after_any = false;
  for (int tick = 0; tick < 1200000; ++tick) {
    board_tick(&board);
    crtc_peek(&cdev, &cr);
    if (cr.scanline < prev_sl) frame_idx++;  // frame top → counter wrapped
    prev_sl = cr.scanline;
    if (frame_idx < 1 || !cr.dispen)
      continue;              // skip the pre-programming frame
    if (cr.scanline < 90) {  // rows above the split
      before_any = true;
      before_min = cr.ma < before_min ? cr.ma : before_min;
      before_max = cr.ma > before_max ? cr.ma : before_max;
    } else if (cr.scanline >= 110 && cr.scanline < 200) {  // rows below it
      after_any = true;
      after_min = cr.ma < after_min ? cr.ma : after_min;
      after_max = cr.ma > after_max ? cr.ma : after_max;
    }
  }
  ASSERT_TRUE(before_any) << "sampled active cells above the split";
  ASSERT_TRUE(after_any) << "sampled active cells below the split";
  EXPECT_GE(before_min, 0x3000) << "above the split: base is R12/R13 = 0x3000";
  EXPECT_LT(before_max, 0x3400);
  EXPECT_GE(after_min, 0x2000) << "below the split: base swapped to split_addr";
  EXPECT_LT(after_max, 0x3000) << "below the split: no 0x3000-region addresses";
}

// Plus vertical soft scroll: the CRTC drives a fetch RA offset by vscroll.
TEST(Video, PlusVscrollOffsetsFetchRa) {
  std::vector<uint8_t> gmem(ga_state_size());
  Device gdev = ga_init(gmem.data());
  std::vector<uint8_t> cmem(crtc_state_size());
  Device cdev = crtc_init(cmem.data());
  std::vector<uint8_t> amem(asic_state_size());
  Device adev = asic_init(amem.data());

  Board board;
  board_init(&board);
  board_add(&board, gdev);  // the GA generates the CRTC clock
  board_add(&board, cdev);
  board_add(&board, adev);
  board_reset(&board);
  crtc_attach_asic(&cdev, &adev);
  asic_set_plugged(&adev, 1);

  const uint8_t std_regs[10] = {63, 40, 46, 0x8E, 38, 0, 25, 30, 0, 7};
  for (uint8_t i = 0; i < 10; ++i) crtc_poke_reg(&cdev, i, std_regs[i]);
  crtc_poke_reg(&cdev, 12, 0x30);

  bus_unlock(&board);
  bus_pgwrite(&board, 0x6804, 2 << 4);  // vscroll = 2 (hscroll = 0)

  bool checked = false;
  CrtcRegs cr{};
  for (int t = 0; t < 400000 && !checked; ++t) {
    board_tick(&board);
    crtc_peek(&cdev, &cr);
    // (taken at a scanline's start: the row after the first)
    if (cr.ra == 0 && cr.vcc != 0 && board.bus.vid.dispen &&
        !board.bus.vid.hsync) {
      EXPECT_EQ(board.bus.vid.ra, 2u) << "vscroll offsets the fetched RA";
      checked = true;
    }
  }
  EXPECT_TRUE(checked) << "reached an active RA=0 cell";
}

namespace {
// Video RAM that answers the GA's video fetch (RamBus), pre-filled so every
// fetched byte is 0xFF → mode-1 pen 3 across the whole active display.
struct Vram {
  uint8_t cells[0x10000];
};
void vram_tick(void* self, const Bus* in, Bus* out) {
  Vram* r = static_cast<Vram*>(self);
  if (in->ram.fetch) out->ram.data = r->cells[in->ram.addr];
}
size_t vram_size(const void*) { return sizeof(Vram); }
Device vram_device(Vram* s) {
  return Device{s,
                "vram",
                vram_tick,
                [](void*) {},
                vram_size,
                [](const void*, void*) {},
                [](void*, const void*) {}};
}
}  // namespace

// Plus horizontal soft scroll: it shifts the BACKGROUND right by hscroll.
// The strip it uncovers at the active left edge shows the character fetched
// just before the display (the cell before the first active one), not
// palette entry 0 - photographed on a GX4000 (two test cartridges: the strip
// showed that character's colours, never pen 0).  Every byte of VRAM is
// pen 3 here, so the strip is pen 3 too.
TEST(Video, PlusHscrollEdgeShowsThePrefetchedCharacter) {
  const uint8_t seq[] = {0x81};  // GA: mode 1

  auto vram = std::make_unique<Vram>();
  std::memset(vram->cells, 0xFF, sizeof(vram->cells));  // every pen = 3

  std::vector<uint8_t> gmem(ga_state_size());
  Device gdev = ga_init(gmem.data());
  std::vector<uint8_t> cmem(crtc_state_size());
  Device cdev = crtc_init(cmem.data());
  std::vector<uint8_t> vmem(video_state_size());
  Device vdev = video_init(vmem.data());
  std::vector<uint8_t> amem(asic_state_size());
  Device adev = asic_init(amem.data());
  Injector inj{seq, static_cast<int>(sizeof(seq)),
               static_cast<int>(sizeof(seq))};

  Board board;
  board_init(&board);
  board_add(&board, gdev);
  board_add(&board, inj_device(&inj));
  board_add(&board, cdev);
  board_add(&board, vram_device(vram.get()));
  board_add(&board, adev);
  board_add(&board, vdev);
  board_reset(&board);
  asic_set_plugged(&adev, 1);
  crtc_attach_asic(&cdev, &adev);

  const uint8_t std_regs[10] = {63, 40, 46, 0x8E, 38, 0, 25, 30, 0, 7};
  for (uint8_t i = 0; i < 10; ++i) crtc_poke_reg(&cdev, i, std_regs[i]);
  crtc_poke_reg(&cdev, 12, 0x30);

  bus_unlock(&board);
  bus_set_palette(&board, 0, 0xF, 0x0, 0xF);  // carry entry 0 = magenta
  bus_set_palette(&board, 3, 0xF, 0xF, 0x0);  // background pen 3 = yellow
  bus_pgwrite(&board, 0x6804, 4);             // hscroll = 4, vscroll = 0

  const int w = 768, h = 272;
  std::vector<uint8_t> fb(static_cast<size_t>(w) * h * 3, 0);
  video_attach(&vdev, &gdev, fb.data(), w, h);
  video_attach_asic(&vdev, &adev);
  inj.tick = 0;

  VideoRegs vr{};
  for (int tick = 0; tick < 1400000 && vr.frames < 3; ++tick) {
    board_tick(&board);
    video_peek(&vdev, &vr);
  }
  ASSERT_GE(vr.frames, 2u);

  int magenta = 0, yellow = 0;
  for (int i = 0; i < w * h; ++i) {
    if (fb[i * 3] == 255 && fb[i * 3 + 1] == 0 && fb[i * 3 + 2] == 255)
      magenta++;
    if (fb[i * 3] == 255 && fb[i * 3 + 1] == 255 && fb[i * 3 + 2] == 0)
      yellow++;
  }
  EXPECT_GT(yellow, 0) << "the active background is pen 3 (yellow)";
  EXPECT_EQ(magenta, 0)
      << "the uncovered strip is the prefetched character (pen 3), not "
         "palette entry 0 (magenta)";
}

// ---- Plus timing: splits, palette writes, soft-scroll and border edges ----

namespace {
// A Plus board with the video device: mode 1, VRAM answering the fetch bus
// (filled per test), the ASIC unlocked with the register page paged in.
// Palette: entry 0 = red, 3 = yellow, 16 (border) = blue.
struct PlusRig {
  static constexpr int kW = 768, kH = 272;
  const uint8_t seq[1] = {0x81};  // GA: mode 1
  std::unique_ptr<Vram> vram = std::make_unique<Vram>();
  std::vector<uint8_t> gmem, cmem, vmem, amem;
  std::vector<uint8_t> fb;
  Device gdev{}, cdev{}, vdev{}, adev{};
  Injector inj{seq, 1, 1};
  Board board{};

  PlusRig(const PlusRig&) = delete;
  PlusRig& operator=(const PlusRig&) = delete;
  explicit PlusRig(uint8_t r6804) {
    std::memset(vram->cells, 0xFF, sizeof(vram->cells));
    gmem.resize(ga_state_size());
    cmem.resize(crtc_state_size());
    vmem.resize(video_state_size());
    amem.resize(asic_state_size());
    gdev = ga_init(gmem.data());
    cdev = crtc_init(cmem.data());
    vdev = video_init(vmem.data());
    adev = asic_init(amem.data());
    board_init(&board);
    board_add(&board, gdev);
    board_add(&board, inj_device(&inj));
    board_add(&board, cdev);
    board_add(&board, vram_device(vram.get()));
    board_add(&board, adev);
    board_add(&board, vdev);
    board_reset(&board);
    asic_set_plugged(&adev, 1);
    crtc_attach_asic(&cdev, &adev);
    const uint8_t std_regs[10] = {63, 40, 46, 0x8E, 38, 0, 25, 30, 0, 7};
    for (uint8_t i = 0; i < 10; ++i) crtc_poke_reg(&cdev, i, std_regs[i]);
    crtc_poke_reg(&cdev, 12, 0x30);
    bus_unlock(&board);
    bus_set_palette(&board, 0, 0xF, 0x0, 0x0);   // red
    bus_set_palette(&board, 3, 0xF, 0xF, 0x0);   // yellow
    bus_set_palette(&board, 16, 0x0, 0x0, 0xF);  // border: blue
    bus_pgwrite(&board, 0x6804, r6804);
    fb.assign(static_cast<size_t>(kW) * kH * 3, 0);
    video_attach(&vdev, &gdev, fb.data(), kW, kH);
    video_attach_asic(&vdev, &adev);
    inj.tick = 0;
  }
  VideoRegs peek() const {
    VideoRegs vr{};
    video_peek(&vdev, &vr);
    return vr;
  }
  // Run until the renderer has completed `frames` frames in all.
  void run_to_frame(uint32_t frames) {
    for (int t = 0; t < 1400000 && peek().frames < frames; ++t)
      board_tick(&board);
    ASSERT_GE(peek().frames, frames);
  }
  uint32_t px(int x, int y) const {
    const size_t o = ((static_cast<size_t>(y) * kW) + x) * 3;
    return (static_cast<uint32_t>(fb[o]) << 16) |
           (static_cast<uint32_t>(fb[o + 1]) << 8) | fb[o + 2];
  }
};
// A register-page write on the running board: the CPU lines for one tick on
// top of the committed bus (bus_pgwrite starts from a resting bus, which
// resets the master clock phase the ASIC records), then a tick without them
// (the decode is edge-triggered).
void bus_pgwrite_live(Board* bd, uint16_t addr, uint8_t val) {
  bd->bus.cpu.mreq = true;
  bd->bus.cpu.wr = true;
  bd->bus.cpu.addr = addr;
  bd->bus.cpu.data = val;
  board_tick(bd);
  board_tick(bd);
}
constexpr uint32_t kRed = 0xFF0000, kYellow = 0xFFFF00, kCyan = 0x00FFFF,
                   kBlue = 0x0000FF;

struct Transition {
  int row = -1;
  int x = -1;  // first cyan pixel of the row with both colours
  int rows_with_both = 0;
  bool ordered = true;  // every yellow pixel of that row lies left of x
};
// Run frame 1 up to the middle of a display line, `extra` board ticks (one
// T-state, four master phases, each) further, and return the transition row/x
// of a palette write made there by `write`: entry 3 (yellow) becomes cyan. *k
// gets asic_vid_pal_offset.
template <typename Write>
Transition palette_write_mid_line(int extra, Write write, int* k) {
  PlusRig rig(0);
  rig.run_to_frame(1);
  for (int t = 0; t < 400000 && rig.peek().cur_row < 100; ++t)
    board_tick(&rig.board);
  for (int t = 0; t < 640 + extra; ++t) board_tick(&rig.board);  // mid-line
  write(rig);
  *k = asic_vid_pal_offset(&rig.adev);
  rig.run_to_frame(2);
  Transition tr;
  for (int y = 0; y < PlusRig::kH; ++y) {
    int first_cyan = -1, last_yellow = -1;
    for (int x = 0; x < PlusRig::kW; ++x) {
      const uint32_t c = rig.px(x, y);
      if (c == kCyan && first_cyan < 0) first_cyan = x;
      if (c == kYellow) last_yellow = x;
    }
    if (first_cyan >= 0 && last_yellow >= 0) {
      tr.rows_with_both++;
      tr.row = y;
      tr.x = first_cyan;
      tr.ordered = last_yellow < first_cyan;
    }
  }
  return tr;
}
}  // namespace

// A Plus palette write made by the per-cycle bus shows from the pixel it
// lands on (GX4000 HW-35), at each of the four T-state alignments: the
// character on screen at the write turns cyan from pixel k on.
TEST(Video, PlusPaletteWriteRepaintsFromItsPixelPerCycle) {
  std::set<int> ks;
  for (int a = 0; a < 4; ++a) {
    int k = -1;
    const Transition tr = palette_write_mid_line(
        a, [](PlusRig& r) { bus_pgwrite_live(&r.board, 0x6406, 0x0F); }, &k);
    ASSERT_EQ(tr.rows_with_both, 1) << "alignment " << a;
    EXPECT_TRUE(tr.ordered) << "alignment " << a;
    ASSERT_LT(k, 16) << "a bus write has a known phase";
    EXPECT_EQ(tr.x % 16, k) << "alignment " << a << ": x=" << tr.x;
    ks.insert(k);
  }
  EXPECT_EQ(ks.size(), 4u) << "the four alignments land on four pixels";
}

// The same through the Fast tier's entry (asic_fast_mem_write with the
// write's phase), and a write of unknown phase (-1) repaints nothing: it
// shows from the next character.
TEST(Video, PlusPaletteWriteRepaintsFromItsPixelFastEntry) {
  for (int phase : {0, 4, 8, 12}) {
    int k = -1;
    const Transition tr = palette_write_mid_line(
        0,
        [phase](PlusRig& r) {
          ASSERT_EQ(asic_fast_mem_write(&r.adev, 0x6406, 0x0F, phase), 1);
        },
        &k);
    ASSERT_EQ(tr.rows_with_both, 1) << "phase " << phase;
    EXPECT_TRUE(tr.ordered);
    EXPECT_EQ(k, (phase + 3) & 15);
    EXPECT_EQ(tr.x % 16, k) << "phase " << phase << ": x=" << tr.x;
  }
  int k = -1;
  const Transition tr = palette_write_mid_line(
      0,
      [](PlusRig& r) {
        ASSERT_EQ(asic_fast_mem_write(&r.adev, 0x6406, 0x0F, -1), 1);
      },
      &k);
  EXPECT_EQ(k, 16) << "unknown phase";
  ASSERT_EQ(tr.rows_with_both, 1);
  EXPECT_TRUE(tr.ordered);
  EXPECT_EQ(tr.x % 16, 0) << "no repaint: the change starts a character";
}

namespace {
// Ten cyan sprites side by side across the display (X 64 i, magnified 4 x 4:
// 64 x 64 pixels each, display lines 40 to 103), over the yellow screen.  Run
// frame 1 to the middle of a line inside them, make one CPU write to sprite
// `id`'s pixel RAM there (`write`), finish the frame and return the yellow
// pixels inside the sprites' band: the pixels the write lost.
template <typename Write>
std::vector<std::pair<int, int>> sprite_write_mid_line(int id, int extra,
                                                       Write write) {
  PlusRig rig(0);
  bus_set_palette(&rig.board, 17, 0x0, 0xF, 0xF);  // sprite pen 1: cyan
  // Set a uniform background behind the sprites.
  for (int pen = 0; pen < 16; ++pen)
    bus_set_palette(&rig.board, pen, 0xF, 0xF, 0x0);
  for (int i = 0; i < 10 * 256; ++i)
    bus_pgwrite(&rig.board, static_cast<uint16_t>(0x4000 + i), 1);
  for (int i = 0; i < 10; ++i) {
    const uint16_t a = static_cast<uint16_t>(0x6000 + (i * 8));
    bus_pgwrite(&rig.board, a + 0, static_cast<uint8_t>(64 * i));
    bus_pgwrite(&rig.board, a + 1, static_cast<uint8_t>((64 * i) >> 8));
    bus_pgwrite(&rig.board, a + 2, 40);
    bus_pgwrite(&rig.board, a + 3, 0);
    bus_pgwrite(&rig.board, a + 4, 0x0F);  // x4 across, x4 down
  }
  rig.run_to_frame(1);
  for (int t = 0; t < 400000 && rig.peek().cur_row < 100; ++t)
    board_tick(&rig.board);
  for (int t = 0; t < 640 + extra; ++t) board_tick(&rig.board);  // mid-line
  write(rig, static_cast<uint16_t>(0x4000 + (id * 256) + 0x55));
  rig.run_to_frame(2);
  std::vector<std::pair<int, int>> lost;
  for (int y = 0; y < PlusRig::kH; ++y) {
    int first = -1, last = -1;
    for (int x = 0; x < PlusRig::kW; ++x) {
      if (rig.px(x, y) != kCyan) continue;
      if (first < 0) first = x;
      last = x;
    }
    for (int x = first; first >= 0 && x <= last; ++x)
      if (rig.px(x, y) != kCyan) {
        EXPECT_EQ((x - first) / 64, id) << "x=" << x << " y=" << y;
        EXPECT_EQ(rig.px(x, y), kYellow);
        lost.emplace_back(x, y);
      }
  }
  return lost;
}

// The pixels one write lost: none, or 4 on one line, pixels 4 to 7 of a
// character (*hits counts the writes that lost any).
void expect_lost_quarter(const std::vector<std::pair<int, int>>& lost,
                         int* hits) {
  if (lost.empty()) return;
  ++*hits;
  ASSERT_EQ(lost.size(), 4u);
  // 640 master cycles from HSYNC at column -14 is character 26.
  EXPECT_EQ(lost.front().first, 26 * 16 + 4);
  EXPECT_EQ(lost.front().second, 100);
  for (const auto& p : lost) {
    EXPECT_EQ(p.second, lost[0].second) << "one line";
    EXPECT_EQ(p.first % 16, 4 + (&p - lost.data())) << "pixels 4 to 7";
  }
}
}  // namespace

// A CPU write to sprite pixel RAM costs the sprite being written the pixels it
// shows while the write lands: transparent for a quarter of the character
// (pixels 4 to 7), one line (a GX4000 and AceDL; issue #253).  Only the
// written sprite, wherever its byte is: of ten sprites side by side, a write
// to the one under the beam leaves a gap, writes to the others none.
TEST(Video, PlusSpriteWriteLosesTheShownPixelsPerCycle) {
  for (int a = 0; a < 4; ++a) {
    SCOPED_TRACE(a);
    int hits = 0;
    for (int id = 0; id < 10; ++id)
      expect_lost_quarter(sprite_write_mid_line(id, a,
                                                [](PlusRig& r, uint16_t addr) {
                                                  bus_pgwrite_live(&r.board,
                                                                   addr, 1);
                                                }),
                          &hits);
    EXPECT_EQ(hits, 1) << "only the sprite under the beam";
  }
}

// The same through the Fast tier's entry (asic_fast_mem_write).
TEST(Video, PlusSpriteWriteLosesTheShownPixelsFastEntry) {
  int hits = 0;
  for (int id = 0; id < 10; ++id)
    expect_lost_quarter(sprite_write_mid_line(
                            id, 0,
                            [](PlusRig& r, uint16_t addr) {
                              ASSERT_EQ(
                                  asic_fast_mem_write(&r.adev, addr, 1, 0), 1);
                            }),
                        &hits);
  EXPECT_EQ(hits, 1) << "only the sprite under the beam";
}

namespace {
void cyan_sprite(PlusRig& rig, uint16_t y) {
  bus_set_palette(&rig.board, 17, 0x0, 0xF, 0xF);
  for (int i = 0; i < 256; ++i)
    bus_pgwrite(&rig.board, static_cast<uint16_t>(0x4000 | i), 1);
  bus_pgwrite(&rig.board, 0x6000, 100);
  bus_pgwrite(&rig.board, 0x6002, static_cast<uint8_t>(y));
  bus_pgwrite(&rig.board, 0x6003, static_cast<uint8_t>(y >> 8));
  bus_pgwrite(&rig.board, 0x6004, 0x05);
}

void expect_sprite_at(const PlusRig& rig, int top) {
  for (int y = 0; y < PlusRig::kH; ++y) {
    int cyan = 0;
    for (int x = 0; x < PlusRig::kW; ++x) cyan += rig.px(x, y) == kCyan;
    EXPECT_EQ(cyan, y >= top && y < top + 16 ? 16 : 0) << "row " << y;
  }
}
}  // namespace

// The overscan shape (R6 = 34, R7 = 35) starts four lines above the
// canvas (GX4000). With R6 > R7 the old frame can display through VSYNC,
// even onto the canvas. Its lines must not establish the next Y origin.
TEST(Video, PlusSpriteYCountsFromAFirstLineAboveTheCanvas) {
  struct Case {
    uint8_t r6, r7;
    uint16_t sprite_y;
    int top;
  };
  for (const Case& c : {Case{34, 35, 20, 16}, Case{39, 35, 20, 16},
                        Case{39, 30, 0, 36}, Case{39, 30, 280, 4}}) {
    SCOPED_TRACE(int{c.r7});
    for (const bool batch : {false, true}) {
      SCOPED_TRACE(batch);
      PlusRig rig(0);
      crtc_poke_reg(&rig.cdev, 6, c.r6);
      crtc_poke_reg(&rig.cdev, 7, c.r7);
      cyan_sprite(rig, c.sprite_y);
      if (batch) {
        std::array<CrtcCharView, 64> line{};
        for (int i = 0; i < 4 * 312; ++i) {
          crtc_advance_view(&rig.cdev, line.size(), line.data());
          video_batch_cells(&rig.vdev, rig.vram->cells, line.data(),
                            line.size());
        }
      } else {
        rig.run_to_frame(4);
      }
      expect_sprite_at(rig, c.top);
    }
  }
}

// A sprite's Y is the CRTC frame's line (VCC x (R9 + 1) + RA), not a count
// of the monitor frame's rows: two CRTC frames of 160 lines in one monitor
// frame (only every other one reaches R7, so the monitor syncs every 320
// lines, as a split screen of two CRTC frames does) show a sprite in both.
// The CPC wiki's ASIC page; AceDL draws it so.
TEST(Video, PlusSpriteYIsTheCrtcFrameLine) {
  for (const bool batch : {false, true}) {
    SCOPED_TRACE(batch);
    PlusRig rig(0);
    crtc_poke_reg(&rig.cdev, 4, 19);  // 20 rows of 8 lines: 160
    crtc_poke_reg(&rig.cdev, 6, 20);  // all of them displayed
    cyan_sprite(rig, 20);
    // A VSYNC in row 10 of every other CRTC frame (R7 = 255 in the rest).
    bool sync = true;
    crtc_poke_reg(&rig.cdev, 7, 10);
    auto at_frame_top = [&] {
      sync = !sync;
      crtc_poke_reg(&rig.cdev, 7, sync ? 10 : 255);
    };
    uint16_t last = 1;
    if (batch) {
      std::array<CrtcCharView, 1> one{};
      for (int i = 0; i < 6 * 320 * 64; ++i) {
        crtc_advance_view(&rig.cdev, one.size(), one.data());
        video_batch_cells(&rig.vdev, rig.vram->cells, one.data(), one.size());
        CrtcRegs cr{};
        crtc_peek(&rig.cdev, &cr);
        if (cr.scanline == 0 && last != 0) at_frame_top();
        last = cr.scanline;
      }
    } else {
      for (int t = 0; t < 2400000 && rig.peek().frames < 6; ++t) {
        board_tick(&rig.board);
        CrtcRegs cr{};
        crtc_peek(&rig.cdev, &cr);
        if (cr.scanline == 0 && last != 0) at_frame_top();
        last = cr.scanline;
      }
      ASSERT_GE(rig.peek().frames, 6U);
    }
    // VSYNC in row 10 (line 80) of one frame: canvas row 0 is that frame's
    // line 116, the other frame runs on rows 44 to 203, the next from 204.
    for (int y = 0; y < PlusRig::kH; ++y) {
      int cyan = 0;
      for (int x = 0; x < PlusRig::kW; ++x) cyan += rig.px(x, y) == kCyan;
      const bool in = (y >= 64 && y < 80) || (y >= 224 && y < 240);
      EXPECT_EQ(cyan, in ? 16 : 0) << "row " << y;
    }
  }
}

// R5 adds three lines to a display starting at -4, so the frame's line 20
// is canvas row 19.  The sprites' Y is the CRTC line, re-read after a load,
// so every snapshot version shows the sprite there (v1 and v2 once kept a
// monitor-row origin whose -1 read as "no display yet").
TEST(Video, PlusSpriteOriginAcrossSnapshotVersions) {
  for (const uint8_t version : {1, 2, 3}) {
    SCOPED_TRACE(int{version});
    PlusRig rig(0);
    crtc_poke_reg(&rig.cdev, 5, 3);
    crtc_poke_reg(&rig.cdev, 6, 34);
    crtc_poke_reg(&rig.cdev, 7, 35);
    cyan_sprite(rig, 20);
    rig.run_to_frame(1);
    for (int i = 0; i < 50000 && rig.peek().cur_row < 0; ++i)
      board_tick(&rig.board);
    ASSERT_EQ(rig.peek().cur_row, 0);
    std::vector<uint8_t> blob(rig.vdev.state_size(rig.vdev.self));
    rig.vdev.save(rig.vdev.self, blob.data());
    EXPECT_EQ(blob[0], 3);
    blob[0] = version;
    rig.vdev.load(rig.vdev.self, blob.data());
    rig.run_to_frame(2);
    expect_sprite_at(rig, 19);
  }
}

// A mid-line load keeps the latched scroll until HSYNC. Find its byte
// by comparing two real saves, independent of struct padding (beads-f7ib).
TEST(Video, SnapshotRestoresFourBitHorizontalScroll) {
  auto save = [](uint8_t scroll) {
    PlusRig rig(scroll);
    rig.run_to_frame(1);
    std::vector<uint8_t> blob(rig.vdev.state_size(rig.vdev.self));
    rig.vdev.save(rig.vdev.self, blob.data());
    return blob;
  };
  auto const plain = save(0);
  auto blob = save(13);
  ASSERT_EQ(plain.size(), blob.size());
  size_t offset = 0;
  for (size_t i = 1; i < blob.size(); ++i) {
    if (plain[i] == 0 && blob[i] == 13) {
      ASSERT_EQ(offset, 0u);
      offset = i;
    }
  }
  ASSERT_NE(offset, 0u);
  PlusRig rig(0);
  for (uint8_t version : {1, 2, 3}) {
    SCOPED_TRACE(int{version});
    blob[0] = version;
    blob[offset] = 0xFD;
    rig.vdev.load(rig.vdev.self, blob.data());
    rig.vdev.save(rig.vdev.self, blob.data());
    EXPECT_EQ(blob[offset], 13);
  }
}

// hscroll is latched at HSYNC fall: a &6804 write in the middle of a line
// moves the scroll from the next line, and that line is drawn whole with the
// old scroll (no strip of a stale carry mid-line).
TEST(Video, PlusHscrollWriteMidLineTakesEffectNextLine) {
  PlusRig rig(0);
  // Alternate characters: pen 3 (yellow) / pen 0 (red). Address bit 1 is
  // MA bit 0, the character's parity.
  for (int a = 0; a < 0x10000; ++a)
    rig.vram->cells[a] = ((a >> 1) & 1) != 0 ? 0xFF : 0x00;
  rig.run_to_frame(1);
  for (int t = 0; t < 400000 && rig.peek().cur_row < 100; ++t)
    board_tick(&rig.board);
  const int row = rig.peek().cur_row;
  for (int t = 0; t < 640; ++t) board_tick(&rig.board);
  bus_pgwrite_live(&rig.board, 0x6804, 4);  // hscroll = 4 from here
  rig.run_to_frame(2);
  int same_as_above = 0, shifted_below = 0, active = 0;
  for (int x = 0; x < PlusRig::kW; ++x) {
    const uint32_t c = rig.px(x, row);
    if (c == kBlue) continue;  // border
    active++;
    if (c == rig.px(x, row - 1)) same_as_above++;
    if (c != rig.px(x, row + 1)) shifted_below++;
  }
  ASSERT_GT(active, 600);
  EXPECT_EQ(same_as_above, active) << "the write's line keeps its scroll";
  EXPECT_GT(shifted_below, 0) << "the next line is scrolled";
}

namespace {
// The x of the first and one-past-last non-border pixel of a display row.
void active_span(const PlusRig& rig, int y, int* x0, int* x1) {
  *x0 = -1;
  *x1 = -1;
  for (int x = 0; x < PlusRig::kW; ++x) {
    if (rig.px(x, y) == kBlue) continue;
    if (*x0 < 0) *x0 = x;
    *x1 = x + 1;
  }
}
}  // namespace

// The scrolled band's right edge stays where the unscrolled one ends: the
// pixels a soft scroll pushes right leave the window, never the border.
TEST(Video, PlusHscrollRightEdgeStays) {
  int ref0 = 0, ref1 = 0;
  {
    PlusRig rig(0);
    rig.run_to_frame(3);
    active_span(rig, 100, &ref0, &ref1);
  }
  ASSERT_GT(ref1 - ref0, 600);
  for (uint8_t hs : {1, 4, 15}) {
    PlusRig rig(hs);
    rig.run_to_frame(3);
    int x0 = 0, x1 = 0;
    active_span(rig, 100, &x0, &x1);
    EXPECT_EQ(x0, ref0) << "hscroll " << int{hs};
    EXPECT_EQ(x1, ref1) << "hscroll " << int{hs};
    EXPECT_EQ(rig.px(x1 - 1, 100), kYellow);
  }
}

// Extend border (&6804 bit 7): the first displayed character shows the
// border (pen 16) and the window does not move - the right edge stays, and
// the CRTC's display enable starts on the same tick of the line.
TEST(Video, PlusExtendBorderCoversFirstCharacterOnly) {
  int ref0 = 0, ref1 = 0;
  long ref_first_dispen = -1;
  for (int ext = 0; ext < 2; ++ext) {
    PlusRig rig(ext != 0 ? 0x80 : 0x00);
    rig.run_to_frame(2);
    // The CRTC side: the tick of the line (from HSYNC fall) at which dispen
    // rises on scanline 100.
    CrtcRegs cr{};
    long since_hsync = 0, first_dispen = -1;
    bool prev_hs = false, prev_de = false;
    for (int t = 0; t < 400000 && first_dispen < 0; ++t) {
      board_tick(&rig.board);
      crtc_peek(&rig.cdev, &cr);
      const bool hs = rig.board.bus.vid.hsync;
      if (prev_hs && !hs) since_hsync = 0;
      ++since_hsync;
      if (cr.scanline == 100 && cr.dispen && !prev_de)
        first_dispen = since_hsync;
      prev_hs = hs;
      prev_de = cr.dispen != 0;
    }
    ASSERT_GE(first_dispen, 0);
    rig.run_to_frame(4);
    int x0 = 0, x1 = 0;
    active_span(rig, 100, &x0, &x1);
    if (ext == 0) {
      ref0 = x0;
      ref1 = x1;
      ref_first_dispen = first_dispen;
      continue;
    }
    EXPECT_EQ(first_dispen, ref_first_dispen) << "CRTC window unmoved";
    EXPECT_EQ(x0, ref0 + 16) << "the first 16 active pixels are border";
    EXPECT_EQ(x1, ref1) << "the right edge stays";
    for (int x = ref0; x < ref0 + 16; ++x)
      EXPECT_EQ(rig.px(x, 100), kBlue) << "x=" << x;
    EXPECT_EQ(rig.px(ref0 + 16, 100), kYellow);
  }
}

// A sprite may begin left of or above the display. X wraps at 1024 and
// Y at 512, leaving only the part inside the display visible.
TEST(Video, PlusSpritePartlyOffTheLeftAndTopEdges) {
  struct Case {
    uint16_t x, y;
    int w, h;  // visible pixels after magnification and clipping
    uint8_t zoom = 0x05;
  };
  for (const Case& c :
       {Case{100, 20, 16, 16}, Case{0x3FC, 20, 12, 16},
        Case{100, 0x1FB, 16, 11}, Case{0x3F1, 0x1F1, 1, 1},
        Case{0x3F0, 20, 0, 0}, Case{100, 0x1F0, 0, 0},
        Case{0x3F0, 0x1F0, 16, 16, 0x0A},                             // x2, y2
        Case{0x3E0, 20, 0, 0, 0x0A}, Case{0x3C1, 0x1C1, 1, 1, 0x0F},  // x4, y4
        Case{100, 0x1C0, 0, 0, 0x0F}, Case{0x3E1, 0x1E0, 1, 32, 0x0B}}) {
    PlusRig rig(0);
    bus_set_palette(&rig.board, 17, 0x0, 0xF, 0xF);  // sprite pen 1: cyan
    for (int i = 0; i < 256; ++i)
      bus_pgwrite(&rig.board, static_cast<uint16_t>(0x4000 | i), 1);
    bus_pgwrite(&rig.board, 0x6000, static_cast<uint8_t>(c.x));
    bus_pgwrite(&rig.board, 0x6001, static_cast<uint8_t>(c.x >> 8));
    bus_pgwrite(&rig.board, 0x6002, static_cast<uint8_t>(c.y));
    bus_pgwrite(&rig.board, 0x6003, static_cast<uint8_t>(c.y >> 8));
    bus_pgwrite(&rig.board, 0x6004, c.zoom);
    rig.run_to_frame(4);
    int n = 0;
    for (int y = 0; y < PlusRig::kH; ++y)
      for (int x = 0; x < PlusRig::kW; ++x) n += rig.px(x, y) == kCyan;
    EXPECT_EQ(n, c.w * c.h) << "X " << c.x << " Y " << c.y;
  }
}

// A clipped sprite has to start partway through the source image, even
// partway through a magnified pixel. Use two dots on a transparent sprite
// so moving the right number of pixels to the wrong place fails as well.
TEST(Video, PlusClippedSpriteKeepsItsSourceCoordinates) {
  PlusRig rig(0);
  bus_set_palette(&rig.board, 17, 0x0, 0xF, 0xF);  // cyan
  bus_pgwrite(&rig.board, 0x4011, 1);              // (1, 1)
  bus_pgwrite(&rig.board, 0x40FF, 1);              // (15, 15)
  bus_pgwrite(&rig.board, 0x6000, 0xFD);           // X = -3
  bus_pgwrite(&rig.board, 0x6001, 3);
  bus_pgwrite(&rig.board, 0x6002, 0xFB);  // Y = -5
  bus_pgwrite(&rig.board, 0x6003, 1);
  bus_pgwrite(&rig.board, 0x6004, 0x0B);  // x2, y4
  rig.inj.tick = 0;  // the register writes used the bus during setup
  rig.run_to_frame(4);

  int left = 0, right = 0;
  active_span(rig, 100, &left, &right);
  ASSERT_GE(left, 0);
  ASSERT_GE(right - left, 30);
  int top = 0;
  while (top < PlusRig::kH && rig.px(left, top) == kBlue) ++top;
  ASSERT_LT(top + 59, PlusRig::kH);
  for (int y = 0; y < 60; ++y) {
    for (int x = 0; x < 30; ++x) {
      // Only a 1 by 3 sliver of the first dot survives. The last dot
      // fills a 2 by 4 rectangle at (15 * 2 - 3, 15 * 4 - 5).
      const bool dot =
          (x == 0 && y < 3) || (x >= 27 && x < 29 && y >= 55 && y < 59);
      ASSERT_EQ(rig.px(left + x, top + y), dot ? kCyan : kYellow)
          << x << ", " << y;
    }
  }
}

namespace {
// The line start address of each frame scanline (312 plus R5 lines): crtc_peek
// shows it at hcc 1 (at hcc 0 it still holds the previous line's last address)
// in the frame after the split is programmed; `rearm` runs at scanline 120.
template <typename Rearm>
std::vector<int> split_line_ma(uint8_t split_line, uint16_t split_addr,
                               Rearm rearm, uint8_t adjust = 0) {
  std::vector<uint8_t> gmem(ga_state_size()), cmem(crtc_state_size()),
      mmem(mem_state_size()), amem(asic_state_size());
  Device gdev = ga_init(gmem.data());
  Device cdev = crtc_init(cmem.data());
  Device mdev = mem_init(mmem.data());
  Device adev = asic_init(amem.data());
  Board board;
  board_init(&board);
  board_add(&board, gdev);
  board_add(&board, cdev);
  board_add(&board, mdev);
  board_add(&board, adev);
  board_reset(&board);
  crtc_attach_asic(&cdev, &adev);
  asic_set_plugged(&adev, 1);
  const uint8_t std_regs[10] = {63, 40, 46, 0x8E, 38, adjust, 25, 30, 0, 7};
  for (uint8_t i = 0; i < 10; ++i) crtc_poke_reg(&cdev, i, std_regs[i]);
  crtc_poke_reg(&cdev, 12, 0x30);
  crtc_poke_reg(&cdev, 13, 0x00);
  bus_unlock(&board);
  bus_pgwrite(&board, 0x6801, split_line);
  bus_pgwrite(&board, 0x6802, static_cast<uint8_t>(split_addr >> 8));
  bus_pgwrite(&board, 0x6803, static_cast<uint8_t>(split_addr & 0xFF));
  std::vector<int> ma(400, -1);
  CrtcRegs cr{};
  int frame = 0;
  uint16_t prev_sl = 0;
  bool rearmed = false;
  for (int t = 0; t < 1200000 && frame < 2; ++t) {
    board_tick(&board);
    crtc_peek(&cdev, &cr);
    if (cr.scanline < prev_sl) frame++;
    prev_sl = cr.scanline;
    if (frame != 1 || cr.scanline >= ma.size()) continue;
    if (!rearmed && cr.scanline == 120) {
      rearm(&board);
      rearmed = true;
    }
    if (cr.hcc == 1 && ma[cr.scanline] < 0) ma[cr.scanline] = cr.ma;
  }
  return ma;
}
}  // namespace

// The split takes effect on the line AFTER split_line (GX4000 HW-26); the
// registers are read at every scanline, so re-arming &6801-&6803 mid-frame
// splits again at the new line + 1.
TEST(Video, PlusSplitLandsOnTheNextLineAndRearms) {
  const std::vector<int> ma = split_line_ma(100, 0x2000, [](Board* bd) {
    bus_pgwrite_live(bd, 0x6801, 150);
    bus_pgwrite_live(bd, 0x6802, 0x10);
    bus_pgwrite_live(bd, 0x6803, 0x00);
  });
  EXPECT_GE(ma[100], 0x3000) << "line N keeps the old base";
  EXPECT_EQ(ma[101], 0x2000) << "line N + 1 starts at split_addr";
  EXPECT_GE(ma[150], 0x2000) << "re-armed: line 150 still the first split";
  EXPECT_LT(ma[150], 0x3000);
  EXPECT_EQ(ma[151], 0x1000) << "re-armed: a second swap at 150 + 1";
}

// split_line = 255 splits at scanline 256 (no 8-bit wrap to line 0).
TEST(Video, PlusSplitAtLine255) {
  const std::vector<int> ma = split_line_ma(255, 0x2000, [](Board*) {});
  EXPECT_NE(ma[0], 0x2000);
  EXPECT_NE(ma[255], 0x2000) << "line 255 keeps the old base";
  EXPECT_EQ(ma[256], 0x2000) << "line 256 starts at split_addr";
}

// The ASIC compares eight bits: of 312 lines the last, 311, is 55 again, and a
// split there gives the next frame its start instead of R12/R13 (a GX4000, a
// video).  54 is line 310 again: the next frame starts at R12/R13.
TEST(Video, PlusSplitOnTheFramesLastLineStartsTheNextFrame) {
  std::vector<int> ma = split_line_ma(55, 0x2000, [](Board*) {});
  EXPECT_EQ(ma[0], 0x2000);
  EXPECT_EQ(ma[56], 0x2000);
  ma = split_line_ma(54, 0x2000, [](Board*) {});
  EXPECT_EQ(ma[0], 0x3000);
  EXPECT_EQ(ma[55], 0x2000);
}

// R5 adds scanlines after the last character row. With two extra lines,
// 312 and 313 are compared as 56 and 57, respectively.
TEST(Video, PlusSplitDuringVerticalTotalAdjust) {
  const auto no_rearm = [](Board*) {};
  auto ma = split_line_ma(57, 0x2000, no_rearm, 2);
  EXPECT_EQ(ma[0], 0x2000);
  EXPECT_EQ(ma[58], 0x2000);
  ma = split_line_ma(56, 0x2000, no_rearm, 2);
  EXPECT_EQ(ma[313], 0x2000);
  EXPECT_EQ(ma[0], 0x3000);
}
