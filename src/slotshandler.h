#pragma once

// konCePCja — media manager: file-to-slot routing (see slotshandler.cpp).

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "hw/z80.h"
#include "hw_views.h"
#include "koncepcja.h"

// Extract 'filename' from 'zipfile'. Filename must end with one of the
// extensions listed in 'ext'. The FILE handle returned must be closed once
// finished with; nullptr when the file couldn't be extracted.
FILE* extractFile(const std::string& zipfile, const std::string& filename,
                  const std::string& ext);

// The dotted extension list a slot accepts (e.g. ".dsk.ipf.raw.scp.hfe.a2r"
// for drive A, with optional HFE/SCP on drive B). THE single source of truth
// for what each slot loads: the loader dispatch, the zip prefilter, the
// drag-&-drop routing and its drift-guard test all consume this. Add a format
// here, not at the call sites.
std::string drive_extensions(DRIVE drive);
bool drive_takes_image(uint8_t unit);
bool drive_takes_flux(uint8_t unit);

// The lowercase extension that says what `path` is: its own, or for a .zip that
// of the first member any slot takes (".zip" when it holds none).
std::string media_extension(const std::string& path);

// The zip member file_load() takes for this slot (the slot's zip_index among
// the members drive_extensions() accepts), or empty when the slot's file is
// not a zip or holds none. The PicoGX names its save file after it.
std::string slot_archive_entry(const t_slot& slot);

// Whose contents a fitted Silicon Disc has after a snapshot is loaded.
enum class SnapshotSiliconDisc : std::uint8_t {
  Keep,     // its own: a medium with a battery, like the discs in the drives
  Restore,  // the snapshot's: a session replay needs what the program read
};

int snapshot_load(FILE* pfile,
                  SnapshotSiliconDisc silicon_disc = SnapshotSiliconDisc::Keep);
int snapshot_load(const std::string& filename,
                  SnapshotSiliconDisc silicon_disc = SnapshotSiliconDisc::Keep);
int snapshot_save(const std::string& filename);
// The three above work on the machine as it is: the caller holds it still.
// These hold it themselves (cpc_with_machine_held()), and are what the menus,
// hotkeys, drag and drop and DevTools call. They return 0, an ERR_* code, or
// ERR_Z80_NOT_IDLE with nothing read or written.
int snapshot_load_alone(const std::string& filename);
int snapshot_save_alone(const std::string& filename);
// Loads `path` (a .sna, or a .zip holding one) through the snapshot slot.
int snapshot_insert(const std::string& path);

int dsk_load(FILE* pfile, t_drive* drive);
int dsk_load(const std::string& filename, t_drive* drive);
// Parse an in-memory DSK image into the host sector view without touching the
// sub-cycle FDC medium (Disc Tools / IPC pull path). Replaces the host tracks
// only after a successful parse — a failed parse leaves the previous view
// intact. Returns 0 or ERR_DSK_*.
int dsk_load_bytes(const uint8_t* data, size_t len, t_drive* drive);
int dsk_save(const std::string& filename, t_drive* drive);
// Serialize a formatted drive to EXTENDED-DSK bytes in memory (the same bytes
// dsk_save writes to a file). Returns 0, or ERR_DSK_WRITE when the drive has no
// tracks. Used by the flux New-disk path to synthesize an SCP from a blank DSK.
int dsk_to_bytes(t_drive* drive, std::vector<uint8_t>& out);
// Free host track buffers only — does NOT queue a sub-cycle eject. Use when
// rehydrating driveA/driveB from the live FDC medium.
void dsk_eject_host(t_drive* drive);
// Host eject + queue a sub-cycle media eject for drive A/B.
void dsk_eject(t_drive* drive);
// A counter per drive (0 = A, 1 = B) that moves whenever that drive gets a
// different medium: a load, an eject, or the board applying a queued swap.
// Readers such as Disc Tools compare it with the value they last saw; the
// number itself means nothing. The pull path (dsk_load_bytes /
// dsk_eject_host) only re-reads the same medium and leaves it alone.
uint64_t dsk_media_generation(uint8_t unit);
void dsk_media_changed(uint8_t unit);

