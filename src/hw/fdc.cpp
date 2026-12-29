/* fdc.cpp — the µPD765A floppy disc controller Device. See
 * docs/hardware/fdc-device.md.
 *
 * Partial decode A10 = 0 AND A7 = 0: A8 = 0 is the motor latch, A8 = 1 the FDC
 * (A0: main status vs data register). Polled non-DMA only — /INT and DRQ are
 * unconnected on the CPC, so nothing but cpu.data is ever driven. The disc
 * turns in real time (docs §7); only the command and result bytes are
 * immediate. */

#include "fdc.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <new>

#include "board.h"
#include "flux.h"  // Stage 3: per-track, per-revolution flux decode
#include "state_load.h"

namespace {

enum : uint8_t { PH_CMD = 0, PH_EXEC = 1, PH_RESULT = 2, PH_BUSY = 3 };

constexpr int kMaxTracks = 102;  // what fits in a DSK header
constexpr int kMaxSides = 2;
constexpr int kMaxSectors = 29;  // what fits in a Track-Info block

// --- The rotating medium (docs §7): everything exact in 16 MHz master cycles
// ---
constexpr uint32_t kRevCycles = 3200000;  // 200 ms/revolution at 300 RPM
constexpr uint32_t kByteCycles = 512;  // 32 µs/byte cell (DD MFM, 250 kbit/s)
constexpr uint32_t kCellsPerTrack = kRevCycles / kByteCycles;  // 6250
constexpr uint64_t kSpinUpCycles = 8000000;  // 500 ms motor spin-up → ready
constexpr uint32_t kCyclesPerMs = 16000;

// Motor state machine.
enum : uint8_t { M_OFF = 0, M_SPINUP = 1, M_READY = 2 };
// Scheduled (BUSY-phase) completions.
enum : uint8_t {
  P_NONE = 0,
  P_READ_ID = 1,
  P_DATA_START = 2,
  P_FAIL = 3,
  P_FORMAT_DONE = 4
};

// Command-phase bytes (index into cmd[]), µPD765A layout.
enum : uint8_t {
  C_CODE = 0,
  C_UNIT = 1,
  C_C = 2,
  C_H = 3,
  C_R = 4,
  C_N = 5,
  C_EOT = 6,
  C_DTL = 8
};
// Result-phase bytes (index into res[]).
enum : uint8_t {
  R_ST0 = 0,
  R_ST1 = 1,
  R_ST2 = 2,
  R_C = 3,
  R_H = 4,
  R_R = 5,
  R_N = 6
};

// One sector's descriptor: the ID field plus a window into the caller's image,
// plus its angular position on the spinning track (System 34 layout, docs §7).
struct fdc_sector {
  uint8_t chrn[4];  // C, H, R, N as recorded in the ID field
  uint8_t st1,
      st2;          // per-sector status from the DSK (CRC-error emulation etc.)
  uint32_t off;     // absolute offset of the data in the attached image
  uint16_t stored;  // bytes stored for this sector (one copy); 0 = no data
  uint16_t copies;  // copies stored one behind the other (weak sectors)
  uint16_t next_copy;  // the one the next read returns
  uint16_t idam_at;    // byte cell where the ID field (incl. CRC) completes
  uint16_t data_at;    // byte cell where the first data byte passes the head
};

struct fdc_track {
  uint8_t sectors = 0;    // 0 = unformatted
  uint32_t data_off = 0;  // absolute offset of the track's data block
  uint32_t data_len =
      0;  // total stored bytes (transfer overruns wrap inside it)
  fdc_sector sec[kMaxSectors] = {};
};

constexpr size_t kFluxPayload = FLUX_TRACK_PAYLOAD;
constexpr int kFluxRevs = 2;    // revolutions cached per track
constexpr int kFluxCyls = 84;   // cylinders a flux file can be saved with
constexpr size_t kRaw = 16384;  // the longest READ TRACK field (N = 7)

// Where the bytes of the read in progress come from.
enum : uint8_t { SRC_IMAGE = 0, SRC_FLUX = 1, SRC_RAW = 2 };

// The caller attachment + parsed geometry: live wiring (docs §5), never
// serialized. MUST stay the LAST member of fdc_state — save/load cover only the
// bytes before it (offsetof(fdc_state, media)).
struct fdc_media {
  uint8_t* image = nullptr;  // caller-owned DSK buffer, mutated by writes (§10)
  size_t len = 0;
  bool dirty = false;  // buffer diverged from its file since attach/mark_clean
  uint8_t tracks = 0;
  uint8_t sides = 0;  // 1 or 2
  fdc_track track[kMaxTracks][kMaxSides];

  // Flux backend (Stage 3): when scp != nullptr it replaces the DSK image. The
  // track under the head is decoded on demand into a per-revolution cache; the
  // serving revolution follows the platter (docs flux-media.md §7).
  const uint8_t* scp = nullptr;  // caller-owned SCP dump
  size_t scp_len = 0;
  uint8_t scp_revs = 0;      // revolutions captured in the file
  uint8_t cache_cyl = 0xFF;  // cylinder currently cached (0xFF = none)
  uint8_t cache_revs = 1;    // revolutions represented in the cache (1..2)
  fdc_track cache_trk[kFluxRevs];

  // Hybrid writable-flux state (Stage 2). backing == FDC_BACKING_FLUX marks a
  // flux medium; a written track flips track_dirty[t] and serves `image` (the
  // synthesized DSK overlay) from then on, while clean tracks keep serving the
  // rotating cache above. Both members sit AFTER kSaveBytes (media is excluded
  // from the state hash) and are value-initialized — never serialized.
  uint8_t backing = FDC_BACKING_SECTOR;
  bool track_dirty[kMaxTracks] = {};  // per-cylinder: written → serve `image`

  // The owner's way to make `image` longer (fdc_media_set_grow), or nullptr.
  FdcGrowFn grow = nullptr;
  void* grow_ctx = nullptr;
};

bool flux_backed(const fdc_media* m) { return m->scp != nullptr; }

// Does cylinder `t` read from the rotating flux cache (vs the DSK `image`)? A
// flux medium serves the cache for every track that has NOT been written; a
// written (dirty) track — and any sector-backed medium — serves `image`. This
// is the whole hybrid: untouched protected tracks stay lossless, written tracks
// become standard MFM (docs flux-media.md §7).
bool serve_from_flux(const fdc_media* m, uint8_t t) {
  return m->backing == FDC_BACKING_FLUX && t < kMaxTracks && !m->track_dirty[t];
}
bool parse_dsk(fdc_media* m, uint8_t* p, size_t len);  // defined below

struct fdc_state {
  uint8_t phase = PH_CMD;
  uint8_t cmd[9] = {0};  // command-phase accumulator (opcode + parameters)
  uint8_t cmd_len = 0, cmd_count = 0;
  uint8_t mt = 0, mf = 0,
          sk = 0;        // opcode modifier bits (only SK is modeled)
  uint8_t res[7] = {0};  // result-phase buffer
  uint8_t res_len = 0, res_count = 0;
  bool dir_to_cpu = false;  // execution-phase direction (DIO while EXM)
  bool motor = false;       // the any-drive motor latch (as written by the CPU)
  uint8_t track_pos[2] = {0, 0};  // physical head position per unit (mechanics)
  uint8_t sector_idx = 0;  // rotational index on the current track (unit 0)
  bool seek_done[2] = {false, false};
  bool status_changed[2] = {false, false};
  uint8_t srt_hut = 0,
          hlt_nd = 0;  // SPECIFY latches (SRT drives the seek time)
  // Bit per unit: the last SEEK found the drive not ready. In a byte that was
  // padding: a blob of another size would be refused in older snapshots.
  uint8_t seek_not_ready = 0;
  // In-flight execution-phase transfer window (absolute image offsets).
  uint32_t data_pos = 0, remaining = 0;
  uint32_t trk_begin = 0, trk_end = 0;
  // --- the rotating medium (docs §7) ---
  uint64_t now = 0;          // master-cycle clock (advances every tick)
  uint32_t rot = 0;          // rotation phase in master cycles [0, kRevCycles)
  uint32_t rev_count = 0;    // completed revolutions (selects the flux capture)
  uint8_t source = 0;        // SRC_*: where the current read's bytes are
  uint8_t serve_rev = 0;     // which cached revolution the transfer serves
  uint8_t motor_st = M_OFF;  // OFF → SPINUP → READY
  uint64_t motor_ready_at = 0;  // spin-up completion time
  bool seeking[2] = {false, false};
  uint8_t seek_target[2] = {0, 0};
  uint64_t next_step_at[2] = {0,
                              0};  // per-step engine: when the next STEP fires
  uint64_t step_period[2] = {0, 0};  // (16 - SRT) * 2 ms, latched per seek
  uint8_t pending = P_NONE;          // scheduled completion while PH_BUSY
  uint8_t pend_idx = 0;  // READ ID: the sector it targets; READ TRACK: fields
                         // read so far
  uint64_t due_at = 0;   // when the pending op completes / data starts
  uint64_t next_byte_at =
      0;  // execution phase: when the current byte is readable
  uint8_t out_latch = 0xFF;  // byte held across the master cycles of one access
  bool access_prev = false;  // previous cycle was an owned data/motor access
  uint8_t st_latch[3] = {0, 0, 0};  // ST0..ST2 of the last completed operation
  uint32_t sectors_read = 0;  // introspection: sectors delivered by READ DATA
  // --- writes + FORMAT (docs §10) ---
  uint8_t wr_deleted = 0;   // in-flight write is WRITE DELETED (sets ST2 CM)
  uint32_t wr_st2_off = 0;  // image offset of the sector's Track-Info ST2 byte
  uint8_t fmt_ids[4 * kMaxSectors] = {0};  // FORMAT: collected C/H/R/N stream
  uint8_t fmt_pos = 0;                     // bytes of fmt_ids received

  fdc_media media;   // live wiring — everything from here on is NOT serialized
  fdc_media media1;  // drive B (unit 1)

  // Mechanical event ring (fdc.h): live telemetry for the audio bridge.
  // Sits AFTER `media`, outside the kSaveBytes prefix. Drop-oldest overflow.
  FdcEvent ev[64];
  uint8_t ev_head = 0, ev_count = 0;

