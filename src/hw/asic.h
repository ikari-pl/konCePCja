/* asic.h — the Amstrad Plus / 6128+ ASIC as a Device. THE SPEC:
 * docs/hardware/asic-device.md. A chipset variant selected on model=3: the
 * classic GA/CRTC/video Devices enter Plus mode and this Device owns the
 * Plus-only state that has no classic analog. INCREMENT 1: the register-page
 * control plane — the unlock knock FSM and the &4000-&7FFF register-page
 * overlay. INCREMENT 1-A: the register decode — sprites (16×16 4-bit pixels +
 * X/Y/magnification attributes), the 32-entry 12-bit palette, and the DMA
 * channel registers (source, prescaler, enable) parsed into structured state.
 * The DMA sequencer, sprite compositing and 12-bit palette rendering consume
 * this state in later increments (video seam, DMA sound).
 *
 * The register page uses the memory Device's /RAMDIS overlay and one-tick
 * write latch (memory-device.md §4b). DMA reads through DmaBus and claims
 * the AY bus for PSG writes. */
#ifndef KONCPC_HW_ASIC_H
#define KONCPC_HW_ASIC_H

#include <stddef.h>
#include <stdint.h>

#include "device.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AsicRegs {
  uint8_t plugged;       /* model==3: the ASIC is on the board */
  uint8_t locked;        /* register page hidden until the knock unlocks it */
  uint8_t page_on;       /* RMR2 has paged the register page into &4000-&7FFF */
  uint8_t pri_line;      /* programmable raster interrupt scanline (&6800) */
  uint8_t split_line;    /* split-screen scanline (&6801) */
  uint16_t split_addr;   /* split-screen display address (&6802-3) */
  uint8_t hscroll;       /* soft-scroll H delay (&6804 bits 0-3) */
  uint8_t vscroll;       /* soft-scroll V offset (&6804 bits 4-6) */
  uint8_t extend_border; /* &6804 bit 7 */
  uint8_t int_vector;    /* IM2 interrupt vector (&6805 & 0xF8) */
} AsicRegs;

size_t asic_state_size(void);
// asic.dma_psg_restore (config): re-latch the CPU's PSG register after a DMA
// LOAD (see asic.cpp g_dma_psg_restore).
void asic_set_dma_psg_restore(int on);
/* The SNA v3 "CPC+" chunk `p` (ASIC_PLUS_CHUNK_SIZE bytes): build (RMR2 left
 * for the caller) / apply (all but RMR2; leaves the ASIC unlocked). The layout
 * is described at asic_plus_chunk_save in asic.cpp. */
/* A C header: a C enum cannot name its underlying type. */
// NOLINTNEXTLINE(performance-enum-size)
enum {
  ASIC_PLUS_CHUNK_SIZE = 0x8F8,        /* the whole chunk payload */
  ASIC_PLUS_CHUNK_IVR = 0x8C5,         /* &6805, the interrupt vector */
  ASIC_PLUS_CHUNK_RMR2_WINAPE = 0x8C6, /* where WinAPE keeps RMR2 instead */
  ASIC_PLUS_CHUNK_RMR2 = 0x8F5,     /* RMR2 as last written (caller-filled) */
  ASIC_PLUS_CHUNK_UNLOCKED = 0x8F6, /* 1 = the register page is unlocked */
  ASIC_PLUS_CHUNK_LOCKPOS = 0x8F7   /* the unlock sequence position */
};
void asic_plus_chunk_save(const Device* dev, uint8_t* p);
void asic_plus_chunk_load(const Device* dev, const uint8_t* p);
/* The RMR2 a chunk holds, from whichever of the two places it is in; 0 when
 * neither byte is an RMR2 write. */
uint8_t asic_plus_chunk_rmr2(const uint8_t* p);
void asic_set_locked(const Device* dev, int locked);
int asic_page_on(const Device* dev);
Device asic_init(void* storage);

/* model==3 puts the ASIC on the board (gates all decode). A hardware strap set
 * at board build, like crtc_set_type. */
void asic_set_plugged(const Device* dev, int on);

