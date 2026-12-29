# CRTC (HD6845S) — sub-cycle, pin-level Device simulation reference

Language-neutral spec for the sub-cycle CRTC **Device** (`src/hw/crtc`), companion to
`z80.md` and `gate-array-device.md`. For real-chip detail see the hardware reference
`docs/hardware/crtc.md`; **this** doc is the spec the Device code follows — the
character-timing engine that generates HSYNC/VSYNC/DISPEN and the MA/RA video address.

Scope: the **timing core** (§2–§5) first — the counters and the HSYNC/VSYNC/DISPEN/MA/RA
outputs, validated against the standard CPC register set (§6). CRTC types 0/1 first;
the type-specific quirks (§7) follow. Rendering/palette is the Gate Array + video
backend's job, not the CRTC's.

---

## 1. Role and bus position

- Clocked at **1 MHz** (`clk.crtc`, one tick per character = 1 µs).
- Drives the **video bus** `vid`: `hsync`, `vsync`, `dispen` (display enable), `raster`
  (Plus: `&6800` matches this scanline, valid as HSYNC rises),
  `ma` (14-bit memory address), `ra` (row/raster address).
- The Gate Array counts its `hsync` for the 300 Hz raster interrupt and its `vsync` for
  the frame resync (see gate-array-device.md §4); the video backend uses `ma`/`ra`/
  `dispen` to fetch and render.
- Programmed by the CPU via I/O: **select register** with a write to `&BCxx`
  (`A14=0,A13=0` … port `0xBC`), **write the value** to `&BDxx` (`0xBD`). Read-back of
  R14–R17 via `0xBE`/`0xBF` on some types.

---

## 2. Registers (R0–R17)

| Reg | Name | Unit | Std CPC | Meaning |
|---|---|---|---|---|
| R0 | Horizontal Total | chars−1 | 63 | line = R0+1 = 64 chars = 64 µs |
| R1 | Horizontal Displayed | chars | 40 | active chars per line |
| R2 | Horizontal Sync Position | chars | 46 | HSYNC starts here |
| R3 | Sync Widths | — | 0x8E | low nibble = HSYNC width (chars) = 14; high nibble = VSYNC width (lines) = 8 |
| R4 | Vertical Total | rows−1 | 38 | frame = (R4+1) char rows (+ R5) |
| R5 | Vertical Total Adjust | scanlines | 0 | extra scanlines after the last row |
| R6 | Vertical Displayed | rows | 25 | active char rows |
| R7 | Vertical Sync Position | rows | 30 | VSYNC starts at this char row |
| R8 | Interlace/skew | — | 0 | (type-dependent; ignore for now) |
| R9 | Max Raster Address | scanlines−1 | 7 | scanlines per char row = R9+1 = 8 |
| R10/R11 | Cursor start/end raster | — | — | cursor (text mode; CPC rarely uses) |
| R12/R13 | Display Start Address hi/lo | — | 0x30,0x00 | base MA (screen at 0xC000 → MA 0x3000) |
| R14/R15 | Cursor Address hi/lo | — | — | cursor position |
| R16/R17 | Light Pen hi/lo | — | RO | latched on light-pen strobe |

Standard CPC screen: 64 µs line × 312 lines = 20 ms = **50 Hz**; 39 rows × 8 scanlines
= 312 (R4=38 → 39 rows, R9=7 → 8 scanlines, R5=0). Active area 40×25 chars × 8 = 200
scanlines = the 320×200-ish display.

---

## 3. The counter engine (per 1 MHz character tick)

Three nested counters, all advancing off `clk.crtc`:

- **Horizontal char counter `hcc`** (0..R0): `hcc++` each tick; at `hcc == R0` it wraps
  to 0 on the next tick and triggers a **new scanline** (advance `vcc`/`ra`).
- **Raster counter `ra`** (0..R9): advances each scanline; at `ra == R9` it wraps to 0
  and triggers a **new character row** (advance `crow`).
- **Character-row counter `crow`** (0..R4): advances each char row; at `crow == R4`
  (after its last raster line, plus R5 adjust scanlines) it wraps to 0 → **new frame**.