  uint8_t cache_pay[2][kFluxRevs][kFluxPayload] = {};  // per-drive payloads
  uint32_t wr_stride = 0;  // the sector being written: its copies, all written
  uint16_t wr_copies = 1;
  uint8_t raw[kRaw] = {};  // READ TRACK: the current field and what follows it
  bool raw_ready = false;
  FdcExternal external[2] = {};
  FdcPacket packet{};  // filled only by a fresh command on an attached drive
};
static_assert(offsetof(fdc_state, data_pos) == 36,
              "the saved part of the state keeps its layout, or older "
              "snapshots are read wrong");

fdc_state* self_of(void* self) { return static_cast<fdc_state*>(self); }

// Log a mechanical event for the audio bridge (drop-oldest on overflow).
void push_event(fdc_state* f, uint8_t type, uint8_t arg) {
  constexpr uint8_t kCap = 64;
  if (f->ev_count == kCap) {  // full: sacrifice the oldest
    f->ev_head = static_cast<uint8_t>((f->ev_head + 1) % kCap);
    f->ev_count--;
  }
  f->ev[(f->ev_head + f->ev_count) % kCap] = FdcEvent{f->now, type, arg};
  f->ev_count++;
}

// The motor changed without a write to its latch: a reset, or a state loaded
// over a running machine. Whoever follows the events has to hear of it.
void push_motor_change(fdc_state* f, bool was_on) {
  const bool on = f->motor_st != M_OFF;
  if (on != was_on) push_event(f, on ? FDC_EV_MOTOR_ON : FDC_EV_MOTOR_OFF, 0);
}

// ---------------------------------------------------------------- helpers ---

// The medium behind the addressed unit: 0 = drive A (media), 1 = drive B
// (media1). Each flux drive has its own cached revolutions.
fdc_media* sel_media(fdc_state* f, uint8_t unit) {
  return (unit & 1) ? &f->media1 : &f->media;
}
const fdc_media* sel_media(const fdc_state* f, uint8_t unit) {
  return (unit & 1) ? &f->media1 : &f->media;
}

bool drive_ready(const fdc_state* f, uint8_t unit) {
  // Either drive can hold media now; ready = disc in + motor SPUN UP (docs
  // §6/§7 — the latch alone is not enough, the platter takes ~500 ms to reach
  // speed; the one motor line spins whichever unit is selected).
  if (unit > 1)
    return false;  // the CPC disc interface wires exactly two drives
  const FdcExternal& ext = f->external[unit];
  if (ext.transfer) return f->motor_st == M_READY && ext.online(ext.ctx);
  const fdc_media* m = sel_media(f, unit);
  const bool disc_in = (m->image != nullptr || flux_backed(m)) && m->tracks > 0;
  return disc_in && f->motor_st == M_READY;
}

// Decode the cylinder under the head into the per-revolution cache (flux
// backend). Called lazily whenever the map is needed; a no-op when the cache
// already holds this cylinder. Decode errors leave an unformatted track.
void ensure_flux_cache(fdc_state* f, uint8_t unit) {
  fdc_media* m = sel_media(f, unit);
  const uint8_t cyl = f->track_pos[unit];
  if (m->cache_cyl == cyl) return;
  m->cache_revs = (m->scp_revs >= kFluxRevs) ? kFluxRevs : 1;
  for (uint8_t r = 0; r < m->cache_revs; ++r) {
    fdc_track* trk = &m->cache_trk[r];
    *trk = fdc_track{};
    FluxTrack ft;
    if (flux_decode_track_rev(m->scp, m->scp_len, cyl, r, &ft,
                              f->cache_pay[unit][r], kFluxPayload) != 0)
      continue;  // unreadable: nothing under the head this revolution
    trk->sectors =
        static_cast<uint8_t>(ft.count < kMaxSectors ? ft.count : kMaxSectors);
    trk->data_off = 0;  // offsets are relative to the payload
    trk->data_len = ft.payload_used;
    for (int i = 0; i < trk->sectors; ++i) {
      const FluxSector* fs = &ft.sec[i];
      fdc_sector* sec = &trk->sec[i];
      std::memcpy(sec->chrn, fs->chrn, 4);
      sec->st1 = fs->st1;
      sec->st2 = fs->st2;
      sec->off = fs->off;
      sec->stored = fs->len;
      sec->idam_at = fs->idam_cell;  // angles measured from the real bitstream
      sec->data_at = fs->data_cell;
    }
  }
  m->cache_cyl = cyl;
}

// The cached revolution passing the head right now (flux backend).
uint8_t passing_rev(const fdc_state* f) {
  return static_cast<uint8_t>(f->rev_count %
                              sel_media(f, f->cmd[C_UNIT])->cache_revs);
}

// The revolution that will be passing when byte cell `cell` next arrives
// (crossing the index hole advances the capture — the platter keeps turning).
uint8_t rev_at_cell(const fdc_state* f, uint16_t cell) {
  const uint32_t target = static_cast<uint32_t>(cell) * kByteCycles;
  uint8_t rev = passing_rev(f);
  if (target <= f->rot)
    rev = static_cast<uint8_t>((rev + 1) %
                               sel_media(f, f->cmd[C_UNIT])->cache_revs);
  return rev;
}

// --- Angular position helpers (docs §7) ------------------------------------

// Master cycles until byte cell `cell` next passes under the head (a full
// revolution if it is passing right now).
uint64_t cycles_until_cell(const fdc_state* f, uint16_t cell) {
  const uint32_t target = static_cast<uint32_t>(cell) * kByteCycles;
  const uint32_t delta =
      (target >= f->rot) ? target - f->rot : kRevCycles - f->rot + target;
  return delta ? delta : kRevCycles;
}

// Master cycles until the data of `sec`. The chip has to read the ID first, so
// when that has just gone by, the data behind it is a revolution away.
uint64_t cycles_until_data(const fdc_state* f, const fdc_sector* sec) {
  const uint32_t gap =
      (sec->data_at + kCellsPerTrack - sec->idam_at) % kCellsPerTrack;
  return cycles_until_cell(f, sec->idam_at) + (uint64_t{gap} * kByteCycles);
}

// Master cycles until the second index pulse from here: where the chip gives
// up a search.
uint64_t cycles_until_second_index(const fdc_state* f) {
  return (kRevCycles - f->rot) + uint64_t{kRevCycles};
}

// A data field follows the ID. An image can store bytes for a sector and still
// say that its data mark is missing: the chip never finds those.
bool has_data(const fdc_sector* sec) {
  return sec->stored != 0 && (sec->st2 & 0x01) == 0;
}

// Index of the sector whose ID field arrives next (angularly) on `trk`.
uint8_t next_idam_index(const fdc_state* f, const fdc_track* trk) {
  uint8_t best = 0;
  uint64_t best_dt = ~0ull;
  for (uint8_t i = 0; i < trk->sectors; ++i) {
    const uint64_t dt = cycles_until_cell(f, trk->sec[i].idam_at);
    if (dt < best_dt) {
      best_dt = dt;
      best = i;
    }
  }
  return best;
}

// The image's track under the head, whatever a read is served from.
fdc_track* image_track(fdc_state* f, uint8_t unit, uint8_t head) {
  fdc_media* m = sel_media(f, unit);
  const uint8_t t = f->track_pos[unit & 1];
  if (m->image == nullptr || t >= m->tracks) return nullptr;
  const uint8_t side = (m->sides > 1) ? (head & 1) : 0;
  fdc_track* trk = &m->track[t][side];
  return trk->sectors ? trk : nullptr;
}

// The track under the head of the addressed unit, or nullptr if the head sits
// past the image / the track is unformatted. Single-sided images ignore HD.
// Flux backend: the on-demand cache of the currently-passing revolution.
fdc_track* head_track(fdc_state* f, uint8_t unit, uint8_t head) {
  if (unit > 1) return nullptr;
  fdc_media* m = sel_media(f, unit);
  const uint8_t t = f->track_pos[unit];
  if (serve_from_flux(m, t)) {
    if (t >= m->tracks) return nullptr;
    ensure_flux_cache(f, unit);
    fdc_track* trk = &m->cache_trk[passing_rev(f)];
    return trk->sectors ? trk : nullptr;
  }
  return image_track(f, unit, head);
}

// Clear the result buffer and preload ST0 with unit/head + Abnormal/Not-Ready
// when the drive is not ready. Returns readiness.
bool init_status(fdc_state* f, uint8_t unit) {
  std::memset(f->res, 0, sizeof(f->res));
  uint8_t st0 = f->cmd[C_UNIT] & 7;
  const bool ready = drive_ready(f, unit);
  if (!ready) st0 |= 0x48;  // Abnormal Termination + Not Ready
  f->res[R_ST0] = st0;
  return ready;
}

// GOLDEN-MASTER DIVERGENCE A (docs §4b, beads-7mo4): the result CHRN is the
// command's CHRN as it stands, so a read that ran to EOT reports R = EOT — NOT
// the datasheet Table-2 cylinder rollover (C+1, R=01). That rollover is
// specified for *Terminal-Count*-terminated reads; the CPC has no TC line and
// always terminates abnormally with EN, a path the primary sources do not
// unambiguously resolve. AMSDOS never reads this R (success = ST-bytes;
// disc-change = READ ID), so we keep the oracle value rather than guess.
void load_result_chrn(fdc_state* f) {
  f->res[R_C] = f->cmd[C_C];
  f->res[R_H] = f->cmd[C_H];
  f->res[R_R] = f->cmd[C_R];
  f->res[R_N] = f->cmd[C_N];
}

// SCAN EQUAL / LOW OR EQUAL / HIGH OR EQUAL: the CPU sends the bytes, and the
// chip compares them with the disc's.
bool is_scan(const fdc_state* f) {
  const uint8_t op = f->cmd[C_CODE];
  return op == 0x11 || op == 0x19 || op == 0x1D;
}

void enter_result(fdc_state* f) {
  f->phase = PH_RESULT;
  f->res_count = 0;
  f->st_latch[0] = f->res[R_ST0];
  f->st_latch[1] = f->res[R_ST1];
  f->st_latch[2] = f->res[R_ST2];
}

void enter_cmd(fdc_state* f) {
  f->phase = PH_CMD;
  f->cmd_count = 0;
}

// Normal end-of-transfer termination: AT + End-of-Cylinder, then GOLDEN-MASTER
// DIVERGENCE C (docs §4b, beads-7mo4): the datasheet defines no result-code
// masking; this priority (error over cylinder-end; data-error over control
// mark) is Caprice32's synthesis, which AMSDOS's retry path was validated
// against. Keep it verbatim.
void set_end_status(fdc_state* f) {
  if (is_scan(f)) {
    // A scan ends normally, with or without a hit: ST2 tells which. Only an
    // error makes its end abnormal.
    if ((f->res[R_ST1] & 0x35) || (f->res[R_ST2] & 0x21)) f->res[R_ST0] |= 0x40;
    load_result_chrn(f);
    return;
  }
  f->res[R_ST0] |= 0x40;  // AT
  f->res[R_ST1] |= 0x80;  // End of Cylinder
  // With SK set, a Control Mark tells of sectors skipped on the way; it did
  // not end the transfer.
  const uint8_t marks = f->sk ? 0x3F : 0x7F;
  if ((f->res[R_ST1] & 0x7F) || (f->res[R_ST2] & marks)) {  // real error bits?
    f->res[R_ST1] &= 0x7F;  // the error, not the cylinder end, is the story
    if ((f->res[R_ST1] & 0x20) || (f->res[R_ST2] & 0x20)) {  // DE and/or DD?
      f->res[R_ST2] &= 0xBF;                    // mask out Control Mark
    } else if (f->res[R_ST2] & marks & 0x40) {  // Control Mark only?
      f->res[R_ST0] &= 0x3F;                    // not abnormal
      f->res[R_ST1] &= 0x7F;
    }
  }
  load_result_chrn(f);
}

void finish_with_status(fdc_state* f) {
  set_end_status(f);
  enter_result(f);
}

// End the command with the status already in the result buffer, but only once
// `cycles` have passed: the disc has to turn that far first.
void end_after(fdc_state* f, uint64_t cycles) {
  load_result_chrn(f);
  f->pending = P_FAIL;
  f->due_at = f->now + cycles;
  f->phase = PH_BUSY;
}

void fail_after(fdc_state* f, uint64_t cycles) {
  f->res[R_ST0] |= 0x40;  // AT
  end_after(f, cycles);
}

// Not one address mark on the track.
void fail_no_marks(fdc_state* f) {
  f->res[R_ST1] |= 0x01;  // Missing Address Mark
  fail_after(f, cycles_until_second_index(f));
}

// Name the sector behind the one the command names now. With MT, a command that
// is through with side 0 of a two-sided disc goes on with sector 1 of side 1.
enum : uint8_t { NEXT_SECTOR, NEXT_NONE, NEXT_PAST_EOT };
uint8_t next_sector(fdc_state* f) {
  const uint8_t eot = f->cmd[C_EOT];
  if (f->cmd[C_R] != eot) {
    // STP (where the others have DTL): a scan can take every second sector.
    const int step = is_scan(f) && f->cmd[C_DTL] == 2 ? 2 : 1;
    if (step == 2 && f->cmd[C_R] + 1 == eot) return NEXT_PAST_EOT;
    f->cmd[C_R] = static_cast<uint8_t>(f->cmd[C_R] + step);
    return NEXT_SECTOR;
  }
  if (!f->mt || (f->cmd[C_UNIT] & 4) != 0 ||
      sel_media(f, f->cmd[C_UNIT] & 1)->sides < 2)
    return NEXT_NONE;
  f->cmd[C_UNIT] |= 4;
  f->cmd[C_H] ^= 1;
  f->cmd[C_R] = 1;
  f->res[R_ST0] |= 4;
  return NEXT_SECTOR;
}

// Locate the sector whose ID matches the command's C/H/R/N on `trk`, starting
// at the rotational index, at most two index passes. Accumulates ST2 Bad/No
// Cylinder along the way and leaves the rotational index where the scan ended.
fdc_sector* find_sector(fdc_state* f, fdc_track* trk) {
  fdc_sector* found = nullptr;
  int loops = 0;
  uint32_t idx = f->sector_idx;
  if (idx >= trk->sectors) idx = 0;
  do {
    if (std::memcmp(trk->sec[idx].chrn, &f->cmd[C_C], 4) == 0) {
      found = &trk->sec[idx];
      f->res[R_ST2] &= static_cast<uint8_t>(~(0x02 | 0x10));  // clear BC + NC
      break;
    }
    const uint8_t cyl = trk->sec[idx].chrn[0];
    if (cyl == 0xFF)
      f->res[R_ST2] |= 0x02;  // Bad Cylinder
    else if (cyl != f->cmd[C_C])
      f->res[R_ST2] |= 0x10;  // No Cylinder
    if (++idx >= trk->sectors) {
      idx = 0;
      loops++;
    }
  } while (loops < 2);
  if (f->res[R_ST2] & 0x02) f->res[R_ST2] &= static_cast<uint8_t>(~0x10);
  f->sector_idx = static_cast<uint8_t>(idx);
  return found;
}

// Transfer length demanded by the command: 128 << N, or DTL when N = 0. A
// sector of that kind has 128 bytes, and at least one is always transferred.
uint32_t xfer_length(const fdc_state* f) {
  if (f->cmd[C_N] == 0) {
    uint32_t const dtl = f->cmd[C_DTL];
    return dtl == 0 || dtl > 0x80 || is_scan(f) ? 0x80 : dtl;
  }
  return 128u << (f->cmd[C_N] & 0x07);
}

// Start (or chain to) the transfer of the sector the command currently names.
// The scan begins at the current angular position; a miss is reported as No
// Data only at the second index pulse (the real search bound). On a hit the
// transfer begins when the sector's data field reaches the head. `reading` is
// what happens to the disc: reads and scans leave it alone, writes (docs §10)
// change it.
void start_sector(fdc_state* f, fdc_track* trk, bool reading) {
  const bool want_deleted = f->cmd[C_CODE] == 0x0C;
  f->sector_idx = next_idam_index(f, trk);  // scan from the head's position
  fdc_sector* sec = nullptr;
  bool other_mark = false;  // the data mark is not the kind the command reads
  for (;;) {
    sec = find_sector(f, trk);
    if (sec == nullptr) {
      f->res[R_ST1] |= 0x04;  // No Data
      fail_after(f, cycles_until_second_index(f));
      return;
    }
    // An ID with no data field behind it. (A write makes a new one, where the
    // image has room for it.)
    if (reading ? !has_data(sec) : sec->stored == 0) {
      f->res[R_ST1] |= 0x01;  // Missing Address Mark
      f->res[R_ST2] |= 0x01;  // ... in the data field
      fail_after(f, cycles_until_data(f, sec));
      return;
    }
    other_mark = reading && ((sec->st2 & 0x40) != 0) != want_deleted;
    if (!other_mark || !f->sk) break;
    // SK: pass over this sector and look for the next one.
    f->res[R_ST2] |= 0x40;  // Control Mark
    const uint8_t side = f->cmd[C_UNIT] & 4;
    const uint8_t next = next_sector(f);
    if (next == NEXT_PAST_EOT) {
      f->res[R_ST1] |= 0x04;  // No Data
      fail_after(f, cycles_until_second_index(f));
      return;
    }
    if (next == NEXT_NONE) {
      if (is_scan(f)) f->res[R_ST2] |= 0x04;  // Scan Not Satisfied
      set_end_status(f);
      end_after(f, cycles_until_data(f, sec));
      return;
    }
    f->sector_idx++;
    if ((f->cmd[C_UNIT] & 4) != side) {  // on to the other side
      trk = head_track(f, f->cmd[C_UNIT] & 1, 1);
      if (trk == nullptr) {
        fail_no_marks(f);
        return;
      }
      f->sector_idx = next_idam_index(f, trk);
    }
  }
  const uint8_t sunit = f->cmd[C_UNIT] & 1;
  f->source =
      (reading && serve_from_flux(sel_media(f, sunit), f->track_pos[sunit]))
          ? SRC_FLUX
          : SRC_IMAGE;
  if (f->source == SRC_FLUX) {
    // Serve the revolution that will be passing when the data field arrives —
    // the physical substrate of weak/fuzzy protection bits (flux-media.md §7):
    // re-reads land on different captures and return their differing bytes,
    // with each capture's own CRC status.
    f->serve_rev = rev_at_cell(f, sec->idam_at);
    if (sec->data_at < sec->idam_at)  // the index hole lies between the two
      f->serve_rev = static_cast<uint8_t>(
          (f->serve_rev + 1) % sel_media(f, f->cmd[C_UNIT])->cache_revs);
    fdc_track* strk = &sel_media(f, sunit)->cache_trk[f->serve_rev];
    const fdc_sector* want = sec;
    int best = kCellsPerTrack;
    for (int i = 0; i < strk->sectors; ++i) {
      if (std::memcmp(strk->sec[i].chrn, want->chrn, 4) != 0) continue;
      // The same ID can be on the track twice: take the one at this angle.
      const int away = std::abs(strk->sec[i].idam_at - want->idam_at);
      if (away >= best || !has_data(&strk->sec[i])) continue;
      best = away;
      sec = &strk->sec[i];  // this revolution's copy: payload + status
      trk = strk;
    }  // absent on that capture: fall back to the scanned revolution's copy
    if (sec == want) f->serve_rev = passing_rev(f);
  }
  f->data_pos = sec->off;
  if (reading) {
    f->res[R_ST1] = sec->st1 & 0x25;  // DE / ND / MA (per revolution when flux)
    f->res[R_ST2] = static_cast<uint8_t>(
        (f->res[R_ST2] & (f->sk ? 0x52 : 0x12)) | (sec->st2 & 0x21) |
        (other_mark ? 0x40 : 0) | (is_scan(f) ? 0x08 : 0));  // equal so far
    if (sec->copies > 1) {
      f->data_pos += uint32_t{sec->next_copy} * sec->stored;
      sec->next_copy =
          static_cast<uint16_t>((sec->next_copy + 1) % sec->copies);
    }
  } else {
    // A write lays down a new mark and CRC, whatever the old ones were.
    // Remember where this sector's Track-Info ST2 byte lives: the image has
    // to say so too (docs §10).
    f->res[R_ST1] = 0;
    f->res[R_ST2] &= 0x12;
    const uint32_t track_info = trk->data_off - 0x100;
    f->wr_st2_off = track_info + 0x18 + (8u * f->sector_idx) + 5;
    f->wr_stride = sec->stored;
    f->wr_copies = sec->copies;
  }
  f->remaining = xfer_length(f);
  f->trk_begin = trk->data_off;
  f->trk_end = trk->data_off + trk->data_len;
  f->dir_to_cpu = reading && !is_scan(f);
  f->pending = P_DATA_START;
  f->due_at = f->now + cycles_until_data(f, sec);  // rotational latency
  f->phase = PH_BUSY;
}

// A physical packet is never retried. USB runs at command/sector boundaries,
// while the byte pacing and end-of-cylinder result remain the 765's.
void physical_error(fdc_state* f, uint8_t st0, uint8_t st1, uint8_t st2 = 0) {
  f->res[R_ST0] = (f->cmd[C_UNIT] & 7) | (st0 & 0xf8) | 0x40;
  f->res[R_ST1] = st1;
  f->res[R_ST2] = st2;
  enter_result(f);
}

bool physical_transfer(fdc_state* f) {
  FdcPacket& p = f->packet;
  const auto& ext = f->external[p.unit];
  if (!ext.transfer || !drive_ready(f, p.unit) || f->cmd[C_CODE] != p.op ||
      f->track_pos[p.unit] != p.cylinder) {
    physical_error(f, 0x48, 0);
    return false;
  }
  ext.transfer(ext.ctx, &p);
  if (p.st0 & 0xc8) {
    physical_error(f, p.st0, p.st1, p.st2);
    return false;
  }
  f->res[R_ST1] = p.st1;
  f->res[R_ST2] = p.st2;
  return true;
}

void physical_start(fdc_state* f, uint8_t unit) {
  const uint8_t op = f->cmd[C_CODE];
  const uint8_t head = (f->cmd[C_UNIT] >> 2) & 1;
  const bool ready = init_status(f, unit);
  FdcPacket& p = f->packet;
  p = {};
  p.op = op;
  p.unit = unit;
  p.cylinder = f->track_pos[unit];
  p.head = head;
  if (op == 0x0a || op == 0x0d) {
    f->res[R_C] = p.cylinder;
    f->res[R_H] = head;
    if (op == 0x0d) f->res[R_N] = f->cmd[2];
  } else {
    load_result_chrn(f);
    std::memcpy(p.chrn, f->cmd + C_C, 4);
  }
  if (!ready || (f->cmd[C_UNIT] & 2) || p.cylinder >= 80 || f->seeking[unit]) {
    physical_error(f, 0x48, 0);
    return;
  }
  if (!f->mf || (op != 0x0a && op != 0x0d && op != 0x05 && op != 0x06)) {
    physical_error(f, 0x40, 4);  // no FM, READ TRACK, SCAN or deleted commands
    return;
  }
  if ((op == 5 || op == 0x0d) && !f->external[unit].writable) {
    physical_error(f, 0x40, 2);
    return;
  }
  if (op == 0x0a) {
    if (!physical_transfer(f)) return;
    std::memcpy(f->res + R_C, p.chrn, 4);
    enter_result(f);
    return;
  }
  if (op == 0x0d) {
    p.count = f->cmd[3];
    p.gap = f->cmd[4];
    p.fill = f->cmd[5];
    if (f->cmd[2] != 2 || !p.count || p.count > 10) {
      physical_error(f, 0x40, 4);
      return;
    }
    f->fmt_pos = 0;
  } else {
    if (p.chrn[3] != 2 || f->cmd[C_R] > f->cmd[C_EOT]) {
      physical_error(f, 0x40, 4);
      return;
    }
    if (op == 6 && !physical_transfer(f)) return;
    f->data_pos = 0;
    f->remaining = f->trk_end = sizeof(p.bytes);
    f->trk_begin = 0;
  }
  f->dir_to_cpu = op == 6;
  f->phase = PH_BUSY;
  f->pending = P_DATA_START;
  f->due_at = f->now + kByteCycles;
}

// The transfer of one sector went well: on to the next, or to the end.
void continue_sectors(fdc_state* f, bool reading) {
  const uint8_t next = next_sector(f);
  if (next == NEXT_NONE) {
    finish_with_status(f);  // reached EOT: AT + EN (docs §4)
    return;
  }
  if (next == NEXT_PAST_EOT) {
    f->res[R_ST1] |= 0x04;  // No Data
    fail_after(f, cycles_until_second_index(f));
    return;
  }
  const uint8_t unit = f->cmd[C_UNIT] & 1;
  const uint8_t head = (f->cmd[C_UNIT] >> 2) & 1;
  if (f->external[unit].transfer) {
    physical_start(f, unit);
    return;
  }
  fdc_track* trk =
      reading ? head_track(f, unit, head) : image_track(f, unit, head);
  if (trk != nullptr)
    start_sector(f, trk, reading);
  else
    fail_no_marks(f);
}

// ---------------------------------------------------------- READ TRACK ------

uint16_t field_crc(const uint8_t* head, size_t head_len, const uint8_t* data,
                   size_t data_len) {
  uint16_t crc = 0xFFFF;
  const auto add = [&crc](uint8_t b) {
    crc ^= static_cast<uint16_t>(b << 8);
    for (int i = 0; i < 8; i++)
      crc = static_cast<uint16_t>((crc & 0x8000) ? (crc << 1) ^ 0x1021
                                                 : crc << 1);
  };
  for (size_t i = 0; i < head_len; i++) add(head[i]);
  for (size_t i = 0; i < data_len; i++) add(data[i]);
  return crc;
}

// The byte at byte cell `cell` of a DSK track, which stores the data fields
// only: the rest is the System 34 layout parse_dsk() spaced them out by.
uint8_t image_track_byte(const fdc_media* m, const fdc_track* trk,
                         uint32_t cell) {
  const fdc_sector* sec = nullptr;
  uint32_t at = kCellsPerTrack;  // cells since that sector's sync field began
  for (uint8_t i = 0; i < trk->sectors; ++i) {
    const uint32_t since =
        (cell + 22 + kCellsPerTrack - trk->sec[i].idam_at) % kCellsPerTrack;
    if (since >= at) continue;
    at = since;
    sec = &trk->sec[i];
  }
  if (sec == nullptr) return 0x4E;
  const uint8_t id[8] = {0xA1,         0xA1,         0xA1,
                         0xFE,         sec->chrn[0], sec->chrn[1],
                         sec->chrn[2], sec->chrn[3]};
  if (at < 12) return 0x00;
  if (at < 20) return id[at - 12];
  if (at < 22) {
    const uint16_t crc = field_crc(id, 8, nullptr, 0);
    return static_cast<uint8_t>(at == 20 ? crc >> 8 : crc);
  }
  if (at >= 44 && has_data(sec)) {
    const uint8_t mark[4] = {
        0xA1, 0xA1, 0xA1,
        static_cast<uint8_t>((sec->st2 & 0x40) ? 0xF8 : 0xFB)};
    if (at < 56) return 0x00;
    if (at < 60) return mark[at - 56];
    const uint32_t pos = at - 60;
    if (pos < sec->stored) return m->image[sec->off + pos];
    // An image that stores more than the sector holds has its CRC in there.
    if (pos < sec->stored + 2u && sec->stored <= 128u << (sec->chrn[3] & 7)) {
      uint16_t crc = field_crc(mark, 4, m->image + sec->off, sec->stored);
      if (sec->st1 & 0x20) crc = static_cast<uint16_t>(~crc);
      return static_cast<uint8_t>(pos == sec->stored ? crc >> 8 : crc);
    }
  }
  if (cell >= 80 && cell < 92) return 0x00;  // the index mark behind gap 4a
  if (cell >= 92 && cell < 96) return cell < 95 ? 0xC2 : 0xFC;
  return 0x4E;
}

// Fill `raw` with what passes the head from the current sector's data mark on.
void read_raw_field(fdc_state* f) {
  f->raw_ready = true;
  std::memset(f->raw, 0xFF, sizeof(f->raw));
  const uint8_t unit = f->cmd[C_UNIT] & 1;
  const fdc_media* m = sel_media(f, unit);
  const uint32_t len = xfer_length(f);
  if (serve_from_flux(m, f->track_pos[unit])) {
    ensure_flux_cache(f, unit);
    const fdc_track* trk = &m->cache_trk[f->serve_rev % m->cache_revs];
    if (f->sector_idx < trk->sectors)
      flux_read_from_mark(m->scp, m->scp_len, f->track_pos[unit], f->serve_rev,
                          trk->sec[f->sector_idx].data_at, f->raw, len);
    return;
  }
  const fdc_track* trk = image_track(f, unit, (f->cmd[C_UNIT] >> 2) & 1);
  if (trk == nullptr || f->sector_idx >= trk->sectors) return;
  const fdc_sector* sec = &trk->sec[f->sector_idx];
  for (uint32_t i = 0; i < len; ++i)
    f->raw[i] =
        i < sec->stored
            ? m->image[sec->off + i]
            : image_track_byte(m, trk, (sec->data_at + i) % kCellsPerTrack);
}

// READ TRACK: transfer the next data field at or behind `idx` in the order
// they pass the head: from the next index hole on, or from where the head is.
void start_track_field(fdc_state* f, const fdc_track* trk, uint8_t idx,
                       bool from_index) {
  uint8_t tried = 0;
  while (tried < trk->sectors && !has_data(&trk->sec[idx])) {
    idx = static_cast<uint8_t>((idx + 1) % trk->sectors);
    tried++;
  }
  if (tried == trk->sectors) {  // not one data field on the track
    f->res[R_ST1] |= 0x01;      // Missing Address Mark
    f->res[R_ST2] |= 0x01;
    fail_after(f, cycles_until_second_index(f));
    return;
  }
  const fdc_sector* sec = &trk->sec[idx];
  // The ID is compared but decides nothing, and neither does a bad CRC. Asked
  // for another length than the sector's, the chip finds no CRC at the end.
  if (std::memcmp(sec->chrn, &f->cmd[C_C], 4) != 0) f->res[R_ST1] |= 0x04;
  if ((sec->st1 & 0x20) != 0 || xfer_length(f) != 128u << (sec->chrn[3] & 7)) {
    f->res[R_ST1] |= 0x20;
    f->res[R_ST2] |= 0x20;
  }
  f->sector_idx = idx;
  f->source = SRC_RAW;
  f->raw_ready = false;
  f->data_pos = f->trk_begin = 0;
  f->trk_end = kRaw;
  f->remaining = xfer_length(f);
  f->dir_to_cpu = true;
  f->pending = P_DATA_START;
  f->due_at = f->now + (from_index ? (kRevCycles - f->rot) +
                                         (uint64_t{sec->data_at} * kByteCycles)
                                   : cycles_until_cell(f, sec->data_at));
  f->phase = PH_BUSY;
}

// The next field after the one just transferred.
void continue_track(fdc_state* f, uint8_t head) {
  const uint8_t unit = f->cmd[C_UNIT] & 1;
  const fdc_track* trk = head_track(f, unit, head);
  if (trk == nullptr) {  // media vanished mid-command
    finish_with_status(f);
    return;
  }
  const uint8_t idx = next_idam_index(f, trk);
  const fdc_media* m = sel_media(f, unit);
  f->serve_rev = 0;
  if (serve_from_flux(m, f->track_pos[unit])) {
    f->serve_rev = rev_at_cell(f, trk->sec[idx].idam_at);
    if (idx < m->cache_trk[f->serve_rev].sectors)
      trk = &m->cache_trk[f->serve_rev];
  }
  start_track_field(f, trk, idx, false);
}

// ---------------------------------------------- track blocks in the image ---

bool is_extended(const uint8_t* dsk) {
  return std::memcmp(dsk, "EXTENDED", 8) == 0;
}

// Size of block `index` (track * sides + side) by the disc header; 0 = none.
uint32_t block_size(const uint8_t* dsk, uint32_t index) {
  if (index >= uint32_t{dsk[0x30]} * (dsk[0x31] & 3)) return 0;
  if (is_extended(dsk))
    return index < 0x100 - 0x34 ? uint32_t{dsk[0x34 + index]} << 8 : 0;
  return static_cast<uint32_t>(dsk[0x32]) | (dsk[0x33] << 8);
}

size_t block_offset(const uint8_t* dsk, uint32_t index) {
  size_t off = 0x100;
  for (uint32_t i = 0; i < index; ++i) off += block_size(dsk, i);
  return off;
}

uint32_t stored_size(const uint8_t* dsk, const uint8_t* track_info, int sec) {
  const uint8_t* si = track_info + 0x18 + (8 * static_cast<size_t>(sec));
  return is_extended(dsk) ? static_cast<uint32_t>(si[6]) | (si[7] << 8)
                          : 0x80u << (track_info[0x14] & 7);
}

// Whether block `index` holds the same sectors in two images of `len` bytes
// that both parsed.
bool same_track(const uint8_t* a, const uint8_t* b, uint32_t index) {
  const bool present = block_size(a, index) != 0;
  if (present != (block_size(b, index) != 0)) return false;
  if (!present) return true;
  const uint8_t* ta = a + block_offset(a, index);
  const uint8_t* tb = b + block_offset(b, index);
  if (ta[0x15] != tb[0x15]) return false;
  size_t bytes = 0;
  for (int i = 0; i < ta[0x15]; ++i) {
    const size_t si = 0x18 + (8 * static_cast<size_t>(i));
    const uint32_t size = stored_size(a, ta, i);
    if (std::memcmp(ta + si, tb + si, 6) != 0 || size != stored_size(b, tb, i))
      return false;
    bytes += size;
  }
  return std::memcmp(ta + 0x100, tb + 0x100, bytes) == 0;
}

// What parse_dsk() clears although it is not the image's.
struct media_wiring {
  explicit media_wiring(const fdc_media* m)
      : scp(m->scp),
        scp_len(m->scp_len),
        scp_revs(m->scp_revs),
        backing(m->backing),
        dirty(m->dirty),
        grow(m->grow),
        grow_ctx(m->grow_ctx) {
    std::memcpy(track_dirty, m->track_dirty, sizeof(track_dirty));
  }
  void restore(fdc_media* m) const {
    m->scp = scp;
    m->scp_len = scp_len;
    m->scp_revs = scp_revs;
    m->backing = backing;
    m->dirty = dirty;
    m->grow = grow;
    m->grow_ctx = grow_ctx;
    m->cache_cyl = 0xFF;  // force a re-decode if a clean track is read again
    std::memcpy(m->track_dirty, track_dirty, sizeof(track_dirty));
  }
  const uint8_t* scp;
  size_t scp_len;
  uint8_t scp_revs;
  uint8_t backing;
  bool dirty;
  FdcGrowFn grow;
  void* grow_ctx;
  bool track_dirty[kMaxTracks];
};

// Whether every track of a standard image lies inside its own block. The
// machine can write into the Track-Info headers of an image whose blocks
// overlap, so what parse_dsk() found there need not hold any more.
bool blocks_hold_their_tracks(const fdc_media* m) {
  const uint32_t blocks = uint32_t{m->image[0x30]} * m->sides;
  const uint32_t block = block_size(m->image, 0);
  for (uint32_t b = 0; b < blocks; ++b) {
    const size_t at = 0x100 + (size_t{b} * block);
    if (at + 0x100 > m->len) return false;
    const uint8_t* th = m->image + at;
    if (th[0x15] > kMaxSectors) return false;
    const uint32_t used = 0x100 + (th[0x15] * (0x80u << (th[0x14] & 7)));
    if (used > block || at + used > m->len) return false;
  }
  return true;
}

// Turn a standard image into an extended one, which can hold tracks of
// different sizes. The blocks stay where they are.
void make_extended(uint8_t* dsk) {
  const uint32_t blocks = uint32_t{dsk[0x30]} * dsk[0x31];
  const uint32_t block = block_size(dsk, 0);
  for (uint32_t b = 0; b < blocks; ++b) {
    uint8_t* th = dsk + 0x100 + (size_t{b} * block);
    const uint32_t size = 0x80u << (th[0x14] & 7);
    for (int i = 0; i < th[0x15]; ++i) {
      uint8_t* si = th + 0x18 + (8 * static_cast<size_t>(i));
      si[6] = static_cast<uint8_t>(size & 0xFF);
      si[7] = static_cast<uint8_t>(size >> 8);
    }
  }
  std::memcpy(dsk, "EXTENDED CPC DSK File\r\nDisk-Info\r\n", 34);
  std::memset(dsk + 0x32, 0, 0x100 - 0x32);
  std::memset(dsk + 0x34, static_cast<int>(block >> 8), blocks);
}

// Give block `index` of track `t` room for `need` bytes, adding the track if
// the image ends before it. Everything behind it moves up. False (nothing
// changed) when the buffer cannot grow or the container cannot say it.
bool make_room(fdc_media* m, uint8_t t, uint32_t index, uint32_t need) {
  constexpr uint32_t kMaxBlock = 0xFF00;  // the size table counts in 256 bytes
  if (m->grow == nullptr || need > kMaxBlock) return false;
  if (m->backing == FDC_BACKING_FLUX && t >= kFluxCyls) return false;
  // To grow, a standard image becomes an extended one. That takes blocks of
  // whole 256 bytes that do not overlap, and only tracks parse_dsk() has
  // checked.
  if (!is_extended(m->image) &&
      ((block_size(m->image, 0) & 0xFF) != 0 || m->image[0x30] > m->tracks ||
       !blocks_hold_their_tracks(m)))
    return false;
  const size_t at = block_offset(m->image, index);
  const uint32_t old = block_size(m->image, index);
  const uint32_t block = std::max(old, (need + 0xFF) & ~0xFFu);
  const size_t len = std::max(m->len, at + old) + (block - old);
  const size_t tail = std::min(m->len, at + old);  // what is behind the block
  uint8_t* p = m->grow(m->grow_ctx, len);
  if (p == nullptr) return false;
  if (!is_extended(p)) make_extended(p);
  std::memmove(p + at + block, p + tail, m->len - tail);
  std::memset(p + tail, 0, at + block - tail);
  for (uint32_t i = uint32_t{p[0x30]} * m->sides; i < index; ++i)
    p[0x34 + i] = 0;  // tracks between the old last one and this one
  p[0x34 + index] = static_cast<uint8_t>(block >> 8);
  p[0x30] = std::max<uint8_t>(p[0x30], static_cast<uint8_t>(t + 1));
  if (m->sides > 1 && (index & 1) == 0 && t >= m->tracks)
    p[0x34 + index + 1] = 0;
  m->image = p;
  m->len = len;
  return true;
}

// FORMAT TRACK commit (docs §10): the index hole arrived with the ID stream
// complete — rewrite the track's DSK block, made larger when it has to be, and
// re-parse. A layout the container cannot hold terminates NW with the image
// untouched.
void do_format(fdc_state* f) {
  const uint8_t unit = f->cmd[C_UNIT] & 1;
  if (f->external[unit].transfer) {
    auto& p = f->packet;
    if (p.op != 0x0d || p.count * 4 != f->fmt_pos || p.unit != unit) {
      physical_error(f, 0x40, 4);
      return;
    }
    std::memcpy(p.bytes, f->fmt_ids, f->fmt_pos);
    if (physical_transfer(f)) enter_result(f);
    return;
  }
  fdc_media* m = sel_media(f, unit);
  const uint8_t head = (f->cmd[C_UNIT] >> 2) & 1;
  const uint8_t n = f->cmd[2], sc = f->cmd[3], gpl = f->cmd[4],
                fill = f->cmd[5];
  const uint8_t t = f->track_pos[unit];
  const uint8_t side = (m->sides > 1) ? head : 0;
  const uint32_t index = (uint32_t{t} * m->sides) + side;
  const uint32_t sec_size = 128u << n;
  const uint32_t data = sc * sec_size;

  bool fits = m->image != nullptr && t < kMaxTracks;
  if (fits) {
    // The block's size is what the header says; the file can end before it.
    const size_t at = block_offset(m->image, index);
    fits = block_size(m->image, index) >= 0x100 + data &&
           at + 0x100 + data <= m->len;
    // Standard images size every sector by the track's shared code (docs §5):
    // the new N must keep that rule or the parse would lie about the windows.
    if (fits && !is_extended(m->image)) fits = m->image[at + 0x14] == n;
    if (!fits) fits = make_room(m, t, index, 0x100 + data);
  }
  if (!fits) {
    f->res[R_ST0] |= 0x40;  // AT
    f->res[R_ST1] |= 0x02;  // Not Writable: the container cannot hold it
    enter_result(f);
    return;
  }

  // Rewrite the Track-Info block in place, fill the data area, re-parse.
  uint8_t* th = m->image + block_offset(m->image, index);
  std::memcpy(th, "Track-Info\r\n", 12);
  th[0x10] = t;
  th[0x11] = side;
  th[0x14] = n;
  th[0x15] = sc;
  th[0x16] = gpl;
  th[0x17] = fill;
  for (uint8_t i = 0; i < kMaxSectors; ++i) {
    uint8_t* si = th + 0x18 + (8 * i);
    if (i < sc) {
      std::memcpy(si, &f->fmt_ids[4 * i], 4);
      si[4] = si[5] = 0;  // fresh format: no error state
      si[6] = static_cast<uint8_t>(sec_size & 0xFF);
      si[7] = static_cast<uint8_t>(sec_size >> 8);
    } else {
      std::memset(si, 0, 8);
    }
  }
  std::memset(th + 0x100, fill, data);
  // On a flux-backed overlay the pristine SCP + dirty map outlive the rebuild,
  // and this track is promoted: it is now standard MFM and must serve `image`,
  // not the stale rotating cache.
  const media_wiring wiring(m);
  parse_dsk(m, m->image, m->len);  // rebuild every window and angle
  wiring.restore(m);
  if (m->backing == FDC_BACKING_FLUX) m->track_dirty[t] = true;
  m->dirty = true;
  f->sector_idx = 0;
  f->res[R_ST0] = f->cmd[C_UNIT] & 7;  // normal termination
  f->res[R_C] = f->track_pos[unit];
  f->res[R_H] = head;
  f->res[R_N] = n;
  enter_result(f);
}

// A scheduled (PH_BUSY) operation's moment has arrived: the target passed under
// the head (or the search exhausted two index pulses).
void complete_pending(fdc_state* f) {
  const uint8_t op = f->pending;
  f->pending = P_NONE;
  switch (op) {
    case P_READ_ID: {
      fdc_track* trk =
          head_track(f, f->cmd[C_UNIT] & 1, (f->cmd[C_UNIT] >> 2) & 1);
      if (trk && f->pend_idx < trk->sectors) {
        std::memcpy(&f->res[R_C], trk->sec[f->pend_idx].chrn, 4);
        f->sector_idx = static_cast<uint8_t>(f->pend_idx + 1);
      }
      enter_result(f);
      break;
    }
    case P_DATA_START:
      f->phase = PH_EXEC;  // first byte is under the head right now
      f->next_byte_at = f->now;
      break;
    case P_FORMAT_DONE:
      do_format(f);  // the index hole arrived: commit the new track layout
      break;
    case P_FAIL:  // result bytes were prepared at dispatch time
    default:
      enter_result(f);
      break;
  }
}

// ------------------------------------------------------------- dispatch -----

void cmd_specify(fdc_state* f) {
  f->srt_hut = f->cmd[1];
  f->hlt_nd = f->cmd[2];
  enter_cmd(f);  // no result phase
}

void cmd_drive_status(fdc_state* f) {
  // ST3 is, on the real µPD765A, a straight pin-image of the addressed drive's
  // status lines (datasheet §"Status Register 3" + the FLT/TRKO, WPRT/2SIDE,
  // SIDE pin descriptions):
  //   D7 FT   fault  — the CPC never wires the drive fault line → 0
  //   D6 WP   write-protect line — set when the media cannot be written
  //   D5 RY   ready  — disc present and up to speed
  //   D4 T0   track-0 sensor
  //   D3 TS   two-side line — the CPC's 3" drive is single-sided → 0
  //   D2..D0  HD/US1/US0 echoed from the command (the side/unit-select outputs)
  const uint8_t unit = f->cmd[C_UNIT] & 1;
  const fdc_media* m = sel_media(f, unit);
  // Disc present = a DSK overlay OR a flux dump; writable = an `image` overlay
  // exists (a plain read-only flux dump has none → write-protected).
  const auto& ext = f->external[unit];
  const bool has_disc =
      ext.transfer ? ext.online(ext.ctx)
                   : (m->image != nullptr || flux_backed(m)) && m->tracks > 0;
  const bool writable = ext.transfer ? has_disc && ext.writable
                                     : m->image != nullptr && m->tracks > 0;
  uint8_t st3 = f->cmd[C_UNIT] & 0x07;                  // HD, US1, US0
  if (!writable) st3 |= 0x40;                           // WP (also no disc)
  if (has_disc && f->motor_st == M_READY) st3 |= 0x20;  // RY
  if (ext.transfer && (st3 & 0x20)) {
    FdcPacket packet{};
    packet.op = 4;
    packet.unit = unit;
    packet.cylinder = f->track_pos[unit];
    packet.head = (f->cmd[C_UNIT] >> 2) & 1;
    if (packet.cylinder >= 80 || (f->cmd[C_UNIT] & 2)) {
      packet.st0 = 0x48;
    } else {
      ext.transfer(ext.ctx, &packet);
    }
    st3 = (st3 & 7) | (packet.st0 ? 0x40 : (packet.st3 & 0x60));
  }
  if (f->track_pos[unit] == 0) st3 |= 0x10;  // T0
  f->res[R_ST0] = st3;                       // single result byte = ST3
  enter_result(f);
}

void cmd_seek_to(fdc_state* f, uint8_t target) {
  const uint8_t unit = f->cmd[C_UNIT] & 1;
  const uint8_t bit = static_cast<uint8_t>(1 << unit);
  if (drive_ready(f, unit)) {  // head only moves on a ready drive
    f->seek_not_ready &= static_cast<uint8_t>(~bit);
    const uint8_t tgt = (target >= kMaxTracks) ? (kMaxTracks - 1) : target;
    const uint8_t cur = f->track_pos[unit];
    const uint8_t delta = (tgt > cur) ? (tgt - cur) : (cur - tgt);
    if (delta == 0) {
      f->seek_done[unit] = true;  // already there: seek-end at once
    } else {
      // Step time from SPECIFY's SRT nibble: (16 − SRT) ms at the datasheet's
      // 8 MHz clock, doubled at the CPC's 4 MHz — AMSDOS's SRT = 0xA → 12 ms.
      // The head now steps ONE TRACK PER PERIOD (mid-seek position observable;
      // each step logs an FDC_EV_STEP for the audio bridge).
      const uint32_t srt = (f->srt_hut >> 4) & 0x0F;
      f->seeking[unit] = true;
      f->seek_target[unit] = tgt;
      f->step_period[unit] = static_cast<uint64_t>(16 - srt) * 2 * kCyclesPerMs;
      f->next_step_at[unit] = f->now + f->step_period[unit];
    }
  } else {
    f->seek_done[unit] = true;  // not ready: "completes" carrying the NR status
    f->seek_not_ready |= bit;
  }
  enter_cmd(f);  // no result phase; completion is polled via SENSE INTERRUPT
}

void cmd_sense_interrupt(fdc_state* f) {
  if (f->seek_done[0] || f->seek_done[1]) {
    const uint8_t unit = f->seek_done[0] ? 0 : 1;
    f->seek_done[unit] = f->status_changed[unit] = false;
    uint8_t st0 = static_cast<uint8_t>(0x20 | unit);   // Seek End
    if ((f->seek_not_ready >> unit) & 1) st0 |= 0x48;  // AT + Not Ready
    f->res[R_ST0] = st0;
    f->res[R_ST1] = f->track_pos[unit];  // PCN
  } else if (f->status_changed[0] || f->status_changed[1]) {
    const uint8_t unit = f->status_changed[0] ? 0 : 1;
    f->status_changed[unit] = false;
    uint8_t st0 = static_cast<uint8_t>(0xC0 | unit);  // Ready changed
    if (!drive_ready(f, unit)) st0 |= 0x08;
    f->res[R_ST0] = st0;
    f->res[R_ST1] = f->track_pos[unit];
  } else {
    f->res[R_ST0] = 0x80;  // nothing pending: Invalid Command
    f->res_len = 1;
  }
  enter_result(f);
}

void cmd_read_id(fdc_state* f) {
  const uint8_t unit = f->cmd[C_UNIT] & 1;
  if (init_status(f, unit)) {
    fdc_track const* trk = head_track(f, unit, (f->cmd[C_UNIT] >> 2) & 1);
    if (trk) {
      // Complete when the NEXT ID field passes under the head (rotational).
      f->pend_idx = next_idam_index(f, trk);
      f->pending = P_READ_ID;
      f->due_at = f->now + cycles_until_cell(f, trk->sec[f->pend_idx].idam_at);
      f->phase = PH_BUSY;
      return;
    }
    // Unformatted / absent track: Missing Address Mark, reported only after the
    // chip has searched two index pulses' worth of nothing.
    f->res[R_ST0] |= 0x40;  // AT
    f->res[R_ST1] |= 0x01;  // MA
    f->res[R_C] = f->track_pos[unit];
    f->res[R_H] = (f->cmd[C_UNIT] >> 2) & 1;
    f->pending = P_FAIL;
    f->due_at = f->now + cycles_until_second_index(f);
    f->phase = PH_BUSY;
    return;
  }
  f->res[R_C] = f->track_pos[unit];
  f->res[R_H] = (f->cmd[C_UNIT] >> 2) & 1;
  enter_result(f);  // not ready: immediate NR result
}

void cmd_read_data(fdc_state* f) {
  const uint8_t unit = f->cmd[C_UNIT] & 1;
  if (!init_status(f, unit)) {  // drive not ready
    load_result_chrn(f);
    enter_result(f);
    return;
  }
  fdc_track* trk = head_track(f, unit, (f->cmd[C_UNIT] >> 2) & 1);
  if (trk == nullptr) {  // unformatted track
    fail_no_marks(f);
    return;
  }
  start_sector(f, trk, true);
}

// Promote the cylinder under the head of `unit` from flux to the DSK overlay:
// the FDC is writing it, so from now on it serves `image` (standard
// MFM), not the rotating flux cache — a real drive erases a track's flux fuzz
// when it writes it, too. A no-op on sector-backed or read-only media.
void promote_flux_track(fdc_state* f, uint8_t unit) {
  fdc_media* m = sel_media(f, unit);
  if (m->backing != FDC_BACKING_FLUX) return;
  const uint8_t t = f->track_pos[unit];
  if (t < kMaxTracks) m->track_dirty[t] = true;
}

// WRITE DATA / WRITE DELETED DATA (docs §10): the read machinery with the
// direction reversed. Writable media only — a medium with no DSK image (a
// plain read-only flux dump) terminates Not Writable, image untouched.
void cmd_write_data(fdc_state* f) {
  const uint8_t unit = f->cmd[C_UNIT] & 1;
  f->wr_deleted = (f->cmd[C_CODE] == 0x09) ? 1 : 0;
  if (!init_status(f, unit)) {  // drive not ready
    load_result_chrn(f);
    enter_result(f);
    return;
  }
  if (sel_media(f, unit)->image == nullptr) {  // no writable overlay
    f->res[R_ST0] |= 0x40;                     // AT
    f->res[R_ST1] |= 0x02;                     // Not Writable
    load_result_chrn(f);
    enter_result(f);
    return;
  }
  // The sector is looked up in the overlay: that is what the write changes. A
  // flux track is served from there only once a byte has landed on it, so a
  // write that fails leaves the captured flux alone.
  fdc_track* trk = image_track(f, unit, (f->cmd[C_UNIT] >> 2) & 1);
  if (trk == nullptr) {  // unformatted track
    fail_no_marks(f);
    return;
  }
  start_sector(f, trk, false);
}

// READ TRACK: from the index hole on, the data fields one after another, EOT of
// them, whatever their IDs say.
void cmd_read_track(fdc_state* f) {
  const uint8_t unit = f->cmd[C_UNIT] & 1;
  if (!init_status(f, unit)) {  // drive not ready
    load_result_chrn(f);
    enter_result(f);
    return;
  }
  f->sk = 0;  // no skipping in this command
  f->pend_idx = 0;
  const fdc_track* trk = head_track(f, unit, (f->cmd[C_UNIT] >> 2) & 1);
  if (trk == nullptr) {  // unformatted track
    fail_no_marks(f);
    return;
  }
  const fdc_media* m = sel_media(f, unit);
  f->serve_rev = 0;
  if (serve_from_flux(m, f->track_pos[unit])) {
    f->serve_rev = passing_rev(f);
    const uint8_t next =
        static_cast<uint8_t>((f->serve_rev + 1) % m->cache_revs);
    if (m->cache_trk[next].sectors != 0) {
      f->serve_rev = next;  // the turn that begins at the index hole
      trk = &m->cache_trk[next];
    }
  }
  start_track_field(f, trk, 0, true);
}

// FORMAT TRACK (docs §10): consume SC×4 ID bytes in the execution phase, then
// rewrite the track inside its existing DSK block at the next index hole.
void cmd_format_track(fdc_state* f) {
  const uint8_t unit = f->cmd[C_UNIT] & 1;
  f->res[R_C] = f->track_pos[unit];
  f->res[R_H] = (f->cmd[C_UNIT] >> 2) & 1;
  f->res[R_N] = f->cmd[2];  // N from the FORMAT parameter block
  if (!init_status(f, unit)) {
    enter_result(f);
    return;
  }
  f->res[R_C] = f->track_pos[unit];  // init_status cleared the buffer
  f->res[R_H] = (f->cmd[C_UNIT] >> 2) & 1;
  f->res[R_N] = f->cmd[2];
  const uint8_t sc = f->cmd[3];
  if (sel_media(f, unit)->image == nullptr || sc == 0 || sc > kMaxSectors ||
      (f->cmd[2] & 0x07) != f->cmd[2]) {
    f->res[R_ST0] |= 0x40;  // AT
    f->res[R_ST1] |= 0x02;  // Not Writable (no overlay / a layout no DSK holds)
    enter_result(f);
    return;
  }
  f->fmt_pos = 0;
  f->dir_to_cpu = false;
  f->phase = PH_EXEC;  // the CPU feeds C/H/R/N per sector, byte-cell paced
  f->next_byte_at = f->now;
}

// The command set: opcode (low 5 bits) → command/result byte counts.
struct cmd_info {
  uint8_t op, cmd_bytes, res_bytes;
  void (*handler)(fdc_state*);
};
constexpr cmd_info kCommands[] = {
    {0x02, 9, 7, cmd_read_track},       // READ TRACK
    {0x03, 3, 0, cmd_specify},          // SPECIFY
    {0x04, 2, 1, cmd_drive_status},     // SENSE DRIVE STATUS
    {0x05, 9, 7, cmd_write_data},       // WRITE DATA (docs §10)
    {0x06, 9, 7, cmd_read_data},        // READ DATA
    {0x07, 2, 0, nullptr},              // RECALIBRATE (dispatched specially)
    {0x08, 1, 2, cmd_sense_interrupt},  // SENSE INTERRUPT STATUS
    {0x09, 9, 7, cmd_write_data},       // WRITE DELETED DATA (§10)
    {0x0A, 2, 7, cmd_read_id},          // READ ID
    {0x0C, 9, 7, cmd_read_data},        // READ DELETED DATA
    {0x0D, 6, 7, cmd_format_track},     // FORMAT TRACK (docs §10)
    {0x0F, 3, 0, nullptr},              // SEEK (dispatched specially)
    {0x11, 9, 7, cmd_read_data},        // SCAN EQUAL (docs §11)
    {0x19, 9, 7, cmd_read_data},        // SCAN LOW OR EQUAL
    {0x1D, 9, 7, cmd_read_data},        // SCAN HIGH OR EQUAL
};

const cmd_info* lookup_cmd(uint8_t op) {
  for (const cmd_info& c : kCommands)
    if (c.op == op) return &c;
  return nullptr;  // invalid command
}

void dispatch(fdc_state* f) {
  const uint8_t unit = f->cmd[C_UNIT] & 1;
  if (f->external[unit].transfer && f->res_len == 7) {
    physical_start(f, unit);
    return;
  }
  switch (f->cmd[C_CODE]) {
    case 0x07:
      cmd_seek_to(f, 0);
      break;  // RECALIBRATE
    case 0x0F:
      cmd_seek_to(f, f->cmd[C_C]);
      break;  // SEEK
    default:
      lookup_cmd(f->cmd[C_CODE])->handler(f);
      break;
  }
}

// ------------------------------------------------- the data-register FSM ----

uint8_t msr_value(const fdc_state* f) {
  // D0B/D1B: per-unit seek-busy bits, visible in every phase.
  const uint8_t seek_bits = static_cast<uint8_t>((f->seeking[0] ? 0x01 : 0) |
                                                 (f->seeking[1] ? 0x02 : 0));
  switch (f->phase) {
    case PH_EXEC: {
      // RQM only while the current byte cell has passed the head (32 µs
      // pacing).
      uint8_t v = static_cast<uint8_t>(0x30 | (f->dir_to_cpu ? 0x40 : 0x00));
      if (f->now >= f->next_byte_at) v |= 0x80;
      return static_cast<uint8_t>(v | seek_bits);
    }
    case PH_RESULT:
      return static_cast<uint8_t>(0xD0 | seek_bits);  // RQM + DIO + CB
    case PH_BUSY:
      return static_cast<uint8_t>(0x10 |
                                  seek_bits);  // CB only: mechanics turning
    default:                                   // command phase
      return static_cast<uint8_t>(0x80 | (f->cmd_count ? 0x10 : 0x00) |
                                  seek_bits);
  }
}

// The byte of the current sector under the head. Reading on past the stored
// data wraps inside the track's data block (docs §4).
uint8_t medium_byte(fdc_state* f) {
  uint8_t val = 0xFF;
  if (f->external[f->cmd[C_UNIT] & 1].transfer) {
    if (f->data_pos < sizeof(f->packet.bytes))
      val = f->packet.bytes[f->data_pos];
  } else if (f->source == SRC_RAW) {  // READ TRACK
    if (!f->raw_ready) read_raw_field(f);
    if (f->data_pos < kRaw) val = f->raw[f->data_pos];
  } else if (f->source == SRC_FLUX) {
    const uint8_t* pay =
        f->cache_pay[f->cmd[C_UNIT] & 1][f->serve_rev % kFluxRevs];
    if (f->data_pos < kFluxPayload) val = pay[f->data_pos];
  } else {  // DSK image of the addressed unit (drive A or B)
    const fdc_media* m = sel_media(f, f->cmd[C_UNIT] & 1);
    if (m->image && f->data_pos < m->len) val = m->image[f->data_pos];
  }
  if (++f->data_pos >= f->trk_end) f->data_pos = f->trk_begin;
  return val;
}

// Whether the sector just read ends the transfer: an error does, and so does a
// data mark of the other kind when it was not to be skipped.
bool sector_ends_transfer(const fdc_state* f) {
  return (f->res[R_ST1] & 0x31) != 0 ||
         (f->res[R_ST2] & (f->sk ? 0x21 : 0x61)) != 0;
}

// SCAN: compare one byte from the CPU with the disc's (docs §11).
void scan_byte(fdc_state* f, uint8_t val) {
  const uint8_t disc = medium_byte(f);
  f->next_byte_at += kByteCycles;
  if (val != 0xFF && disc != 0xFF && val != disc) {  // 0xFF matches any byte
    f->res[R_ST2] &= static_cast<uint8_t>(~0x08);    // not Scan Equal Hit
    const uint8_t op = f->cmd[C_CODE];
    if (op == 0x11 || (op == 0x19 ? disc > val : disc < val))
      f->res[R_ST2] |= 0x04;  // Scan Not Satisfied
  }
  if (--f->remaining != 0) return;
  f->sector_idx++;  // the head has rotated past this sector
  const bool hit = (f->res[R_ST2] & 0x04) == 0;
  if (hit || sector_ends_transfer(f))
    finish_with_status(f);
  else
    continue_sectors(f, true);
}

// One execution-phase byte fed by the CPU (docs §10): a sector-write byte
// lands in the image at the head's position; a FORMAT byte joins the ID
// stream. Pacing mirrors the read side: each byte advances the cell clock.
void exec_write_byte(fdc_state* f, uint8_t val) {
  if (is_scan(f)) {
    scan_byte(f, val);
    return;
  }
  if (f->cmd[C_CODE] == 0x0D) {  // FORMAT TRACK: collecting C/H/R/N per sector
    f->fmt_ids[f->fmt_pos++] = val;
    f->next_byte_at += kByteCycles;
    if (f->fmt_pos == f->cmd[3] * 4) {
      // All IDs are in: the chip writes gaps and data until the index hole.
      f->pending = P_FORMAT_DONE;
      f->due_at = f->now + (kRevCycles - f->rot);  // the next index pulse
      f->phase = PH_BUSY;
    }
    return;
  }
  // WRITE DATA / WRITE DELETED: one byte onto the addressed unit's medium.
  const uint8_t unit = f->cmd[C_UNIT] & 1;
  const uint8_t head = (f->cmd[C_UNIT] >> 2) & 1;
  if (f->external[unit].transfer) {
    FdcPacket& p = f->packet;
    if (p.op != 5 || p.unit != unit || f->data_pos >= sizeof(p.bytes)) {
      physical_error(f, 0x40, 4);
      return;
    }
    p.bytes[f->data_pos++] = val;
    f->next_byte_at += kByteCycles;
    if (--f->remaining == 0 && physical_transfer(f)) continue_sectors(f, false);
    return;
  }
  fdc_media* wm = sel_media(f, unit);
  if (wm->image != nullptr) {
    // A sector stored in several copies reads the new data from every one.
    for (uint32_t c = 0; c < std::max<uint32_t>(f->wr_copies, 1); ++c) {
      const size_t at = f->data_pos + (size_t{c} * f->wr_stride);
      if (at >= wm->len) break;
      wm->image[at] = val;
      wm->dirty = true;
    }
    promote_flux_track(f, unit);
  }
  if (++f->data_pos >= f->trk_end) f->data_pos = f->trk_begin;  // track wrap
  f->next_byte_at += kByteCycles;
  if (--f->remaining == 0) {  // sector complete
    // Record the new mark and the good CRC where a re-read will report them:
    // the parsed descriptor and the image's own Track-Info entry (docs §10).
    const uint8_t st2 = f->wr_deleted ? 0x40 : 0;
    fdc_track* done = image_track(f, unit, head);
    if (done != nullptr && f->sector_idx < done->sectors) {
      done->sec[f->sector_idx].st1 = 0;
      done->sec[f->sector_idx].st2 = st2;
    }
    if (wm->image != nullptr && f->wr_st2_off != 0 && f->wr_st2_off < wm->len) {
      wm->image[f->wr_st2_off - 1] = 0;
      wm->image[f->wr_st2_off] = st2;
    }
    f->sector_idx++;  // the head has rotated past this sector
    continue_sectors(f, false);
  }
}

void data_write(fdc_state* f, uint8_t val) {
  if (f->phase == PH_EXEC && !f->dir_to_cpu) {
    exec_write_byte(f, val);
    return;
  }
  if (f->phase != PH_CMD) return;  // RESULT/BUSY: writes are ignored
  if (f->cmd_count == 0) {         // opcode byte
    f->mt = val & 0x80;
    f->mf = val & 0x40;
    f->sk = val & 0x20;
    const uint8_t op = val & 0x1F;
    const cmd_info* info = lookup_cmd(op);
    if (info == nullptr) {  // invalid command: single ST0 = 0x80 result
      f->res[R_ST0] = 0x80;
      f->res_len = 1;
      enter_result(f);
      return;
    }
    f->cmd[f->cmd_count++] = op;
    f->cmd_len = info->cmd_bytes;
    f->res_len = info->res_bytes;
  } else {  // parameter byte
    f->cmd[f->cmd_count++] = val;
  }
  if (f->cmd_count == f->cmd_len) {
    f->cmd_count = 0;
    dispatch(f);
  }
}

uint8_t data_read(fdc_state* f) {
  switch (f->phase) {
    case PH_EXEC: {
      if (!f->dir_to_cpu) return 0xFF;
      const uint8_t val = medium_byte(f);
      f->next_byte_at += kByteCycles;  // the next byte arrives one cell later
      if (--f->remaining == 0) {       // sector complete
        f->sectors_read++;
        if (f->cmd[C_CODE] == 0x02) {  // READ TRACK counts fields up to EOT
          if (++f->pend_idx == f->cmd[C_EOT]) {
            finish_with_status(f);
          } else {
            f->cmd[C_R]++;
            continue_track(f, (f->cmd[C_UNIT] >> 2) & 1);
          }
          return val;
        }
        f->sector_idx++;  // the head has rotated past this sector
        if (sector_ends_transfer(f))
          finish_with_status(f);
        else
          continue_sectors(f, true);
      }
      return val;
    }
    case PH_RESULT: {
      const uint8_t val = f->res[f->res_count++];
      if (f->res_count >= f->res_len) enter_cmd(f);
      return val;
    }
    default:
      return 0xFF;  // command phase: nothing to read, bus floats
  }
}

// ----------------------------------------------------------- DSK parsing ----

// Parse a standard or extended DSK image into `m` (offsets into `p`). Returns
// false (m cleared) on anything malformed. See docs §5.
bool parse_dsk(fdc_media* m, uint8_t* p, size_t len) {
  *m = fdc_media{};
  if (p == nullptr || len < 0x100) return false;
  bool ext;
  if (std::memcmp(p, "MV - CPC", 8) == 0)
    ext = false;
  else if (std::memcmp(p, "EXTENDED", 8) == 0)
    ext = true;
  else
    return false;

  uint32_t tracks = p[0x30];
  const uint32_t sides = ext ? (p[0x31] & 3) : p[0x31];
  if (tracks == 0 || sides < 1 || sides > kMaxSides) return false;
  tracks = std::min<uint32_t>(tracks, kMaxTracks);
  const uint32_t std_block =
      ext ? 0 : (static_cast<uint32_t>(p[0x32]) | (p[0x33] << 8));
  if (!ext && std_block < 0x100) return false;

  size_t off = 0x100;
  for (uint32_t t = 0; t < tracks; t++) {
    for (uint32_t s = 0; s < sides; s++) {
      uint32_t block = std_block;
      if (ext) {
        block = static_cast<uint32_t>(p[0x34 + (t * sides) + s]) << 8;
        if (block == 0) continue;  // unformatted track, no block present
      }
      if (off + 0x100 > len) return false;
      const uint8_t* th = p + off;
      if (std::memcmp(th, "Track-Info", 10) != 0) return false;
      const uint8_t size_code = th[0x14];
      const uint32_t sectors = th[0x15];
      if (sectors > kMaxSectors || size_code > 7) return false;

      fdc_track* trk = &m->track[t][s];
      trk->sectors = static_cast<uint8_t>(sectors);
      trk->data_off = static_cast<uint32_t>(off) + 0x100;
      uint32_t pos = trk->data_off;
      for (uint32_t i = 0; i < sectors; i++) {
        const uint8_t* si = th + 0x18 + (8 * i);
        fdc_sector* sec = &trk->sec[i];
        std::memcpy(sec->chrn, si, 4);
        sec->st1 = si[4];
        sec->st2 = si[5];
        const uint32_t stored =
            ext ? (static_cast<uint32_t>(si[6]) | (si[7] << 8))
                : (0x80u << size_code);
        if (stored > 0xFFFF) return false;
        sec->off = pos;
        // Several times the size the ID gives: that many readings of a weak
        // sector. The disc has room for one.
        const uint32_t size = 128u << (si[3] & 7);
        const uint32_t copies =
            (ext && stored > size && stored % size == 0) ? stored / size : 1;
        sec->copies = static_cast<uint16_t>(copies);
        sec->stored = static_cast<uint16_t>(stored / copies);
        pos += stored;
      }
      trk->data_len = pos - trk->data_off;
      if (pos > len) return false;  // sector data must lie inside the image

      // Angular System 34 layout (docs §7): 146-cell post-index preamble, then
      // per sector sync+IDAM+CHRN+CRC (22) + GAP2 (22) + sync+DAM (16) + data +
      // CRC (2); the remaining track space is distributed evenly as GAP3 (which
      // absorbs the physical format's GAP4b). Long tracks wrap modulo the
      // revolution — the documented approximation.
      {
        uint32_t fixed = 146;
        for (uint32_t i = 0; i < sectors; i++)
          fixed += 62u + trk->sec[i].stored;
        uint32_t gap3 = 2;
        if (sectors > 0 && fixed + (2 * sectors) < kCellsPerTrack)
          gap3 = (kCellsPerTrack - fixed) / sectors;
        uint32_t cell = 146;
        for (uint32_t i = 0; i < sectors; i++) {
          fdc_sector* sec = &trk->sec[i];
          sec->idam_at = static_cast<uint16_t>((cell + 22) % kCellsPerTrack);
          sec->data_at = static_cast<uint16_t>((cell + 60) % kCellsPerTrack);
          cell = (cell + 62u + sec->stored + gap3) % kCellsPerTrack;
        }
      }
      off += block;
    }
  }
  m->image = p;
  m->len = len;
  m->tracks = static_cast<uint8_t>(tracks);
  m->sides = static_cast<uint8_t>(sides);
  return true;
}

// ------------------------------------------------------ Device functions ----

void fdc_tick(void* self, const Bus* __restrict in, Bus* __restrict out) {
  fdc_state* f = self_of(self);

  // --- mechanics: one master cycle of real time (docs §7) ---
  f->now++;
  if (f->motor_st != M_OFF) {  // the platter turns while the motor runs
    if (++f->rot >= kRevCycles) {
      f->rot = 0;
      f->rev_count++;
      push_event(f, FDC_EV_INDEX, 0);  // the index hole passes the sensor
    }
    if (f->motor_st == M_SPINUP && f->now >= f->motor_ready_at) {
      f->motor_st = M_READY;  // up to speed: the ready line rises
      // DIVERGENCE B (docs §4b): flag BOTH units on the ready-line event, not
      // just the one whose RY transitioned — a harmless superset AMSDOS drains.
      f->status_changed[0] = f->status_changed[1] = true;
      push_event(f, FDC_EV_MOTOR_READY, 0);
    }
  }
  for (int u = 0; u < 2; ++u) {
    if (f->seeking[u] && f->now >= f->next_step_at[u]) {
      // One physical head step per SRT period (audible: the seek click train).
      f->track_pos[u] = static_cast<uint8_t>(
          f->track_pos[u] + (f->seek_target[u] > f->track_pos[u] ? 1 : -1));
      push_event(f, FDC_EV_STEP, f->track_pos[u]);
      if (f->track_pos[u] == f->seek_target[u]) {
        f->seeking[u] = false;
        f->seek_done[u] = true;  // Seek End becomes visible to SENSE INTERRUPT
      } else {
        f->next_step_at[u] += f->step_period[u];
      }
    }
  }
  if (f->phase == PH_BUSY && f->now >= f->due_at) complete_pending(f);
  if (f->phase == PH_EXEC && f->now > f->next_byte_at + kByteCycles) {
    // The next byte cell arrived with the current byte still unread (reads)
    // or unfed (writes / FORMAT): the CPU missed the 32 µs window — OVERRUN,
    // abnormal termination (docs §7/§10, symmetric in both directions).
    f->res[R_ST1] |= 0x10;  // OR
    finish_with_status(f);
  }

  // Floppy-subsystem select: A10 AND A7 low on an I/O cycle. An interrupt
  // acknowledge also drives iorq (with m1) and must not be decoded.
  const bool sel = in->cpu.iorq && !in->cpu.m1 && (in->cpu.addr & 0x0480) == 0;
  const bool access = sel && (in->cpu.rd || in->cpu.wr);
  const bool edge = access && !f->access_prev;  // first cycle of this access
  f->access_prev = access;
  if (!sel) return;

  if ((in->cpu.addr & 0x0100) == 0) {  // A8 = 0: the motor latch (&FA7E)
    if (in->cpu.wr && edge) {
      const bool on = (in->cpu.data & 0x01) != 0;
      f->motor = on;
      if (on && f->motor_st == M_OFF) {
        f->motor_st = M_SPINUP;  // platter starts turning; ready in 500 ms
        f->motor_ready_at = f->now + kSpinUpCycles;
        push_event(f, FDC_EV_MOTOR_ON, 0);
      } else if (!on && f->motor_st != M_OFF) {
        f->motor_st = M_OFF;  // coast-down not modeled: ready drops at once
        f->status_changed[0] = f->status_changed[1] = true;
        push_event(f, FDC_EV_MOTOR_OFF, 0);
        // Both logical drives share the CPC motor latch. Each external
        // controller may have one drive selected, independent of C_UNIT.
        for (uint8_t unit = 0; unit < 2; ++unit) {
          const auto& ext = f->external[unit];
          if (ext.transfer && ext.online(ext.ctx)) {
            FdcPacket off{};
            off.unit = unit;
            ext.transfer(ext.ctx, &off);
          }
        }
      }
    }
    return;  // write-only: reads float
  }

  // A8 = 1: the µPD765A. A0 picks main status vs the data register.
  const bool data_reg = (in->cpu.addr & 0x0001) != 0;
  if (in->cpu.rd) {
    if (!data_reg) {
      out->cpu.data = msr_value(f);  // side-effect free, answered every cycle
    } else {
      if (edge) f->out_latch = data_read(f);  // one byte per access (docs §1)
      out->cpu.data = f->out_latch;
    }
  } else if (in->cpu.wr && data_reg && edge) {
    data_write(f, in->cpu.data);
  }  // writes to the main status register are ignored
}

// How many of the next cycles with no access only move the counters: every
// deadline fdc_tick compares with `now` or `rot` is listed here.
uint64_t idle_cycles(const fdc_state* f) {
  if (f->access_prev) return 0;  // the edge detector must see the release
  uint64_t idle = UINT64_MAX;
  const auto until = [&](uint64_t at) {  // acts on the cycle that makes now=at
    idle = std::min(idle, at > f->now ? at - f->now - 1 : 0);
  };
  if (f->motor_st != M_OFF) {
    idle = f->rot + 1 < kRevCycles ? kRevCycles - f->rot - 1 : 0;
    if (f->motor_st == M_SPINUP) until(f->motor_ready_at);
  }
  for (int u = 0; u < 2; ++u)
    if (f->seeking[u]) until(f->next_step_at[u]);
  if (f->phase == PH_BUSY) until(f->due_at);
  if (f->phase == PH_EXEC) until(f->next_byte_at + kByteCycles + 1);
  return idle;
}

void disarm_drives(fdc_state* f) {
  f->external[0] = f->external[1] = {};
  f->packet = {};
}

void fdc_dev_reset(void* self) {
  fdc_state* f = self_of(self);
  const bool motor_was_on = f->motor_st != M_OFF;
  disarm_drives(f);
  // Registers and FSM to cold-boot state. Head positions and the media
  // attachment persist (mechanics / live wiring — docs §9).
  f->phase = PH_CMD;
  std::memset(f->cmd, 0, sizeof(f->cmd));
  f->cmd_len = f->cmd_count = 0;
  f->mt = f->mf = f->sk = 0;
  std::memset(f->res, 0, sizeof(f->res));
  f->res_len = f->res_count = 0;
  f->dir_to_cpu = false;
  f->motor = false;
  f->sector_idx = 0;
  f->seek_done[0] = f->seek_done[1] = false;
  f->status_changed[0] = f->status_changed[1] = false;
  f->srt_hut = f->hlt_nd = 0;
  f->seek_not_ready = 0;
  f->data_pos = f->remaining = f->trk_begin = f->trk_end = 0;
  f->now = 0;
  f->rot = 0;
  f->rev_count = 0;
  f->source = SRC_IMAGE;
  f->serve_rev = 0;
  f->motor_st = M_OFF;
  f->motor_ready_at = 0;
  f->seeking[0] = f->seeking[1] = false;
  f->seek_target[0] = f->seek_target[1] = 0;
  f->next_step_at[0] = f->next_step_at[1] = 0;
  f->step_period[0] = f->step_period[1] = 0;
  f->ev_head = f->ev_count = 0;  // the event ring restarts with the machine
  f->pending = P_NONE;
  f->pend_idx = 0;
  f->due_at = f->next_byte_at = 0;
  f->out_latch = 0xFF;
  f->access_prev = false;
  std::memset(f->st_latch, 0, sizeof(f->st_latch));
  f->sectors_read = 0;
  f->wr_deleted = 0;
  f->wr_st2_off = 0;
  std::memset(f->fmt_ids, 0, sizeof(f->fmt_ids));
  f->fmt_pos = 0;
  push_motor_change(f, motor_was_on);
}

// Serialize only the logical registers — everything BEFORE `media` (the
// attachment + parsed geometry is live wiring, docs §5/§9).
constexpr size_t kSaveBytes = offsetof(fdc_state, media);

size_t fdc_dev_state_size(const void* /*unused*/) { return kSaveBytes + 1; }
void fdc_save(const void* self, void* buf) {
  uint8_t* b = static_cast<uint8_t*>(buf);
  b[0] = 2;  // v2: §10 write/FORMAT fields joined the serialized prefix
  std::memcpy(b + 1, self, kSaveBytes);
}
void fdc_load(void* self, const void* buf) {
  disarm_drives(self_of(self));
  const uint8_t* b = static_cast<const uint8_t*>(buf);
  if (b[0] != 2) return;
  const bool motor_was_on = self_of(self)->motor_st != M_OFF;
  std::memcpy(self, b + 1, kSaveBytes);
  // The blob can come from a file (the .SNA KCDV chunk): keep the buffer
  // positions inside their buffers, or drop back to the command phase.
  fdc_state* f = static_cast<fdc_state*>(self);
  f->res_len = std::min<uint8_t>(f->res_len, sizeof(f->res));
  if (f->res_count >= f->res_len) f->res_count = 0;
  const cmd_info* info =
      f->cmd_count != 0 ? lookup_cmd(f->cmd[C_CODE]) : nullptr;
  const bool bad_cmd = f->cmd_len > sizeof(f->cmd) ||
                       (f->cmd_count != 0 &&
                        (info == nullptr || f->cmd_len != info->cmd_bytes)) ||
                       f->cmd_count >= sizeof(f->cmd) ||
                       (f->cmd_count != 0 && f->cmd_count >= f->cmd_len);
  if (f->fmt_pos >= sizeof(f->fmt_ids)) f->fmt_pos = 0;
  hw_load::norm_bool(f->dir_to_cpu);
  // A write or FORMAT under way when the blob was taken would land on the
  // disc inserted NOW, at offsets the file chose (data_pos, trk_begin/end,
  // wr_st2_off): the medium is not part of the blob. Abort it instead.
  // data_write() writes whenever the execution phase runs CPU-to-FDC, so the
  // direction decides as well as the opcode: a file can pair a read opcode
  // with dir_to_cpu = 0, in EXEC or in a P_DATA_START that enters EXEC. Only a
  // scan takes bytes and writes none.
  const uint8_t op = f->cmd[C_CODE] & 0x1F;
  const bool to_fdc = !f->dir_to_cpu && !is_scan(f) &&
                      (f->phase == PH_EXEC ||
                       (f->phase == PH_BUSY && f->pending == P_DATA_START));
  const bool writing =
      to_fdc ||
      ((f->phase == PH_EXEC || f->phase == PH_BUSY) &&
       (op == 0x05 || op == 0x09 || op == 0x0D || f->pending == P_FORMAT_DONE));
  if (bad_cmd || writing || f->phase > PH_BUSY) {
    enter_cmd(f);
    f->pending = P_NONE;
  }
  if (f->pending > P_FORMAT_DONE) f->pending = P_NONE;
  if (f->motor_st > M_READY) f->motor_st = M_OFF;
  f->seek_not_ready &= 3;
  // A transfer counts down to 0 and has at most 16K to go.
  if ((f->phase == PH_EXEC || f->pending == P_DATA_START) &&
      (f->remaining == 0 || f->remaining > kRaw))
    f->remaining = xfer_length(f);
  f->raw_ready = false;  // read again from the disc that is in now
  // Weak sectors start over, so that a replay from here reads the same.
  for (fdc_media* m : {&f->media, &f->media1})
    for (auto& cylinder : m->track)
      for (fdc_track& trk : cylinder)
        for (fdc_sector& sec : trk.sec) sec.next_copy = 0;
  hw_load::norm_bool(f->motor);
  hw_load::norm_bool(f->access_prev);
  hw_load::norm_bools(f->seek_done);
  hw_load::norm_bools(f->status_changed);
  hw_load::norm_bools(f->seeking);
  push_motor_change(f, motor_was_on);
}

}  // namespace