// The same for every slot a medium goes into, the tape deck and the
// cartridge port included, with what the host last put there. The drives'
// counters are the two above.
enum class MediaSlot : uint8_t {
  DriveA = 0,
  DriveB = 1,
  Tape = 2,
  Cartridge = 3,
};
inline constexpr int kMediaSlotCount = 4;

struct MediaState {
  bool present = false;
  std::string path;  // absolute; empty when nothing is in, or it has no file
  uint64_t generation = 0;
};
uint64_t media_generation(MediaSlot slot);
// What the slot holds, as the loaders last said. Takes a lock: callable from
// any thread, but not for the frame runner's hot path.
MediaState media_state(MediaSlot slot);
// Records what `slot` holds from now on; a relative path is made absolute.
// Call it before media_changed(), so that whoever the change wakes reads the
// new state.
void media_note(MediaSlot slot, bool present, const std::string& path);
// Moves the slot's counter and calls the hook.
void media_changed(MediaSlot slot);
// Called after every change, on the thread that made it, the frame runner
// included (the board applying a queued swap): it must not block. One hook;
// nullptr removes it.
using MediaChangedHook = void (*)(MediaSlot slot, uint64_t generation);
void media_set_changed_hook(MediaChangedHook hook);
int dsk_format(t_drive* drive, int iFormat);

int tape_insert(FILE* pfile);
int tape_insert(const std::string& filename);
int tape_insert_cdt(FILE* pfile);
int tape_insert_voc(FILE* pfile);
// Empties the deck and says so (media_changed()).
void tape_eject();

void cartridge_load();
int cartridge_load(const std::string& filepath);
int cartridge_load(FILE* file);

// Smart load: DSK, SNA, CDT, VOC, CPR, or a zip containing one of these.
// slot.drive must match the type of file being loaded. A disc that is refused
// (no such file, not an image, no flux in it) changes neither drive: the host's
// view and the machine keep the disc they had, and nothing is announced. A
// tape that is refused leaves the deck the same way.
int file_load(t_slot& slot);
// Loads `path` into the drive `slot` is (CPC.driveA or CPC.driveB). A file
// that is refused changes nothing, the slot's file included: it still names
// the disc in the drive. Every way to put a disc in goes through here.
int disc_insert(t_slot& slot, const std::string& path);
// The same for the tape deck (`slot` is CPC.tape): a file that is refused
// changes nothing, the slot's file included. Every way to put a tape in goes
// through here.
int tape_deck_insert(t_slot& slot, const std::string& path);
// The next disc of the archive in the drive, the first after the last. One
// that is refused changes nothing.
int disc_insert_next(t_slot& slot);

// Loads and ejects come from several threads, and name what a drive holds in
// CPC.driveA/B: read and change those through these.
t_slot slot_copy(const t_slot& slot);
void slot_clear(t_slot& slot);
// Points the slot at `to` if it still names `from`.
bool slot_rename(t_slot& slot, const std::string& from, const std::string& to);

/* SNA <-> the sub-cycle machine (Wave 1); the plain snapshot_load/save route
 * here automatically when the engine is active. Exposed for tests. */
namespace subcycle {
class Machine;
}
int snapshot_load_machine(
    subcycle::Machine& m, FILE* pfile,
    SnapshotSiliconDisc silicon_disc = SnapshotSiliconDisc::Keep);
// `header_regs`: the registers for the file's header when they are not
// m.regs(), which must be at an instruction boundary otherwise. A save that
// fails leaves the file that was there.
int snapshot_save_machine(subcycle::Machine& m, const std::string& filename,
                          const Z80Regs* header_regs = nullptr);

// Retrieve files that are passed as argument and update CPC fields so that
// they will be loaded properly
void fillSlots(std::vector<std::string> slot_list, t_CPC& CPC);
// Whether fillSlots() finds a cartridge in the list: only a Plus has a port for
// one, so the model must be settled before the machine is built.
bool slot_list_has_cartridge(const std::vector<std::string>& slot_list);
// Loads slot content in memory
void loadSlots();

inline constexpr int MAX_DISK_FORMAT = 8;
inline constexpr int DEFAULT_DISK_FORMAT = 0;
inline constexpr int FIRST_CUSTOM_DISK_FORMAT = 2;

t_disk_format parseDiskFormat(const std::string& format);
std::string serializeDiskFormat(const t_disk_format& format);