- **Vertical total adjust**: after `crow` passes R4, `R5` extra scanlines run before the
  frame restarts (fine 312-line tuning). The counters go on through them (§7c).

A **scanline = R0+1 char ticks**; a **char row = (R9+1) scanlines**; a **frame =
(R4+1) char rows + R5 scanlines**.

---

## 4. HSYNC / VSYNC / DISPEN

- **HSYNC**: asserted while `hcc` is in `[R2, R2 + hsync_width)` where hsync_width =
  `R3 & 0x0F` characters (0: none on types 0 and 1, 16 on types 2 and 3).
- **VSYNC**: asserted starting when `crow` first reaches R7 (at `ra==0`), for
  `vsync_width` scanlines (`R3 >> 4` on types 0 and 3, a fixed 16 on types 1 and 2, §7). The Gate Array only needs the VSYNC **rising edge**.
- **DISPEN** (display enable): two latches, not a live comparison. The side border
  begins at the character where `hcc == R1` and lasts to the line's end; the border
  below the picture begins where `crow == R6` and lasts to the frame's end. So R1 or R6
  written below the counter is not met in that line or frame, and written back up
  does not end a border that has begun (ACCC 17.1, 18.2). DISPEN is up while neither
  latch is set.

---

## 5. MA / RA video address

- **RA** output = `ra` (the raster counter, 0..R9) — which of the 8 scanlines of the
  char row is being fetched.
- **MA**: a per-character linear address. At the **start of each char row**, MA reloads
  to `row_base`; MA increments once per displayed character across the line. `row_base`
  starts at the Display Start Address (R12<<8 | R13) at the top of the frame (type 2 takes
  it earlier, §7c). The next
  row's address is taken from MA as `hcc` meets R1 on the row's last scanline, so
  successive rows are R1 chars apart; a line that never meets R1 (R1 > R0) shows the
  same row again (ACCC 17.1).
- The CPC maps MA→RAM address non-linearly (MA bits + RA bits form the address:
  `addr = (RA & 7)<<11 | (MA & 0x3FF)<<1 | …`) — that mapping lives in the video fetch,
  not the CRTC; the CRTC just emits MA and RA. (Cross-ref hw-spec.md §3.1 MA/RA mapping.)

---

## 6. Verification

With the standard CPC register set (R0=63,R1=40,R2=46,R3=0x8E,R4=38,R5=0,R6=25,R7=30,
R9=7,R12=0x30,R13=0):
- One scanline is exactly **64 char ticks (64 µs)**.
- One frame is exactly **312 scanlines (20 ms → 50 Hz)**.
- HSYNC fires once per scanline at char R2, width `R3&0xF`.
- VSYNC fires once per frame at char row R7.
- **Integration**: feed this CRTC's `hsync`/`vsync` to the Gate Array (replacing the
  synthetic stub) and confirm the GA produces exactly **6 raster interrupts per frame**
  (312/52) → 300 Hz, and the VSYNC resync lands. This is the CRTC↔GA↔Z80 loop at real
  CPC frame timing.
- MA/RA: check the active-area address sequence for the first row matches
  `row_base + 0..R1-1`, and row N starts at `base + N*R1`.

---

## 7. CRTC types 0–3 (IMPLEMENTED — program-visible differences)

