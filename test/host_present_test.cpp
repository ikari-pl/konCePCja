// beads-3sp.2: the machine's canonical RGB24 frame goes onto the host surface
// (integer crop, nearest stretch, CRT scanline gaps) through one function.
//
// The goldens in host_present_goldens.h are FNV-1a hashes of the destination
// pixels, captured from the bridge's blit_fb as it stood on origin/master
// (734646bf), BEFORE that code moved out of subcycle_bridge.cpp. Every test
// here must keep matching them: the move is pixel-identical or it is wrong.
//
// Regenerate (only when the picture is MEANT to change):
//   KONCPC_REGEN_GOLDENS=1 ./test_runner --gtest_filter='HostPresent*' \
//     | grep '^GOLDEN' | sed 's/^GOLDEN //' > test/host_present_goldens.inc

#include "host_present.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include "host_surface.h"
#include "koncepcja.h"
#include "subcycle_bridge.h"
#include "z80_view.h"

#ifdef KONCPC_SDL
#include <SDL3/SDL_pixels.h>
#include <SDL3/SDL_surface.h>
#endif

extern t_CPC CPC;

namespace {

struct Golden {
  const char* name;
  uint64_t hash;
};

const Golden kGoldens[] = {
#include "host_present_goldens.inc"
};

bool regenerating() { return std::getenv("KONCPC_REGEN_GOLDENS") != nullptr; }

const Golden* find_golden(const std::string& name) {
  for (const Golden& g : kGoldens)
    if (name == g.name) return &g;
  return nullptr;
}

constexpr int kFbW = 768;
constexpr int kFbH = 272;

// A frame in which every pixel and every row differs, so a wrong crop, row
// mapping or channel order changes the hash.
std::vector<uint8_t> synthetic_frame() {
  std::vector<uint8_t> f(static_cast<size_t>(kFbW) * kFbH * 3);
  uint32_t s = 0x1234567u;
  for (size_t i = 0; i < f.size(); ++i) {
    s = s * 1664525u + 1013904223u;
    f[i] = static_cast<uint8_t>((s >> 24) | ((i / (kFbW * 3)) & 1u));
  }
  return f;
}

uint64_t hash_surface(const HostSurface* s) {
  uint64_t h = 1469598103934665603ULL;
  const int bpp = host_surface_bits_per_pixel(s) / 8;
  const auto* p = static_cast<const uint8_t*>(s->pixels);
  for (int y = 0; y < s->h; ++y)
    for (int i = 0; i < s->w * bpp; ++i) {
      h ^= p[static_cast<size_t>(y) * s->pitch + i];
      h *= 1099511628211ULL;
    }
  return h;
}

struct Geometry {
  int w, h;
};
struct ScanlineMode {
  const char* name;
  bool on;
  unsigned intensity;
};

const Geometry kGeometries[] = {{768, 270},  {768, 540},  {768, 810},
                                {1536, 540}, {1024, 600}, {768, 272}};
const ScanlineMode kScanlines[] = {
    {"plain", false, 0}, {"sl50", true, 50}, {"sl100", true, 100}};

#ifdef KONCPC_SDL
struct Format {
  const char* name;
  SDL_PixelFormat format;
};
const Format kFormats[] = {{"argb8888", SDL_PIXELFORMAT_ARGB8888},
                           {"rgba32", SDL_PIXELFORMAT_RGBA32},
                           {"rgb565", SDL_PIXELFORMAT_RGB565}};

HostSurface* make_dst(const Format& f, const Geometry& g) {
  HostSurface* s = SDL_CreateSurface(g.w, g.h, f.format);
  if (s != nullptr) SDL_FillSurfaceRect(s, nullptr, 0);
  return s;
}
void free_dst(HostSurface* s) { SDL_DestroySurface(s); }
#else
struct Format {
  const char* name;
};
const Format kFormats[] = {{"rgba32"}};
HostSurface* make_dst(const Format&, const Geometry& g) {
  return host_surface_create_rgba32(g.w, g.h);
}
void free_dst(HostSurface* s) { host_surface_destroy(s); }
#endif

void check_or_print(const std::string& name, const HostSurface* dst) {
  const uint64_t got = hash_surface(dst);
  if (regenerating()) {
    std::printf("GOLDEN {\"%s\", 0x%016llxULL},\n", name.c_str(),
                static_cast<unsigned long long>(got));
    return;
  }
  const Golden* g = find_golden(name);
  ASSERT_NE(nullptr, g) << "no golden for " << name;
  EXPECT_EQ(g->hash, got) << name;
}

std::string case_name(const Format& f, const Geometry& g,
                      const ScanlineMode& m) {
  return std::string(f.name) + "_" + std::to_string(g.w) + "x" +
         std::to_string(g.h) + "_" + m.name;
}

// A real bridge (blank 32K system ROM) whose canonical frame is the synthetic
// one, presented with Bridge's own repaint path.
class HostPresentTest : public testing::Test {
 protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() / "koncepcja-host-present";
    std::filesystem::create_directories(dir_);
    std::vector<char> rom(0x8000, 0);
    FILE* f = fopen((dir_ / "cpc6128.rom").string().c_str(), "wb");
    ASSERT_NE(nullptr, f);
    ASSERT_EQ(rom.size(), fwrite(rom.data(), 1, rom.size(), f));
    ASSERT_EQ(0, fclose(f));
    saved_rom_path_ = CPC.rom_path;
    saved_model_ = CPC.model;
    saved_ram_ = CPC.ram_size;
    saved_sl_ = CPC.scr_scanlines;
    saved_int_ = CPC.scr_oglscanlines;
    CPC.rom_path = dir_.string();
    CPC.model = 2;
    CPC.ram_size = 128;
    z80_clear_breakpoints();
  }
  void TearDown() override {
    if (started_) subcycle_bridge_stop();
    z80_clear_breakpoints();
    CPC.rom_path = saved_rom_path_;
    CPC.model = saved_model_;
    CPC.ram_size = saved_ram_;
    CPC.scr_scanlines = saved_sl_;
    CPC.scr_oglscanlines = saved_int_;
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }
  // A fresh bridge, so the blit's surface caches (made in the first
  // destination's format) start empty.
  void restart_with_frame(const std::vector<uint8_t>& frame) {
    if (started_) subcycle_bridge_stop();
    started_ = false;
    ASSERT_TRUE(subcycle_bridge_start());
    started_ = true;
    // The frame is the machine's own buffer; no frame runs in this test.
    auto* fb = const_cast<uint8_t*>(subcycle_bridge_framebuffer());
    ASSERT_NE(nullptr, fb);
    std::copy(frame.begin(), frame.end(), fb);
  }
  std::filesystem::path dir_;
  std::string saved_rom_path_;
  unsigned int saved_model_ = 0, saved_ram_ = 0, saved_sl_ = 0, saved_int_ = 0;
  bool started_ = false;
};

}  // namespace

