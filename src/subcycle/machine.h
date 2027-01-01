/* machine.h — the sub-cycle CPC as one embeddable object (Milestone B seam).
 *
 * Assembles the src/hw Devices (Gate Array, CRTC, PPI, PSG, memory, video,
 * Z80, FDC) into a complete 128K CPC 6128 and exposes the host-facing surface
 * an application loop needs: run one video frame, take keyboard rows, attach
 * media, pull stereo audio, drain the drive's mechanical events. This is the
 * sub-cycle side of the engine seam — the standalone sim (sim/koncepcja_sim)
 * and the konCePCja app both drive the machine through this class.
 *
 * Layering: src/hw stays pure, heap-free Devices; THIS layer is host C++ and
 * owns the Device storage. Contracts it inherits from the hw layer:
 *  - media buffers (ROMs, DSK, SCP) are CALLER-OWNED and must outlive their
 *    attachment (live wiring, docs/hardware/memory-device.md §2b et al.);
 *  - the framebuffer is caller-owned RGB24, w*h*3 (the full 768x272 monitor
 *    window unless the caller chooses otherwise);
 *  - audio is interleaved stereo s16 at 44 100 Hz, produced per frame. */
#ifndef KONCPC_SUBCYCLE_MACHINE_H
#define KONCPC_SUBCYCLE_MACHINE_H

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "hw/amdrum.h"
#include "hw/amx.h"
#include "hw/asic.h"
#include "hw/board.h"
#include "hw/crtc.h"
#include "hw/fdc.h"
#include "hw/light_gun.h"
#include "hw/m4.h"
#include "hw/mf2.h"
#include "hw/plotter_hp7470a.h"
#include "hw/ppi.h"
#include "hw/printer.h"
#include "hw/probe.h"
#include "hw/rs232.h"
#include "hw/smartwatch.h"
#include "hw/symbiface.h"
#include "hw/tape.h"
#include "hw/video.h"
#include "hw/z80.h"
#include "psg_output.h"

namespace subcycle {
struct PsgTrace;

// The native monitor window (48 chars x 16 px, 272 visible lines) and the
// audio contract. 16 MHz master / 50 Hz frames; PSG sampled at 1 MHz and
// resampled to the host rate with band-limited steps (psg_output.h).
constexpr int kFbWidth = 768;
constexpr int kFbHeight = 272;
constexpr long kMasterPerFrame = 16000000L / 50;
// Char = 16 master cycles (1 MHz char clock). A VSYNC ends a frame; with none
// (R7 past the last line, or the window after a reset) run_frame() returns
// after two frames' worth of cycles. The Fast batch stops this many chars
// short of that, more than a HALT hop and an instruction take, and the frame
// ends per-cycle on the very cycle every other tier ends it.
constexpr long kFastTailChars = 160;
constexpr long kPsgHz = 1000000;
constexpr long kAudioHz = 44100;
// PSG output units -> int16 (psg_output.h: kPsgChannelPeak).
constexpr double kAudioGain =
    kPsgChannelPeak / static_cast<double>(kPsgFullScale);

// Optional host audio overlay (drive sounds): the machine feeds it the FDC's
// mechanical events (motor/seek) so a host layer can react. It is events-only —
// the cosmetic audio is rendered on its own host SDL stream and mixed at the
// device, NEVER summed into the emulated AY output (which stays pure).
struct AudioOverlay {
  virtual ~AudioOverlay() = default;
  virtual void events(const FdcEvent* ev, int n) = 0;
};

class Machine {
 public:
  // Build the board from a 32K system ROM (OS + BASIC). Returns false if the
  // ROM is too short. Optional afterwards: attach_amsdos, insert_disk/flux.
  bool build(const uint8_t* rom, size_t rom_len);

  // Caller-owned RGB24 framebuffer (w*h*3). Re-attachable at any time.
  void attach_framebuffer(uint8_t* fb, int w, int h);

  // AMSDOS (or any 16K ROM) into upper-ROM slot 7. Caller-owned.
  void attach_amsdos(const uint8_t* rom16k, size_t len);
  // Any caller-owned 16K ROM into an arbitrary upper-ROM slot (e.g. the M4,
  // or an expansion board the user fitted). nullptr empties the slot, which
  // then reads as BASIC — call that before freeing the image.
  void attach_rom(int slot, const uint8_t* rom16k);

  // Plus (6128+) cartridge: the parsed CPR image (caller-owned, 16K banks)
  // drives the low/high ROM banking (RMR2 + ROM-select). No-op on models 0-2.
  void attach_cartridge(const uint8_t* image, size_t bytes);
  // PicoGX save channel: a host-owned 16K buffer, nullptr unplugs.
  void attach_picogx(uint8_t* save16k);
  uint32_t picogx_commits() const;
  void picogx_set_busy_frames(uint16_t frames);
  void picogx_frame();

  // Drive media — caller-owned buffers, parsed in place (see fdc.h). `unit`
  // picks the drive: 0 = A (default), 1 = B. MUTABLE: FDC writes/FORMAT edit
  // the buffer in place (fdc-device.md §10); disk_dirty() tells the host.
  bool insert_disk(uint8_t* dsk, size_t len, uint8_t unit = 0);
  // The same, in a buffer FORMAT may make longer. It has to stay where it is.
  bool insert_disk(std::vector<uint8_t>& dsk, uint8_t unit = 0);
  bool disk_dirty() const;
  bool insert_flux(const uint8_t* scp, size_t len, uint8_t unit = 0);
  // The image a flux disc takes its writes in.
  std::vector<uint8_t>& flux_overlay(uint8_t unit = 0) {
    return flux_dsk_[unit & 1];
  }
  void eject_disk(uint8_t unit = 0);

