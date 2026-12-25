/* konCePCja - Amstrad CPC Emulator
   Symbiface II - IDE + RTC + PS/2 Mouse expansion board

   The host side: which image files the drives have, and the mouse packets
   waiting for the CPC. The board itself is src/hw/symbiface.cpp.

   Port map (from CPCWiki SYMBiFACE_II:I/O_Map_Summary):
   All ports at &FDxx (port.b.h == 0xFD), full 16-bit address decoding.

     &FD06     IDE Alternate Status (read) / Digital Output (write)
     &FD07     IDE Drive Address (read)
     &FD08     IDE Data Register (read/write)
     &FD09     IDE Error (read) / Features (write)
     &FD0A     IDE Sector Count
     &FD0B     IDE Sector Number / LBA Low
     &FD0C     IDE Cylinder Low / LBA Mid
     &FD0D     IDE Cylinder High / LBA High
     &FD0E     IDE Device/Head
     &FD0F     IDE Status (read) / Command (write)
     &FD10     PS/2 Mouse Status (read) — multiplexed FIFO
     &FD14     RTC Data (read/write)
     &FD15     RTC Index (write)
     &FD18     PS/2 Mouse Status (read) — alias of &FD10

   PS/2 Mouse status byte format (from CPCWiki SYMBiFACE_II:PS/2_mouse):
     Bits 7-6 (mm): 00=no data, 01=X offset, 10=Y offset, 11=buttons/scroll
     Bits 5-0 (D):  signed 6-bit offset (modes 01/10), or button/scroll data
   (mode 11) Mode 11, D[5]=0: D[0]=left, D[1]=right, D[2]=middle, D[3]=fwd,
   D[4]=back Mode 11, D[5]=1: D[0-4]=scroll wheel offset (signed) Read
   repeatedly until mm=00 (no more data).
*/

#pragma once

#include <atomic>
#include <cstdint>
#include <string>

// ── IDE ────────────────────────────────────────
struct IDE_Device {
  bool present = false;  // image_path named a file that opened
  std::string image_path;
  uint32_t total_sectors = 0;  // size in 512-byte sectors
};

// ── PS/2 Mouse (multiplexed FIFO protocol) ───
struct SF2_Mouse {
  static constexpr int FIFO_SIZE = 64;
  uint8_t fifo[FIFO_SIZE] = {};
  // One writer and one reader, each moving its own end.
  std::atomic<int> head{0};  // write position (main thread)
  std::atomic<int> tail{0};  // read position (frame runner)
  uint8_t last_buttons = 0;  // previous button state (for change detection)
  float accum_x = 0.0f;      // sub-pixel accumulator X
  float accum_y = 0.0f;      // sub-pixel accumulator Y
};

// ── Master struct ──────────────────────────────
struct Symbiface {
  bool enabled = false;

  IDE_Device ide_master;
  IDE_Device ide_slave;
  SF2_Mouse mouse;
};

extern Symbiface g_symbiface;

void symbiface_reset();
void symbiface_cleanup();

// IDE
bool symbiface_ide_attach(int drive, const std::string& path);
void symbiface_ide_detach(int drive);

// Mouse
void symbiface_mouse_update(float dx, float dy, uint32_t sdl_buttons);
