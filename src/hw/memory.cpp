/* memory.cpp — the CPC memory map Device: 64K RAM + lower/upper ROM overlays.
 * See docs/hardware/memory-device.md. */

#include "memory.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <new>

#include "asic.h"  // asic_unlocked() — gates the RMR2 cartridge low-ROM remap

namespace {

// PicoGX command recogniser: how much of #133C, #25C4, N has been seen.
enum class PgxSeq : uint8_t { Idle = 0, Saw133C = 1, Saw25C4 = 2 };
// PicoGX mode: the values are the command numbers that select them.
enum class PgxMode : uint8_t { Normal = 0, Read = 5, Write = 6 };

struct mem_state {
  uint8_t ram[0x10000] = {
      0};  // 64K base RAM (pages 0-3; also all video fetches)
  uint8_t lower_rom[0x4000] = {0};  // firmware (0x0000-0x3FFF when enabled)
  uint8_t upper_rom[0x4000] = {0};  // BASIC/AMSDOS (0xC000-0xFFFF when enabled)
  uint8_t rom_config = 0;  // bit2 = lower-ROM disable, bit3 = upper-ROM disable
  uint8_t ram_config = 0;  // PAL banking latch: 11 bbb ccc
  uint8_t ram_ext = 0;     // Yarek extended bank bits (inverted A10..A8)
  uint8_t rom_select = 0;  // upper-ROM number (A13-low I/O write, &DFxx)
  // One-tick write latch (docs §4b): RAM commits a CPU write on the NEXT
  // master cycle, so a same-access /RAMDIS (settling one tick behind the
  // strobes, like every expansion line) can still veto it — the golden
  // master's exclusive-write behaviour for the Multiface's paged RAM.
  uint16_t wr_addr = 0;
  uint8_t wr_val = 0;
  uint8_t wr_armed = 0;
  uint8_t wr_prev = 0;           // write strobes seen last tick (edge detector)
  uint8_t* expansion = nullptr;  // caller-owned expansion RAM (64K banks)
  size_t expansion_len = 0;      // bytes attached (multiple of 64K)
  const uint8_t* roms[256] = {};  // caller-owned 16K expansion ROM images

  // Plus (6128+) cartridge banking. When `cart` is set (model 3), the lower and
  // upper ROM windows read from the 16K cartridge banks instead of
  // lower/upper_rom
  // + roms[]. RMR2 (an ASIC mode-write) picks the low bank; ROM-select the
  // high.
  const uint8_t* cart = nullptr;  // caller-owned CPR image: cart_banks x 16K
  int cart_banks = 0;             // nonzero => Plus cartridge mode
  uint8_t cart_lower = 0;  // low-ROM cartridge page (RMR2 & 7); boots at 0 = OS
  // RMR2 membank field (bits 4-3): which 16K CPU slot the low-ROM page maps
  // into — 0 = &0000-&3FFF, 1 = &4000-&7FFF, 2 = &8000-&BFFF (value 3 =
  // register page, which pages the low ROM back to slot 0 and hands &4000 to
  // the ASIC). The legacy Gate Array applies the low ROM at `lower_ROM_bank`,
  // NOT always at slot 0 (kon_cpc_ja.cpp ga_memory_manager). Burnin' Rubber's
  // RAM-LAM restart uses membank 2 to park the cartridge at &8000, leaving
  // &0000-&3FFF as RAM.
  uint8_t cart_lower_slot = 0;
  uint8_t cart_upper = 1;  // high-ROM bank (ROM-select map); boots = BASIC
  const Device* asic = nullptr;  // read asic_unlocked() to gate RMR2

  // Fast-seam bank tables (memory.h §batch): CPU 16K slot → read source /
  // write target, rebuilt lazily after any banking-relevant change. A derived
  // CACHE of the decode above, not logical state — zeroed in the save blob
  // and re-marked dirty on load (host pointers would break blob determinism).
  const uint8_t* rd_bank[4] = {};
  uint8_t* wr_bank[4] = {};
  uint8_t fast_dirty = 1;

  // ---- v2: the PicoGX cartridge's save channel (docs/hardware/picogx.md).
  // The cartridge sees every CPU read it serves as (bank, offset); reads of
  // bank 0 at offsets #133C, #25C4, then N with no other cartridge read in
  // between issue command N: 5 = read (bank 0 shows the save), 6 = write
  // (each bank-0 read stores its address's low byte, sequentially from the
  // save's start), 7 = stop (bank 0 back; after a write the save is
  // committed - the host writes the .SAV).  `pgx_save` is a host-owned 16K
  // buffer (wiring, zeroed in the blob, like `cart`); nullptr = no PicoGX.
  uint8_t* pgx_save = nullptr;
  PgxSeq pgx_seq = PgxSeq::Idle;
  PgxMode pgx_mode = PgxMode::Normal;
  uint8_t pgx_rd_prev = 0;  // per-cycle path: one FSM step per access
  uint8_t pgx_rd_val = 0;
  uint16_t pgx_wpos = 0;
  uint32_t pgx_commits = 0;  // bumped by every stop that ends a write
  int8_t rd_cart[4] = {-1, -1, -1, -1};  // fast cache: slot -> cart bank
  // ---- v3: the PicoGX is busy after a commit (writing its SD card): it
  // ignores commands and keeps serving the ROM (zakcpc HW-31b rev 2 on a
  // real PicoGX: a READ issued straight after a write's stop is not taken).
  // Counted down per frame by the host (mem_picogx_frame).
  uint16_t pgx_busy = 0;         // frames left
  uint16_t pgx_busy_frames = 0;  // setting (system.picogx_busy_ms), wiring
  // ---- v4: the PicoGX .xpr block switch (docs/hardware/picogx.md §6;
  // measured on a GX4000: test/cartridge/xpr/). A cart of more than 32
  // banks is up to three 512K blocks of 32; the banks above (cart_lower,
  // cart_upper) index the selected block. A CPU read (data or opcode fetch)
  // the cartridge serves from bank 0 at 0x3FFC-0x3FFF selects the block by
  // the offset's low 2 bits - 11 the first, 10 the second, 01 the third,
  // 00 none - after it is served: that read gets the old block's byte.
  uint8_t cart_block = 0;   // 0-2; 0 at power-on
  uint8_t xpr_rd_prev = 0;  // per-cycle path: one switch per access
  uint8_t xpr_hold = 0;     // this access switched: hold its old byte
  uint8_t xpr_val = 0;
};

// The blob size of mem_state before v3 (its tail ended at rd_cart).
constexpr size_t kMemStateV2 =
    (offsetof(mem_state, rd_cart) + sizeof(mem_state::rd_cart) +
     alignof(mem_state) - 1) &
    ~(alignof(mem_state) - 1);
// ... and before v4 (its tail ended at pgx_busy_frames).
constexpr size_t kMemStateV3 =
    (offsetof(mem_state, cart_block) + alignof(mem_state) - 1) &
    ~(alignof(mem_state) - 1);
constexpr int kXprBlockBanks = 32;  // banks a block (NBBK 32, the only value)

mem_state* self_of(void* self) { return static_cast<mem_state*>(self); }

}  // namespace

