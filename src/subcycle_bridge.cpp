/* subcycle_bridge.cpp — see subcycle_bridge.h. */

#include "subcycle_bridge.h"

#ifdef KONCPC_SDL
#include <SDL3/SDL.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <ios>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "amdrum.h"     // legacy g_amdrum: the UI toggles its enabled flag
#include "amx_mouse.h"  // legacy g_amx_mouse: SDL events fill its counters
#include "cartridge.h"  // cpr_image_bytes: the parsed image's size
#include "config_location.h"  // writable_dir_or
#include "crtc_types.h"    // crtc_type_to_fit: the setting or the model decides
#include "disc_save.h"     // where a disc's unsaved writes go
#include "drive_sounds.h"  // host audio overlay: motor hum / seek clicks
#include "flux_ingest.h"   // flux::to_scp: unified flux-container dispatcher
#include "frame_pacer.h"   // the 50 Hz deadline subcycle_bridge_frame paces to
#include "host_clock.h"    // pacing clock + sleep (SDL-free in the -H build)
#include "host_present.h"  // the canonical frame -> host surface conversion
#include "host_state.h"  // g_host_tape: the deck ordinal + the BITS scope ring
#include "host_surface.h"  // back_surface: SDL_Surface, or the SDL-free one
#include "hw/asic.h"
#include "hw/crtc.h"
#include "hw/device.h"  // Device (Save-As FDC handle)
#include "hw/fdc.h"
#include "hw/gate_array.h"
#include "hw/memory.h"
#include "hw/ppi.h"      // ppi_set_printer_ready: the /BUSY strap
#include "hw/printer.h"  // printer_drain_events -> the pfoPrinter capture
#include "hw/psg.h"
#include "hw_views.h"  // TAPE_LEVEL_HIGH/LOW for the mirrored scope level
#include "ipc_mru.h"   // ipc_mru_stage: a DSK written beside an archive
#include "kcpc/fb_publish.h"  // fb_publish_frame: the shared-memory ring
#include "koncepcja.h"
#include "koncepcja_ipc_server.h"  // pc= / mem= events armed on the probe
#include "log.h"
#include "m4board.h"  // legacy g_m4board: the deferred command executor
#include "picogx_save_path.h"  // <cart dir>/saves/<cart>.SAV
#include "serial_interface.h"  // g_serial_interface config → the serial pair
#include "silicon_disc.h"  // legacy g_silicon_disc: the battery buffer anchor
#include "slotshandler.h"  // dsk_load_bytes / dsk_to_bytes (host↔medium sync)
#include "smartwatch.h"  // legacy g_smartwatch: the UI toggles its enabled flag
#include "startup_manifest.h"  // startup_manifest_self_pid: the .SAV temp name
#include "symbiface.h"     // legacy g_symbiface: FIFO fill (SDL/IPC) + config
#include "tape_line_in.h"  // auto-route the tape data signal to its own stream
#include "trace.h"  // g_trace: per-instruction debug recorder (engine=1 seam)
#include "zip_archive.h"  // read_media_file: first media entry of a .zip slot

extern t_drive driveA;         // host sector view: UI reads its altered flag
extern t_drive driveB;         // ...and both drives' mechanics (drive_status)
extern t_FDC FDC;              // motor latch for the status surfaces
extern byte* memmap_ROM[256];  // host-loaded 16K expansion ROM images
#include "subcycle/machine.h"
#include "z80_view.h"  // legacy: the Wave-1 view struct + bench lists (transitional)

extern t_CPC CPC;
extern std::string chROMFile[4];  // per-model system ROM names (kon_cpc_ja.cpp)
extern std::unique_ptr<byte[]>
    pbCartridgeImage;                  // parsed CPR banks (cartridge.cpp)
extern std::vector<byte> pbTapeImage;  // the tape's blocks, header stripped
extern t_z80regs z80;  // host view buffers, filled by debug_sync
extern t_CRTC CRTC;
extern t_GateArray GateArray;
extern t_PSG PSG;
// legacy tape scope level (tape.cpp); engine=1 mirrors it

namespace {
// What a latched probe hit means. AGENTS.md: "enum class over int magic
// numbers ... must use enum class, not bare int with comment-documented
// constants." kFiltered/kBreak mirror the 0/1 the debug sync returns to the
// main loop as EC_FRAME_COMPLETE / EC_BREAKPOINT.
enum class ProbeDisposition { kNone, kFiltered, kBreak };
}  // namespace

namespace {
// Upper bound on filtered probe hits absorbed inside one host frame. A hot
// armed address can latch thousands of times per frame; past this we stop and
// let the next frame carry on, which is exactly the old behaviour and so can
// only be as slow as before, never slower.
constexpr int kMaxProbeContinues = 20000;

// What the frame runner tells the OS it computes of each 20 ms period while
// it is a pacing thread (host_pacing_thread). Wake computes ~5 ms, Faithful
// ~14 and Soldered ~17: a frame past it was measured neither demoted nor late
// (40 s of each), so this is a hint, not a limit.
constexpr uint32_t kPacingBusyUs = 10000;
}  // namespace

namespace {

// What is queued for a drive or for the tape deck.
enum class PendingMedia : std::uint8_t { kNone, kDisk, kFlux, kTape, kEject };

struct PendingSwap {
  PendingMedia kind = PendingMedia::kNone;
  std::vector<uint8_t> bytes;
  std::string path;         // the file `bytes` came from (-> media_path)
  std::string entry;        // its entry in that file (-> media_entry)
  DiscFileStamp stamp;      // that file as it was (-> media_stamp)
  uint64_t saves_seen = 0;  // g_disc_saves when `bytes` were read
  bool keeps_file = false;  // `path` must stay as it is (-> media_keeps_file)
};

// CPC.driveA/B.file is to follow the disc in the drive from one file to
// another. Loading or ejecting drops it: the slot is about the next disc then.
struct DiscRename {
  bool queued = false;
  std::string from, to;
};

// DiscToSave::unit of the Symbiface IDE master; the slave's follows it.
constexpr uint8_t kFirstIdeUnit = 2;

constexpr uint32_t kNoTapeSeek = ~uint32_t{0};

struct Bridge {
  subcycle::Machine machine;
  std::vector<uint8_t> fb;  // RGB24 native frame the machine renders into
  HostPresenter presenter;  // the frame -> host surface conversion's caches
  std::vector<uint8_t> rom, amsdos, media;  // machine wiring: must outlive it
  // The Silicon Disc's contents while a session replay runs on its own.
  std::vector<uint8_t> users_silicon;
  // A cartridge was fitted to a 6128+.
  bool plus_cart = false;
  std::vector<uint8_t>
      media_b;  // drive B DSK image (unit 1): also must outlive
  // The file each drive's medium was read from, and so where its writes go
  // back to. Not CPC.driveA/B.file: a load names the NEW file there before
  // the swap is applied (or fails), while the drive still holds the old disc.
  std::string media_path[2];
  // The entry of media_path the disc is, when that file is an archive
  // (empty for a plain image): where its writes go, see disc_save.h.
  std::string media_entry[2];
  // media_path as it was when the disc was read from it or last saved to it.
  DiscFileStamp media_stamp[2];
  // media_path must stay as it is: the drive holds a kept disc that could not
  // go back into that file without losing a part of it.
  bool media_keeps_file[2] = {};
  // The user saved the disc's writes under another name: nothing is unsaved,
  // but media_path does not have them yet and still gets them.
  bool media_owed[2] = {};
  // Discs that left the drives with writes no file would take: kept here and
  // tried again (save_kept_discs).
  std::vector<DiscToSave> kept_discs;
  int kept_retry_in = 0;              // frames until then
  DiscWritesWent writes_went[2];      // of the disc that left each drive last
  std::mutex rename_mutex;            // taken last, never around a call out
  DiscRename renames[2];              // subcycle_bridge_apply_disc_renames
  std::vector<uint8_t> mf2rom;        // Multiface II 8K ROM (optional)
  std::atomic<bool> mf2_stop{false};  // deferred STOP (UI -> Z80 thread)
  // Disposition of a probe hit already judged inside subcycle_bridge_frame's
  // continue loop, waiting for the debug sync to report it. -1 = none pending.
  // Each hit is judged exactly once: the predicates mutate (hit_count, the
  // published PC), so re-evaluating in the sync would corrupt pass counts.
  ProbeDisposition pending_hit_disposition = ProbeDisposition::kNone;
  // The hit that disposition belongs to. subcycle_bridge_debug_sync() runs
  // subcycle_bridge_sync_regs_view() BEFORE it reports the pending
  // disposition, and that sync rewrites z80.PC from the live machine — so the
  // halted identity process_probe_hit() published has to be re-applied
  // afterwards or the debugger reports the mid-fetch PC instead of the
  // breakpoint address.
  ProbeHit pending_hit{};
  // The registers the host view (z80.*) was last given, so an edit can tell
  // which fields the user actually changed (beads-3yl2). `parked_on_fetch`:
  // published.pc is a breakpoint's address, not the machine's PC -- the
  // machine stopped right after that opcode's M1 fetch, so the instruction
  // the debugger shows has not run yet.
  Z80Regs published{};
  bool parked_on_fetch = false;
  // A listed breakpoint/watchpoint stop is classified while the machine is
  // parked, then committed at debug_sync after register publication. The
  // resume epoch prevents an older staged stop from overtaking a later Run.
  bool pending_real_stop = false;
  uint64_t pending_stop_epoch = 0;
  uint64_t pending_stop_generation = 0;
  // Audio spliced across a frame that was interrupted by filtered probe hits.
  // run_frame() clears audio_ at entry, so each re-entry would otherwise throw
  // away the samples produced before the halt. Only used when a continuation
  // actually happens -- an uninterrupted frame still returns machine.audio()
  // directly and pays nothing.
  std::vector<int16_t> spliced_audio;
  // IPC pc= / mem= events (beads-uj1c): the addresses sync_probe armed for
  // them this frame, and the hits waiting for their commands to run. A hit is
  // judged inside a CpcStopCoordinationGuard, and a command takes pause
  // leases (the same mutex), so commands run only once the guard is gone --
  // see dispatch_event_hits(). Sized to the probe's own comparator counts.
  std::array<uint16_t, 32> event_exec{};
  int event_exec_count = 0;
  std::array<uint16_t, 16> event_watch{};
  int event_watch_count = 0;
  std::vector<ProbeHit> event_hits;
  // sync_probe mirrored the old-flavour z80.break_point into the probe.
  bool waitbreak_armed = false;
  std::vector<uint8_t> ide_img[2];  // Symbiface IDE images (owned)
  std::string ide_path[2];          // their files, for write-back
  DiscFileStamp ide_stamp[2];       // those files as the images know them
  // ide_img holds writes its file could not take: kept, also across a
  // rebuild, and tried again.
  bool ide_unsaved[2] = {};
  std::vector<uint8_t> m4rom;  // M4 Board 16K ROM (owned)
  bool m4_loaded = false;
  std::vector<uint8_t> serialrom;   // SI card serial BIOS 16K ROM (owned)
  std::vector<uint8_t> tape_media;  // cassette in the deck (owner)
  FramePacer pacer;                 // 50 Hz pacing (performance-counter ticks)
  uint64_t sleep_ticks = 0;         // pacer sleep since the last take
  bool frame_whole = false;         // the last frame ran to its end
  uint64_t frame_due = 0;           // the last frame's deadline; 0: no wait
  // Whether the frame runner is a pacing thread (host_pacing_thread), the
  // rule that decides it, and which thread was asked: a new runner thread
  // starts as an ordinary one.
  PacingThreadRule pacing_rule;
  bool pacing_thread = false;
  std::thread::id pacing_owner;
  bool active = false;

  // Tape host-side mirror (engine=1): each frame debug_sync mirrors the deck's
  // live wires back to the legacy tape UI/SFX, which the sub-cycle path
  // bypasses.
  bool prev_tape_running = false;  // motor&&play edge → drive_sounds_tape
  bool tape_lineout_auto =
      false;  // WE auto-armed line-out (don't fight IPC arm)
  bool tape_lineout_tried = false;  // since PLAY went down: once is enough
  // Deferred tape block-seek (UI thread requests, Z80 thread applies at the
  // frame boundary): the target block ordinal, or kNoTapeSeek.
  std::atomic<uint32_t> tape_seek_req{kNoTapeSeek};

  // Run-tier policy (subcycle_bridge.h): Auto follows debug_engaged, which
  // subcycle_bridge_debug_sync() refreshes each frame from the watchpoint /
  // IO-breakpoint lists it already walks for the probe.
  BridgeTierPolicy tier_policy = BridgeTierPolicy::Auto;
  bool tier_env_pinned = false;
  bool debug_engaged = false;

  // Async tier benchmark (Z80-thread-owned except the atomics).
  std::atomic<int> bench_want{0};  // UI arms; Z80 thread consumes
  std::atomic<int> bench_fps[4] = {{-1}, {-1}, {-1}, {-1}};  // fast..faithful
  int bench_tier = -1;    // -1 idle; else tier being sampled
  bool benching = false;  // inside a slice: nothing may reach the host
  int bench_frames = 0;
  double bench_secs = 0.0;
  std::vector<uint8_t> bench_snap;  // disposable-run state snapshot
  subcycle::Machine::LineInPos bench_line_in;
  // The PicoGX save is host memory, outside save_devices(): the bench keeps
  // its own copy, or a bench-slice write would reach the next real commit.
  std::vector<uint8_t> bench_pgx;
  // So are the discs, and what the FDC knows of them. In a slice these are
  // the discs' own buffers, and the drives work on copies.
  std::vector<uint8_t> bench_fdc;
  std::vector<uint8_t> bench_disc[2];