  // The cassette deck (caller-owned CDT; live wiring). The firmware owns the
  // motor relay through the PPI; PLAY is the user's button. Line-in mode
  // follows feed_line_levels() — the host's Schmitt stage over mic samples.
  bool insert_tape(const uint8_t* cdt, size_t len);
  void eject_tape();
  void tape_play_button(bool on);
  void tape_rewind_deck();
  // Seek the deck to the Nth CDT block (walks the deck's cdt by block size).
  void tape_seek(uint32_t block_ordinal);
  // Drain decoded data bits for the host tape scope's BITS view (0/1, oldest
  // first); returns the count copied (<= max).
  int tape_drain_bits(uint8_t* out, int max);
  // Begin a fresh live input stream or stop the current one. Both discard
  // queued levels, including when switching directly to another channel.
  void tape_line_in(bool on);

  // Rate-clocked line-in: append one POST-SCHMITT level per audio sample; the
  // machine consumes them at sample_rate against the 16 MHz master clock
  // during run_frame, so transitions land with sub-frame (one-sample) timing.
  // Keeps ~2 frames of backlog; excess is dropped (live source, no rewind).
  void feed_line_levels(const uint8_t* levels, int count, int sample_rate);

  // How far into the fed levels the deck is. No part of save_devices(): a run
  // that is thrown away puts it back, so that the next one hears them again.
  struct LineInPos {
    size_t at = 0;
    long clock = 0;
  };
  LineInPos line_in_pos() const { return {line_q_pos_, line_acc_}; }
  void set_line_in_pos(const LineInPos& pos) {
    line_q_pos_ = pos.at;
    line_acc_ = pos.clock;
  }

  // Tape OUTPUT capture: while enabled and the motor runs, run_frame samples
  // the cassette wires at the audio rate — bit0 = data level (rdata to
  // re-record a playing CDT, or wdata to record the CPC's own SAVE), bit1 =
  // motor relay. The host renders these to the jack (data square + motor
  // carrier), tape_line_in.h.
  void tape_out_capture(bool on, bool source_rdata);
  const std::vector<uint8_t>& tape_out_samples() const { return out_q_; }

  // Live cassette wires, for the host-side status scope + drive-sound overlay.
  // The sub-cycle bridge copies them into bTapeLevel / CPC.tape_motor, which
  // the tape UI reads. Committed bus state — read-only, no effect on the
  // two-phase tick.
  bool tape_motor() const;       // motor-relay line (PPI bit 4)
  bool tape_read_level() const;  // RDATA: the level a playing CDT presents

  // Which 6845 variant is soldered in (0..3, docs/hardware/crtc-device.md §7).
  void set_crtc_type(uint8_t type);

  // Full device-state snapshot (length-prefixed per-device blobs + the
  // committed bus + master clock) — for DISPOSABLE measurement runs (the
  // tier benchmark): save, run frames, load, and the machine is byte-
  // identical to never having run them. Wiring/media pointers are untouched
  // (each device's load keeps them, per the Device contract).
  // The blob is self-describing (format version, device count, each device's
  // name and state size): load_devices checks the whole of it against this
  // board first and, on any mismatch, changes nothing, returns false and puts
  // the reason in *why (when given). devices_blob_size() is the exact size
  // save_devices() returns for the board as it is now wired.
  // `skip_unplugged` (the .SNA KCDV chunk) leaves out every peripheral that
  // is not plugged in; load_devices leaves a device the blob has no record
  // for exactly as it is. Live host attachments have no serialization
  // callbacks and disconnect on successful load.
  std::vector<uint8_t> save_devices(bool skip_unplugged = false) const;
  bool load_devices(const std::vector<uint8_t>& blob,
                    std::string* why = nullptr);
  size_t devices_blob_size() const;

  // Cold-boot the whole board (media and ROMs persist — they are wiring).
  void reset();

  // Keyboard: CPC matrix row (0..9) column byte, bit CLEAR = pressed; or one
  // key as the packed (row << 4 | bit) code used across the codebase.
  void set_key_row(uint8_t row, uint8_t columns);
  // Take (read + clear) the keyboard rows the firmware READ this frame — the
  // host relays these to its KeyboardManager as notify_scanned() so a held key
  // releases only once its row was scanned (BufferedUntilRead).
  uint16_t take_key_scanned_rows();
  // Take whether the PSG's envelope shape was written since the last call.
  bool take_env_shape_written();
  void key(uint8_t code, bool down);

  // Advance emulation until the video device completes one frame (bounded at
  // two frames' worth of master cycles). Fills the framebuffer and replaces
  // audio() with this frame's samples; feeds the overlay if attached.
  // Stops EARLY (mid-frame) when the bus probe latches a hit while armed —
  // check probe_hit() afterwards; ack + run again to continue the frame.
  void run_frame();

  // --- Runtime speed tiers ------------------------------------------------
  // All tiers run the SAME devices over the SAME state and master clock and
  // give the same picture and sound; they differ only in how the chips are
  // called:
  //   Faithful — every device, every master cycle, through the board's list
  //              (board_tick). Runs any set of devices.
  //   Soldered — the same, with every device build() adds called by name
  //              (tick_soldered). No faster than Faithful; the tests compare
  //              the others with it.
  //   Wake     — per-cycle, but each chip runs only on the cycles its wake
  //              contract names (see wake_slot in machine.cpp); a sleeping
  //              chip's bus lines are held. About 2.4x Faithful.
  //   Fast     — whole Z80 instructions, the other chips caught up at each
  //              access (run_frame_fast). A frame it cannot run, or cannot
  //              finish, runs as Wake: the gates are in run_frame(). A frame
  //              may end at another master cycle of the last instruction than
  //              in the per-cycle tiers.
  // A new Machine starts in Wake. The app's Auto policy picks Fast, or Wake
  // while a breakpoint is set (subcycle_bridge.cpp, apply_tier_policy).
  enum class RunTier : uint8_t { Faithful, Soldered, Wake, Fast };

