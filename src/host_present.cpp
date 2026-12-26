#include "host_present.h"

#include <algorithm>
#include <array>

#include "log.h"

bool host_scanline_gap_row(int dst_row, int src_h, int dst_h, int* source_row) {
  if (src_h <= 0 || dst_h <= 0 || dst_row < 0 || dst_row >= dst_h) return false;
  int const s = (dst_row * src_h) / dst_h;
  bool const first_of_span =
      dst_row == 0 || (((dst_row - 1) * src_h) / dst_h) != s;
  bool const last_of_span =
      dst_row + 1 == dst_h || (((dst_row + 1) * src_h) / dst_h) != s;
  if (!last_of_span || first_of_span) return false;  // no spare row here
  if (source_row != nullptr) *source_row = s;
  return true;
}

void host_apply_scanlines_rgb24(uint8_t* pixels, int width, int height,
                                unsigned int intensity) {
  if (pixels == nullptr || width <= 0 || height <= 0) return;
  unsigned int const factor = 100u - std::min(intensity, 100u);
  std::array<uint8_t, 256> dim{};
  for (size_t value = 0; value < dim.size(); ++value) {
    dim[value] = static_cast<uint8_t>(
        (static_cast<unsigned int>(value) * factor) / 100u);
  }
  size_t const row_bytes = static_cast<size_t>(width) * 3;
  for (int y = 0; y < height; ++y) {
    uint8_t* row = pixels + (static_cast<size_t>(y) * row_bytes);
    for (size_t x = 0; x < row_bytes; ++x) {
      row[x] = dim[row[x]];
    }
  }
}

void host_apply_tube_rgb24(const uint8_t* src, uint8_t* dst, size_t pixels,
                           const PresentParams& params) {
  double const gain =
      params.intensity == 0 ? 1.0 : static_cast<double>(params.intensity) / 10;
  if (!params.green) {
    std::array<uint8_t, 256> level{};
    for (size_t v = 0; v < level.size(); ++v) {
      level[v] =
          static_cast<uint8_t>(std::min(static_cast<double>(v) * gain, 255.0));
    }
    std::transform(src, src + (pixels * 3), dst,
                   [&level](uint8_t v) { return level[v]; });
    return;
  }
  // Brightness = base + r*R + g*G + b*B, with the channels in 0..1.
  struct Luma {
    double base, r, g, b;
  };
  constexpr Luma kClassic{0.1569, 0.1882, 0.5647, 0.0627};
  constexpr Luma kLibretro{0.1210, 0.2184, 0.5742, 0.1164};
  Luma const& luma = params.green_libretro ? kLibretro : kClassic;
  // 16.16 fixed point: three look-ups and two adds per pixel.
  std::array<std::array<uint32_t, 256>, 3> part{};
  double const unit = gain * 65536.0;
  for (size_t v = 0; v < 256; ++v) {
    double const level = static_cast<double>(v) * unit;
    part[0][v] =
        static_cast<uint32_t>((luma.base * 255 * unit) + (luma.r * level));
    part[1][v] = static_cast<uint32_t>(luma.g * level);
    part[2][v] = static_cast<uint32_t>(luma.b * level);
  }
  uint32_t const blue = std::min(params.green_blue_percent, 100u);
  for (size_t i = 0; i < pixels * 3; i += 3) {
    uint32_t const sum =
        part[0][src[i]] + part[1][src[i + 1]] + part[2][src[i + 2]];
    uint32_t const green = std::min<uint32_t>(sum >> 16, 255);
    dst[i] = 0;
    dst[i + 1] = static_cast<uint8_t>(green);
    dst[i + 2] = static_cast<uint8_t>(green * blue / 100);
  }
}

namespace {

// The largest centred window of the frame the destination holds at an
// integer factor. The legacy plugins' input surfaces are built around
// CPC_VISIBLE_SCR_HEIGHT=270 (540 when line-doubled) while the monitor window
// is 272 lines; a raw full-surface stretch resamples 272 -> 540/270 at a
// non-integer ratio, so nearest drops and doubles lines unevenly (visibly
// under the CRT styles). Cropped like this, the stretch is exact (270 -> a
// clean 2x or 1:1).
struct Crop {
  int y;
  int h;
};
Crop crop_for(int dst_h) {
  const int fbh = kHostFrameHeight;
  int factor = (dst_h + (fbh / 2)) / fbh;
  factor = std::max(factor, 1);
  int src_h = dst_h / factor;
  src_h = std::min(src_h, fbh);
  src_h = std::max(src_h, 1);
  return {(fbh - src_h) / 2, src_h};
}

}  // namespace