  // Hot-swap handoff (UI thread → Z80 thread): the FDC's media is live wiring
  // and must not change mid-tick, so swaps land here and the emulation thread
  // applies them at its next frame boundary, which never comes while paused:
  // each drive and the deck wait on their own, or a second load would drop
  // the first.
  std::mutex swap_mutex;  // guards the three below
  PendingSwap swap_disc[2];
  PendingSwap swap_tape;
  std::atomic<bool> swap_queued{false};  // any of them, without the lock
};
Bridge g_bridge;
// Counts the discs written to files (subcycle_bridge_disc_saves()).
std::atomic<uint64_t> g_disc_saves{0};
// The board's "IDE image written" flag as of the last frame boundary, for
// threads that must not read the board (subcycle_bridge_ide_altered()).
std::atomic<bool> g_ide_altered{false};
// Whether the last frame was paced, for threads off the runner
// (subcycle_bridge_paced()).
std::atomic<bool> g_paced{true};

// A breakpoint stop shows the halted instruction's address (probe spec §3),
// not the machine's PC, which is already past the opcode it just fetched.
void publish_halt_pc(Bridge& b, uint16_t addr) {
  z80.PC.w.l = addr;
  b.published.pc = addr;
  b.parked_on_fetch = true;
}

void sync_m4_command(Bridge& b);  // defined below; installed as the machine's
                                  // coprocessor service at build
const std::vector<int16_t> g_empty_audio;

std::vector<uint8_t> read_file(const std::string& path) {
  std::vector<uint8_t> bytes;
  if (!disc_read_file(path, bytes)) bytes.clear();  // half a file is none
  return bytes;
}

bool ends_with(const std::string& s, const char* suffix) {
  const size_t n = std::strlen(suffix);
  return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

// Lowercased 4-char extension (".dsk", ".scp", ...) of `path`, or "" if too
// short. Every media extension we route on is exactly 4 chars.
std::string lower_ext(const std::string& path) {
  if (path.size() < 4) return "";
  std::string e = path.substr(path.size() - 4);
  for (char& c : e)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return e;
}

// Is `ext` one of the flux containers the sub-cycle FDC plays (as SCP)?
bool is_flux_ext(const std::string& ext) {
  return ext == ".ipf" || ext == ".raw" || ext == ".scp" || ext == ".hfe" ||
         ext == ".a2r";
}

// Read a disk-media slot file's bytes. A .zip is read as the slot's media
// entry (the one file_load() takes for it) and `ext` is rewritten to the inner
// entry's extension so the flux/DSK dispatch sees the real container — the raw
// archive bytes would just fail insert_disk. `entry` is that entry's name,
// empty for a file that is no archive.
std::vector<uint8_t> read_media_file(const t_slot& slot, std::string& ext,
                                     std::string& entry) {
  const std::string& path = slot.file;
  entry.clear();
  ext = lower_ext(path);
  if (ext != ".zip") return read_file(path);

  zip::t_zip_info zi;
  zi.filename = path;
  zi.extensions = drive_extensions(slot.drive);
  if (zip::dir(&zi) != 0 || zi.filesOffsets.empty()) {
    LOG_ERROR("subcycle engine: no disk media inside " << path);
    return {};
  }
  const auto& [name, offset] =
      zi.filesOffsets[slot.zip_index % zi.filesOffsets.size()];
  zi.dwOffset = offset;
  FILE* f = nullptr;
  if (zip::extract(zi, &f) != 0 || f == nullptr) {
    LOG_ERROR("subcycle engine: cannot extract " << name << " from " << path);
    return {};
  }
  std::vector<uint8_t> out;
  uint8_t buf[65536];
  size_t n = 0;
  while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
    out.insert(out.end(), buf, buf + n);
  fclose(f);
  ext = lower_ext(name);
  entry = name;
  LOG_INFO("subcycle engine: " << path << " -> " << name << " (" << out.size()
                               << " bytes)");
  return out;
}

// Bridges the sub-cycle FDC's mechanical event ring to the host's procedural
// drive-sound generator (drive_sounds.cpp): the machine drains FDC events and
// this forwards motor/seek to drive_sounds. Events-only — the cosmetic audio
// is NOT summed into the AY output; it renders on its own SDL stream
// (drive_sounds_fill_stereo) and mixes at the device. drive_sounds self-gates
// on the [sound] disk_sounds flag. Under engine=1 the legacy
// io_register_fdc_motor_hook path never runs, so this overlay is the ONLY route
// from the FDC to the drive-sound generator for the sub-cycle engine.
struct DriveSoundOverlay : subcycle::AudioOverlay {
  void events(const FdcEvent* ev, int n) override {
    if (g_bridge.benching) return;
    for (int i = 0; i < n; ++i) {
      switch (ev[i].type) {
        case FDC_EV_MOTOR_ON:
          drive_sounds_motor(true);
          break;
        case FDC_EV_MOTOR_OFF:
          drive_sounds_motor(false);
          break;
        case FDC_EV_STEP:
          drive_sounds_seek();
          break;
        default:
          break;  // MOTOR_READY / INDEX: no audible effect
      }
    }
  }
};
DriveSoundOverlay g_drive_overlay;

// Scaled blit of the machine's framebuffer into the app surface (defined with
// the frame path below; also serves the paused "repaint").
void blit_fb(Bridge& b, HostSurface* dst);

// One-line note on whether the drive-A disc is flux and, if so, whether it got
// a writable DSK overlay (Stage 2) or fell back to read-only (non-standard
// flux). Self-gating (silent on a DSK disc) so the caller stays a plain call.
void log_flux_writability(Bridge& b) {
  size_t scp_len = 0;
  if (fdc_media_flux_scp(b.machine.fdc(), scp_len) == nullptr) return;
  size_t img_len = 0;
  const bool writable = fdc_media_image(b.machine.fdc(), img_len) != nullptr;
  LOG_INFO("subcycle engine: drive A flux is "
           << (writable ? "WRITABLE (DSK overlay synthesized)"
                        : "read-only (non-standard flux; not synthesizable)"));
}

// Auto's input: a watchpoint or I/O breakpoint is set (an IPC memory event
// arms a watchpoint too). Breakpoints (and an autotype WAITBREAK, and IPC PC
// events) leave Auto on Fast: its batch stops before a breakpoint's fetch and
// lets the per-cycle remainder take the hit (Machine::fs_fetches_exec_bp).
bool debug_lists_engaged(int event_watch_count) {
  return event_watch_count > 0 || !z80_list_watchpoints_ref().empty() ||
         !z80_list_io_breakpoints_ref().empty();
}

// Request the tier the run-tier policy chooses. Every frame applies it on
// entry, and subcycle_bridge_start() once, so a machine that has just been
// built is already in it (the startup manifest reports it, beads-m9dq).
void apply_tier_policy(Bridge& b) {
  if (b.tier_env_pinned) return;  // env pins the tier for bench/harness runs
  using RT = subcycle::Machine::RunTier;
  RT want = RT::Fast;
  switch (b.tier_policy) {
    case BridgeTierPolicy::Auto:
      want = b.debug_engaged ? RT::Wake : RT::Fast;
      break;
    case BridgeTierPolicy::Fast:
      want = RT::Fast;
      break;
    case BridgeTierPolicy::Wake:
      want = RT::Wake;
      break;
    case BridgeTierPolicy::Soldered:
      want = RT::Soldered;
      break;
    case BridgeTierPolicy::Faithful:
      want = RT::Faithful;
      break;
  }
  if (b.machine.run_tier() != want) b.machine.set_run_tier(want);
}

// Copy a host RAM image (`len` bytes from physical address 0: the base 64K,
// then the expansion) into the machine's RAM. The Silicon Disc's banks are
// battery-backed: a power-on image must not overwrite them, so while it is
// fitted its range keeps what it holds.
void load_ram(Bridge& b, const unsigned char* src, size_t len) {
  if (src == nullptr) return;
  size_t const n = std::min(len, b.machine.ram_size());
  auto copy = [&](size_t from, size_t to) {
    for (size_t i = from; i < to; i++) b.machine.ram_write(i, src[i]);
  };
  if (!b.machine.silicon_disc_enabled()) {
    copy(0, n);
    return;
  }
  // Physical addresses: the expansion starts after the base 64K.
  constexpr size_t kSiliconFirst = 0x10000 + subcycle::Machine::kSiliconStart;
  constexpr size_t kSiliconEnd = 0x10000 + subcycle::Machine::kSiliconEnd;
  copy(0, std::min(n, kSiliconFirst));
  if (n > kSiliconEnd) copy(kSiliconEnd, n);
}
}  // namespace

namespace {
void pgx_plug(Bridge& b);  // the PicoGX save channel (defined below)
// defined with the media swap machinery
bool take_kept_disc(Bridge& b, uint8_t unit, const std::string& path,
                    const std::string& entry, DiscToSave& out);
void save_kept_discs(Bridge& b, bool last_chance);

// One IDE image, moved out of the bridge on its way to a file.
DiscToSave take_ide_image(Bridge& b, int d) {
  DiscToSave image;
  image.unit = static_cast<uint8_t>(kFirstIdeUnit + d);
  image.path = b.ide_path[d];
  image.stamp = b.ide_stamp[d];
  image.bytes = std::move(b.ide_img[d]);
  image.ext = std::filesystem::path(image.path).extension().string();
  image.fits_its_file = true;
  b.ide_img[d].clear();
  b.ide_path[d].clear();
  b.ide_unsaved[d] = false;
  return image;
}

// The images the new machine's Symbiface gets. One whose writes are in no
// file yet goes on being the drive, or is saved elsewhere when the drive has
// another image now.
void attach_ide_images(Bridge& b) {
  const std::string want[2] = {g_symbiface.ide_master.image_path,
                               g_symbiface.ide_slave.image_path};
  for (int d = 0; d < 2; ++d) {
    const bool fitted = g_symbiface.enabled && !want[d].empty();
    if (b.ide_unsaved[d] && !(fitted && want[d] == b.ide_path[d])) {
      b.kept_discs.push_back(take_ide_image(b, d));
      save_kept_discs(b, false);
    }
    if (!b.ide_unsaved[d]) {
      b.ide_img[d].clear();
      b.ide_path[d].clear();
      if (!fitted) continue;
      b.ide_stamp[d] = disc_file_stamp(want[d]);
      b.ide_img[d] = read_file(want[d]);
      if (b.ide_img[d].size() < 512) {
        LOG_ERROR("subcycle engine: cannot attach IDE image " << want[d]);
        b.ide_img[d].clear();
        continue;
      }
      b.ide_path[d] = want[d];
    }
    b.machine.symbiface_attach_ide(d, b.ide_img[d].data(), b.ide_img[d].size());
  }
}

// The tape the host holds, in the new machine's deck: one named on the
// command line was loaded before there was a machine, and a rebuild starts
// with an empty deck.
void attach_host_tape(Bridge& b) {
  b.tape_seek_req.store(kNoTapeSeek, std::memory_order_relaxed);
  b.tape_media.clear();
  if (pbTapeImage.empty()) return;
  static const uint8_t kHeader[10] = {'Z', 'X', 'T',  'a', 'p',
                                      'e', '!', 0x1A, 1,   20};
  b.tape_media.assign(std::begin(kHeader), std::end(kHeader));
  b.tape_media.insert(b.tape_media.end(), pbTapeImage.begin(),
                      pbTapeImage.end());
  if (b.machine.insert_tape(b.tape_media.data(), b.tape_media.size())) {
    LOG_INFO("subcycle engine: cassette inserted (" << b.tape_media.size()
                                                    << " bytes)");
  } else {
    LOG_ERROR("subcycle engine: cannot attach the tape");
  }
}

// The image to fit on the board for ROM number `slot`, or nullptr for none. A
// Plus cartridge brings its own AMSDOS (page 3, behind number 7) and the stock
// configuration names amsdos.rom in slot 7 for every model, so the bundled
// image is not fitted over it.
const uint8_t* board_rom(const Bridge& b, int slot, const uint8_t* rom16k) {
  const bool bundled =
      b.plus_cart && slot == 7 && rom16k != nullptr &&
      b.amsdos.size() == 0x4000 &&
      std::memcmp(rom16k, b.amsdos.data(), b.amsdos.size()) == 0;
  return bundled ? nullptr : rom16k;
}
}  // namespace

namespace {
void flush_sf2_ide(Bridge& b, bool last_chance);

// Fits the images g_symbiface names on a running board (attach_ide_images()
// does it while one is built). A drive that has its image already is left
// alone: the Device points into it, and it can hold writes its file has not
// got. So is one whose old file takes no writes now. False names the image that
// was not fitted.
bool fit_ide_images(Bridge& b, std::string& failed) {
  const std::string want[2] = {g_symbiface.ide_master.image_path,
                               g_symbiface.ide_slave.image_path};
  const auto changes = [&](int d) {
    return !want[d].empty() && b.ide_path[d] != want[d];
  };
  if (!changes(0) && !changes(1)) return true;
  // Before anything is read: a file may move from one drive to the other.
  flush_sf2_ide(b, false);
  bool ok = true;
  for (int d = 0; d < 2; ++d) {
    if (!changes(d)) continue;
    const DiscFileStamp stamp = disc_file_stamp(want[d]);
    std::vector<uint8_t> img = read_file(want[d]);
    if (img.size() < 512 || b.ide_unsaved[d]) {
      ok = false;
      failed = want[d];
      continue;
    }
    b.machine.symbiface_detach_ide(d);  // it points into the old buffer
    b.ide_img[d] = std::move(img);
    b.ide_path[d] = want[d];
    b.ide_stamp[d] = stamp;
    b.machine.symbiface_attach_ide(d, b.ide_img[d].data(), b.ide_img[d].size());
  }
  return ok;
}
}  // namespace

bool subcycle_bridge_start(const unsigned char* power_on_ram,
                           size_t power_on_ram_len) {
  g_bridge.tier_env_pinned = std::getenv("KONCPC_TIER") != nullptr ||
                             std::getenv("KONCPC_WAKE") != nullptr;
  Bridge& b = g_bridge;
  const int model = static_cast<int>(CPC.model) & 3;
  const std::string rom_file = CPC.rom_path + "/" + chROMFile[model];
  if (model == 3 && pbCartridgeImage != nullptr) {
    // Plus: boot from the PARSED cartridge (the legacy slot loader ran
    // cpr_load, extracting the RIFF/AMS! container into pbCartridgeImage — bank
    // 0 = OS / lower ROM, bank 1 = BASIC / upper ROM). Feeding the raw .cpr
    // file to build() would map the container header as executable code.
    b.rom.assign(pbCartridgeImage.get(), pbCartridgeImage.get() + 0x8000);
  } else {
    b.rom = read_file(rom_file);  // models 0-2: a plain 32K OS+BASIC ROM
    // emulator_init() patched only the host's copy of it.
    rom_patch_keyboard(b.rom.data(), b.rom.size(), CPC.model, CPC.keyboard);
  }
  // Physical RAM the user asked for. Without this the board is always a 128K
  // 6128: a stock 64K 464 and a 576K Yarek config both booted with 128K while
  // the status bar and `config get ram_size` reported the requested figure.
  b.machine.set_ram_size(static_cast<size_t>(CPC.ram_size) * 1024);
  // The Machine outlives a rebuild: a Silicon Disc the last one had must go
  // when it is off now, or its banks stay in place of the RAM there.
  if (!g_silicon_disc.enabled) b.machine.enable_silicon_disc(false);
  if (!b.machine.build(b.rom.data(), b.rom.size())) {
    LOG_ERROR("subcycle engine: cannot load system ROM "
              << rom_file << " (" << b.rom.size() << " bytes)");
    return false;
  }
  ppi_set_jumpers(b.machine.ppi(), static_cast<uint8_t>(CPC.jumpers));
  // KC-RAM-FILL: emulator_init() filled the host's RAM image
  // (system.ram_fill) before this machine existed; its RAM starts as that
  // image, not zeros. Power-on and rebuild only: a reset keeps RAM.
  load_ram(b, power_on_ram, power_on_ram_len);
  // The model decides which CRTC the board gets: the ASIC's own on a 6128+,
  // a UM6845R on a 6128, an HD6845S on a 464/664. Without this the Device
  // keeps its default type 0, so a `model=3` machine ran a Plus with an
  // HD6845S while `config get crtc_info` reported the wrong chip — faithfully,
  // because it reads the Device. The legacy mirror is set from the model at
  // reset (kon_cpc_ja), but subcycle_bridge_sync_chip_views copies the value
  // back OUT of the Device, so the Device is the one that matters and no
  // amount of correct configuration could fix it.
  b.machine.set_crtc_type(crtc_type_to_fit(CPC.crtc_type, CPC.model));
  b.machine.set_overlay(&g_drive_overlay);  // drive sounds (self-gated on cfg)
  if (model == 3 && pbCartridgeImage != nullptr) {
    // Plus: hand the memory device the WHOLE parsed image (32 x 16K banks, the
    // unused ones zeroed; 96 for a PicoGX .xpr) so RMR2 / ROM-select can page
    // any bank — not just the flat 0+1 loaded above. Lower ROM boots bank 0
    // (OS), upper bank 1 (BASIC).
    b.machine.attach_cartridge(pbCartridgeImage.get(), cpr_image_bytes());
  }
  pgx_plug(b);  // the PicoGX save channel, when enabled
  b.amsdos = read_file(CPC.rom_path + "/amsdos.rom");
  b.plus_cart = model == 3 && pbCartridgeImage != nullptr;
  if (!b.plus_cart) b.machine.attach_amsdos(b.amsdos.data(), b.amsdos.size());
  // Expansion ROM slots the USER asked for ([rom] slotNN, the ROMs dialog,
  // IPC `rom load`). Without this the board's roms[] stays empty and every
  // fitted board — ParaDOS, Utopia, Maxam — falls back to BASIC, so |HELP
  // never lists it and the ROM looks like it was never fitted.
  //
  // CPC.rom_file is what makes a slot the user's: the peripheral managers
  // (M4, serial card) put their own images straight into memmap_ROM and never
  // claim a rom_file entry. Fitting those here would be wrong twice over —
  // their ROM only works when their Device is also wired up, which is decided
  // below and can legitimately not happen, and they free their image on their
  // own schedule, which would leave the board reading freed memory.
  for (int slot = 0; slot < MAX_ROM_SLOTS; slot++) {
    if (CPC.rom_file[slot].empty() || memmap_ROM[slot] == nullptr) continue;
    b.machine.attach_rom(slot, board_rom(b, slot, memmap_ROM[slot]));
  }
  if (!CPC.rom_mf2.empty()) {  // Multiface II (multiface-device.md §6)
    b.mf2rom = read_file(CPC.rom_path + "/" + CPC.rom_mf2);
    if (b.mf2rom.size() >= 0x2000)
      b.machine.attach_mf2_rom(b.mf2rom.data(), b.mf2rom.size());
    else
      b.mf2rom.clear();
  }
  if (g_m4board.enabled && !b.m4_loaded) {  // m4-device.md §2
    // Attach the image the HOST prepared — never a fresh read of the file.
    // m4board_load_rom() patches a boot stage into the ROM at 0x3800 (the
    // shipped file is 0xFF there): stage1, stage2 and the banner string. That
    // stage is what the firmware's ROM scan runs, and what registers the RSX
    // commands. The bridge used to re-read the file itself — under a filename
    // this project does not even ship — so the machine got an unpatched ROM
    // with nothing to initialise, and the M4 was inert: no banner, no RSX,
    // drive A still the default.
    byte* const prepared = memmap_ROM[g_m4board.rom_slot];
    if (prepared != nullptr) {
      b.machine.set_m4_slot(g_m4board.rom_slot);
      b.machine.attach_m4_rom(prepared, 0x4000);
      b.machine.attach_rom(g_m4board.rom_slot, prepared);
      b.machine.set_m4(true);
    }
    // Answer M4 commands at coprocessor latency: run_frame fires this the
    // cycle the mailbox latches (machine.h set_m4_service). The per-frame
    // sync_m4_command call below stays as the fallback for stepped/paused
    // execution, where run_frame's loop is not spinning; both drain the same
    // mailbox and draining is idempotent.
    b.machine.set_m4_service([](void*) { sync_m4_command(g_bridge); }, nullptr);
    b.m4_loaded = true;
  }
  {  // SI card serial BIOS ROM (rs232-device.md): the plotter/serial chain's
    // firmware — the serial RSX + AUX routing. engine=1 must page it in
    // itself; the legacy SIRomManager only fills the engine=0 rom_map. Attach
    // into the SI card's slot (DEFAULT_SLOT=2) so the firmware's boot ROM scan
    // finds and initialises it. Gated like the Device pair (enabled + Plotter
    // backend) so ROM and DART stay consistent; only Faithful-tier, never in
    // the bench.
    const SerialConfig sc = g_serial_interface.get_config();
    if (sc.enabled && sc.backend_type == SerialBackendType::Plotter) {
      b.serialrom = read_file(CPC.rom_path + "/serial.rom");
      if (b.serialrom.size() >= 0x4000)
        b.machine.attach_rom(g_si_rom.get_slot(), b.serialrom.data());
      else
        b.serialrom.clear();
    }
  }
  if (g_silicon_disc.enabled) {         // silicon-disc-device.md
    silicon_disc_init(g_silicon_disc);  // idempotent: allocate the 256K buffer
    silicon_disc_restore(g_silicon_disc);
    b.machine.enable_silicon_disc(true);
    if (g_silicon_disc.data != nullptr)
      b.machine.silicon_disc_load(g_silicon_disc.data, SILICON_DISC_SIZE);
  }
  attach_ide_images(b);  // symbiface-device.md §2

  b.fb.assign(static_cast<size_t>(subcycle::kFbWidth) * subcycle::kFbHeight * 3,
              0);
  b.machine.attach_framebuffer(b.fb.data(), subcycle::kFbWidth,
                               subcycle::kFbHeight);

  b.media_path[0].clear();
  b.media_path[1].clear();
  b.media_entry[0].clear();
  b.media_entry[1].clear();
  b.media_keeps_file[0] = b.media_keeps_file[1] = false;
  b.media_owed[0] = b.media_owed[1] = false;
  attach_host_tape(b);
  const t_slot slot_a = slot_copy(CPC.driveA);
  const t_slot slot_b = slot_copy(CPC.driveB);
  if (!slot_a.file.empty()) {
    // Every flux container (.ipf/.raw/.scp/.hfe/.a2r) goes through the unified
    // content-sniffing dispatcher (flux::to_scp) into an in-memory SCP capture
    // so the sub-cycle FDC plays it as flux, weak bits included. .dsk keeps the
    // legacy sector path. Flux is drive-A-only (fdc.cpp sel_media). For a
    // CAPS-encoder IPF, to_scp mirrors the legacy driveA the slot loader
    // already ipf_load-ed (loadSlots ran before subcycle_bridge_start).
    std::string ext;  // the INNER extension when the slot file is a .zip
    std::string entry;
    b.media_stamp[0] = disc_file_stamp(slot_a.file);
    std::vector<uint8_t> raw = read_media_file(slot_a, ext, entry);
    DiscToSave kept;  // its writes, if the old machine could not save them
    const bool resumed = take_kept_disc(b, 0, slot_a.file, entry, kept);
    if (resumed) {
      raw = std::move(kept.bytes);
      ext = kept.ext;
      b.media_stamp[0] = kept.stamp;
      b.media_keeps_file[0] = !kept.fits_its_file;
    }
    const bool flux = is_flux_ext(ext);
    if (flux) {
      b.media = flux::to_scp(raw.data(), raw.size(), ext);
    } else {
      b.media = std::move(raw);
    }
    const bool ok =
        !b.media.empty() &&
        (flux ? b.machine.insert_flux(b.media.data(), b.media.size())
              : b.machine.insert_disk(b.media));
    if (ok) {
      b.media_path[0] = slot_a.file;
      b.media_entry[0] = entry;
      if (resumed) fdc_media_mark_unsaved_unit(b.machine.fdc(), 0);
      LOG_INFO("subcycle engine: drive A <- " << slot_a.file);
      log_flux_writability(b);  // self-gating: silent unless drive A is flux
    } else {
      LOG_ERROR("subcycle engine: cannot attach " << slot_a.file);
    }
  }

  // Drive B (unit 1): DSK only — the CPC's second drive has no flux path, and
  // the FDC's flux capture is drive-A-only (fdc.cpp sel_media). Loaded at
  // engine build when the app already routed a second image to CPC.driveB
  // (two-disk CLI, config slot_b).
  if (!slot_b.file.empty() && !ends_with(slot_b.file, ".scp")) {
    std::string ext_b;
    std::string entry_b;
    b.media_stamp[1] = disc_file_stamp(slot_b.file);
    b.media_b = read_media_file(slot_b, ext_b, entry_b);
    DiscToSave kept;
    const bool resumed = take_kept_disc(b, 1, slot_b.file, entry_b, kept);
    if (resumed) {
      b.media_b = std::move(kept.bytes);
      b.media_stamp[1] = kept.stamp;
      b.media_keeps_file[1] = !kept.fits_its_file;
    }
    if (!b.media_b.empty() && b.machine.insert_disk(b.media_b, 1)) {
      b.media_path[1] = slot_b.file;
      b.media_entry[1] = entry_b;
      if (resumed) fdc_media_mark_unsaved_unit(b.machine.fdc(), 1);
      LOG_INFO("subcycle engine: drive B <- " << slot_b.file);
    } else {
      LOG_ERROR("subcycle engine: cannot attach " << slot_b.file
                                                  << " to drive B");
    }
  }

  // Firmware-vector taps: re-register the app's already-installed console
  // hooks (telnet TXT_OUTPUT / CP/M BDOS) as machine taps — registers still
  // hold the caller's values at the fetch edge, so A / C+E read exactly as
  // the legacy per-instruction hook saw them.
  uint16_t txt_addr = 0;
  if (TxtOutputHook txt_hook = z80_get_txt_output_hook(&txt_addr)) {
    b.machine.add_tap(
        txt_addr,
        [](void* ctx, uint16_t) {
          subcycle::Machine const* mach = subcycle_bridge_machine();
          if (mach == nullptr || g_bridge.benching) return;
          const Z80Regs regs = mach->regs();
          reinterpret_cast<TxtOutputHook>(ctx)(
              static_cast<uint8_t>(regs.af >> 8));  // A = the character
        },
        reinterpret_cast<void*>(txt_hook));
  }
  if (TxtOutputHook bdos_hook = z80_get_bdos_output_hook()) {
    b.machine.add_tap(
        0x0005,
        [](void* ctx, uint16_t) {
          subcycle::Machine const* mach = subcycle_bridge_machine();
          if (mach == nullptr || g_bridge.benching) return;
          const Z80Regs regs = mach->regs();
          if ((regs.bc & 0xFF) == 2)  // C_WRITE: E = the character
            reinterpret_cast<TxtOutputHook>(ctx)(
                static_cast<uint8_t>(regs.de & 0xFF));
        },
        reinterpret_cast<void*>(bdos_hook));
  }

  // The first frame's tier, now: the composition as plugged above, and the
  // policy with the breakpoints already loaded.
  b.machine.recompose_active();
  b.debug_engaged = debug_lists_engaged(b.event_watch_count);
  apply_tier_policy(b);

  b.pacer.unpaced();
  b.sleep_ticks = 0;
  b.frame_due = 0;
  b.active = true;
  subcycle_bridge_sync_regs_view();  // the baseline a register edit diffs
  LOG_INFO("subcycle engine: running the pin-level board ("
           << rom_file << ", model " << model << ")");
  return true;
}

bool subcycle_bridge_active() { return g_bridge.active; }

uint16_t subcycle_bridge_scanned_key_rows() {
  return g_bridge.active ? g_bridge.machine.take_key_scanned_rows() : 0;
}

bool subcycle_bridge_take_env_shape_written() {
  return g_bridge.active && g_bridge.machine.take_env_shape_written();
}

void subcycle_bridge_disk_leds(bool& drive_a, bool& drive_b) {
  drive_a = drive_b = false;
  if (!g_bridge.active) return;
  FdcRegs r{};
  fdc_peek(g_bridge.machine.fdc(), &r);
  // Match the legacy FDC.led activity light (engine=0, src/fdc.cpp): lit ONLY
  // while a data-transfer command is in flight (from dispatch until its result
  // phase drains — phase leaves then returns to CMD), for the selected unit.
  // NOT the raw motor latch (the firmware holds the motor on for seconds after
  // access — that read as on far too long), and NOT seeks/recalibrates (no
  // transfer). The µPD765A opcode is the low 5 bits; MT/MF/SK are modifiers.
  auto is_transfer = [](uint8_t cmd) {
    switch (cmd & 0x1F) {
      case 0x02:  // READ TRACK
      case 0x05:  // WRITE DATA
      case 0x06:  // READ DATA
      case 0x09:  // WRITE DELETED DATA
      case 0x0A:  // READ ID
      case 0x0C:  // READ DELETED DATA
      case 0x0D:  // FORMAT TRACK
      case 0x11:  // SCAN EQUAL
      case 0x19:  // SCAN LOW OR EQUAL
      case 0x1D:  // SCAN HIGH OR EQUAL
        return true;
      default:  // SPECIFY / SENSE / SEEK / RECALIBRATE: no LED
        return false;
    }
  };
  const bool active = r.phase != 0 /* PH_CMD */ && is_transfer(r.last_cmd);
  drive_a = active && r.unit == 0;
  drive_b = active && r.unit == 1;
}

// ── engine=1 instruction trace ───────────────────────────────────────────────
// The subcycle Machine is standalone (it cannot see g_trace, which pulls in the
// legacy z80_view.h accessors). The bridge is the one layer that knows both, so
// the record adapter lives here: Machine fires the hook per retired
// instruction, we translate Z80Regs -> the TraceRecorder's flat register
// signature. The opcode bytes record() reads come back through z80_read_mem,
// which itself shims to the machine's peek_mem under engine=1 — so the
// disassembly is CPU-correct. (The telnet TXT_OUTPUT / BDOS console mirrors do
// NOT ride this hook: they are re-registered as machine fetch-edge taps in
// subcycle_bridge_start — servicing them here too double-prints every mirrored
// character.)
namespace {
void bridge_trace_instr_hook(void* /*ctx*/, const Z80Regs* regs) {
  if (g_bridge.benching) return;
  g_trace.record(regs->pc, static_cast<uint8_t>(regs->af >> 8),
                 static_cast<uint8_t>(regs->af & 0xFF), regs->bc, regs->de,
                 regs->hl, regs->sp);
}
}  // namespace

void subcycle_bridge_set_instr_trace(bool on) {
  g_bridge.machine.set_instr_hook(on ? bridge_trace_instr_hook : nullptr,
                                  nullptr);
}

void subcycle_bridge_set_tier_policy(BridgeTierPolicy policy) {
  g_bridge.tier_policy = policy;
}

BridgeTierPolicy subcycle_bridge_tier_policy() { return g_bridge.tier_policy; }

int subcycle_bridge_tier_env_pinned() {
  return g_bridge.tier_env_pinned ? 1 : 0;
}

const char* subcycle_bridge_effective_tier_name() {
  using RT = subcycle::Machine::RunTier;
  switch (g_bridge.machine.effective_run_tier()) {
    case RT::Fast:
      return "fast";
    case RT::Wake:
      return "wake";
    case RT::Soldered:
      return "soldered";
    case RT::Faithful:
      return "faithful";
  }
  return "?";
}

int subcycle_bridge_effective_tier_index() {
  using RT = subcycle::Machine::RunTier;
  switch (g_bridge.machine.effective_run_tier()) {
    case RT::Fast:
      return 0;
    case RT::Wake:
      return 1;
    case RT::Soldered:
      return 2;
    case RT::Faithful:
      return 3;
  }
  return 3;
}

const char* subcycle_bridge_effective_tier_label() {
  using RT = subcycle::Machine::RunTier;
  switch (g_bridge.machine.effective_run_tier()) {
    case RT::Fast:
      return "Performance";
    case RT::Wake:
      return "Balanced";
    case RT::Soldered:
      return "Microscope";
    case RT::Faithful:
      return "Microscope, socketed chips";
  }
  return "?";
}

void subcycle_bridge_bench_request() {
  if (g_bridge.bench_tier >= 0) return;
  for (auto& f : g_bridge.bench_fps) f.store(-1, std::memory_order_relaxed);
  g_bridge.bench_want.store(1, std::memory_order_relaxed);
}

int subcycle_bridge_bench_running() { return g_bridge.bench_tier; }

bool subcycle_bridge_bench_waiting() {
  return g_bridge.bench_want.load(std::memory_order_relaxed) != 0;
}

void subcycle_bridge_bench_drop_for_test() {
  g_bridge.bench_want.store(0, std::memory_order_relaxed);
  g_bridge.bench_tier = -1;
}

int subcycle_bridge_bench_fps(int tier) {
  if (tier < 0 || tier > 3) return -1;
  return g_bridge.bench_fps[tier].load(std::memory_order_relaxed);
}

subcycle::Machine* subcycle_bridge_machine() {
  return g_bridge.active ? &g_bridge.machine : nullptr;
}

const uint8_t* subcycle_bridge_framebuffer() {
  return g_bridge.active ? g_bridge.fb.data() : nullptr;
}

void subcycle_bridge_silicon_disc_copy_out(uint8_t* dst) {
  Bridge& b = g_bridge;
  if (b.active && b.machine.silicon_disc_enabled())
    b.machine.silicon_disc_save(dst, SILICON_DISC_SIZE);
  else
    std::memcpy(dst, g_silicon_disc.data, SILICON_DISC_SIZE);
}

void subcycle_bridge_silicon_disc_copy_in(const uint8_t* src) {
  Bridge& b = g_bridge;
  b.users_silicon.clear();
  if (src != nullptr)
    std::memcpy(g_silicon_disc.data, src, SILICON_DISC_SIZE);
  else
    std::memset(g_silicon_disc.data, 0, SILICON_DISC_SIZE);
  if (b.active && b.machine.silicon_disc_enabled())
    b.machine.silicon_disc_load(g_silicon_disc.data, SILICON_DISC_SIZE);
}

void subcycle_bridge_silicon_disc_set_aside() {
  Bridge& b = g_bridge;
  if (!b.active || !b.machine.silicon_disc_enabled()) return;
  b.users_silicon.resize(SILICON_DISC_SIZE);
  b.machine.silicon_disc_save(b.users_silicon.data(), b.users_silicon.size());
}

void subcycle_bridge_silicon_disc_put_back() {
  const std::vector<uint8_t> contents = std::move(g_bridge.users_silicon);
  if (!contents.empty()) subcycle_bridge_silicon_disc_copy_in(contents.data());
}

void subcycle_bridge_keep_silicon_disc() {
  subcycle_bridge_silicon_disc_put_back();
  if (!g_silicon_disc.enabled || g_silicon_disc.data == nullptr) return;
  if (g_bridge.active)
    g_bridge.machine.silicon_disc_save(g_silicon_disc.data, SILICON_DISC_SIZE);
  silicon_disc_store(g_silicon_disc);
}

void subcycle_bridge_silicon_disc_fit(bool on) {
  Bridge& b = g_bridge;
  if (on) {
    silicon_disc_init(g_silicon_disc);  // idempotent
    silicon_disc_restore(g_silicon_disc);
  }
  if (b.active && b.machine.silicon_disc_enabled() != on) {
    if (!on) subcycle_bridge_keep_silicon_disc();
    b.machine.enable_silicon_disc(on);
    if (on) b.machine.silicon_disc_load(g_silicon_disc.data, SILICON_DISC_SIZE);
  }
  g_silicon_disc.enabled = on;
}

const Device* subcycle_bridge_fdc() {
  return g_bridge.active ? g_bridge.machine.fdc() : nullptr;
}

void subcycle_bridge_sync_regs_view() {
  if (!g_bridge.active) return;
  const Z80Regs r = g_bridge.machine.regs();
  g_bridge.published = r;
  g_bridge.parked_on_fetch = false;
  z80.AF.w.l = r.af;
  z80.BC.w.l = r.bc;
  z80.DE.w.l = r.de;
  z80.HL.w.l = r.hl;
  z80.AFx.w.l = r.af_;
  z80.BCx.w.l = r.bc_;
  z80.DEx.w.l = r.de_;
  z80.HLx.w.l = r.hl_;
  z80.IX.w.l = r.ix;
  z80.IY.w.l = r.iy;
  z80.SP.w.l = r.sp;
  z80.PC.w.l = r.pc;
  z80.I = r.i;
  z80.R = r.r;
  z80.IM = r.im;
  z80.IFF1 = r.iff1;
  z80.IFF2 = r.iff2;
  z80.HALT = r.halted;
  g_tstate_counter = r.tstates;  // the DevTools T-state readout
}

void subcycle_bridge_write_regs(const Z80Regs& values, uint32_t fields) {
  Bridge& b = g_bridge;
  if (!b.active) return;
  // A pause or a breakpoint parks the board mid-instruction, so this must
  // neither drop nor replay part of the instruction in flight (beads-3yl2;
  // z80_poke() used to restart the CPU at a fresh boundary on every edit,
  // losing e.g. the second half of a PUSH).
  subcycle::Machine& m = b.machine;
  const uint16_t halt_pc = b.published.pc;
  const bool redirect = (fields & kSubcycleRegPC) != 0 && values.pc != halt_pc;
  const bool keep_halt_pc = b.parked_on_fetch && !redirect;
  if (b.parked_on_fetch) {
    // Stopped on a breakpoint: the instruction shown there has only been
    // fetched and has not run. An edit lands before it runs, so it carries on
    // with the new values (restarting it would fetch its opcode twice); a new
    // PC drops it. Writing the PC that is shown is no edit: the machine's own
    // PC is already past the opcode.
    if (redirect) {
      m.abandon_instruction();
    } else {
      fields &= ~kSubcycleRegPC;
    }
  } else {
    // Anywhere else the instruction in flight may have begun to commit (SP
    // moved once, one byte written). Let it end, so the edit lands between
    // two instructions: `reg set SP` then `reg set PC` launches code with
    // exactly that SP. A no-op at a boundary.
    m.finish_instruction();
  }
  Z80Regs r = m.regs();
  auto take = [fields](uint32_t field, auto value, auto& out) {
    if ((fields & field) != 0) out = value;
  };
  take(kSubcycleRegAF, values.af, r.af);
  take(kSubcycleRegBC, values.bc, r.bc);
  take(kSubcycleRegDE, values.de, r.de);
  take(kSubcycleRegHL, values.hl, r.hl);
  take(kSubcycleRegIX, values.ix, r.ix);
  take(kSubcycleRegIY, values.iy, r.iy);
  take(kSubcycleRegSP, values.sp, r.sp);
  take(kSubcycleRegPC, values.pc, r.pc);
  take(kSubcycleRegAFx, values.af_, r.af_);
  take(kSubcycleRegBCx, values.bc_, r.bc_);
  take(kSubcycleRegDEx, values.de_, r.de_);
  take(kSubcycleRegHLx, values.hl_, r.hl_);
  take(kSubcycleRegI, values.i, r.i);
  take(kSubcycleRegR, values.r, r.r);
  take(kSubcycleRegIFF1, values.iff1, r.iff1);
  take(kSubcycleRegIFF2, values.iff2, r.iff2);
  take(kSubcycleRegIM, values.im, r.im);
  m.set_regfile(r);
  // Re-publish, so the view and `published` match the machine again (a
  // finished instruction moved other registers too). A breakpoint stop that
  // was not redirected keeps showing the breakpoint's address.
  subcycle_bridge_sync_regs_view();
  if (keep_halt_pc) publish_halt_pc(b, halt_pc);
}

void subcycle_bridge_regs_to_machine() {
  Bridge const& b = g_bridge;
  if (!b.active) return;
  // An explicit edit of the host view: the fields that differ from what the
  // view was last given are the ones the user changed.
  const Z80Regs shown = b.published;
  Z80Regs edited = shown;
  uint32_t fields = 0;
  auto take = [&fields](uint32_t field, auto mirror, auto& out) {
    if (mirror == out) return;
    out = mirror;
    fields |= field;
  };
  take(kSubcycleRegAF, z80.AF.w.l, edited.af);
  take(kSubcycleRegBC, z80.BC.w.l, edited.bc);
  take(kSubcycleRegDE, z80.DE.w.l, edited.de);
  take(kSubcycleRegHL, z80.HL.w.l, edited.hl);
  take(kSubcycleRegAFx, z80.AFx.w.l, edited.af_);
  take(kSubcycleRegBCx, z80.BCx.w.l, edited.bc_);
  take(kSubcycleRegDEx, z80.DEx.w.l, edited.de_);
  take(kSubcycleRegHLx, z80.HLx.w.l, edited.hl_);
  take(kSubcycleRegIX, z80.IX.w.l, edited.ix);
  take(kSubcycleRegIY, z80.IY.w.l, edited.iy);
  take(kSubcycleRegSP, z80.SP.w.l, edited.sp);
  take(kSubcycleRegPC, z80.PC.w.l, edited.pc);
  take(kSubcycleRegI, z80.I, edited.i);
  take(kSubcycleRegR, z80.R, edited.r);
  take(kSubcycleRegIM, z80.IM, edited.im);
  take(kSubcycleRegIFF1, z80.IFF1, edited.iff1);
  take(kSubcycleRegIFF2, z80.IFF2, edited.iff2);
  subcycle_bridge_write_regs(edited, fields);
}

Z80Regs subcycle_bridge_shown_regs() {
  Bridge const& b = g_bridge;
  if (!b.active) return Z80Regs{};
  Z80Regs r = b.machine.regs();
  if (b.parked_on_fetch) r.pc = b.published.pc;
  return r;
}

Z80Regs subcycle_bridge_settled_regs() {
  Bridge& b = g_bridge;
  if (!b.active) return Z80Regs{};
  if (!b.parked_on_fetch) {
    if (!b.machine.at_instruction_boundary()) {
      b.machine.finish_instruction();
      subcycle_bridge_sync_regs_view();
      subcycle_bridge_sync_chip_views();
    }
    return b.machine.regs();
  }
  // Stopped on a breakpoint: the instruction there has not run, and must not.
  return subcycle_bridge_shown_regs();
}

bool subcycle_bridge_park_on_fetch(uint16_t addr) {
  Bridge& b = g_bridge;
  if (!b.active) return false;
  // Armed already when the breakpoint is listed; a duplicate is refused.
  probe_add_exec(b.machine.probe(), addr);
  const bool parked = b.machine.run_to_fetch(addr);
  if (parked) b.machine.probe_resume();  // this stop is the walk's to report
  subcycle_bridge_sync_regs_view();
  if (parked) publish_halt_pc(b, addr);
  return parked;
}

namespace {

uint8_t to_bcd(int v) {
  return static_cast<uint8_t>(((v / 10) << 4) | (v % 10));
}

void serial_host_tx_byte(uint8_t byte, void* ctx) {
  if (g_bridge.benching) return;
  static_cast<SerialInterface*>(ctx)->host_tx(byte);
}

void serial_card_rx_byte(uint8_t byte, void* ctx) {
  static_cast<subcycle::Machine*>(ctx)->serial_host_rx(byte);
}

// Host -> CPC: IPC/terminal bytes, then the backend's, into the card's RX
// FIFO -- never more than it has room for, so nothing overruns. The CPC
// drains the FIFO by reading the DART data port; the rest wait a frame.
void sync_serial_backend(Bridge& b) {
  if (!g_serial_interface.host_wired()) return;
  g_serial_interface.pump_rx(static_cast<size_t>(b.machine.serial_rx_room()),
                             serial_card_rx_byte, &b.machine);
}

// The strobe-clocked bytes since the last call, into `to`; null drops them.
void drain_printer(Bridge& b, FILE* to) {
  PrinterEvent ev[64];
  int n = 0;
  while ((n = printer_drain_events(b.machine.printer(), ev, 64)) > 0) {
    if (to == nullptr) continue;
    for (int i = 0; i < n; ++i) fputc(ev[i].byte, to);
  }
}

// Enable/plugged flags mirrored from the legacy UI toggles each frame, so the
// existing checkboxes drive the sub-cycle Devices unchanged.
void sync_peripheral_flags(Bridge& b) {
  b.machine.set_digiblaster(CPC.snd_pp_device != 0);  // printer-device.md §3
  // Printer /BUSY strap (PPI Port B bit 6): READY while a virtual printer is
  // attached (its capture file is open), busy like an unconnected Centronics
  // port otherwise. Without this the firmware's print-wait loop (MC WAIT
  // PRINTER) spins forever — the e2e dsk hang.
  ppi_set_printer_ready(b.machine.ppi(), pfoPrinter != nullptr ? 1 : 0);
  // Printer capture parity: drain the strobe-clocked bytes into the legacy
  // capture file (pfoPrinter, opened by the host when [printer] is on). The
  // Digiblaster DAC is independent — the machine mixes the latch internally.
  if (pfoPrinter != nullptr) drain_printer(b, pfoPrinter);
  b.machine.set_amdrum(g_amdrum.enabled);
  b.machine.set_mf2(CPC.mf2 != 0 && !b.mf2rom.empty());
  b.machine.set_amx_mouse(g_amx_mouse.enabled);
  b.machine.set_smartwatch(g_smartwatch.enabled);
  b.machine.set_symbiface(g_symbiface.enabled);
  b.machine.set_asic(CPC.model == 3);  // asic-device.md: live on the 6128+
  // The serial pair (rs232-device.md, plotter-device.md): plotter backend uses
  // the bit-serial plotter Device; other backends use rs232 + host bridge.
  {
    const SerialConfig sc = g_serial_interface.get_config();
    if (sc.enabled && sc.backend_type == SerialBackendType::Plotter) {
      b.machine.set_serial_plotter(true, sc.baud_rate);
      // The plotter Device consumes the bytes itself; detach the rs232 host
      // bridge left from a non-plotter backend.
      b.machine.set_serial_host_tx(nullptr, nullptr);
    } else {
      b.machine.set_serial_plotter(false, 0);
      b.machine.set_serial_card(sc.enabled);
      // The ctx is the SerialInterface, which outlives the Machine; host_tx()
      // takes a counted reference to the current backend per byte, so an
      // apply_config() from the IPC or UI thread can swap it at any moment.
      if (sc.enabled && g_serial_interface.backend()) {
        b.machine.set_serial_host_tx(serial_host_tx_byte, &g_serial_interface);
      } else {
        b.machine.set_serial_host_tx(nullptr, nullptr);
      }
    }
  }
  // The light gun (light-gun-device.md §4): map the host aim (framebuffer
  // pixels in CPC.phazer_x/y) into the CRTC beam space the gun matches.
  // Standard-timing linear approximation — the fb is kVisChars=48 columns of
  // CHARW=16 px (subcycle::kFbWidth/48) and kFbHeight rows; the active display
  // sits inside a ~4-char / ~kTopBorder-line border. The ±2 tolerance window
  // plus real-gun fuzziness absorbs the slop (exactness is neither achievable
  // nor wanted). Only fed under engine=1; the legacy phazer.cpp path serves
  // engine=0 until the core deletion.
  {
    constexpr int kCharW = subcycle::kFbWidth / 48;  // 16 px per char column
    constexpr int kActiveLeftChars = 4;  // centered 40-col display border
    constexpr int kTopBorderLines = 34;  // frame top → visible-window top
    int col = (static_cast<int>(CPC.phazer_x) / kCharW) - kActiveLeftChars;
    col = std::max(col, 0);
    const int line = static_cast<int>(CPC.phazer_y) + kTopBorderLines;
    const int gun_type = static_cast<PhazerType::Value>(CPC.phazer_emulation);
    b.machine.set_light_gun(gun_type, static_cast<uint16_t>(line),
                            static_cast<uint16_t>(col), CPC.phazer_pressed);
  }
}

// Execute a latched M4 command host-side and hand the result back (m4-device.md
// §3): the unchanged m4board_execute() dispatch fills g_m4board.response[].
// A download stays with the host; the CPU waits for it in the Device (m4_hold)
// while the frames go on, and one of them picks the answer up here.
void sync_m4_command(Bridge& b) {
  if (!g_m4board.enabled || g_m4board.rom_off || b.benching) return;
  M4Pending pc;
  bool answered = false;
  if (b.machine.m4_pending(&pc)) {
    g_m4board.cmd_buf.assign(pc.frame, pc.frame + pc.len);
    m4board_execute();
    answered = !m4board_busy();
    if (!answered) b.machine.m4_hold_cpu();
  } else {
    // Not held any more: a reset or a loaded state ended the command.
    answered = m4board_poll() && b.machine.m4_cpu_held();
    if (!answered && b.machine.m4_cpu_held() && !m4board_busy()) {
      // `m4 reset` over IPC dropped the download.
      const uint8_t failed[4] = {0xFF, 0, 0, 0xFF};
      b.machine.m4_respond(failed, sizeof(failed));
    }
  }
  if (answered) {
    b.machine.m4_respond(g_m4board.response,
                         static_cast<uint16_t>(g_m4board.response_len));
    b.machine.m4_config(g_m4board.config_buf, M4Board::CONFIG_SIZE);
  }
  uint8_t sockets[M4Board::SOCKINFO_SIZE];
  static_assert(sizeof(sockets) == M4_SOCKINFO_SIZE);
  m4board_socket_info(sockets);
  b.machine.m4_sockinfo(sockets);
}

// Symbiface DS12887: feed the host clock, and drain the legacy PS/2 FIFO (SDL +
// IPC filled it) packet-for-packet into the Device (symbiface-device.md §3/§4).
void sync_symbiface(Bridge& b) {
  if (!g_symbiface.enabled) return;
  const time_t now_t = time(nullptr);
  const struct tm* lt = localtime(&now_t);
  const uint8_t regs[10] = {
      to_bcd(lt->tm_sec),
      0,
      to_bcd(lt->tm_min),
      0,
      to_bcd(lt->tm_hour),
      0,
      static_cast<uint8_t>(lt->tm_wday == 0 ? 7 : lt->tm_wday),
      to_bcd(lt->tm_mday),
      to_bcd(lt->tm_mon + 1),
      to_bcd(lt->tm_year % 100)};
  b.machine.symbiface_rtc_time(regs);
  auto& mo = g_symbiface.mouse;
  while (mo.tail != mo.head) {
    b.machine.symbiface_mouse_packet(mo.fifo[mo.tail]);
    mo.tail = (mo.tail + 1) % SF2_Mouse::FIFO_SIZE;
  }
}

// ---- PicoGX save channel (docs/hardware/picogx.md) ----------------------
// The cartridge keeps one 16K save per CPR: <cart dir>/saves/<name>.SAV,
// loaded when the cart is plugged (absent: a blank save, all 0x00 - the
// real cart's blank contents are undocumented), written back whenever the
// program ends a write with the stop command.
struct PicoGxHost {
  std::vector<uint8_t> save;    // the Device reads/writes it: live wiring
  std::string primary;          // <cart dir>/saves/<name>.SAV
  std::string fallback;         // its pref-path twin (empty: no pref path)
  uint32_t seen = 0;            // the Device's commit count last written
  bool pending = false;         // a commit is in the buffer but on no disk
  uint32_t failed_at = 0;       // the commit count whose write failed (logged)
  int retry_in = 0;             // frames until that write is tried again
  bool primary_warned = false;  // the primary's failure was logged once
};
PicoGxHost g_pgx;
std::string g_pgx_pref_override;  // tests: the pref dir, instead of SDL's

// A failed write is tried again after this many frames (~1 s), or at once
// when the program commits again.
constexpr int kPgxRetryFrames = 50;

std::string pgx_pref_dir() {
  if (!g_pgx_pref_override.empty()) return g_pgx_pref_override;
#ifdef KONCPC_SDL
  if (char* pref = SDL_GetPrefPath("konCePCja", "konCePCja")) {
    std::string dir = pref;
    SDL_free(pref);
    return dir;
  }
#endif
  return {};
}

// The pref-path save of this cartridge (empty when there is no pref path),
// named after where the cartridge is so same-named carts keep their own.
std::string pgx_fallback_for(const std::string& cart_file,
                             const std::string& archive_entry) {
  const std::string dir = pgx_pref_dir();
  if (dir.empty()) return {};
  // weakly_canonical: the same cartridge reached through a symlinked
  // directory names the same fallback (case is left alone).
  std::error_code ec;
  std::filesystem::path abs = std::filesystem::absolute(cart_file, ec);
  if (ec) abs = cart_file;
  const std::filesystem::path canon =
      std::filesystem::weakly_canonical(abs, ec);
  if (!ec) abs = canon;
  return picogx_fallback_path(dir, abs.lexically_normal().generic_string(),
                              archive_entry);
}

// `path` is a regular file (not a symlink, a directory, or missing).
bool pgx_is_regular(const std::string& path) {
  if (path.empty()) return false;
  std::error_code ec;
  const auto st = std::filesystem::symlink_status(path, ec);
  return !ec && std::filesystem::is_regular_file(st);
}

// Read `path` into the save buffer when it is a regular file. A symlink or a
// directory planted there is refused (and later replaced, not written
// through: the write renames a new file over it).
bool pgx_read_save(const std::string& path) {
  std::error_code ec;
  const auto st = std::filesystem::symlink_status(path, ec);
  if (ec || !std::filesystem::exists(st)) return false;
  if (!std::filesystem::is_regular_file(st)) {
    LOG_ERROR("PicoGX: " << path << " is not a regular file; not loading it");
    return false;
  }
  FILE* f = fopen(path.c_str(), "rb");
  if (f == nullptr) {
    LOG_ERROR("PicoGX: cannot read " << path);
    return false;
  }
  const size_t n = fread(g_pgx.save.data(), 1, g_pgx.save.size(), f);
  (void)n;  // a short file leaves the rest blank
  fclose(f);
  return true;
}

// Write the save buffer to `path` atomically: a temp file beside it, flushed
// and closed, then renamed over it - a crash or a full disk leaves the
// previous save whole. The temp name carries the pid: two emulators on one
// cartridge never write the same temp file.
bool pgx_write_save(const std::string& path) {
  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::path(path).parent_path(),
                                      ec);
  const std::string tmp =
      path + "." + std::to_string(startup_manifest_self_pid()) + ".tmp";
  FILE* f = fopen(tmp.c_str(), "wb");
  if (f == nullptr) return false;
  const bool written =
      fwrite(g_pgx.save.data(), 1, g_pgx.save.size(), f) == g_pgx.save.size();
  const bool flushed = fflush(f) == 0;
  const bool closed = fclose(f) == 0;
  if (written && flushed && closed) {
    std::filesystem::rename(tmp, path, ec);
    if (!ec) return true;
  }
  std::filesystem::remove(tmp, ec);
  return false;
}

// Write the buffer: to the primary, or when that fails to the fallback. A
// primary write removes the fallback twin, so the primary is the one source
// of truth again. False when neither could be written.
bool pgx_write_both() {
  if (pgx_write_save(g_pgx.primary)) {
    if (pgx_is_regular(g_pgx.fallback)) {
      std::error_code ec;
      std::filesystem::remove(g_pgx.fallback, ec);
    }
    g_pgx.primary_warned = false;
    LOG_INFO("PicoGX: save committed to " << g_pgx.primary);
    return true;
  }
  if (!g_pgx.primary_warned) {
    LOG_ERROR("PicoGX: cannot write "
              << g_pgx.primary << (g_pgx.fallback.empty() ? "" : "; trying ")
              << g_pgx.fallback);
    g_pgx.primary_warned = true;
  }
  if (!g_pgx.fallback.empty() && pgx_write_save(g_pgx.fallback)) {
    LOG_INFO("PicoGX: save committed to " << g_pgx.fallback);
    return true;
  }
  return false;
}

// Write the .SAV if the program committed since the last write. A failed
// write is logged once per commit and tried again every kPgxRetryFrames
// frames, or at once on a new commit; `force` tries now (an unplug, a stop).
void pgx_write_pending(Bridge& b, bool force) {
  if (g_pgx.save.empty()) return;
  const uint32_t c = b.machine.picogx_commits();
  if (c == g_pgx.seen && !g_pgx.pending) return;
  if (!force && g_pgx.pending && c == g_pgx.failed_at && g_pgx.retry_in > 0) {
    --g_pgx.retry_in;
    return;
  }
  if (pgx_write_both()) {
    g_pgx.seen = c;
    g_pgx.pending = false;
    g_pgx.retry_in = 0;
    return;
  }
  if (!g_pgx.pending || c != g_pgx.failed_at)
    LOG_ERROR("PicoGX: the save is not on disk (cannot write "
              << g_pgx.primary << (g_pgx.fallback.empty() ? "" : " nor ")
              << g_pgx.fallback << "); retrying");
  g_pgx.pending = true;
  g_pgx.failed_at = c;
  g_pgx.retry_in = kPgxRetryFrames;
}

// Before the buffer goes (a swap, a rebuild, the PicoGX switched off): one
// last write of a commit that is on no disk, and if that fails too, say so -
// the save is lost and nothing else will tell the user.
void pgx_release(Bridge& b) {
  if (!g_pgx.pending) return;  // (never set without a save buffer)
  pgx_write_pending(b, true);
  if (g_pgx.pending)
    LOG_ERROR(
        "PicoGX: SAVE LOST - the cartridge's last save could not be "
        "written to "
        << g_pgx.primary << (g_pgx.fallback.empty() ? "" : " nor ")
        << g_pgx.fallback);
}

void pgx_unplug(Bridge& b) {
  pgx_release(b);
  b.machine.attach_picogx(nullptr);  // first: the Device holds g_pgx.save
  g_pgx = PicoGxHost{};
}

void pgx_plug(Bridge& b) {
  pgx_unplug(b);  // the outgoing buffer, if any, is about to be replaced
  if (!CPC.devices.picogx || CPC.model != 3 || pbCartridgeImage == nullptr)
    return;
  g_pgx.save.assign(0x4000, 0x00);
  const std::string entry = slot_archive_entry(CPC.cartridge);
  g_pgx.primary = picogx_save_path(CPC.cartridge.file, entry);
  g_pgx.fallback = pgx_fallback_for(CPC.cartridge.file, entry);
  // A fallback exists only when the last write could not reach the primary:
  // a primary write removes it. So it is the save whenever it is there - no
  // mtimes compared across two filesystems (network mounts, FAT's 2 s local
  // stamps, clock skew).
  if (!pgx_is_regular(g_pgx.fallback) || !pgx_read_save(g_pgx.fallback))
    pgx_read_save(g_pgx.primary);
  b.machine.attach_picogx(g_pgx.save.data());
  // The real busy time is unmeasured (docs/hardware/picogx.md §2).
  b.machine.picogx_set_busy_frames(
      picogx_busy_frames(CPC.devices.picogx_busy_ms));
  g_pgx.seen = b.machine.picogx_commits();
}

// The buffer drive `unit`'s image is in, or nullptr when it has none.
std::vector<uint8_t>* disc_buffer(Bridge& b, uint8_t unit) {
  size_t len = 0;
  if (fdc_media_image_unit(b.machine.fdc(), unit, len) == nullptr)
    return nullptr;
  if (unit != 0) return &b.media_b;
  return fdc_media_flux_scp(b.machine.fdc(), len) != nullptr
             ? &b.machine.flux_overlay()
             : &b.media;
}

// Around a tier bench slice: the machine as it is now, and with it the media,
// which are host memory outside save_devices(). While it runs nothing goes to
// the host (Bridge::benching), the hard discs are unplugged and the drives
// hold copies: a sample may write to an image, and FORMAT may reallocate it.
void bench_slice_begin(Bridge& b) {
  drain_printer(b, pfoPrinter);  // the program's own bytes
  b.bench_snap = b.machine.save_devices();
  b.bench_line_in = b.machine.line_in_pos();
  b.bench_pgx = g_pgx.save;
  const auto* fdc = static_cast<const uint8_t*>(b.machine.fdc()->self);
  b.bench_fdc.assign(fdc, fdc + fdc_state_size());
  for (const uint8_t unit : {uint8_t{0}, uint8_t{1}}) {
    std::vector<uint8_t>* const disc = disc_buffer(b, unit);
    if (disc == nullptr) continue;
    b.bench_disc[unit] = *disc;
    disc->swap(b.bench_disc[unit]);  // the disc itself waits in bench_disc
    fdc_media_move_image(b.machine.fdc(), unit, disc->data());
  }
  for (const int d : {0, 1}) {
    if (!b.ide_img[d].empty()) b.machine.symbiface_detach_ide(d);
  }
  b.benching = true;
}

void bench_slice_end(Bridge& b) {
  b.benching = false;
  // Keys the firmware looked at in the slice are not seen by the program.
  (void)b.machine.take_key_scanned_rows();
  drain_printer(b, nullptr);  // nor is what the slice printed kept
  for (const int d : {0, 1}) {
    if (!b.ide_img[d].empty())
      b.machine.symbiface_attach_ide(d, b.ide_img[d].data(),
                                     b.ide_img[d].size());
  }
  b.machine.load_devices(b.bench_snap);
  b.machine.set_line_in_pos(b.bench_line_in);  // the frame's own samples
  // After load_devices(), which ends a disc write or FORMAT under way. This
  // brings it back, and with it the address of the disc's own buffer.
  std::memcpy(b.machine.fdc()->self, b.bench_fdc.data(), b.bench_fdc.size());
  for (const uint8_t unit : {uint8_t{0}, uint8_t{1}}) {
    std::vector<uint8_t>* const disc = disc_buffer(b, unit);
    if (disc != nullptr) disc->swap(b.bench_disc[unit]);
  }
  // In place: the Device holds the buffer's address.
  std::copy(b.bench_pgx.begin(), b.bench_pgx.end(), g_pgx.save.begin());
}

void sync_picogx(Bridge& b) {
  if (g_pgx.save.empty()) return;
  b.machine.picogx_frame();  // the busy time after a commit
  pgx_write_pending(b, false);
}

// Refresh the DS1216 SmartWatch clock from the host (smartwatch-device.md §4).
void sync_smartwatch(Bridge& b) {
  if (!g_smartwatch.enabled) return;
  const time_t now_t = time(nullptr);
  uint8_t t8[8];
  smartwatch_encode_time(*localtime(&now_t), t8);
  b.machine.set_smartwatch_time(t8);
}

// Move the SDL/IPC-accumulated whole mickeys into the AMX Device, then zero the
// legacy accumulator (amx-mouse-device.md §3).
void sync_amx_mouse(Bridge& b) {
  if (!g_amx_mouse.enabled) return;
  const int mx = g_amx_mouse.mickey_x, my = g_amx_mouse.mickey_y;
  g_amx_mouse.mickey_x -= mx;
  g_amx_mouse.mickey_y -= my;
  b.machine.amx_mouse_feed(mx, my, g_amx_mouse.buttons);
}

}  // namespace

