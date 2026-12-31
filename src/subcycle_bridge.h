/* subcycle_bridge.h — the sub-cycle engine inside the konCePCja app
 * (Milestone B seam, step 2).
 *
 * The Z80 thread calls subcycle_bridge_frame(): one whole 50 Hz frame of
 * the src/subcycle machine, blitted into the app's back_surface and
 * returning the frame's audio for the SDL push path. Keyboard rows come
 * from the app's published matrix, so every input path (SDL, autotype,
 * IPC, session replay) drives the core unchanged. This is the
 * only engine: the host view structs (t_z80regs, t_CRTC, ...) are
 * dumb buffers the bridge publishes Device truth into. */
#ifndef KONCPC_SUBCYCLE_BRIDGE_H
#define KONCPC_SUBCYCLE_BRIDGE_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "host_surface.h"
#include "hw/z80.h"

/* Build the machine from the app's configuration (CPC.rom_path + model ROM,
 * amsdos.rom, CPC.driveA.file when set). Returns false if the system ROM
 * cannot be loaded — fatal: there is no other engine. `power_on_ram`, when
 * given, is the host's power-on RAM image (system.ram_fill, `power_on_ram_len`
 * bytes from physical address 0); the machine's RAM starts as it instead of
 * zeros. Only a start (power-on, machine rebuild) loads it: a reset keeps
 * RAM. */
bool subcycle_bridge_start(const unsigned char* power_on_ram = nullptr,
                           size_t power_on_ram_len = 0);

/* True after a successful start (the Z80 thread's dispatch check). */
bool subcycle_bridge_active();

// Take (read + clear) the keyboard rows the sub-cycle firmware READ this frame,
// so the host relays them to its KeyboardManager as notify_scanned(), which
// BufferedUntilRead waits for.
uint16_t subcycle_bridge_scanned_key_rows();

// Take (read + clear) whether the PSG's envelope shape was written since the
// last call. Frame runner only; for the YM recorder.
bool subcycle_bridge_take_env_shape_written();

/* The status bar's drive LEDs: true for a drive while the FDC is running a
 * read, write, scan or format command on it, from the command until its result
 * bytes are read. Seeks and a spinning motor alone do not count. Both false
 * when the bridge is inactive. */
void subcycle_bridge_disk_leds(bool& drive_a, bool& drive_b);

/* Cold-boot the machine (media persists — it is wiring). */
void subcycle_bridge_reset();

void subcycle_bridge_stop();

#ifdef KONCPC_ULTRA
// With the machine held, before a replay or recording can issue any steps.
void subcycle_bridge_disconnect_ultra();
#endif

/* Main thread, once a frame: points CPC.driveA/B.file at the file a disc that
 * is still in its drive was saved to, when that is another than it had. The
 * save itself may happen on the frame runner, which must not write a string
 * the UI is reading. subcycle_bridge_stop() does it too. */
void subcycle_bridge_apply_disc_renames();

/* Exit: write each disc's unsaved writes back to the file it came from, as an
 * eject does (to a file beside it where disc_save.h says so), and the
 * Symbiface IDE images' writes back to theirs. The frame
 * runner must be gone or between frames. With the engine inactive (a rebuild
 * failed) only what the old machine could not save is left to write. */
void subcycle_bridge_write_back_discs();

/* Whether a Symbiface IDE image has writes not yet in its file, as of the last
 * subcycle_bridge_debug_sync(): the host copy of the board's flag, which any
 * thread may read (the quit dialog does, beside driveAltered()). */
bool subcycle_bridge_ide_altered();

/* Machine held: fits the Symbiface IDE images g_symbiface names now (the
 * board was switched on after the machine was built). A drive that has its
 * image already keeps it. False: `failed` names an image that was not fitted.
 */
bool subcycle_bridge_attach_ide(std::string& failed);

