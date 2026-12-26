/* crtc.cpp — the CPC CRTC (6845) character-timing engine, types 0-3.
 * See docs/hardware/crtc-device.md. Rendering lives elsewhere.
 *
 * The CPC shipped with different 6845 variants; software detects and exploits
 * the differences. The section numbers in the comments are those of Longshot's
 * Amstrad CPC CRTC Compendium (ACCC) 1.11, which measured them. */

#include "crtc.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <new>

#include "asic.h"
#include "state_load.h"

namespace {

// The v1 blob stored a zeroed ASIC pointer. Its slot holds the scanline latch
// of the Plus scroll and the difference between the ASIC and CRTC row counters
// (v2), and the latches of v3. This keeps the state's size and the fields after
// it where they were, on 32- and 64-bit hosts alike.
struct alignas(const Device*) Slot {
  uint16_t scroll_rows = 0;  // modulo the 14-bit MA address space
  uint8_t scroll_line = 0;
  uint8_t latches = 0;  // LatchBits, and the frame counter
#if UINTPTR_MAX > 0xFFFFFFFF
  // Reset copies the entire slot into the replay hash. Make the spare
  // bytes explicit so MSVC cannot copy padding from a temporary.
  uint8_t reserved[4]{};
#endif
};
static_assert(sizeof(Slot) == sizeof(const Device*));

enum LatchBits : uint8_t {
  kFrameCount = 0x1F,    // frames, modulo 32 (type 3: STATUS 2 bit 3)
  kSideBorder = 0x20,    // C0 has met R1; until the next line starts
  kBottomBorder = 0x40,  // C4 has met R6; until the next frame starts
  kVsyncPartial = 0x80,  // type 0: VSYNC began within the line, which does
                         // not count towards its width
  kLastLine = 0x80,      // type 2: the frame ends with this line (ACCC 12.4.1)
};

// Set in vsw while type 2 counts out a VSYNC that never reached the pin.
constexpr uint8_t kGhostVsync = 0x80;

struct crtc_state {
  uint8_t reg[18] = {0};
  uint8_t reg_select = 0;
  uint8_t type =
      0;  // 0=HD6845S, 1=UM6845R, 2=MC6845, 3=AMS40489 (hardware strap)
  uint8_t hcc = 0;  // horizontal char counter — 8-BIT, wraps at 256 (quirk §7b)
  uint8_t ra = 0;   // raster within char row — 5-bit counter (0..31 wrap)
  uint8_t vcc = 0;  // char-row counter — 7-bit counter (0..127 wrap)
  // HSYNC width counter. The chip's has four bits; the fifth here tells the
  // first character (0) from a count that has gone past 15 (16..31).
  uint8_t hsw = 0;
  uint8_t vsw = 0;  // VSYNC width counter (scanlines)
  uint8_t vta = 0;  // vertical-total-adjust scanline counter (R5)
  bool in_hsync = false;
  bool in_vsync = false;
  bool in_vta = false;
  bool r7match =
      false;  // "vcc == R7 at the last check" — edge-detects VSYNC starts
  bool dispen = false;
  bool lpen_prev = false;  // previous cycle's LPEN strobe (edge detect)
  uint16_t ma_row = 0;     // address of the scanline's first character
  uint16_t ma = 0;         // current memory address
  Slot slot{};

  // The Plus ASIC supplies the split line and address at display end.
  // Check the latched line at the scanline boundary, so
  // a program may re-arm the split mid-frame for a second one.
  uint16_t scanline = 0;         // frame scanline counter (reset at frame top)
  bool plus_split = false;       // a nonzero split line was latched
  uint8_t split_sl_snap = 0;     // latched split_line
  uint16_t ma_next = 0;          // address the next scanline starts at (VMA')
  uint16_t split_addr_snap = 0;  // latched split_addr