void subcycle_bridge_sync_probe() {
  // Bench mirror: the legacy lists are the UI's editing model until Wave 1
  // deletes them; the probe is the truth that actually fires. Runs both
  // AFTER each frame (debug_sync) and BEFORE each frame (the emulation
  // loop): a list edit made while paused at a hit must reach the probe
  // before the resumed frame runs, or a just-cleared breakpoint re-fires
  // off the stale mirror within milliseconds and re-pauses — the resume
  // livelock of beads-4gf9.
  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  Bridge& b = g_bridge;
  if (!b.active) return;
  CpcStopCoordinationGuard const coordination;
  const Device* pr = b.machine.probe();
  probe_clear_exec(pr);
  for (const auto& bp : z80_list_breakpoints_ref())
    probe_add_exec(pr, static_cast<uint16_t>(bp.address));
  // Legacy old-flavour single breakpoint (z80.break_point — the main loop
  // keeps it re-armed at 0): mirror it into the probe ONLY while an autotype
  // KONCPC_WAITBREAK is in flight (queued or blocking). That covers a
  // `call 0` executing before the queue reaches its WAITBREAK (the hit is
  // then latched for it), while a plain run never pays the debug-engaged
  // tier drop for the always-rearmed break-at-0.
  const bool waitbreak_armed =
      autotype_waitbreak_in_flight() && z80.break_point != Z80_BREAKPOINT_NONE;
  if (waitbreak_armed)
    probe_add_exec(pr, static_cast<uint16_t>(z80.break_point));
  probe_clear_watch(pr);
  for (const auto& wp : z80_list_watchpoints_ref()) {
    const uint16_t len = wp.length ? wp.length : 1;
    probe_add_watch(pr, static_cast<uint16_t>(wp.address), len,
                    (wp.type & READ) ? 1 : 0, (wp.type & WRITE) ? 1 : 0);
  }
  probe_clear_io(pr);
  for (const auto& io : z80_list_io_breakpoints_ref())
    probe_add_io(pr, io.port, io.mask, (io.dir & IO_IN) ? 1 : 0,
                 (io.dir & IO_OUT) ? 1 : 0);
  // IPC events ride the same comparators but never stop the machine
  // (process_probe_hit filters them). One atomic load each while none exist,
  // so an event-free frame keeps the probe -- and the Fast tier -- untouched.
  b.waitbreak_armed = waitbreak_armed;
  b.event_exec_count = ipc_event_pc_addresses(
      b.event_exec.data(), static_cast<int>(b.event_exec.size()));
  for (int i = 0; i < b.event_exec_count; ++i)
    probe_add_exec(pr, b.event_exec[i]);  // -1 on a shared address is fine
  b.event_watch_count = ipc_event_mem_addresses(
      b.event_watch.data(), static_cast<int>(b.event_watch.size()));
  for (int i = 0; i < b.event_watch_count; ++i)
    probe_add_watch(pr, b.event_watch[i], 1, /*on_read=*/0, /*on_write=*/1);
  b.debug_engaged = debug_lists_engaged(b.event_watch_count);
}

