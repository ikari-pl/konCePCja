# ASIC (Plus / 6128+) — Device spec (DESIGN DRAFT — implementation pending, bead filed)

The Amstrad Plus ASIC integrates the classic chipset (Gate Array + CRTC +
gating logic) into one chip and supersets it: a 12-bit analogue palette,
16 hardware sprites, pixel-smooth scrolling, a hardware split screen, a
programmable raster interrupt with an IM2 vector, and a 3-channel DMA sound
sequencer. The behavioural oracle is `src/asic.cpp` — and unlike the 2026
peripherals re-expressed this session, **this one is a real replacement +
delete** (`asic.cpp` is in the ledger's §1 deletion path; it reaches into
the legacy `GateArray`/`CRTC`/`PSG` globals and dies with them). So this
spec describes a *chipset variant*, not an expansion Device: on `model=3`
the classic GA/CRTC/video Devices enter Plus mode and a new `src/hw/asic`
Device joins the board; on models 0-2 nothing changes.

## 1. Bus connections

On the Plus, `Bus.dma` carries a list read and the AY handover state.
`Bus.ay_dma` reserves the AY lines for the next master cycle.

| ASIC function | Wiring |
|---|---|
| Register page overlay (`&4000-&7FFF` when unlocked) | `cpu.romdis` + `cpu.ramdis` + the memory Device's one-tick write latch (multiface-device.md §1, memory-device.md §4b) |
| DMA sound — RAM read | `DmaBus` (`addr`, `fetch`, `data`) through the memory Device’s banked read path |
| DMA sound — PSG write | `AyBus` (`bdir`/`bc1`/`da`), the ASIC as a **second master** alongside the PPI, claimed with `ay_dma` |
| Programmable raster + DMA interrupts | `cpu.irq` (wired-OR) |
| IM2 vectored interrupt | ASIC drives `cpu.data` during the IACK cycle (`m1`+`iorq`) |
| Split screen / scroll / sprites / palette | **internal to the video pixel path** — no board bus (see §3) |

- **`AyBus` has two masters.** The ASIC waits for a gap in CPU access to
  the PPI (A11 low), then asserts `ay_dma` one cycle before driving
  `bdir`/`bc1`/`da`. It keeps the claim through the penultimate command.
  The PPI yields those lines while the committed claim is high, continues
  to drive `kbd_row`, and latches CPU writes for release. Each DMA command
  carries `dma.ay_drive`. A Port A input read during a command returns
  `dma.held_da`, the last CPU input. The PSG processes each command once
  and preserves the CPU's strobe history across the transfer.
- **The video seam is Device-internal, not a bus.** Sprites, the 12-bit
  palette, split and scroll all live inside the video pixel stage. That
  stage needs a genuine new internal structure (§3), but it is *not* a
  board-level line — the video Device reaches the ASIC's sprite/palette
  state through an attach reference, exactly as `video_attach` already takes
  the `gate_array` Device for `ink`/`mode`.

## 2. Unlock and the register page

The ASIC's registers are unmapped until a **17-byte knock sequence** —
`00 00 FF 77 B3 51 A8 D4 62 39 9C 46 2B 15 8A CD`
(`asic_poke_lock_sequence`, `asic.cpp:62`) — is written to the CRTC
register-select port (`&BCxx`; verify the exact caller port during
implementation). The Device watches those committed I/O writes and runs the
same lock/unlock FSM the oracle does (the sequence-minus-last-byte *locks*;
a full match plus one more byte *unlocks*).

**Unlocking alone does NOT map the register page.** The knock only *enables*
the secondary ROM-mapping register (RMR2); the CPU must then *page the register
page in*. RMR2 is a Gate-Array function-2 I/O write (`&7Fxx`, data `10xxxxxx`)
with bit 5 set, honoured only while unlocked. It carries two fields: the **page
field (bits 0-2)** selects which cartridge 16K page to map, and the **membank
field (bits 4-3)** selects the **16K CPU slot** it maps into:

| membank | maps the low-ROM cartridge page into | notes |
|---------|--------------------------------------|-------|
| 0 | `&0000-&3FFF` | the classic lower-ROM slot |
| 1 | `&4000-&7FFF` | |
| 2 | `&8000-&BFFF` | |
| 3 | — | maps the **ASIC register page** into `&4000-&7FFF` (`page_on`); the low ROM falls back to slot 0 |