The CPC shipped with different 6845 variants; `crtc_set_type(0..3)` selects which is
"soldered in" (a hardware strap — persists across reset; default 0). Decode reminder:
A14 low selects the chip, A9..A8 the function (0 = &BCxx select, 1 = &BDxx write,
2 = &BExx, 3 = &BFxx). R0–R15 writable; R16/17 (light-pen) read-only on every type.
Modeled differences (ACCC is Longshot's Amstrad CPC CRTC Compendium, version 1.11):

| Behaviour | 0 HD6845S | 1 UM6845R | 2 MC6845 | 3 AMS40489 |
|---|---|---|---|---|
| &BFxx register read | R12–R17 | R14–R17; R31→0xFF | R14–R17 | register number & 7: 0/1 = R16/R17, 2/3 = status 1/2, 4–7 = R12–R15 |
| &BExx function | none (floats 0xFF) | **status**: bit5 = vertical blanking (the border below the picture has begun) | none (floats) | second register-read port |
| R3 VSYNC width (bits 7..4) | programmed (0→16) | **fixed 16** | **fixed 16** | programmed (0→16) |
| R3 HSYNC width 0 | **no HSYNC** (no GA interrupts) | no HSYNC | treated as 16 | treated as 16 |
| R8 DISPTMG skew (bits 5..4) | 0..2 char delay; 3 = display off | ignored | ignored | as type 0 |

The two status registers of type 3 mark single characters of a line or a frame (last
character, R0/2, R1−1, R2, R2+R3, the ends of the frame, the picture and the row before
VSYNC, a timer of 16 frames…): ACCC 21.3.4, `asic_status1` / `asic_status2`.

Unreadable registers read 0. The skew delays only the display **enable** — MA is not
shifted. The classic detection routine falls out: read R12 back (types 0/3), probe the
&BE status register (type 1), else type 2.

### 7b. Deep counter quirks (IMPLEMENTED)

The counter-level behaviours rupture/scroll demos exploit:

- **Counter widths are physical**: HCC is an **8-bit** counter, RA **5-bit**, VCC
  **7-bit**. End-of-line/row tests are *equality* comparisons, so writing a total
  register BELOW the current count makes the counter run to its wrap and come around:
  R0 < HCC stretches the line to `(256 − hcc) + R0+1` characters (the rupture
  primitive); R9 < RA runs the raster to 31; R4 < VCC runs the row counter to 127.
  Type 3's raster cannot overflow: at or past R9 it goes back to 0 (ACCC 10.3.4).
- **Write masks**: registers only store their physical width — R4/R6/R7/R10 7-bit,
  R5/R9/R11 5-bit, R12/R14 6-bit. Writing 0xFF to R4 latches 0x7F.
- **R7 write == current row starts VSYNC immediately** (edge semantics via an
  `r7match` latch — one trigger per equality edge, never while a VSYNC is running).
  Type 0 does not count the line of the write towards the VSYNC's width, and a write in
  a line's first two characters takes the match without starting a VSYNC. Type 3 looks
  only where a row starts, and has no edge latch there (ACCC 16.4).
- **Type-1 row-0 start-address re-read**: while VCC = 0, type 1 re-reads R12/R13 at
  every scanline (mid-row-0 writes shift the rest of the row). Types 0 and 3 latch the
  start address once, at frame start, and type 2 on the line before (§7c).

### 7c. The rules at the counters' edges (IMPLEMENTED, `test/hw/crtc_rules_test.cpp`)

- **Vertical adjust** (ACCC 11.2): types 0–2 number its lines as rows after R4, type 3
  stays in row R4. Types 1 and 2 count the R5 lines apart, so the raster still wraps at
  R9 and whole rows go by; types 0 and 3 let the raster run on, up to R5. Type 3 leaves
  the address as it was. A VSYNC can start on these rows on types 0–2.
- **HSYNC on short lines** (ACCC 15.3): R2 is not looked at while HSYNC runs. Where it
  ends exactly on R2, type 0 ends it, types 1 and 2 let the width counter run on
  through 15 and 0 to R3 again, and type 3 starts the next HSYNC without a gap.
- **R3 and R5 written below their running counts** (ACCC 14.5, 11.3): both counters are
  compared for equality, so HSYNC runs on through 15 and 0 to the new width, and the
  adjust through 31 and 0 to the new R5. The exceptions: type 1 takes a width of 0 as a
  stop at once, type 3 ends the adjust at once. An R3 written with the very count HSYNC is
  at stops it on types 0–2. Type 1 with R5 = 0 written in the adjust stays in it: rows go
  by and R4 restarts the frame, until R5 is met again.
- **Type 2 and HSYNC** (ACCC 12.4.1, 15.4.4, 15.6, 16.4.3). A VSYNC that would start while
  HSYNC is high (for an R7 write, one character longer) is a *ghost*: its 16 lines are
  counted and hold off any other, but the pin stays low. HSYNC high in a line's first
  character leaves the side border on for that line and hides that it is the frame's
  last, so the row counter runs on past R4. The two known bad settings are R0 = 63,
  R2 = 50 with a width of 14 (no VSYNC) and of 15 (no VSYNC, no picture).
- **Type 2's last line** (ACCC 12.4.1) is decided in the line's first character, or when an
  R4 or R9 write outside HSYNC makes it one, and is not taken back in that line.
- **Type 2's start address** (ACCC 17.4.3, 20.3.3): R12/R13 are taken where `hcc` meets R1 on
  the frame's last line. Written later they wait a frame, and with R1 > R0 they are never
  taken.
- **R6 = 0 on type 1** shows only border, on any row, for as long as it is 0.
- **The Plus comparators** (`&6800`, `&6801`) see `VC << 3 | RC & 7`, not a count of
  lines (Arnold V specs). With rows of eight lines the two are the same. With R9 below 7
  some values never come; above 7 they come twice. `&6800` compares nine bits with bit 8
  = 0 and never matches in the vertical adjust; `&6801` compares eight, and also matches
  in the first eight lines of the adjust. `frame_line` stays the plain count of
  scanlines, for the light gun and the sprites.

**Still deferred**: sub-character write timing (a register write landing mid-character
relative to the comparison point), interlace modes, type 0's reading of R4/R5/R9 in a
line's first characters, type 2 refusing a second last line in a row and its merge of R12/R13
with the old address when R1 = 0, the half-byte of border between lines, and lines of
R0 < 2 — the rest of the compendium's surface.

---

## 8. Mapping to our Device model

- `tick(in,out)` runs every master cycle but only advances a character on `clk.crtc`.
- Owns `out->vid.*`. Reads the CPU bus for register I/O; drives `cpu.data` on the
  read functions (per-type, §7).
- Caller-owned, no-heap: `crtc_state_size()` + `crtc_init(storage)`, uniform
  `tick`/`reset`/`state_size`/`save`/`load`. `crtc_peek()` exposes the counters +
  registers for tests; `crtc_set_type()` selects the variant.

On a Plus the ASIC latches bits 4–6 of `&6804` at each scanline start.
Its displayed row advances when the displayed raster reaches R9. Changing
the scroll within a row can repeat or skip lines. The CRTC still counts its
own rows and supplies the beam timing. Both paths apply the difference in
row counts only to fetches, resetting it at frame start and at a split.
CRTC state v2 saves that difference modulo 16384 and the scroll latch in
the slot v1 reserved for a cleared pointer. Loading v1 starts both at zero.
State v3 adds the border latches, the frame timer and the next row's address in bytes v2
left free, so the size is the same; loading an older state derives them from the counters.
State v4 adds type 2's last-line latch and ghost VSYNC in unused bits.

## Batch contract (RunTier::Fast)

- **Advance**: whole characters (1 µs steps), batched per scanline:
  `advance emits timestamped HSYNC/VSYNC/DISPEN edges + frame_line` for the
  GA, video and ASIC consumers. All outputs are pure functions of the counter
  state, so any batch size is exact.
- **Predictable deadlines**: next HSYNC edge, next VSYNC edge, end of frame —
  closed-form from R0-R9 geometry; they feed the scheduler horizon.
- **I/O**: register writes catch the video renderer up first, then apply;
  the R7-equal-current-row immediate-VSYNC trick (§VSYNC) therefore lands on
  the exact scanline. Status/live-counter READS compute from the counters at
  the synced timestamp — never stale.
- Bestiary audit: r7match edge semantics = class (a)-adjacent but internal
  and event-applied — no publish pipeline in batch mode; counters are exact
  arithmetic (class b); no idempotency exceptions (register rewrites are
  idempotent per event).

Implementation: `crtc_advance_chars` (`crtc.h` §batch) — the same `crtc_char`
step as the per-cycle tick, minus the bus, emitting timestamped sync edges
(VSYNC before HSYNC within a char: the GA arms its resync before the raster
count). `crtc_fast_io_write` / `crtc_fast_io_read` apply register accesses as
events through the shared decode (`crtc_io_write_decode`); a write-triggered
VSYNC start is returned as an edge mask. Time mapping (one-hop bus latency):
char k executes at master 16k+1; a write with T1 at T-state tau lands after
char floor(tau/4). ORACLE: `FastVideoChain.*` (lockstep vs the per-cycle
board, interrupt delivery exact to the T-state).
