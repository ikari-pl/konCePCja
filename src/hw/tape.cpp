/* tape.cpp — cassette deck Device. THE SPEC: docs/hardware/tape-device.md. */

#include "tape.h"

#include <cstring>
#include <new>

#include "buses.h"
#include "state_load.h"

namespace {

// CDT durations are 3.5 MHz T-states; 3.5/16 = 7/32 exactly: pulses load as
// t-states * 32 sub-units, the deck consumes 7 sub-units per master cycle.
constexpr int32_t kSubPerCycle = 7;
constexpr int32_t kSubPerTs = 32;
constexpr uint32_t kCyclesPerMs = 16000;

enum Phase : uint8_t {
  PH_IDLE = 0,  // between blocks / not playing
  PH_PILOT,
  PH_SYNC1,
  PH_SYNC2,
  PH_DATA,
  PH_PULSESEQ,  // 0x13: a list of explicit pulses
  PH_DIRECT,    // 0x15: each data BIT is the line level for t_bit0 t-states
  PH_PAUSE,
};

struct tape_state {
  // Playback cursor (serialized).
  uint32_t pos = 0;    // byte offset of the CURRENT block header
  uint32_t block = 0;  // block ordinal
  uint8_t phase = PH_IDLE;
  uint8_t level = 0;
  uint8_t playing = 0;
  uint8_t line_mode = 0;
  uint8_t line_level = 0;
  uint8_t motor_seen = 0;
  uint8_t error = 0;
  // The 0x24 loop's repetitions still to play, in two bytes that were padding:
  // a blob of another size would be refused in older snapshots.
  uint8_t loops_lo = 0;
  // Current-block decode state.
  uint32_t data_off = 0;  // offset of the data bytes (0x10/0x11/0x14)
  uint32_t data_len = 0;
  uint32_t byte_idx = 0;
  uint8_t bit_idx = 0;       // 0..7, MSB first
  uint8_t last_used = 8;     // used bits in the final byte
  uint8_t pulse_half = 0;    // which half of the bit's pulse pair
  uint8_t loops_hi = 0;      // see loops_lo
  uint16_t pulses_left = 0;  // pilot / pure-tone / pulse-seq counter
  uint16_t seq_idx = 0;
  // Timings for the block in flight (t-states), pause in ms.
  uint16_t t_pilot = 2168, t_sync1 = 667, t_sync2 = 735, t_bit0 = 855,
           t_bit1 = 1710;
  uint16_t pause_ms = 0;
  int32_t sub_remaining = 0;  // current pulse, in 1/32-t-state sub-units; in
                              // a pause, the cycles until the line goes low
  uint32_t pause_cycles = 0;  // pause countdown, master cycles

  // Live wiring (never serialized) — keep LAST.
  const uint8_t* cdt = nullptr;
  size_t len = 0;

  // Decoded-bit observation ring for the host tape scope's BITS view. Placed
  // AFTER cdt/len — past the offsetof(cdt) save cut — so it is never serialized
  // (pure host visualization). Each data bit the deck emits is recorded here
  // and drained by tape_drain_bits. 256-entry; uint8_t indices wrap mod 256 and
  // a full ring drops the oldest bit.
  uint8_t bit_ring[256] = {};
  uint8_t bit_wr = 0;  // write index
  uint8_t bit_rd = 0;  // drain index

  // The deck let go of PLAY by itself (the tape ended, a stop block, a block
  // it cannot play): the host lifts its own button when it sees this.
  uint8_t ended = 0;