Only the selected slot carries the cartridge page — the other low slots show
RAM (the memory Device applies the low ROM at `cart_lower_slot`, not always at
`&0000`, mirroring the legacy `memory_set_read_bank(lower_ROM_bank, …)`). The
membank slot is honoured only while the lower ROM is enabled (`rom_config bit2
== 0`). (Forcing the page to `&0000` regardless of membank crashed Burnin'
Rubber on race start: its RAM-LAM restart `OUT 0xB6` = membank 2, page 6 parks
the cartridge at `&8000` while the CPU fetches a `RET` from RAM at `&004E`;
forcing page 6 to `&0000` made that fetch hit cartridge data and the Z80 ran off
into a low-memory data table. See memory-device.md and test/hw/asic_test.cpp
`Rmr2MembankSelectsLowRomSlot`.)

Games unlock the ASIC to use splits/palette/sprites but page the register page
back *out* (membank ≠ 3) to bulk-copy data through `&4000-&7FFF` into RAM
without scribbling the ASIC registers — so the register-page overlay gates on
`page_on`, which only an unlocked RMR2 write changes. (Overlaying
whenever merely unlocked — let Burnin' Rubber's title-screen bulk copy hit the
DMA control at `&6C0F`, spuriously enabling DMA whose INT flags derailed the
game; the `page_on` gate is the fix.)

The lock guards RMR2, not the page: when the ASIC is locked again with the page
in, the page stays visible, and cannot be paged out until the next unlock
(Arnold V specs, notes on the lock sequence).

While paged in, the register page overlays RAM at `&4000-&7FFF` —
the `romdis`/`ramdis` overlay pattern (reads answer from the register page or its
RAM mirror, writes land in the Device and are vetoed on the internal RAM via the
one-tick latch). Reads are one-per-access, edge-latched (the FDC data-register
discipline).

Register map (`asic_register_page_write`, offsets within the page):

| Range | Contents |
|---|---|
| `&4000-&4FFF` | 16 sprites × 16×16 pixels, 4-bit palette index (0 = transparent); a read gives the 4 bits with the upper nibble 0, whatever was written (GX4000, `test/hw/carts/sprram_readback`) |
| `&6000-&607F` | sprite attributes, 8 bytes each: X (**10-bit**, 0-1023 / -256..+767 signed), Y (9-bit), magnification (×0/1/2/4 per axis) — cpctech cpcplus; bytes 5-7 write the magnification too (GX4000) |
| `&6400-&643F` | palette: 32 entries × 2 bytes, 12-bit RGB (`RRRR_BBBB`, `0000_GGGG`). A classic Gate Array ink (`&7Fxx`) lands in the same entry and reads back here, with the CPC's half level as 6 (CPCWiki, "ASIC colour": `&44` = `#006`) |
| `&6800` | programmable raster interrupt scanline, compared with the CRTC's row and raster (`VC << 3 \| RC & 7`, crtc-device.md §7c) |
| `&6801` | split-screen scanline, compared the same way, in 8 bits: of 312 lines, 55 is the last one (311) too, and a split there gives the next frame its start address instead of R12/R13 (GX4000) |
| `&6802-&6803` | split-screen display address (14-bit MA base) |
| `&6804` | soft scroll: H delay (bits 0-3), V offset (bits 4-6), extend-border (bit 7) |
| `&6805` | IM2 interrupt vector: `(vector & 0xF8) \| source`. On the IACK the low 3 bits carry the source — raster=6, DMA ch0=4, ch1=2, ch2=0 — chosen by priority raster > ch2 > ch1 > ch0 (cpcwiki ASIC). Real HW has the "Plus Vectored Interrupt Bug" (raster ack sometimes drives 4); we drive the intended value. |
| `&6808-&680F` | analogue joystick inputs (host-fed; low priority) |
| `&6C00-&6C0B` | DMA per channel: source address (word-aligned) + prescaler |
| `&6C0F` | DCSR: enable ch0/1/2 = bits 0/1/2; INT flags ch0/1/2 = bits 6/5/4; raster INT = bit 7 (cpcwiki). NB: bit 7 live-readback + full per-channel readback test are a scoped gap (beads-t3t7). |

