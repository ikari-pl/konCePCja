/* video_host — public surface of the host presentation layer: the
 * video_plugin vtable and registry, panel/topbar composition hooks, and the
 * CPC-texture accessors the docked workspace uses. See src/video_host.cpp. */

#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "SDL3/SDL.h"
#include "video_plugin.h"

struct ImDrawList;

// Runs compute_scale() on `t` for a w x h CPC surface against the current
// mainSDLWindow and chrome heights — the image placement is otherwise
// reachable only through a plugin flip.
void compute_scale_for_tests(video_plugin* t, int w, int h);

int renderer_bpp(SDL_Renderer* sdl_renderer);

void video_set_topbar(SDL_Surface* surface, int height);
void video_clear_topbar();
// Hold the window at its current size against chrome-driven resizes for the
// next `ms` milliseconds.
void video_hold_window_size(int ms);
// True while a chrome-resize hold is still active.
bool video_window_size_held();
// Remember current chrome + window height so a later Fit-mode DPI settle can
// grow the window by the chrome delta (Fit never derives a fixed size).
void video_begin_fit_chrome_preserve();
// After chrome has settled, apply any pending Fit chrome-preserve grow.
void video_maybe_apply_fit_chrome_preserve();
// Re-run the chrome→window size mapping once the hold has expired.  Needed
// when heights were applied during a hold and the deferred dirty flag alone
// would see matching heights and skip the resize.
void video_apply_pending_chrome_resize();
void video_fit_window_to_screen();
bool video_derived_window_size(int& out_w, int& out_h);
void video_default_window_size(int& out_w, int& out_h);
bool video_persisted_window_size_is_sane(unsigned int w, unsigned int h);
void video_reinit_window_size(int& out_w, int& out_h);
// Records a windowed window's size into out_w/out_h (the CPC.win_w/win_h
// record).  A fullscreen window — its size belongs to the display — or a
// degenerate size leaves the outputs untouched and returns false.
bool video_windowed_geometry(Uint64 window_flags, int w, int h,
                             unsigned int& out_w, unsigned int& out_h);
bool video_capture_windowed_geometry(SDL_Window* win, unsigned int& out_w,
                                     unsigned int& out_h);
int video_get_topbar_height();

void video_set_bottombar(int height);
int video_get_bottombar_height();

// Presentation runs in two phases on the render thread: phase A is the
// plugin's `flip` (upload the CPC picture, draw it and the UI, submit), phase
// B its `flip_b` (detached UI windows), which some plugins do not have.

// CPC framebuffer texture/size for docked workspace mode.
// Returns the backend's texture (SDL_GPUTexture* or SDL_Texture*) as an
// ImTextureID, or 0.
uintptr_t video_get_cpc_texture();
void video_get_cpc_size(int& w, int& h);

// Returns true if the SDL_Renderer backend is active.
bool video_is_sdl_renderer();

// Meant to draw an ImDrawList into a cached off-screen texture; no backend
// does, so it returns 0 without calling draw_fn.
uintptr_t video_offscreen_texture(
    const char* key, int canvas_w, int canvas_h, size_t dirty_marker,
    const std::function<void(ImDrawList*, int, int)>& draw_fn);

// ── Save-state slot thumbnails ──────────────────────────────────────────────
// Backend-aware (SDL_GPU or SDL_Renderer) RGBA texture helpers + a raw
// thumbnail capture/load pair used by the pause screen save-state grid.
// No PNG decoder is involved: thumbnails are stored in a tiny ".kthm" raw
// RGBA container so the code compiles identically on macOS/Linux/MINGW.

// Create a GPU/Renderer texture from RGBA8 pixels.  Returns an ImTextureID-safe
// handle as uintptr_t, or 0 on failure.  Must be called on the render thread.
uintptr_t video_make_rgba_texture(const unsigned char* rgba, int w, int h);

// Free a texture created by video_make_rgba_texture().  Null-safe.
void video_free_rgba_texture(uintptr_t tex);

// Downscale the live CPC framebuffer (nearest-neighbor) to <= max_w wide,
// preserving aspect, and write it to `path` in the ".kthm" raw RGBA format.
// Returns false on any error (never throws).
bool video_capture_cpc_thumbnail(const std::string& path, int max_w);

// Read a ".kthm" thumbnail back into `rgba` (validating magic + dims).
// Returns false on mismatch or I/O error.
bool video_load_rgba_thumbnail(const std::string& path,
                               std::vector<unsigned char>& rgba, int& w,
                               int& h);

// ── Triple-buffered CPC frame ring (decouples Z80 from render thread) ────────
// Allocate the ring around the plugin's front-end surface (the Z80's write
// target).  Returns the Z80's initial write surface (assign to back_surface).
SDL_Surface* video_ring_init(SDL_Surface* frontend);
// Z80 thread: publish the current write buffer, advance to a free buffer, and
// return the new write surface (assign to back_surface).
SDL_Surface* video_ring_publish();
// Render thread: lease + copy the latest published buffer into the front-end
// surface the flip reads.  Call before OSD text + video_display().
void video_ring_present();
// The displayed front-end surface (for OSD text, dock preview).
SDL_Surface* video_render_surface();
// Free the ring's write buffers (called from video_shutdown / restyle).
void video_ring_shutdown();

// Request a screenshot of the emulated picture, before the window's scaling,
// CRT shader and UI are applied.
// Sets path; it is written on the next rendered frame.
void video_request_window_screenshot(const std::string& path);
// How many window screenshot requests have been served (the file written,
// or the write failed): one more than before a request means it is done.
std::uint64_t video_window_screenshots_taken();
// Whether the last one served was written to its file.
bool video_window_screenshot_written();
// Serves a pending request from the window's surface. The flip handlers call
// it (render thread).
void video_serve_window_screenshot();
// Call from main loop after video_display() to capture pending screenshots.
void video_take_pending_window_screenshot();