  // The call block (0x26) being played: where it is, its ordinal, and which of
  // its `calls` calls is running. Not saved, as there is no room left: after a
  // snapshot the 0x27 at the end of the called blocks plays on.
  uint32_t call_pos = 0;
  uint32_t call_block = 0;
  uint16_t calls = 0;
  uint16_t call_idx = 0;
};
static_assert(offsetof(tape_state, cdt) == 56,
              "the saved part of the state keeps its size, or older snapshots "
              "are refused");

tape_state* self_of(void* self) { return static_cast<tape_state*>(self); }

uint8_t rd8(const tape_state* t, uint32_t off) {
  return off < t->len ? t->cdt[off] : 0;
}
uint16_t rd16(const tape_state* t, uint32_t off) {
  return static_cast<uint16_t>(rd8(t, off) | (rd8(t, off + 1) << 8));
}
uint32_t rd24(const tape_state* t, uint32_t off) {
  return rd8(t, off) | (rd8(t, off + 1) << 8) | (rd8(t, off + 2) << 16);
}

// Byte length of the CDT block at `pos` (0 = unsizable → stop walking). The
// host block table (tape_scan_blocks) walks the same sizes via
// tape_cdt_block_len, so a block ordinal here matches the UI's.
uint32_t block_len(const tape_state* t, uint32_t pos) {
  return tape_cdt_block_len(t->cdt, static_cast<uint32_t>(t->len), pos);
}

void load_pulse(tape_state* t, uint16_t ts) {
  // The cycle that ended the last pulse reached up to 6 sub-units into this
  // one. Anything else is no remainder: this pulse follows a pause or a stop.
  int32_t late = t->sub_remaining;
  if (late > 0 || late <= -kSubPerCycle) late = 0;
  t->sub_remaining = late + (static_cast<int32_t>(ts) * kSubPerTs);
}

// How many bits of the last byte count, 1..8: a file's 0 or 9 and up mean all.
uint8_t used_bits(uint8_t n) { return n == 0 || n > 8 ? 8 : n; }

// Record one decoded data bit for the host scope's BITS view (drained by
// tape_drain_bits). uint8_t indices wrap mod 256; if the ring is full the
// oldest unread bit is dropped so recent history always wins.
void push_bit(tape_state* t, uint8_t bit) {
  t->bit_ring[t->bit_wr++] = bit ? 1 : 0;
  if (t->bit_wr == t->bit_rd) t->bit_rd++;
}

void stop(tape_state* t) {
  t->playing = 0;
  t->phase = PH_IDLE;
}

// The deck stops itself, with PLAY still down on the host's side.
void run_out(tape_state* t) {
  stop(t);
  t->ended = 1;
}

uint16_t loops_left(const tape_state* t) {
  return static_cast<uint16_t>(t->loops_lo | (t->loops_hi << 8));
}
void set_loops_left(tape_state* t, uint16_t n) {
  t->loops_lo = static_cast<uint8_t>(n);
  t->loops_hi = static_cast<uint8_t>(n >> 8);
}

// Back to the block after the last loop start (0x24) before t->pos.
void loop_back(tape_state* t) {
  uint32_t pos = 10, block = 0;  // 10 = past "ZXTape!\x1A" + version
  uint32_t to_pos = 0, to_block = 0;
  while (pos < t->pos) {
    const uint32_t sz = block_len(t, pos);
    if (sz == 0 || sz > t->len - pos) break;
    ++block;
    if (rd8(t, pos) == 0x24) {
      to_pos = pos + sz;
      to_block = block;
    }
    pos += sz;
  }
  if (to_pos == 0) return;  // no loop start: play on
  t->pos = to_pos;
  t->block = to_block;
}

// Go to the block with this ordinal, or to the end of the tape right after the
// last one. False when the tape has no such place.
bool go_to_block(tape_state* t, int64_t ordinal) {
  if (ordinal < 0) return false;
  uint32_t pos = 10, block = 0;  // 10 = past "ZXTape!\x1A" + version
  for (; block < ordinal; ++block) {
    if (pos >= t->len) return false;
    const uint32_t sz = block_len(t, pos);
    if (sz == 0 || sz > t->len - pos) return false;
    pos += sz;
  }
  t->pos = pos;
  t->block = block;
  return true;
}

// The next of a call block's calls, or on to the block after it.
bool next_call(tape_state* t) {
  if (t->call_idx >= t->calls) {
    t->calls = 0;
    return go_to_block(t, int64_t{t->call_block} + 1);
  }
  const auto step =
      static_cast<int16_t>(rd16(t, t->call_pos + 3 + (t->call_idx * 2u)));
  t->call_idx++;
  return go_to_block(t, int64_t{t->call_block} + step);
}

// The first bit of a data block.
void start_data(tape_state* t) {
  const uint8_t bit = rd8(t, t->data_off) >> 7;
  t->phase = PH_DATA;
  t->byte_idx = 0;
  t->bit_idx = 0;
  t->pulse_half = 0;
  push_bit(t, bit);
  load_pulse(t, bit ? t->t_bit1 : t->t_bit0);
}

// A pause: the line is low, but the edge that ended the last pulse is a real
// one, so its level holds for 1 ms first (TZX specification). A direct
// recording ends in a level, not an edge.
void start_pause(tape_state* t, uint16_t ms) {
  if (t->phase == PH_DIRECT) t->level = 0;
  t->phase = PH_PAUSE;
  t->pause_cycles = ms * kCyclesPerMs;
  t->sub_remaining = kCyclesPerMs;
}

// Enter the block at t->pos; skip metadata; set up the pulse machinery.
void start_block(tape_state* t) {
  if (t->cdt == nullptr) {
    stop(t);
    return;
  }
  // Since the last loop start or jump back, no block has made a signal.
  bool silent_loop = false;
  // Jumps and calls taken since then: a ring of them would never end.
  int silent_jumps = 0;
  constexpr int kMaxSilentJumps = 256;
  for (;;) {
    if (t->pos >= t->len) {
      run_out(t);
      return;  // end of tape
    }
    const uint8_t id = rd8(t, t->pos);
    const uint32_t body = t->pos + 1;
    switch (id) {
      case 0x10:  // standard speed data
        t->pause_ms = rd16(t, body);
        t->data_len = rd16(t, body + 2);
        t->data_off = body + 4;
        t->t_pilot = 2168;
        t->t_sync1 = 667;
        t->t_sync2 = 735;
        t->t_bit0 = 855;
        t->t_bit1 = 1710;
        t->last_used = 8;
        t->pulses_left = rd8(t, t->data_off) < 0x80 ? 8063 : 3223;
        t->phase = PH_PILOT;
        load_pulse(t, t->t_pilot);
        t->byte_idx = 0;
        t->bit_idx = 0;
        t->pulse_half = 0;
        t->pos = t->data_off + t->data_len;
        return;
      case 0x11:  // turbo speed data
        t->t_pilot = rd16(t, body);
        t->t_sync1 = rd16(t, body + 2);
        t->t_sync2 = rd16(t, body + 4);
        t->t_bit0 = rd16(t, body + 6);
        t->t_bit1 = rd16(t, body + 8);
        t->pulses_left = rd16(t, body + 10);
        t->last_used = used_bits(rd8(t, body + 12));
        t->pause_ms = rd16(t, body + 13);
        t->data_len = rd24(t, body + 15);
        t->data_off = body + 18;
        t->phase = t->pulses_left ? PH_PILOT : PH_SYNC1;
        load_pulse(t, t->pulses_left ? t->t_pilot : t->t_sync1);
        t->byte_idx = 0;
        t->bit_idx = 0;
        t->pulse_half = 0;
        t->pos = t->data_off + t->data_len;
        return;
      case 0x12:  // pure tone
        t->t_pilot = rd16(t, body);
        t->pulses_left = rd16(t, body + 2);
        if (t->pulses_left == 0) {  // no pulse at all
          t->pos = body + 4;
          t->block++;
          continue;
        }
        t->phase = PH_PILOT;
        // Pure tone ends without sync: reuse PILOT with a "no data" marker.
        t->data_len = 0;
        t->data_off = 0;
        t->pause_ms = 0;
        load_pulse(t, t->t_pilot);
        t->pos = body + 4;
        return;
      case 0x13:  // pulse sequence
        t->pulses_left = rd8(t, body);
        if (t->pulses_left == 0) {
          t->pos = body + 1;
          t->block++;
          continue;
        }
        t->seq_idx = 0;
        t->data_off = body + 1;  // pulse table
        t->phase = PH_PULSESEQ;
        load_pulse(t, rd16(t, t->data_off));
        t->pos = body + 1 + (static_cast<uint32_t>(t->pulses_left) * 2);
        return;
      case 0x14:  // pure data
        t->t_bit0 = rd16(t, body);
        t->t_bit1 = rd16(t, body + 2);
        t->last_used = used_bits(rd8(t, body + 4));
        t->pause_ms = rd16(t, body + 5);
        t->data_len = rd24(t, body + 7);
        t->data_off = body + 10;
        t->pos = t->data_off + t->data_len;
        if (t->data_len == 0) {
          if (t->pause_ms == 0) {
            t->block++;
            continue;
          }
          start_pause(t, t->pause_ms);
          t->pause_ms = 0;
          return;
        }
        start_data(t);
        return;
      case 0x15: {  // direct recording: each bit IS the level, no pulse pairs
        t->t_bit0 = rd16(t, body);  // t-states per sample
        t->pause_ms = rd16(t, body + 2);
        t->last_used = used_bits(rd8(t, body + 4));
        t->data_len = rd24(t, body + 5);
        t->data_off = body + 8;
        t->pos = t->data_off + t->data_len;
        if (t->data_len == 0) {
          if (t->pause_ms == 0) {
            t->block++;
            continue;
          }
          start_pause(t, t->pause_ms);
          t->pause_ms = 0;
          return;
        }
        t->phase = PH_DIRECT;
        t->byte_idx = 0;
        t->bit_idx = 0;
        t->level = (rd8(t, t->data_off) & 0x80) ? 1 : 0;
        push_bit(t, t->level);
        load_pulse(t, t->t_bit0);
        return;
      }
      case 0x20: {  // pause / stop
        const uint16_t ms = rd16(t, body);
        t->pos = body + 2;
        if (ms == 0) {
          t->block++;
          run_out(t);
          return;
        }
        start_pause(t, ms);
        return;
      }
      case 0x24:  // loop start: how many times to play what follows
        set_loops_left(t, rd16(t, body));
        silent_loop = true;
        t->pos = body + 2;
        t->block++;
        continue;
      case 0x25: {  // loop end
        const uint16_t left = loops_left(t);
        t->pos = body;
        t->block++;
        // Repeating blocks that make no signal would only take time here.
        if (left > 1 && !silent_loop) {
          set_loops_left(t, static_cast<uint16_t>(left - 1));
          silent_loop = true;
          loop_back(t);
        } else {
          set_loops_left(t, 0);
        }
        continue;
      }
      case 0x23:    // jump: this many blocks forward or back
      case 0x26:    // call: play other blocks, each up to its 0x27
      case 0x27: {  // return
        bool there = true;
        if (id == 0x23) {
          there = go_to_block(
              t, int64_t{t->block} + static_cast<int16_t>(rd16(t, body)));
        } else if (id == 0x26) {
          t->call_pos = t->pos;
          t->call_block = t->block;
          t->calls = rd16(t, body);
          t->call_idx = 0;
          there = next_call(t);
        } else if (t->calls != 0) {
          there = next_call(t);
        } else {  // a return with no call: play on
          t->pos = body;
          t->block++;
        }
        if (!there || ++silent_jumps > kMaxSilentJumps) {
          t->error = 1;
          run_out(t);
          return;
        }
        continue;
      }
      case 0x2B:  // set the signal level
        t->level = rd8(t, body + 4) & 1;
        t->pos = body + 5;
        t->block++;
        continue;
      // Metadata: skip by the block's own length rule.
      case 0x21:
        t->pos = body + 1 + rd8(t, body);
        t->block++;
        continue;
      case 0x22:
        t->pos = body;
        t->block++;
        continue;
      case 0x30:
        t->pos = body + 1 + rd8(t, body);
        t->block++;
        continue;
      case 0x31:
        t->pos = body + 2 + rd8(t, body + 1);
        t->block++;
        continue;
      case 0x32:
        t->pos = body + 2 + rd16(t, body);
        t->block++;
        continue;
      case 0x33:
        t->pos = body + 1 + (rd8(t, body) * 3u);
        t->block++;
        continue;
      case 0x28:    // select: a menu for the user
      case 0x2A:    // stop the tape if in 48K mode: a Spectrum's
      case 0x34:    // hardware info
      case 0x35:    // custom info
      case 0x40:    // snapshot
      case 0x5A: {  // glue: the header of a second file joined on
        const uint32_t sz = block_len(t, t->pos);
        if (sz == 0 || sz > t->len - t->pos) {
          t->pos = static_cast<uint32_t>(t->len);  // cut short: the end
          continue;
        }
        t->pos += sz;
        t->block++;
        continue;
      }
      default:
        t->error = 1;  // never guess a length (spec §3)
        run_out(t);
        return;
    }
  }
}

void next_block(tape_state* t) {
  if (t->pause_ms) {
    start_pause(t, t->pause_ms);  // still this block's
    t->pause_ms = 0;
    return;
  }
  t->block++;
  start_block(t);
}

// One pulse boundary reached: toggle and load the next pulse (or advance).
void pulse_done(tape_state* t) {
  t->level ^= 1;
  switch (t->phase) {
    case PH_PILOT:
      if (--t->pulses_left > 0) {
        load_pulse(t, t->t_pilot);
        return;
      }
      if (t->data_off == 0 && t->data_len == 0) {  // pure tone: no sync/data
        next_block(t);
        return;
      }
      t->phase = PH_SYNC1;
      load_pulse(t, t->t_sync1);
      return;
    case PH_SYNC1:
      t->phase = PH_SYNC2;
      load_pulse(t, t->t_sync2);
      return;
    case PH_SYNC2:
      if (t->data_len == 0) {
        next_block(t);
        return;
      }
      start_data(t);
      return;
    case PH_DATA: {
      if (t->pulse_half == 0) {  // second half of the same bit
        t->pulse_half = 1;
        const uint8_t byte = rd8(t, t->data_off + t->byte_idx);
        const uint8_t bit = (byte >> (7 - t->bit_idx)) & 1;
        load_pulse(t, bit ? t->t_bit1 : t->t_bit0);
        return;
      }
      t->pulse_half = 0;
      t->bit_idx++;
      const bool last_byte = (t->byte_idx + 1 == t->data_len);
      const uint8_t bits_in_byte = last_byte ? t->last_used : 8;
      if (t->bit_idx >= bits_in_byte) {
        t->bit_idx = 0;
        t->byte_idx++;
      }
      if (t->byte_idx >= t->data_len) {
        next_block(t);
        return;
      }
      const uint8_t byte = rd8(t, t->data_off + t->byte_idx);
      const uint8_t bit = (byte >> (7 - t->bit_idx)) & 1;
      push_bit(t, bit);  // next data bit
      load_pulse(t, bit ? t->t_bit1 : t->t_bit0);
      return;
    }
    case PH_PULSESEQ:
      if (--t->pulses_left > 0) {
        t->seq_idx++;
        load_pulse(t, rd16(t, t->data_off + (t->seq_idx * 2u)));
        return;
      }
      next_block(t);
      return;
    case PH_DIRECT: {
      t->level ^= 1;  // undo the entry toggle: each sample SETS the level
                      // from its own bit; the last one persists at block end
      t->bit_idx++;
      const bool last_byte = (t->byte_idx + 1 == t->data_len);
      const uint8_t bits_in_byte = last_byte ? t->last_used : 8;
      if (t->bit_idx >= bits_in_byte) {
        t->bit_idx = 0;
        t->byte_idx++;
      }
      if (t->byte_idx >= t->data_len) {
        next_block(t);
        return;
      }
      const uint8_t bit =
          (rd8(t, t->data_off + t->byte_idx) >> (7 - t->bit_idx)) & 1;
      t->level = bit;
      push_bit(t, bit);
      load_pulse(t, t->t_bit0);
      return;
    }
    default:
      return;
  }
}

// A live input temporarily replaces the deck on the DIN socket. Keep the
// CDT's own signal intact so unplugging cannot leave a mic sample latched.
uint8_t read_level(const tape_state* t) {
  return t->line_mode ? (t->motor_seen && t->line_level) : t->level;
}

void tape_tick(void* self, const Bus* __restrict in, Bus* __restrict out) {
  tape_state* t = self_of(self);
  t->motor_seen = in->tape.motor ? 1 : 0;

  if (!t->line_mode && t->playing && in->tape.motor && t->phase != PH_IDLE) {
    if (t->phase == PH_PAUSE) {
      if (t->sub_remaining > 0 && --t->sub_remaining == 0) t->level = 0;
      if (t->pause_cycles > 0) {
        t->pause_cycles--;
      } else {
        t->block++;
        start_block(t);
      }
    } else {
      t->sub_remaining -= kSubPerCycle;
      if (t->sub_remaining <= 0) pulse_done(t);
    }
  }
  out->tape.rdata = read_level(t) != 0;
}

void tape_reset(void* self) {
  // A CPC reset does not touch the deck: media, PLAY and position persist
  // (the cassette recorder is a separate appliance).
  (void)self;
}

size_t tape_dev_state_size(const void* /*unused*/) {
  return offsetof(tape_state, cdt) + 1;
}
void tape_save(const void* self, void* buf) {
  uint8_t* b = static_cast<uint8_t*>(buf);
  b[0] = 1;
  std::memcpy(b + 1, self, offsetof(tape_state, cdt));
}
void tape_load(void* self, const void* buf) {
  const uint8_t* b = static_cast<const uint8_t*>(buf);
  if (b[0] != 1) return;
  std::memcpy(self, b + 1, offsetof(tape_state, cdt));
  // The blob can come from a file (the .SNA KCDV chunk): bit_idx is a shift
  // count (byte >> (7 - bit_idx)).
  tape_state* t = static_cast<tape_state*>(self);
  if (t->bit_idx > 7) t->bit_idx = 0;
  t->last_used = used_bits(t->last_used);
  t->calls = 0;
  t->ended = 0;  // the deck that ran out is gone
}

}  // namespace