  // Request a tier. Takes effect at the NEXT frame boundary (run_frame latches
  // it on entry — never mid-frame).
  void set_run_tier(RunTier tier) { tier_ = tier; }
  RunTier run_tier() const { return tier_; }
  // The tier that will actually run. Soldered needs every device build() adds
  // (soldered_available); Wake and Fast need every plugged device to have a
  // contract with them (recompose_active). Otherwise it is Faithful, which
  // runs any composition.
  RunTier effective_run_tier() const {
    switch (tier_) {
      case RunTier::Soldered:
        return soldered_available() ? RunTier::Soldered : RunTier::Faithful;
      case RunTier::Fast:
        if (fast_valid_) return RunTier::Fast;
        [[fallthrough]];
      case RunTier::Wake:
        return wake_valid_ ? RunTier::Wake : RunTier::Faithful;
      case RunTier::Faithful:
      default:
        return RunTier::Faithful;
    }
  }
  // Rebuild board_.tick_order/active_count to skip structurally-dormant devices
  // (an unplugged peripheral whose tick early-returns). Called at frame start —
  // dormancy only changes at composition/plug points. Observation-neutral by
  // construction: a dormant device drives nothing and mutates nothing. Public
  // so a host that plugs devices after build() can settle effective_run_tier()
  // before the first frame (the startup manifest reports it).
  void recompose_active();
  // A peripheral with a plug flag that is off (its tick drives nothing). The
  // core chips, the probe, tape and printer have none: never unplugged.
  bool unplugged(const void* self) const;
  // Is the soldered path valid for the current board? True when the count
  // matches its frozen call list and the active set was not manually
  // overridden (KONCPC_ACTIVE). Automatic dormancy (recompose_active) does NOT
  // disqualify it: tick_soldered still lists them all and a dormant device's
  // tick early-returns, staying byte-identical to Faithful.
  bool soldered_available() const {
    return board_.count == kSolderedDevices && !active_override_;
  }

  // Devices actually dispatched per master cycle after dormancy exclusion
  // (recompose_active). < device count when unplugged peripherals are skipped.
  // Refreshed at each run_frame(); introspection for tests/UI, not a hot path.
  int active_tick_count() const { return board_.active_count; }
  // Frames the Fast batch driver actually completed — the engagement signal
  // (a Fast request can degrade per frame: gates, mid-frame bails).
  uint32_t fast_frames_run() const { return fast_frames_run_; }

  // Will the wake tier actually run (requested or defaulted, and the active
  // composition is the canonical core)?
  bool wake_active() const { return effective_run_tier() == RunTier::Wake; }

  // Wake-tier control (tests, GUI). `enabled` is a convenience over
  // set_run_tier(Wake / Faithful); `mask` arms per-device wake predicates
  // (bit clear = that device stays awake every cycle — the bisect hook):
  // 1=z80 2=crtc 4=psg 8=ppi 16=mem 32=video 64=tape 128=printer
  // 256=gate-array (synthesized pure-clock cycles) 512=fdc (quiet-skip).
  void set_wake(bool enabled, uint32_t mask = 0x3FF) {
    tier_ = enabled ? RunTier::Wake : RunTier::Faithful;
    wake_mask_ = mask;
  }

  // Cumulative 16 MHz master cycles since power-on — the deterministic clock a
  // record/replay driver tags input events against (record_replay.h).
  uint64_t master_cycle() const { return board_.master_cycles; }

  // Per-instruction observation seam (debug tracing). Fired once at each
  // instruction boundary, on BOTH the batch (Fast) and per-cycle tier paths,
  // with the CPU's architectural state. Null by default → zero overhead; the
  // host (subcycle_bridge) sets it only while `trace` is active, so the
  // per-instruction z80_peek is paid only when a trace is being recorded.
  using InstrHook = void (*)(void* ctx, const Z80Regs* regs);
  void set_instr_hook(InstrHook fn, void* ctx) {
    instr_hook_ = fn;
    instr_hook_ctx_ = ctx;
  }

  // Coprocessor-service seam (m4-device.md §3). The M4's STM32 answers a
  // latched command in microseconds, and the ROM's poll loops time out on an
  // answer that takes a whole frame. When installed, run_frame fires the
  // service at the cycle the mailbox raises "command waiting". Null by
  // default: hw tests and M4-less sessions pay one predictable branch per
  // cycle, nothing more.
  using M4Service = void (*)(void* ctx);
  void set_m4_service(M4Service fn, void* ctx) {
    m4_service_ = fn;
    m4_service_ctx_ = ctx;
    m4_waiting_ = fn != nullptr ? m4_command_waiting(&m4dev_) : nullptr;
  }

  // Deterministic input-replay seam (record_replay.h): fn(ctx, master_cycle)
  // fires at the top of every run_frame master-cycle iteration, BEFORE the
  // tick, so a driver can apply queued input events at an exact cycle. At most
  // one is installed; pass nullptr to clear. Kept a bare fn-pointer (no
  // allocation, no per-cycle indirection when unset) to stay off the hot path.
  using CycleHook = void (*)(void* ctx, uint64_t master_cycle);
  void set_cycle_hook(CycleHook fn, void* ctx) {
    cycle_hook_ = fn;
    cycle_hook_ctx_ = ctx;
  }

  // --- Debug surface (DevTools/IPC read pin-level truth) ---

  // The ICE-style bus probe on the board (breakpoints/watchpoints/IO traps:
  // use the probe_* C API on this handle; docs/hardware/probe-device.md).
  const Device* probe() const { return &prdev_; }

  // Nonzero when the probe has latched; fills *out. Ack to resume matching.
  bool probe_hit(ProbeHit* out) const {
    return probe_pending(&prdev_, out) != 0;
  }
  void probe_resume() { probe_ack(&prdev_); }