What the CPU reads is not always what was written (GX4000, a photo of a table
of both). A sprite's bytes 0-3 give X low, X high (2 bits), Y low, Y high (`00`
or `FF`), and bytes 4-7 the same four again, not the magnification. The second
byte of a colour has its upper nibble 0. `&6800-&6807` do not read back: the
GX4000 gave bytes unrelated to those written, the Device gives 0. `&6808-&680F`
with nothing connected give `3F 3F 3F 3F 3F 00 3F 00`. All of `&6C00-&6C0F`
give the DCSR. `asic_page_peek` still shows the bytes as written.

**Reset.** The registers the Arnold V specs give a power-on reset go to 0: PRI
(`&6800`), the split line, the soft scroll (`&6804`) and every sprite's
magnification, with the DMA enables and flags. The others are undefined there
and keep what they held.

## 3. The video half — the real work

**Status (increment B-1, implemented):** the 12-bit palette path and the
per-beam sprite-compositing seam are live in `src/hw/video`
(`video_attach_asic`, `render_char_plus`). When the ASIC is plugged the pixel
path composites the 16 hardware sprites per beam pixel and maps the winning
index through the 32-entry 12-bit palette, with unprogrammed entries falling
through to the classic ink colour (one palette RAM, `asic_set_palette`
semantics). Sprite attributes + palette are latched once per scanline so
mid-frame register changes act like a raster split. **Split screen (increment
B-2, implemented):** the CRTC reads the split line and address from the ASIC
at display end on each scanline. A match sets the base for the next line.
The base then advances by R1 per row (matching the legacy
`crtc.cpp` sl_count/next_addr behaviour). **Soft scroll (increment B-3,
implemented):** the CRTC latches vertical scroll at scanline start.
`advance_vscroll` tracks the difference between displayed and beam rows.
`vscroll_fetch` applies it to the address and raster on the video bus
(see [the CRTC device](crtc-device.md)). Horizontal scroll lives in the video
Device (`render_char_plus` shifts the background pens right, pulling the reset
carry from a one-cell history at the left edge, leaving sprites unscrolled).
This completes the Plus video half.

Our current pixel path (video-device.md) goes byte → pen index → RGB in one
pass: the video Device consumes the GA's `RamBus` fetches and maps pens
through the GA's `ink[17]` (5-bit hardware colours) via `vid_hw_rgb`. The
ASIC breaks three assumptions, and each maps to a concrete change:

- **12-bit palette.** The `ink` table of 5-bit indices becomes 32 entries of
  12-bit RGB held in ASIC state. In Plus mode the video Device reads the
  palette from the ASIC Device (attach reference) instead of `vid_hw_rgb`.
- **Sprites → a pixel-index compositing seam.** This is the one new internal
  structure. The video Device's per-pixel emit must, in Plus mode, produce a
  **background pixel index** first, then composite any sprite pixel covering
  this beam position (16 sprites, per-axis magnification, transparency on
  index 0, priority high-to-low), then map the winning index through the
  12-bit palette. The oracle's `asic_draw_sprites` runs as a whole-frame
  post-pass over the surface; the pin-level model composites per beam pixel
  as the raster scans (so raster-split sprite tricks work). The seam is
  internal to the video Device — no `VidBus` field is added.
- **Split screen and soft scroll.** The last displayed character samples
  both registers (HCC = R1 − 1). The Fast tier stops its batch there.
  A later write first affects the next decision. For R1 = 0 the emulator
  uses the first character, and for R1 > R0 it uses the final character of
  the line. Those two cases still need hardware measurements. Horizontal
  scroll shifts the pixels. Vertical scroll changes the fetch address and
  raster on the video bus.

## 4. DMA sound

