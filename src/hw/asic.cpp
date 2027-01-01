/* asic.cpp — the Plus / 6128+ ASIC Device: unlock knock + register-page
 * overlay, sprite/palette/config decode, the split screen, the DMA sound
 * sequencer, and the raster/DMA interrupts with the IM2 vector.
 * See docs/hardware/asic-device.md; measurement ids (HW-nn) are those of
 * docs/hardware/gx4000-measurements.md. */

#include "asic.h"

#include <cstddef>
#include <cstring>
#include <new>

#include "state_load.h"

namespace {

// The 17-byte unlock knock, written to the CRTC register-select port. A full
// match followed by one more byte unlocks; the sequence minus its last byte
// re-locks.
constexpr uint8_t kLockSeq[16] = {0x00, 0x00, 0xFF, 0x77, 0xB3, 0x51,
                                  0xA8, 0xD4, 0x62, 0x39, 0x9C, 0x46,
                                  0x2B, 0x15, 0x8A, 0xCD};
constexpr int kLockLen = 16;

struct asic_state {
  uint8_t plugged = 0;
  uint8_t locked = 1;   // the register page is hidden at cold boot
  uint8_t page_on = 0;  // RMR2 has mapped the register page into &4000-&7FFF
                        // (membank field == 3). The unlock knock only ENABLES
                        // RMR2; the page is not overlaid until an RMR2 write
                        // pages it in — and games page it back OUT (mapping a
                        // low-ROM bank / RAM there) to bulk-copy through &6xxx
                        // without scribbling the ASIC registers.
  int lockpos = 0;      // position in the knock FSM
  bool io_write_prev = false;  // previous cycle was an I/O write (edge)
  bool pgwr_prev = false;  // previous cycle was a register-page write (edge)
  uint8_t classic_pen =
      0;  // pen latched by the classic Gate Array palette port
          // — on a Plus those ink writes land in the ASIC's
          // own palette RAM (the ASIC *is* the Gate Array).

  uint8_t page[0x4000] = {0};  // the register page, raw read-back mirror

  // Decoded config block (&6800-&6805).
  uint8_t pri_line = 0, split_line = 0;
  uint16_t split_addr = 0;
  uint8_t hscroll = 0, vscroll = 0, extend_border = 0, int_vector = 1;

  // Decoded sprites (&4000-&4FFF pixels, &6000-&607F attributes).
  uint8_t sprite_px[16][16][16] = {};  // [id][x][y] -> 4-bit index (0 = clear)
  uint16_t sprite_x[16] = {0};         // 10-bit
  uint16_t sprite_y[16] = {0};         // 9-bit
  uint8_t sprite_mx[16] = {0};         // magnification 0/1/2/4
  uint8_t sprite_my[16] = {0};

  // Decoded 12-bit palette (&6400-&643F): 32 entries, 4 bits per component.
  // pal_set marks entries the Plus has programmed; unset entries fall back to
  // the classic ink colour in the video Device (asic_set_palette semantics).
  uint8_t pal_r[32] = {0}, pal_g[32] = {0}, pal_b[32] = {0};
  uint8_t pal_set[32] = {0};

  // DMA channel registers (&6C00-&6C0F). source/prescaler/enabled are the
  // programmed register view; the rest is the
  // sequencer's live per-channel state.
  uint16_t dma_source[3] = {0};
  uint8_t dma_prescaler[3] = {0};
  uint8_t dma_enabled[3] = {0};
  uint16_t dma_loop_addr[3] = {0};    // REPEAT/LOOP target
  uint16_t dma_loops[3] = {0};        // remaining loop iterations
  uint16_t dma_pause_ticks[3] = {0};  // PAUSE countdown (scanlines * prescaler)
  uint16_t dma_tick_cycles[3] = {0};  // prescaler sub-counter within a PAUSE
  uint8_t dma_int[3] = {0};           // channel raised an INT

  // DMA engine FSM (one burst per scanline).
  uint8_t dma_phase = 0;  // DmaPhase
  uint8_t dma_cur = 0;    // channel being serviced this burst
  uint8_t dma_lo = 0;     // latched low byte of the current instruction
  uint8_t dma_psg_r = 0;  // pending PSG register (LOAD)
  uint8_t dma_psg_v = 0;  // pending PSG value (LOAD)
  // Shared HSYNC history for the raster interrupt and the DMA sequencer.
  bool dma_hsync_prev = false;
  uint8_t dma_prev_hsw = 0;
  bool dma_fired_this_line = false;

  // Interrupts: the programmable raster interrupt fires as HSYNC
  // begins on frame scanline pri_line; the DMA INT flags and the IM2 vector
  // round it out. cpu.irq is wired-OR; the ASIC only ever asserts.
  // Retain the last frame line for readers of the old snapshot layout.
  // The raster comparison itself uses the HSYNC edge.
  uint16_t pri_prev_line = 0xFFFF;
  bool pri_pending = false;  // a raster/DMA interrupt is awaiting acknowledge
  // Write generation of the per-line video snapshot's inputs (sprite attrs,
  // palette incl. classic-ink snoops, scroll/config). The video
  // device skips its per-line re-snapshot while this is unchanged (a re-read
  // of unchanged registers is idempotent, so the skip is exact). Monotonic;
  // version-1 save blobs load as offsetof(asic_state, vid_gen) bytes,
  // version-2 blobs as offsetof(asic_state, dma_keep_status).
  uint32_t vid_gen = 1;
  // v3 (interrupt acknowledge per the ASIC documentation, as MAME/Arnold):
  // IVR (&6805) bit 0 - 1 = a DMA interrupt's status is NOT cleared by the
  // acknowledge (software clears it by writing 1 to its DCSR bit 6-4); it
  // powers up 1 (MAME: "bit 0 is always 1" at startup).
  uint8_t dma_keep_status = 1;
  // DCSR bit 7: "set if last interrupt acknowledge cycle was caused by a
  // raster interrupt" - LATCHED at the acknowledge, not the live request.
  uint8_t raster_acked = 0;
  // The acknowledge cycle spans several master ticks: serve it once, on its
  // first tick, and drive the same vector for the rest of the cycle.
  uint8_t ack_prev = 0;
  uint8_t ack_vector = 0xFF;
  // v4: the CPU's PSG register selection, snooped from the PPI writes (port A
  // = the number, port C = 11xxxxxx latches it), re-latched after each DMA
  // LOAD when g_dma_psg_restore is on (HW-34).
  uint8_t ppi_a = 0;
  uint8_t cpu_psg_reg = 0;
  // PPI port C bits 7-6 (the PSG's BDIR/BC1) as last written, whole-byte
  // (&F6xx) or one bit at a time (control word &F7xx, bit set/reset), so a
  // latch made either way is seen. Bit 4: port A is an input.
  uint8_t ppi_c_psg = 0;
  // v5: the master-clock phase (0..15) of the last palette / ink write, 0xFF
  // = unknown (a fast-path write); the renderer repaints the character on
  // screen at that moment from the matching pixel (HW-35).
  uint8_t pal_phase = 0xFF;
  bool pal_wr_prev = false;  // the palette write strobe's previous cycle (edge)