  // Architectural Z80 state (pin-level truth via z80_peek/z80_poke).
  Z80Regs regs() const;
  void set_regs(const Z80Regs& regs);
  // Debugger edits: set_regs() restarts the CPU at a fresh
  // instruction boundary, which drops whatever a pause or breakpoint parked
  // mid-flight. set_regfile() writes only the registers and leaves the
  // instruction in flight running; finish_instruction() ticks the board to
  // the next boundary (no-op at one) and returns false when its bound ran out
  // first; abandon_instruction() drops the instruction in flight and
  // refetches from PC.
  //
  // With `absorbed`, every probe hit that latches on the way is acknowledged
  // and appended there: the rest of an instruction stopped by a watch hit
  // can make another watched access (the second byte of a PUSH, an LDIR's
  // write after its watched read), and that access belongs to the same stop.
  // No EXEC hit can latch here: the next opcode fetch is past the boundary.
  void set_regfile(const Z80Regs& regs);
  bool at_instruction_boundary() const;
  bool finish_instruction(std::vector<ProbeHit>* absorbed = nullptr);
  void abandon_instruction();

  // The CPU-visible memory view (active ROM overlays + RAM banking); writes
  // land in the banked RAM byte, never ROM — like a real mreq cycle.
  uint8_t peek_mem(uint16_t addr) const;
  void poke_mem(uint16_t addr, uint8_t val);

  // Bulk reads for tools that copy a whole view at once (the KCPC MEM_READ
  // spaces): `len` bytes from `addr`, byte for byte what peek_mem() (the CPU
  // view) or mem_peek_ram() (the banked RAM, ROMs ignored) return, one
  // memcpy per 16K slot. addr + len must not pass 0x10000.
  void peek_mem_range(uint16_t addr, uint8_t* dst, size_t len) const;
  void peek_ram_range(uint16_t addr, uint8_t* dst, size_t len) const;
  // The 16K of the lower ROM, and of upper ROM number `n` (the onboard BASIC
  // where no ROM is fitted), paged in or not: see mem_lower_rom().
  const uint8_t* lower_rom() const;
  const uint8_t* upper_rom(uint8_t n) const;

  // Run until exactly one more instruction completes (bounded; ignores the
  // probe — stepping past a breakpoint must not immediately re-trip it).
  void step_instruction();

  // From an instruction boundary, clock the board the way a run would until
  // the probe latches the opcode fetch at `addr`: the machine then stands
  // where a breakpoint stop at `addr` leaves it, the hit left latched for the
  // caller. False when an instruction completed first (an accepted interrupt
  // counts as one); a hit of another kind met on the way is acked.
  bool run_to_fetch(uint16_t addr);

  // Firmware-vector taps: fn(ctx, addr) runs synchronously the master cycle
  // an M1 fetch lands on addr — registers still hold the caller's values
  // (telnet TXT_OUTPUT/BDOS hooks ride here). Up to 4; never halts.
  using TapFn = void (*)(void* ctx, uint16_t addr);
  bool add_tap(uint16_t addr, TapFn fn, void* ctx);
  void clear_taps();

  // DMA-style bus mastering: drive ONE I/O write cycle with the CPU off the
  // bus (snapshot restore replays chip state the way a loader would). Only
  // the passive chips see the cycle; their clocks do not advance.
  void io_write(uint16_t port, uint8_t val) const;

  // PSG register file / selection, directly (snapshot restore).
  void psg_poke(uint8_t reg, uint8_t val);
  void psg_select(uint8_t sel);

  // PHYSICAL RAM (base 64K then expansion), independent of banking — the
  // memory layout snapshots dump and restore.
  size_t ram_size() const;

  // Fit `total_bytes` of physical RAM: the base 64K plus whatever expansion
  // is left over, rounded down to whole 64K banks. Call before boot — this
  // reallocates, so anything already in expansion RAM is lost. The Silicon
  // Disc occupies banks 4-7 and raises the floor to 512K of expansion while
  // it is enabled, whatever is asked for here.
  void set_ram_size(size_t total_bytes);
  uint8_t ram_read(size_t addr) const;
  void ram_write(size_t addr, uint8_t val);
  // `len` bytes of physical RAM from `addr`; addr + len must not pass
  // ram_size().
  void ram_copy(size_t addr, uint8_t* dst, size_t len) const;

  // DK'Tronics Silicon Disc (silicon-disc-device.md): battery-backed RAM at
  // expansion banks 4-7 — a sizing + persistence policy, NOT a bus Device.
  // The region is [256K, 512K) of the expansion; the host owns the file.
  static constexpr size_t kSiliconSize = 256u * 1024;
  static constexpr size_t kSiliconStart = 256u * 1024;                 // bank 4
  static constexpr size_t kSiliconEnd = kSiliconStart + kSiliconSize;  // 512K
  void enable_silicon_disc(bool on);
  bool silicon_disc_enabled() const { return silicon_; }
  void silicon_disc_load(const uint8_t* src, size_t len);
  void silicon_disc_save(uint8_t* dst, size_t len) const;

  // This frame's interleaved stereo s16 samples (valid until the next run).
  const std::vector<int16_t>& audio() const { return audio_; }

  // Host audio overlay (drive sounds). May be null. Not owned.
  void set_overlay(AudioOverlay* overlay) { overlay_ = overlay; }

  // Drain the FDC's mechanical event ring directly (when no overlay is set).
  int drain_fdc_events(FdcEvent* out, int max);

  // Device handles for peeks / DevTools / tests.
  const Device* gate_array() const { return &gdev_; }
  const Device* mem() const { return &mdev_; }
  const Device* crtc() const { return &cdev_; }
  const Device* ppi() const { return &pdev_; }
  const Device* psg() const { return &sdev_; }
  const Device* memory() const { return &mdev_; }
  const Device* video() const { return &vdev_; }
  const Device* z80() const { return &zdev_; }
  const Device* fdc() const { return &fdev_; }
  const Device* tape() const { return &tdev_; }
  const Device* printer() const { return &prtdev_; }
  const Device* amdrum() const { return &addev_; }

  // Analog-domain DACs (printer-device.md §3, amdrum-device.md §2): the
  // host decides whether a Digiblaster hangs off the printer connector and
  // whether an AmDrum sits on the expansion port.
  void set_digiblaster(bool on) { digiblaster_ = on; }
  // The host's stereo width and channel B settings, 0-100 percent each.
  // Caller owns the optional trace. Attach for a frame at a time.
  void set_psg_trace(PsgTrace* trace) { trace_ = trace; }
  void set_audio_mix(PsgMix mix) { au_mix_wanted_ = mix; }
  void set_amdrum(bool plugged) { amdrum_set_plugged(&addev_, plugged); }