/* Run one emulated frame: rows[16] is the published keyboard matrix (bit
 * clear = pressed); dst receives the picture (scaled blit, may be null);
 * limit paces it to real time (or to the pace subcycle_bridge_set_speed()
 * chose) with drift correction: this call only works out
 * when the frame is due, and subcycle_bridge_pace() waits for that. Returns
 * the frame's interleaved stereo s16 44 100 Hz samples. */
const std::vector<int16_t>& subcycle_bridge_frame(const uint8_t rows[16],
                                                  HostSurface* dst, bool limit);

/* Whether the last frame ran to its end: false when a breakpoint cut it short
 * and its picture is half this frame's, half the last one's. */
bool subcycle_bridge_frame_whole();

/* Wait until the last frame is due (at once after an unpaced one). Separate
 * from the frame so that its picture and sound are handed over first instead
 * of sitting out the wait. Frame runner only. */
void subcycle_bridge_pace();

/* The pacer's report on the last subcycle_bridge_frame() call. Late: the frame
 * finished more than a fiftieth of a second after its deadline, so the
 * emulation cannot keep up with its pace (false when unpaced, and after the pacer
 * resyncs from a pause or a stall longer than 250 ms; see FramePacer). Drives
 * auto frameskip. */
bool subcycle_bridge_frame_was_late();

/* Whether the last subcycle_bridge_frame() call was paced (true
 * before the first). Any thread: a socket thread reads it to judge what a
 * pause of the machine costs it. */
bool subcycle_bridge_paced();

/* The pace of the paced frames, as [system] speed gives it: 4 is real time, 8
 * twice as fast, 2 half. Only the wait between frames changes, never what a
 * frame computes. In effect from the next frame that ends, and kept across a
 * rebuild of the machine. Any thread. */
void subcycle_bridge_set_speed(unsigned speed);
unsigned subcycle_bridge_speed();

/* The frame runner found the machine in an announced stop: the pacer does not
 * make up the time (FramePacer::stopped()). Frame runner only, like the frame
 * itself. */
void subcycle_bridge_pacing_stopped();

/* Performance-counter ticks the pacer has slept since the last call, then
 * resets the count (the DevTools sleep-time stat). */
uint64_t subcycle_bridge_take_sleep_ticks();

/* Re-blit the CURRENT framebuffer without running a frame (IPC "repaint"). */
void subcycle_bridge_repaint(HostSurface* dst);

/* Around a save the user asked for, under a lease: _begins once the bytes are
 * copied out, so that the disc no longer counts as unsaved (a write made while
 * the file is written does again) - true when it did; _failed when the file
 * was not written. The disc's own file still gets the writes when the disc
 * leaves the drive. */
bool subcycle_bridge_disc_save_begins(uint8_t unit);
void subcycle_bridge_disc_save_failed(uint8_t unit);

/* Media hot-swap. Thread-safe: callable from the main/UI thread
 * while the emulation runs — the swap is deferred and applied by the Z80
 * thread at the next frame boundary (the FDC's media is live wiring; it must
 * not change mid-tick). `flux` selects SCP interpretation; bytes are moved
 * into the bridge, which keeps them alive for the machine. `path` is the file
 * the bytes came from: the disc's unsaved writes are written back there when
 * it leaves the drive (empty: to the folder screenshots go to). When `path` is
 * an archive, `archive_entry` names the entry the bytes are: the archive is
 * never written, the writes go to a DSK named after the entry beside it. The
 * rules are in disc_save.h; a disc no file takes is kept in memory and tried
 * again. Each drive and the deck hold one queued swap of their own.
 * `saves_seen` is subcycle_bridge_disc_saves() from before the bytes were
 * read: a disc saved since may have been this file, which is then read again
 * when the swap is applied. `as_read` is disc_file_stamp(path) from before the
 * bytes were read (null: taken now). No-ops when the engine is inactive. */
