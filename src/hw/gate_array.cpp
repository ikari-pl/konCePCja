/* gate_array.cpp — the CPC Gate Array Device (clock + raster interrupt slice).
 * See docs/hardware/gate-array-device.md. */

#include "gate_array.h"

#include <cstddef>
#include <cstring>
#include <new>

#include "asic.h"  // Plus PRI deference (asic_vid_pri_active)
#include "state_load.h"
#include "video.h"  // vid_byte_addr — the GA owns the MA/RA → RAM address shuffle

namespace {

struct ga_state {
  uint8_t phase = 0;        // 0..15 master-cycle phase within the 1 us window
  uint8_t sl_count = 0;     // 6-bit HSYNC line counter (raster interrupt)
  uint8_t hs_count = 0;     // VSYNC-resync HSYNC countdown
  bool hsync_prev = false;  // HSYNC level last cycle (rising-edge detect)
  bool vsync_prev = false;  // VSYNC level last cycle
  bool irq_line = false;    // asserting the Z80 INT line?
  // The HSYNC's characters so far, plus one, until its mode latch; 0 = none is
  // due. In what was padding: older states load it as 0.
  uint8_t sync_chars = 0;
  const Device* asic = nullptr;  // Plus: defer the 52-line int to the ASIC PRI

  // Register side (software-visible; consumed by the video/memory later).
  uint8_t pen = 0;         // selected pen (0..15) or 16 = border
  uint8_t mode = 1;        // active screen mode (latched in HSYNC)
  uint8_t req_mode = 1;    // requested mode
  uint8_t rom_config = 0;  // mode/ROM register value (ROM enable bits 2,3)
  uint8_t ram_config = 0;  // 6128 RAM banking (function 3)
  uint8_t ink[17] = {0};   // 16 pens + border, each a 0..31 hardware colour
};

ga_state* self_of(void* self) { return static_cast<ga_state*>(self); }

// A Gate Array register write (I/O to A15=0/A14=1). Function = data>>6.
void ga_write(ga_state* g, uint8_t data) {
  switch (data >> 6) {
    case 0:  // pen select: 0..15, or the border (bit 4)
      g->pen = (data & 0x10) ? 16 : (data & 0x0F);
      break;
    case 1:  // set ink (hardware colour 0..31) for the selected pen
      g->ink[g->pen] = static_cast<uint8_t>(data & 0x1F);
      break;
    case 2:  // screen mode (bits 1:0, latched at HSYNC) + ROM enables + INT
             // rearm
      // 6128+ RMR2: on a Plus with the register page unlocked, a function-2
      // write with bit5 (0x20) set is the low-ROM bank-remap register, NOT a
      // screen-mode/ROM/interrupt write. The memory Device acts on it
      // (remapping the low-ROM cartridge bank); the Gate Array leaves mode,
      // rom_config and the raster counter untouched. Mirrors the legacy
      // z80_OUT_handler case 2
      // (`if (!asic.locked && (val & 0x20)) …RMR2… else …MRER…`) and the memory
      // Device's own RMR2 gate. Without this, Plus raster handlers that page
      // ROM via RMR2 (data 0xB8/0xB0) would clobber the current mode and reset
      // the interrupt cadence, breaking the per-band mode/split pipeline.
      if (g->asic && asic_unlocked(g->asic) && (data & 0x20)) break;
      g->req_mode = static_cast<uint8_t>(data & 0x03);
      g->rom_config = data;
      if (data & 0x10) {
        g->irq_line = false;
        g->sl_count = 0;
      }  // interrupt rearm
      break;
    case 3:  // 6128 RAM banking
      g->ram_config = data;
      break;
    default:
      break;
  }
}

// One character of an HSYNC after its first. The requested mode is taken as the
// Gate Array's own monitor sync ends: that begins two characters into HSYNC and
// lasts four, or until HSYNC ends. So an HSYNC of one character changes nothing
// (ACCC 9.3). The Plus takes it a character later.
void ga_sync_char(ga_state* g, bool hsync) {
  constexpr uint8_t kSyncEnd = 1 + 6;
  ++g->sync_chars;
  if (!hsync && g->sync_chars < kSyncEnd)
    g->sync_chars = g->sync_chars < 1 + 2 ? 0 : kSyncEnd;
  const bool plus = g->asic && asic_plugged(g->asic);
  if (g->sync_chars == kSyncEnd + (plus ? 1 : 0)) {
    g->mode = g->req_mode;
    g->sync_chars = 0;
  }
}

// Advance the 52-line raster-interrupt counter on an HSYNC edge, firing (unless
// the ASIC's PRI owns the interrupt) at line 52 and at the VSYNC-resync save
// margin. See gate-array-device.md §6.
void ga_raster_count(ga_state* g, bool ga_owns_int) {
  g->sl_count = static_cast<uint8_t>((g->sl_count + 1) & 0x3F);
  if (g->sl_count == 52) {  // ~300 Hz
    if (ga_owns_int) g->irq_line = true;
    g->sl_count = 0;
  }
  if (g->hs_count != 0 && --g->hs_count == 0) {  // 2 HSYNCs after VSYNC
    if (g->sl_count >= 32 && ga_owns_int)
      g->irq_line = true;  // save-margin: don't skip a due INT
    g->sl_count = 0;
  }
}

// The CPU's interrupt acknowledge: the request goes, and bit 5 of the counter
// with it. On a Plus the ASIC answers the cycle for both raster interrupts, so
// it takes a 52-line request over and serves it as its raster source.
void ga_int_ack(ga_state* g) {
  if (g->irq_line && g->asic) asic_raster_request(g->asic);
  g->sl_count &= 0x1F;
  g->irq_line = false;
}

// A cycle with a sync edge, or with a mode latch still to come. Out of ga_tick,
// which runs every master cycle.
void ga_syncs(ga_state* g, const Bus* in) {
  const bool hs_rise = in->vid.hsync && !g->hsync_prev;
  const bool hs_fall = !in->vid.hsync && g->hsync_prev;
  const bool vs_rise = in->vid.vsync && !g->vsync_prev;
  g->hsync_prev = in->vid.hsync;
  g->vsync_prev = in->vid.vsync;

  // The CRTC's outputs change where the phase was 2.
  if (hs_rise)
    g->sync_chars = 1;
  else if (g->sync_chars != 0 && g->phase == 3)
    ga_sync_char(g, in->vid.hsync);
  if (vs_rise) g->hs_count = 2;  // arm: resync 2 HSYNCs after VSYNC

  // In Plus mode with a programmable raster interrupt set, the GA's fixed
  // 52-line interrupt defers to the ASIC's (asic-device.md §5). The counter
  // still runs; only the firing is suppressed.
  if (hs_fall) ga_raster_count(g, !(g->asic && asic_vid_pri_active(g->asic)));
}

void ga_tick(void* self, const Bus* __restrict in, Bus* __restrict out) {
  ga_state* g = self_of(self);

  // Clock generation, /WAIT quantiser, video-fetch slots — the pure-function-
  // of-phase outputs, shared with the wake scheduler's synthesized sleep
  // cycles (ga_clock_out in gate_array.h holds the documentation).
  // /WAIT is a shared line: another board may hold it too.
  const bool held = out->cpu.wait;
  ga_clock_out(g->phase, in->vid.ma, in->vid.ra, out);
  out->cpu.wait = out->cpu.wait || held;

  g->phase = static_cast<uint8_t>((g->phase + 1) & 0x0F);

  // --- the CRTC's syncs: raster interrupt and mode latch ---
  if (in->vid.hsync != g->hsync_prev || in->vid.vsync != g->vsync_prev ||
      g->sync_chars != 0)
    ga_syncs(g, in);

  // --- interrupt acknowledge: the CPU's M1+IORQ ack cycle clears bit 5 and the
  // line.
  //     (The Z80's real IORQ-ack cycle lands with the next slice; this path is
  //     exercised
  //      by a synthetic m1+iorq in tests until then.) ---
  if (in->cpu.m1 && in->cpu.iorq) ga_int_ack(g);

  // --- I/O write: Gate Array select is A15=0, A14=1; function = data>>6. ---
  if (in->cpu.iorq && in->cpu.wr && (in->cpu.addr & 0xC000) == 0x4000) {
    ga_write(g, in->cpu.data);
  }

  if (g->irq_line) out->cpu.irq = true;  // wired-OR onto the shared INT line
}

void ga_reset(void* self) {
  ga_state* g = self_of(self);
  const Device* keep = g->asic;  // the ASIC attachment is board wiring, not
                                 // machine state — it survives a cold reset
                                 // (matches crtc_reset / ga_load). Losing it
                                 // here would silently disable Plus RMR2 gating
                                 // and PRI deference after any runtime reset.
  // All counters and edges cleared; mode defaults to 1 (per the struct).
  // Value-init via placement new, not `*g = ga_state{}`: the temporary's
  // padding is indeterminate and the copy takes it along, and ga_save() puts
  // the whole struct, padding included, into the state hash (as psg_reset).
  new (self) ga_state();
  g->asic = keep;
}

size_t ga_dev_state_size(const void* /*unused*/) {
  return sizeof(ga_state) + 1;
}
void ga_save(const void* self, void* buf) {
  uint8_t* b = static_cast<uint8_t*>(buf);
  b[0] = 1;  // format version
  std::memcpy(b + 1, self, sizeof(ga_state));
  // The ASIC attachment is board wiring, not logical state. Zero it in the
  // blob so two identically-driven machines serialise byte-identically (a
  // live heap pointer differs per allocation); load() keeps the live pointer,
  // so this is its exact inverse. Mirrors crtc_save.
  std::memset(b + 1 + offsetof(ga_state, asic), 0, sizeof(const Device*));
}
void ga_load(void* self, const void* buf) {
  const uint8_t* b = static_cast<const uint8_t*>(buf);
  if (b[0] != 1) return;
  ga_state* g = self_of(self);
  const Device* keep = g->asic;  // board wiring survives a state load
  std::memcpy(self, b + 1, sizeof(ga_state));
  g->asic = keep;
  // The blob can come from a file (the .SNA KCDV chunk): pen indexes ink[]
  // on the next ink write, so keep it (and the 2-bit/5-bit registers) in
  // range.
  if (g->pen > 16) g->pen = 0;
  g->mode &= 3;
  g->req_mode &= 3;
  for (uint8_t& i : g->ink) i &= 0x1F;
  hw_load::norm_bool(g->hsync_prev);
  hw_load::norm_bool(g->vsync_prev);
  hw_load::norm_bool(g->irq_line);
  if (g->sync_chars > 7) g->sync_chars = 0;
}

}  // namespace