  // Multiface II (multiface-device.md): 8K ROM is caller-owned live wiring.
  const Device* mf2() const { return &mfdev_; }
  void attach_mf2_rom(const uint8_t* rom8k, size_t len) {
    mf2_attach_rom(&mfdev_, rom8k, len);
  }
  void set_mf2(bool plugged) { mf2_set_plugged(&mfdev_, plugged); }
  void mf2_stop_button() { mf2_stop(&mfdev_); }

  // M4 Board (m4-device.md): 16K ROM is caller-owned wiring; commands defer
  // to the host between frames (m4_pending_command / m4_complete_response).
  const Device* m4() const { return &m4dev_; }

  // Plus/6128+ ASIC (asic-device.md): live only on model=3. Locked until a
  // Plus program sends the unlock knock; totally inert while unplugged.
  const Device* asic() const { return &adev_; }
  void set_asic(bool plugged) {
    asic_set_plugged(&adev_, plugged);
    ppi_set_plus(&pdev_, plugged);  // the ASIC replaces the 8255 too
  }
  void set_m4(bool plugged) { m4_set_plugged(&m4dev_, plugged); }
  void set_m4_slot(int slot) { m4_set_slot(&m4dev_, slot); }
  void attach_m4_rom(const uint8_t* rom16k, size_t len) {
    m4_attach_rom(&m4dev_, rom16k, len);
  }
  int m4_pending(M4Pending* out) { return m4_pending_command(&m4dev_, out); }
  void m4_respond(const uint8_t* buf, uint16_t len) {
    m4_complete_response(&m4dev_, buf, len);
  }
  void m4_config(const uint8_t* buf, uint16_t len) {
    m4_write_config(&m4dev_, buf, len);
  }
  void m4_hold_cpu() { m4_hold(&m4dev_); }
  bool m4_cpu_held() const { return m4_held(&m4dev_) != 0; }
  void m4_sockinfo(const uint8_t* buf) { m4_write_sockinfo(&m4dev_, buf); }

  // AMX mouse (amx-mouse-device.md): whole mickeys + buttons from the host.
  const Device* amx() const { return &axdev_; }
  void set_amx_mouse(bool plugged) { amx_set_plugged(&axdev_, plugged); }
  void amx_mouse_feed(int dx, int dy, uint8_t buttons) {
    amx_feed(&axdev_, dx, dy, buttons);
  }

  // Dobbertin SmartWatch (smartwatch-device.md): host feeds DS1216 BCD time.
  const Device* smartwatch() const { return &swdev_; }
  void set_smartwatch(bool plugged) {
    smartwatch_set_plugged(&swdev_, plugged);
  }
  void set_smartwatch_time(const uint8_t bcd[8]) {
    smartwatch_set_time(&swdev_, bcd);
  }

  // The RS232 card + HP 7470A plotter pair (rs232-device.md,
  // plotter-device.md): plugged as a unit — the card is the CPC end of the
  // wire, the plotter the far end. They run in every tier; Fast hands the
  // frame to the per-cycle loop while a byte is on the wire. The plotter's
  // DIP-fixed rate derives from the configured baud
  // (divisor = 2 MHz / baud / 16, floor 1); the card's rate is programmed by
  // the CPC through its own 8253.
  const Device* rs232_card() const { return &rsdev_; }
  const Device* plotter() const { return &pldev_; }
  void set_serial_plotter(bool plugged, uint32_t baud) {
    rs232_set_plugged(&rsdev_, plugged);
    plotter_hp7470a_set_plugged(&pldev_, plugged);
    if (plugged) {
      uint32_t divisor = baud ? 2000000u / (baud * 16u) : 13u;
      if (divisor == 0) divisor = 1;
      plotter_hp7470a_set_baud_divisor(&pldev_, static_cast<uint16_t>(divisor));
    }
  }
  void set_serial_card(bool plugged) { rs232_set_plugged(&rsdev_, plugged); }
  void serial_host_rx(uint8_t byte) { rs232_host_rx(&rsdev_, byte); }
  int serial_rx_room() const { return rs232_rx_room(&rsdev_); }
  void set_serial_host_tx(void (*fn)(uint8_t, void*), void* ctx) {
    rs232_set_host_tx(&rsdev_, fn, ctx);
  }

  // The light gun (Magnum Phaser / Trojan — light-gun-device.md). Its LPEN
  // strobe drives the CRTC light-pen latch; the aim is in CRTC beam space
  // (scanline + active char column), converted from the host mouse by the
  // bridge. type 0 unplugs it; plugged, it carries a wake contract (ticks with
  // the CRTC) and a Fast batch contract (char-by-char advance), so it no longer
  // degrades the tier.
  const Device* light_gun() const { return &lgdev_; }
  void set_light_gun(int type, uint16_t aim_line, uint16_t aim_col,
                     bool pressed) {
    light_gun_set_type(&lgdev_, type);
    light_gun_set_aim(&lgdev_, aim_line, aim_col);
    light_gun_set_trigger(&lgdev_, pressed);
  }

  // Symbiface II (symbiface-device.md): IDE images are caller-owned mutable
  // buffers; the RTC clock and mouse packets are host-fed.
  const Device* symbiface() const { return &sfdev_; }
  void set_symbiface(bool plugged) { sf2_set_plugged(&sfdev_, plugged); }
  // pointer written through a cast or passed to a non-const callee.
  // NOLINTNEXTLINE(readability-non-const-parameter)
  void symbiface_attach_ide(int drive, uint8_t* img, size_t len) {
    sf2_ide_attach(&sfdev_, drive, img, len);
  }
  void symbiface_detach_ide(int drive) { sf2_ide_detach(&sfdev_, drive); }
  bool symbiface_dirty() const { return sf2_media_dirty(&sfdev_) != 0; }
  void symbiface_mark_clean() { sf2_media_mark_clean(&sfdev_); }
  void symbiface_rtc_time(const uint8_t regs10[10]) {
    sf2_rtc_set_time(&sfdev_, regs10);
  }
  void symbiface_mouse_packet(uint8_t pkt) {
    sf2_mouse_push_packet(&sfdev_, pkt);
  }
  Board* board() { return &board_; }