extern "C" {

size_t fdc_state_size(void) { return sizeof(fdc_state); }

Device fdc_init(void* storage) {
  // The pointer is stored in Device::self (void*), so it cannot be const.
  // NOLINTNEXTLINE(misc-const-correctness)
  fdc_state* f = new (storage) fdc_state();
  return Device{f,        "fdc",   fdc_tick, fdc_dev_reset, fdc_dev_state_size,
                fdc_save, fdc_load};
}

void fdc_peek(const Device* dev, FdcRegs* out) {
  const fdc_state* f = static_cast<const fdc_state*>(dev->self);
  out->phase = f->phase;
  out->msr = msr_value(f);
  out->motor = f->motor ? 1 : 0;
  out->last_cmd = f->cmd[C_CODE];
  out->unit = f->cmd[C_UNIT] & 1;
  out->track[0] = f->track_pos[0];
  out->track[1] = f->track_pos[1];
  out->st0 = f->st_latch[0];
  out->st1 = f->st_latch[1];
  out->st2 = f->st_latch[2];
  out->sectors_read = f->sectors_read;
  out->ready = drive_ready(f, 0) ? 1 : 0;
}

void fdc_poke_mechanics(const Device* dev, uint8_t motor, uint8_t track_a,
                        uint8_t track_b) {
  fdc_state* f = static_cast<fdc_state*>(dev->self);
  const bool motor_was_on = f->motor_st != M_OFF;
  disarm_drives(f);
  f->motor = motor != 0;
  f->track_pos[0] = track_a;
  f->track_pos[1] = track_b;
  // The snapshot has no state for a motor on its way up, a moving head or a
  // running transfer: a motor that was on is at speed, the rest is over.
  f->motor_st = f->motor ? M_READY : M_OFF;
  f->seeking[0] = f->seeking[1] = false;
  if (f->phase == PH_EXEC || f->phase == PH_BUSY) enter_cmd(f);
  f->pending = P_NONE;
  push_motor_change(f, motor_was_on);
}

bool fdc_attach_external(const Device* dev, uint8_t unit, FdcExternal drive) {
  auto* f = self_of(dev->self);
  const auto* m = sel_media(f, unit);
  if (unit > 1 || !drive.online || !drive.transfer || m->image || m->scp ||
      f->phase != PH_CMD || f->cmd_count || f->external[unit].transfer)
    return false;
  f->external[unit] = drive;
  f->status_changed[unit] = true;
  return true;
}

int fdc_attach_disk(const Device* dev, uint8_t* dsk, size_t len, uint8_t unit) {
  fdc_state* f = static_cast<fdc_state*>(dev->self);
  const uint8_t u = unit ? 1 : 0;
  fdc_media* m = u ? &f->media1 : &f->media;
  if (f->external[u].transfer) return -1;
  const bool ok = parse_dsk(m, dsk, len);
  f->sector_idx = 0;
  f->status_changed[u] = true;  // the disc (and the ready line) changed
  return ok ? 0 : -1;
}

int fdc_media_dirty(const Device* dev) {
  const fdc_state* f = static_cast<const fdc_state*>(dev->self);
  return f->media.dirty ? 1 : 0;
}

int fdc_media_dirty_unit(const Device* dev, uint8_t unit) {
  const fdc_state* f = static_cast<const fdc_state*>(dev->self);
  const fdc_media* m = sel_media(f, unit ? 1 : 0);
  return m && m->dirty ? 1 : 0;
}

void fdc_media_mark_clean_unit(const Device* dev, uint8_t unit) {
  fdc_state* f = static_cast<fdc_state*>(dev->self);
  (unit ? f->media1 : f->media).dirty = false;
}

void fdc_media_mark_dirty_unit(const Device* dev, uint8_t unit) {
  fdc_state* f = static_cast<fdc_state*>(dev->self);
  fdc_media* m = sel_media(f, unit ? 1 : 0);
  if (m == nullptr || m->image == nullptr) return;
  m->dirty = true;
  // Flux hybrid: promote every track so subsequent reads serve the overlay
  // the host just wrote (otherwise clean tracks keep the pristine flux cache).
  if (m->backing == FDC_BACKING_FLUX) {
    for (bool& dirty : m->track_dirty) dirty = true;
  }
}

int fdc_media_update_image(const Device* dev, uint8_t unit, const uint8_t* dsk,
                           size_t len) {
  fdc_media* m = sel_media(static_cast<fdc_state*>(dev->self), unit ? 1 : 0);
  if (m->image == nullptr || dsk == nullptr || len != m->len) return -1;
  uint8_t* image = m->image;
  media_wiring wiring(m);
  // Parsed from the caller's copy first: a bad image must not get into ours.
  // parse_dsk() only stores the pointer, which is replaced below.
  if (!parse_dsk(m, const_cast<uint8_t*>(dsk), len)) {
    parse_dsk(m, image, len);
    wiring.restore(m);
    return -1;
  }
  const uint32_t sides = m->sides;
  const bool same_sides = (image[0x31] & 3) == (dsk[0x31] & 3);
  for (uint32_t t = 0; t < kMaxTracks; ++t)
    for (uint32_t s = 0; s < sides; ++s)
      if (!same_sides || !same_track(image, dsk, (t * sides) + s))
        wiring.track_dirty[t] = true;
  std::memcpy(image, dsk, len);
  m->image = image;
  wiring.dirty = true;
  wiring.restore(m);
  return 0;
}

void fdc_media_set_grow(const Device* dev, uint8_t unit, FdcGrowFn grow,
                        void* ctx) {
  fdc_media* m = sel_media(static_cast<fdc_state*>(dev->self), unit ? 1 : 0);
  m->grow = grow;
  m->grow_ctx = ctx;
}

void fdc_media_mark_unsaved_unit(const Device* dev, uint8_t unit) {
  fdc_media* m = sel_media(static_cast<fdc_state*>(dev->self), unit ? 1 : 0);
  if (m != nullptr && m->image != nullptr) m->dirty = true;
}

const bool* fdc_media_track_dirty(const Device* dev, int& ntracks_out,
                                  uint8_t unit) {
  const fdc_state* f = static_cast<const fdc_state*>(dev->self);
  // Only a WRITABLE flux medium (flux backing + a DSK overlay to serve written
  // tracks from) has an exportable dirty map; a read-only dump has nothing to
  // export per-track, so it reports none.
  if (sel_media(f, unit)->backing != FDC_BACKING_FLUX ||
      sel_media(f, unit)->image == nullptr) {
    ntracks_out = 0;
    return nullptr;
  }
  ntracks_out = sel_media(f, unit)->tracks;
  return sel_media(f, unit)->track_dirty;
}

const uint8_t* fdc_media_flux_scp(const Device* dev, size_t& len_out,
                                  uint8_t unit) {
  const fdc_state* f = static_cast<const fdc_state*>(dev->self);
  len_out = sel_media(f, unit)->scp_len;
  return sel_media(f, unit)->scp;
}

const uint8_t* fdc_media_image(const Device* dev, size_t& len_out) {
  const fdc_state* f = static_cast<const fdc_state*>(dev->self);
  len_out = f->media.len;
  return f->media.image;
}

const uint8_t* fdc_media_image_unit(const Device* dev, uint8_t unit,
                                    size_t& len_out) {
  const fdc_state* f = static_cast<const fdc_state*>(dev->self);
  const fdc_media* m = sel_media(f, unit);
  len_out = m->len;
  return m->image;
}

int fdc_media_present_unit(const Device* dev, uint8_t unit) {
  const fdc_state* f = static_cast<const fdc_state*>(dev->self);
  const fdc_media* m = sel_media(f, unit);
  const auto& ext = f->external[unit & 1];
  if (ext.transfer) return ext.online(ext.ctx);
  return (m->image != nullptr || m->scp != nullptr) ? 1 : 0;
}

bool fdc_media_writable_unit(const Device* dev, uint8_t unit) {
  const auto* f = static_cast<const fdc_state*>(dev->self);
  const auto& ext = f->external[unit & 1];
  return ext.transfer ? ext.writable && ext.online(ext.ctx)
                      : sel_media(f, unit)->image != nullptr;
}

void fdc_media_move_image(const Device* dev, uint8_t unit, uint8_t* image) {
  fdc_media* m = sel_media(static_cast<fdc_state*>(dev->self), unit ? 1 : 0);
  if (m->image != nullptr) m->image = image;
}

int fdc_attach_flux(const Device* dev, const uint8_t* scp, size_t len,
                    uint8_t unit) {
  fdc_state* f = static_cast<fdc_state*>(dev->self);
  if (unit > 1 || f->external[unit].transfer) return -1;
  fdc_media* m = sel_media(f, unit);
  const int cyls = flux_scp_cylinders(scp, len);
  const int revs = flux_scp_revolutions(scp, len);
  if (cyls <= 0 || revs <= 0) return -1;
  *m = fdc_media{};               // replaces any DSK attachment
  m->backing = FDC_BACKING_FLUX;  // read-only: no `image` overlay
  m->scp = scp;
  m->scp_len = len;
  m->scp_revs = static_cast<uint8_t>(revs < 255 ? revs : 255);
  m->tracks = static_cast<uint8_t>(cyls < kMaxTracks ? cyls : kMaxTracks);
  m->sides = 1;  // side 0 (flux-media.md §5)
  f->sector_idx = 0;
  f->status_changed[unit] = true;  // the disc (and the ready line) changed
  return 0;
}

int fdc_attach_flux_writable(const Device* dev, const uint8_t* scp,
                             size_t scp_len, uint8_t* dsk, size_t dsk_len,
                             uint8_t unit) {
  fdc_state* f = static_cast<fdc_state*>(dev->self);
  if (unit > 1 || f->external[unit].transfer) return -1;
  fdc_media* m = sel_media(f, unit);
  const int revs = flux_scp_revolutions(scp, scp_len);
  // Parse the mutable DSK overlay in place (WRITE DATA / FORMAT edit it), then
  // overlay the flux backing parse_dsk cleared. scp stays const — the pristine
  // source for verbatim export of unwritten tracks.
  if (!parse_dsk(m, dsk, dsk_len)) return -1;
  m->backing =
      FDC_BACKING_FLUX;  // hybrid: overlay present, clean tracks = flux
  m->scp = scp;
  m->scp_len = scp_len;
  const int rev_count = revs > 0 ? revs : 1;  // ≥1 revolution; a flux dump has
  m->scp_revs = static_cast<uint8_t>(rev_count < 255 ? rev_count : 255);
  // track_dirty stays all-false: every track starts clean (serves the cache).
  f->sector_idx = 0;
  f->status_changed[unit] = true;  // the disc (and the ready line) changed
  return 0;
}

void fdc_eject_disk(const Device* dev, uint8_t unit) {
  fdc_state* f = static_cast<fdc_state*>(dev->self);
  const uint8_t u = unit ? 1 : 0;
  f->external[u] = {};
  (u ? f->media1 : f->media) = fdc_media{};
  f->sector_idx = 0;
  f->status_changed[u] = true;
}

int fdc_drain_events(const Device* dev, FdcEvent* out, int max) {
  fdc_state* f = static_cast<fdc_state*>(dev->self);
  int n = 0;
  while (n < max && f->ev_count > 0) {
    out[n++] = f->ev[f->ev_head];
    f->ev_head = static_cast<uint8_t>((f->ev_head + 1) % 64);
    f->ev_count--;
  }
  return n;
}

int fdc_quiet(const Device* dev) {
  return static_cast<const fdc_state*>(dev->self)->access_prev ? 0 : 1;
}

void fdc_advance(const Device* dev, uint64_t skipped_cycles) {
  fdc_state* f = static_cast<fdc_state*>(dev->self);
  const Bus rest = bus_resting();
  while (skipped_cycles > 0) {
    // Jump to just before the first cycle on which fdc_tick would do more
    // than count, and let fdc_tick itself run that one.
    const uint64_t idle = std::min(skipped_cycles, idle_cycles(f));
    f->now += idle;
    if (f->motor_st != M_OFF) f->rot += static_cast<uint32_t>(idle);
    skipped_cycles -= idle;
    if (skipped_cycles == 0) return;
    Bus out = bus_resting();
    fdc_tick(f, &rest, &out);
    --skipped_cycles;
  }
}

}  // extern "C"