void subcycle_bridge_request_tape_seek(uint32_t block_ordinal) {
  g_bridge.tape_seek_req.store(block_ordinal, std::memory_order_relaxed);
}

namespace {

// Was this hit armed for an IPC event (sync_probe's event lists)?
bool event_armed_for(const Bridge& b, const ProbeHit& hit) {
  if (hit.kind == PROBE_HIT_EXEC) {
    const uint16_t* end = b.event_exec.data() + b.event_exec_count;
    return std::find(b.event_exec.data(), end, hit.addr) != end;
  }
  if (hit.kind == PROBE_HIT_MEM_WRITE) {
    const uint16_t* end = b.event_watch.data() + b.event_watch_count;
    return std::find(b.event_watch.data(), end, hit.addr) != end;
  }
  return false;
}

// Did the debugger also arm a stop that this hit can trip? The predicates
// behind process_probe_hit answer "break" for an address no list knows (the
// step machinery relies on that), so an event-only hit must be told apart
// before they see it.
bool debugger_armed_for(const Bridge& b, const ProbeHit& hit) {
  if (hit.kind == PROBE_HIT_EXEC) {
    if (b.waitbreak_armed && hit.addr == z80.break_point) return true;
    for (const auto& bp : z80_list_breakpoints_ref())
      if (bp.address == hit.addr) return true;
    return false;
  }
  for (const auto& wp : z80_list_watchpoints_ref()) {
    const unsigned len = wp.length ? wp.length : 1;
    if (static_cast<uint16_t>(hit.addr - wp.address) < len) return true;
  }
  return false;
}

// Run the commands of the event hits process_probe_hit queued. Called with no
// CpcStopCoordinationGuard held, on the frame runner while the machine is
// parked at the hit, so a command sees the CPU exactly where it fired.
void dispatch_event_hits(Bridge& b) {
  if (b.event_hits.empty()) return;
  // Taken first: a command that runs the machine queues hits of its own.
  std::vector<ProbeHit> hits;
  hits.swap(b.event_hits);
  for (const ProbeHit& hit : hits) {
    if (hit.kind == PROBE_HIT_EXEC)
      ipc_check_pc_events(hit.addr);
    else
      ipc_check_mem_write_events(hit.addr, hit.data);
  }
}

// Sole authority on what a latched probe hit MEANS. Returns 0 when the hit was
// filtered out (already acked -- the caller may keep running), 1 when it is a
// real break the host must report. Called from exactly two places, the frame's
// continue loop and the debug sync, and never twice for the same hit: the
// predicates it uses are stateful (z80_bp_should_fire increments hit_count,
// z80_probe_exec_should_break republishes the PC), so a second opinion would
// be a second side effect (beads-6561).
int process_probe_hit(Bridge& b, const ProbeHit& hit, uint64_t resume_epoch,
                      uint64_t breakpoint_generation) {
  if (event_armed_for(b, hit)) {
    b.event_hits.push_back(hit);
    if (!debugger_armed_for(b, hit)) {
      b.machine.probe_resume();
      return 0;
    }
  }
  if (hit.kind == PROBE_HIT_EXEC && hit.addr == z80.break_point) {
    // The old-flavour single breakpoint (z80.break_point, mirrored into
    // the probe only while a KONCPC_WAITBREAK is in flight): report
    // EC_BREAKPOINT WITHOUT breakpoint_reached, so the main loop takes its
    // legacy else-branch — clear break_point, keep running, release/latch
    // the WAITBREAK. Checked BEFORE should_break: that predicate returns
    // true on an EMPTY list (the step path arms the probe without a list),
    // which would misroute this hit into the pause path. A listed
    // breakpoint at the same address still wins.
    bool listed = false;
    for (const auto& bp : z80_list_breakpoints_ref())
      if (bp.address == hit.addr) {
        listed = true;
        break;
      }
    if (!listed) {
      b.machine.probe_resume();
      return 1;
    }
  }
  bool user_breakpoint_fired = hit.kind != PROBE_HIT_EXEC;
  // The byte a watch hit is about. For a write it is on the data bus when
  // the probe latches. For a read it is not there yet (the memory has not
  // answered; the bus floats at &FF), so it is the byte at the address.
  uint8_t watch_value = hit.data;
  if (hit.kind == PROBE_HIT_EXEC) {
    if (!z80_probe_exec_should_break(hit.addr, user_breakpoint_fired)) {
      b.machine.probe_resume();
      return 0;
    }
  }
  if (hit.kind == PROBE_HIT_MEM_READ || hit.kind == PROBE_HIT_MEM_WRITE) {
    const bool is_write = hit.kind == PROBE_HIT_MEM_WRITE;
    // Pre-access byte: the mem Device commits a CPU write on the NEXT
    // master cycle (one-tick write latch), and run_frame parks on the tick
    // the probe latched — peek_mem still reads the pre-write value here.
    const uint8_t old_val = b.machine.peek_mem(hit.addr);
    if (!is_write) watch_value = old_val;
    if (!z80_probe_watch_should_break(hit.addr, watch_value, is_write,
                                      old_val)) {
      b.machine.probe_resume();
      return 0;
    }
    z80.watchpoint_old = old_val;
  }
  if (hit.kind == PROBE_HIT_IO_READ || hit.kind == PROBE_HIT_IO_WRITE) {
    // The comparator knows the port and the direction; the condition and
    // the pass count of the I/O breakpoint are the host's to judge. Until
    // this filter existed a condition on an I/O breakpoint was accepted and
    // then ignored: every access to the port stopped the machine.
    if (!z80_probe_io_should_break(hit.addr, hit.data,
                                   hit.kind == PROBE_HIT_IO_WRITE)) {
      b.machine.probe_resume();
      return 0;
    }
  }
  b.machine.probe_resume();  // edge consumed: resume continues mid-instruction
  if (hit.kind != PROBE_HIT_EXEC) {
    // A watch / I/O hit latches mid-instruction: the access itself is still
    // in flight (a write reaches RAM a tick later) and so is the rest of the
    // instruction, while PC already points past it.  Stopping there showed
    // memory without the very write that stopped it (WP_VAL=22 beside a RAM
    // byte still 01) and registers half-updated (an LDIR's BC / DE before the
    // byte moved).  Finish the instruction - for a repeating block
    // instruction, the iteration - so the stop is a clean boundary, as the
    // `wait bp` help promises ("just past the instruction that made the
    // access").
    //
    // The rest of the instruction can make another watched access (PUSH or
    // LD (nn),HL into a 2-byte watch, an LDIR with source and destination
    // both watched). It is part of this one stop, which keeps the first
    // hit's address, value and pre-write OLD: left latched, it came back
    // after the resume as a second stop, one instruction late, with an OLD
    // that was the byte just written. An event armed on it still fires.
    std::vector<ProbeHit> same_instruction;
    if (!b.machine.finish_instruction(&same_instruction))
      LOG_ERROR("watch stop at " << std::hex << hit.addr
                                 << ": the instruction did not finish within "
                                    "the tick bound; stopping mid-instruction");
    for (const ProbeHit& more : same_instruction)
      if (event_armed_for(b, more)) b.event_hits.push_back(more);
    b.machine.probe_resume();  // no latch survives the committed stop
  }
  if (hit.kind == PROBE_HIT_EXEC) {
    z80.breakpoint_reached = 1;
    // Clear the watchpoint flag: it was only ever set, never cleared on a
    // successful stop, so once any watchpoint had fired every later EXEC stop
    // still read as "a watchpoint did this" -- and any consumer reporting
    // WATCH= from it published stale WP_ADDR/VAL/OLD forever after.
    z80.watchpoint_reached = 0;
    publish_halt_pc(b, hit.addr);
  } else {
    z80.watchpoint_reached = 1;
    z80.watchpoint_addr = hit.addr;
    z80.watchpoint_value = watch_value;
    z80.watchpoint_io = hit.kind == PROBE_HIT_IO_READ    ? 1
                        : hit.kind == PROBE_HIT_IO_WRITE ? 2
                                                         : 0;
  }
  z80_record_probe_hit_source(user_breakpoint_fired);
  z80_remove_ephemeral_breakpoints_while_coordinated();
  b.pending_real_stop = true;
  b.pending_stop_epoch = resume_epoch;
  b.pending_stop_generation = breakpoint_generation;
  return 1;
}

}  // namespace