 private:
  // run_frame's per-master-cycle work, split into named steps (each inlines
  // at -O2). They read/write the machine's live state directly.
  bool tape_motor_on() const;  // the relay, off the PPI's latch too
  void capture_tape_output();  // sample the cassette wires at the audio rate
  void feed_tape_line_in();    // clock one queued live line-in level in
  void service_taps(
      const Bus& committed);  // fire firmware-vector taps this cycle
  PsgTrace* trace_ = nullptr;
  void accumulate_audio();  // one PSG sample + analog DACs + stereo emit
  void accumulate_audio_bulk(uint32_t k);  // k level-stable steps at once —
                                           // same arithmetic, boundary-exact
  // What accumulate_audio_bulk() needs only while the mix is not the default.
  // Kept out of it, as it runs up to a million times a second: inlined there,
  // psg_mix()'s divisions are worked out for the default mix too, 2% of the
  // Fast tier's instructions.
#ifdef _MSC_VER
  __declspec(noinline)
#else
  __attribute__((noinline))
#endif
  PsgSides mixed_sides() const;
#ifdef _MSC_VER
  __declspec(noinline)
#else
  __attribute__((noinline))
#endif
  void step_audio_mix();
  long analog_dac_level() const;  // the Digiblaster and the AmDrum
  // The master-cycle tick with every device called by hardcoded direct name
  // instead of the fn-pointer array dispatch — models a fixed "soldered" board
  // and lets the compiler inline each tick. The Soldered tier's tick. Mirrors
  // board_tick() exactly (same order + two-phase commit) so it is OBSERVATION-
  // identical — differential_harness_test.cpp proves it.
  void tick_soldered();

  // Shadow of the keyboard matrix (the PSG holds the live copy): lets key()
  // do per-bit updates without read-back. 0xFF = no keys pressed.
  uint8_t shadow_[16] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                         0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

  std::vector<uint8_t> gmem_, cmem_, pmem_, smem_, mmem_, vmem_, zmem_, fmem_,
      prmem_, prtmem_, admem_, mfmem_, axmem_, swmem_, sfmem_, m4mem_, asmem_,
      tmem_, rsmem_, plmem_, lgmem_;
  void resize_expansion();

  std::vector<uint8_t> xmem_;        // expansion RAM above the base 64K
  size_t want_expansion_ = 0x10000;  // requested expansion (default: 128K CPC)
  bool silicon_ = false;             // Silicon Disc fitted (needs banks 4-7)
  // Writable-flux DSK overlay (Stage 2): synthesized from the SCP at insert and
  // owned here, it is the FDC's mutable `image`; the caller's SCP stays the
  // pristine source. Empty when drive A holds a DSK or a read-only flux dump.
  std::vector<uint8_t> flux_dsk_[2];
  Device gdev_{}, cdev_{}, pdev_{}, sdev_{}, mdev_{}, vdev_{}, zdev_{}, fdev_{},
      prdev_{}, tdev_{}, prtdev_{}, addev_{}, mfdev_{}, axdev_{}, swdev_{},
      sfdev_{}, m4dev_{}, adev_{}, rsdev_{}, pldev_{}, lgdev_{};
  Board board_{};
  bool built_ = false;
  // Set when KONCPC_ACTIVE manually pins the active-device count. It disables
  // both automatic dormancy (recompose_active) and the soldered fast path,
  // since an arbitrary manual prefix may drop a non-inert device.
  bool active_override_ = false;

