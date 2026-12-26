/* frame_dump.h — lets a person look at a frame a test has drawn. */
#ifndef KONCPC_TEST_HW_FRAME_DUMP_H
#define KONCPC_TEST_HW_FRAME_DUMP_H

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

// Writes an RGB24 frame as <name>.ppm into the directory KONCPC_TEST_FRAME_DIR
// names, and nothing when that is not set.
inline void dump_frame(const char* name, const std::vector<uint8_t>& fb, int w,
                       int h) {
  const char* dir = std::getenv("KONCPC_TEST_FRAME_DIR");
  if (dir == nullptr || *dir == '\0') return;
  const std::filesystem::path path =
      std::filesystem::path(dir) / (std::string(name) + ".ppm");
  FILE* f = std::fopen(path.string().c_str(), "wb");
  if (f == nullptr) return;
  std::fprintf(f, "P6\n%d %d\n255\n", w, h);
  std::fwrite(fb.data(), 1, fb.size(), f);
  std::fclose(f);
}

#endif