**Status (increment C, implemented):** live in `src/hw/asic` (`dma_service` +
the `DmaPhase` FSM). Each byte of the list takes a request on `DmaBus` and
a reply from the memory Device. It resolves the bank and commits any pending
CPU write before reading the byte (memory-device.md §4b). The ASIC writes
the PSG over `AyBus` (§1) without raising `cpu.busrq`. A
GX4000 runs a timed loop at the same speed with the DMA playing or not (a
test cartridge); taking the CPU's bus for the fetches cost it about 1.6% of
its time (`FastTierMachine.PlusDmaTakesNoTimeFromTheCpu`). The fetch phases
are kept as timing, so the DMA's interrupt lands where it did. Two deviations from the
`src/asic.cpp` oracle, both toward real hardware: LOOP **decrements** the loop
counter (the oracle omits it, near issue #40), so `REPEAT NNN` runs the block
NNN times (GX4000), and REPEAT remembers the
instruction **after** it. The DMA INT flag is set + mirrored in the DCSR here;
raising `cpu.irq` from it is increment D.

Three channels, each a tiny 16-bit-instruction sequencer clocked once per
scanline after the HSYNC leading edge (timed off `VidBus.hsync` edges —
`asic_dma_cycle`). Per enabled, non-paused channel: fetch a 16-bit word from
RAM at the channel's source address (through the current RAM bank config),
decode and execute — `LOAD R,DD` (write PSG register R), `PAUSE N`
(× `prescaler+1`), `REPEAT NNN` / `LOOP`, `INT` (raise the channel's
interrupt), `STOP`, `NOP` (the last four OR-combinable) — then advance the
source address and mirror it + the DCSR back into the register page.

Pin-level shape: the ASIC reads its lists beside the CPU, claims the AY bus
(`ay_dma`) between the CPU's PPI cycles, and drives the PSG over `AyBus` in
its slot (§1's second-master rule). The CPU is never stalled.

## 5. Interrupts

**Status (increment D, implemented):** live in `src/hw/asic` (`asic_irq`). At
each HSYNC rise the ASIC looks at `VidBus.raster` (the CRTC, which holds the
counters, compares them with `pri_line`) and on a match asserts `cpu.irq`
(wired-OR), so the interrupt comes as HSYNC begins on that line (measured on a GX4000:
`test/hw/carts/raster_phase`); a DMA `INT` opcode asserts it too. On the CPU's
interrupt-acknowledge cycle (`m1`+`iorq`) the ASIC drives `cpu.data` with
`int_vector` — the Z80 already latches that as the IM2 vector low byte — and
clears its sources. The Gate Array defers its fixed 52-line interrupt to the
ASIC whenever PRI is active (`ga_attach_asic` + `asic_vid_pri_active`), so the
two never double-fire. This closes the last functional gap; the `src/asic.cpp`
oracle is now fully superseded (ledger §1 delete).


- **Programmable raster (PRI):** the ASIC takes the match off
  `VidBus` and asserts `cpu.irq` at the HSYNC rise of the `pri_line` (&6800)
  scanline instead of the classic GA's fixed 52-line cadence. In Plus mode the GA's interrupt counter defers to
  the ASIC's programmable one.
  Bit 4 of the mode/ROM register (MRER) drops a programmable interrupt that is
  waiting, as it does the 52-line one.
- **52-line interrupt (PRI = 0):** the Gate Array still counts it, but the ASIC
  answers its acknowledge as the raster source: vector `| 6`, DCSR bit 7, ahead
  of a waiting DMA interrupt (`asic_raster_request`, called by the Gate Array
  as it sees the acknowledge). The ASIC always supplies a vector, locked or not.
- **DMA channel INT:** an `INT` instruction raises `cpu.irq` and sets the
  channel's DCSR flag.
- **IM2 vector:** on the interrupt-acknowledge cycle (`m1`+`iorq`), the ASIC
  drives `cpu.data` with `interrupt_vector` so the Z80 in IM2 dispatches
  through the vector table. (The oracle leaves this unimplemented,
  `asic.cpp:384-389` — this spec specifies it.)

## 6. Board composition and media

`model=3` assembles a different board: GA, CRTC and video Devices enter Plus
mode (12-bit palette, ASIC CRTC registers, sprite compositing) and the
`src/hw/asic` Device is `board_add`ed to own the register page, the DMA
sequencer and the interrupt logic. Models 0-2 assemble exactly today's
board. The Plus boots from **cartridge** — CPR media is a caller-owned ROM
image mapped into the ROM banks (media handling like the AMSDOS/MF2 ROM
attach, not wiring); the classic lower/upper ROM split is replaced by the
cartridge's 32×16K banks.

## 7. State, serialization, host API

The KCDV board format v4 saves the DMA request, reply and AY handover on
the committed bus. A v3 load ignores the former padding byte and transfers
any pending CPU-bus DMA fetch or response onto the dedicated port.

Device state (serialized): lock FSM + position, the register page contents
(sprites, palette, config, scroll, split, PRI, vector), the three DMA
channels (source/loop address, prescaler, enabled, paused, loop counter,
interrupt), interrupt vector. Live wiring (never serialized): the cartridge
ROM image. Host-fed (like the RTCs / mouse): the analogue joystick inputs at
`&6808`. Host API sketch: `asic_state_size/init/peek`, `asic_attach_cpr`,
`asic_set_analogue(dev, axis, value)`; `Sf2Regs`-style `AsicRegs { locked,
raster_line, dma_active }`.

## 8. Open questions (resolve during implementation)

- The exact I/O port carrying the unlock knock (assumed `&BCxx` CRTC
  register-select — confirm against the `asic_poke_lock_sequence` caller).
- The precise value read on a physical Plus when a Port A input strobe
  overlaps a DMA write. The model holds the preceding input (§1).
- Sprite/border geometry edge cases the oracle marks TODO (`asic.cpp:470` —
  border width vs CRTC R1/R2/R6); pin them against real Plus output.

## Batch contract (RunTier::Fast)

- **Raster events (per scanline)**: the PRI compares the CRTC's frame_line
  at each HSYNC rise, the split screen consumes the frame_line events; the
  PRI contributes to the scheduler's
  `next_irq_at` horizon (wired-OR with the GA — the scheduler owns the OR).
- **DMA sound**: executed as ONE burst per HSYNC event (the documented
  model, §4, and the legacy oracle's behavior): fetch/decode/execute the
  channels' instructions for that scanline, forwarding PSG register LOADs as
  AY events (catch the PSG up first). PAUSE/REPEAT counters are exact
  per-scanline arithmetic. The burst takes no CPU time.
- **Register page**: map/unmap (RMR2) are banking events (memory-device.md
  §batch rebuilds the tables + /RAMDIS veto); page WRITES catch the video
  renderer up first (palette/sprite/config are raster-trick state), then
  decode-once (the pgwr edge is natural at event granularity). The unlock
  knock consumes CRTC-select I/O write events.
- Bestiary audit: class (a) — decode_write publishes state read by
  video/CRTC/mem: discharged by catch-up-before-apply ordering; class (b) —
  DMA pause counters are exact per-scanline math; class (d) — /RAMDIS keys
  on the page state at the event, one truth shared with the memory seam.

Implementation (F7): the register page, PRI, split/scroll, palette, sprites
and the unlock knock run under RunTier::Fast as events — `asic_fast_io_write`
(knock/classic-palette/RMR2, asic_tick's three iorq-write arms),
`asic_fast_mem_read/write` (the &4000-&7FFF overlay: one decode per access,
RAM vetoed), `asic_raster_request` (the PRI, from the chain view's
HSYNC rise; CPU-visible at rel T-state 4k+1 like every chain edge, and the
rise on the PRI's line is a stop of `crtc_irq_horizon_chars`),
`asic_batch_int_ack` (the IM2 vector by priority + source clear, returned
through Z80BatchIO.int_ack), `asic_batch_set_sync` (handover shadows). The
compositor batches through the shared `render_cell_plus` with the same
per-scanline `plus_refresh_line` snapshot — catch-up-then-apply preserves
its per-cycle snapshot timing exactly.

Sound DMA runs on the per-cycle board. The Fast tier starts a batch
only when the sequencer is idle. A mapped write enabling a channel
returns control to the board at T1 of the write itself. The Z80 retains
the pending bus cycle and its micro-op index. All previous video characters
are complete. If HSYNC is already high, this line's DMA opportunity has
passed. The control write and the rest of the instruction run on the board.
`PlusCartBoot.DmaStepCartFastTierMatchesWake` checks the resulting colour
boundaries in the DMA timing cartridge.

ORACLES: PlusCartBoot.FastTierMatchesWakeIncludingAudio (boot→menu→F2→title,
fb per frame + concatenated audio), PlusCartBoot.RasterPhaseCartFastTierMatchesWake
(the PRI at the HSYNC rise, `test/hw/carts/raster_phase`), the Plus bench
CKSUM.