// Chip-state views: CRTC / Gate Array / PSG windows, the topbar mode readout
// and the IPC context line (rom:LO,...) read these legacy structs; publish the
// Devices' pin-level truth. debug_sync runs it once per frame, and every path
// that moves the machine while it is paused (a step, a snapshot load) must run
// it too, or those views keep describing the state before the move
// (beads-szc0: after stepping the firmware's ROM-switching OUT, rom:LO still
// showed the pre-pause latch while the CPU view had the RAM paged in).
void subcycle_bridge_sync_chip_views() {
  if (!g_bridge.active) return;
  Bridge& b = g_bridge;
  CrtcRegs cr{};
  crtc_peek(b.machine.crtc(), &cr);
  std::memcpy(CRTC.registers, cr.reg, sizeof(cr.reg));
  CRTC.reg_select = cr.reg_select;
  CRTC.crtc_type = cr.type;
  // The deep 6845 counters the IPC chip-state query prints (Wave-1 peek
  // cutover): every one is real chip state, straight off the Device.
  CRTC.char_count = cr.hcc;
  CRTC.line_count = cr.vcc;
  CRTC.raster_count = cr.ra;
  CRTC.hsw_count = cr.hsw;
  CRTC.vsw_count = cr.vsw;
  CRTC.addr = cr.ma;
  CRTC.reg5 = cr.vta;
  CRTC.sl_count = static_cast<unsigned char>(cr.scanline);
  // Plus PRI scanline (asic_debug reads CRTC.interrupt_sl; 0 = PRI off,
  // matching the legacy semantics and the classic machines).
  {
    AsicRegs ar{};
    asic_peek(b.machine.asic(), &ar);
    CRTC.interrupt_sl = ar.pri_line;
  }
  // Drive mechanics for the status surfaces (drive LED / IPC drive query):
  // the physical head position per unit and the motor latch, off the FDC.
  {
    FdcRegs fr{};
    fdc_peek(b.machine.fdc(), &fr);
    driveA.current_track = fr.track[0];
    driveB.current_track = fr.track[1];
    FDC.motor = fr.motor;
  }
  GateArrayRegs ga{};
  ga_peek(b.machine.gate_array(), &ga);
  GateArray.pen = ga.pen;
  std::memcpy(GateArray.ink_values, ga.ink, sizeof(ga.ink));
  GateArray.scr_mode = ga.mode;
  GateArray.requested_scr_mode = ga.req_mode;
  GateArray.ROM_config = ga.rom_config;
  GateArray.RAM_config = ga.ram_config;
  GateArray.sl_count = ga.sl_count;
  GateArray.hs_count = ga.hs_count;
  GateArray.RAM_bank = ga.ram_config & 7;  // the banking field of &7Fxx fn 3
  {
    MemRegs mr{};
    mem_peek(b.machine.mem(), &mr);
    GateArray.upper_ROM = mr.rom_select;  // the &DFxx upper-ROM latch
  }
  PsgRegs ps{};
  psg_peek(b.machine.psg(), &ps);
  std::memcpy(PSG.RegisterAY.Index, ps.reg, sizeof(ps.reg));
  PSG.reg_select = ps.sel;
}