TEST_F(HostPresentTest, BridgeRepaintMatchesGoldens) {
  const std::vector<uint8_t> frame = synthetic_frame();
  for (const Format& f : kFormats) {
    restart_with_frame(frame);
    for (const Geometry& g : kGeometries)
      for (const ScanlineMode& m : kScanlines) {
#ifndef KONCPC_SDL
        if (m.on) continue;  // the SDL-free blit has no scanlines
#endif
        CPC.scr_scanlines = m.on ? 1 : 0;
        CPC.scr_oglscanlines = m.intensity;
        HostSurface* dst = make_dst(f, g);
        ASSERT_NE(nullptr, dst);
        subcycle_bridge_repaint(dst);
        check_or_print(case_name(f, g, m), dst);
        free_dst(dst);
      }
  }
}

// The same goldens through the free function, with no bridge: what a frame
// that came from another process goes through.
TEST(HostPresentFree, MatchesGoldens) {
  const std::vector<uint8_t> frame = synthetic_frame();
  for (const Format& f : kFormats) {
    HostPresenter presenter;
    for (const Geometry& g : kGeometries)
      for (const ScanlineMode& m : kScanlines) {
#ifndef KONCPC_SDL
        if (m.on) continue;
#endif
        PresentParams params;
        params.scanlines = m.on;
        params.scanline_intensity = m.intensity;
        HostSurface* dst = make_dst(f, g);
        ASSERT_NE(nullptr, dst);
        host_present_frame(presenter, frame.data(), dst, params);
        check_or_print(case_name(f, g, m), dst);
        free_dst(dst);
      }
  }
}

#ifdef KONCPC_SDL
// Changing the video plugin can change the surface's pixel format under one
// presenter; the picture must be the one a new presenter draws.
TEST(HostPresentFree, ADestinationOfAnotherFormatLooksTheSame) {
  const std::vector<uint8_t> frame = synthetic_frame();
  PresentParams params;
  params.scanlines = true;
  params.scanline_intensity = 50;
  const Geometry g{1536, 544};
  HostPresenter reused;
  for (const Format& f : kFormats) {
    HostSurface* got = make_dst(f, g);
    HostSurface* want = make_dst(f, g);
    ASSERT_NE(got, nullptr);
    ASSERT_NE(want, nullptr);
    host_present_frame(reused, frame.data(), got, params);
    HostPresenter fresh;
    host_present_frame(fresh, frame.data(), want, params);
    EXPECT_EQ(hash_surface(got), hash_surface(want)) << f.name;
    free_dst(got);
    free_dst(want);
  }
}
#endif