  // --- Wake tier ----------------------------------------------------------
  // One master cycle under clock-wake scheduling: same devices, same two-phase
  // commit as board_tick/tick_soldered, but each chip is dispatched only on the
  // cycles its wake contract allows, and a sleeping chip's owned bus lines are
  // held from the committed bus (the board-level generalization of the Z80's
  // internal drive-and-hold). See the contract table at the definition.
  //
  // wake_slot<P> is the ONE schedule definition, specialized on the visible
  // clk.phase P so the static parts (Z80 clock slots, fetch slots, video
  // consume slots, the GA's synthesized phase) constant-fold. tick_wake() is
  // the phase-generic entry (a 16-way switch); run_frame's µs-chunk fast path
  // calls the slots directly in sequence.
  // `cur` is the committed bus this cycle reads; `next` is rest-initialized
  // and driven here, committed by the CALLER (tick_wake copies it into
  // board_.bus; run_wake_us ping-pongs two locals and writes back once).
  template <int P>
  void wake_slot(const Bus& cur, Bus& next);
  void tick_wake();
  // One µs (16 slots) of the chunked fast path, with the per-slot frame-exit
  // check. Returns the number of master cycles executed (16, or fewer when the
  // frame completed mid-chunk).
  int run_wake_us(VideoRegs& vr, uint32_t target, bool& vsync_seen);
  uint32_t wake_mask_ = 0x3FF;  // bit n = device n uses its predicate (else it
                                // stays awake every cycle) — the bisect hook
  bool wake_valid_ = false;     // active set is the canonical core (recompose)
  // Transient scheduler shadows — wake-predicate state, NOT machine state.
  // wk_force_ wakes everything for one cycle; run_frame sets it each frame
  // start so host-side mutations between frames (pokes, key rows, snapshot
  // loads, deck buttons) can never be missed by a stale shadow.
  bool wk_force_ = true;
  uint16_t wk_addr_ = 0;    // previous committed cpu.addr
  uint8_t wk_flags_ = 0;    // previous committed cpu control-line pack
  bool wk_motor_ = false;   // previous committed tape.motor
  uint16_t wk_ay_ = 0;      // previous committed AY control pack (bdir/bc1/row)
  uint8_t wk_ay_da_ = 0;    // previous committed ay.da
  bool wk_z80_ran_ = true;  // Z80 ran last cycle (cpu lines may have moved;
                            // starts true so the first cycle checks)
  bool wk_crtc_woke_ = false;  // CRTC ran last cycle (vid.* may have changed)
  // Two flags per pipeline device: *_woke_ arms the one-cycle publish rewake
  // and records only the CAUSED wake (arming it from the wake itself would
  // feed the predicate back and hold the device awake forever); *_ran_ records
  // any run last cycle and gates the input compares (outputs visible now can
  // only differ if the driver actually ran).
  bool wk_ppi_woke_ = false;   // PPI had a caused wake last cycle → publish
  bool wk_psg_woke_ = false;   // PSG had a caused wake last cycle → publish
  bool wk_ppi_ran_ = false;    // PPI ran last cycle (ay/tape outputs may move)
  bool wk_psg_ran_ = false;    // PSG ran last cycle (ay.da may move)
  bool wk_mem_woke_ = false;   // MEM ran during a write strobe → keep it awake
                               // (its one-tick write latch commits under the
                               // NEXT cycle's /RAMDIS)
  bool wk_tape_woke_ = false;  // deck ran last cycle (rdata may have changed)
  bool wk_tape_live_ = false;  // frame-start cache: PLAY pressed or line-in
  bool wk_probe_on_ = false;   // frame-start cache: probe armed (taps/bps)
  bool wk_asic_on_ = false;    // frame-start cache: ASIC plugged (model 3)
  // Expansions a tick on a moved line is enough for (tick_expansions).
  static constexpr uint8_t kExpAmdrum = 0x01;
  static constexpr uint8_t kExpMf2 = 0x02;
  static constexpr uint8_t kExpAmx = 0x04;
  static constexpr uint8_t kExpSmartwatch = 0x08;
  static constexpr uint8_t kExpSymbiface = 0x10;
  uint8_t wk_exp_on_ = 0;      // the plugged ones, as of recompose_active()
  uint8_t wk_row_ext_ = 0xFF;  // last committed ay.row_ext
  uint8_t exp_bit(const void* self) const;
  void tick_expansions(const Bus& in, Bus& out);
  // Paged in, or armed by STOP and waiting for the NMI fetch.
  bool mf2_paged_in() const;
  bool wk_prt_ran_ = false;    // an I/O write last cycle: show its end
  uint64_t wk_prt_skip_ = 0;   // printer cycles skipped since its last tick
  uint64_t wk_ga_skip_ = 0;    // GA cycles synthesized since its last tick
  bool wk_fdc_quiet_ = false;  // fdc_quiet() as of its last tick / frame start
  uint64_t wk_fdc_skip_ = 0;   // FDC cycles skipped since its last tick
  // RS232 + HP7470 plotter wake contract (the bit-serial pair). No skip
  // counter: neither UART runs a free-running per-cycle counter while quiet
  // (tx/rx timers reset on byte start; the plotter's input drain only runs
  // while in_count > 0), so a quiet-skip is byte-identical with no advance()
  // catch-up.
  bool wk_serial_on_ = false;  // rs232/plotter plugged this frame (contract on)
  bool wk_serial_quiet_ = true;  // rs232_quiet && plotter_quiet as of last tick
  bool wk_serial_io_prev_ = false;  // serial I/O ran last cycle → self-rewake
                                    // so the DART/PIT see the select strobe
                                    // drop and reset their access edge (else
                                    // only the first OUT of a burst registers).
  bool wk_light_gun_on_ = false;  // light gun plugged this frame (contract on)

  // Number of devices tick_soldered() calls by name. The Soldered tier is
  // valid only when the board's device set matches this (see
  // soldered_available()). build() always adds exactly this many.
  static constexpr int kSolderedDevices = 21;
  RunTier tier_ = RunTier::Wake;  // frame-boundary swap only

  // --- Fast tier: instruction-granularity catch-up scheduling over the batch
  // seams (z80_batch_step + Z80BatchIO). run_frame enters it mid-frame at the
  // first clean point (Z80 boundary + committed phase 0) and it covers the
  // frame's remainder; exit re-materializes a per-cycle-resumable machine. All
  // fs_* time is relative to the entry (fs_t0_); frame-quiet gates (no PLAY or
  // tape capture while the motor is on, no line-in, latched probe, cycle hook
  // or DMA, ...: see run_frame()) are checked per frame. ---
  bool fast_valid_ = false;  // every plugged device has a contract (recompose)
  uint64_t fs_t0_ = 0;       // z80 tstates at entry (≡ 0 mod 4 on the grid)
  uint64_t fs_chars_ = 0;    // eager CRTC+GA position (µs since entry)
  uint64_t fs_char_limit_ = 0;  // the batch stops here if no VSYNC cut it
  uint64_t fs_cells_ = 0;       // lazy renderer position
  // Audio rides two counters with the ACCUMULATE trailing the STEP by up to
  // one: chan_level changes only at sound steps, so unit k's accumulate is
  // valid anywhere between step k and step k+1 — deferring it until just
  // before step k+1 (or the exit check) means a frame cut can leave it for
  // the resumed per-cycle loop instead of double-counting it at the seam.
  uint64_t fs_audio_steps_ = 0;
  uint64_t fs_audio_accs_ = 0;
  uint64_t fs_fdc_done_ = 0;    // FDC master-cycle cursor (rel)
  uint64_t fs_prt_done_ = 0;    // printer master-cycle cursor (rel)
  bool fs_cut_ = false;         // the frame-completing VSYNC rise was advanced
  bool fs_asic_on_ = false;     // entry cache: the ASIC is plugged (Plus)
  bool fs_bail_ = false;        // leave the frame to the per-cycle loop
  bool fs_tape_waits_ = false;  // entry cache: the motor would start the deck
                                // (PLAY is down) or the line-out capture
  uint64_t fs_tape_from_ = 0;   // the deck's first cycle with the motor on
                                // (rel; 0 = it never came on in this batch)
  bool fs_lpen_on_ = false;  // entry cache: light gun plugged (Fast char loop)
  bool fs_lpen_pending_ = false;  // the deferred LPEN latch (fire at char K →
                                  // latch char K+1). fs_advance_chars runs in
                                  // incremental chunks within a frame, so this
                                  // must persist across calls — a local would
                                  // drop a fire on a chunk's final char.
  uint32_t fs_target_ = 0;        // video frames target this run
  uint32_t fast_frames_run_ = 0;  // frames the batch driver completed (an
                                  // engagement signal: tests + the tier UI)
  bool fs_mode_due_ = false;      // the GA has a mode latch still to come
  uint32_t fs_frames_seen_ = 0;   // frames at entry + eager-counted rises
  // Views [fs_cells_, fs_chars_) live at [fs_pend_head_, fs_pend_tail_) of a
  // flat per-frame buffer (indices reset at frame entry; capacity grown, never
  // shrunk). The F8 profile showed vector resize() zero-init and erase-front
  // memmove both measurably hot — a consumed-prefix cursor costs neither.
  std::unique_ptr<CrtcCharView[]> fs_pend_buf_;
  size_t fs_pend_cap_ = 0;
  size_t fs_pend_head_ = 0;
  size_t fs_pend_tail_ = 0;
  uint8_t fs_vpages_ = 0;  // 16K pages the chain fetched this frame (bit/page)
  uint64_t fs_ahead_ = 0;  // fs_vpages_ has the pages of all chars before this
  const uint8_t* fs_vram_ = nullptr;
  // IRQ horizon (F8): boundaries at rel T-state <= fs_irq_tmax_ may reuse
  // fs_irq_cache_ instead of advancing the chain and re-polling — the CRTC
  // guarantees no INT-path event before the horizon char (crtc.h). Invalidated
  // (tmax = 0) by any applied I/O write, an INT acknowledge, and the HALT
  // wait path — the three places the line can move off-schedule.
  uint64_t fs_irq_tmax_ = 0;
  int fs_irq_cache_ = 0;