namespace {
bool holds_kept_disc(const Bridge& b, uint8_t unit) {
  return std::any_of(b.kept_discs.begin(), b.kept_discs.end(),
                     [unit](const DiscToSave& d) { return d.unit == unit; });
}
// Writes to an IDE image that are in no file yet, those of the machine's own
// flag aside.
bool holds_ide_writes(const Bridge& b) {
  return b.ide_unsaved[0] || b.ide_unsaved[1] ||
         holds_kept_disc(b, kFirstIdeUnit) ||
         holds_kept_disc(b, kFirstIdeUnit + 1);
}
}  // namespace

int subcycle_bridge_debug_sync() {
  Bridge& b = g_bridge;
  // Media truth for the UI (fdc-device.md §10): the legacy save-on-eject and
  // "disc altered" indicators read driveA.altered. A disc that left the drive
  // and is on no disk yet counts: quitting would lose it.
  driveA.altered = b.machine.disk_dirty() || holds_kept_disc(b, 0);
  driveB.altered =
      fdc_media_dirty_unit(b.machine.fdc(), 1) != 0 || holds_kept_disc(b, 1);
  g_ide_altered.store(b.machine.symbiface_dirty() || holds_ide_writes(b),
                      std::memory_order_relaxed);
  // Each peripheral's once-per-frame host<->Device sync, named (each inlines
  // at -O2). Order is independent — they touch disjoint Devices.
  sync_peripheral_flags(b);  // enable/plugged flags from the legacy UI toggles
  sync_serial_backend(b);    // file/TCP/tty bytes ↔ rs232 Device
  sync_m4_command(b);        // execute a latched M4 command host-side (§3)
  sync_symbiface(b);         // DS12887 clock + PS/2 FIFO drain
  sync_smartwatch(b);        // DS1216 clock refresh
  sync_picogx(b);            // PicoGX: write the .SAV after a commit
  sync_amx_mouse(b);         // drain the mickey accumulator into the Device
  if (!b.active) return 0;

  subcycle_bridge_sync_probe();

  subcycle_bridge_sync_regs_view();

  // A deck that stopped by itself (the tape's end, a stop block, a block it
  // cannot play) lifts PLAY, or the next line would start it again.
  {
    TapeRegs tr{};
    tape_peek(b.machine.tape(), &tr);
    if (tr.ended != 0) {
      CPC.tape_play_button = 0;
      if (tr.error != 0 && tr.pos < b.tape_media.size()) {
        char what[96];
        std::snprintf(what, sizeof(what),
                      "Tape stopped: block %u is of a kind (0x%02X) that "
                      "cannot be played",
                      static_cast<unsigned>(tr.block) + 1,
                      static_cast<unsigned>(b.tape_media[tr.pos]));
        LOG_ERROR(what);
        set_osd_message(what, 5000);
      }
    }
  }

  // The deck's PLAY button follows the app's tape UI (F4 / menus / IPC).
  b.machine.tape_play_button(CPC.tape_play_button != 0);

  // ── Tape: mirror the sub-cycle deck's live wires back to the legacy host
  // state the tape UI/SFX read. Engine=1 bypasses the z80_OUT_handler +
  // tape.cpp chain that used to drive these, so the status-bar scope
  // (bTapeLevel, gated on CPC.tape_motor), the procedural hiss
  // (drive_sounds_tape), and the audible data signal all went dark. This is the
  // tape counterpart to DriveSoundOverlay (which does the same for the FDC).
  // Nothing here touches the AY — the SFX and the data monitor each render on
  // their own SDL stream.
  {
    const bool play = CPC.tape_play_button != 0;
    const bool motor = b.machine.tape_motor();
    CPC.tape_motor =
        motor ? 0x10 : 0;  // matches legacy (val & 0x10); un-freezes
                           // the scope's sample gate (kon_cpc_ja.cpp)
    bTapeLevel = b.machine.tape_read_level() ? TAPE_LEVEL_HIGH : TAPE_LEVEL_LOW;

    // Mechanics (procedural hiss): edge-fire on the same motor-AND-play
    // condition the legacy io_fire_tape_motor_hooks used. drive_sounds_tape
    // self-gates on the [sound] tape_sounds flag, and renders on the
    // independent SFX stream.
    const bool running = motor && play;
    if (running != b.prev_tape_running) {
      drive_sounds_tape(running);
      b.prev_tape_running = running;
    }

    // Data signal (audible screech): auto-route the cassette RDATA wire to its
    // own playback stream (tape_line_out — never the AY) while the deck plays.
    // Armed once on Play, disarmed on Stop; we only ever touch what WE armed,
    // so a manual IPC `tape` arm is left untouched. Without a device, or after
    // a device change, it stays off until PLAY is pressed again.
    if (!play) b.tape_lineout_tried = false;
    if (play && !tape_line_out_active()) {
      if (!b.tape_lineout_tried) {
        b.tape_lineout_tried = true;
        if (tape_line_out_arm(b.machine, /*data_channel=*/0,
                              /*source_rdata=*/true))
          b.tape_lineout_auto = true;
      }
    } else if (!play && b.tape_lineout_auto) {
      tape_line_out_disarm(b.machine);
      b.tape_lineout_auto = false;
    }
  }

  // Deferred tape block-seek from the UI (Prev/Next): apply on this thread at
  // the frame boundary so the live deck is never repositioned mid-tick.
  {
    const uint32_t seek =
        b.tape_seek_req.exchange(kNoTapeSeek, std::memory_order_relaxed);
    if (seek != kNoTapeSeek) b.machine.tape_seek(seek);
  }

  // Decoded-bits scope (BITS mode): drain the deck's decoded data bits into
  // g_host_tape's ring. The sub-cycle deck knows each bit (hw/tape.cpp
  // pulse_done).
  {
    uint8_t bits[256];
    const int nbits =
        b.machine.tape_drain_bits(bits, static_cast<int>(sizeof(bits)));
    for (int i = 0; i < nbits; ++i) host_tape_push_decoded(bits[i]);
  }

  // Current-block counter: the legacy pbTapeBlock the tape UI tracks never
  // advances under engine=1 (the sub-cycle deck owns the transport), so the
  // "n/M" counter froze at block 0 — which grayed out Prev and made Prev/Next
  // seek relative to the wrong block. Drive the index from the deck's own
  // ordinal so it follows playback and the buttons enable/seek correctly. Both
  // the deck and tape_scan_blocks count CDT blocks in the same order, so the
  // ordinal indexes the host offsets table directly (clamped for safety).
  if (!g_host_tape.block_offsets.empty()) {
    TapeRegs tr{};
    tape_peek(b.machine.tape(), &tr);
    if (tr.attached) {
      const int nblk = static_cast<int>(g_host_tape.block_offsets.size());
      g_host_tape.current_block = static_cast<int>(tr.block) >= nblk
                                      ? nblk - 1
                                      : static_cast<int>(tr.block);
    }
  }

  subcycle_bridge_sync_chip_views();

  PsgRegs ps{};
  psg_peek(b.machine.psg(), &ps);

  // Feed the DevTools PSG oscilloscope. g_psg_scope had NO writer at all --
  // the legacy core used to fill it, engine=1 never did, so the Audio State
  // waveforms drew a flat line of zeros while the register table above showed
  // live values. Same host-mirror gap the tape scope had.
  //
  // One sample per debug-sync (per frame), not per PSG tick: this is a
  // cheap "is it making noise, and roughly how loud" strip, and the sync seam
  // is the only place that already holds a coherent PSG peek. Amplitudes are
  // the per-channel level the chip is actually driving (0..31), sign-extended
  // to the scope's int16 so the plot has something to scale.
  g_psg_scope.push(ps.chan_level[0], ps.chan_level[1], ps.chan_level[2],
                   ps.env_level);

  auto commit_real_stop = [&](const ProbeHit& hit) {
    if (!b.pending_real_stop) return true;  // legacy KONCPC_WAITBREAK
    // What the stop is announced as: the hit itself. An execution breakpoint
    // stops at its own address. A watch or an I/O hit stops inside the
    // instruction that made the access, and its PC is whatever the registers
    // then show, so it is left for the announcement to read.
    CpcRunCause stop;
    stop.addr = hit.addr;
    switch (hit.kind) {
      case PROBE_HIT_EXEC:
        stop.reason = CpcStopReason::Breakpoint;
        stop.has_pc = true;
        stop.pc = hit.addr;
        break;
      case PROBE_HIT_MEM_READ:
      case PROBE_HIT_MEM_WRITE:
        stop.reason = CpcStopReason::Watchpoint;
        stop.access = hit.kind == PROBE_HIT_MEM_READ ? 1 : 2;
        // As process_probe_hit() published it: the byte written, or the
        // byte the read returns.
        stop.value = z80.watchpoint_value;
        if (hit.kind == PROBE_HIT_MEM_WRITE)
          stop.old_value = z80.watchpoint_old;
        break;
      default:  // PROBE_HIT_IO_READ, PROBE_HIT_IO_WRITE
        stop.reason = CpcStopReason::IoBreakpoint;
        stop.access = hit.kind == PROBE_HIT_IO_READ ? 1 : 2;
        // An OUT has its byte on the bus when the probe latches. An IN does
        // not: the device has not answered, and there is nothing to report.
        if (hit.kind == PROBE_HIT_IO_WRITE) stop.value = hit.data;
        break;
    }
    // The hit hook (`wait bp`) is given the PC the announcement reads, never
    // the watched address or the port: those are not where the CPU is.
    word const hook_pc = hit.kind == PROBE_HIT_EXEC
                             ? static_cast<word>(hit.addr)
                             : subcycle_bridge_shown_regs().pc;
    bool const committed = cpc_commit_breakpoint_stop(
        b.pending_stop_epoch, b.pending_stop_generation, stop, hook_pc,
        hit.kind != PROBE_HIT_EXEC);
    b.pending_real_stop = false;
    b.pending_stop_epoch = 0;
    b.pending_stop_generation = 0;
    if (!committed) {
      z80.breakpoint_reached = 0;
      z80.watchpoint_reached = 0;
    }
    return committed;
  };

  if (b.pending_hit_disposition != ProbeDisposition::kNone) {
    // Already judged inside this frame's continue loop; do not re-evaluate.
    const ProbeDisposition disposition = b.pending_hit_disposition;
    const ProbeHit hit = b.pending_hit;
    b.pending_hit_disposition = ProbeDisposition::kNone;
    b.pending_hit = ProbeHit{};
    // subcycle_bridge_sync_regs_view() ran above and overwrote z80.PC with the
    // live mid-fetch PC. Re-publish the halted instruction's identity, the
    // same value process_probe_hit() set (probe spec §3) — otherwise `reg get
    // PC` and the disassembly view point one fetch past the breakpoint.
    if (hit.kind == PROBE_HIT_EXEC) publish_halt_pc(b, hit.addr);
    if (disposition != ProbeDisposition::kBreak) return 0;
    return commit_real_stop(hit) ? 1 : 0;
  }
  ProbeHit hit{};
  int disposition = 0;
  bool has_hit = false;
  {
    CpcStopCoordinationGuard const coordination;
    has_hit = b.machine.probe_hit(&hit);
    if (has_hit) {
      disposition = process_probe_hit(b, hit, coordination.resume_epoch(),
                                      coordination.breakpoint_generation());
    }
  }
  dispatch_event_hits(b);
  if (has_hit) {
    if (disposition == 0) return 0;
    return commit_real_stop(hit) ? 1 : 0;
  }
  return 0;
}

void subcycle_bridge_reset() {
  if (!g_bridge.active) return;
  if (g_m4board.rom_off && g_bridge.m4_loaded) {  // |M4ROMOFF asked for this
    g_bridge.machine.set_m4(false);
    g_bridge.machine.attach_rom(g_m4board.rom_slot, nullptr);
    g_bridge.m4_loaded = false;  // once: the slot is free for another ROM
  }
  g_bridge.machine.reset();
}

namespace {
// defined with the media swap machinery
enum class DiscFate : uint8_t {
  kLeaves,   // swapped out or ejected
  kStays,    // saved while it goes on spinning
  kRebuild,  // the machine is rebuilt around it and reads its file again
};
void flush_dirty_media_unit(Bridge& b, uint8_t unit, DiscFate fate);
void apply_pending_media(Bridge& b);
std::string disc_rescue_dir();
std::string disc_label(const DiscToSave& d);
void tell_saved_elsewhere(const DiscToSave& d, const std::string& path);
void tell_kept(const DiscToSave& d);
}  // namespace

namespace {
// The IDE images' writes, to the files they came from. What a file does not
// take stays in the bridge: the drive goes on with it after a rebuild. On the
// `last_chance` any other file will do.
void flush_sf2_ide(Bridge& b, bool last_chance) {
  if (b.active) {
    const int written = sf2_media_dirty(b.machine.symbiface());
    for (int d = 0; d < 2; ++d) {
      if (((written >> d) & 1) != 0 && !b.ide_img[d].empty())
        b.ide_unsaved[d] = true;
    }
    b.machine.symbiface_mark_clean();
  }
  for (int d = 0; d < 2; ++d) {
    if (!b.ide_unsaved[d]) continue;
    DiscToSave image = take_ide_image(b, d);
    std::string saved;
    if (last_chance)
      saved = disc_save(image, disc_rescue_dir, true);
    else if (disc_save_to_its_file(image))
      saved = image.path;
    if (saved.empty()) {
      tell_kept(image);
    } else if (saved != image.path) {
      tell_saved_elsewhere(image, saved);
    } else {
      LOG_INFO("subcycle engine: " << disc_label(image) << " written back to "
                                   << saved);
    }
    b.ide_unsaved[d] = saved.empty();
    if (saved == image.path) b.ide_stamp[d] = disc_file_stamp(saved);
    b.ide_path[d] = std::move(image.path);
    b.ide_img[d] = std::move(image.bytes);  // the same buffer: the board's
  }
  g_ide_altered.store(holds_ide_writes(b), std::memory_order_relaxed);
}
}  // namespace

bool subcycle_bridge_ide_altered() {
  return g_ide_altered.load(std::memory_order_relaxed);
}

bool subcycle_bridge_attach_ide(std::string& failed) {
  Bridge& b = g_bridge;
  if (!b.active || !g_symbiface.enabled) return true;
  return fit_ide_images(b, failed);
}

void subcycle_bridge_write_back_discs() {
  Bridge& b = g_bridge;
  if (b.active) {
    // a commit made while debugger-stepping never ran debug_sync: pick it up
    // (as subcycle_bridge_stop does) before pgx_release looks at `pending`
    pgx_write_pending(b, true);
    // the discs leave with the process, as on an eject
    flush_dirty_media_unit(b, 0, DiscFate::kLeaves);
    flush_dirty_media_unit(b, 1, DiscFate::kLeaves);
  }
  flush_sf2_ide(b, true);  // and the IDE images theirs (beads-ssqd)
  // These outlive a machine whose rebuild failed.
  save_kept_discs(b, true);
  // and the PicoGX a commit still on no disk: one last write, SAVE LOST if
  // that fails too - the buffer goes with the process
  pgx_release(b);
}