unsigned int host_frame_x_at(float window_x, float drawn_left, float drawn_w) {
  if (drawn_w <= 0) return 0;
  float const across = (window_x - drawn_left) / drawn_w;
  return static_cast<unsigned int>(std::max(0.0F, across * kHostFrameWidth));
}

unsigned int host_frame_y_at(float window_y, float drawn_top, float drawn_h,
                             int surface_h) {
  if (drawn_h <= 0) return 0;
  const Crop crop = crop_for(surface_h);
  float const down = (window_y - drawn_top) / drawn_h;
  return static_cast<unsigned int>(std::max(
      0.0F, static_cast<float>(crop.y) + (down * static_cast<float>(crop.h))));
}

#ifndef KONCPC_SDL

void HostPresenter::reset() {}

// The SDL-free build's only destination is the headless RGBA32 surface: the
// same vertical crop, then a software nearest copy -- for the headless
// geometry that is a 1:1 copy of 270 of the 272 rows, byte-identical to what
// SDL produces in the GUI build. No scanlines: a 1:1 destination has no spare
// row to darken.
void host_present_frame(HostPresenter&, const uint8_t* rgb24, HostSurface* dst,
                        const PresentParams&) {
  if (dst == nullptr || dst->pixels == nullptr || rgb24 == nullptr) return;
  const Crop crop = crop_for(dst->h);
  host_blit_rgb24_to_rgba32_nearest(
      rgb24, kHostFrameWidth, kHostFrameWidth * 3, crop.y, crop.h,
      static_cast<uint8_t*>(dst->pixels), dst->w, dst->h, dst->pitch);
}

#else  // KONCPC_SDL

void HostPresenter::reset() {
  if (src_surface_ != nullptr) SDL_DestroySurface(src_surface_);
  src_surface_ = nullptr;
  src_pixels_ = nullptr;
  if (scanline_surface_ != nullptr) SDL_DestroySurface(scanline_surface_);
  scanline_surface_ = nullptr;
  if (scanline_fbconv_ != nullptr) SDL_DestroySurface(scanline_fbconv_);
  scanline_fbconv_ = nullptr;
  scanline_fb_.clear();
  tube_fb_.clear();
  if (fbconv_ != nullptr) SDL_DestroySurface(fbconv_);
  fbconv_ = nullptr;
}