/* --- Intra-chip video interface -----------------------------------------
 * The Plus integrates the Gate Array, CRTC, video pixel path and these ASIC
 * extras onto ONE die, so the video and CRTC Devices read this state directly
 * (via video_attach_asic / crtc_attach_asic) rather than over the board bus —
 * exactly as the video Device already reads the Gate Array's ink/mode through
 * ga_peek. These are internal chip connections, NOT board `Bus` pins and NOT
 * debug peeks. Callers read them at a sync boundary (per frame in the CRTC,
 * per scanline in the video Device) so a same-tick register write settles one
 * boundary later, keeping the read order-independent w.r.t. the ASIC's tick. */

/* Is the video half live (the ASIC is plugged: model 3)? Gates the Plus path.
 */
int asic_vid_active(const Device* dev);
/* Is the ASIC on the board (a Plus)? */
int asic_plugged(const Device* dev);

/* Is the register page unlocked? (Plus cartridge RMR2 low-ROM remap is live
 * only once the firmware knocks the ASIC open.) Read by the memory Device. */
int asic_unlocked(const Device* dev);

/* Split screen: the display base swaps to *addr at scanline *line (0 = off). */
void asic_vid_split(const Device* dev, uint8_t* line, uint16_t* addr);

/* Whether the programmable raster interrupt is active (plugged and pri_line
 * set). The Gate Array reads this to defer its fixed 52-line interrupt to the
 * ASIC's programmable one (asic-device.md §5). */
int asic_vid_pri_active(const Device* dev);
/* The programmable raster interrupt's line (&6800), 0 when it is off or the
 * ASIC is unplugged. */
uint8_t asic_vid_pri_line(const Device* dev);

/* Soft scroll (&6804): horizontal fine-scroll delay (0-15 pixels) and vertical
 * fine-scroll offset (0-7 scanlines). The CRTC applies vscroll to the fetch
 * address; the video Device applies hscroll to the background pens. Any
 * out-pointer may be null (asic-device.md §3). */
void asic_vid_scroll(const Device* dev, uint8_t* hscroll, uint8_t* vscroll);

/* Extend-border flag (&6804 bit 7): shifts the display window right by one
 * char when active. The CRTC reads this in disp_skew. */
int asic_vid_extend_border(const Device* dev);

/* Palette entry `index` (0..31) as 12-bit RGB packed 0x0RGB (4 bits each). */
uint16_t asic_vid_palette(const Device* dev, int index);

/* Write generation of the per-line video snapshot's inputs (sprite attrs,
 * palette incl. classic-ink snoops, scroll/config) — monotonic within a
 * session, re-keyed past all seen values by load. Equal generations imply a
 * byte-identical snapshot, so the video device may skip its per-line
 * re-read (F8 R17). */
uint32_t asic_vid_gen(const Device* dev);
/* The pixel (0..15) of the on-screen character a palette write shows from;
 * 16 = unknown. */
int asic_vid_pal_offset(const Device* dev);

/* Whether palette entry `index` has been programmed by the Plus. Unset entries
 * read as the classic ink colour in the video Device (one palette RAM, Plus
 * writes override classic — asic_set_palette semantics). */
int asic_vid_palette_set(const Device* dev, int index);

/* Sprite `id` (0..15) pixel at (x,y) (0..15): 4-bit palette index, 0 =
 * transparent. The compositing seam maps a non-zero index n to palette entry
 * 16+n (the sprite palette bank). */
uint8_t asic_vid_sprite_pixel(const Device* dev, int id, int x, int y);
// CPU writes to sprite pixel RAM so far (a count; it changes with each one)
// and the sprite the last one wrote (0..15).  A Plus loses that sprite's
// pixels on screen while the write lands: they show transparent, a quarter
// microsecond's worth (pixels 4 to 7 of the character).  AceDL the same;
// seen on a GX4000 (black specks in a white sprite the CPU rewrites).
uint32_t asic_vid_sprite_write(const Device* dev, int* id);

/* Sprite `id` attributes: X (10-bit), Y (9-bit), per-axis magnification
 * (0/1/2/4). Any out-pointer may be null. */
void asic_vid_sprite_attr(const Device* dev, int id, uint16_t* x, uint16_t* y,
                          uint8_t* mag_x, uint8_t* mag_y);

/* --- Debug / DevTools introspection -------------------------------------
 * Read-only windows for tests and the debugger, NOT the render path. */

/* Full control-register snapshot (lock/plugged/split/scroll/PRI/vector). */
void asic_peek(const Device* dev, AsicRegs* out);

