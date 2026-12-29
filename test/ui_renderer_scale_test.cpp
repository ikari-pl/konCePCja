// The UI drawn with an SDL_Renderer on a display with more than one pixel per
// point (a Retina Mac): the layout is in points, the renderer in pixels.

#include <SDL3/SDL.h>
#include <gtest/gtest.h>

#include "imgui.h"
#include "imgui_impl_sdlrenderer3.h"
#include "imgui_ui_host.h"

namespace {

constexpr int kWidth = 100;  // points
constexpr int kHeight = 80;
constexpr int kDensity = 2;

bool is_green(SDL_Surface* surface, int x, int y) {
  Uint8 r = 0;
  Uint8 g = 0;
  Uint8 b = 0;
  Uint8 a = 0;
  return SDL_ReadSurfacePixel(surface, x, y, &r, &g, &b, &a) && r == 0 &&
         g == 255 && b == 0;
}

}  // namespace

TEST(UiRendererScale, AFullWindowRectangleReachesTheLastPixel) {
  SDL_Surface* const surface = SDL_CreateSurface(
      kWidth * kDensity, kHeight * kDensity, SDL_PIXELFORMAT_RGBA32);
  ASSERT_NE(surface, nullptr) << SDL_GetError();
  SDL_Renderer* const renderer = SDL_CreateSoftwareRenderer(surface);
  ASSERT_NE(renderer, nullptr) << SDL_GetError();
  ImGuiContext* const context = ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.LogFilename = nullptr;
  io.DeltaTime = 1.0F / 60.0F;
  io.DisplaySize = ImVec2(kWidth, kHeight);
  io.DisplayFramebufferScale = ImVec2(kDensity, kDensity);
  ASSERT_TRUE(ImGui_ImplSDLRenderer3_Init(renderer));

  ImGui_ImplSDLRenderer3_NewFrame();
  ImGui::NewFrame();
  // The left half only: a rectangle scaled twice would cover the right one.
  ImGui::GetForegroundDrawList()->AddRectFilled(
      ImVec2(0, 0), ImVec2(kWidth / 2.0F, kHeight), IM_COL32(0, 255, 0, 255));
  ImGui::Render();
  SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
  SDL_RenderClear(renderer);
  ImGuiUiHost host;
  host.renderer_draw(renderer);
  SDL_FlushRenderer(renderer);

  EXPECT_TRUE(is_green(surface, 0, 0));
  EXPECT_TRUE(is_green(surface, kWidth - 1, (kHeight * kDensity) - 1));
  EXPECT_FALSE(is_green(surface, kWidth + 1, (kHeight * kDensity) - 1));
  // What is drawn next is in pixels again.
  float x = 0;
  float y = 0;
  SDL_GetRenderScale(renderer, &x, &y);
  EXPECT_EQ(1.0F, x);
  EXPECT_EQ(1.0F, y);

  ImGui_ImplSDLRenderer3_Shutdown();
  ImGui::DestroyContext(context);
  SDL_DestroyRenderer(renderer);
  SDL_DestroySurface(surface);
}
