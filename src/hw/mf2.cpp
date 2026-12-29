/* mf2.cpp — the Multiface II Device. See docs/hardware/multiface-device.md.
 *
 * The pin-level version of what the golden master does with pokes scattered
 * through kon_cpc_ja.cpp: the cartridge WATCHES the bus. It snoops hardware
 * writes into its RAM's fixed shadow cells, pages its ROM/RAM over the
 * bottom 16K with /ROMDIS + /RAMDIS, and rides the NMI for the STOP button.
 */

#include "mf2.h"

#include <cstring>
#include <new>

#include "state_load.h"

namespace {

// The shadow cells the MF2 ROM reads (spec §5), as offsets into the 8K RAM.
constexpr uint16_t kCellPen = 0x3FCF - 0x2000;
constexpr uint16_t kCellBorder = 0x3FDF - 0x2000;
constexpr uint16_t kCellInks = 0x3F90 - 0x2000;  // | pen
constexpr uint16_t kCellGaCfg = 0x3FEF - 0x2000;
constexpr uint16_t kCellRamCfg = 0x3FFF - 0x2000;
constexpr uint16_t kCellPpiCtl = 0x37FF - 0x2000;
constexpr uint16_t kCellCrtcSel = 0x3CFF - 0x2000;
constexpr uint16_t kCellCrtcReg = 0x3DB0 - 0x2000;  // | (reg & 0x0F)
constexpr uint16_t kCellRomSel = 0x3AAC - 0x2000;

// STOP holds /NMI long enough for the CPU's edge detector to see it across
// instruction boundaries (a few T-states; 16 master cycles = 1 µs).
constexpr uint8_t kNmiHold = 16;

// A STOP session (spec §3). The ROM fetches &0065 twice: once on entry and
// once just before it returns to the program.
enum class Freeze : uint8_t {
  None,
  Armed,    // STOP pressed, the NMI not taken yet
  Entered,  // &0066 fetched: paged in
  Menu,     // the entry's &0065 passed: &FEEA/&FEE8 only borrow the memory
  Leaving,  // the exit's &0065 passed: the next page-out ends the session
};

struct mf2_state {
  uint8_t ram[0x2000] = {0};  // the freeze workspace — SERIALIZED state
  uint8_t plugged = 0;
  uint8_t active = 0;     // ROM/RAM paged over 0x0000-0x3FFF
  uint8_t invisible = 0;  // &FEE8 dead until reset (anti-detection)
  Freeze freeze = Freeze::None;
  uint8_t nmi_hold = 0;  // remaining cycles to drive /NMI
  bool io_prev = false;  // previous cycle was an I/O write access (edge)
  bool m1_prev = false;  // previous cycle was an opcode fetch (edge)

