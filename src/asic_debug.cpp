#include "asic_debug.h"

#include <atomic>
#include <cstdio>
#include <mutex>
#include <sstream>
#include <string>

#include "hw_views.h"
#include "koncepcja.h"
#include "subcycle_bridge.h"

extern t_CRTC CRTC;

std::string asic_dump_dma() {
  std::ostringstream out;
  for (int c = 0; c < NB_DMA_CHANNELS; c++) {
    const dma_channel& ch = asic.dma.ch[c];
    char buf[128];
    snprintf(buf, sizeof(buf),
             "ch%d: addr=%04X prescaler=%02X enabled=%d pause=%d loop_count=%d",
             c, ch.source_address, ch.prescaler, ch.enabled ? 1 : 0,
             (ch.pause_ticks > 0) ? 1 : 0, ch.loops);
    if (c > 0) out << "\n";
    out << buf;
  }
  return out.str();
}

std::string asic_dump_dma_channel(int channel) {
  if (channel < 0 || channel >= NB_DMA_CHANNELS) return "";
  const dma_channel& ch = asic.dma.ch[channel];
  char buf[256];
  snprintf(buf, sizeof(buf),
           "ch%d: addr=%04X loop_addr=%04X prescaler=%02X enabled=%d "
           "interrupt=%d pause=%d tick_cycles=%02X loop_count=%d",
           channel, ch.source_address, ch.loop_address, ch.prescaler,
           ch.enabled ? 1 : 0, ch.interrupt ? 1 : 0,
           (ch.pause_ticks > 0) ? 1 : 0, ch.tick_cycles, ch.loops);
  return {buf};
}

std::string asic_dump_sprites() {
  std::ostringstream out;
  for (int i = 0; i < 16; i++) {
    char buf[64];
    snprintf(buf, sizeof(buf), "spr%d: x=%d y=%d mag_x=%d mag_y=%d", i,
             static_cast<int>(asic.sprites_x[i]),
             static_cast<int>(asic.sprites_y[i]),
             static_cast<int>(asic.sprites_mag_x[i]),
             static_cast<int>(asic.sprites_mag_y[i]));
    if (i > 0) out << "\n";
    out << buf;
  }
  return out.str();
}

std::string asic_dump_sprite(int index) {
  if (index < 0 || index >= 16) return "";
  std::ostringstream out;
  char buf[128];
  int const mx = static_cast<int>(asic.sprites_mag_x[index]);
  int const my = static_cast<int>(asic.sprites_mag_y[index]);
  bool const enabled = (mx > 0 && my > 0);
  snprintf(buf, sizeof(buf), "spr%d: x=%d y=%d mag_x=%d mag_y=%d enabled=%d",
           index, static_cast<int>(asic.sprites_x[index]),
           static_cast<int>(asic.sprites_y[index]), mx, my, enabled ? 1 : 0);
  out << buf << "\n";
  // 16x16 pixel data as hex (each pixel is a 4-bit palette index)
  // In asic.sprites[id][x][y], color+16 is stored for non-zero (transparent=0)
  for (int y = 0; y < 16; y++) {
    for (int x = 0; x < 16; x++) {
      byte const pix = asic.sprites[index][x][y];
      int const val = (pix == 0) ? 0 : (pix - 16);
      snprintf(buf, sizeof(buf), "%X", val & 0x0F);
      out << buf;
    }
    if (y < 15) out << "\n";
  }
  return out.str();
}

