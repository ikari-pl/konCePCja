#pragma once

// What happens to the chosen video style when it does not start on this
// computer: which styles to try instead, and which one the configuration
// keeps. Pure, for tests (test/video_fallback_test.cpp).

#include <cstddef>
#include <string>
#include <vector>

namespace koncpc {

// The styles to try after `failed`, best first: "Direct" (the plainest one on
// the GPU, for a shader that does not start), then the SDL_Renderer ones,
// which need no GPU device.
inline std::vector<std::size_t> video_fallback_order(
    const std::vector<std::string>& names, std::size_t failed) {
  std::vector<std::size_t> order;
  for (std::size_t i = 0; i < names.size(); ++i) {
    if (i != failed && names[i] == "Direct") order.push_back(i);
  }
  for (std::size_t i = 0; i < names.size(); ++i) {
    if (i != failed && names[i].find("(SDL)") != std::string::npos) {
      order.push_back(i);
    }
  }
  return order;
}

// The style in use may stand in for the one the user chose. The configuration
// keeps the choice, so it is back once it starts again (a driver update, the
// other graphics card), until the user chooses anew, which chosen() records:
// a pick of the stand-in itself looks no different from here.
struct VideoStyleFallback {
  bool active = false;
  unsigned int wanted = 0;
  unsigned int used = 0;

  void fell_back(unsigned int from, unsigned int to) {
    // From one stand-in to the next: the user's choice is still the first.
    if (!active || from != used) wanted = from;
    used = to;
    active = true;
  }
  void chosen() { active = false; }
  unsigned int to_save(unsigned int current) const {
    return active && current == used ? wanted : current;
  }
};

// The `scr_style` of an older configuration, as an index into today's list of
// `count` styles. Every index in the list is somebody's choice and stays.
constexpr unsigned int migrate_scr_style(unsigned int style,
                                         std::size_t count) {
  if (style < count) return style;
  if (style <= 24) return style - 14;                 // GPU scalers, now 4-10
  if (style <= 27) return style - 8;                  // CRT trio, now 17-19
  if (style >= 28 && style <= 30) return style - 11;  // the same, older still
  return style;
}

}  // namespace koncpc
