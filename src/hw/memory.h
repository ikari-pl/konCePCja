/* memory.h — the CPC memory map as a Device. See
 * docs/hardware/memory-device.md.
 *
 * The 64K Z80 address space backed by RAM, with the lower (firmware) and upper
 * (BASIC/AMSDOS) ROMs overlaid when the Gate Array enables them, plus the 6128
 * PAL's RAM banking (§2b of the spec): eight slot→page configurations,
 * dk'tronics bank select, and the Yarek extended-bank scheme for expansions up
 * to 4 MB. The Device independently watches the banking I/O writes (it does not
 * share GA state) and answers every mreq read/write and the GA's video fetch
 * port.
 *
 * Caller-owned, no heap: ROM/RAM live in the caller's storage; expansion RAM is
 * a caller-attached buffer (mem_attach_expansion). */
#ifndef KONCPC_HW_MEMORY_H
#define KONCPC_HW_MEMORY_H

#include <stddef.h>
#include <stdint.h>

#include "device.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MemRegs {
  uint8_t rom_config; /* GA mode register: bit2 = lower-ROM disable, bit3 =
                         upper-ROM disable */
  uint8_t ram_config; /* PAL banking latch: 11 bbb ccc */
  uint8_t
      ram_ext; /* Yarek extended bank bits (inverted A13..A11 of the write) */
  uint8_t
      rom_select; /* upper-ROM number latched by an A13-low I/O write (&DFxx) */
} MemRegs;

size_t mem_state_size(void);
Device mem_init(void* storage);
void mem_peek(const Device* dev, MemRegs* out);
/* RMR2 as last written, without the register-page membank (see asic). */
uint8_t mem_cart_rmr2(const Device* dev);

/* Load ROM contents (up to 16K each). Persist across reset (they are the
 * firmware). */
void mem_load_lower_rom(const Device* dev, const uint8_t* data, size_t len);
void mem_load_upper_rom(const Device* dev, const uint8_t* data, size_t len);
/* Direct BASE-64K RAM access for tests / loaders (bypasses the bus and
 * banking). */
void mem_write_ram(const Device* dev, uint16_t addr, uint8_t val);
uint8_t mem_read_ram(const Device* dev, uint16_t addr);

/* Attach caller-owned expansion RAM (a multiple of 64K, up to 4 MB). Enables
 * the 6128 PAL banking; without an attachment the banking latch is inert. The
 * buffer is live external storage: it persists across reset and is not
 * serialized. */
void mem_attach_expansion(const Device* dev, uint8_t* buf, size_t len);

/* Attach a caller-owned 16K expansion ROM image as upper-ROM number `n`
 * (1..255; AMSDOS conventionally 7). Selecting an unattached number falls back
 * to BASIC (the built-in upper ROM). Pass data = NULL to detach. Live wiring,
 * like the expansion RAM: persists across reset and is not serialized. */
void mem_attach_rom(const Device* dev, uint8_t n, const uint8_t* data);

/* Plus (6128+) cartridge: overlay the low/high ROM windows with a parsed CPR
 * image (`bytes` = whole 16K banks, caller-owned: up to 32 banks, or a PicoGX
 * .xpr of 96 = three 512K blocks that a read of bank 0 at 0x3FFC-0x3FFF
 * switches - docs/hardware/picogx.md §6). Enables
 * cartridge banking — low ROM = RMR2-selected bank (boots bank 0 = OS), high
 * ROM = ROM-select-mapped bank (boots bank 1 = BASIC). Live wiring; bytes < 16K
 * (or a non-Plus machine) leaves it a plain ROM box. */
void mem_load_cartridge(const Device* dev, const uint8_t* image, size_t bytes);
/* The .xpr block the cartridge banks index (0-2; 0 for a .cpr). */
uint8_t mem_cart_block(const Device* dev);
/* 16K pages the loaded cartridge image was allocated with: 0 when none,
 * 32 for a .cpr or a one-block .xpr, 96 for a larger one. */
int mem_cart_banks(const Device* dev);

/* PicoGX cartridge save channel (docs/hardware/picogx.md): plug with a
 * host-owned 16K buffer (the .SAV contents), nullptr unplugs.  The commit
 * counter bumps on every stop that ends a write - the host then writes the
 * buffer to the .SAV file. */
void mem_attach_picogx(const Device* dev, uint8_t* save16k);
uint32_t mem_picogx_commits(const Device* dev);
/* After a commit the PicoGX is busy (its SD write) for `frames` frames:
 * commands are ignored, the ROM is served.  The host calls
 * mem_picogx_frame once a frame to count it down. */
void mem_picogx_set_busy_frames(const Device* dev, uint16_t frames);
void mem_picogx_frame(const Device* dev);

/* The PicoGX recogniser's state, for tests and debug views. */
typedef struct PgxRegs {
  uint8_t seq;  /* 0 idle, 1 = #133C seen, 2 = #25C4 seen */
  uint8_t mode; /* 0 normal, 5 read, 6 write */
  uint16_t wpos;
  uint16_t busy; /* frames left after a commit */
  uint32_t commits;
} PgxRegs;
void mem_picogx_peek(const Device* dev, PgxRegs* out);

/* How many bytes of the Device struct a save blob of `version` carries
 * (before the appended expansion RAM); 0 for a version mem_load refuses.
 * v1 predates the PicoGX tail, v2 predates its busy time. */
size_t mem_blob_state_size(uint8_t version);

/* Wire the ASIC handle whose asic_unlocked() gates the RMR2 low-ROM remap. Live
 * wiring (like the attach_* above); no-op effect until a cartridge is loaded.
 */
