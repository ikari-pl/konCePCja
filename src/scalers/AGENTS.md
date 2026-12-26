# scalers

**Parent context:** `../AGENTS.md`
**Generated:** 2026-12-08 · **Updated:** 2026-12-08

## Purpose
Six classic 2x pixel-scaling kernels, used by the CPU-side video plugins in `../video_host.cpp` (the `swscale_gpu_flip<>` and `swscale_sdlr_flip<>` templates, which take the kernel as their argument): Super Eagle, Scale2x, TV2x, bilinear, bicubic and dot-matrix. Each takes a 16-bit RGB565 image and writes one twice as large. They are pure functions over the caller's buffers.

## Key Files
| File | Description |
|------|-------------|
| `cpc_scalers.h` | The six entry points, `filter_supereagle`, `filter_scale2x`, `filter_tv2x`, `filter_bilinear`, `filter_bicubic`, `filter_dotmatrix`, all with the signature `(src, srcPitch, dst, dstPitch, width, height)`. Includes `<SDL3/SDL.h>` for `Uint8`/`Uint32`. |
| `cpc_scalers.cpp` | The implementations, with a header comment naming the public rule each kernel follows. |

## For AI Agents
### Working In This Directory
- **Clean-room.** The header comment of `cpc_scalers.cpp` states the kernels were written from public algorithm descriptions, with no GPL, MAME, 2xSaI or Caprice32 source consulted. Do not paste in or port code from those projects; if a kernel must change, derive it from the public rule.
- **Units.** Pitches are in bytes, width and height in source pixels, input and output are 16-bit RGB565 (5-6-5 bits for red, green, blue). Reads are clamped at the image border, so no kernel may read outside the source.
- Adding a kernel means adding its declaration here, two entries at the end of `video_plugin_list` in `../video_host.cpp` (`swscale_gpu_flip<...>` and `swscale_sdlr_flip<...>`), and a case in the test.
- The only caller is `../video_host.cpp`, an SDL host file that the UI-free build (`KONCPC_MODERN_UI=0`) leaves out. The header includes `<SDL3/SDL.h>`, so these files are not SDL-free.

### Testing Requirements
`../../test/scalers_test.cpp` (suite `Scalers`): full 2x output is written, a uniform field survives the sharp kernels, the Scale2x corner rule, bilinear midpoint, TV2x dims alternate lines, border clamping. Run: `./test_runner --gtest_filter='Scalers*'` after `make -j$(sysctl -n hw.ncpu) ARCH=macos koncepcja test_runner`.

### Common Patterns
- Helpers (`avg2`, `avg4`, `dim`, `pack565`) are channel-parallel integer arithmetic in an anonymous namespace, and a small clamped `SrcView` wraps the source.

## Dependencies
### Internal
- Called from `../video_host.cpp`.
### External
- SDL3 headers (integer types only).

## Manual Notes

Notes under this heading are written by humans and preserved on regeneration.