struct DiscFileStamp;  // disc_save.h
uint64_t subcycle_bridge_disc_saves();
void subcycle_bridge_insert_media(std::vector<uint8_t> bytes, bool flux,
                                  uint8_t unit = 0, std::string path = {},
                                  std::string archive_entry = {},
                                  uint64_t saves_seen = UINT64_MAX,
                                  const DiscFileStamp* as_read = nullptr);
void subcycle_bridge_eject_media(uint8_t unit = 0);
// Apply a queued insert/eject now. Safe only while the Z80 thread is
// idle (hold CpcPauseLease). IPC disk eject uses this so the next
// command cannot pull the disc back from a still-mounted FDC.
void subcycle_bridge_apply_pending_media();
// Where the unsaved writes of the disc that last left drive `unit` went, when
// that is not the disc's own file. Read it under the lease of the eject.
struct DiscWritesWent {
  std::string saved_as;  // absolute; empty: its own file, or nothing to save
  bool unsaved = false;  // nowhere yet: kept in memory and tried again
};
DiscWritesWent subcycle_bridge_disc_writes_went(uint8_t unit);
// Drive `unit`'s disc was written to `path`. When that is the disc's own file,
// later writes still go back there. `adopt` (Save As): a disc that had no file
// gets this one; otherwise `path` is a copy no later write touches.
void subcycle_bridge_disc_saved_as(uint8_t unit, const std::string& path,
                                   bool adopt);

// Disc Tools / IPC disk family: the FDC medium is authoritative; driveA/driveB
// are a host tooling view. Pull copies the live sector image into the view;
// push serializes the view back onto the FDC (and marks dirty). Pull first
// applies any queued insert/eject, so it reads the disc the user last
// loaded even while the machine is paused. Both require
// the Z80 thread idle (hold CpcPauseLease). No-op / false when the bridge
// is inactive or the unit has no writable sector image (empty / read-only
// flux).
bool subcycle_bridge_pull_drive_view(uint8_t unit = 0);
bool subcycle_bridge_push_drive_view(uint8_t unit = 0);
// After a failed push: restore the host tooling view from the live FDC
// (authoritative) or, if pull cannot, from `snapshot` taken before the
// mutation. Empty snapshot + failed pull ejects the host view so a later
// `disk ls` cannot show the rejected edit.
void subcycle_bridge_rollback_host_view(uint8_t unit,
                                        const std::vector<uint8_t>& snapshot);

/* Fit or remove an expansion ROM in `slot` (0-31). `rom16k` is a caller-owned
 * 16K image, or nullptr to empty the slot — an empty slot reads as BASIC, the
 * same as no board fitted. Call this whenever the host's memmap_ROM changes
 * (the ROMs dialog, IPC `rom load`/`rom unload`); writing memmap_ROM alone
 * leaves the CPC unable to see the ROM. */
void subcycle_bridge_attach_rom_slot(int slot, const uint8_t* rom16k);

/* Re-attach the current cartridge image to the board. emulator_init() reloads
 * the cartridge on a Plus, which frees the old image — the board holds that
 * pointer raw (attach_cartridge does not copy), so it must be told about the
 * new one or it keeps reading released memory. */
void subcycle_bridge_attach_cartridge();

/* Tests: the preferences directory the PicoGX save falls back to (instead of
 * SDL_GetPrefPath); empty restores SDL's. */
void subcycle_bridge_set_picogx_pref_dir_for_test(const std::string& dir);

/* The Multiface II STOP button (deferred to the frame boundary). */
void subcycle_bridge_mf2_stop();

/* Cassette hot-insert (drive-A pattern: queued, applied at frame boundary). */
void subcycle_bridge_insert_tape(std::vector<uint8_t> bytes);

/* Cassette eject (queued like the insert; the deck is live wiring). */
void subcycle_bridge_eject_tape();