void mem_attach_asic(const Device* dev, const Device* asic);

/* The CPU-VISIBLE view (debug peeks: what the Z80 would read/write at this
 * address right now) — honours the active ROM overlays and RAM banking, like a
 * logic analyzer replaying an mreq cycle. Writes go to the banked RAM byte and
 * never touch ROM, exactly like a real mreq write. */
uint8_t mem_peek_cpu(const Device* dev, uint16_t addr);
void mem_poke_cpu(const Device* dev, uint16_t addr, uint8_t val);

/* For instruction lookahead. Return 0 if a cartridge read may serve save
 * data or change the mapping seen by the next opcode fetch. */
int mem_peek_opcode(const Device* dev, uint16_t addr, uint8_t* op);

/* The banked RAM byte at addr, IGNORING the ROM overlays — the read
 * counterpart of mem_poke_cpu, resolved through the same banking truth
 * (banked_ptr). This is the view a memory editor wants: mem_peek_cpu on an
 * address under a paged-in ROM returns the ROM byte, so a game variable at
 * e.g. &1AF1 appears to flicker between its real value and firmware bytes as
 * the OS pages the lower ROM in and out. Unlike mem_read_ram this honours RAM
 * banking, so it is correct in the 0x4000-0x7FFF window too. */
uint8_t mem_peek_ram(const Device* dev, uint16_t addr);

/* Bulk debug reads: copy `len` bytes starting at `addr` out of a view, as if
 * by one mem_peek_cpu / mem_peek_ram per byte, but a 16K slot at a time (a
 * view is one flat run of bytes per slot whatever is banked or overlaid).
 * `addr + len` must not pass 0x10000; nothing wraps. For tools that read whole
 * views (the KCPC MEM_READ spaces CPU and CPU_RAM). */
void mem_peek_cpu_range(const Device* dev, uint16_t addr, uint8_t* dst,
                        size_t len);
void mem_peek_ram_range(const Device* dev, uint16_t addr, uint8_t* dst,
                        size_t len);

/* The 16K a read of the lower / upper ROM window would see if the Gate Array
 * had that ROM paged in, whether or not it has. `n` is the upper-ROM number an
 * A13-low I/O write would latch: an unattached number answers with the onboard
 * BASIC, as on the bus. On a Plus cartridge these are the cartridge banks the
 * current RMR2 value / that ROM number map to. */
const uint8_t* mem_lower_rom(const Device* dev);
const uint8_t* mem_upper_rom(const Device* dev, uint8_t n);

/* What a CPU READ of 16K slot (0-3) answers from right now, resolved through
 * the same predicates the read path uses (lower/upper ROM enables, the Plus
 * RMR2 low-ROM slot, the ASIC register page, the PAL banking). Pure peek. */
typedef enum MemSlotKind : uint8_t {
  MEM_SLOT_RAM = 0,       /* number = physical RAM page (PAL table, 0-7) */
  MEM_SLOT_LOWER_ROM = 1, /* number = 0 (the firmware) */
  MEM_SLOT_UPPER_ROM = 2, /* number = ROM serving it (0 = the built-in one) */
  MEM_SLOT_CART = 3,      /* Plus: number = the cartridge image page serving
                             it (the bank; on a .xpr 32 x block + bank) */
  MEM_SLOT_ASIC = 4       /* Plus: the ASIC register page (&4000-&7FFF) */
} MemSlotKind;
typedef struct MemSlotSource {
  MemSlotKind kind;
  uint8_t number;
} MemSlotSource;
MemSlotSource mem_slot_source(const Device* dev, uint8_t slot);

/* --- Fast-tier batch seam (memory-device.md §batch, plan §4.3) ---
 *
 * The same CPU-visible view as mem_peek_cpu/mem_poke_cpu, but table-driven:
 * four 16K bank pointers per direction, rebuilt lazily after a banking-
 * relevant latch changes instead of re-deriving the decode per access. The
 * tables are BUILT FROM the same helpers mem_tick reads through (banked_ptr /
 * the ROM-overlay predicates), so there is one banking truth.
 *
 * Expansion overlays (/ROMDIS, /RAMDIS) and the Plus ASIC register page are
 * NOT the memory device's to answer — in the Fast tier the machine's
 * Z80BatchIO callbacks layer them above this seam, exactly as those boards
 * sit on the bus above the internal decode. */
uint8_t mem_fast_read(const Device* dev, uint16_t addr);
void mem_fast_write(const Device* dev, uint16_t addr, uint8_t val);

/* Where a CPU write to addr physically lands: the offset into the base-64K
 * RAM window (the one mem_video_ram exposes), or -1 when banking routes it
 * to expansion RAM — which display fetches can never read. The Fast tier's
 * write filter uses this to skip render catch-up for writes that cannot
 * touch fetchable bytes. */
int32_t mem_fast_write_off(const Device* dev, uint16_t addr);

/* Apply one I/O WRITE event to the banking latches — the identical decode
 * mem_tick snoops from the bus (GA fn2/RMR2, PAL ram_config + Yarek bits,
 * A13-low ROM select). The Fast scheduler routes every OUT here; ports the
 * decode ignores are ignored here too. */
void mem_fast_io_write(const Device* dev, uint16_t port, uint8_t val);

/* The 64K base RAM the GA's display fetches read (never banked, never
 * ROM-overlaid — the same coupling the Bus.ram fetch port expresses). The
 * Fast tier's catch-up renderer reads display bytes through this window. */
const uint8_t* mem_video_ram(const Device* dev);

#ifdef __cplusplus
}
#endif

#endif /* KONCPC_HW_MEMORY_H */