/* One raw byte of the register page; offset 0..0x3FFF. */
uint8_t asic_page_peek(const Device* dev, uint16_t offset);

/* `len` raw bytes of the register page from `offset`, in one copy: the whole
 * page is 16K, and a frontend's view reads all of it at a frame boundary. The
 * range must lie within the page (offset + len <= 0x4000). */
void asic_page_copy(const Device* dev, uint16_t offset, uint8_t* dst,
                    size_t len);

/* Position in the unlock-knock FSM (debug display). */
int asic_lock_pos(const Device* dev);

/* DMA channel debug view beyond asic_dma_regs: loop target, remaining loop
 * iterations, PAUSE countdown, prescaler sub-counter, and the channel's INT
 * flag. Any out-pointer may be null. */
void asic_dma_debug(const Device* dev, int ch, uint16_t* loop_addr,
                    uint16_t* loops, uint16_t* pause_ticks,
                    uint16_t* tick_cycles, uint8_t* irq);

/* DMA channel `ch` (0..2) register view: source address (word-aligned),
 * prescaler, and enable bit. Any out-pointer may be null. */
void asic_dma_regs(const Device* dev, int ch, uint16_t* source,
                   uint8_t* prescaler, uint8_t* enabled);

/* --- Fast-tier batch seam (asic-device.md §batch, plan §4.8) ---
 *
 * F7 scope: the register page, PRI, split/scroll/palette/sprites and the
 * unlock knock run under the Fast tier as events; the DMA sound sequencer
 * does NOT (it runs cycle by cycle beside the CPU and claims the AY bus) —
 * frames with a DMA channel enabled run on the per-cycle tiers, and a
 * mid-frame enable bails the fast frame. */

/* One I/O WRITE event: the unlock-knock snoop (CRTC-select decode, one FSM
 * feed per access), the classic Gate-Array palette snoop, and the RMR2
 * register-page map — asic_tick's three iorq-write arms. `phase` is the
 * write's master phase (0..15) from the fast path's T-state timing, -1 =
 * unknown: a palette / ink write's pixel (asic_vid_pal_offset). */
void asic_fast_io_write(const Device* dev, uint16_t port, uint8_t val,
                        int phase);
/* Would this write enable a DMA channel? The Fast driver must hand the
 * pending bus cycle back to the board before applying it. */
int asic_dma_enable_write(const Device* dev, uint16_t addr, uint8_t val);
/* The register-page overlay as a memory event: nonzero = the ASIC claims the
 * access (unlocked, paged in, &4000-&7FFF) — reads answer from the page,
 * writes decode once and veto the RAM underneath (the caller skips the
 * memory seam). */
int asic_fast_mem_read(const Device* dev, uint16_t addr, uint8_t* out);
int asic_fast_mem_write(const Device* dev, uint16_t addr, uint8_t val,
                        int phase);
/* Nonzero when the register page would claim &4000-&7FFF accesses right now
 * (plugged and paged in, locked or not) — the cheap pre-test the Fast tier's
 * write filter uses before deciding whether a write needs render catch-up. */
int asic_page_armed(const Device* dev);
/* Raise the raster source (vector IVR | 6, DCSR bit 7): for the Fast tier as
 * HSYNC begins on the programmed line, and for the Gate Array, which hands its
 * 52-line interrupt over at the acknowledge. Does nothing when unplugged. */
void asic_raster_request(const Device* dev);
/* Current INT assertion (PRI or a DMA channel flag). */
int asic_irq_asserted(const Device* dev);
/* The CPU's interrupt acknowledge: returns the IM2 vector the ASIC drives
 * (priority: raster > DMA2 > DMA1 > DMA0) and clears the sources — exactly
 * asic_irq's m1+iorq arm. Call only when plugged. */
uint8_t asic_batch_int_ack(const Device* dev);
/* Nonzero while a channel is enabled or a transfer is still in flight.
 * The Fast tier leaves those cycles to the per-cycle engine. */
int asic_dma_active(const Device* dev);
/* Tier handover: land the edge-detector shadows (the HSYNC level, whose rise
 * both the DMA sequencer and the raster interrupt take, and the strobe edges
 * clear) so the first per-cycle tick after a batch run sees no false edge. */
void asic_batch_set_sync(const Device* dev, int hsync, uint16_t frame_line);

#ifdef __cplusplus
}
#endif

#endif /* KONCPC_HW_ASIC_H */
