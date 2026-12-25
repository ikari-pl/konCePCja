// state_load.h — helpers for Device load() functions.
//
// A device-state blob can come from a file (the .SNA KCDV chunk), and the
// KCDV device table proves only the layout (names and sizes), never the
// values. Every load() therefore treats the copied bytes as hostile: an
// index, length, loop bound, shift count or enum is put back in range after
// the memcpy, and a bool is normalised to 0/1 (any other byte in a bool is
// undefined behaviour the moment it is read).
#ifndef KONCPC_HW_STATE_LOAD_H
#define KONCPC_HW_STATE_LOAD_H

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <type_traits>

#include "buses.h"

namespace hw_load {

// A bool restored by memcpy: whatever byte the file held becomes 0 or 1.
inline void norm_bool(bool& b) {
  uint8_t raw = 0;
  std::memcpy(&raw, &b, 1);
  b = raw != 0;
}

template <size_t N>
void norm_bools(bool (&arr)[N]) {
  for (bool& b : arr) norm_bool(b);
}

// An enum restored by memcpy: a value outside [0, count) becomes `fallback`.
template <typename E>
void norm_enum(E& e, int count, E fallback) {
  static_assert(std::is_enum_v<E>);
  std::underlying_type_t<E> raw{};
  std::memcpy(&raw, &e, sizeof(raw));
  const long long v = static_cast<long long>(raw);
  if (v < 0 || v >= count) e = fallback;
}

// The CPU's bus lines (the Z80's held drive, and the committed Bus).
inline void norm_cpu_bus(CpuBus& c) {
  for (bool* b :
       {&c.m1, &c.mreq, &c.iorq, &c.rd, &c.wr, &c.rfsh, &c.halt, &c.wait,
        &c.irq, &c.nmi, &c.reset, &c.busrq, &c.busak, &c.romdis, &c.ramdis})
    norm_bool(*b);
}

// The committed Bus as a whole: every line 0/1, every narrow field its width.
inline void norm_bus(Bus& bus) {
  norm_cpu_bus(bus.cpu);
  for (bool* b :
       {&bus.vid.hsync, &bus.vid.vsync, &bus.vid.dispen, &bus.vid.raster,
        &bus.ram.fetch, &bus.ay.bdir, &bus.ay.bc1, &bus.tape.rdata,
        &bus.tape.motor, &bus.tape.wdata, &bus.serial.txd, &bus.serial.rxd,
        &bus.pen.strobe, &bus.clk.cpu, &bus.clk.crtc, &bus.clk.psg, &bus.ay_dma,
        &bus.dma.fetch, &bus.dma.ay_drive})
    norm_bool(*b);
  bus.vid.ra &= 0x1F;
  bus.vid.hsw &= 0x0F;
  bus.ay.kbd_row &= 0x0F;
  bus.clk.phase &= 0x0F;
}

}  // namespace hw_load

#endif  // KONCPC_HW_STATE_LOAD_H