  static uint64_t fs_visible(uint64_t tstate) {  // chars visible at a boundary
    return tstate == 0 ? 0 : ((tstate - 1) / 4) + 1;
  }
  bool fs_fetches_exec_bp(uint16_t pc) const;
  void fs_advance_chars(uint64_t target);
  void fs_look_ahead(uint64_t target);
  void fs_render_below(uint64_t target);
  void fs_audio_steps(uint64_t steps);
  bool fs_irq() const;
  void fs_fdc_to(uint64_t rel_master);
  uint8_t fs_expansion_io(uint16_t port, uint8_t data, bool write);
  uint8_t fs_row_ext(uint8_t kbd_row) const;
  uint8_t fs_smartwatch_read(uint16_t addr, uint8_t rom_byte) const;
  void fs_io_write_event(uint16_t port, uint8_t val, uint64_t rel_t1);
  uint8_t fs_io_read_event(uint16_t port, uint64_t rel_sample);
  // Z80BatchIO trampolines (ctx = this).
  static uint8_t fsb_mem_read(void* ctx, uint16_t addr, uint64_t now);
  static int fsb_defer_write(void* ctx, uint16_t addr, uint8_t val);
  static void fsb_mem_write(void* ctx, uint16_t addr, uint8_t val,
                            uint64_t now);
  static uint8_t fsb_io_read(void* ctx, uint16_t port, uint64_t now);
  static void fsb_io_write(void* ctx, uint16_t port, uint8_t val, uint64_t now);
  static uint8_t fsb_int_ack(void* ctx, uint64_t now);
  // Run the frame's remainder under the Fast tier from a clean entry point.
  // Returns false when the board must finish the frame, including a
  // handover before a DMA enable.
  bool run_frame_fast(VideoRegs& vr, uint32_t target, long budget);

  struct Tap {
    uint16_t addr;
    TapFn fn;
    void* ctx;
  };
  Tap taps_[4] = {};
  int tap_count_ = 0;
  // Edge state for the cheap console-tap path: taps fire on the rising edge of
  // the M1 opcode-fetch strobe, checked directly on the committed bus instead
  // of arming the per-cycle debug probe (see service_taps).
  bool tap_prev_fetch_ = false;

  bool out_capture_ = false;
  bool out_src_rdata_ = true;
  bool digiblaster_ = false;  // mix the printer latch as a DAC
  bool amdrum_on_ = false;    // frame-start cache of the AmDrum plug state —
                              // spares accumulate_audio a 1 MHz-rate peek on
                              // the common unplugged machine (all tiers)
  long out_acc_ = 0;
  std::vector<uint8_t> out_q_;  // this frame's outbound wire samples

  std::vector<uint8_t> line_q_;  // rate-clocked line-in levels (FIFO)
  size_t line_q_pos_ = 0;
  long line_acc_ = 0;
  int line_rate_ = 44100;

  std::vector<int16_t> audio_;
  long au_phase_ = 0;  // 0..kPsgHz-1: how far into the sample being built
  PsgOutput au_left_, au_right_;
  static constexpr int kMixStepSamples = 16;
  PsgMix au_mix_, au_mix_wanted_;  // in use, and set by the host
  int au_mix_wait_ = 0;            // samples since au_mix_ last moved
  AudioOverlay* overlay_ = nullptr;

  CycleHook cycle_hook_ = nullptr;  // per-cycle input-replay seam
  void* cycle_hook_ctx_ = nullptr;
  InstrHook instr_hook_ = nullptr;  // per-instruction debug-trace seam
  void* instr_hook_ctx_ = nullptr;
  M4Service m4_service_ = nullptr;  // coprocessor service (host answers M4)
  void* m4_service_ctx_ = nullptr;
  const uint8_t* m4_waiting_ = nullptr;  // the mailbox line, cached
  uint64_t instr_hook_last_ = 0;  // last-seen instr_count (per-cycle edge)
};

}  // namespace subcycle

#endif /* KONCPC_SUBCYCLE_MACHINE_H */