/* Deferred tape block-seek: the tape UI (render thread) requests a jump to the
 * Nth CDT block; the Z80 thread applies it at the next frame boundary (the deck
 * is live wiring). The deck walks its own cdt to the ordinal —
 * layout-independent. */
void subcycle_bridge_request_tape_seek(uint32_t block_ordinal);

/* --- Debug view sync ---
 * The host `z80` struct is a dumb VIEW BUFFER: the bridge mirrors the
 * machine's pin-level truth into it each frame, so every debug surface
 * (IPC, DevTools, telnet status) reads Device truth, and the breakpoint/
 * watchpoint editing lists mirror INTO the bus probe. */

namespace subcycle {
class Machine;
}
/* The live machine, or null when the engine is inactive. */
subcycle::Machine* subcycle_bridge_machine();
/* The machine's canonical frame: RGB24, subcycle::kFbWidth x kFbHeight, stride
 * kFbWidth * 3, every row of the monitor window (FB_INFO describes it). Null
 * when the engine is inactive. The frame runner writes it during each frame
 * and a rebuild reallocates it: read it only where no frame runs, which off
 * the runner means through kcpc_host_frame_copy(). */
const uint8_t* subcycle_bridge_framebuffer();

/* The live FDC Device (drive media truth for Save-As), or null when the engine
 * is inactive. A lean handle so flux_save.cpp need not pull in machine.h. */
struct Device;
const Device* subcycle_bridge_fdc();

/* The Silicon Disc the CPC sees (beads-mtfy): the board's banks 4-7 while
 * the machine has one fitted, else g_silicon_disc.data, which the next build
 * loads. Copies SILICON_DISC_SIZE bytes out, or in (copy_in(nullptr)
 * clears); copy_in fills g_silicon_disc.data too, so a rebuild keeps it.
 * g_silicon_disc.data must be allocated. The caller holds the machine still
 * and alone (CpcPauseLease::change_alone): the CPU writes the board's copy. */
void subcycle_bridge_silicon_disc_copy_out(uint8_t* dst);
void subcycle_bridge_silicon_disc_copy_in(const uint8_t* src);

/* A session replay runs on the Silicon Disc contents it was recorded with.
 * set_aside() copies the user's before they are loaded; put_back() gives them
 * back when the replay is over, and does nothing when none are set aside.
 * subcycle_bridge_keep_silicon_disc() puts them back too, so the replay's
 * never reach the file; copy_in() makes new contents the user's. The caller
 * holds the machine still, or is the frame runner between two frames. */
void subcycle_bridge_silicon_disc_set_aside();
void subcycle_bridge_silicon_disc_put_back();

/* Fits the Silicon Disc on the running board, or takes it out (beads-t9vs),
 * and sets g_silicon_disc.enabled to match. Fitted, the board's banks 4-7
 * get g_silicon_disc.data (allocated here); taken out, the board's copy goes
 * back to it first, as the battery keeps it. The caller holds the machine
 * still and alone (CpcPauseLease::change_alone): the CPU banks that RAM. */
void subcycle_bridge_silicon_disc_fit(bool on);
/* The battery: a fitted Silicon Disc's contents, to the file they are kept in
 * (silicon_disc_keep_in()). Taking the disc out and subcycle_bridge_stop() do
 * it too; an exit calls it once the frame runner is gone. */
void subcycle_bridge_keep_silicon_disc();