  const Device* asic = nullptr;  // live board wiring, outside the saved state
};
constexpr size_t kCrtcSavedSize = offsetof(crtc_state, asic);

// Per-register write masks — the 6845's registers are only as wide as the
// datasheet says; unused high bits are not stored (R4/R6/R7 are 7-bit,
// R5/R9/R11 5-bit, R10/R14 cursor 7/6-bit, R12 6-bit). Writing 0xFF to R4
// latches 0x7F.
constexpr uint8_t kRegWMask[16] = {
    0xFF, 0xFF, 0xFF, 0xFF,  // R0-R3
    0x7F, 0x1F, 0x7F, 0x7F,  // R4-R7
    0xFF, 0x1F, 0x7F, 0x1F,  // R8-R11
    0x3F, 0xFF, 0x3F, 0xFF,  // R12-R15
};

crtc_state* self_of(void* self) { return static_cast<crtc_state*>(self); }

// --- Per-type behaviour helpers (docs/hardware/crtc-device.md §5)
// -------------

// HSYNC width from R3 bits 3..0. Width 0: types 2/3 treat it as 16; on types
// 0/1 it means NO HSYNC at all (and therefore no GA raster interrupts).
uint8_t hsync_width(const crtc_state* c) {
  uint8_t w = static_cast<uint8_t>(c->reg[3] & 0x0F);
  if (w == 0 && (c->type == 2 || c->type == 3)) w = 16;
  return w;
}

// VSYNC width: fixed 16 scanlines on types 1/2 (R3 bits 7..4 ignored); from R3
// bits 7..4 on types 0/3, where 0 means 16.
uint8_t vsync_width(const crtc_state* c) {
  if (c->type == 1 || c->type == 2) return 16;
  const uint8_t w = static_cast<uint8_t>(c->reg[3] >> 4);
  return w ? w : 16;
}

// R8 DISPTMG skew (types 0/3 only): bits 5..4 delay the display window by 0..2
// chars; value 3 disables the display entirely. Types 1/2 ignore R8 here.
// Returns the shift, or 0xFF for display-off.
uint8_t disp_skew(const crtc_state* c) {
  if (c->type == 1 || c->type == 2) return 0;
  const uint8_t s = static_cast<uint8_t>((c->reg[8] >> 4) & 3);
  if (s == 3) return 0xFF;
  // The Plus extend-border bit does not delay the window (measurement
  // HW-28, docs/hardware/gx4000-measurements.md): the video device paints the
  // first character as border instead.
  return s;
}

// The last scanline of the char row. The 6845 compares for equality, so an R9
// written below the raster counter lets it run to 31 and wrap; the ASIC's CRTC
// (type 3) cannot overflow (ACCC 10.3.4).
bool row_ends(const crtc_state* c) {
  if (c->type == 2 && (c->slot.latches & kLastLine)) return true;
  return c->type == 3 ? c->ra >= c->reg[9] : c->ra == c->reg[9];
}

// Whether R1 on this scanline makes the address the next row's. Type 3 leaves
// it alone through the vertical adjust.
bool row_address_steps(const crtc_state* c) {
  return row_ends(c) && (!c->in_vta || c->type != 3);
}

// Type 2: the next scanline starts a frame, if nothing changes until then.
bool type2_frame_ends(const crtc_state* c) {
  if (c->in_vta) return ((c->vta + 1) & 0x1F) == c->reg[5];  // as it counts
  return (c->slot.latches & kLastLine) != 0 && c->reg[5] == 0;
}

// The characters from here to the one on which the HSYNC width counter meets
// R3 (1..16). Four bits are compared for equality, so an R3 written below the
// count lets it run on through 15 and 0 (ACCC 14.5). Only type 1 looks at a
// width of 0 while HSYNC runs, and stops there.
uint8_t hsync_chars_left(const crtc_state* c) {
  const uint8_t width = c->reg[3] & 0x0F;
  if (width == 0 && c->type == 1) return 1;
  const uint8_t left = static_cast<uint8_t>((width - c->hsw) & 0x0F);
  return left != 0 ? left : 16;
}

// The HSYNC width counter after `chars` more characters, 15 at most.
uint8_t hsw_after(const crtc_state* c, uint32_t chars) {
  const uint32_t n = c->hsw + chars;
  return static_cast<uint8_t>(n < 32 ? n : n - 16);
}

// The scanline as the Plus ASIC's comparators see it: VC and the low three
// bits of RC side by side (Arnold V specs, &6800 and &6801), so with R9 below 7
// some values never come. The count goes on through the first eight lines of
// the vertical adjust.
int asic_line(const crtc_state* c) {
  const int row = c->in_vta && c->type == 3 ? c->vcc + 1 : c->vcc;
  return (row << 3) | (c->ra & 7);
}

// &6800 matches this scanline. Never within the vertical adjust.
bool raster_matches(const crtc_state* c) {
  const uint8_t pri = c->asic ? asic_vid_pri_line(c->asic) : 0;
  return pri != 0 && !c->in_vta && (asic_line(c) & 0x1FF) == pri;
}

// The two status registers of the ASIC's CRTC, read as R10 and R11 (ACCC
// 21.3.4). Most bits mark one character, HCC, by going to 0.
uint8_t asic_status1(const crtc_state* c) {
  const int hcc = c->hcc;
  const uint8_t r0 = c->reg[0];
  const bool last = hcc == r0;
  uint8_t s = 0x40;
  if (last) s |= 0x01;
  if (hcc != r0 / 2) s |= 0x02;
  if (hcc != c->reg[1] - 1 || r0 < c->reg[1]) s |= 0x04;
  if (hcc != c->reg[2]) s |= 0x08;
  if (hcc != c->reg[2] + hsync_width(c)) s |= 0x10;
  // The VSYNC's last line; with a height of 0 (16 lines) its first fifteen.
  const uint8_t high = static_cast<uint8_t>(c->reg[3] >> 4);
  const bool vsync_mark = high ? c->vsw == high - 1 : c->vsw < 15;
  if (!c->in_vsync || !vsync_mark) s |= 0x20;
  // The video address is about to carry out of its low byte.
  const bool carry =
      last ? (c->ma_next & 0xFF) == 0 : ((c->ma_row + hcc) & 0xFF) == 0xFF;
  if (!carry) s |= 0x80;
  return s;
}
uint8_t asic_status2(const crtc_state* c) {
  const bool last_line = c->ra == c->reg[9];
  const bool row_end = last_line && c->hcc == c->reg[0];
  uint8_t s = 0x10;
  if (!row_end || c->vcc != c->reg[4]) s |= 0x01;
  if (!row_end || c->vcc != c->reg[6] - 1) s |= 0x02;
  if (!row_end || c->vcc != c->reg[7] - 1) s |= 0x04;
  if (c->slot.latches & 0x10) s |= 0x08;  // 16 frames 0, 16 frames 1
  if (!last_line) s |= 0x20;
  if (row_end || (c->ra == 0 && c->hcc != c->reg[0])) s |= 0x80;
  return s;
}

// Register read (&BFxx on all types; &BExx too on type 3). Readable windows:
// type 0: R12-R17; types 1/2: R14-R17 (R12/13 write-only); type 1
// additionally answers 0xFF for R31. Everything else reads 0. Type 3 decodes
// only three bits of the register number (ACCC 21.2.3).
uint8_t read_reg(const crtc_state* c) {
  const uint8_t reg = c->reg_select;
  if (c->type == 3) {
    switch (reg & 7) {
      case 0:
      case 1:
        return c->reg[16 + (reg & 1)];
      case 2:
        return asic_status1(c);
      case 3:
        return asic_status2(c);
      default:
        return c->reg[8 + (reg & 7)];  // R12-R15
    }
  }
  const uint8_t lo = c->type == 0 ? 12 : 14;
  if (reg >= lo && reg <= 17) return c->reg[reg];
  if (c->type == 1 && reg == 31) return 0xFF;
  return 0;
}

// Type 1 (UM6845R) status register at &BExx: bit 5 = vertical blanking (the row
// counter has met R6 in this frame). Bit 6 (LPEN strobe) not modeled.
uint8_t status_reg(const crtc_state* c) {
  return (c->slot.latches & kBottomBorder) ? 0x20 : 0x00;
}

// Evaluate the "vcc == R7" VSYNC trigger: VSYNC starts when the equality
// BECOMES true — at a row change or at an R7 write — and never retriggers while
// a VSYNC is already running. Type 3 looks only as a row starts, so each look
// is a new edge. On type 2 a VSYNC that would start during HSYNC (`in_sync`) is
// a ghost: its lines are counted, which holds off any other, but the pin stays
// low (ACCC 15.4.4, 16.4.3).
void check_vsync_start(crtc_state* c, bool in_sync) {
  const bool match = (c->vcc == c->reg[7]);
  if (match && (!c->r7match || c->type == 3) && !c->in_vsync &&
      !(c->vsw & kGhostVsync)) {
    const bool ghost = c->type == 2 && in_sync;
    c->in_vsync = !ghost;
    c->vsw = ghost ? kGhostVsync : 0;
  }
  c->r7match = match;
}

// The character of a scanline with which the ASIC decides about the split: the
// last one displayed, after it HCC is R1.  Where the line ends before that
// (R1 > R0, not measured) the line's last character.
uint8_t split_char(const crtc_state* c) {
  const int last = c->reg[1] == 0 ? 0 : c->reg[1] - 1;
  return static_cast<uint8_t>(std::min<int>(last, c->reg[0]));
}

// Read the Plus split registers from the ASIC (a no-op on models 0-2, where
// no ASIC is attached or it is unplugged).  Called on EVERY scanline, at
// split_char: the ASIC compares the split line with the scanline counter as
// the frame runs, so a program may re-arm &6801-&6803 mid-frame for a second
// split (a GX4000 honours it).  A write after the display's end is too late
// for this line: on a GX4000 the last one in time moves with R1 (40: 39, 44:
// 43) and not with R2, for the line and the address alike.
void snapshot_split(crtc_state* c) {
  c->plus_split = false;
  if (!c->asic || !asic_vid_active(c->asic)) return;
  uint8_t line = 0;
  uint16_t addr = 0;
  asic_vid_split(c->asic, &line, &addr);
  if (line == 0) return;
  c->plus_split = true;
  c->split_sl_snap = line;
  c->split_addr_snap = addr;
}

// Plus vertical soft scroll (&6804 bits 4-6), taken at each scanline's start:
// the line shows raster line RA + vscroll, wrapped at R9, of the row the ASIC
// counts. That row moves on only when a shown raster line passes R9, and the
// CRTC's own row change is taken back, so a scroll changed within a row shows
// the same row's lines again or skips them; the frame top and a split start
// the count again (a GX4000 video).
// Adjusts only the (ma, ra) driven for the fetch: the beam position,
// HSYNC/VSYNC timing and sprites are untouched.
uint8_t vscroll_ra(const crtc_state* c) {
  // A write that lowers R9 below RA leaves RA counting up to 31. Without
  // a scroll the actual five-bit counter must reach the bus unchanged.
  if (!c->slot.scroll_line) return c->ra;
  return static_cast<uint8_t>((c->ra + c->slot.scroll_line) % (c->reg[9] + 1));
}

void clear_scroll(crtc_state* c) {
  c->slot.scroll_rows = 0;
  c->slot.scroll_line = 0;
}

struct FetchOffset {
  uint16_t ma;
  uint8_t ra;
};
FetchOffset vscroll_fetch(const crtc_state* c) {
  if ((!c->slot.scroll_line && !c->slot.scroll_rows) || !c->asic ||
      !asic_vid_active(c->asic))
    return {0, c->ra};
  return {static_cast<uint16_t>(c->slot.scroll_rows * c->reg[1]),
          vscroll_ra(c)};
}
// Finish the old line with its latched scroll before sampling the next.
void advance_vscroll(crtc_state* c, bool split_here) {
  if (split_here) {
    c->slot.scroll_rows = 0;
  } else if (!c->in_vta && c->slot.scroll_line) {
    // Count the displayed R9, then subtract the CRTC's own row change.
    // Neither moves on in a line that never meets R1.
    const bool meets_r1 = c->reg[1] <= c->reg[0];
    const bool shown_step = meets_r1 && vscroll_ra(c) == c->reg[9];
    const bool row_step = meets_r1 && row_ends(c);
    c->slot.scroll_rows = static_cast<uint16_t>(
        (c->slot.scroll_rows + shown_step - row_step) & 0x3FFF);
  }
  if (c->asic && asic_vid_active(c->asic))
    asic_vid_scroll(c->asic, nullptr, &c->slot.scroll_line);
  else
    clear_scroll(c);
}

uint16_t start_address(const crtc_state* c) {
  return static_cast<uint16_t>(((c->reg[12] << 8) | c->reg[13]) & 0x3FFF);
}

void crtc_newframe(crtc_state* c) {
  c->vcc = 0;
  c->ra = 0;
  c->in_vta = false;
  c->vta = 0;
  c->scanline = 0;
  c->slot.scroll_rows = 0;
  // Type 2 took it already, as the last line's display ended (ACCC 17.4.3).
  if (c->type != 2 || c->reg[1] == 0) c->ma_next = start_address(c);
  // The border below the picture ends here and nowhere else.
  const uint8_t frame = static_cast<uint8_t>(c->slot.latches + 1);
  c->slot.latches =
      static_cast<uint8_t>((c->slot.latches & ~(kBottomBorder | kFrameCount)) |
                           (frame & kFrameCount));
  check_vsync_start(c, c->in_hsync);  // R7 == 0 edge case
}

void next_row(crtc_state* c) {
  c->vcc = static_cast<uint8_t>((c->vcc + 1) & 0x7F);  // 7-bit row counter
  check_vsync_start(c, c->in_hsync);                   // VSYNC starts at row R7
}

// Advance to the next char row, or restart the frame.
void crtc_newrow(crtc_state* c) {
  const bool frame_end =
      c->type == 2 ? (c->slot.latches & kLastLine) != 0 : c->vcc == c->reg[4];
  if (frame_end) {  // end of vertical total
    if (c->reg[5] == 0) {
      crtc_newframe(c);
      return;
    }
    c->in_vta = true;  // run R5 adjust scanlines
    c->vta = 0;
    // The 6845s number them as one more row, the ASIC's CRTC stays in R4.
    if (c->type == 3) return;
  }
  next_row(c);
}

// The next scanline of the vertical total adjust (ACCC 11.2.1): R5 lines, over
// which the raster counter goes on. Types 1/2 count them apart, so there the
// raster wraps at R9 and rows go by; the others count them with the raster.
// An R5 written below the count ends the adjust at once on type 3; on the
// others the 5-bit count runs on through 0 to it (ACCC 11.3).
void adjust_newscanline(crtc_state* c) {
  c->vta = static_cast<uint8_t>((c->vta + 1) & 0x1F);
  bool ends = c->vta == c->reg[5];
  if (c->type == 3) ends = c->vta >= c->reg[5];
  // Type 1 with R5 = 0 never ends it: rows go by, and R4 restarts the frame
  // with the adjust still on (ACCC 11.3.2).
  if (c->type == 1 && c->reg[5] == 0) ends = false;
  if (ends) {
    crtc_newframe(c);
  } else if ((c->type == 1 || c->type == 2) && c->ra == c->reg[9]) {
    c->ra = 0;
    if (c->type == 1 && c->vcc == c->reg[4]) {
      const uint8_t vta = c->vta;
      crtc_newframe(c);
      c->in_vta = true;
      c->vta = vta;
      return;
    }
    next_row(c);
  } else {
    c->ra = static_cast<uint8_t>((c->ra + 1) & 0x1F);
  }
}

// The row counter meets R6: border until the next frame. Type 3 compares as a
// scanline starts, the others all along it (ACCC 18.2).
void check_bottom_border(crtc_state* c) {
  if (c->vcc == c->reg[6]) c->slot.latches |= kBottomBorder;
}

void crtc_newscanline(crtc_state* c) {
  // Plus split: newscanline sets up the NEXT scanline, so advance the frame
  // counter and apply the split if the line that just finished matched.
  // The split takes effect on the line AFTER the programmed one (a GX4000
  // photo: a split at line 96 leaves line 96 showing the old address). The
  // comparator has eight bits, so the line's number wraps at 256; past the
  // first eight lines of the vertical adjust there is none.
  // Retain the captured address even if this line restarts the frame.
  const bool split_here = c->plus_split && (!c->in_vta || c->ra <= 7) &&
                          (asic_line(c) & 0xFF) == c->split_sl_snap;
  const uint16_t split_addr = c->split_addr_snap;
  c->scanline = static_cast<uint16_t>(c->scanline + 1);

  advance_vscroll(c, split_here);
  // VSYNC width is measured in scanlines (per-type, §helpers).
  if (c->type == 0 && (c->slot.latches & kVsyncPartial)) {
    c->slot.latches &= static_cast<uint8_t>(~kVsyncPartial);
  } else if (c->in_vsync) {
    if (++c->vsw >= vsync_width(c)) c->in_vsync = false;
  } else if (c->vsw & kGhostVsync) {
    if (++c->vsw == (kGhostVsync | 16)) c->vsw = 0;
  }
  if (c->in_vta) {
    adjust_newscanline(c);
  } else if (row_ends(c)) {  // last scanline of the char row
    c->ra = 0;
    crtc_newrow(c);
  } else {
    c->ra = static_cast<uint8_t>((c->ra + 1) & 0x1F);  // 5-bit raster counter:
    // writing R9 below the current RA makes it run to 31 and wrap before
    // matching.
  }
  // Type 1 (UM6845R) quirk: while the FIRST char row is displayed (vcc == 0),
  // the start address is re-read from R12/R13 at every scanline — mid-row-0
  // writes shift the rest of the row. Other types latch it once, at frame
  // start. The adjust row after a frame of one row does the same (ACCC 11.2.4).
  if (c->type == 1 &&
      (c->vcc == 0 || (c->in_vta && c->vcc == 1 && c->reg[4] == 0)))
    c->ma_next = start_address(c);
  // The split base wins over the row's own address, the type-1 reload and a
  // frame restart: with the split on a frame's last line a GX4000 begins the
  // next frame at the split's address, not at R12/R13 (a video).
  if (split_here) c->ma_next = split_addr;
  c->ma_row = c->ma_next;
  // Type 2 decides about its border in the line's first character.
  c->slot.latches &=
      static_cast<uint8_t>(~(c->type == 2 ? kLastLine : kSideBorder));
  if (c->type == 3) check_bottom_border(c);
}

// Whether the row has a picture at all. Type 1 shows none while R6 is 0,
// whatever the row (ACCC 18.2.3).
bool row_shown(const crtc_state* c, uint8_t skew) {
  return skew != 0xFF && !(c->slot.latches & kBottomBorder) &&
         (c->type != 1 || c->reg[6] != 0);
}

// HSYNC, at one character. R2 is not looked at while one is running, or a line
// shorter than its width would hold it for ever (ACCC 15.3.1). Only where it
// ends exactly on R2 do the types differ (ACCC 15.3): type 0 ends it, types 1
// and 2 count on past R3 to the counter's wrap, and type 3 starts the next one.
void hsync_char(crtc_state* c) {
  // A width of 0 starts none on types 0 and 1.
  const bool at_r2 = c->hcc == c->reg[2] && hsync_width(c) != 0;
  if (!c->in_hsync) {
    c->in_hsync = at_r2;
    if (at_r2) c->hsw = 0;
    return;
  }
  const bool ends = hsync_chars_left(c) == 1;
  c->hsw = hsw_after(c, 1);
  if (!ends) return;
  if (!at_r2 || c->type == 0) {
    c->in_hsync = false;
  } else if (c->type == 3) {
    c->hsw = 0;
  }
}

// Type 2, in a line's first character: the display comes back, and the frame's
// last line is recognised, unless HSYNC is high (ACCC 12.4.1, 15.5.2).
void type2_line_start(crtc_state* c) {
  if (c->in_hsync) return;
  c->slot.latches &= static_cast<uint8_t>(~kSideBorder);
  if (!c->in_vta && c->vcc == c->reg[4] && c->ra == c->reg[9])
    c->slot.latches |= kLastLine;
}

// Type 2, R4 or R9 written: it can still make this the frame's last line, but
// not in HSYNC or on a frame's first line, and it cannot take that back except
// with R4 in the line's first character (ACCC 12.4.1).
void type2_last_line_write(crtc_state* c) {
  if (c->in_hsync || c->in_vta) return;
  if (c->reg_select == 4 && c->hcc == 1)
    c->slot.latches &= static_cast<uint8_t>(~kLastLine);
  else if (c->vcc == 0 && c->ra == 0)
    return;
  if (c->vcc == c->reg[4] && c->ra == c->reg[9]) c->slot.latches |= kLastLine;
}

// Type 2: whether an R7 write now falls into HSYNC as the VSYNC logic sees it,
// one character longer than the pin shows (ACCC 16.4.3).
bool write_in_sync(const crtc_state* c) {
  if (c->in_hsync) return true;
  const int line = c->reg[0] + 1;
  return (c->reg[2] + hsync_width(c) + 1) % line == c->hcc &&
         c->hsw == hsync_width(c);
}

// One 1 MHz character cycle.
void crtc_char(crtc_state* c) {
  if (c->hcc == split_char(c)) snapshot_split(c);  // Plus: the display ends

  hsync_char(c);
  if (c->type == 2 && c->hcc == 0) type2_line_start(c);

  c->ma = static_cast<uint16_t>((c->ma_row + c->hcc) & 0x3FFF);
  // At R1, on a row's last scanline, the address becomes the next row's. A
  // line that never meets R1 leaves it, and the row is shown again (ACCC
  // 17.1). Type 2 takes the new frame's here, so R12/R13 written later in its
  // last line wait for the one after (ACCC 20.3.3).
  if (c->hcc == c->reg[1]) {
    if (c->type == 2 && type2_frame_ends(c))
      c->ma_next = start_address(c);
    else if (row_address_steps(c))
      c->ma_next = c->ma;
  }
  // The display window: on from the line's start, off for good at R1, both
  // shifted right by the R8 DISPTMG skew (types 0/3); skew 3 blanks the
  // display entirely. MA is NOT skewed — only the enable is delayed.
  const uint8_t skew = disp_skew(c);
  if (c->hcc == static_cast<int>(skew) + c->reg[1])
    c->slot.latches |= kSideBorder;
  if (c->type != 3) check_bottom_border(c);
  c->dispen =
      row_shown(c, skew) && !(c->slot.latches & kSideBorder) && c->hcc >= skew;

  if (c->hcc == c->reg[0]) {  // end of scanline (equality, not >=!)
    c->hcc = 0;
    crtc_newscanline(c);
    c->plus_split = false;  // consume the captured pair exactly once
  } else {
    // 8-bit counter: writing R0 BELOW the current count makes the line run to
    // the 256 wrap and around to R0 — the mid-line stretch demos use for
    // rupture.
    c->hcc = static_cast<uint8_t>(c->hcc + 1);
  }
}

// The register-WRITE decode — the ONE definition both execution shapes share:
// crtc_tick snoops it off the bus, the Fast tier applies it per OUT event
// (crtc_fast_io_write). A14 LOW selects the CRTC; A9..A8 pick the function
// (0 = &BCxx select, 1 = &BDxx write). Returns a CrtcEdgeKind bitmask of sync
// edges the write itself caused (an R7 hit can start VSYNC immediately).
uint8_t crtc_io_write_decode(crtc_state* c, uint16_t addr, uint8_t data) {
  if (addr & 0x4000) return 0;
  const uint8_t fn = static_cast<uint8_t>((addr >> 8) & 3);
  if (fn == 0) {
    c->reg_select = static_cast<uint8_t>(data & 0x1F);
  } else if (fn == 1 && c->reg_select < 16) {
    const uint8_t old = c->reg[c->reg_select];
    c->reg[c->reg_select] =
        static_cast<uint8_t>(data & kRegWMask[c->reg_select]);
    if (c->reg_select == 3 && c->in_hsync && c->type != 3 &&
        ((old ^ data) & 0x0F) != 0 && ((c->hsw ^ data) & 0x0F) == 0 &&
        (c->type != 2 || (data & 0x0F) != 0)) {
      // R3 lowered to the very count HSYNC is at stops it (ACCC 14.5.4): step
      // the count back, so that the next character meets R3.
      c->hsw = static_cast<uint8_t>((c->hsw - 1) & 0x1F);
    }
    if (c->type == 2 && (c->reg_select == 4 || c->reg_select == 9))
      type2_last_line_write(c);
    // Writing R7 equal to the CURRENT row starts VSYNC immediately (edge
    // semantics via r7match — no retrigger while the equality holds or a
    // VSYNC is already running; ACCC 16.4). HCC is the character to come, so 0
    // is a write in the line's last one, in time for the next line's start.
    if (c->reg_select == 7) {
      const bool in_line = c->hcc != 0;
      // Type 3 compares only where a row starts.
      if (c->type == 3 && (in_line || c->ra != 0 || c->in_vta)) return 0;
      if (c->type == 0 && in_line && c->hcc <= 2 && c->vcc == c->reg[7]) {
        // Type 0 in a line's first two characters: the match is taken, the
        // VSYNC is not, and this row gets none.
        c->r7match = true;
        return 0;
      }
      const bool was = c->in_vsync;
      check_vsync_start(c, c->type == 2 && write_in_sync(c));
      if (c->in_vsync && !was) {
        if (c->type == 0 && in_line) c->slot.latches |= kVsyncPartial;
        return 1u << CRTC_EDGE_VSYNC_RISE;
      }
    }
    if (c->reg_select == 6 && c->type == 3 && c->hcc == 0)
      check_bottom_border(c);
  }
  // R16/R17 are the light-pen latches — read-only on every type; writes to
  // the &BE/&BF functions are ignored.
  return 0;
}

// The register-READ decode, shared the same way. Returns whether the CRTC
// drives the bus (the type-dependent readable windows), filling *data.
bool crtc_io_read_decode(const crtc_state* c, uint16_t addr, uint8_t* data) {
  if (addr & 0x4000) return false;
  const uint8_t fn = static_cast<uint8_t>((addr >> 8) & 3);
  if (fn == 3 || (fn == 2 && c->type == 3)) {
    *data = read_reg(c);
    return true;
  }
  if (fn == 2 && c->type == 1) {
    *data = status_reg(c);
    return true;
  }
  // fn 2 on types 0/2: no function — nothing drives, the bus floats (0xFF).
  return false;
}

void crtc_tick(void* self, const Bus* __restrict in, Bus* __restrict out) {
  crtc_state* c = self_of(self);

  if (in->cpu.iorq) {
    if (in->cpu.wr) {
      crtc_io_write_decode(c, in->cpu.addr, in->cpu.data);
    } else if (in->cpu.rd) {
      uint8_t data = 0;
      if (crtc_io_read_decode(c, in->cpu.addr, &data)) out->cpu.data = data;
    }
  }

  if (in->clk.crtc) crtc_char(c);  // advance one character per 1 MHz tick

  // Light-pen (light gun) strobe: latch the current refresh address into
  // R16/R17 on the LPEN rising edge — 6845-faithful, all types carry R16/R17
  // (light-gun-device.md §2). Gated on the strobe, which rests LOW, so an
  // unplugged machine never runs this and the CKSUMs are unchanged.
  if (in->pen.strobe && !c->lpen_prev) {
    c->reg[16] = static_cast<uint8_t>((c->ma >> 8) & 0x3F);
    c->reg[17] = static_cast<uint8_t>(c->ma & 0xFF);
  }
  c->lpen_prev = in->pen.strobe;

  out->vid.hsync = c->in_hsync;
  out->vid.hsw = static_cast<uint8_t>(c->hsw & 0x0F);
  out->vid.vsync = c->in_vsync;
  out->vid.dispen = c->dispen;
  const auto fetch = vscroll_fetch(c);
  out->vid.ma = static_cast<uint16_t>((c->ma + fetch.ma) & 0x3FFF);
  out->vid.ra = fetch.ra;
  out->vid.frame_line =
      c->scanline;  // the light gun's and the sprites' scanline
  // The ASIC samples this as HSYNC rises.
  out->vid.raster = c->in_hsync && c->hsw == 0 && raster_matches(c);
}

void crtc_reset(void* self) {
  crtc_state* c = self_of(self);
  std::memset(c->reg, 0, sizeof(c->reg));
  c->reg_select = 0;
  // c->type persists: which 6845 variant is soldered in is a hardware strap.
  c->hcc = c->vcc = c->ra = 0;
  c->hsw = c->vsw = c->vta = 0;
  c->in_hsync = c->in_vsync = c->in_vta = c->dispen = false;
  c->lpen_prev = false;
  c->r7match = false;
  c->ma_row = c->ma_next = c->ma = 0;
  c->scanline = 0;
  c->plus_split = false;
  c->slot = {};
  c->split_sl_snap = 0;
  c->split_addr_snap = 0;
  // c->asic persists: the ASIC attachment is board wiring, not machine state.
}

// Type 2, for a state saved without the last-line latch: that and what follows
// from it, as the counters imply.
void derive_last_line(crtc_state* c) {
  c->slot.latches &= static_cast<uint8_t>(~kLastLine);
  if (c->type != 2) return;
  if (c->hcc != 0 && !c->in_vta && c->vcc == c->reg[4] && c->ra == c->reg[9])
    c->slot.latches |= kLastLine;
  // The last line of an adjust too, which has no latch of its own.
  if (c->hcc > c->reg[1] && c->reg[1] != 0 && type2_frame_ends(c))
    c->ma_next = start_address(c);
}

// For a state saved without them: the latches as a frame that ran on the
// present register values would have them, and the next row's address.
void derive_latches(crtc_state* c) {
  c->slot.latches = 0;
  const uint8_t skew = disp_skew(c);
  if (c->hcc > static_cast<int>(skew) + c->reg[1])
    c->slot.latches |= kSideBorder;
  if (c->vcc >= c->reg[6]) c->slot.latches |= kBottomBorder;
  c->ma_next = c->ma_row;
  if (c->hcc > c->reg[1] && row_address_steps(c))
    c->ma_next = static_cast<uint16_t>((c->ma_row + c->reg[1]) & 0x3FFF);
  derive_last_line(c);
}

size_t crtc_dev_state_size(const void* /*unused*/) {
  return kCrtcSavedSize + 1;
}
void crtc_save(const void* self, void* buf) {
  uint8_t* b = static_cast<uint8_t*>(buf);
  b[0] = 4;
  std::memcpy(b + 1, self, kCrtcSavedSize);
}
void crtc_load(void* self, const void* buf) {
  const uint8_t* b = static_cast<const uint8_t*>(buf);
  if (b[0] < 1 || b[0] > 4) return;
  crtc_state* c = self_of(self);
  // The 6845 variant is a strap the host sets when it builds the board (or
  // from Settings / IPC), and a reset keeps it: a blob from another machine,
  // or a crafted one, must not swap the chip for the rest of the session.
  const uint8_t type = c->type;
  std::memcpy(self, b + 1, kCrtcSavedSize);
  const bool other_type = c->type != type;
  c->type = type;
  // The blob can come from a file (the .SNA KCDV chunk): the counters back to
  // their hardware widths, the flags to 0/1.
  c->reg_select &= 0x1F;
  c->ra &= 0x1F;
  c->vcc &= 0x7F;
  if (b[0] == 1) clear_scroll(c);
  c->slot.scroll_line &= 0x07;
  c->slot.scroll_rows &= 0x3FFF;
#if UINTPTR_MAX > 0xFFFFFFFF
  std::memset(c->slot.reserved, 0, sizeof(c->slot.reserved));
#endif
  if (b[0] < 3) {
    // v1 and v2 held the split line in 16 bits, where ma_next is now.
    c->split_sl_snap = static_cast<uint8_t>(c->ma_next);
    derive_latches(c);
  }
  c->ma_row &= 0x3FFF;
  c->ma_next &= 0x3FFF;
  c->vta &= 0x1F;
  // Up to v3, bit 7 marked a count past R3 whose low bits ran on to 16.
  if (b[0] < 4 && (c->hsw & 0x80)) c->hsw = 16 | (c->hsw & 0x0F);
  c->hsw &= 0x1F;
  c->vsw &= 0x1F | (c->type == 2 && b[0] == 4 ? kGhostVsync : 0);
  hw_load::norm_bool(c->in_hsync);
  hw_load::norm_bool(c->in_vsync);
  hw_load::norm_bool(c->in_vta);
  hw_load::norm_bool(c->r7match);
  hw_load::norm_bool(c->dispen);
  hw_load::norm_bool(c->lpen_prev);
  hw_load::norm_bool(c->plus_split);
  if (other_type || (c->type == 2 && b[0] == 3)) derive_last_line(c);
}

}  // namespace