extern "C" size_t mem_blob_state_size(uint8_t version) {
  switch (version) {
    case 1:  // v1's struct ended where pgx_save now starts (fast_dirty, padded
             // to the struct's alignment - the offset pgx_save is aligned to)
      return offsetof(mem_state, pgx_save);
    case 2:
      return kMemStateV2;
    case 3:
      return kMemStateV3;
    case 4:
      return sizeof(mem_state);
    default:
      return 0;
  }
}

namespace {

bool lower_rom_on(const mem_state* m) { return (m->rom_config & 0x04) == 0; }
bool upper_rom_on(const mem_state* m) { return (m->rom_config & 0x08) == 0; }

// Does the (enabled) lower ROM overlay this address? On a classic machine that
// is always &0000-&3FFF. On a Plus cartridge the RMR2 membank field relocates
// the low-ROM page to slot 0/1/2 (&0000/&4000/&8000), so ONLY that slot is
// overlaid — the other low slots show RAM (kon_cpc_ja.cpp ga_memory_manager).
bool lower_rom_serves(const mem_state* m, uint16_t addr) {
  if (!lower_rom_on(m)) return false;
  if (m->cart) return (addr >> 14) == m->cart_lower_slot;  // slots 0..2 only
  return addr < 0x4000;
}

// Plus ROM-select -> upper-ROM cartridge bank (mirrors the legacy 6128+ map):
// BASIC (bank 1) by default; AMSDOS (7) -> bank 3; ROM >= 128 -> its low 5
// bits.
uint8_t plus_upper_page(uint8_t sel) {
  if (sel == 7) return 3;
  if (sel >= 128) return sel & 31;
  return 1;
}

// The 6128 PAL's eight configurations: CPU slot (addr>>14) → physical 16K page.
// Pages 0-3 = base 64K; 4-7 = the selected expansion bank's four pages.
// (See docs/hardware/memory-device.md §2b — mirrors the legacy
// ga_init_banking.)
constexpr uint8_t kBankTable[8][4] = {
    {0, 1, 2, 3}, {0, 1, 2, 7}, {4, 5, 6, 7}, {0, 3, 2, 7},
    {0, 4, 2, 3}, {0, 5, 2, 3}, {0, 6, 2, 3}, {0, 7, 2, 3},
};

// Resolve a CPU address to its physical RAM byte under the active banking.
uint8_t* banked_ptr(mem_state* m, uint16_t addr) {
  const uint16_t offs = addr & 0x3FFF;
  // Banking is inert without an expansion (the PAL config is forced to 0).
  const uint8_t cfg =
      m->expansion ? static_cast<uint8_t>(m->ram_config & 7) : 0;
  const uint8_t page = kBankTable[cfg][addr >> 14];
  if (page < 4) return &m->ram[(static_cast<size_t>(page) << 14) | offs];

  // Expansion page: dk'tronics bank bits 3-5; Yarek adds inverted-address bits
  // above them for expansions larger than 512K. Out-of-range bank → bank 0.
  size_t bank = (m->ram_config >> 3) & 7;
  if (m->expansion_len > (512u * 1024))
    bank |= static_cast<size_t>(m->ram_ext) << 3;
  if ((bank + 1) * 0x10000 > m->expansion_len) bank = 0;
  return &m->expansion[(bank * 0x10000) |
                       (static_cast<size_t>(page - 4) << 14) | offs];
}

// Banks a block holds: 32, or fewer for a smaller image.
int block_banks(const mem_state* m) {
  return m->cart_banks < kXprBlockBanks ? m->cart_banks : kXprBlockBanks;
}
// A bank of the selected block (out of range -> bank 0, the old clamp).
int clamp_bank(const mem_state* m, int bank) {
  return bank < block_banks(m) ? bank : 0;
}
// The image page (16K, 0-95) behind bank `bank` (0-31, clamped) of the
// selected block.
uint8_t cart_image_page(const mem_state* m, int bank) {
  return static_cast<uint8_t>((m->cart_block * kXprBlockBanks) +
                              clamp_bank(m, bank));
}
const uint8_t* cart_page(const mem_state* m, int bank) {
  return &m->cart[static_cast<size_t>(cart_image_page(m, bank)) * 0x4000];
}

// The upper ROM a read would see when it is paged in with number `n`
// selected. A board fitted for that number answers first, over a Plus
// cartridge too (it asserts /ROMDIS); an unpopulated number falls back to the
// cartridge page or the onboard BASIC.
const uint8_t* upper_rom_ptr(const mem_state* m, uint8_t n, int cart_bank) {
  if (m->roms[n]) return m->roms[n];
  return m->cart ? cart_page(m, cart_bank) : m->upper_rom;
}

// The cartridge bank serving a CPU read of `addr`, or -1 (RAM, an expansion
// ROM or no cart).
int cart_bank_of(const mem_state* m, uint16_t addr) {
  if (!m->cart) return -1;
  if (lower_rom_serves(m, addr)) return clamp_bank(m, m->cart_lower);
  if (addr >= 0xC000 && upper_rom_on(m) && !m->roms[m->rom_select])
    return clamp_bank(m, m->cart_upper);
  return -1;
}

// The .xpr block switch: called once per CPU read the cartridge serves,
// after the byte is taken. `mode` = the save channel's mode before this
// read: in read or write mode a read of 0x3FFC-0x3FFF is save data and
// switches nothing (measured). Returns 1 when it selected a block.
int xpr_switch(mem_state* m, int bank, uint16_t offs, PgxMode mode) {
  if (m->cart_banks <= kXprBlockBanks || bank != 0) return 0;
  if ((offs & 0x3FFC) != 0x3FFC || mode != PgxMode::Normal) return 0;
  static constexpr uint8_t kBlock[4] = {0xFF, 2, 1, 0};  // by offs & 3
  const uint8_t block = kBlock[offs & 3];
  if (block == 0xFF) return 0;
  m->cart_block = block;
  m->fast_dirty = 1;
  return 1;
}

// Write mode: one byte into the save, at the write position.
void pgx_store(mem_state* m, uint8_t b) {
  m->pgx_save[m->pgx_wpos & 0x3FFF] = b;
  m->pgx_wpos = static_cast<uint16_t>(m->pgx_wpos + 1);
}

// Write mode: a command sequence that broke was data after all - store the
// reads it held (#133C, then #25C4: their offsets' low bytes) and go idle.
void pgx_flush_held(mem_state* m) {
  if (m->pgx_mode == PgxMode::Write) {
    if (m->pgx_seq != PgxSeq::Idle) pgx_store(m, 0x3C);
    if (m->pgx_seq == PgxSeq::Saw25C4) pgx_store(m, 0xC4);
  }
  m->pgx_seq = PgxSeq::Idle;
}

bool pgx_is_command(uint16_t offs) {
  const uint8_t cmd = static_cast<uint8_t>(offs & 0xFF);
  return cmd == 5 || cmd == 6 || cmd == 7;
}

// The PicoGX FSM back to power-on: normal mode, no sequence, not busy.
void pgx_power_on(mem_state* m) {
  m->pgx_seq = PgxSeq::Idle;
  m->pgx_mode = PgxMode::Normal;
  m->pgx_rd_prev = 0;
  m->pgx_rd_val = 0;
  m->pgx_wpos = 0;
  m->pgx_busy = 0;
}

// One CPU read the PicoGX serves (bank, 14-bit offset): the save channel's
// data path and its command recogniser.  `rom` = the cartridge byte.
uint8_t pgx_access(mem_state* m, int bank, uint16_t offs, uint8_t rom) {
  uint8_t v = rom;
  if (m->pgx_busy) {  // committing: commands ignored, the ROM served
    m->pgx_seq = PgxSeq::Idle;
    return v;
  }
  if (bank != 0) {      // another bank's read breaks a command sequence
    pgx_flush_held(m);  // (write mode: the held reads were data)
    return v;
  }
  if (m->pgx_mode == PgxMode::Read) {
    v = m->pgx_save[offs & 0x3FFF];
  } else if (m->pgx_mode == PgxMode::Write) {
    // Write mode: a command sequence's own reads are not stored (the real
    // PicoGX, zakcpc HW-31b rev 2: the .SAV ends at the data, without the
    // stop's #133C / #25C4 / 7).  Its first reads are held (pgx_seq counts
    // them) and stored only once the sequence breaks.
    const bool cont = (m->pgx_seq == PgxSeq::Idle && offs == 0x133C) ||
                      (m->pgx_seq == PgxSeq::Saw133C && offs == 0x25C4) ||
                      (m->pgx_seq == PgxSeq::Saw25C4 && pgx_is_command(offs));
    if (!cont) {
      pgx_flush_held(m);
      if (offs == 0x133C) {  // (it may start a new sequence)
        m->pgx_seq = PgxSeq::Saw133C;
        return v;
      }
      pgx_store(m, static_cast<uint8_t>(offs & 0xFF));
      return v;
    }
  }
  if (m->pgx_seq == PgxSeq::Saw25C4 && pgx_is_command(offs)) {
    const uint8_t cmd = static_cast<uint8_t>(offs & 0xFF);
    if (cmd == 5) {
      m->pgx_mode = PgxMode::Read;
    } else if (cmd == 6) {
      m->pgx_mode = PgxMode::Write;
      m->pgx_wpos = 0;
    } else {  // 7: stop
      if (m->pgx_mode == PgxMode::Write) {
        m->pgx_commits++;
        m->pgx_busy = m->pgx_busy_frames;
      }
      m->pgx_mode = PgxMode::Normal;
    }
    m->pgx_seq = PgxSeq::Idle;
  } else if (m->pgx_seq == PgxSeq::Saw133C && offs == 0x25C4) {
    m->pgx_seq = PgxSeq::Saw25C4;
  } else {  // anything else (re)starts or breaks the sequence
    m->pgx_seq = (offs == 0x133C) ? PgxSeq::Saw133C : PgxSeq::Idle;
  }
  return v;
}

uint8_t mem_read(mem_state* m, uint16_t addr) {
  if (lower_rom_serves(m, addr)) {
    if (m->cart) {  // Plus: low ROM = the RMR2-selected cartridge page, at the
                    // RMR2-selected 16K slot (cart_lower_slot).
      return cart_page(m, m->cart_lower)[addr & 0x3FFF];
    }
    return m->lower_rom[addr];
  }
  if (addr >= 0xC000 && upper_rom_on(m))
    return upper_rom_ptr(m, m->rom_select, m->cart_upper)[addr - 0xC000];
  return *banked_ptr(m,
                     addr);  // ROM overlays win over whatever page is banked in
}

// The lower ROM a read would see when it is paged in: the firmware, or on a
// Plus the RMR2-selected cartridge page (the same clamp as mem_read).
const uint8_t* lower_rom_ptr(const mem_state* m) {
  if (m->cart) return cart_page(m, m->cart_lower);
  return m->lower_rom;
}

// Where the 16K slot holding `addr` reads from, resolved through the same
// predicates as mem_read: within one slot a view never changes source, so a
// range read is one memcpy per slot.
const uint8_t* slot_read_ptr(mem_state* m, uint16_t slot_base,
                             bool rom_overlays) {
  if (rom_overlays) {
    if (lower_rom_serves(m, slot_base)) return lower_rom_ptr(m);
    if (slot_base >= 0xC000 && upper_rom_on(m))
      return upper_rom_ptr(m, m->rom_select, m->cart_upper);
  }
  return banked_ptr(m, slot_base);
}

void copy_view(mem_state* m, uint16_t addr, uint8_t* dst, size_t len,
               bool rom_overlays) {
  size_t pos = addr;
  size_t const end = std::min<size_t>(pos + len, 0x10000);
  while (pos < end) {
    size_t const slot_base = pos & ~static_cast<size_t>(0x3FFF);
    size_t const chunk = std::min(end, slot_base + 0x4000) - pos;
    const uint8_t* src =
        slot_read_ptr(m, static_cast<uint16_t>(slot_base), rom_overlays);
    std::memcpy(dst, src + (pos - slot_base), chunk);
    dst += chunk;
    pos += chunk;
  }
}

// The banking I/O-WRITE decode — the ONE definition both execution shapes
// share: mem_tick snoops it off the bus every asserted iorq/wr tick (the
// latches are idempotent under the held strobes), the Fast tier applies it
// once per OUT event via mem_fast_io_write. Any latch change invalidates the
// fast-seam bank tables.
void mem_io_write_decode(mem_state* m, uint16_t addr, uint8_t d) {
  // ROM enables / screen mode: the GA's mode register (A15=0, A14=1, fn 2).
  // On a Plus with the register page unlocked, a mode-write with bit5 set is
  // instead RMR2 — it remaps the low-ROM cartridge bank, leaving rom_config.
  if ((addr & 0xC000) == 0x4000 && (d >> 6) == 2) {
    if (m->cart && (d & 0x20) && m->asic && asic_unlocked(m->asic)) {
      // RMR2: bits 0-2 pick the cartridge page; bits 4-3 (membank) pick the
      // 16K slot it maps into. membank 3 = register page (ASIC overlay at
      // &4000): the low ROM falls back to slot 0, mirroring the legacy
      // `if (membank==3) membank=0` (kon_cpc_ja.cpp case 2).
      m->cart_lower = d & 7;
      const uint8_t membank = (d >> 3) & 3;
      m->cart_lower_slot = (membank == 3) ? 0 : membank;
    } else {
      m->rom_config = d;
    }
    m->fast_dirty = 1;
  }
  // RAM banking: the 6128 PAL 16L8 — decodes only A15 low + data 11xxxxxx (it
  // answers &7Fxx but also e.g. &3Fxx). The Yarek extended bank bits ride on
  // the INVERTED address bits A10..A8 of this very write (&7Fxx → 111 → ext
  // 0, so standard software always lands in the first 512K; &7Exx is the next
  // 512K, down to &78xx).
  if ((addr & 0x8000) == 0 && (d & 0xC0) == 0xC0) {
    m->ram_config = d;
    m->ram_ext = static_cast<uint8_t>((~(addr >> 8)) & 7);
    m->fast_dirty = 1;
  }
  // Upper-ROM select: board logic latches any write with A13 low (&DFxx
  // conventionally); the data byte is the ROM number. On a Plus it also maps
  // to the high-ROM cartridge bank.
  if ((addr & 0x2000) == 0) {
    m->rom_select = d;
    if (m->cart) m->cart_upper = plus_upper_page(d);
    m->fast_dirty = 1;
  }
}

// Rebuild the fast-seam bank tables from the live latches, THROUGH the same
// resolvers the per-cycle path reads with (banked_ptr, lower_rom_serves /
// upper_rom_on, the cart bank clamps of mem_read) — one banking truth. Every
// 16K page is contiguous in its backing store, so slot base + (addr & 0x3FFF)
// is exact.
void fast_rebuild(mem_state* m) {
  for (int slot = 0; slot < 4; ++slot)
    m->rd_cart[slot] =
        static_cast<int8_t>(cart_bank_of(m, static_cast<uint16_t>(slot << 14)));
  for (int slot = 0; slot < 4; ++slot) {
    uint8_t* ram = banked_ptr(m, static_cast<uint16_t>(slot << 14));
    m->wr_bank[slot] = ram;  // writes always land in banked RAM, never ROM
    m->rd_bank[slot] = ram;
  }
  if (lower_rom_on(m)) {
    const int slot = m->cart ? m->cart_lower_slot : 0;
    if (m->cart) {
      m->rd_bank[slot] = cart_page(m, m->cart_lower);
    } else {
      m->rd_bank[slot] = m->lower_rom;
    }
  }
  if (upper_rom_on(m))
    m->rd_bank[3] = upper_rom_ptr(m, m->rom_select, m->cart_upper);
  m->fast_dirty = 0;
}

void mem_tick(void* self, const Bus* __restrict in, Bus* __restrict out) {
  mem_state* m = self_of(self);

  if (in->cpu.iorq && in->cpu.wr)
    mem_io_write_decode(m, in->cpu.addr, in->cpu.data);

  // Commit last tick's latched write unless an expansion vetoed it (its
  // /RAMDIS settles one tick behind the strobes — docs §4b).
  if (m->wr_armed) {
    if (!in->cpu.ramdis) *banked_ptr(m, m->wr_addr) = m->wr_val;
    m->wr_armed = 0;
  }

  // The Plus DMA reads RAM: the bank map and the write committed above, never
  // a ROM the CPU has paged over the list's address (a GX4000 plays the RAM's
  // list under a cartridge page at 0x8000, issue #256). Its separate request
  // never triggers a CPU cartridge access or a RAM write.
  if (in->dma.fetch) out->dma.data = *banked_ptr(m, in->dma.addr);

  // Memory access. Writes land in the banked RAM page (through ROM overlays)
  // via the one-tick latch; reads yield to expansion overlays (/ROMDIS
  // silences the internal ROM decode, /RAMDIS the RAM).
  if (in->cpu.mreq && in->cpu.rd) {
    const uint16_t addr = in->cpu.addr;
    const bool rom_serves =
        lower_rom_serves(m, addr) || (addr >= 0xC000 && upper_rom_on(m));
    if (!(rom_serves ? in->cpu.romdis : in->cpu.ramdis)) {
      out->cpu.data = mem_read(m, addr);
      const PgxMode mode = m->pgx_mode;  // before this read's command step
      if (m->pgx_save) {  // PicoGX: one step per access, value held
        const int bank = cart_bank_of(m, addr);
        if (bank >= 0) {
          if (!m->pgx_rd_prev)
            m->pgx_rd_val = pgx_access(m, bank, addr & 0x3FFF, out->cpu.data);
          out->cpu.data = m->pgx_rd_val;
        }
        m->pgx_rd_prev = 1;
      }
      if (m->cart_banks > kXprBlockBanks) {  // .xpr: one switch per access
        if (!m->xpr_rd_prev) {
          m->xpr_val = out->cpu.data;  // the old block's byte
          m->xpr_hold = static_cast<uint8_t>(
              xpr_switch(m, cart_bank_of(m, addr), addr & 0x3FFF, mode));
        } else if (m->xpr_hold) {
          out->cpu.data = m->xpr_val;  // the rest of the access: still it
        }
        m->xpr_rd_prev = 1;
      }
    }
  } else {
    m->pgx_rd_prev = 0;
    m->xpr_rd_prev = 0;
    m->xpr_hold = 0;
  }
  const uint8_t wr_now = (in->cpu.mreq && in->cpu.wr) ? 1 : 0;
  if (wr_now && !m->wr_prev) {  // one latch per access
    m->wr_addr = in->cpu.addr;
    m->wr_val = in->cpu.data;
    m->wr_armed = 1;
  }
  m->wr_prev = wr_now;

  // Video fetch port (the GA's video slots): always straight from RAM — the ROM
  // overlays apply only to CPU reads, never to the GA's display fetches.
  if (in->ram.fetch) out->ram.data = m->ram[in->ram.addr];
}

void mem_reset(void* self) {
  mem_state* m = self_of(self);
  // ROMs enabled by default; RAM/ROM/expansion contents persist (ROM is the
  // firmware; the expansion is caller-owned live storage).
  m->rom_config = 0;
  m->ram_config = 0;
  m->ram_ext = 0;
  m->rom_select = 0;       // back to BASIC
  m->cart_lower = 0;       // Plus: low ROM = cartridge bank 0 (OS)
  m->cart_lower_slot = 0;  // ...mapped at &0000-&3FFF (RMR2 membank 0)
  m->cart_upper = 1;       // Plus: high ROM = cartridge bank 1 (BASIC)
  // .xpr: the first block. A power-on does this (measured); a GX4000 has no
  // other reset, so whether a PicoGX keeps its block through one is not
  // measured - konCePCja's reset stands for the power-on.
  m->cart_block = 0;
  m->xpr_rd_prev = m->xpr_hold = 0;
  m->fast_dirty = 1;
  // The PicoGX powers up with the machine: bank 0 shows the ROM again (the
  // save buffer and the commit counter are the host's and stay).
  pgx_power_on(m);
}

// Blob layout: [version:1][mem_state, wiring pointers zeroed][expansion RAM].
// The struct's caller-owned pointers (expansion/roms/cart/asic) are wiring, not
// logical state — zeroed in the blob so it's deterministic. The expansion RAM
// *contents* behind `expansion` ARE logical state, so they're appended.
size_t mem_dev_state_size(const void* self) {
  const mem_state* m = static_cast<const mem_state*>(self);
  return 1 + sizeof(mem_state) + m->expansion_len;
}
void mem_save(const void* self, void* buf) {
  const mem_state* m = static_cast<const mem_state*>(self);
  uint8_t* b = static_cast<uint8_t*>(buf);
  b[0] = 4;  // v2 the PicoGX channel, v3 its busy time, v4 the .xpr block
  std::memcpy(b + 1, self, sizeof(mem_state));
  std::memset(b + 1 + offsetof(mem_state, pgx_save), 0, sizeof(void*));
  // Zero the wiring-pointer fields in the blob (their host addresses are not
  // logical state and would make the blob non-deterministic). sizeof(void*):
  // all object-pointer sizes are equal, and spelling the field's exact type
  // (uint8_t*, matching the destination's) trips GCC's
  // -Werror=sizeof-pointer-memaccess heuristic on a correct memset.
  std::memset(b + 1 + offsetof(mem_state, expansion), 0, sizeof(void*));
  std::memset(b + 1 + offsetof(mem_state, roms), 0, sizeof(mem_state::roms));
  std::memset(b + 1 + offsetof(mem_state, cart), 0, sizeof(const uint8_t*));
  std::memset(b + 1 + offsetof(mem_state, asic), 0, sizeof(const Device*));
  // The fast-seam tables are a derived cache of host pointers: zero them and
  // force dirty in the blob so saves stay deterministic and a load rebuilds.
  std::memset(b + 1 + offsetof(mem_state, rd_bank), 0,
              sizeof(mem_state::rd_bank) + sizeof(mem_state::wr_bank));
  b[1 + offsetof(mem_state, fast_dirty)] = 1;
  // rd_cart is the same cache (rebuilt with the tables): its idle value.
  std::memset(b + 1 + offsetof(mem_state, rd_cart), 0xFF,
              sizeof(mem_state::rd_cart));
  // Append the expansion RAM contents (logical state living behind the
  // pointer).
  if (m->expansion && m->expansion_len)
    std::memcpy(b + 1 + sizeof(mem_state), m->expansion, m->expansion_len);
}
void mem_load(void* self, const void* buf) {
  const uint8_t* b = static_cast<const uint8_t*>(buf);
  // The blob's mem_state size: v1-v3 predate the tail's later fields.
  const size_t blob_state = mem_blob_state_size(b[0]);
  if (blob_state == 0) return;
  const uint16_t busy_frames = self_of(self)->pgx_busy_frames;  // a setting
  // Preserve the caller-owned attachments across the blob copy (the expansion
  // pointer/length and the ROM table are live wiring, not serializable state).
  mem_state* m = self_of(self);
  uint8_t* exp = m->expansion;
  const size_t exp_len = m->expansion_len;
  const uint8_t* cart =
      m->cart;  // cartridge image + ASIC handle are live wiring
  const int cart_banks = m->cart_banks;
  const Device* asic = m->asic;
  uint8_t* pgx = m->pgx_save;  // host-owned save buffer: live wiring
  const uint8_t* saved_roms[256];
  std::memcpy(saved_roms, m->roms, sizeof(saved_roms));
  // How many appended expansion bytes the blob carries (its own saved length).
  size_t blob_exp_len = 0;
  std::memcpy(&blob_exp_len, b + 1 + offsetof(mem_state, expansion_len),
              sizeof(size_t));
  // The firmware (lower_rom/upper_rom) is configuration, not machine state:
  // keep the live images, so a snapshot cannot install its own OS or BASIC
  // (a KCDV from another firmware, or a crafted one, would otherwise persist
  // across every reset). Copy the blob's own state (blob_state bytes: older
  // versions are shorter) around the ROM region; whatever it does not cover
  // keeps its live value.
  static_assert(offsetof(mem_state, upper_rom) ==
                offsetof(mem_state, lower_rom) + sizeof(mem_state::lower_rom));
  constexpr size_t kRomsAt = offsetof(mem_state, lower_rom);
  constexpr size_t kAfterRoms =
      offsetof(mem_state, upper_rom) + sizeof(mem_state::upper_rom);
  // Every version's state (v1 ends at pgx_save) runs past the ROMs.
  static_assert(offsetof(mem_state, pgx_save) > kAfterRoms);
  std::memcpy(self, b + 1, std::min(blob_state, kRomsAt));
  if (blob_state > kAfterRoms)
    std::memcpy(static_cast<uint8_t*>(self) + kAfterRoms, b + 1 + kAfterRoms,
                blob_state - kAfterRoms);
  if (b[0] == 1) pgx_power_on(m);
  if (b[0] < 3) m->pgx_busy = 0;
  if (b[0] < 4) m->cart_block = m->xpr_rd_prev = m->xpr_hold = 0;
  m->pgx_busy_frames = busy_frames;
  m->pgx_save = pgx;
  m->fast_dirty = 1;
  m->expansion = exp;
  m->expansion_len = exp_len;
  m->cart = cart;
  m->cart_banks = cart_banks;
  m->asic = asic;
  std::memcpy(m->roms, saved_roms, sizeof(saved_roms));
  // The blob can come from a file (the .SNA KCDV chunk): never take host
  // pointers from it (the fast-seam tables are rebuilt), and keep the
  // index-like banking fields in range.
  std::memset(m->rd_bank, 0, sizeof(m->rd_bank));
  std::memset(m->wr_bank, 0, sizeof(m->wr_bank));
  m->fast_dirty = 1;
  if (m->cart_lower_slot > 2) m->cart_lower_slot = 0;
  m->cart_lower &= 7;
  // The block indexes the live image: a blob saved with a 1.5 MB .xpr in the
  // port may be loaded with a smaller cart in it.
  if ((m->cart_block + 1) * kXprBlockBanks > m->cart_banks) m->cart_block = 0;
  m->ram_ext &= 7;
  // Restore expansion RAM contents when the live buffer matches the saved size.
  if (exp && exp_len && blob_exp_len == exp_len)
    std::memcpy(exp, b + 1 + blob_state, exp_len);
}

}  // namespace