// --- Run-tier policy ------------------------------------------------------
// Auto = RunTier::Fast, dropping to Wake for as long as a watchpoint or IO
// breakpoint is set (they match accesses inside instructions — the per-cycle
// tiers own pin-level observability), returning to Fast when the last one
// clears. Breakpoints keep Fast: its batch hands over before a breakpoint's
// opcode fetch, and the per-cycle remainder latches the hit where a per-cycle
// frame would. Applied at frame boundaries only. A KONCPC_TIER / KONCPC_WAKE
// environment variable pins the machine's tier and disables the policy
// entirely (benchmarks choose tiers by env).
enum class BridgeTierPolicy : std::uint8_t {
  Auto = 0,
  Fast = 1,
  Wake = 2,
  Soldered = 3,
  Faithful = 4,
};
void subcycle_bridge_set_tier_policy(BridgeTierPolicy policy);
BridgeTierPolicy subcycle_bridge_tier_policy();
// The policy's name as `[system] run_tier`, IPC `tier` and the startup
// manifest spell it: auto/fast/wake/soldered/faithful.
inline const char* subcycle_bridge_tier_policy_name(BridgeTierPolicy policy) {
  switch (policy) {
    case BridgeTierPolicy::Auto:
      return "auto";
    case BridgeTierPolicy::Fast:
      return "fast";
    case BridgeTierPolicy::Wake:
      return "wake";
    case BridgeTierPolicy::Soldered:
      return "soldered";
    case BridgeTierPolicy::Faithful:
      return "faithful";
  }
  return "auto";
}
// CPU trace: attach/detach the per-instruction record hook that feeds
// g_trace. Setting the hook also suppresses the µs-chunk elision
// so every retired instruction is captured under the per-cycle tiers.
void subcycle_bridge_set_instr_trace(bool on);
// Nonzero when an env var pins the tier (the policy UI should say so).
int subcycle_bridge_tier_env_pinned();
// The tier the machine resolved for the CURRENT frame, as a display name
// ("fast", "wake", ...), after policy, env, and composition degradation.
const char* subcycle_bridge_effective_tier_name();
// The same as a number: 0 fast, 1 wake, 2 soldered, 3 faithful (the order of
// the tier benchmark below and of the KCPC protocol's MACHINE_INFO).
int subcycle_bridge_effective_tier_index();
// The same, as the user-facing display label ("Performance", "Balanced",
// "Microscope", "Microscope, socketed chips"). IPC keeps the short tokens.
const char* subcycle_bridge_effective_tier_label();

// Async per-tier throughput benchmark (menu "up to X FPS"). request() arms
// it (idempotent while running; re-arms after completion for fresh numbers);
// the Z80 thread then runs ~12 ms slices of snapshot-wrapped frames per tier
// ahead of real frames until each tier has its sample. fps(tier 0..3 =
// fast/wake/soldered/faithful) returns -1 while unmeasured.
void subcycle_bridge_bench_request();
int subcycle_bridge_bench_fps(int tier);
// Tier index currently being sampled (0..3), or -1 when idle/done.
int subcycle_bridge_bench_running();
// Requested, but no sample taken yet: the machine is paused, or its CPU waits
// for an M4 download.
bool subcycle_bridge_bench_waiting();
// Tests: end it here, or it goes on in the next test's machine.
void subcycle_bridge_bench_drop_for_test();

/* Frame-boundary sync: breakpoint/watchpoint lists -> probe
 * comparators; machine registers -> the host view struct; a latched probe
 * hit -> the host's breakpoint/watchpoint flags + the IPC hit hook (latch
 * acked: the fetch edge is consumed, so resuming continues mid-instruction and
 * never re-trips). Returns nonzero when a hit was consumed (the caller maps
 * it to EC_BREAKPOINT). */
int subcycle_bridge_debug_sync();

// Mirror the breakpoint/watchpoint/IO lists into the probe (the
// editing model -> the firing truth) and refresh the tier policy's
// debug-engaged signal. debug_sync runs it after each frame; the emulation
// loop runs it again immediately before each frame so list edits made while
// paused at a hit take effect on the resumed frame.
void subcycle_bridge_sync_probe();

// Capture from a stopped machine or at the frame boundary. IPC owns its
// snapshot so formatting never touches the shared DevTools view.
struct asic_t;
void capture_asic_view(const Device* ad, asic_t& view);

// Refresh the DevTools mirror and its 16K register-page snapshot on demand.
void subcycle_bridge_refresh_asic_view();