void subcycle_bridge_stop() {
  Bridge& b = g_bridge;
  pgx_write_pending(b, true);  // a commit the last frame's sync has not written
  // A swap still queued belongs to this machine: left waiting, it would put
  // a disc as it was read earlier over the one the next machine starts with.
  if (b.active) apply_pending_media(b);
  // a rebuild: both discs keep their writes
  flush_dirty_media_unit(b, 0, DiscFate::kRebuild);
  flush_dirty_media_unit(b, 1, DiscFate::kRebuild);
  subcycle_bridge_apply_disc_renames();  // the next machine reads those files
  flush_sf2_ide(b, false);               // and the IDE images keep theirs
  subcycle_bridge_keep_silicon_disc();
  b.presenter.reset();
  // A restart builds a fresh Machine, so every one-shot "already fitted" latch
  // has to fall with it. Left set, they silently unfit the M4 on the next
  // subcycle_bridge_start() -- the gate there is `enabled && !loaded` -- and
  // the firmware taps get registered on top of the
  // old ones, so the telnet console prints every mirrored character twice.
  b.m4_loaded = false;
  b.pending_hit_disposition =
      ProbeDisposition::kNone;  // belongs to the machine being torn down
  b.pending_hit = ProbeHit{};
  b.pending_real_stop = false;
  b.pending_stop_epoch = 0;
  b.pending_stop_generation = 0;
  b.event_hits.clear();  // their commands target the old machine too
  b.published = Z80Regs{};
  b.parked_on_fetch = false;
  b.machine.clear_taps();
  b.active = false;
}

uint64_t subcycle_bridge_disc_saves() {
  return g_disc_saves.load(std::memory_order_acquire);
}

namespace {
void drop_disc_rename(Bridge& b, uint8_t unit) {
  std::scoped_lock const lock(b.rename_mutex);
  b.renames[unit & 1] = DiscRename{};
}
}  // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): external API consumed by other
// translation units/tests; internal linkage would break the link
void subcycle_bridge_insert_media(std::vector<uint8_t> bytes, bool flux,
                                  uint8_t unit, std::string path,
                                  std::string archive_entry,
                                  uint64_t saves_seen,
                                  const DiscFileStamp* as_read) {
  Bridge& b = g_bridge;
  if (!b.active || bytes.empty()) return;
  PendingSwap swap;
  swap.stamp = as_read != nullptr ? *as_read : disc_file_stamp(path);
  swap.kind = flux ? PendingMedia::kFlux : PendingMedia::kDisk;
  swap.bytes = std::move(bytes);
  swap.path = std::move(path);
  swap.entry = std::move(archive_entry);
  swap.saves_seen = std::min(saves_seen, subcycle_bridge_disc_saves());
  drop_disc_rename(b, unit);
  std::scoped_lock const lock(b.swap_mutex);
  b.swap_disc[unit & 1] = std::move(swap);
  b.swap_queued.store(true, std::memory_order_release);
}

// NOLINTNEXTLINE(misc-use-internal-linkage): external API consumed by other
// translation units/tests; internal linkage would break the link
void subcycle_bridge_insert_tape(std::vector<uint8_t> bytes) {
  Bridge& b = g_bridge;
  if (!b.active || bytes.empty()) return;
  std::scoped_lock const lock(b.swap_mutex);
  b.swap_tape = PendingSwap{};
  b.swap_tape.kind = PendingMedia::kTape;
  b.swap_tape.bytes = std::move(bytes);
  b.swap_queued.store(true, std::memory_order_release);
}

void subcycle_bridge_refresh_asic_view() {
  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  Bridge& b = g_bridge;
  if (!b.active) return;
  const Device* ad = b.machine.asic();
  AsicRegs ar{};
  asic_peek(ad, &ar);
  asic.locked = ar.locked != 0;
  asic.lockSeqPos = asic_lock_pos(ad);
  asic.hscroll = ar.hscroll;
  asic.vscroll = ar.vscroll;
  asic.extend_border = ar.extend_border != 0;
  asic.interrupt_vector = ar.int_vector;
  asic.raster_interrupt = ar.pri_line != 0;
  for (int i = 0; i < 16; ++i) {
    uint16_t x = 0, y = 0;
    uint8_t mx = 0, my = 0;
    asic_vid_sprite_attr(ad, i, &x, &y, &mx, &my);
    asic.sprites_x[i] = static_cast<int16_t>(x);
    asic.sprites_y[i] = static_cast<int16_t>(y);
    asic.sprites_mag_x[i] = mx;
    asic.sprites_mag_y[i] = my;
    for (int sx = 0; sx < 16; ++sx)
      for (int sy = 0; sy < 16; ++sy) {
        const uint8_t pix = asic_vid_sprite_pixel(ad, i, sx, sy);
        // View convention (asic_debug): palette index + 16, 0 = transparent.
        asic.sprites[i][sx][sy] = pix ? static_cast<byte>(pix + 16) : 0;
      }
  }
  for (int c = 0; c < 3; ++c) {
    uint16_t src = 0, loop = 0, loops = 0, pause = 0, ticks = 0;
    uint8_t pre = 0, en = 0, irq = 0;
    asic_dma_regs(ad, c, &src, &pre, &en);
    asic_dma_debug(ad, c, &loop, &loops, &pause, &ticks, &irq);
    asic.dma.ch[c].source_address = src;
    asic.dma.ch[c].loop_address = loop;
    asic.dma.ch[c].prescaler = pre;
    asic.dma.ch[c].enabled = en != 0;
    asic.dma.ch[c].interrupt = irq != 0;
    asic.dma.ch[c].pause_ticks = pause;
    asic.dma.ch[c].tick_cycles = static_cast<byte>(ticks);
    asic.dma.ch[c].loops = loops;
  }
  // Register-page snapshot (asic_debug's palette dump reads it).
  for (int off = 0; off < 0x4000; ++off)
    pbRegisterPage[off] = asic_page_peek(ad, static_cast<uint16_t>(off));
}

void subcycle_bridge_eject_tape() {
  Bridge& b = g_bridge;
  if (!b.active) return;
  std::scoped_lock const lock(b.swap_mutex);
  b.swap_tape = PendingSwap{};
  b.swap_tape.kind = PendingMedia::kEject;
  b.swap_queued.store(true, std::memory_order_release);
}

void subcycle_bridge_mf2_stop() {
  g_bridge.mf2_stop.store(true, std::memory_order_release);
}

void subcycle_bridge_set_picogx_pref_dir_for_test(const std::string& dir) {
  g_pgx_pref_override = dir;
}

void subcycle_bridge_attach_cartridge() {
  if (!g_bridge.active || pbCartridgeImage == nullptr) return;
  // the outgoing cartridge's last commit, before its save buffer goes
  pgx_write_pending(g_bridge, true);
  g_bridge.machine.attach_cartridge(pbCartridgeImage.get(), cpr_image_bytes());
  g_bridge.plus_cart = true;
  pgx_plug(g_bridge);
}

void subcycle_bridge_attach_rom_slot(int slot, const uint8_t* rom16k) {
  if (!g_bridge.active) return;  // start() attaches every slot on the way up
  if (slot < 0 || slot >= MAX_ROM_SLOTS) return;
  g_bridge.machine.attach_rom(slot, board_rom(g_bridge, slot, rom16k));
}

void subcycle_bridge_eject_media(uint8_t unit) {
  Bridge& b = g_bridge;
  if (!b.active) return;
  drop_disc_rename(b, unit);
  std::scoped_lock const lock(b.swap_mutex);
  b.swap_disc[unit & 1] = PendingSwap{};
  b.swap_disc[unit & 1].kind = PendingMedia::kEject;
  b.swap_queued.store(true, std::memory_order_release);
}

bool subcycle_bridge_pull_drive_view(uint8_t unit) {
  Bridge& b = g_bridge;
  if (!b.active) return false;
  // A load or eject made while the machine is paused is only queued: the Z80
  // thread applies it at its next frame boundary, which never comes while
  // paused. Pulling now would read the outgoing disc over the host view the
  // load just filled, and a later push would cancel the queued swap and lose
  // the load. The caller holds the pause lease, so apply it here first.
  apply_pending_media(b);
  unit = unit & 1;
  t_drive* drive = unit == 0 ? &driveA : &driveB;
  size_t len = 0;
  const uint8_t* image = fdc_media_image_unit(b.machine.fdc(), unit, len);
  if (image == nullptr || len == 0) {
    // Empty drive / read-only flux: leave the host view alone so tools can
    // still show a previously loaded sector mirror (IPF best-effort).
    return false;
  }
  return dsk_load_bytes(image, len, drive) == 0;
}

bool subcycle_bridge_push_drive_view(uint8_t unit) {
  Bridge& b = g_bridge;
  if (!b.active) return false;
  unit = unit & 1;
  t_drive* drive = unit == 0 ? &driveA : &driveB;
  if (drive->tracks == 0) return false;

  std::vector<uint8_t> bytes;
  if (dsk_to_bytes(drive, bytes) != 0 || bytes.empty()) return false;

  // What the host shows in the drive may still be queued, a disc or an eject:
  // apply it first, or the edit would land in the outgoing disc and its file.
  apply_pending_media(b);

  size_t cur_len = 0;
  const uint8_t* cur = fdc_media_image_unit(b.machine.fdc(), unit, cur_len);
  size_t scp_len = 0;
  const bool flux =
      unit == 0 && fdc_media_flux_scp(b.machine.fdc(), scp_len) != nullptr;

  if (flux) {
    if (cur != nullptr && cur_len == bytes.size()) {
      // Writable flux: edit the DSK overlay in place so clean-track flux
      // serving stays attached (insert_disk would drop the SCP backing).
      // Only the tracks that differ stop being served from the flux.
      if (fdc_media_update_image(b.machine.fdc(), unit, bytes.data(),
                                 bytes.size()) != 0) {
        LOG_ERROR("subcycle engine: push drive A rejected (bad image)");
        return false;
      }
      drive->altered = true;
      return true;
    }
    LOG_ERROR(
        "subcycle engine: cannot push host edits onto flux without a "
        "same-size DSK overlay (insert_disk would drop the SCP backing)");
    return false;
  }

  std::vector<uint8_t>& buf = unit == 0 ? b.media : b.media_b;
  buf = std::move(bytes);
  if (!b.machine.insert_disk(buf, unit)) {
    LOG_ERROR("subcycle engine: push drive " << (unit ? 'B' : 'A')
                                             << " rejected (bad image)");
    return false;
  }
  fdc_media_mark_dirty_unit(b.machine.fdc(), unit);
  drive->altered = true;
  LOG_INFO("subcycle engine: drive " << (unit ? 'B' : 'A')
                                     << " updated from host disc tools ("
                                     << buf.size() << " bytes)");
  return true;
}

void subcycle_bridge_rollback_host_view(uint8_t unit,
                                        const std::vector<uint8_t>& snapshot) {
  unit = unit & 1;
  if (subcycle_bridge_pull_drive_view(unit)) return;
  t_drive* drive = unit == 0 ? &driveA : &driveB;
  if (!snapshot.empty() &&
      dsk_load_bytes(snapshot.data(), snapshot.size(), drive) == 0) {
    return;
  }
  dsk_eject_host(drive);
}

namespace {

// Persistence (fdc-device.md §10): the machine mutates the DSK buffer in
// place; when it diverged, write it back to its file — a real CPC's writes
// land on the real disc. Called before the buffer is replaced or dropped.

// A disc no file would take is tried again after this many frames (~10 s).
constexpr int kKeptRetryFrames = 500;

// The folder a disc goes to when it has no file, or neither that file nor its
// folder can be written: the one screenshots go to, else the preferences.
std::string disc_rescue_dir() {
  return writable_dir_or(CPC.sdump_dir, pgx_pref_dir);
}

// What to call the disc in messages: its entry or file name.
std::string disc_label(const DiscToSave& d) {
  std::string name = std::filesystem::path(d.entry.empty() ? d.path : d.entry)
                         .filename()
                         .string();
  if (name.empty()) name = "the disc";
  static const char* const kWhere[] = {"Drive A", "Drive B", "IDE master",
                                       "IDE slave"};
  return std::string(kWhere[d.unit & 3]) + ": " + name;
}

constexpr uint32_t kDiscMessageMs = 8000;  // long enough to read a path

// The disc went to a file other than its own: say which one, and put it on
// the Recent list (any thread may stage; the main thread does the rest).
void tell_saved_elsewhere(const DiscToSave& d, const std::string& path) {
  LOG_INFO("subcycle engine: " << disc_label(d) << " saved as " << path);
  set_osd_message(disc_label(d) + " saved as " + path, kDiscMessageMs);
  if (d.unit < kFirstIdeUnit) ipc_mru_stage(&t_CPC::mru_disks, path);
}

// No file took the disc: it is kept in memory.
void tell_kept(const DiscToSave& d) {
  LOG_ERROR("subcycle engine: " << disc_label(d) << " (" << d.path
                                << ") cannot be saved anywhere");
  set_osd_message(disc_label(d) +
                      " could not be saved. Its changes are kept in memory "
                      "and tried again: free some disk space.",
                  kDiscMessageMs);
}

// The disc in drive `unit`, as it would be saved. False: nothing to save.
bool disc_in_drive(Bridge& b, uint8_t unit, DiscToSave& d) {
  // The disc's own file, not CPC.driveA/B.file: by the time a load's swap
  // is applied that names the incoming disc, and this one's bytes would be
  // written over it (beads-11us).
  d.unit = unit;
  d.path = b.media_path[unit];
  d.entry = b.media_entry[unit];
  d.stamp = b.media_stamp[unit];
  size_t scp_len = 0;
  if (unit == 0 && fdc_media_flux_scp(b.machine.fdc(), scp_len) != nullptr) {
    if (!disc_flux_image(b.machine.fdc(), d)) return false;
    if (b.media_keeps_file[unit]) d.fits_its_file = false;
    return true;
  }
  d.bytes = unit == 0 ? b.media : b.media_b;
  d.ext = ".dsk";
  d.fits_its_file =
      !d.path.empty() && d.entry.empty() && !b.media_keeps_file[unit];
  return !d.bytes.empty();
}

MediaSlot drive_slot(uint8_t unit) {
  return unit == 0 ? MediaSlot::DriveA : MediaSlot::DriveB;
}

// The disc in drive `unit` has the file `to` now, `from` (or none) before.
void queue_disc_rename(Bridge& b, uint8_t unit, const std::string& from,
                       const std::string& to) {
  std::scoped_lock const lock(b.rename_mutex);
  DiscRename& r = b.renames[unit];
  // The slot has not seen the one before yet: it still names its `from`.
  if (!r.queued) r.from = from;
  r.to = to;
  r.queued = true;
}

// Shared write-back core for drive A and drive B. disc_save() picks the file.
void flush_dirty_media_unit(Bridge& b, uint8_t unit, DiscFate fate) {
  unit &= 1;
  const bool dirty = fdc_media_dirty_unit(b.machine.fdc(), unit) != 0;
  if (!dirty && !b.media_owed[unit]) return;
  DiscToSave disc;
  if (!disc_in_drive(b, unit, disc)) return;
  const std::string saved = disc_save(disc, disc_rescue_dir);
  bool& altered = unit == 0 ? driveA.altered : driveB.altered;
  if (saved.empty()) {
    tell_kept(disc);
    altered = true;
    if (fate == DiscFate::kStays) return;  // still in the drive, still dirty
    fdc_media_mark_clean_unit(b.machine.fdc(), unit);  // kept_discs has it
    b.media_owed[unit] = false;
    if (fate == DiscFate::kLeaves) b.writes_went[unit].unsaved = true;
    b.kept_discs.push_back(std::move(disc));
    b.kept_retry_in = kKeptRetryFrames;
    return;
  }
  g_disc_saves.fetch_add(1, std::memory_order_acq_rel);
  fdc_media_mark_clean_unit(b.machine.fdc(), unit);
  b.media_owed[unit] = false;
  altered = false;
  b.media_stamp[unit] = disc_file_stamp(saved);
  if (saved == disc.path) {
    LOG_INFO("subcycle engine: " << disc_label(disc) << " written back to "
                                 << saved);
    return;
  }
  tell_saved_elsewhere(disc, saved);
  if (fate == DiscFate::kLeaves) {
    b.writes_went[unit].saved_as = ipc_mru_canonical_path(saved);
    return;
  }
  // The disc is still this drive's, and the rebuilt machine reads the
  // drive's file again: from the old one that would be the disc without its
  // writes.
  b.media_path[unit] = saved;
  b.media_entry[unit].clear();
  b.media_keeps_file[unit] = false;
  queue_disc_rename(b, unit, disc.path, saved);
}

// Tries the discs that found no file again. `last_chance`: they go with the
// process.
void save_kept_discs(Bridge& b, bool last_chance) {
  for (auto it = b.kept_discs.begin(); it != b.kept_discs.end();) {
    const std::string saved = disc_save(*it, disc_rescue_dir, last_chance);
    if (saved.empty()) {
      if (last_chance)
        LOG_ERROR("subcycle engine: CHANGES LOST - " << disc_label(*it) << " ("
                                                     << it->path
                                                     << ") could not be saved");
      ++it;
      continue;
    }
    g_disc_saves.fetch_add(1, std::memory_order_acq_rel);
    tell_saved_elsewhere(*it, saved);
    it = b.kept_discs.erase(it);
  }
  b.kept_retry_in = kKeptRetryFrames;
}

// A disc kept in memory because no file took it, wanted again: it goes back
// in the drive instead of what its file holds. Not when the file was
// replaced since; it is another disc then. Drive B plays no flux.
bool take_kept_disc(Bridge& b, uint8_t unit, const std::string& path,
                    const std::string& entry, DiscToSave& out) {
  if (b.kept_discs.empty()) return false;  // the stamp reads the whole file
  const DiscFileStamp now = disc_file_stamp(path);
  for (auto it = b.kept_discs.end(); it != b.kept_discs.begin();) {
    --it;  // the newest first
    if (it->unit >= kFirstIdeUnit) continue;
    if (!disc_same_file(it->path, path) || it->entry != entry) continue;
    if (unit != 0 && it->ext != ".dsk") continue;
    if (now.exists && now != it->stamp) continue;
    out = std::move(*it);
    b.kept_discs.erase(it);
    return true;
  }
  return false;
}

// Brings a queued disc up to date with what was saved since it was read: the
// disc that just left a drive may have been this very file.
// Returns true when the disc has writes that are in no file yet.
bool refresh_incoming_disc(Bridge& b, uint8_t unit, PendingSwap& in) {
  DiscToSave kept;
  if (take_kept_disc(b, unit, in.path, in.entry, kept)) {
    in.kind = kept.ext == ".dsk" ? PendingMedia::kDisk : PendingMedia::kFlux;
    in.bytes =
        in.kind == PendingMedia::kDisk
            ? std::move(kept.bytes)
            : flux::to_scp(kept.bytes.data(), kept.bytes.size(), kept.ext);
    in.stamp = kept.stamp;
    in.keeps_file = !kept.fits_its_file;
    return true;
  }
  if (in.path.empty() || !in.entry.empty() ||
      in.saves_seen == subcycle_bridge_disc_saves())
    return false;
  const DiscFileStamp now = disc_file_stamp(in.path);
  std::string ext;
  std::string entry;
  t_slot file{};
  file.drive = unit == 0 ? DRIVE::DSK_A : DRIVE::DSK_B;
  file.file = in.path;
  std::vector<uint8_t> bytes = read_media_file(file, ext, entry);
  if (in.kind == PendingMedia::kFlux && !bytes.empty())
    bytes = flux::to_scp(bytes.data(), bytes.size(), ext);
  if (bytes.empty()) return false;
  in.bytes = std::move(bytes);
  in.stamp = now;
  return false;
}

void apply_disc_swap(Bridge& b, uint8_t unit, PendingSwap in) {
  const char* drive = unit == 0 ? "A" : "B";
  if (in.kind == PendingMedia::kNone) return;
  if (in.kind == PendingMedia::kFlux && unit != 0) {
    // Reject BEFORE touching the drive's buffer: the FDC still holds it, and
    // replacing it here would dangle that pointer.
    LOG_ERROR("subcycle engine: flux is drive-A-only — swap ignored");
    return;
  }
  // the outgoing disc keeps its writes
  b.writes_went[unit] = DiscWritesWent{};
  flush_dirty_media_unit(b, unit, DiscFate::kLeaves);
  drop_disc_rename(b, unit);
  if (in.kind == PendingMedia::kEject) {
    b.machine.eject_disk(unit);
    b.media_path[unit].clear();
    b.media_entry[unit].clear();
    b.media_keeps_file[unit] = false;
    dsk_media_changed(unit);
    LOG_INFO("subcycle engine: drive " << drive << " ejected");
    return;
  }
  // The same file in the other drive: its writes belong to this disc too.
  if (in.entry.empty() && disc_same_file(b.media_path[unit ^ 1], in.path))
    flush_dirty_media_unit(b, unit ^ 1, DiscFate::kStays);
  const bool unsaved = refresh_incoming_disc(b, unit, in);
  std::vector<uint8_t>& buf = unit == 0 ? b.media : b.media_b;
  buf = std::move(in.bytes);
  b.media_path[unit] = std::move(in.path);
  b.media_entry[unit] = std::move(in.entry);
  b.media_stamp[unit] = in.stamp;
  b.media_keeps_file[unit] = in.keeps_file;
  const bool flux = in.kind == PendingMedia::kFlux;
  const bool ok = flux ? b.machine.insert_flux(buf.data(), buf.size())
                       : b.machine.insert_disk(buf, unit);
  if (ok) {
    if (unsaved) fdc_media_mark_unsaved_unit(b.machine.fdc(), unit);
    LOG_INFO("subcycle engine: drive " << drive << " hot-swapped ("
                                       << buf.size() << " bytes"
                                       << (flux ? ", flux)" : ")"));
  } else {
    LOG_ERROR("subcycle engine: drive " << drive
                                        << " hot-swap rejected (bad image)");
    b.machine.eject_disk(unit);
    b.media_path[unit].clear();
    b.media_entry[unit].clear();
    b.media_keeps_file[unit] = false;
  }
  // The host announced the load when it queued it; this is the moment the
  // FDC actually holds the new disc. A listing pulled in between saw the
  // outgoing medium, so readers must look again.
  dsk_media_changed(unit);
}

void apply_tape_swap(Bridge& b, PendingSwap in) {
  // A block asked for on the tape that goes means nothing on the next one.
  if (in.kind == PendingMedia::kTape || in.kind == PendingMedia::kEject)
    b.tape_seek_req.store(kNoTapeSeek, std::memory_order_relaxed);
  switch (in.kind) {
    case PendingMedia::kTape:
      b.tape_media = std::move(in.bytes);
      if (b.machine.insert_tape(b.tape_media.data(), b.tape_media.size())) {
        LOG_INFO("subcycle engine: cassette inserted (" << b.tape_media.size()
                                                        << " bytes)");
      } else {
        LOG_ERROR("subcycle engine: not a CDT/TZX — deck left empty");
        b.machine.eject_tape();
      }
      break;
    case PendingMedia::kEject:
      b.machine.eject_tape();
      b.tape_media.clear();
      LOG_INFO("subcycle engine: cassette ejected");
      break;
    case PendingMedia::kNone:
    case PendingMedia::kDisk:
    case PendingMedia::kFlux:
      break;
  }
}

// Z80 thread, frame boundary: apply the pending hot-swaps (see header).
void apply_pending_media(Bridge& b) {
  if (!b.swap_queued.load(std::memory_order_acquire)) return;
  std::scoped_lock const lock(b.swap_mutex);
  b.swap_queued.store(false, std::memory_order_relaxed);
  for (const uint8_t unit : {uint8_t{0}, uint8_t{1}})
    apply_disc_swap(b, unit, std::exchange(b.swap_disc[unit], PendingSwap{}));
  apply_tape_swap(b, std::exchange(b.swap_tape, PendingSwap{}));
}

}  // namespace