extern "C" {

size_t tape_state_size(void) { return sizeof(tape_state); }

uint32_t tape_cdt_block_len(const uint8_t* cdt, uint32_t len, uint32_t pos) {
  const auto b8 = [&](uint32_t off) -> uint8_t {
    return (cdt != nullptr && off < len) ? cdt[off] : 0;
  };
  const auto b16 = [&](uint32_t off) -> uint32_t {
    return b8(off) | (static_cast<uint32_t>(b8(off + 1)) << 8);
  };
  const auto b24 = [&](uint32_t off) -> uint32_t {
    return b16(off) | (static_cast<uint32_t>(b8(off + 2)) << 16);
  };
  const auto b32 = [&](uint32_t off) -> uint32_t {
    return b24(off) | (static_cast<uint32_t>(b8(off + 3)) << 24);
  };
  switch (b8(pos)) {
    case 0x10:
      return b16(pos + 0x03) + 0x04u + 1u;
    case 0x11:
      return b24(pos + 0x10) + 0x12u + 1u;
    case 0x12:
      return 4u + 1u;
    case 0x13:
      return (b8(pos + 0x01) * 2u) + 1u + 1u;
    case 0x14:
      return b24(pos + 0x08) + 0x0au + 1u;
    case 0x15:
      return b24(pos + 0x06) + 0x08u + 1u;
    case 0x20:
      return 2u + 1u;
    case 0x21:
      return b8(pos + 0x01) + 1u + 1u;
    case 0x22:
    case 0x25:
    case 0x27:
      return 1u;
    case 0x23:
    case 0x24:
      return 2u + 1u;
    case 0x26:
      return (b16(pos + 0x01) * 2u) + 2u + 1u;
    case 0x30:
      return b8(pos + 0x01) + 1u + 1u;
    case 0x31:
      return b8(pos + 0x02) + 2u + 1u;
    case 0x28:
    case 0x32:
      return b16(pos + 0x01) + 2u + 1u;
    case 0x33:
      return (b8(pos + 0x01) * 3u) + 1u + 1u;
    case 0x34:
      return 8u + 1u;
    case 0x35:
      return b32(pos + 0x11) + 0x14u + 1u;
    case 0x40:
      return b24(pos + 0x02) + 0x04u + 1u;
    case 0x5A:
      return 9u + 1u;
    default:
      return b32(pos + 0x01) + 4u + 1u;  // unknown: 4-byte length
  }
}

Device tape_init(void* storage) {
  // The pointer is stored in Device::self (void*), so it cannot be const.
  // NOLINTNEXTLINE(misc-const-correctness)
  tape_state* t = new (storage) tape_state();
  Device dev = {};
  dev.self = t;
  dev.name = "tape";
  dev.tick = tape_tick;
  dev.reset = tape_reset;
  dev.state_size = tape_dev_state_size;
  dev.save = tape_save;
  dev.load = tape_load;
  return dev;
}

void tape_peek(const Device* dev, TapeRegs* out) {
  const tape_state* t = static_cast<const tape_state*>(dev->self);
  out->attached = t->cdt != nullptr;
  out->playing = t->playing;
  out->motor = t->motor_seen;
  out->level = read_level(t);
  out->line_mode = t->line_mode;
  out->error = t->error;
  out->ended = t->ended;
  out->block = t->block;
  out->pos = t->pos;
}

int tape_attach_cdt(const Device* dev, const uint8_t* data, size_t len) {
  tape_state* t = self_of(dev->self);
  if (data == nullptr || len < 10 || std::memcmp(data, "ZXTape!\x1a", 8) != 0)
    return -1;
  t->cdt = data;
  t->len = len;
  tape_rewind(dev);
  return 0;
}

void tape_eject(const Device* dev) {
  tape_state* t = self_of(dev->self);
  t->cdt = nullptr;
  t->len = 0;
  stop(t);
  t->error = 0;
  t->ended = 0;
}

void tape_play(const Device* dev, int on) {
  tape_state* t = self_of(dev->self);
  if (!on || !t->playing) t->ended = 0;
  if (on && !t->playing && t->cdt != nullptr) {
    t->playing = 1;
    if (t->phase == PH_IDLE) start_block(t);
  } else if (!on) {
    t->playing = 0;
  }
}

void tape_rewind(const Device* dev) {
  tape_state* t = self_of(dev->self);
  const uint8_t was_playing = t->playing;
  t->pos = 10;  // past "ZXTape!\x1A" + version
  t->block = 0;
  t->phase = PH_IDLE;
  t->level = 0;
  t->error = 0;
  t->ended = 0;
  set_loops_left(t, 0);
  t->calls = 0;
  t->bit_wr = t->bit_rd = 0;  // clear the decoded-bit scope ring
  t->playing = 0;
  if (was_playing) tape_play(dev, 1);
}

void tape_seek(const Device* dev, uint32_t block_ordinal) {
  tape_state* t = self_of(dev->self);
  if (t->cdt == nullptr) return;
  // Walk the deck's OWN cdt from the first block, skipping `block_ordinal`
  // blocks by size (layout-independent: the legacy pbTapeImage strips the
  // 10-byte header, so a byte offset taken from it lands 10 bytes short here).
  uint32_t pos = 10, blk = 0;  // 10 = past "ZXTape!\x1A" + version
  for (; blk < block_ordinal; ++blk) {
    if (pos >= t->len) break;
    const uint32_t sz = block_len(t, pos);
    if (sz == 0 || pos + sz <= pos) break;  // unsizable / overflow guard
    pos += sz;
  }
  if (blk != block_ordinal || pos < 10 || pos >= t->len) return;  // unreachable
  const uint8_t was_playing = t->playing;
  t->pos = pos;
  t->block = block_ordinal;
  t->phase = PH_IDLE;
  t->level = 0;
  t->error = 0;
  t->ended = 0;
  set_loops_left(t, 0);
  t->calls = 0;
  t->bit_wr = t->bit_rd = 0;  // clear the decoded-bit scope ring
  t->playing = 0;
  if (was_playing) tape_play(dev, 1);  // start_block enters block_ordinal
}

// Drain decoded data bits recorded since the last call (host BITS-view scope):
// copy up to `max` bits (0/1) into `out`, oldest first, and return the count.
int tape_drain_bits(const Device* dev, uint8_t* out, int max) {
  tape_state* t = self_of(dev->self);
  int count = 0;
  while (t->bit_rd != t->bit_wr && count < max)
    out[count++] = t->bit_ring[t->bit_rd++];
  return count;
}

void tape_line_mode(const Device* dev, int on) {
  self_of(dev->self)->line_mode = on ? 1 : 0;
}

void tape_line_level(const Device* dev, int level) {
  self_of(dev->self)->line_level = level ? 1 : 0;
}

}  // extern "C"