/* Machine registers -> the host view struct only (used after stepping). */
void subcycle_bridge_sync_regs_view();

/* Chip state (CRTC, Gate Array incl. the ROM enables, PSG registers, FDC head
 * and motor) -> the host view structs. Runs every frame inside debug_sync;
 * call it after anything that moves a paused machine (step, snapshot load). */
void subcycle_bridge_sync_chip_views();

/* The host view struct -> machine (after IPC/DevTools write a register). Writes
 * only the fields that differ from what the view was last given, and never
 * drops or replays part of the instruction in flight: the edit waits for it to
 * finish, unless the machine is stopped on a breakpoint's opcode fetch -- that
 * instruction has not run, so it runs with the edit, or is dropped when PC
 * itself is edited. Hold a pause lease (Z80 idle) around the call. */
void subcycle_bridge_regs_to_machine();

/* One bit per register subcycle_bridge_write_regs() can set. The order is
 * that of the KCPC register block (kcpc_proto.h), whose REGS_SET mask is
 * passed straight through. */
enum : uint32_t {
  kSubcycleRegAF = 1U << 0,
  kSubcycleRegBC = 1U << 1,
  kSubcycleRegDE = 1U << 2,
  kSubcycleRegHL = 1U << 3,
  kSubcycleRegIX = 1U << 4,
  kSubcycleRegIY = 1U << 5,
  kSubcycleRegSP = 1U << 6,
  kSubcycleRegPC = 1U << 7,
  kSubcycleRegAFx = 1U << 8,
  kSubcycleRegBCx = 1U << 9,
  kSubcycleRegDEx = 1U << 10,
  kSubcycleRegHLx = 1U << 11,
  kSubcycleRegI = 1U << 12,
  kSubcycleRegR = 1U << 13,
  kSubcycleRegIFF1 = 1U << 14,
  kSubcycleRegIFF2 = 1U << 15,
  kSubcycleRegIM = 1U << 16,
  kSubcycleRegAll = (1U << 17) - 1,
};

/* Sets the registers `fields` selects to their `values`, by the rules of
 * subcycle_bridge_regs_to_machine() (which calls this with the fields that
 * were edited in the view): nothing of the instruction in flight is dropped
 * or replayed. On a machine stopped on a breakpoint, writing the PC that is
 * shown (the breakpoint's address) changes nothing; any other PC drops the
 * fetched instruction. A selected register ends up holding its value even
 * when the instruction that was finished first moved it, which a diff of the
 * view cannot promise. Hold a pause lease (Z80 idle) around the call. */
void subcycle_bridge_write_regs(const Z80Regs& values, uint32_t fields);

/* The registers as the debugger shows them: the machine's own, except that a
 * machine stopped on a breakpoint reports the breakpoint's address as PC (it
 * has fetched that opcode and not run it, so its own PC is one further).
 * Call with the machine not being clocked. */
Z80Regs subcycle_bridge_shown_regs();

/* The registers between two instructions, for a snapshot's header: any other
 * emulator starts the instruction at PC from its first byte. A machine parked
 * inside an instruction runs it to its end (as subcycle_bridge_write_regs()
 * does); one stopped on a breakpoint is not moved and reports that address.
 * Hold a pause lease (Z80 idle) around the call. */
Z80Regs subcycle_bridge_settled_regs();

/* A step that walks onto a breakpoint at `addr` (the machine stopped at the
 * instruction boundary before it): clock the machine through that opcode's
 * fetch and publish the stop the way a breakpoint stop through the probe is,
 * so the next run carries on with the instruction instead of fetching it
 * again and stopping at the breakpoint a second time (beads-w88g). False,
 * with the view synced, when the machine took an interrupt instead. Call
 * with the machine stopped, under the stop coordination lock. */
bool subcycle_bridge_park_on_fetch(uint16_t addr);

#endif /* KONCPC_SUBCYCLE_BRIDGE_H */