void host_present_frame(HostPresenter& p, const uint8_t* rgb24,
                        HostSurface* dst, const PresentParams& params) {
  if (dst == nullptr || rgb24 == nullptr) return;

  if (params.green || (params.intensity != 0 && params.intensity != 10)) {
    constexpr size_t kPixels =
        static_cast<size_t>(kHostFrameWidth) * kHostFrameHeight;
    p.tube_fb_.resize(kPixels * 3);
    host_apply_tube_rgb24(rgb24, p.tube_fb_.data(), kPixels, params);
    rgb24 = p.tube_fb_.data();
  }

  if (p.src_surface_ == nullptr || p.src_pixels_ != rgb24) {
    if (p.src_surface_ != nullptr) SDL_DestroySurface(p.src_surface_);
    // SDL only reads through this view (it is blitted from, never to).
    p.src_surface_ = SDL_CreateSurfaceFrom(
        kHostFrameWidth, kHostFrameHeight, SDL_PIXELFORMAT_RGB24,
        const_cast<uint8_t*>(rgb24), kHostFrameWidth * 3);
    p.src_pixels_ = p.src_surface_ != nullptr ? rgb24 : nullptr;
    if (p.src_surface_ == nullptr) {
      // Tried again on the next frame, but said only once: a failure that
      // lasts would otherwise fill the log at 50 lines a second.
      if (!p.src_failure_logged_) {
        LOG_ERROR(
            "host_present_frame: no view of the frame: " << SDL_GetError());
        p.src_failure_logged_ = true;
      }
      return;
    }
    p.src_failure_logged_ = false;
  }

  // Two passes, each on an SDL fast path: unscaled RGB24->dst-format
  // convert, then a same-format nearest stretch. The one-pass
  // SDL_BlitSurfaceScaled(convert+scale) takes SDL's generic per-pixel
  // fallback -- measured ~2 ms/frame on P-cores and ~10 ms on E-cores,
  // 39% of the Z80 thread's time under §8.3 (F8).
  // Another video plugin's surface may have another format: the stretch is
  // only a plain copy between equal ones.
  if (p.fbconv_ != nullptr && p.fbconv_->format != dst->format) {
    SDL_DestroySurface(p.fbconv_);
    p.fbconv_ = nullptr;
    if (p.scanline_fbconv_ != nullptr) SDL_DestroySurface(p.scanline_fbconv_);
    p.scanline_fbconv_ = nullptr;
  }
  if (p.fbconv_ == nullptr) {
    p.fbconv_ =
        SDL_CreateSurface(kHostFrameWidth, kHostFrameHeight, dst->format);
    // Alpha formats default to SDL_BLENDMODE_BLEND -- the stretch would
    // alpha-blend every pixel (SDL_Blit_..._Blend_Scale, the E-core
    // profile's top entry). The frame is opaque; copy it.
    if (p.fbconv_ != nullptr)
      SDL_SetSurfaceBlendMode(p.fbconv_, SDL_BLENDMODE_NONE);
  }
  const Crop crop = crop_for(dst->h);
  const SDL_Rect src{0, crop.y, kHostFrameWidth, crop.h};

  if (p.fbconv_ != nullptr) {
    SDL_BlitSurface(p.src_surface_, nullptr, p.fbconv_, nullptr);
    SDL_BlitSurfaceScaled(p.fbconv_, &src, dst, nullptr, SDL_SCALEMODE_NEAREST);
  } else {
    SDL_BlitSurfaceScaled(p.src_surface_, &src, dst, nullptr,
                          SDL_SCALEMODE_NEAREST);
  }

  // Scanlines: a real CRT's dark gap is a destination row nearest-neighbour
  // upscaling never produces on its own -- every row it emits is a bright
  // copy of source content, never a duplicate free to darken. So this
  // composites a fully-dimmed copy of the native frame onto only the LAST
  // destination row each source scanline expands into (computed the same
  // way SDL's own nearest mapping would pick a source row per destination
  // row, so it lines up exactly with what was just blitted above). A
  // source row that maps to exactly one destination row (no spare row,
  // e.g. an unscaled 1:1 window) has no gap to show and is left alone.
  unsigned int const intensity = std::min(params.scanline_intensity, 100u);
  if (params.scanlines && intensity > 0 && p.fbconv_ != nullptr &&
      dst->h > src.h) {
    const size_t frame_bytes =
        static_cast<size_t>(kHostFrameWidth) * kHostFrameHeight * 3;
    if (p.scanline_fb_.size() != frame_bytes) {
      if (p.scanline_surface_ != nullptr)
        SDL_DestroySurface(p.scanline_surface_);
      p.scanline_fb_.resize(frame_bytes);
      p.scanline_surface_ = SDL_CreateSurfaceFrom(
          kHostFrameWidth, kHostFrameHeight, SDL_PIXELFORMAT_RGB24,
          p.scanline_fb_.data(), kHostFrameWidth * 3);
    }
    if (p.scanline_fbconv_ == nullptr) {
      p.scanline_fbconv_ =
          SDL_CreateSurface(kHostFrameWidth, kHostFrameHeight, dst->format);
      if (p.scanline_fbconv_ != nullptr)
        SDL_SetSurfaceBlendMode(p.scanline_fbconv_, SDL_BLENDMODE_NONE);
    }
    if (p.scanline_surface_ != nullptr && p.scanline_fbconv_ != nullptr) {
      std::copy(rgb24, rgb24 + frame_bytes, p.scanline_fb_.begin());
      host_apply_scanlines_rgb24(p.scanline_fb_.data(), kHostFrameWidth,
                                 kHostFrameHeight, intensity);
      SDL_BlitSurface(p.scanline_surface_, nullptr, p.scanline_fbconv_,
                      nullptr);

      for (int d = 0; d < dst->h; ++d) {
        int source_row = 0;
        if (!host_scanline_gap_row(d, src.h, dst->h, &source_row))
          continue;  // no spare row here
        const SDL_Rect src_row{src.x, src.y + source_row, src.w, 1};
        const SDL_Rect dst_row{0, d, dst->w, 1};
        SDL_BlitSurfaceScaled(p.scanline_fbconv_, &src_row, dst, &dst_row,
                              SDL_SCALEMODE_NEAREST);
      }
    }
  }
}

#endif  // KONCPC_SDL
