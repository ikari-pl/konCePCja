#include "ui_symbols.h"

#include <algorithm>
#include <cmath>

#include "imgui.h"
#include "imgui_internal.h"

namespace {

// A symbol fills a square of this share of the line height, this far down.
constexpr float kSide = 0.72f;
constexpr float kTop = 0.12f;

constexpr float kHalfDiagonal = 0.70710678f;

// An arrow that points along (dx, dy), a unit vector; x and y run from the
// centre of the square.
bool in_arrow(float x, float y, float dx, float dy) {
  float const along = (x * dx) + (y * dy);
  float const across = std::fabs((x * dy) - (y * dx));
  bool const shaft = along > -0.45f && along < 0.1f && across < 0.07f;
  bool const head =
      along >= 0.0f && along < 0.48f && across <= (0.48f - along) * 0.75f;
  return shaft || head;
}

// Whether the symbol covers this point; x and y run from the centre of the
// square, -0.5 to 0.5, y down.
bool covers(unsigned codepoint, float x, float y) {
  float const radius = std::sqrt((x * x) + (y * y));
  switch (codepoint) {
    case 0x2014:  // em dash
      return std::fabs(y) < 0.06f;
    case 0x2190:
      return in_arrow(x, y, -1.0f, 0.0f);
    case 0x2191:
      return in_arrow(x, y, 0.0f, -1.0f);
    case 0x2192:
      return in_arrow(x, y, 1.0f, 0.0f);
    case 0x2193:
      return in_arrow(x, y, 0.0f, 1.0f);
    case 0x2196:
      return in_arrow(x, y, -kHalfDiagonal, -kHalfDiagonal);
    case 0x2197:
      return in_arrow(x, y, kHalfDiagonal, -kHalfDiagonal);
    case 0x2198:
      return in_arrow(x, y, kHalfDiagonal, kHalfDiagonal);
    case 0x2199:
      return in_arrow(x, y, -kHalfDiagonal, kHalfDiagonal);
    case 0x23CF:  // eject
      return (y > -0.4f && y < 0.12f &&
              std::fabs(x) <= (y + 0.4f) * (0.45f / 0.52f)) ||
             (y > 0.24f && y < 0.4f && std::fabs(x) < 0.45f);
    case 0x25A0:  // stop
      return std::max(std::fabs(x), std::fabs(y)) < 0.4f;
    case 0x25B6:  // play
      return x > -0.4f && std::fabs(y) <= (0.45f - x) * (0.45f / 0.85f);
    case 0x25C0:  // back
      return x < 0.4f && std::fabs(y) <= (0.45f + x) * (0.45f / 0.85f);
    case 0x25CB:  // ring
      return radius < 0.38f && radius > 0.27f;
    case 0x25CF:  // dot
      return radius < 0.38f;
    case 0x2715:  // cross
      return std::max(std::fabs(x), std::fabs(y)) < 0.38f &&
             std::min(std::fabs(x - y), std::fabs(x + y)) < 0.15f;
    default:
      return false;
  }
}

bool contains_glyph(ImFontAtlas* /*atlas*/, ImFontConfig* /*src*/,
                    ImWchar codepoint) {
  for (const unsigned short* r = ui_symbol_ranges(); r[0] != 0; r += 2) {
    if (codepoint >= r[0] && codepoint <= r[1]) return true;
  }
  return false;
}

bool load_glyph(ImFontAtlas* atlas, ImFontConfig* src, ImFontBaked* baked,
                void* /*data*/, ImWchar codepoint, ImFontGlyph* out_glyph,
                float* out_advance_x) {
  if (!contains_glyph(atlas, src, codepoint)) return false;
  float const side = baked->Size * kSide;
  float const advance = std::ceil(side) + 1.0f;
  if (out_advance_x != nullptr) {  // only the metrics are wanted
    *out_advance_x = advance;
    return true;
  }

  float const density = src->RasterizerDensity * baked->RasterizerDensity;
  int const n = std::max(1, static_cast<int>(std::ceil(side * density)));
  ImFontAtlasRectId const pack_id = ImFontAtlasPackAddRect(atlas, n, n);
  if (pack_id == ImFontAtlasRectId_Invalid) return false;
  ImTextureRect* rect = ImFontAtlasPackGetRect(atlas, pack_id);

  constexpr int kSub = 4;  // samples per pixel, each way
  ImVector<unsigned char>& pixels = atlas->Builder->TempBuffer;
  pixels.resize(n * n);
  for (int py = 0; py < n; ++py) {
    for (int px = 0; px < n; ++px) {
      int hits = 0;
      for (int s = 0; s < kSub * kSub; ++s) {
        float const sx = (static_cast<float>(s % kSub) + 0.5f) / kSub;
        float const sy = (static_cast<float>(s / kSub) + 0.5f) / kSub;
        float const x = ((static_cast<float>(px) + sx) / n) - 0.5f;
        float const y = ((static_cast<float>(py) + sy) / n) - 0.5f;
        if (covers(codepoint, x, y)) ++hits;
      }
      pixels[(py * n) + px] =
          static_cast<unsigned char>(hits * 255 / (kSub * kSub));
    }
  }

  float const top = IM_ROUND(baked->Size * kTop);
  out_glyph->Codepoint = codepoint;
  out_glyph->AdvanceX = advance;
  out_glyph->X0 = 0.0f;
  out_glyph->Y0 = top;
  out_glyph->X1 = static_cast<float>(n) / density;
  out_glyph->Y1 = top + (static_cast<float>(n) / density);
  out_glyph->Visible = true;
  out_glyph->PackId = pack_id;
  ImFontAtlasBakedSetFontGlyphBitmap(atlas, baked, src, out_glyph, rect,
                                     pixels.Data, ImTextureFormat_Alpha8, n);
  return true;
}

}  // namespace

const unsigned short* ui_symbol_ranges() {
  static const unsigned short ranges[] = {
      0x2014, 0x2014, 0x2190, 0x2193, 0x2196, 0x2199, 0x23CF,
      0x23CF, 0x25A0, 0x25A0, 0x25B6, 0x25B6, 0x25C0, 0x25C0,
      0x25CB, 0x25CB, 0x25CF, 0x25CF, 0x2715, 0x2715, 0};
  return ranges;
}

void ui_symbols_merge(ImFontAtlas* atlas) {
  static ImFontLoader loader;
  loader.Name = "koncepcja_symbols";
  loader.FontSrcContainsGlyph = contains_glyph;
  loader.FontBakedLoadGlyph = load_glyph;

  static_assert(sizeof(ImWchar) == sizeof(unsigned short));
  ImFontConfig config;
  config.MergeMode = true;
  config.SizePixels = 13.0f;
  config.GlyphRanges = ui_symbol_ranges();
  config.FontLoader = &loader;
  atlas->AddFont(&config);
}
