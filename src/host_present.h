#pragma once

// Putting the machine's canonical frame on the host surface (beads-3sp.2).
//
// The machine draws one canonical frame: packed RGB24, kHostFrameWidth x
// kHostFrameHeight (the monitor window), see subcycle::kFbWidth. The host
// surface (HostSurface, host_surface.h) is whatever the video plugin asked
// for. host_present_frame() is the one conversion between them: an integer
// vertical crop, a nearest-neighbour stretch, and the CRT scanline gaps. It
// takes the frame as a plain pointer, so a frame that arrived from another
// process goes through exactly the code the in-process frame does.
//
// Cost: the first call builds a few staging surfaces; every later call with
// the same destination format only blits (no allocation, no extra copy of the
// frame beyond the two blits the conversion has always been).
//
// A HostPresenter belongs to one thread at a time (the caller serialises
// calls), as the bridge's blit always did.

#include <cstddef>
#include <cstdint>
#include <vector>

#include "host_surface.h"

constexpr int kHostFrameWidth = 768;
constexpr int kHostFrameHeight = 272;

struct PresentParams {
  // Darken the spare destination row of each stretched source scanline. Only
  // the SDL build draws scanlines: a software 1:1 destination has no spare
  // row, and the UI-free build has no such destination.
  bool scanlines = false;
  // 0..100, how dark (values above 100 count as 100); 0 draws nothing.
  unsigned int scanline_intensity = 0;
  // A green monitor: one of two conversions from colour to brightness, and
  // how much of that brightness also goes to blue (0..100). SDL build only,
  // like the scanlines, and so is the intensity.
  bool green = false;
  bool green_libretro = false;
  unsigned int green_blue_percent = 0;
  unsigned int intensity = 10;  // in tenths; 0 counts as 10
};

// What a presenter keeps between frames: staging surfaces in the destination's
// format, made on the first call, reused, and made again when a destination
// of another format comes. reset() frees them (the next call makes them
// again); the destructor does the same.
class HostPresenter {
 public:
  HostPresenter() = default;
  ~HostPresenter() { reset(); }
  HostPresenter(const HostPresenter&) = delete;
  HostPresenter& operator=(const HostPresenter&) = delete;

  void reset();

#ifdef KONCPC_SDL
 private:
  friend void host_present_frame(HostPresenter& presenter, const uint8_t* rgb24,
                                 HostSurface* dst, const PresentParams& params);
  const uint8_t* src_pixels_ = nullptr;      // what src_surface_ views
  HostSurface* src_surface_ = nullptr;       // RGB24 view of the caller's frame
  bool src_failure_logged_ = false;          // a failed view is logged once
  std::vector<uint8_t> tube_fb_;             // the frame, monitor applied
  HostSurface* fbconv_ = nullptr;            // dst-format staging of the frame
  std::vector<uint8_t> scanline_fb_;         // the frame, fully dimmed
  HostSurface* scanline_surface_ = nullptr;  // RGB24 view of scanline_fb_
  HostSurface* scanline_fbconv_ = nullptr;   // dst-format staging of that
#endif
};

// Convert `rgb24` (kHostFrameWidth x kHostFrameHeight, stride width * 3, which
// must stay valid and the same address for as long as the presenter is
// reused, or reset() it) onto `dst`. A null `dst` or `rgb24` does nothing.
void host_present_frame(HostPresenter& presenter, const uint8_t* rgb24,
                        HostSurface* dst, const PresentParams& params);

// The canonical frame's pixel under a window point, for the light gun. The
// window shows a `surface_h` rows high surface filled by host_present_frame(),
// stretched over `drawn_w` x `drawn_h` points from (`drawn_left`,
// `drawn_top`): whatever size the surface has, the whole width of the frame and
// its cropped height are what is seen. A point left of or above the picture
// gives 0, one past its far edges a pixel outside the frame.
unsigned int host_frame_x_at(float window_x, float drawn_left, float drawn_w);
unsigned int host_frame_y_at(float window_y, float drawn_top, float drawn_h,
                             int surface_h);

// Where a window shows the picture, in that window's own points, the ones its
// mouse events carry.
struct HostPicture {
  float left = 0;
  float top = 0;
  float width = 0;  // 0: not drawn
  float height = 0;
  uint32_t window_id = 0;  // SDL_WindowID
};
// The monitor's effect on `pixels` RGB24 pixels: green tube and intensity.
void host_apply_tube_rgb24(const uint8_t* src, uint8_t* dst, size_t pixels,
                           const PresentParams& params);

// True when `dst_row` (0-based, in [0, dst_h)) is the trailing row of a
// >1-row span that nearest-neighbour upscaling maps back to the same source
// row -- the one spare destination row scanline dimming is free to darken
// without touching real picture content. On true, `source_row` (may be null)
// receives that source row, 0-based in [0, src_h). Mirrors how
// SDL_BlitSurfaceScaled's own NEAREST mapping picks a source row per
// destination row.
bool host_scanline_gap_row(int dst_row, int src_h, int dst_h, int* source_row);

// Dim every row of an RGB24 buffer in place (a fully-dark variant that
// host_present_frame composites onto the spare rows only). `intensity` is
// clamped to 0..100.
void host_apply_scanlines_rgb24(uint8_t* pixels, int width, int height,
                                unsigned int intensity);