void subcycle_bridge_disc_saved_as(uint8_t unit, const std::string& path,
                                   bool adopt) {
  Bridge& b = g_bridge;
  unit &= 1;
  if (!b.active || !b.media_entry[unit].empty()) return;
  std::string& own = b.media_path[unit];
  if (own.empty() ? !adopt : !disc_same_file(own, path)) return;
  // A rebuild attaches what the slot names: nothing yet, for a new disc.
  if (own.empty()) queue_disc_rename(b, unit, own, path);
  own = path;
  b.media_stamp[unit] = disc_file_stamp(path);
  b.media_keeps_file[unit] = false;
  b.media_owed[unit] = false;
}

bool subcycle_bridge_disc_save_begins(uint8_t unit) {
  Bridge& b = g_bridge;
  unit &= 1;
  if (!b.active || fdc_media_dirty_unit(b.machine.fdc(), unit) == 0)
    return false;
  fdc_media_mark_clean_unit(b.machine.fdc(), unit);
  b.media_owed[unit] = true;
  (unit == 0 ? driveA : driveB).altered = holds_kept_disc(b, unit);
  return true;
}

void subcycle_bridge_disc_save_failed(uint8_t unit) {
  Bridge& b = g_bridge;
  unit &= 1;
  if (!b.active) return;
  fdc_media_mark_unsaved_unit(b.machine.fdc(), unit);
  (unit == 0 ? driveA : driveB).altered = true;
}

DiscWritesWent subcycle_bridge_disc_writes_went(uint8_t unit) {
  return g_bridge.active ? g_bridge.writes_went[unit & 1] : DiscWritesWent{};
}

void subcycle_bridge_apply_disc_renames() {
  Bridge& b = g_bridge;
  for (const uint8_t unit : {uint8_t{0}, uint8_t{1}}) {
    DiscRename r;
    {
      std::scoped_lock const lock(b.rename_mutex);
      r = std::exchange(b.renames[unit], DiscRename{});
    }
    const MediaSlot slot = drive_slot(unit);
    if (!r.queued ||
        !slot_rename(unit == 0 ? CPC.driveA : CPC.driveB, r.from, r.to))
      continue;
    media_note(slot, true, r.to);
    media_changed(slot);
  }
}

void subcycle_bridge_apply_pending_media() {
  if (!g_bridge.active) return;
  apply_pending_media(g_bridge);
}

namespace {

// Applies PacingThreadRule to the frame runner, the calling thread: the GUI's
// Z80 thread in one loop and the main thread in the other. Calls the host
// only when the answer changes.
void pacing_thread(Bridge& b, bool paced, uint64_t busy_us) {
  std::thread::id const self = std::this_thread::get_id();
  if (b.pacing_owner != self) {
    b.pacing_owner = self;
    b.pacing_rule = PacingThreadRule{};
    b.pacing_thread = false;
  }
  bool const want = b.pacing_rule.frame(paced, busy_us);
  if (want == b.pacing_thread) return;
  b.pacing_thread = want;
  host_pacing_thread(want, PacingThreadRule::kPeriodUs, kPacingBusyUs);
}

}  // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): external API consumed by other
// translation units/tests; internal linkage would break the link
const std::vector<int16_t>& subcycle_bridge_frame(const uint8_t rows[16],
                                                  HostSurface* dst,
                                                  bool limit) {
  Bridge& b = g_bridge;
  if (!b.active) return g_empty_audio;
  if (g_paced.load(std::memory_order_relaxed) != limit) {
    g_paced.store(limit, std::memory_order_relaxed);
  }
  // When the frame began, for pacing_thread (a paced frame only).
  const uint64_t frame_start = limit ? host_perf_counter() : 0;

  // Tier benchmark slice (before the real frame: last frame's audio is
  // consumed, and the real frame repaints the whole framebuffer after us).
  // Not while the CPU waits for the M4: load_devices() ends such a command.
  if ((b.bench_want.load(std::memory_order_relaxed) != 0 ||
       b.bench_tier >= 0) &&
      !b.machine.m4_cpu_held()) {
    using RT = subcycle::Machine::RunTier;
    static const RT kBench[4] = {RT::Fast, RT::Wake, RT::Soldered,
                                 RT::Faithful};
    if (b.bench_tier < 0) {  // arm: start at tier 0
      b.bench_tier = 0;
      b.bench_frames = 0;
      b.bench_secs = 0.0;
      b.bench_want.store(0, std::memory_order_relaxed);
    }
    bench_slice_begin(b);
    const uint64_t freq = host_perf_frequency();
    const uint64_t slice_end = host_perf_counter() + (freq * 12 / 1000);
    b.machine.set_run_tier(kBench[b.bench_tier]);
    // Per tier: up to 100 frames or 1.0 s of accumulated bench time,
    // whichever first — fast tiers finish in a few slices, the Microscope
    // tiers spread over ~1.5 s of real frames each; ~3.5-5 s total.
    while (b.bench_frames < 100 && b.bench_secs < 1.0 &&
           host_perf_counter() < slice_end) {
      const uint64_t t0 = host_perf_counter();
      b.machine.run_frame();
      b.bench_secs += static_cast<double>(host_perf_counter() - t0) / freq;
      b.bench_frames++;
    }
    bench_slice_end(b);
    if (b.bench_frames >= 100 ||
        b.bench_secs >= 1.0) {  // tier sampled: publish, advance
      b.bench_fps[b.bench_tier].store(
          b.bench_secs > 0.0 ? static_cast<int>(b.bench_frames / b.bench_secs)
                             : -1,
          std::memory_order_relaxed);
      b.bench_frames = 0;
      b.bench_secs = 0.0;
      if (++b.bench_tier >= 4) {
        b.bench_tier = -1;  // done; the policy re-resolves the tier below
        b.bench_snap = {};
        b.bench_pgx = {};
        b.bench_fdc = {};
        for (auto& disc : b.bench_disc) disc = {};
      }
    }
  }

  apply_pending_media(b);  // hot-swaps land between frames, never mid-tick
  if (!b.kept_discs.empty() && --b.kept_retry_in <= 0)
    save_kept_discs(b, false);
  if (b.mf2_stop.exchange(false, std::memory_order_acq_rel))
    b.machine.mf2_stop_button();  // the red button, between frames

  // The whole keyboard, every frame: inherits SDL, autotype, IPC and session
  // input for free — they all end in the app's published matrix.
  for (uint8_t row = 0; row < 16; ++row) b.machine.set_key_row(row, rows[row]);

  apply_tier_policy(b);

  // The probe stops run_frame EARLY on every candidate hit, and machine.h's
  // contract is "ack + run again to continue the frame". That continuation was
  // missing: a hit the condition filtered OUT was left latched for the
  // once-per-frame debug sync to ack, so every rejected candidate cost a whole
  // host frame. On a hot address that is catastrophic -- a conditional
  // breakpoint at 0x1BD9 (the BASIC idle poll) dropped the machine from ~300
  // to ~1.5 firmware ticks/s, ~200x, and so missed the very events it was
  // armed for (beads-6561).
  //
  // Disposition goes through process_probe_hit(), the SAME function the debug
  // sync uses, and each hit is judged exactly ONCE: the predicates behind it
  // are not pure (z80_bp_should_fire increments hit_count, so pass counts
  // would double-count) and z80_probe_exec_should_break republishes the PC.
  // A hit that breaks is recorded here and handed to the sync unre-evaluated.
  const uint64_t frame_first_master = b.machine.master_cycle();
  bool spliced = false;    // did a filtered hit force a mid-frame re-entry?
  bool completed = false;  // did the frame run to its end?
  for (int guard = 0; guard < kMaxProbeContinues; ++guard) {
    ProbeHit hit{};
    bool has_hit = false;
    int disposition = 0;
    {
      // Resume and breakpoint-list mutation linearize outside one complete
      // execution slice. A hit is stamped with the epoch/generation that were
      // active while the probe actually latched, not when it is observed
      // later by debug_sync.
      CpcStopCoordinationGuard const coordination;
      b.machine.run_frame();
      has_hit = b.machine.probe_hit(&hit);
      if (has_hit) {
        // Judge against the state AT THE HALT. The condition evaluator reads
        // the host-side z80 view, so publish registers before evaluating it.
        subcycle_bridge_sync_regs_view();
        disposition = process_probe_hit(b, hit, coordination.resume_epoch(),
                                        coordination.breakpoint_generation());
      }
    }
    dispatch_event_hits(b);
    if (!has_hit) {  // frame ran to completion
      completed = true;
      break;
    }
    if (disposition != 0) {
      b.pending_hit_disposition = ProbeDisposition::kBreak;  // sync reports it
      b.pending_hit = hit;
      break;
    }
    // Keep this segment's samples before run_frame() clears them.
    const std::vector<int16_t>& segment = b.machine.audio();
    if (!spliced) {
      b.spliced_audio.assign(segment.begin(), segment.end());
      spliced = true;
    } else {
      b.spliced_audio.insert(b.spliced_audio.end(), segment.begin(),
                             segment.end());
    }
  }

  // Every whole frame goes to the frame ring, read or not (beads-0ir.2): the
  // canonical frame as the machine drew it, before the host blit, so a reader
  // gets it as early as the core has it. A frame a breakpoint stopped is
  // published when a later call finishes it.
  if (completed) fb_publish_frame(b.fb.data());
  b.frame_whole = completed;

  blit_fb(b, dst);

  if (limit) {  // drift-corrected deadline (the emulation's only pacer)
    const uint64_t freq = host_perf_frequency();
    const uint64_t now = host_perf_counter();
    pacing_thread(b, true, (now - frame_start) * 1000000ULL / freq);
    b.frame_due = b.pacer.arrive(now, freq,
                                 b.machine.master_cycle() - frame_first_master);
  } else {
    b.frame_due = 0;
    if (b.pacing_thread) pacing_thread(b, false, 0);
    b.pacer.unpaced();
  }

  if (spliced) {  // stitch the final segment onto the earlier ones
    const std::vector<int16_t>& tail = b.machine.audio();
    b.spliced_audio.insert(b.spliced_audio.end(), tail.begin(), tail.end());
    return b.spliced_audio;
  }
  return b.machine.audio();
}

bool subcycle_bridge_frame_whole() { return g_bridge.frame_whole; }

void subcycle_bridge_pace() {
  Bridge& b = g_bridge;
  if (b.frame_due == 0) return;
  const uint64_t freq = host_perf_frequency();
  uint64_t now = host_perf_counter();
  const uint64_t sleep_start = now;
  while (now < b.frame_due) {
    const uint64_t remaining_ms = (b.frame_due - now) * 1000 / freq;
    host_delay_ms(remaining_ms > 2 ? static_cast<uint32_t>(remaining_ms - 1)
                                   : 0);
    now = host_perf_counter();
  }
  b.sleep_ticks += now - sleep_start;
  b.frame_due = 0;
}

bool subcycle_bridge_frame_was_late() { return g_bridge.pacer.late(); }

bool subcycle_bridge_paced() { return g_paced.load(std::memory_order_relaxed); }

void subcycle_bridge_pacing_stopped() { g_bridge.pacer.stopped(); }

uint64_t subcycle_bridge_take_sleep_ticks() {
  const uint64_t ticks = g_bridge.sleep_ticks;
  g_bridge.sleep_ticks = 0;
  return ticks;
}

/* Re-blit the machine's CURRENT framebuffer without running a frame (the IPC
 * "repaint" path: refresh the presented picture while paused). */
void subcycle_bridge_repaint(HostSurface* dst) {
  Bridge& b = g_bridge;
  if (b.active) blit_fb(b, dst);
}

static_assert(kHostFrameWidth == subcycle::kFbWidth &&
                  kHostFrameHeight == subcycle::kFbHeight,
              "host_present.h presents the machine's canonical frame");

namespace {
// The canonical frame onto the host surface: host_present_frame() does it, so
// a frame from another process goes through the same code.
void blit_fb(Bridge& b, HostSurface* dst) {
  if (b.fb.empty()) return;
  host_present_frame(b.presenter, b.fb.data(), dst, koncpc_present_params());
}
}  // namespace