// The light gun aims at a pixel of the frame, whatever surface the video
// plugin draws it through and however large the window shows it.
TEST(HostPresentFree, AWindowPointFindsItsFramePixel) {
  EXPECT_EQ(host_frame_x_at(10, 10, 1152), 0U);
  EXPECT_EQ(host_frame_x_at(10 + 576, 10, 1152), 384U);
  EXPECT_EQ(host_frame_x_at(0, 10, 1152), 0U) << "left of the picture";
  EXPECT_GE(host_frame_x_at(10 + 1152, 10, 1152), 768U) << "right of it";
  for (int surface_h : {270, 272, 540, 544, 816}) {
    EXPECT_NEAR(host_frame_y_at(20, 20, 864, surface_h), 0, 1) << surface_h;
    EXPECT_NEAR(host_frame_y_at(20 + 432, 20, 864, surface_h), 136, 1)
        << surface_h;
    EXPECT_NEAR(host_frame_y_at(20 + 863, 20, 864, surface_h), 271, 1)
        << surface_h;
  }
  EXPECT_EQ(host_frame_y_at(0, 20, 864, 272), 0U) << "above the picture";
}

TEST(HostPresentFree, NullArgumentsAreIgnored) {
  HostPresenter presenter;
  const std::vector<uint8_t> frame = synthetic_frame();
  HostSurface* dst = make_dst(kFormats[0], kGeometries[0]);
  ASSERT_NE(nullptr, dst);
  const uint64_t before = hash_surface(dst);
  host_present_frame(presenter, nullptr, dst, PresentParams{});
  host_present_frame(presenter, frame.data(), nullptr, PresentParams{});
  EXPECT_EQ(before, hash_surface(dst));
  free_dst(dst);
}

// Intensity above 100 counts as 100, as the bridge always clamped it.
TEST(HostPresentFree, IntensityAbove100IsFull) {
  const std::vector<uint8_t> frame = synthetic_frame();
  HostPresenter a;
  HostPresenter b;
  HostSurface* da = make_dst(kFormats[0], kGeometries[1]);
  HostSurface* db = make_dst(kFormats[0], kGeometries[1]);
  ASSERT_NE(nullptr, da);
  ASSERT_NE(nullptr, db);
  PresentParams full{true, 100};
  PresentParams over{true, 4000};
  host_present_frame(a, frame.data(), da, full);
  host_present_frame(b, frame.data(), db, over);
  EXPECT_EQ(hash_surface(da), hash_surface(db));
  free_dst(da);
  free_dst(db);
}

// The green tube follows the two brightness tables of the CPC's 27 colours.
extern double colours_rgb[32][3];
extern double* video_get_green_palette(int mode);

TEST(HostPresentTube, GreenMatchesTheBrightnessTables) {
  for (int mode = 0; mode < 2; ++mode) {
    PresentParams p;
    p.green = true;
    p.green_libretro = mode == 1;
    p.green_blue_percent = 50;
    for (int n = 0; n < 32; ++n) {
      uint8_t src[3];
      for (int c = 0; c < 3; ++c)
        src[c] = static_cast<uint8_t>((colours_rgb[n][c] * 255) + 0.5);
      uint8_t dst[3] = {1, 1, 1};
      host_apply_tube_rgb24(src, dst, 1, p);
      int const want = std::min(
          static_cast<int>(video_get_green_palette(mode)[n] * 255), 255);
      EXPECT_EQ(0, dst[0]) << "colour " << n;
      EXPECT_NEAR(want, dst[1], 1) << "mode " << mode << " colour " << n;
      EXPECT_NEAR(want / 2, dst[2], 1) << "mode " << mode << " colour " << n;
    }
  }
}

TEST(HostPresentTube, IntensityScalesAndStopsAtFull) {
  uint8_t const src[6] = {0, 100, 200, 10, 20, 255};
  uint8_t dst[6] = {};
  PresentParams p;
  p.intensity = 5;
  host_apply_tube_rgb24(src, dst, 2, p);
  EXPECT_EQ((std::vector<uint8_t>{0, 50, 100, 5, 10, 127}),
            std::vector<uint8_t>(dst, dst + 6));
  p.intensity = 15;
  host_apply_tube_rgb24(src, dst, 2, p);
  EXPECT_EQ((std::vector<uint8_t>{0, 150, 255, 15, 30, 255}),
            std::vector<uint8_t>(dst, dst + 6));
}

#ifdef KONCPC_SDL
TEST(HostPresentTube, TheWindowPictureTurnsGreen) {
  std::vector<uint8_t> const frame(static_cast<size_t>(kFbW) * kFbH * 3, 200);
  SDL_Surface* dst = SDL_CreateSurface(kFbW, kFbH, SDL_PIXELFORMAT_RGBA32);
  ASSERT_NE(nullptr, dst);
  HostPresenter presenter;
  PresentParams p;
  p.green = true;
  host_present_frame(presenter, frame.data(), dst, p);
  Uint8 r = 1;
  Uint8 g = 0;
  Uint8 b = 1;
  ASSERT_TRUE(
      SDL_ReadSurfacePixel(dst, kFbW / 2, kFbH / 2, &r, &g, &b, nullptr));
  EXPECT_EQ(0, r);
  EXPECT_GT(g, 100);
  EXPECT_EQ(0, b);
  SDL_DestroySurface(dst);
}
#endif