extern "C" {

size_t ga_state_size(void) { return sizeof(ga_state); }

Device ga_init(void* storage) {
  ga_state* g = new (storage) ga_state();
  ga_reset(g);
  return Device{g,       "gate-array", ga_tick, ga_reset, ga_dev_state_size,
                ga_save, ga_load};
}

void ga_attach_asic(const Device* dev, const Device* asic) {
  static_cast<ga_state*>(dev->self)->asic = asic;
}

void ga_advance(const Device* dev, uint64_t skipped_cycles) {
  // Wake-scheduler catch-up (gate_array.h): each skipped tick would have done
  // exactly `phase = (phase + 1) & 0x0F` — no sync edge (the CRTC was asleep),
  // no CPU I/O, no ack, so no counter/mode/irq change was possible.
  ga_state* g = static_cast<ga_state*>(dev->self);
  g->phase = static_cast<uint8_t>((g->phase + skipped_cycles) & 0x0F);
}

void ga_batch_hsync_rise(const Device* dev) {
  ga_state* g = static_cast<ga_state*>(dev->self);
  g->sync_chars = 1;
}

int ga_batch_sync_char(const Device* dev, int hsync) {
  ga_state* g = static_cast<ga_state*>(dev->self);
  if (g->sync_chars != 0) ga_sync_char(g, hsync != 0);
  return g->sync_chars != 0;
}

void ga_batch_hsync_fall(const Device* dev) {
  ga_state* g = static_cast<ga_state*>(dev->self);
  ga_raster_count(g, !(g->asic && asic_vid_pri_active(g->asic)));
}

void ga_batch_vsync_rise(const Device* dev) {
  static_cast<ga_state*>(dev->self)->hs_count = 2;
}

void ga_batch_int_ack(const Device* dev) {
  ga_int_ack(static_cast<ga_state*>(dev->self));
}

void ga_fast_io_write(const Device* dev, uint16_t port, uint8_t val) {
  if ((port & 0xC000) == 0x4000)
    ga_write(static_cast<ga_state*>(dev->self), val);
}

int ga_irq_asserted(const Device* dev) {
  return static_cast<const ga_state*>(dev->self)->irq_line ? 1 : 0;
}

void ga_batch_set_sync(const Device* dev, int hsync, int vsync) {
  ga_state* g = static_cast<ga_state*>(dev->self);
  g->hsync_prev = hsync != 0;
  g->vsync_prev = vsync != 0;
  // Resumed in the very cycle in which the CRTC's outputs change, the GA meets
  // the last character once more: let it count that one again.
  if (g->sync_chars != 0 && g->phase == 2 && --g->sync_chars == 0)
    g->hsync_prev = false;
}

int ga_predict_irq_hsyncs(const Device* dev) {
  const ga_state* g = static_cast<const ga_state*>(dev->self);
  if (g->irq_line) return 0;
  if (g->asic && asic_vid_pri_active(g->asic)) return -1;  // PRI owns INT
  // Dry-run the counter rules on a copy — ga_raster_count is the ONE
  // definition; a shadow ga_state keeps this prediction incapable of drifting
  // from the committing path.
  ga_state shadow = *g;
  const int bound = 52 + 32 + 2;  // one full period + the resync margin
  for (int n = 1; n <= bound; ++n) {
    ga_raster_count(&shadow, true);
    if (shadow.irq_line) return n;
  }
  return -1;  // unreachable for a GA that owns its interrupt
}

uint8_t ga_current_mode(const Device* dev) {
  return static_cast<const ga_state*>(dev->self)->mode;
}

void ga_peek(const Device* dev, GateArrayRegs* out) {
  const ga_state* g = static_cast<const ga_state*>(dev->self);
  out->phase = g->phase;
  out->sl_count = g->sl_count;
  out->hs_count = g->hs_count;
  out->irq = g->irq_line ? 1 : 0;
  out->pen = g->pen;
  out->mode = g->mode;
  out->req_mode = g->req_mode;
  out->rom_config = g->rom_config;
  out->ram_config = g->ram_config;
  std::memcpy(out->ink, g->ink, sizeof(out->ink));
}

void ga_poke_counters(const Device* dev, uint8_t hs_count, uint8_t sl_count,
                      uint8_t irq_line) {
  ga_state* g = static_cast<ga_state*>(dev->self);
  g->hs_count = static_cast<uint8_t>(hs_count & 3);
  g->sl_count = sl_count;
  g->irq_line = irq_line != 0;
}

}  // extern "C"
