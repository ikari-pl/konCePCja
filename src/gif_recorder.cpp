#define MSF_GIF_IMPL
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wzero-as-null-pointer-constant"
#include "msf_gif.h"
#pragma GCC diagnostic pop

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "disc_save.h"  // disc_replace_file
#include "gif_recorder.h"

bool GifRecorder::begin(int width, int height, int delay) {
  if (recording) abort();
  auto* s = new MsfGifState{};
  if (!msf_gif_begin(s, width, height)) {
    delete s;
    return false;
  }
  state = s;
  delay_cs = delay;
  frames_added = 0;
  recording = true;
  return true;
}

bool GifRecorder::add_frame(const uint8_t* pixels, int pitch) {
  if (!recording || !state) return false;
  auto* s = static_cast<MsfGifState*>(state);
  // msf_gif_frame takes non-const uint8_t* but doesn't modify pixels
  int const ok =
      msf_gif_frame(s, const_cast<uint8_t*>(pixels), delay_cs, 16, pitch);
  if (ok) frames_added++;
  return ok != 0;
}

bool GifRecorder::end(const std::string& path) {
  if (!recording || !state) return false;
  auto* s = static_cast<MsfGifState*>(state);
  MsfGifResult const result = msf_gif_end(s);
  delete s;
  state = nullptr;
  recording = false;

  if (!result.data) return false;

  const auto* bytes =
      static_cast<const uint8_t*>(static_cast<const void*>(result.data));
  bool const ok = disc_replace_file(
      path, std::vector<uint8_t>(bytes, bytes + result.dataSize));
  msf_gif_free(result);
  return ok;
}

void GifRecorder::abort() {
  if (state) {
    auto* s = static_cast<MsfGifState*>(state);
    msf_gif_free(msf_gif_end(s));  // it hands the GIF made so far over
    delete s;
    state = nullptr;
  }
  recording = false;
  frames_added = 0;
}
