#include "symbiface.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>

#include "log.h"

Symbiface g_symbiface;

// ── Public API ──────────────────────────────────

void symbiface_reset() {
  g_symbiface.mouse.head = 0;
  g_symbiface.mouse.tail = 0;
  g_symbiface.mouse.last_buttons = 0;
  g_symbiface.mouse.accum_x = 0.0f;
  g_symbiface.mouse.accum_y = 0.0f;
}

void symbiface_cleanup() {
  symbiface_ide_detach(0);
  symbiface_ide_detach(1);
}

bool symbiface_ide_attach(int drive, const std::string& path) {
  IDE_Device& dev = drive ? g_symbiface.ide_slave : g_symbiface.ide_master;
  symbiface_ide_detach(drive);

  // The board works on a copy of the image and writes it back, so the file is
  // only tried out here: it has to take writes, and have a size.
  FILE* f = fopen(path.c_str(), "r+b");
  std::error_code ec;
  std::uintmax_t size = 0;
  if (f != nullptr) {
    fclose(f);
    size = std::filesystem::file_size(path, ec);
  }
  if (f == nullptr || ec) {
    LOG_ERROR("Symbiface IDE: cannot open " << path);
    return false;
  }
  dev.image_path = path;
  dev.present = true;
  dev.total_sectors =
      static_cast<uint32_t>(std::min<std::uintmax_t>(size / 512, UINT32_MAX));

  LOG_INFO("Symbiface IDE " << drive << ": attached " << path << " ("
                            << dev.total_sectors << " sectors)");
  return true;
}

void symbiface_ide_detach(int drive) {
  IDE_Device& dev = drive ? g_symbiface.ide_slave : g_symbiface.ide_master;
  dev.present = false;
  dev.image_path.clear();
  dev.total_sectors = 0;
}

// ── PS/2 Mouse (multiplexed FIFO protocol) ──────
// CPCWiki SYMBiFACE_II:PS/2_mouse — status byte format:
//   Bits 7-6 (mm): 00=no data, 01=X offset, 10=Y offset, 11=buttons/scroll
//   Bits 5-0 (D):  6-bit payload
// Hardware only sends data that has changed.

namespace {
void mouse_fifo_push(SF2_Mouse& m, uint8_t val) {
  int const next = (m.head + 1) % SF2_Mouse::FIFO_SIZE;
  if (next == m.tail)
    return;  // full — drop oldest would complicate, just drop new
  m.fifo[m.head] = val;
  m.head = next;
}

// Motion of any size, as packets of at most -32..+31 counts each.
void mouse_push_motion(SF2_Mouse& m, uint8_t mode, int counts) {
  while (counts != 0) {
    int const step = std::clamp(counts, -32, 31);
    mouse_fifo_push(m, static_cast<uint8_t>(mode | (step & 0x3F)));
    counts -= step;
  }
}
}  // namespace

void symbiface_mouse_update(float dx, float dy, uint32_t sdl_buttons) {
  SF2_Mouse& m = g_symbiface.mouse;

  // Accumulate sub-pixel motion from SDL3 float deltas
  m.accum_x += dx;
  m.accum_y += dy;

  // X movement: mode 01, signed 6-bit (-32..+31)
  // SDL: positive xrel = rightward (same as SF2 convention)
  int const whole_x = static_cast<int>(m.accum_x);
  m.accum_x -= static_cast<float>(whole_x);
  mouse_push_motion(m, 0x40, whole_x);

  // Y movement: mode 10, signed 6-bit (-32..+31)
  // SDL: positive yrel = downward; SF2: positive = upward → negate
  int const whole_y = static_cast<int>(m.accum_y);
  m.accum_y -= static_cast<float>(whole_y);
  mouse_push_motion(m, 0x80, -whole_y);

  // Buttons: mode 11, D[5]=0, D[0-4] = active-high button bits
  // SDL: bit 0=left(1), bit 2=middle(2), bit 1=right(4)
  uint8_t btn = 0;
  if (sdl_buttons & 1) btn |= 0x01;  // left
  if (sdl_buttons & 4) btn |= 0x02;  // right
  if (sdl_buttons & 2) btn |= 0x04;  // middle
  if (btn != m.last_buttons) {
    mouse_fifo_push(m, 0xC0 | (btn & 0x1F));
    m.last_buttons = btn;
  }
}