  // Session-local, never saved (the blob ends before them, kAsicSavedSize):
  // the CPU's writes to sprite pixel RAM so far, and the sprite the last one
  // wrote.  The renderer takes that sprite's pixels on screen while the write
  // lands as lost (asic_vid_sprite_write).
  uint32_t spr_wr_seq = 0;
  uint8_t spr_wr_id = 0;
};

// The saved part of asic_state: everything before the session-local tail.
constexpr size_t kAsicSavedSize = offsetof(asic_state, spr_wr_seq);

// The pixel offset of a palette write inside the character being shown: one
// master phase = one 768-wide pixel; calibrated so a Gate Array ink OUT lands
// 4 pixels in, as the AceDL emulator draws it and a GX4000 shows (HW-35).
constexpr int kPalPhaseToPixel = 3;

// asic.dma_psg_restore: after a DMA LOAD, latch the CPU's selected PSG
// register again (one more AY bus cycle).  On (1) by default - a GX4000
// keeps the CPU's selection while the DMA writes the PSG (HW-34: a
// keyboard read every few microseconds under a LOAD every line, no bad
// read); 0 restores the old behaviour (the LOAD's register stays latched).
bool g_dma_psg_restore = true;

constexpr uint8_t kPortAInput = 0x10;  // the control word's bit, kept in place

// PPI decode (A11 low; A9..A8 = the port): port A = 0, port C = 2, the
// control word = 3. BDIR = BC1 = 1 (port C bits 7-6) latches port A as the
// PSG register number; while they stay 1 the latch follows port A. The Plus's
// PPI keeps its latches over a mode set, and port A gives &FF as an input
// (Arnold V specs, "8255").
void snoop_psg_select(asic_state* a, uint16_t port, uint8_t val) {
  if (port & 0x0800) return;
  const unsigned sel = (port >> 8) & 3;
  if (sel == 0) {
    a->ppi_a = val;
  } else if (sel == 2) {
    a->ppi_c_psg = (a->ppi_c_psg & kPortAInput) | (val & 0xC0);
  } else if (sel == 3) {
    if (val & 0x80) {
      a->ppi_c_psg = (a->ppi_c_psg & 0xC0) | (val & kPortAInput);
    } else if (((val >> 1) & 7) >= 6) {  // bit set/reset of port C bit 6/7
      const uint8_t bit = static_cast<uint8_t>(1u << ((val >> 1) & 7));
      a->ppi_c_psg = (val & 1) ? (a->ppi_c_psg | bit)
                               : static_cast<uint8_t>(a->ppi_c_psg & ~bit);
    }
  }
  if ((a->ppi_c_psg & 0xC0) == 0xC0)
    a->cpu_psg_reg = (a->ppi_c_psg & kPortAInput) ? 0xFF : a->ppi_a;
}

// The DMA engine's cycle-by-cycle state. A burst, per active channel: a
// 4-cycle fetch of one 16-bit instruction, execute it, and (for LOAD) a claim
// of the AY bus and a 2-cycle PSG write over it. The DMA takes no time from
// the CPU: a GX4000 runs a timed loop at the same speed with the DMA playing
// or not, not a microsecond a line lost (a test cartridge), so the lists are
// read through the banked DMA port without using the CPU bus and
// BUSRQ is never raised.
enum DmaPhase : uint8_t {
  DMA_IDLE = 0,
  DMA_START,     // slot 1 was WAIT_BUSAK in older saved states
  DMA_FETCH0,    // the low byte's address
  DMA_FETCH0_W,  // memory is responding
  DMA_FETCH1,    // latch low, the high byte's address
  DMA_FETCH1_W,  // memory is responding
  DMA_EXEC,      // latch high, decode + execute
  DMA_PSG_SEL,   // AY bus: latch the register address (bdir & bc1)
  DMA_PSG_WR,    // AY bus: write the value (bdir & !bc1)
  DMA_ADVANCE,   // writeback, then the next channel or idle
  // Appended, not inserted: dma_phase is saved, so the values above keep the
  // numbers older save blobs hold.
  DMA_PSG_RESEL,  // AY bus: latch the CPU's register again (dma_psg_restore)
  DMA_PSG_CLAIM,  // claim the AY bus (Bus.ay_dma): the PPI yields next cycle
};

asic_state* self_of(void* self) { return static_cast<asic_state*>(self); }

// The register-select knock FSM — the golden master's asic_poke_lock_sequence
// verbatim (the two leading 0x00 in kLockSeq are matched after a non-zero
// primes the FSM, exactly as the hardware expects).
void feed_knock(asic_state* a, uint8_t val) {
  if (a->lockpos == 0) {
    if (val > 0) a->lockpos = 1;
    return;
  }
  if (a->lockpos < kLockLen) {
    if (val == kLockSeq[a->lockpos]) {
      a->lockpos++;
    } else {
      a->lockpos++;
      if (a->lockpos == kLockLen) a->locked = 1;  // matched all-but-last: lock
      a->lockpos = (val == 0) ? 2 : 1;
    }
    return;
  }
  // Full match already reached, and another byte arrived: unlock.
  a->locked = 0;
  a->lockpos = (val == 0) ? 0 : 1;
}

// Magnification field: 2 bits, 0/1/2 pass through, 3 means ×4.
uint8_t decode_mag(uint8_t val) {
  const uint8_t mag = val & 0x03;
  return mag == 3 ? 4 : mag;
}

uint8_t encode_mag(uint8_t mag) { return mag == 4 ? 3 : mag; }

// &4000-&4FFF: 16 sprites, 16×16 pixels, 4-bit palette index (0 transparent).
// addr = 010S SSSS YYYY XXXX — id in bits 8-11, y in 4-7, x in 0-3.
void decode_sprite_pixel(asic_state* a, uint16_t addr, uint8_t val) {
  const int id = (addr & 0x0F00) >> 8;
  const int y = (addr & 0x00F0) >> 4;
  const int x = addr & 0x000F;
  a->sprite_px[id][x][y] = val & 0x0F;
}

// &6000-&607F: sprite attributes, 8 bytes each. type 0/1 = X lo/hi (10-bit),
// 2/3 = Y lo/hi (9-bit), 4 = per-axis magnification, 5-7 = the same register
// again (address bits 1-0 are not decoded there).
void decode_sprite_attr(asic_state* a, uint16_t addr, uint8_t val) {
  const int id = (addr - 0x6000) >> 3;
  if (id >= 16) return;
  switch (addr & 0x07) {
    case 0:
      a->sprite_x[id] = static_cast<uint16_t>((a->sprite_x[id] & 0xFF00) | val);
      break;
    case 1:
      a->sprite_x[id] = static_cast<uint16_t>((a->sprite_x[id] & 0x00FF) |
                                              ((val & 0x03) << 8));
      break;
    case 2:
      a->sprite_y[id] = static_cast<uint16_t>((a->sprite_y[id] & 0xFF00) | val);
      break;
    case 3:
      a->sprite_y[id] = static_cast<uint16_t>((a->sprite_y[id] & 0x00FF) |
                                              ((val & 0x01) << 8));
      break;
    case 4:
    case 5:
    case 6:
    case 7:
      a->sprite_mx[id] = decode_mag(val >> 2);
      a->sprite_my[id] = decode_mag(val);
      break;
    default:
      break;
  }
}

// &6400-&643F: 32 palette entries, 2 bytes each. Even byte = RRRR_BBBB, odd
// byte = 0000_GGGG.
void decode_palette(asic_state* a, uint16_t addr, uint8_t val) {
  const int idx = (addr & 0x3F) >> 1;
  if (addr & 1) {
    a->pal_g[idx] = val & 0x0F;
  } else {
    a->pal_r[idx] = (val & 0xF0) >> 4;
    a->pal_b[idx] = val & 0x0F;
  }
  a->pal_set[idx] = 1;
}

// The 32 classic CPC hardware colours as the ASIC's own 4-bit-per-channel
// palette entries. The ASIC draws the CPC's half level as 6, not 7 or 8
// (CPCWiki "Gate Array", the ASIC colour column: &44 = #006, &40 = #666), so a
// Plus shows these colours darker than video.cpp's kPalette does.
constexpr uint8_t kClassic4[32][3] = {
    {6, 6, 6},  {6, 6, 6},   {0, 15, 6}, {15, 15, 6}, {0, 0, 6},   {15, 0, 6},
    {0, 6, 6},  {15, 6, 6},  {15, 0, 6}, {15, 15, 6}, {15, 15, 0}, {15, 15, 15},
    {15, 0, 0}, {15, 0, 15}, {15, 6, 0}, {15, 6, 15}, {0, 0, 6},   {0, 15, 6},
    {0, 15, 0}, {0, 15, 15}, {0, 0, 0},  {0, 0, 15},  {0, 6, 0},   {0, 6, 15},
    {6, 0, 6},  {6, 15, 6},  {6, 15, 0}, {6, 15, 15}, {6, 0, 0},   {6, 0, 15},
    {6, 6, 0},  {6, 6, 15},
};

// Snoop the classic Gate Array palette port (I/O A15=0/A14=1). On a Plus the
// ASIC contains the Gate Array: a classic ink write lands in the SAME palette
// RAM the &6400 12-bit writes do — one store, last-writer-wins, independent of
// the register-page lock (the lock only hides the page from the CPU). Games mix
// both paths (Burnin' Rubber fades out via &6400 then repaints via classic
// inks); keeping two gated stores leaves the repaint invisible — black screen.
void snoop_classic_palette(asic_state* a, uint16_t addr, uint8_t data) {
  if ((addr & 0xC000) != 0x4000) return;  // Gate Array port select
  switch (data >> 6) {
    case 0:  // pen select: 0..15, or the border (bit 4)
      a->classic_pen = (data & 0x10) ? 16 : (data & 0x0F);
      break;
    case 1: {  // set ink → translate the classic colour into this palette entry
      a->vid_gen++;
      const uint8_t hw = data & 0x1F;
      a->pal_r[a->classic_pen] = kClassic4[hw][0];
      a->pal_g[a->classic_pen] = kClassic4[hw][1];
      a->pal_b[a->classic_pen] = kClassic4[hw][2];
      a->pal_set[a->classic_pen] = 1;
      // &6400-&643F read the colour shown, whichever port wrote it.
      uint8_t* reg = &a->page[0x2400 + (a->classic_pen * 2)];
      reg[0] = static_cast<uint8_t>((kClassic4[hw][0] << 4) | kClassic4[hw][2]);
      reg[1] = kClassic4[hw][1];
      break;
    }
    default:
      break;  // mode / ROM / RAM selects don't touch the palette
  }
}

// Writing 1 to bit 4 of the mode and ROM enable register discards a raster
// interrupt that is waiting, the programmable one as well (Arnold V spec).
// Unlocked, bit 5 makes the byte RMR2, where bit 4 means something else.
void snoop_int_reset(asic_state* a, uint16_t addr, uint8_t data) {
  if ((addr & 0xC000) != 0x4000 || (data >> 6) != 2) return;
  if ((data & 0x10) && (a->locked || !(data & 0x20))) a->pri_pending = false;
}

// DCSR (&6C0F) as a CPU read sees it: bits 2-0 the channel enables, 6-4 the
// channels' interrupt status (bit 6 = channel 0), bit 7 latched at the last
// interrupt acknowledge (raster_acked). One composer for every path.
uint8_t dcsr_compose(const asic_state* a) {
  uint8_t dcsr = a->raster_acked ? 0x80 : 0;
  for (int i = 0; i < 3; ++i) {
    if (a->dma_enabled[i]) dcsr |= static_cast<uint8_t>(0x1 << i);
    if (a->dma_int[i]) dcsr |= static_cast<uint8_t>(0x40 >> i);
  }
  return dcsr;
}

// The interrupt-acknowledge cycle (ASIC documentation; MAME's
// amstrad_cpu_acknowledge_int): the vector names the highest-priority source
// - raster (6) > DMA ch2 (0) > ch1 (2) > ch0 (4) - and ONLY that source is
// served: a raster is cleared and latches DCSR bit 7; a DMA source resets bit
// 7 and is cleared only while IVR bit 0 is 0 (otherwise its status, and the
// request, stay until software writes 1 to its DCSR bit).  Other pending
// sources keep requesting.  Real hardware has the "Plus Vectored Interrupt
// Bug" (a raster ack occasionally drives 4 instead of 6); we implement the
// intended behaviour, not the bug.  Returns the vector, 0xFF if nothing was
// pending (the bus floats).
uint8_t asic_ack(asic_state* a) {
  uint8_t vector = 0xFF;
  if (a->pri_pending) {
    vector = static_cast<uint8_t>(a->int_vector | 6);
    a->pri_pending = false;
    a->raster_acked = 1;
  } else {
    for (int c = 2; c >= 0; --c) {
      if (!a->dma_int[c]) continue;
      vector = static_cast<uint8_t>(a->int_vector | ((2 - c) * 2));
      a->raster_acked = 0;
      if (!a->dma_keep_status) a->dma_int[c] = 0;
      break;
    }
  }
  a->page[0x2C0F] = dcsr_compose(a);
  return vector;
}

// &6800-&6805: the raster/split/scroll/vector config block.
void decode_config(asic_state* a, uint16_t addr, uint8_t val) {
  switch (addr) {
    case 0x6800:
      a->pri_line = val;
      break;
    case 0x6801:
      a->split_line = val;
      break;
    case 0x6802:
      a->split_addr =
          static_cast<uint16_t>((a->split_addr & 0x00FF) | (val << 8));
      break;
    case 0x6803:
      a->split_addr = static_cast<uint16_t>((a->split_addr & 0x3F00) | val);
      break;
    case 0x6804:
      a->hscroll = val & 0x0F;
      a->vscroll = (val >> 4) & 0x07;
      a->extend_border = (val >> 7) & 1;
      break;
    case 0x6805:
      a->int_vector = val & 0xF8;
      a->dma_keep_status = val & 1;
      break;
    default:
      break;
  }
}

// &6C00-&6C0F: DMA. &6C0F is the control/status register (per-channel enable);
// &6C00+4c holds channel c's source (word-aligned) lo/hi + prescaler.
void decode_dma(asic_state* a, uint16_t addr, uint8_t val) {
  if (addr == 0x6C0F) {
    for (int c = 0; c < 3; ++c) {
      a->dma_enabled[c] = (val >> c) & 1;
      if (val & (0x40 >> c)) a->dma_int[c] = 0;  // write 1: clear its INT
    }
    // decode_write mirrored the raw byte; the register reads as composed
    a->page[0x2C0F] = dcsr_compose(a);
    return;
  }
  const int c = (addr & 0x0C) >> 2;
  if (c >= 3) return;
  switch (addr & 0x03) {
    case 0:  // low byte, word-aligned (bit 0 ignored)
      a->dma_source[c] =
          static_cast<uint16_t>((a->dma_source[c] & 0xFF00) | (val & 0xFE));
      break;
    case 1:  // high byte
      a->dma_source[c] =
          static_cast<uint16_t>((a->dma_source[c] & 0x00FF) | (val << 8));
      break;
    case 2:
      a->dma_prescaler[c] = val;
      break;
    default:
      break;
  }
}

// A register-page write: mirror the raw byte for read-back, then dispatch to
// the region decoder. `addr` is the raw &4000-&7FFF address.
void decode_write(asic_state* a, uint16_t addr, uint8_t val) {
  // Sprite pixel RAM keeps 4 bits a byte: a GX4000 reads back val & 0x0F,
  // the upper nibble as 0 (test/hw/carts/sprram_readback).
  const bool sprite_px = addr >= 0x4000 && addr < 0x5000;
  a->page[addr & 0x3FFF] = sprite_px ? static_cast<uint8_t>(val & 0x0F) : val;
  if (sprite_px) {
    decode_sprite_pixel(a, addr, val);  // pixels are read live, not snapshot
    a->spr_wr_seq++;
    a->spr_wr_id = static_cast<uint8_t>((addr & 0x0F00) >> 8);
  } else if (addr >= 0x6000 && addr < 0x6080) {
    a->vid_gen++;
    decode_sprite_attr(a, addr, val);
  } else if (addr >= 0x6400 && addr < 0x6440) {
    a->vid_gen++;
    decode_palette(a, addr, val);
  } else if (addr >= 0x6800 && addr < 0x6806) {
    a->vid_gen++;
    decode_config(a, addr, val);
  } else if (addr >= 0x6C00 && addr <= 0x6C0F) {
    decode_dma(a, addr, val);  // DMA state is not a snapshot input
  }
}

// What the CPU reads from the register page. page[] keeps the bytes as written
// (the snapshot and the debugger want those); a GX4000 gives back (a photo).
// Where nothing is mapped or a register cannot be read, nothing drives the bus:
// the last byte of the reading instruction is still on it (Arnold V specs). The
// Device does not know that byte and gives 0.
uint8_t page_read(const asic_state* a, uint16_t addr) {
  const uint16_t offset = addr & 0x3FFF;
  const uint8_t raw = a->page[offset];
  if (addr >= 0x6000 && addr < 0x6080) {  // a sprite: X, Y, and the same again
    const uint8_t pos = a->page[offset & ~4];
    if ((addr & 3) == 1) return pos & 0x03;          // X, bits 8-9
    if ((addr & 3) == 3) return pos & 1 ? 0xFF : 0;  // Y, bit 8 extended
    return pos;
  }
  if (addr >= 0x6400 && addr < 0x6440)
    return addr & 1 ? raw & 0x0F : raw;  // green alone, or red and blue
  // the analogue inputs with nothing connected
  if (addr >= 0x6808 && addr < 0x6810)
    return addr == 0x680D || addr == 0x680F ? 0x00 : 0x3F;
  // the DMA's block is the status register all over
  if (addr >= 0x6C00 && addr < 0x6C10) return a->page[0x2C0F];
  return addr < 0x5000 ? raw : 0;  // sprite pixels, or nothing there
}

// Execute one decoded 16-bit sequencer instruction on channel `c`. Returns true
// if a PSG LOAD is pending (dma_psg_r/dma_psg_v set). Opcode = bits 12-14; the
// non-LOAD sub-ops (PAUSE/REPEAT and LOOP/INT/STOP) are OR-combinable.
bool dma_exec(asic_state* a, int c, uint16_t instr) {
  const int opcode = (instr & 0x7000) >> 12;
  if (opcode == 0) {  // LOAD R, DD → write DD to PSG register R
    a->dma_psg_r = static_cast<uint8_t>((instr & 0x0F00) >> 8);
    a->dma_psg_v = static_cast<uint8_t>(instr & 0x00FF);
    return true;
  }
  if (opcode & 0x1) {  // PAUSE N (× prescaler+1 scanlines)
    a->dma_pause_ticks[c] = instr & 0x0FFF;
    a->dma_tick_cycles[c] = 0;
  }
  if (opcode & 0x2) {  // REPEAT NNN — remember the NEXT instruction as the loop
    a->dma_loops[c] = instr & 0x0FFF;  // target: the source is already advanced
    a->dma_loop_addr[c] = a->dma_source[c];  // past this REPEAT (DMA_EXEC).
  }
  if (opcode & 0x4) {
    // LOOP: count down, and jump back unless that was the last pass - so the
    // block runs NNN times, not NNN+1: a GX4000 draws 9 stripes for REPEAT 9
    // (a video; the AceDL emulator agrees).
    if ((instr & 0x0001) && a->dma_loops[c] > 0 && --a->dma_loops[c] > 0)
      a->dma_source[c] = a->dma_loop_addr[c];
    if (instr & 0x0010) a->dma_int[c] = 1;      // INT: raise the channel flag
    if (instr & 0x0020) a->dma_enabled[c] = 0;  // STOP
  }
  return false;
}

// Mirror a channel's advanced source address + the composite DCSR back into the
// register page, so a CPU read of &6C00-&6C0F sees the live values.
// Offsets are within the &4000 page (&6C00 → 0x2C00).
void dma_writeback(asic_state* a, int c) {
  const int base = 0x2C00 + (c << 2);
  a->page[base] = static_cast<uint8_t>(a->dma_source[c] & 0xFF);
  a->page[base + 1] = static_cast<uint8_t>((a->dma_source[c] >> 8) & 0xFF);
  a->page[0x2C0F] = dcsr_compose(a);
}

// Advance dma_cur to the next channel that needs a fetch this burst (enabled
// and not paused). Returns false when the burst is done.
bool dma_seek(asic_state* a) {
  while (a->dma_cur < 3) {
    if (a->dma_enabled[a->dma_cur] && a->dma_pause_ticks[a->dma_cur] == 0)
      return true;
    a->dma_cur++;
  }
  return false;
}

// The DMA sound engine. Runs regardless of the register-page lock (the lock
// only hides the page from the CPU, not the sequencer), and beside the CPU:
// it never takes the CPU's bus.
void dma_service(asic_state* a, const Bus* in, Bus* out) {
  const bool hsync = in->vid.hsync;
  const bool hsync_rise = hsync && !a->dma_hsync_prev;
  a->dma_hsync_prev = hsync;
  if (hsync_rise) a->dma_fired_this_line = false;
  // Track hsw continuously (also mid-burst): the CRTC freezes the
  // counter at its final value when HSYNC ends — an HSYNC width of 3 parks
  // hsw at 3 for the rest of the line — so only the 2->3 EDGE is a once-
  // per-line event; a level check would re-fire DMA on every char clock.
  bool hsw3_edge = false;
  if (in->clk.crtc) {
    hsw3_edge = in->vid.hsw == 3 && a->dma_prev_hsw != 3;
    a->dma_prev_hsw = in->vid.hsw;
  }

  if (a->dma_phase == DMA_IDLE) {
    // The DMA's turn comes three characters into HSYNC. Unit tests with no
    // CRTC on the board have no character clock: the rise starts it there.
    const bool trigger = in->clk.crtc ? hsw3_edge : hsync_rise;
    if (!trigger || a->dma_fired_this_line) return;
    a->dma_fired_this_line = true;
    // Once per scanline: paused channels count down (no bus needed); if any
    // channel is ready to fetch, start a bus burst for it.
    bool need_bus = false;
    for (int c = 0; c < 3; ++c) {
      if (!a->dma_enabled[c]) continue;
      if (a->dma_pause_ticks[c] > 0) {  // PAUSE ongoing
        if (a->dma_tick_cycles[c] < a->dma_prescaler[c]) {
          a->dma_tick_cycles[c]++;
        } else {
          a->dma_tick_cycles[c] = 0;
          a->dma_pause_ticks[c]--;
          // The line the pause runs out on fetches the next instruction
          // (a GX4000: LOAD + PAUSE 37 + INT = 39 lines, HW-32).
          if (a->dma_pause_ticks[c] == 0) need_bus = true;
        }
      } else {
        need_bus = true;
      }
    }
    if (!need_bus) return;
    a->dma_cur = 0;
    a->dma_phase = DMA_START;
  }

  if (a->dma_phase == DMA_START) {  // the burst's first cycle
    a->dma_phase = dma_seek(a) ? DMA_FETCH0 : DMA_IDLE;
    return;
  }

  const uint16_t src = a->dma_source[a->dma_cur];
  switch (a->dma_phase) {
    case DMA_FETCH0:
      out->dma.addr = src;
      out->dma.fetch = true;
      a->dma_phase = DMA_FETCH0_W;
      break;
    case DMA_FETCH0_W:
      a->dma_phase = DMA_FETCH1;
      break;
    case DMA_FETCH1:
      a->dma_lo = in->dma.data;
      out->dma.addr = static_cast<uint16_t>(src + 1);
      out->dma.fetch = true;
      a->dma_phase = DMA_FETCH1_W;
      break;
    case DMA_FETCH1_W:
      a->dma_phase = DMA_EXEC;
      break;
    case DMA_EXEC: {
      const uint16_t instr =
          static_cast<uint16_t>(a->dma_lo | (in->dma.data << 8));
      a->dma_source[a->dma_cur] =
          static_cast<uint16_t>(a->dma_source[a->dma_cur] + 2);
      const bool load = dma_exec(a, a->dma_cur, instr);
      dma_writeback(a, a->dma_cur);
      a->dma_phase = load ? DMA_PSG_CLAIM : DMA_ADVANCE;
      break;
    }
    case DMA_PSG_CLAIM:
      // Not while the CPU is in an I/O cycle on the PPI (A11 low): taking the
      // AY bus then would hand a CPU read of the AY the DMA's register (a
      // joypad read as every button down).
      if (in->cpu.iorq && !in->cpu.m1 && !(in->cpu.addr & 0x0800)) break;
      out->ay_dma = true;
      a->dma_phase = DMA_PSG_SEL;
      break;
    case DMA_PSG_SEL:  // AY bus: latch the register address (the PPI yields)
      out->ay_dma = true;
      out->dma.ay_drive = true;
      out->ay.bdir = true;
      out->ay.bc1 = true;
      out->ay.da = a->dma_psg_r;
      a->dma_phase = DMA_PSG_WR;
      break;
    case DMA_PSG_WR:  // AY bus: write the value
      out->ay_dma = g_dma_psg_restore;
      out->dma.ay_drive = true;
      out->ay.bdir = true;
      out->ay.bc1 = false;
      out->ay.da = a->dma_psg_v;
      a->dma_phase = g_dma_psg_restore ? DMA_PSG_RESEL : DMA_ADVANCE;
      break;
    case DMA_PSG_RESEL:  // AY bus: the CPU's selection back
      out->dma.ay_drive = true;
      out->ay.bdir = true;
      out->ay.bc1 = true;
      out->ay.da = a->cpu_psg_reg;
      a->dma_phase = DMA_ADVANCE;
      break;
    case DMA_ADVANCE:
      a->dma_cur++;
      a->dma_phase = dma_seek(a) ? DMA_FETCH0 : DMA_IDLE;
      break;
    default:
      break;
  }
}

// Interrupts. The programmable raster interrupt fires as HSYNC begins on the
// programmed line (VidBus.raster), not at the line's start: on a GX4000 a
// handler's palette write lands ~47 µs later than the line start would give
// (test/hw/carts/raster_phase). Beside it, the DMA INT flags. On the CPU's
// interrupt-acknowledge cycle (m1+iorq) the ASIC drives the IM2 vector on the
// data bus and clears its sources. Runs every cycle, independent of the
// register-page lock and the DMA.
void asic_irq(asic_state* a, const Bus* in, Bus* out) {
  a->pri_prev_line = in->vid.frame_line;
  // Compare before dma_service records this cycle's HSYNC level.
  if (in->vid.hsync && !a->dma_hsync_prev && in->vid.raster)
    a->pri_pending = true;

  bool dma_int = false;
  for (unsigned char const c : a->dma_int)
    if (c) dma_int = true;

  if (in->cpu.m1 && in->cpu.iorq) {  // interrupt acknowledge
    if (!a->ack_prev) {              // one acknowledge per cycle (edge)
      a->ack_vector = asic_ack(a);
      a->ack_prev = 1;
    }
    if (a->ack_vector != 0xFF) out->cpu.data = a->ack_vector;  // IM2 vector
    return;
  }
  a->ack_prev = 0;

  if (a->pri_pending || dma_int) out->cpu.irq = true;  // wired-OR assert
}

void asic_tick(void* self, const Bus* __restrict in, Bus* __restrict out) {
  asic_state* a = self_of(self);
  if (!a->plugged) return;

  // Two writes that count once, on the strobe's first cycle: the unlock knock
  // (the CRTC register-select decode: A14 low, A9..A8 = 0) and the interrupt
  // reset, which must not reach a raster interrupt that comes after it while
  // the strobe is still held.
  const bool io_write = in->cpu.iorq && !in->cpu.m1 && in->cpu.wr;
  if (io_write && !a->io_write_prev) {
    if (!(in->cpu.addr & 0x4000) && ((in->cpu.addr >> 8) & 3) == 0)
      feed_knock(a, in->cpu.data);
    snoop_int_reset(a, in->cpu.addr, in->cpu.data);
  }
  a->io_write_prev = io_write;

  // Classic Gate Array ink writes share the ASIC's one palette RAM — always
  // live, lock or no lock (see snoop_classic_palette).
  if (in->cpu.iorq && in->cpu.wr) {
    snoop_classic_palette(a, in->cpu.addr, in->cpu.data);
    if (!in->cpu.m1) snoop_psg_select(a, in->cpu.addr, in->cpu.data);
  }
  {  // a palette write's phase, at the strobe's first cycle: a Gate Array ink
     // write (OUT, data 01xxxxxx) or a page write to &6400-&643F
    const bool ink = in->cpu.iorq && in->cpu.wr && !in->cpu.m1 &&
                     (in->cpu.addr & 0xC000) == 0x4000 &&
                     (in->cpu.data >> 6) == 1;
    const bool pal = in->cpu.mreq && in->cpu.wr && a->page_on &&
                     in->cpu.addr >= 0x6400 && in->cpu.addr < 0x6440;
    const bool w = ink || pal;
    if (w && !a->pal_wr_prev) a->pal_phase = in->clk.phase & 15;
    a->pal_wr_prev = w;
  }

  // RMR2 (6128+ secondary ROM/register-page map): a Gate-Array fn-2 write
  // (A15=0, A14=1, data 10xxxxxx) with bit5 set, honoured only while unlocked.
  // Its membank field (bits 4-3) selects what sits at &4000-&7FFF: value 3 maps
  // the ASIC register page in (page_on), any other value maps a low-ROM bank /
  // RAM there instead (page off). The knock alone must NOT overlay the page —
  // the CPU still has to page it in — else a game's bulk copy through &6xxx
  // while the page is OFF would scribble the ASIC registers (enabling DMA,
  // derailing).
  if (!a->locked && in->cpu.iorq && in->cpu.wr &&
      (in->cpu.addr & 0xC000) == 0x4000 && (in->cpu.data >> 6) == 2 &&
      (in->cpu.data & 0x20))
    a->page_on = (((in->cpu.data >> 3) & 3) == 3) ? 1 : 0;

  // Raster/DMA interrupts + the IM2 vector — independent of the lock and the
  // DMA burst (an ack can land any cycle; the two use disjoint bus lines).
  asic_irq(a, in, out);

  // The DMA sound engine runs whether or not the page is locked, beside the
  // CPU (it never takes the CPU's bus).
  dma_service(a, in, out);

  // The register page is visible while RMR2 has it paged in (page_on). The lock
  // only guards RMR2: a page left in when the ASIC is locked again stays
  // visible, and cannot be paged out until the next unlock (Arnold V spec).
  if (!a->page_on) return;

  // The register page overlays RAM at &4000-&7FFF: reads answer
  // from page[] under /RAMDIS; writes land in the ASIC (and the memory Device's
  // one-tick latch vetoes the internal RAM write, memory-device.md §4b).
  const bool in_page = in->cpu.addr >= 0x4000 && in->cpu.addr < 0x8000;
  if (in->cpu.mreq && in->cpu.rd && !in->cpu.rfsh && in_page) {
    out->cpu.ramdis = true;
    out->cpu.data = page_read(a, in->cpu.addr);
  }
  const bool pgwr = in->cpu.mreq && in->cpu.wr && in_page;
  if (pgwr) out->cpu.ramdis = true;  // veto the internal RAM write
  if (pgwr && !a->pgwr_prev) decode_write(a, in->cpu.addr, in->cpu.data);
  a->pgwr_prev = pgwr;
}

void asic_dev_reset(void* self) {
  asic_state* a = self_of(self);
  // A cold boot re-locks the ASIC. The registers the Arnold V spec gives a
  // power-on reset go back to 0 below; the rest (sprite pixels and positions,
  // palette, split address) are undefined there, and keep what they held.
  a->locked = 1;
  a->page_on = 0;  // the register page is not mapped until RMR2 pages it in
  a->lockpos = 0;
  a->io_write_prev = false;
  a->pgwr_prev = false;
  // The DMA engine returns to idle and every channel stops: the reset clears
  // the channel enables, their interrupt status and any PAUSE in progress
  // (MAME machine_reset: dma_status = 0), so a DMA interrupt pending at reset
  // cannot outlive it - with IVR bit 0 back at 1 the acknowledge would not
  // clear it, and the firmware would sit in an endless interrupt. The channel
  // address and prescaler registers persist (soldered-in, like the register
  // page) - a project choice; MAME zeroes them too. They only matter once
  // software enables a channel again.
  a->dma_phase = DMA_IDLE;
  for (int c = 0; c < 3; ++c) {
    a->dma_enabled[c] = 0;
    a->dma_int[c] = 0;
    a->dma_pause_ticks[c] = 0;
    a->dma_tick_cycles[c] = 0;
  }
  a->dma_hsync_prev = false;
  a->pri_prev_line = 0xFFFF;
  a->pri_pending = false;
  a->raster_acked = 0;
  a->ack_prev = 0;
  a->ack_vector = 0xFF;
  a->dma_keep_status = 1;      // IVR bit 0 powers up 1 (MAME machine_reset)
  a->ppi_c_psg = kPortAInput;  // the PPI's reset: port C is 0, A an input
  // The raster interrupt line, split line, soft scroll and sprite
  // magnifications. Left set, a program's raster line would hold the firmware
  // to one interrupt a frame after the reset instead of six.
  for (uint16_t const addr : {0x6800, 0x6801, 0x6804}) decode_write(a, addr, 0);
  for (uint16_t id = 0; id < 16; ++id)
    decode_write(a, static_cast<uint16_t>(0x6004 + (id * 8)), 0);
  a->page[0x2C0F] = dcsr_compose(a);  // DCSR reads 0: no channel, no INT
}

size_t asic_dev_state_size(const void* /*unused*/) {
  return kAsicSavedSize + 1;
}
void asic_save(const void* self, void* buf) {
  uint8_t* b = static_cast<uint8_t*>(buf);
  // v5 appends the palette write phase, v4 the PSG selection snoop, v3 the
  // acknowledge state.
  b[0] = 5;
  std::memcpy(b + 1, self, kAsicSavedSize);
  // vid_gen is a session-local cache key, not machine state: zero it in the
  // blob so saves stay canonical (byte-identical for identical hardware
  // state); every load re-keys it below.
  std::memset(b + 1 + offsetof(asic_state, vid_gen), 0, sizeof(uint32_t));
}
void asic_load(void* self, const void* buf) {
  asic_state* a = self_of(self);
  const uint32_t live_gen = a->vid_gen;
  const uint8_t* b = static_cast<const uint8_t*>(buf);
  if (b[0] == 5) {
    std::memcpy(self, b + 1, kAsicSavedSize);
  } else if (b[0] == 4) {
    std::memcpy(self, b + 1, offsetof(asic_state, pal_phase));
  } else if (b[0] >= 1 && b[0] <= 3) {
    if (b[0] == 3) {
      std::memcpy(self, b + 1, offsetof(asic_state, ppi_a));
    } else if (b[0] == 2) {
      std::memcpy(self, b + 1, offsetof(asic_state, dma_keep_status));
    } else {
      // v1 predates vid_gen — its blob holds exactly the bytes before it.
      std::memcpy(self, b + 1, offsetof(asic_state, vid_gen));
    }
    if (b[0] < 3) {
      // v1/v2 predate the acknowledge state. IVR bit 0 is in the blob all
      // the same: decode_write mirrors the raw IVR byte at &6805. Nothing is
      // mid-acknowledge between frames, and DCSR (bit 7 was the live raster
      // request then) is recomposed the way it reads now.
      a->dma_keep_status = a->page[0x2805] & 1;
      a->raster_acked = 0;
      a->ack_prev = 0;
      a->ack_vector = 0xFF;
      a->page[0x2C0F] = dcsr_compose(a);
    }
    // v1-v3 predate the PSG selection snoop: set it to its power-up values,
    // not whatever the live machine held.
    a->ppi_a = 0;
    a->cpu_psg_reg = 0;
    a->ppi_c_psg = 0;
  }
  if (b[0] >= 1 && b[0] <= 4) {
    // v1-v4 predate the palette write phase: unknown (no sub-cell repaint).
    a->pal_phase = 0xFF;
    a->pal_wr_prev = false;
  }
  // The blob can come from a file (the .SNA KCDV chunk): keep every field
  // used as an index inside its array.
  if (a->lockpos < 0 || a->lockpos > kLockLen) a->lockpos = 0;
  if (a->dma_phase > DMA_PSG_CLAIM) a->dma_phase = DMA_IDLE;
  if (a->dma_cur > 3) a->dma_cur = 0;
  if (a->dma_cur == 3 && a->dma_phase > DMA_START)
    a->dma_phase = DMA_IDLE;  // phases after DMA_START index dma_cur
  if (a->classic_pen > 16) a->classic_pen = 0;
  // Older saves kept whole bytes in the CPU-visible sprite RAM mirror.
  // Match a register write here and when video latches the next line.
  for (int i = 0; i < 0x1000; ++i) a->page[i] &= 0x0F;
  a->hscroll &= 0x0F;
  // Sprite pixels are 4-bit palette indices (16 + pixel) and magnifications
  // are 0/1/2/4, exactly as the register-page writes decode them.
  for (auto& sprite : a->sprite_px)
    for (auto& column : sprite)
      for (uint8_t& px : column) px &= 0x0F;
  for (int i = 0; i < 16; ++i) {
    if (a->sprite_mx[i] != 4) a->sprite_mx[i] = decode_mag(a->sprite_mx[i]);
    if (a->sprite_my[i] != 4) a->sprite_my[i] = decode_mag(a->sprite_my[i]);
  }
  a->dma_psg_r &= 0x0F;
  hw_load::norm_bool(a->io_write_prev);
  hw_load::norm_bool(a->pgwr_prev);
  hw_load::norm_bool(a->dma_hsync_prev);
  hw_load::norm_bool(a->dma_fired_this_line);
  hw_load::norm_bool(a->pri_pending);
  hw_load::norm_bool(a->pal_wr_prev);
  // Any load moves the snapshot inputs out from under a cached generation —
  // re-key past every generation this process has seen.
  a->vid_gen = live_gen + 1;
}

}  // namespace