  // Live wiring (never serialized): MUST stay the LAST members.
  const uint8_t* rom = nullptr;  // caller-owned 8K ROM
  size_t rom_len = 0;
};

mf2_state* self_of(void* self) { return static_cast<mf2_state*>(self); }

// Shadow one committed I/O write into the RAM cells the MF2 ROM expects
// (spec §5): the same partial decodes the GA / CRTC / ROM-select latch use.
void snoop_io(mf2_state* f, uint16_t addr, uint8_t data) {
  if ((addr & 0xC000) == 0x4000) {  // Gate Array (A15 low, A14 high)
    switch (data >> 6) {
      case 0:
        f->ram[kCellPen] = data;
        break;
      case 1: {
        const uint8_t pen = f->ram[kCellPen];
        f->ram[(pen & 0x10) ? kCellBorder : (kCellInks | (pen & 0x0F))] = data;
        break;
      }
      case 2:
        f->ram[kCellGaCfg] = data;
        break;
      default:
        break;  // function 3 = the PAL's business, shadowed below
    }
  }
  if ((addr & 0x8000) == 0 && (data & 0xC0) == 0xC0)  // PAL RAM banking
    f->ram[kCellRamCfg] = data;
  // PPI control (&F7xx): the port directions only. A bit set/reset of port C
  // goes to the same address, and restoring that would leave the ports wrong.
  if ((addr & 0x0B00) == 0x0300 && (data & 0x80) != 0)
    f->ram[kCellPpiCtl] = data;
  if ((addr & 0x4000) == 0) {  // CRTC (A14 low); A9-A8 pick the function
    const uint8_t fn = (addr >> 8) & 3;
    if (fn == 0)
      f->ram[kCellCrtcSel] = data;
    else if (fn == 1)
      f->ram[kCellCrtcReg | (f->ram[kCellCrtcSel] & 0x0F)] = data;
  }
  if ((addr & 0x2000) == 0)  // upper-ROM select (A13 low)
    f->ram[kCellRomSel] = data;
}

// The opcode fetches the cartridge watches for (spec §3).
void snoop_fetch(mf2_state* f, uint16_t addr) {
  if (addr == 0x0066 && f->freeze == Freeze::Armed) {
    f->freeze = Freeze::Entered;
    f->active = 1;
    f->invisible = 0;  // the ROM needs &FEE8 while it runs
  } else if (addr == 0x0065 && f->active) {
    if (f->freeze == Freeze::Entered)
      f->freeze = Freeze::Menu;
    else if (f->freeze == Freeze::Menu)
      f->freeze = Freeze::Leaving;
  }
}

void mf2_tick(void* self, const Bus* __restrict in, Bus* __restrict out) {
  mf2_state* f = self_of(self);
  if (!f->plugged) return;  // nothing on the port: no decode, no snoop

  if (in->cpu.reset) {  // a machine reset un-hides the cartridge (spec §4)
    f->invisible = 0;
    f->active = 0;
    f->freeze = Freeze::None;
  }

  if (f->nmi_hold > 0) {  // the STOP button's /NMI pulse
    out->cpu.nmi = true;  // wired-OR
    f->nmi_hold--;
  }

  // --- I/O writes: paging ports + the hardware shadow (edge per access) ---
  const bool io_wr = in->cpu.iorq && !in->cpu.m1 && in->cpu.wr;
  const bool edge = io_wr && !f->io_prev;
  f->io_prev = io_wr;
  if (edge) {
    if (in->cpu.addr == 0xFEE8) {
      if (!f->invisible) f->active = 1;
    } else if (in->cpu.addr == 0xFEEA) {
      f->active = 0;
      if (f->freeze == Freeze::Leaving) {  // back to the program: hide
        f->freeze = Freeze::None;
        f->invisible = 1;
      }
    }
    snoop_io(f, in->cpu.addr, in->cpu.data);
  }

  const bool fetch = in->cpu.m1 && in->cpu.mreq && in->cpu.rd;
  if (fetch && !f->m1_prev) snoop_fetch(f, in->cpu.addr);
  f->m1_prev = fetch;

  // --- The memory overlay while paged in (spec §2) ---
  if (!f->active) return;
  if (in->cpu.mreq && in->cpu.rd && !in->cpu.rfsh && in->cpu.addr < 0x4000) {
    out->cpu.romdis = true;  // silence the firmware ROM decode
    if (in->cpu.addr < 0x2000) {
      out->cpu.data = (f->rom != nullptr && in->cpu.addr < f->rom_len)
                          ? f->rom[in->cpu.addr]
                          : 0xFF;
    } else {
      out->cpu.ramdis = true;  // this 8K reads from the MF2 RAM
      out->cpu.data = f->ram[in->cpu.addr - 0x2000];
    }
  }
  if (in->cpu.mreq && in->cpu.wr && in->cpu.addr >= 0x2000 &&
      in->cpu.addr < 0x4000) {
    out->cpu.ramdis = true;  // veto the internal RAM's write latch (§2)
    f->ram[in->cpu.addr - 0x2000] = in->cpu.data;
  }
}

void mf2_dev_reset(void* self) {
  mf2_state* f = self_of(self);
  // A cold boot: overlay off, visible again. The freeze RAM and the plugged
  // state persist — the cartridge keeps its memory across a reset.
  f->active = 0;
  f->invisible = 0;
  f->freeze = Freeze::None;
  f->nmi_hold = 0;
  f->io_prev = f->m1_prev = false;
}

// Serialize everything BEFORE the live wiring (the RAM is the freeze state).
constexpr size_t kSaveBytes = offsetof(mf2_state, rom);

size_t mf2_dev_state_size(const void* /*unused*/) { return kSaveBytes + 1; }
void mf2_save(const void* self, void* buf) {
  uint8_t* b = static_cast<uint8_t*>(buf);
  b[0] = 2;  // v2: the freeze phases, m1_prev in a former padding byte
  std::memcpy(b + 1, self, kSaveBytes);
}
void mf2_load(void* self, const void* buf) {
  const uint8_t* b = static_cast<const uint8_t*>(buf);
  if (b[0] != 1 && b[0] != 2) return;
  std::memcpy(self, b + 1, kSaveBytes);
  mf2_state* f = static_cast<mf2_state*>(self);
  hw_load::norm_bool(f->io_prev);
  if (b[0] == 1) {  // a flag, set from STOP to the first page-out
    f->freeze = f->freeze == Freeze::None ? Freeze::None : Freeze::Entered;
    f->m1_prev = false;
  }
  hw_load::norm_enum(f->freeze, 5, Freeze::None);
  hw_load::norm_bool(f->m1_prev);
}

}  // namespace

extern "C" {

size_t mf2_state_size(void) { return sizeof(mf2_state); }

Device mf2_init(void* storage) {
  // The pointer is stored in Device::self (void*), so it cannot be const.
  // NOLINTNEXTLINE(misc-const-correctness)
  mf2_state* f = new (storage) mf2_state();
  return Device{f,        "mf2",   mf2_tick, mf2_dev_reset, mf2_dev_state_size,
                mf2_save, mf2_load};
}

void mf2_peek(const Device* dev, Mf2Regs* out) {
  const mf2_state* f = static_cast<const mf2_state*>(dev->self);
  out->plugged = f->plugged;
  out->active = f->active;
  out->armed = f->freeze == Freeze::Armed;
  out->invisible = f->invisible;
}

void mf2_attach_rom(const Device* dev, const uint8_t* rom8k, size_t len) {
  mf2_state* f = static_cast<mf2_state*>(dev->self);
  f->rom = rom8k;
  f->rom_len = len < 0x2000 ? len : 0x2000;
}

void mf2_set_plugged(const Device* dev, int on) {
  static_cast<mf2_state*>(dev->self)->plugged = on ? 1 : 0;
}

void mf2_stop(const Device* dev) {
  mf2_state* f = static_cast<mf2_state*>(dev->self);
  // Ignored while the menu runs, also while it has itself paged out.
  if (!f->plugged || f->active || f->freeze != Freeze::None) return;
  f->freeze = Freeze::Armed;  // paged in by the &0066 fetch, not before
  f->nmi_hold = kNmiHold;
}

uint8_t mf2_ram_peek(const Device* dev, uint16_t offset) {
  const mf2_state* f = static_cast<const mf2_state*>(dev->self);
  return f->ram[offset & 0x1FFF];
}

}  // extern "C"