std::string asic_dump_interrupts() {
  std::ostringstream out;
  char buf[128];

  // Raster interrupt: the PRI scan line is stored in CRTC.interrupt_sl
  // Line 0 means use normal GA interrupts (not enabled)
  snprintf(buf, sizeof(buf), "raster_interrupt: line=%d enabled=%d",
           static_cast<int>(CRTC.interrupt_sl),
           (CRTC.interrupt_sl != 0) ? 1 : 0);
  out << buf;

  // DMA interrupts: per-channel interrupt flags
  snprintf(buf, sizeof(buf), "\ndma_interrupt: ch0=%d ch1=%d ch2=%d",
           asic.dma.ch[0].interrupt ? 1 : 0, asic.dma.ch[1].interrupt ? 1 : 0,
           asic.dma.ch[2].interrupt ? 1 : 0);
  out << buf;

  // Interrupt vector
  snprintf(buf, sizeof(buf), "\ninterrupt_vector: %02X", asic.interrupt_vector);
  out << buf;

  // DCSR: reconstruct from channel state (enabled bits 0-2, interrupt bits 6-4)
  byte dcsr = 0;
  for (int c = 0; c < NB_DMA_CHANNELS; c++) {
    if (asic.dma.ch[c].enabled) dcsr |= (0x1 << c);
    if (asic.dma.ch[c].interrupt) dcsr |= (0x40 >> c);
  }
  snprintf(buf, sizeof(buf), "\ndcsr: %02X", dcsr);
  out << buf;

  return out.str();
}

std::string asic_dump_palette() {
  constexpr int kPaletteRegisterOffset = 0x2400;
  std::ostringstream out;
  // Palette at register page offset 0x2400 (addr 0x6400 - 0x4000)
  // 32 entries, 2 bytes each: even byte = RB, odd byte = 0G
  // Even byte: high nibble = R, low nibble = B
  // Odd byte: low nibble = G
  // Output as 0GRB (4 hex digits)
  for (int i = 0; i < 32; i++) {
    int const offset = kPaletteRegisterOffset + (i * 2);
    byte const rb = pbRegisterPage ? pbRegisterPage[offset] : 0;
    byte const g = pbRegisterPage ? pbRegisterPage[offset + 1] : 0;
    int const r_val = (rb >> 4) & 0x0F;
    int const g_val = g & 0x0F;
    int const b_val = rb & 0x0F;
    char buf[16];
    snprintf(buf, sizeof(buf), "%01X%01X%01X%01X", 0, g_val, r_val, b_val);
    if (i > 0) out << " ";
    if (i < 16) {
      out << "pen" << i << "=" << buf;
    } else {
      out << "ink" << (i - 16) << "=" << buf;
    }
  }
  return out.str();
}

std::string asic_dump_all() {
  std::ostringstream out;
  out << "locked=" << (asic.locked ? 1 : 0) << "\n";
  out << "hscroll=" << asic.hscroll << " vscroll=" << asic.vscroll
      << " extend_border=" << (asic.extend_border ? 1 : 0) << "\n";
  char split[48];
  snprintf(split, sizeof(split), "split_line=%d split_addr=%04X\n",
           static_cast<int>(asic.split_line), asic.split_addr & 0x3FFF);
  out << split;
  out << "[sprites]\n" << asic_dump_sprites() << "\n";
  out << "[dma]\n" << asic_dump_dma() << "\n";
  out << "[interrupts]\n" << asic_dump_interrupts() << "\n";
  out << "[palette]\n" << asic_dump_palette();
  return out.str();
}

// What the frame runner hands to the window, as gfx_finder.cpp does.
namespace {
std::atomic<bool> g_view_wanted{false};
std::mutex g_view_mutex;
asic_t g_view{};
}  // namespace

void asic_view_service_frame() {
  if (!g_view_wanted.exchange(false, std::memory_order_acq_rel)) return;
  subcycle_bridge_refresh_asic_view();
  std::scoped_lock const lock(g_view_mutex);
  g_view = asic;
}

asic_t asic_view() {
  g_view_wanted.store(true, std::memory_order_release);
  // No frame is coming on a stopped machine, and none is in the way.
  if (cpc_announced_stopped())
    cpc_read_while_stopped([] { asic_view_service_frame(); });
  std::scoped_lock const lock(g_view_mutex);
  return g_view;
}