extern "C" {

size_t asic_state_size(void) { return sizeof(asic_state); }

void asic_set_dma_psg_restore(int on) { g_dma_psg_restore = on != 0; }

// The SNA v3 "CPC+" chunk (0x8F8 bytes; the cpcwiki / cpctech SNA layout as
// libretro-cap32 implements it): 0x000 sprite pixels (two per byte, the high
// nibble the even column, 128 bytes per sprite, row-major), 0x800 sprite
// attributes (8 per sprite: X, Y little-endian, magnification), 0x880 the
// palette (&6400-&643F), 0x8C0-0x8C5 &6800-&6805 (raster interrupt line,
// split line, split address high / low, soft scroll, interrupt vector),
// 0x8C8 the analogue inputs, 0x8D0 the DMA channels (address LE, prescaler),
// 0x8DF DCSR, 0x8E0 per channel [loop count, loop address (the instruction
// after the REPEAT), pause count, prescaler count], 0x8F5 RMR2 (filled by the
// caller, who repeats it at 0x8C6, where WinAPE has it), 0x8F6 1 = unlocked,
// 0x8F7 the unlock sequence position (0: idle).
void asic_plus_chunk_save(const Device* dev, uint8_t* p) {
  const asic_state* a = static_cast<const asic_state*>(dev->self);
  std::memset(p, 0, ASIC_PLUS_CHUNK_SIZE);
  for (int i = 0; i < 2048; i++) {
    const int id = i >> 7, y = (i >> 3) & 15, x = (i & 7) * 2;
    p[i] = static_cast<uint8_t>(((a->sprite_px[id][x][y] & 15) << 4) |
                                (a->sprite_px[id][x + 1][y] & 15));
  }
  for (int i = 0; i < 16; i++) {
    uint8_t* s = p + 0x800 + (i * 8);
    s[0] = static_cast<uint8_t>(a->sprite_x[i]);
    s[1] = static_cast<uint8_t>(a->sprite_x[i] >> 8);
    s[2] = static_cast<uint8_t>(a->sprite_y[i]);
    s[3] = static_cast<uint8_t>(a->sprite_y[i] >> 8);
    // Bytes 4-7 all set the zoom. The raw page retains individual writes.
    s[4] = static_cast<uint8_t>((encode_mag(a->sprite_mx[i]) << 2) |
                                encode_mag(a->sprite_my[i]));
  }
  for (int n = 0; n < 32; n++) {
    p[0x880 + (n * 2)] = static_cast<uint8_t>((a->pal_r[n] << 4) | a->pal_b[n]);
    p[0x881 + (n * 2)] = a->pal_g[n];
  }
  p[0x8C0] = a->pri_line;
  p[0x8C1] = a->split_line;
  p[0x8C2] = static_cast<uint8_t>(a->split_addr >> 8);
  p[0x8C3] = static_cast<uint8_t>(a->split_addr);
  p[0x8C4] = static_cast<uint8_t>(a->hscroll | (a->vscroll << 4) |
                                  (a->extend_border ? 0x80 : 0));
  p[0x8C5] = a->page[0x2805];
  for (int c = 0; c < 8; c++)  // no analogue device: the idle readings
    p[0x8C8 + c] = (c == 5 || c == 7) ? 0 : 0x3F;
  for (int c = 0; c < 3; c++) {
    uint8_t* s = p + 0x8D0 + (c * 4);
    uint8_t* in = p + 0x8E0 + (c * 7);
    s[0] = static_cast<uint8_t>(a->dma_source[c]);
    s[1] = static_cast<uint8_t>(a->dma_source[c] >> 8);
    s[2] = a->dma_prescaler[c];
    in[0] = static_cast<uint8_t>(a->dma_loops[c]);
    in[1] = static_cast<uint8_t>(a->dma_loops[c] >> 8);
    in[2] = static_cast<uint8_t>(a->dma_loop_addr[c]);
    in[3] = static_cast<uint8_t>(a->dma_loop_addr[c] >> 8);
    in[4] = static_cast<uint8_t>(a->dma_pause_ticks[c]);
    in[5] = static_cast<uint8_t>(a->dma_pause_ticks[c] >> 8);
    in[6] = static_cast<uint8_t>(a->dma_tick_cycles[c]);
  }
  p[0x8DF] = dcsr_compose(a);
  p[ASIC_PLUS_CHUNK_UNLOCKED] = a->locked ? 0 : 1;
  p[ASIC_PLUS_CHUNK_LOCKPOS] = 0;
}

// Apply a "CPC+" chunk (all but RMR2's memory banking, which the caller
// replays as a Gate Array write; the register-page bit is applied here).
// Leaves the ASIC unlocked so that write is honoured; the caller then sets
// the saved lock state (asic_set_locked).
void asic_plus_chunk_load(const Device* dev, const uint8_t* p) {
  asic_state* a = static_cast<asic_state*>(dev->self);
  a->locked = false;
  for (int i = 0; i < 2048; i++) {
    decode_write(a, static_cast<uint16_t>(0x4000 + (i * 2)), p[i] >> 4);
    decode_write(a, static_cast<uint16_t>(0x4001 + (i * 2)), p[i] & 15);
  }
  for (int i = 0; i < 16; i++)
    for (int c = 0; c < 5; c++)
      decode_write(a, static_cast<uint16_t>(0x6000 + (i * 8) + c),
                   p[0x800 + (i * 8) + c]);
  for (int i = 0; i < 64; i++)
    decode_write(a, static_cast<uint16_t>(0x6400 + i), p[0x880 + i]);
  for (int i = 0; i < 6; i++)
    decode_write(a, static_cast<uint16_t>(0x6800 + i), p[0x8C0 + i]);
  for (int c = 0; c < 3; c++) {
    const uint8_t* s = p + 0x8D0 + (c * 4);
    const uint8_t* in = p + 0x8E0 + (c * 7);
    a->dma_source[c] = static_cast<uint16_t>(s[0] | (s[1] << 8));
    a->dma_prescaler[c] = s[2];
    a->dma_loops[c] = static_cast<uint16_t>(in[0] | (in[1] << 8));
    a->dma_loop_addr[c] = static_cast<uint16_t>(in[2] | (in[3] << 8));
    a->dma_pause_ticks[c] = static_cast<uint16_t>(in[4] | (in[5] << 8));
    a->dma_tick_cycles[c] = in[6];
    a->dma_enabled[c] = (p[0x8DF] >> c) & 1;
    a->dma_int[c] = (p[0x8DF] >> (6 - c)) & 1;
    a->page[0x2C00 + (c * 4)] = s[0];
    a->page[0x2C01 + (c * 4)] = s[1];
    a->page[0x2C02 + (c * 4)] = s[2];
  }
  a->raster_acked = (p[0x8DF] & 0x80) ? 1 : 0;
  a->page[0x2C0F] = dcsr_compose(a);
  a->dma_phase = DMA_IDLE;
  a->lockpos = 0;
  // The ASIC's own half of RMR2: membank 3 pages the register page in. The
  // caller's replay of RMR2 reaches the memory Device only.
  a->page_on = ((asic_plus_chunk_rmr2(p) >> 3) & 3) == 3 ? 1 : 0;
  a->vid_gen++;
}

uint8_t asic_plus_chunk_rmr2(const uint8_t* p) {
  for (const int at : {ASIC_PLUS_CHUNK_RMR2, ASIC_PLUS_CHUNK_RMR2_WINAPE})
    if ((p[at] & 0xE0) == 0xA0) return p[at];
  return 0;
}

void asic_set_locked(const Device* dev, int locked) {
  static_cast<asic_state*>(dev->self)->locked = locked != 0;
}

int asic_page_on(const Device* dev) {
  return static_cast<const asic_state*>(dev->self)->page_on;
}

Device asic_init(void* storage) {
  // The pointer is stored in Device::self (void*), so it cannot be const.
  // NOLINTNEXTLINE(misc-const-correctness)
  asic_state* a = new (storage) asic_state();
  return Device{
      a,         "asic",   asic_tick, asic_dev_reset, asic_dev_state_size,
      asic_save, asic_load};
}

void asic_peek(const Device* dev, AsicRegs* out) {
  const asic_state* a = static_cast<const asic_state*>(dev->self);
  out->plugged = a->plugged;
  out->locked = a->locked;
  out->page_on = a->page_on;
  out->pri_line = a->pri_line;
  out->split_line = a->split_line;
  out->split_addr = a->split_addr;
  out->hscroll = a->hscroll;
  out->vscroll = a->vscroll;
  out->extend_border = a->extend_border;
  out->int_vector = a->int_vector;
}

void asic_set_plugged(const Device* dev, int on) {
  static_cast<asic_state*>(dev->self)->plugged = on ? 1 : 0;
}

// --- Intra-chip video interface (read by the video / CRTC Devices) ---

int asic_plugged(const Device* dev) {
  return static_cast<const asic_state*>(dev->self)->plugged ? 1 : 0;
}

int asic_vid_active(const Device* dev) {
  return static_cast<const asic_state*>(dev->self)->plugged;
}

// Intra-chip: the memory device reads this to gate the RMR2 cartridge low-ROM
// bank remap (an ASIC feature, live only once the register page is unlocked).
int asic_unlocked(const Device* dev) {
  const asic_state* a = static_cast<const asic_state*>(dev->self);
  return a->plugged && !a->locked;
}

void asic_vid_split(const Device* dev, uint8_t* line, uint16_t* addr) {
  const asic_state* a = static_cast<const asic_state*>(dev->self);
  if (line) *line = a->split_line;
  if (addr) *addr = static_cast<uint16_t>(a->split_addr & 0x3FFF);
}

int asic_vid_pri_active(const Device* dev) {
  return asic_vid_pri_line(dev) != 0;
}

uint8_t asic_vid_pri_line(const Device* dev) {
  const asic_state* a = static_cast<const asic_state*>(dev->self);
  return a->plugged ? a->pri_line : 0;
}

void asic_vid_scroll(const Device* dev, uint8_t* hscroll, uint8_t* vscroll) {
  const asic_state* a = static_cast<const asic_state*>(dev->self);
  if (hscroll) *hscroll = a->hscroll;
  if (vscroll) *vscroll = a->vscroll;
}

int asic_vid_extend_border(const Device* dev) {
  return static_cast<const asic_state*>(dev->self)->extend_border;
}

uint32_t asic_vid_gen(const Device* dev) {
  return static_cast<const asic_state*>(dev->self)->vid_gen;
}

// The pixel (0..15) of the character on screen from which the last palette
// write shows; 16 = none known (repaint nothing - the next character).
int asic_vid_pal_offset(const Device* dev) {
  const asic_state* a = static_cast<const asic_state*>(dev->self);
  if (a->pal_phase == 0xFF) return 16;
  return (a->pal_phase + kPalPhaseToPixel) & 15;
}

uint16_t asic_vid_palette(const Device* dev, int index) {
  const asic_state* a = static_cast<const asic_state*>(dev->self);
  const int i = index & 0x1F;
  return static_cast<uint16_t>((a->pal_r[i] << 8) | (a->pal_g[i] << 4) |
                               a->pal_b[i]);
}

int asic_vid_palette_set(const Device* dev, int index) {
  return static_cast<const asic_state*>(dev->self)->pal_set[index & 0x1F];
}

uint32_t asic_vid_sprite_write(const Device* dev, int* id) {
  const asic_state* a = static_cast<const asic_state*>(dev->self);
  *id = a->spr_wr_id;
  return a->spr_wr_seq;
}

uint8_t asic_vid_sprite_pixel(const Device* dev, int id, int x, int y) {
  const asic_state* a = static_cast<const asic_state*>(dev->self);
  return a->sprite_px[id & 0x0F][x & 0x0F][y & 0x0F];
}

void asic_vid_sprite_attr(const Device* dev, int id, uint16_t* x, uint16_t* y,
                          uint8_t* mag_x, uint8_t* mag_y) {
  const asic_state* a = static_cast<const asic_state*>(dev->self);
  const int i = id & 0x0F;
  if (x) *x = a->sprite_x[i];
  if (y) *y = a->sprite_y[i];
  if (mag_x) *mag_x = a->sprite_mx[i];
  if (mag_y) *mag_y = a->sprite_my[i];
}

int asic_lock_pos(const Device* dev) {
  return static_cast<const asic_state*>(dev->self)->lockpos;
}

void asic_dma_debug(const Device* dev, int ch, uint16_t* loop_addr,
                    uint16_t* loops, uint16_t* pause_ticks,
                    uint16_t* tick_cycles, uint8_t* irq) {
  const asic_state* a = static_cast<const asic_state*>(dev->self);
  const int c = ch % 3;
  if (loop_addr) *loop_addr = a->dma_loop_addr[c];
  if (loops) *loops = a->dma_loops[c];
  if (pause_ticks) *pause_ticks = a->dma_pause_ticks[c];
  if (tick_cycles) *tick_cycles = a->dma_tick_cycles[c];
  if (irq) *irq = a->dma_int[c];
}

uint8_t asic_page_peek(const Device* dev, uint16_t offset) {
  return static_cast<const asic_state*>(dev->self)->page[offset & 0x3FFF];
}

void asic_page_copy(const Device* dev, uint16_t offset, uint8_t* dst,
                    size_t len) {
  const asic_state* a = static_cast<const asic_state*>(dev->self);
  if (offset > 0x4000 || len > static_cast<size_t>(0x4000 - offset)) return;
  memcpy(dst, a->page + offset, len);
}

void asic_dma_regs(const Device* dev, int ch, uint16_t* source,
                   uint8_t* prescaler, uint8_t* enabled) {
  const asic_state* a = static_cast<const asic_state*>(dev->self);
  const int c = ch % 3;
  if (source) *source = a->dma_source[c];
  if (prescaler) *prescaler = a->dma_prescaler[c];
  if (enabled) *enabled = a->dma_enabled[c];
}

void asic_fast_io_write(const Device* dev, uint16_t port, uint8_t val,
                        int phase) {
  asic_state* a = static_cast<asic_state*>(dev->self);
  if (!a->plugged) return;
  // The knock: CRTC register-select decode, one FSM feed per access (the
  // per-cycle edge detector collapses a held strobe the same way).
  if (!(port & 0x4000) && ((port >> 8) & 3) == 0) feed_knock(a, val);
  snoop_classic_palette(a, port, val);
  snoop_int_reset(a, port, val);
  snoop_psg_select(a, port, val);
  if ((port & 0xC000) == 0x4000 && (val >> 6) == 1)
    a->pal_phase = phase < 0 ? 0xFF : static_cast<uint8_t>(phase & 15);
  if (!a->locked && (port & 0xC000) == 0x4000 && (val >> 6) == 2 &&
      (val & 0x20))
    a->page_on = (((val >> 3) & 3) == 3) ? 1 : 0;
}

int asic_fast_mem_read(const Device* dev, uint16_t addr, uint8_t* out) {
  const asic_state* a = static_cast<const asic_state*>(dev->self);
  if (!a->plugged || !a->page_on) return 0;
  if (addr < 0x4000 || addr >= 0x8000) return 0;
  *out = page_read(a, addr);
  return 1;
}

int asic_dma_enable_write(const Device* dev, uint16_t addr, uint8_t val) {
  return addr == 0x6C0F && (val & 7) != 0 && asic_page_armed(dev);
}

int asic_fast_mem_write(const Device* dev, uint16_t addr, uint8_t val,
                        int phase) {
  asic_state* a = static_cast<asic_state*>(dev->self);
  if (!a->plugged || !a->page_on) return 0;
  if (addr < 0x4000 || addr >= 0x8000) return 0;
  if (addr >= 0x6400 && addr < 0x6440)
    a->pal_phase = phase < 0 ? 0xFF : static_cast<uint8_t>(phase & 15);
  decode_write(a, addr, val);  // once per access — the pgwr_prev edge's twin
  return 1;                    // the RAM underneath is vetoed
}

int asic_page_armed(const Device* dev) {
  const asic_state* a = static_cast<const asic_state*>(dev->self);
  return (a->plugged && a->page_on) ? 1 : 0;
}

void asic_raster_request(const Device* dev) {
  asic_state* a = static_cast<asic_state*>(dev->self);
  if (a->plugged) a->pri_pending = true;
}

int asic_irq_asserted(const Device* dev) {
  const asic_state* a = static_cast<const asic_state*>(dev->self);
  if (!a->plugged) return 0;
  if (a->pri_pending) return 1;
  for (unsigned char const c : a->dma_int)
    if (c) return 1;
  return 0;
}

uint8_t asic_batch_int_ack(const Device* dev) {
  asic_state* a = static_cast<asic_state*>(dev->self);
  // asic_irq's m1+iorq arm: the same acknowledge (asic_ack).
  return asic_ack(a);
}

int asic_dma_active(const Device* dev) {
  const asic_state* a = static_cast<const asic_state*>(dev->self);
  if (!a->plugged) return 0;
  // Disabling a channel can leave the final LOAD in flight. Do not enter
  // the batch tier until the sequencer has finished driving its lines.
  return a->dma_phase != DMA_IDLE ||
         (a->dma_enabled[0] | a->dma_enabled[1] | a->dma_enabled[2]) != 0;
}

void asic_batch_set_sync(const Device* dev, int hsync, uint16_t frame_line) {
  asic_state* a = static_cast<asic_state*>(dev->self);
  a->dma_hsync_prev = hsync != 0;
  // Outside HSYNC the CRTC's hsw counter sits frozen at its final value;
  // seed prev at 3 so the handover can't synthesize a spurious 2->3 edge.
  a->dma_prev_hsw = hsync != 0 ? 0 : 3;
  // A high HSYNC at handover means this line's rising edge has already
  // passed. Counting the width-3 edge as well starts DMA a line early.
  a->dma_fired_this_line = hsync != 0;
  a->pri_prev_line = frame_line;
  a->io_write_prev = false;  // no strobes on the synthesized resting bus
  a->pgwr_prev = false;
}

}  // extern "C"