extern "C" {

MemSlotSource mem_slot_source(const Device* dev, uint8_t slot) {
  const mem_state* m = static_cast<const mem_state*>(dev->self);
  slot &= 3;
  const auto base = static_cast<uint16_t>(slot << 14);
  MemSlotSource out{MEM_SLOT_RAM, 0};
  if (lower_rom_serves(m, base)) {
    if (m->cart) {
      out.kind = MEM_SLOT_CART;
      out.number = cart_image_page(m, m->cart_lower);
    } else {
      out.kind = MEM_SLOT_LOWER_ROM;
    }
    return out;
  }
  if (slot == 3 && upper_rom_on(m)) {
    if (m->cart && !m->roms[m->rom_select]) {
      out.kind = MEM_SLOT_CART;
      out.number = cart_image_page(m, m->cart_upper);
    } else {
      // An unpopulated number falls back to the built-in ROM (mem_read).
      out.kind = MEM_SLOT_UPPER_ROM;
      out.number = m->roms[m->rom_select] ? m->rom_select : 0;
    }
    return out;
  }
  // The register page claims &4000-&7FFF over RAM (it rides /RAMDIS, so a
  // ROM overlay above still wins).
  if (slot == 1 && m->asic && asic_page_armed(m->asic)) {
    out.kind = MEM_SLOT_ASIC;
    return out;
  }
  // Banking is inert without an expansion (banked_ptr).
  const uint8_t cfg =
      m->expansion ? static_cast<uint8_t>(m->ram_config & 7) : 0;
  out.number = kBankTable[cfg][slot];
  return out;
}

size_t mem_state_size(void) { return sizeof(mem_state); }

Device mem_init(void* storage) {
  mem_state* m = new (storage) mem_state();
  mem_reset(m);
  return Device{m,        "memory", mem_tick, mem_reset, mem_dev_state_size,
                mem_save, mem_load};
}

void mem_peek(const Device* dev, MemRegs* out) {
  const mem_state* m = static_cast<const mem_state*>(dev->self);
  out->rom_config = m->rom_config;
  out->ram_config = m->ram_config;
  out->ram_ext = m->ram_ext;
  out->rom_select = m->rom_select;
}

void mem_attach_rom(const Device* dev, uint8_t n, const uint8_t* data) {
  mem_state* m = static_cast<mem_state*>(dev->self);
  m->roms[n] = data;
  m->fast_dirty = 1;
}

void mem_attach_expansion(const Device* dev, uint8_t* buf, size_t len) {
  mem_state* m = static_cast<mem_state*>(dev->self);
  m->expansion = buf;
  m->expansion_len = len - (len % 0x10000);  // whole 64K banks only
  if (m->expansion_len == 0) m->expansion = nullptr;
  m->fast_dirty = 1;
}

// RMR2 as last written (0xA0 | membank << 3 | the cartridge page); the
// register-page membank (3) is the ASIC's page_on, which the caller adds.
uint8_t mem_cart_rmr2(const Device* dev) {
  const mem_state* m = static_cast<const mem_state*>(dev->self);
  return static_cast<uint8_t>(0xA0 | (m->cart_lower_slot << 3) |
                              (m->cart_lower & 7));
}

// Plus (6128+): overlay the low/high ROM windows with a parsed CPR image of
// `bytes` (caller-owned, 16K banks). Enables cartridge banking; boots low=bank0
// (OS), high=bank1 (BASIC). len==0 clears it (back to a plain ROM machine).
void mem_load_cartridge(const Device* dev, const uint8_t* image, size_t bytes) {
  mem_state* m = static_cast<mem_state*>(dev->self);
  m->cart = bytes >= 0x4000 ? image : nullptr;
  m->cart_banks = m->cart ? static_cast<int>(bytes / 0x4000) : 0;
  m->cart_lower = 0;
  m->cart_upper = 1;
  m->cart_block = 0;
  m->xpr_rd_prev = m->xpr_hold = 0;
  m->fast_dirty = 1;
}

uint8_t mem_cart_block(const Device* dev) {
  return static_cast<const mem_state*>(dev->self)->cart_block;
}

int mem_cart_banks(const Device* dev) {
  return static_cast<const mem_state*>(dev->self)->cart_banks;
}

// PicoGX: plug (a host-owned 16K save buffer) or unplug (nullptr).
void mem_attach_picogx(const Device* dev, uint8_t* save16k) {
  mem_state* m = static_cast<mem_state*>(dev->self);
  m->pgx_save = save16k;
  pgx_power_on(m);
}
void mem_picogx_set_busy_frames(const Device* dev, uint16_t frames) {
  self_of(dev->self)->pgx_busy_frames = frames;
}
void mem_picogx_frame(const Device* dev) {
  mem_state* m = self_of(dev->self);
  if (m->pgx_busy) m->pgx_busy--;
}
uint32_t mem_picogx_commits(const Device* dev) {
  return static_cast<const mem_state*>(dev->self)->pgx_commits;
}
void mem_picogx_peek(const Device* dev, PgxRegs* out) {
  const mem_state* m = static_cast<const mem_state*>(dev->self);
  out->seq = static_cast<uint8_t>(m->pgx_seq);
  out->mode = static_cast<uint8_t>(m->pgx_mode);
  out->wpos = m->pgx_wpos;
  out->busy = m->pgx_busy;
  out->commits = m->pgx_commits;
}

// Intra-chip: the ASIC handle whose asic_unlocked() gates the RMR2 low-ROM
// remap (the low-ROM bank select is invisible until the register page is
// knocked open).
void mem_attach_asic(const Device* dev, const Device* asic) {
  static_cast<mem_state*>(dev->self)->asic = asic;
}

void mem_load_lower_rom(const Device* dev, const uint8_t* data, size_t len) {
  mem_state* m = static_cast<mem_state*>(dev->self);
  len = std::min(len, sizeof(m->lower_rom));
  std::memcpy(m->lower_rom, data, len);
}
void mem_load_upper_rom(const Device* dev, const uint8_t* data, size_t len) {
  mem_state* m = static_cast<mem_state*>(dev->self);
  len = std::min(len, sizeof(m->upper_rom));
  std::memcpy(m->upper_rom, data, len);
}
void mem_write_ram(const Device* dev, uint16_t addr, uint8_t val) {
  static_cast<mem_state*>(dev->self)->ram[addr] = val;
}
uint8_t mem_read_ram(const Device* dev, uint16_t addr) {
  return static_cast<const mem_state*>(dev->self)->ram[addr];
}

uint8_t mem_peek_cpu(const Device* dev, uint16_t addr) {
  return mem_read(static_cast<mem_state*>(dev->self), addr);
}

int mem_peek_opcode(const Device* dev, uint16_t addr, uint8_t* op) {
  const auto* m = static_cast<const mem_state*>(dev->self);
  if (m->cart) {
    const bool switches =
        m->cart_banks > kXprBlockBanks && (addr & 0x3FFF) >= 0x3FFD;
    const bool saving = m->pgx_save && (m->pgx_mode != PgxMode::Normal ||
                                        m->pgx_seq != PgxSeq::Idle);
    if ((switches || saving) && cart_bank_of(m, addr) == 0) return 0;
  }
  *op = mem_peek_cpu(dev, addr);
  return 1;
}

void mem_poke_cpu(const Device* dev, uint16_t addr, uint8_t val) {
  // The banked RAM byte, never ROM — exactly like a real mreq write.
  *banked_ptr(static_cast<mem_state*>(dev->self), addr) = val;
}
uint8_t mem_peek_ram(const Device* dev, uint16_t addr) {
  // Read counterpart of mem_poke_cpu: same banked_ptr resolution, so a peek and
  // a poke at the same address always refer to the same physical byte.
  return *banked_ptr(static_cast<mem_state*>(dev->self), addr);
}

void mem_peek_cpu_range(const Device* dev, uint16_t addr, uint8_t* dst,
                        size_t len) {
  mem_state* m = static_cast<mem_state*>(dev->self);
  copy_view(m, addr, dst, len, /*rom_overlays=*/true);
}

void mem_peek_ram_range(const Device* dev, uint16_t addr, uint8_t* dst,
                        size_t len) {
  mem_state* m = static_cast<mem_state*>(dev->self);
  copy_view(m, addr, dst, len, /*rom_overlays=*/false);
}

const uint8_t* mem_lower_rom(const Device* dev) {
  return lower_rom_ptr(static_cast<const mem_state*>(dev->self));
}

const uint8_t* mem_upper_rom(const Device* dev, uint8_t n) {
  const mem_state* m = static_cast<const mem_state*>(dev->self);
  return upper_rom_ptr(m, n, plus_upper_page(n));
}

uint8_t mem_fast_read(const Device* dev, uint16_t addr) {
  mem_state* m = static_cast<mem_state*>(dev->self);
  if (m->fast_dirty) fast_rebuild(m);
  const int bank = m->rd_cart[addr >> 14];
  uint8_t v = m->rd_bank[addr >> 14][addr & 0x3FFF];
  const PgxMode mode = m->pgx_mode;  // before this read's command step
  if (m->pgx_save && bank >= 0) v = pgx_access(m, bank, addr & 0x3FFF, v);
  if (m->cart_banks > kXprBlockBanks && bank == 0)
    xpr_switch(m, bank, addr & 0x3FFF, mode);  // after the byte is taken
  return v;
}

void mem_fast_write(const Device* dev, uint16_t addr, uint8_t val) {
  mem_state* m = static_cast<mem_state*>(dev->self);
  if (m->fast_dirty) fast_rebuild(m);
  m->wr_bank[addr >> 14][addr & 0x3FFF] = val;
}

int32_t mem_fast_write_off(const Device* dev, uint16_t addr) {
  mem_state* m = static_cast<mem_state*>(dev->self);
  if (m->fast_dirty) fast_rebuild(m);
  const uint8_t* p = m->wr_bank[addr >> 14] + (addr & 0x3FFF);
  // uintptr arithmetic: expansion banks live in a caller-owned buffer, so a
  // plain pointer difference against `ram` would be UB across objects.
  const uintptr_t off =
      reinterpret_cast<uintptr_t>(p) - reinterpret_cast<uintptr_t>(m->ram);
  return off < 0x10000 ? static_cast<int32_t>(off) : -1;
}

void mem_fast_io_write(const Device* dev, uint16_t port, uint8_t val) {
  mem_io_write_decode(static_cast<mem_state*>(dev->self), port, val);
}

const uint8_t* mem_video_ram(const Device* dev) {
  return static_cast<const mem_state*>(dev->self)->ram;
}

}  // extern "C"