extern "C" {

size_t crtc_state_size(void) { return sizeof(crtc_state); }

Device crtc_init(void* storage) {
  crtc_state* c = new (storage) crtc_state();
  crtc_reset(c);
  return Device{c,         "crtc",   crtc_tick, crtc_reset, crtc_dev_state_size,
                crtc_save, crtc_load};
}

void crtc_peek(const Device* dev, CrtcRegs* out) {
  const crtc_state* c = static_cast<const crtc_state*>(dev->self);
  out->hcc = c->hcc;
  out->ra = c->ra;
  out->vcc = c->vcc;
  out->ma = c->ma;
  out->hsync = c->in_hsync ? 1 : 0;
  out->vsync = c->in_vsync ? 1 : 0;
  out->dispen = c->dispen ? 1 : 0;
  out->reg_select = c->reg_select;
  out->type = c->type;
  out->scanline = c->scanline;
  out->hsw = static_cast<uint8_t>(c->hsw & 0x0F);
  out->vsw = static_cast<uint8_t>(c->vsw & ~kGhostVsync);
  out->vta = c->vta;
  out->in_vta = c->in_vta ? 1 : 0;
  std::memcpy(out->reg, c->reg, sizeof(out->reg));
}

void crtc_attach_asic(const Device* dev, const Device* asic) {
  static_cast<crtc_state*>(dev->self)->asic = asic;
}

void crtc_set_type(const Device* dev, uint8_t type) {
  crtc_state* c = static_cast<crtc_state*>(dev->self);
  if (c->type == (type & 3)) return;
  c->type = static_cast<uint8_t>(type & 3);
  // One latch bit has a meaning of its own on types 0 and 2.
  c->vsw &= static_cast<uint8_t>(~kGhostVsync);
  derive_last_line(c);
}

void crtc_poke_reg(const Device* dev, uint8_t idx, uint8_t val) {
  crtc_state* c = static_cast<crtc_state*>(dev->self);
  if (idx < 16)
    c->reg[idx] = static_cast<uint8_t>(val & kRegWMask[idx]);
  else if (idx < 18)
    c->reg[idx] = val;  // light-pen latches (test setup only)
}

void crtc_restore_v3(const Device* dev, uint16_t ma, uint16_t scanline,
                     uint8_t hcc, uint8_t vcc, uint8_t ra, uint8_t hsw,
                     uint8_t vsw, uint8_t flags, uint8_t vta) {
  crtc_state* c = static_cast<crtc_state*>(dev->self);
  c->ma = ma;
  clear_scroll(c);  // the standard SNA header carries no ASIC row counter
  c->scanline = scanline;
  c->hcc = hcc;
  c->vcc = static_cast<uint8_t>(vcc & 127);
  c->ra = static_cast<uint8_t>(ra & 31);
  c->hsw = static_cast<uint8_t>(hsw & 15);
  c->vsw = static_cast<uint8_t>(vsw & 15);
  c->in_vsync = (flags & 1) != 0;
  c->in_hsync = (flags & 2) != 0;
  c->in_vta = (flags & 0x80) != 0;
  c->vta = static_cast<uint8_t>(vta & 31);
  // The header has no row address: the one a frame without splits is at. A row
  // on which hcc never meets R1 shows the first one's again. In the adjust vcc
  // is one short on type 3, and on type 0 once the raster has run past R9.
  const bool uncounted_row =
      c->in_vta && (c->type == 3 || (c->type == 0 && c->ra > c->reg[9]));
  const int rows = c->vcc + (uncounted_row ? 1 : 0);
  const int row_chars = c->reg[1] <= c->reg[0] ? c->reg[1] : 0;
  c->ma_row =
      static_cast<uint16_t>((start_address(c) + (rows * row_chars)) & 0x3FFF);
  derive_latches(c);
}

int crtc_advance_chars(const Device* dev, uint32_t chars, CrtcEdge* out,
                       int max_out) {
  crtc_state* c = static_cast<crtc_state*>(dev->self);
  // The same crtc_char step the per-cycle tick runs, minus the bus. Edges are
  // level transitions across each char.
  int produced = 0;
  for (uint32_t i = 0; i < chars; ++i) {
    const bool hs = c->in_hsync;
    const bool vs = c->in_vsync;
    crtc_char(c);
    // VSYNC before HSYNC within a char: both edges reach the GA in the same
    // per-cycle tick, whose code arms the VSYNC resync BEFORE the raster
    // count runs — appliers consuming this stream in order must match that.
    if (c->in_vsync != vs) {
      if (produced < max_out)
        out[produced] = CrtcEdge{
            i, static_cast<uint8_t>(c->in_vsync ? CRTC_EDGE_VSYNC_RISE
                                                : CRTC_EDGE_VSYNC_FALL)};
      ++produced;
    }
    if (c->in_hsync != hs) {
      if (produced < max_out)
        out[produced] = CrtcEdge{
            i, static_cast<uint8_t>(c->in_hsync ? CRTC_EDGE_HSYNC_RISE
                                                : CRTC_EDGE_HSYNC_FALL)};
      ++produced;
    }
  }
  return produced;
}

int crtc_advance_view(const Device* dev, uint32_t chars, CrtcCharView* out) {
  crtc_state* c = static_cast<crtc_state*>(dev->self);
  int edges = 0;
  uint32_t i = 0;
  while (i < chars) {
    // Closed-form span: chars strictly BEFORE the next state-machine
    // event — the HSYNC-rise char (enters with HCC == R2), the char that ends
    // the display (HCC == R1, which may latch the next row's address) and the
    // line-end char (HCC == R0 runs crtc_newscanline) take the per-char step
    // below, as do the char that ends HSYNC and the HCC > R0 wrap-around
    // stretch. Inside HSYNC a span counts hsw along. The Plus split latch and
    // the R8 skew also end a span. Inside the span every per-char quantity is
    // affine in HCC: MA = ma_row + HCC, RA/scanline/VSYNC/DISPEN constant, no
    // edges. Registers and ASIC state are frozen for the whole call
    // (catch-up-then-apply), so the vscroll adjustment collapses to one
    // span-constant raster and MA offset. Byte-identical to the per-char step
    // by construction — Crtc.AdvanceViewMatchesPerCycleTickCharForChar guards.
    // Type 2 has decisions of its own in a line's first character.
    if (c->hcc < c->reg[0] && (c->type != 2 || c->hcc != 0)) {
      uint32_t n = static_cast<uint32_t>(c->reg[0] - c->hcc);
      if (c->in_hsync) n = std::min<uint32_t>(hsync_chars_left(c) - 1, n);
      // Stop before character `at`, when it is still to come.
      const auto stop_at = [&n, c](int at) {
        if (at >= c->hcc) n = std::min(static_cast<uint32_t>(at - c->hcc), n);
      };
      const uint8_t skew = disp_skew(c);
      if (!c->in_hsync && hsync_width(c) != 0) stop_at(c->reg[2]);
      stop_at(c->reg[1]);
      if (skew != 0 && skew != 0xFF) {
        stop_at(c->reg[1] + skew);
        if (c->hcc < skew) stop_at(skew);
      }
      if (c->asic && asic_vid_active(c->asic)) stop_at(split_char(c));
      n = std::min(n, chars - i);
      if (n != 0) {
        if (c->type != 3) check_bottom_border(c);
        const bool shown = row_shown(c, skew) &&
                           !(c->slot.latches & kSideBorder) && c->hcc >= skew;
        const auto fetch = vscroll_fetch(c);
        const uint8_t hsync = c->in_hsync ? CRTC_LVL_HSYNC : 0;
        const uint8_t levels =
            static_cast<uint8_t>(hsync | (c->in_vsync ? CRTC_LVL_VSYNC : 0) |
                                 (shown ? CRTC_LVL_DISPEN : 0));
        const uint16_t line = c->scanline;
        const int hcc0 = c->hcc;
        for (uint32_t k = 0; k < n; ++k) {
          const int hcc = hcc0 + static_cast<int>(k);
          CrtcCharView& view = out[i + k];
          view.ma =
              static_cast<uint16_t>((c->ma_row + hcc + fetch.ma) & 0x3FFF);
          view.ra = fetch.ra;
          view.levels = levels;
          view.edges = 0;
          view.mode = 0;  // the chain stamps the GA's latched mode here
          view.frame_line = line;
        }
        // Materialize the state the per-char steps would leave behind.
        const int last = hcc0 + static_cast<int>(n) - 1;
        c->ma = static_cast<uint16_t>((c->ma_row + last) & 0x3FFF);
        c->dispen = shown;
        if (c->in_hsync) c->hsw = hsw_after(c, n);
        c->hcc = static_cast<uint8_t>(hcc0 + static_cast<int>(n));
        i += n;
        continue;
      }
    }
    const bool hs = c->in_hsync;
    const bool vs = c->in_vsync;
    crtc_char(c);
    CrtcCharView& view = out[i];
    const auto fetch = vscroll_fetch(c);
    const auto ma = static_cast<uint16_t>((c->ma + fetch.ma) & 0x3FFF);
    const auto ra = fetch.ra;
    view.ma = ma;
    view.ra = ra;
    view.levels = static_cast<uint8_t>((c->in_hsync ? CRTC_LVL_HSYNC : 0) |
                                       (c->in_vsync ? CRTC_LVL_VSYNC : 0) |
                                       (c->dispen ? CRTC_LVL_DISPEN : 0));
    uint8_t edge_mask = 0;
    if (c->in_vsync != vs)
      edge_mask |= static_cast<uint8_t>(
          1u << (c->in_vsync ? CRTC_EDGE_VSYNC_RISE : CRTC_EDGE_VSYNC_FALL));
    if (c->in_hsync != hs)
      edge_mask |= static_cast<uint8_t>(
          1u << (c->in_hsync ? CRTC_EDGE_HSYNC_RISE : CRTC_EDGE_HSYNC_FALL));
    if (c->in_hsync && !hs && raster_matches(c)) view.levels |= CRTC_LVL_RASTER;
    view.edges = edge_mask;
    view.mode = 0;  // the chain stamps the GA's latched mode here
    view.frame_line = c->scanline;
    if (edge_mask) ++edges;
    ++i;
  }
  return edges;
}

void crtc_refresh_fetch(const Device* dev, CrtcCharView* view) {
  const crtc_state* c = static_cast<const crtc_state*>(dev->self);
  const auto fetch = vscroll_fetch(c);
  view->ma = static_cast<uint16_t>((c->ma + fetch.ma) & 0x3FFF);
  view->ra = fetch.ra;
}

uint32_t crtc_irq_horizon_chars(const Device* dev) {
  const crtc_state* c = static_cast<const crtc_state*>(dev->self);
  const uint8_t r0 = c->reg[0];
  const uint8_t r2 = c->reg[2];
  // Mid-line stretch (R0 written below the running HCC): the line runs to the
  // 256 wrap — geometry is per-char until it resolves.
  if (c->hcc > r0) return 1;
  // The line-end char (HCC == R0 runs crtc_newscanline): frame_line advances
  // and VSYNC can rise (frame cut) — always a stop point. Inclusive: advancing
  // h chars from HCC executes the chars entering at HCC .. HCC+h-1, so h = R0 -
  // HCC + 1 includes the R0 char.
  uint32_t h = static_cast<uint32_t>(r0 - c->hcc) + 1;
  // The HSYNC-fall char clocks the Gate Array's R52 raster counter, and on the
  // Plus raster interrupt's line the rise char fires it. If a line end comes
  // first, stop there and recompute: HSYNC can legally span the wrap.
  const uint8_t width = hsync_width(c);
  if (c->in_hsync) {
    h = std::min<uint32_t>(hsync_chars_left(c), h);
  } else if (c->hcc <= r2 && r2 <= r0 && width != 0) {
    const uint32_t h_rise = static_cast<uint32_t>(r2 - c->hcc) + 1u;
    // Only this line's rise can fire it (the line end is itself a stop); a
    // page write that moves &6800 re-polls the horizon.
    h = std::min(raster_matches(c) ? h_rise : h_rise + width, h);
  }
  return h;
}

uint32_t crtc_line_pages(const Device* dev, uint8_t* pages) {
  const crtc_state* c = static_cast<const crtc_state*>(dev->self);
  if (c->hcc >= c->reg[0]) return 0;
  const uint32_t n = static_cast<uint32_t>(c->reg[0] - c->hcc);
  // A line is shorter than a page, so its two ends name every page it is in.
  const uint32_t first = uint32_t{c->ma_row} + c->hcc + vscroll_fetch(c).ma;
  *pages |= static_cast<uint8_t>((1u << ((first >> 12) & 3)) |
                                 (1u << (((first + n - 1) >> 12) & 3)));
  return n;
}

uint8_t crtc_fast_io_write(const Device* dev, uint16_t port, uint8_t val) {
  return crtc_io_write_decode(static_cast<crtc_state*>(dev->self), port, val);
}

int crtc_fast_io_read(const Device* dev, uint16_t port, uint8_t* out) {
  return crtc_io_read_decode(static_cast<const crtc_state*>(dev->self), port,
                             out)
             ? 1
             : 0;
}

void crtc_fast_lpen_strobe(const Device* dev, bool level) {
  crtc_state* c = static_cast<crtc_state*>(dev->self);
  // Mirrors crtc_tick's pen.strobe handler: latch ma on the rising edge, then
  // track the level for the next edge-detect. The per-cycle path reads
  // in->pen.strobe AFTER crtc_char advances ma; the caller advances the CRTC
  // to this char before calling, so c->ma is the same post-advance value.
  if (level && !c->lpen_prev) {
    c->reg[16] = static_cast<uint8_t>((c->ma >> 8) & 0x3F);
    c->reg[17] = static_cast<uint8_t>(c->ma & 0xFF);
  }
  c->lpen_prev = level;
}

void crtc_batch_lpen_latch(const Device* dev, bool level) {
  crtc_state* c = static_cast<crtc_state*>(dev->self);
  // Level-sensitive (see crtc.h): latch ma on every in-window char, not just
  // the edge. lpen_prev is carried (not used for the decision) so a following
  // crtc_tick / tier handover inherits a consistent shadow.
  if (level) {
    c->reg[16] = static_cast<uint8_t>((c->ma >> 8) & 0x3F);
    c->reg[17] = static_cast<uint8_t>(c->ma & 0xFF);
  }
  c->lpen_prev = level;
}

}  // extern "C"
