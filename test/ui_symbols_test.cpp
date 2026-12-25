// The symbols the UI's labels use must be in the font on every platform.

#include "ui_symbols.h"

#include <gtest/gtest.h>

#include "imgui.h"
#include "imgui_internal.h"

namespace {

class UiSymbols : public ::testing::Test {
 protected:
  UiSymbols() : ctx_(ImGui::CreateContext()) {
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    font_ = io.Fonts->AddFontDefault();
  }
  ~UiSymbols() override { ImGui::DestroyContext(ctx_); }

  ImGuiContext* ctx_;
  ImFont* font_ = nullptr;
};

// How many texels of the glyph are inked, or -1 when the font lacks it.
int ink(ImFont* font, float size, ImWchar codepoint) {
  ImFontBaked* baked = font->GetFontBaked(size);
  ImFontGlyph const* glyph = baked->FindGlyphNoFallback(codepoint);
  if (glyph == nullptr) return -1;
  ImFontAtlas* atlas = ImGui::GetIO().Fonts;
  ImTextureRect const* r = ImFontAtlasPackGetRect(atlas, glyph->PackId);
  int inked = 0;
  for (int y = 0; y < r->h; ++y) {
    auto const* row = static_cast<const unsigned char*>(
        atlas->TexData->GetPixelsAt(r->x, r->y + y));
    int const bpp = atlas->TexData->BytesPerPixel;
    for (int x = 0; x < r->w; ++x) {
      if (row[(x * bpp) + bpp - 1] > 100) ++inked;
    }
  }
  return inked;
}

}  // namespace

TEST_F(UiSymbols, TheBuiltInFontGainsEverySymbolAtEverySize) {
  EXPECT_FALSE(font_->IsGlyphInFont(0x23CF));  // what this is for
  ui_symbols_merge(ImGui::GetIO().Fonts);
  for (float const size : {13.0f, 26.0f}) {
    for (const unsigned short* r = ui_symbol_ranges(); r[0] != 0; r += 2) {
      for (unsigned cp = r[0]; cp <= r[1]; ++cp) {
        auto const c = static_cast<ImWchar>(cp);
        EXPECT_TRUE(font_->IsGlyphInFont(c)) << std::hex << cp;
        EXPECT_GT(ink(font_, size, c), 4) << std::hex << cp;
      }
    }
  }
}

TEST_F(UiSymbols, LettersStillComeFromTheFont) {
  ui_symbols_merge(ImGui::GetIO().Fonts);
  EXPECT_FALSE(font_->IsGlyphInFont(0x2713));  // not one of ours
  EXPECT_GT(ink(font_, 13.0f, 'A'), 4);
}
