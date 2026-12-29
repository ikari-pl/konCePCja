// konCePCja — media manager: routes .dsk/.cdt/.voc/.sna/.cpr/.xpr/.ipf/.raw
// (optionally inside .zip archives) into the machine's drive, tape, snapshot
// and cartridge slots, and keeps the host-side t_drive/t_track views (the
// disc tools' parse target) in sync with what the sub-cycle engine plays.

#include "slotshandler.h"

#ifdef KONCPC_ULTRA
#include "ultra_ports.h"
#endif

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "cartridge.h"
#include "disc_save.h"
#include "errors.h"
#include "fileutils.h"
#include "flux_ingest.h"
#include "hw/asic.h"
#include "hw/crtc.h"
#include "hw/fdc.h"
#include "hw/gate_array.h"
#include "hw/memory.h"
#include "hw/ppi.h"
#include "hw/printer.h"
#include "hw/psg.h"
#include "hw_views.h"
#include "ipf.h"
#include "koncepcja.h"
#include "log.h"
#include "session_recording.h"
#include "stringutils.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"
#include "voc_import.h"
#include "z80_view.h"
#include "zip_archive.h"

extern t_CPC CPC;
extern t_drive driveA;
extern t_drive driveB;

extern byte* pbTapeImageEnd;
byte* pbTapeImageEnd = nullptr;
extern std::vector<byte> pbTapeImage;

namespace {
struct file_loader {
  DRIVE drive;
  std::string extension;
  int (*load_from_filename)(const std::string& filename);
  int (*load_from_file)(FILE* file);
};
}  // namespace

namespace {
file_loader files_loader_list[] = {
    {DRIVE::DSK_A, ".dsk",
     [](const std::string& filename) -> int {
       return dsk_load(filename, &driveA);
     },
     [](FILE* file) -> int { return dsk_load(file, &driveA); }},

    {DRIVE::DSK_B, ".dsk",
     [](const std::string& filename) -> int {
       return dsk_load(filename, &driveB);
     },
     [](FILE* file) -> int { return dsk_load(file, &driveB); }},

    {DRIVE::DSK_A, ".ipf",
     [](const std::string& filename) -> int {
       return ipf_load(filename, &driveA);
     },
     [](FILE* file) -> int { return ipf_load(file, &driveA); }},

    {DRIVE::DSK_B, ".ipf",
     [](const std::string& filename) -> int {
       return ipf_load(filename, &driveB);
     },
     [](FILE* file) -> int { return ipf_load(file, &driveB); }},

    {DRIVE::DSK_A, ".raw",
     [](const std::string& filename) -> int {
       return ipf_load(filename, &driveA);
     },
     [](FILE* file) -> int { return ipf_load(file, &driveA); }},

    {DRIVE::DSK_B, ".raw",
     [](const std::string& filename) -> int {
       return ipf_load(filename, &driveB);
     },
     [](FILE* file) -> int { return ipf_load(file, &driveB); }},

    // Native side-0 flux containers carry no legacy t_drive sector view. The
    // flux itself is transcoded to SCP by flux::to_scp in the mirror branch
    // below, so the loader is a validated no-op that just lets dispatch
    // reach that branch.
    {DRIVE::DSK_A, ".scp", [](const std::string&) -> int { return 0; },
     [](FILE*) -> int { return 0; }},
    {DRIVE::DSK_A, ".hfe", [](const std::string&) -> int { return 0; },
     [](FILE*) -> int { return 0; }},
    {DRIVE::DSK_B, ".scp", [](const std::string&) -> int { return 0; },
     [](FILE*) -> int { return 0; }},
    {DRIVE::DSK_B, ".hfe", [](const std::string&) -> int { return 0; },
     [](FILE*) -> int { return 0; }},
    {DRIVE::DSK_A, ".a2r", [](const std::string&) -> int { return 0; },
     [](FILE*) -> int { return 0; }},

    {DRIVE::SNAPSHOT, ".sna",
     [](const std::string& filename) -> int { return snapshot_load(filename); },
     [](FILE* file) -> int { return snapshot_load(file); }},

    {DRIVE::TAPE, ".cdt", &tape_insert, &tape_insert},

    {DRIVE::TAPE, ".voc", &tape_insert, &tape_insert},

    {DRIVE::CARTRIDGE, ".cpr", &cartridge_load, &cartridge_load},

    {DRIVE::CARTRIDGE, ".xpr", &cartridge_load, &cartridge_load},
};
}  // namespace

extern t_disk_format disk_format[MAX_DISK_FORMAT];
t_disk_format disk_format[MAX_DISK_FORMAT] = {
    {"178K Data Format",
     40,
     1,
     9,
     2,
     0x52,
     0xe5,
     {{0xc1, 0xc6, 0xc2, 0xc7, 0xc3, 0xc8, 0xc4, 0xc9, 0xc5}}},
    {"169K Vendor Format",
     40,
     1,
     9,
     2,
     0x52,
     0xe5,
     {{0x41, 0x46, 0x42, 0x47, 0x43, 0x48, 0x44, 0x49, 0x45}}}};

// Parses the command-line file list and fills the matching CPC slots
// (drive A first, then drive B for a second disk, tape, snapshot,
// cartridge). Only the first file of each kind is kept.
// NOLINTNEXTLINE(misc-use-internal-linkage): external API consumed by other
// translation units/tests; internal linkage would break the link
void fillSlots(std::vector<std::string> slot_list, t_CPC& CPC) {
  struct SlotTarget {
    t_slot& slot;
    std::string extensions;  // dot-separated list, e.g. ".dsk.ipf.raw"
    const char* description;
    bool filled = false;
  };
  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  SlotTarget targets[] = {
      {CPC.driveA, drive_extensions(DRIVE::DSK_A), "drive A disk"},
      {CPC.driveB, drive_extensions(DRIVE::DSK_B), "drive B disk"},
      {CPC.snapshot, drive_extensions(DRIVE::SNAPSHOT), "CPC state snapshot"},
      {CPC.tape, drive_extensions(DRIVE::TAPE), "tape"},
      {CPC.cartridge, drive_extensions(DRIVE::CARTRIDGE), "cartridge"},
  };

  for (const auto& arg : slot_list) {
    LOG_DEBUG("Handling arg " << arg);
    std::string const fullpath =
        stringutils::trim(arg, '"');       // remove quotes if arguments quoted
    if (fullpath.length() <= 5) continue;  // minimum for a valid filename
    std::string const extension = media_extension(fullpath);
    if (extension.empty()) continue;

    for (auto& target : targets) {
      if (target.filled ||
          std::string_view(target.extensions).find(extension) ==
              std::string_view::npos) {
        continue;
      }
      LOG_VERBOSE("Loading " << target.description << " file: " << fullpath);
      target.slot.file = fullpath;
      target.slot.zip_index = 0;
      target.filled = true;
      break;
    }
  }
}

bool slot_list_has_cartridge(const std::vector<std::string>& slot_list) {
  t_CPC slots;
  fillSlots(slot_list, slots);
  return !slots.cartridge.file.empty();
}

void loadSlots() {
  memset(&driveA, 0, sizeof(t_drive));  // clear disk drive A data structure
  file_load(CPC.driveA);
  memset(&driveB, 0, sizeof(t_drive));  // clear disk drive B data structure
  file_load(CPC.driveB);
  file_load(CPC.tape);
  file_load(CPC.snapshot);
  // Cartridge was loaded by emulator_init which called cartridge_load if needed
}

// Extract 'filename' from 'zipfile'. Filename must end with one of the
// extensions listed in 'ext'. FILE handle returned must be closed once finished
// with. nullptr is returned if file couldn't be extracted for any reason.
FILE* extractFile(const std::string& zipfile, const std::string& filename,
                  const std::string& ext) {
  zip::t_zip_info zip_info;
  zip_info.filename = zipfile;
  zip_info.extensions = ext;
  if (!zip::dir(&zip_info)) {  // parse the zip for relevant files
    for (const auto& fn : zip_info.filesOffsets) {
      if (!strcasecmp(filename.c_str(),
                      fn.first.c_str())) {  // do we have a match?
        FILE* file = nullptr;
        zip_info.dwOffset = fn.second;  // get the offset into the zip archive
        if (!zip::extract(zip_info, &file)) {
          return file;
        }
      }
    }
  }
  return nullptr;
}

// Parses a "label,tracks,sides,sectors,size,gap3,filler,id,id,..." format
// description (the [file] fmtNN config entries). An out-of-range field
// yields a format with an empty label (the "invalid" marker callers test).
t_disk_format parseDiskFormat(const std::string& format) {
  t_disk_format result;
  std::vector<std::string> tokens = stringutils::split(format, ',');
  if (tokens.size() < 7) {  // Minimum number of values required
    return result;
  }

  // Numeric field with an inclusive validity range; base auto-detected.
  auto field_in_range = [&tokens](size_t index, dword min, dword max,
                                  dword& out) {
    dword const value = strtoul(tokens[index].c_str(), nullptr, 0);
    if (value < min || value > max) return false;
    out = value;
    return true;
  };

  if (!field_in_range(1, 1, DSK_TRACKMAX, result.tracks) ||
      !field_in_range(2, 1, DSK_SIDEMAX, result.sides) ||
      !field_in_range(3, 1, DSK_SECTORMAX, result.sectors) ||
      !field_in_range(4, 1, 6, result.sector_size) ||
      !field_in_range(5, 1, 255, result.gap3_length)) {
    return result;
  }
  result.filler_byte =
      static_cast<byte>(strtoul(tokens[6].c_str(), nullptr, 0));

  size_t i = 7;
  for (dword side = 0; side < result.sides; side++) {
    for (dword sector = 0; sector < result.sectors; sector++) {
      // Historical default for missing IDs: the sector's index + 1.
      dword const id = (i < tokens.size())
                           ? strtoul(tokens[i++].c_str(), nullptr, 0)
                           : sector + 1;
      result.sector_ids[side][sector] = static_cast<byte>(id);
    }
  }
  // Fill the label only if the disk format is valid
  result.label = tokens[0];
  return result;
}

std::string serializeDiskFormat(const t_disk_format& format) {
  std::ostringstream oss;
  if (!format.label.empty()) {
    oss << format.label << ",";
    oss << format.tracks << ",";
    oss << format.sides << ",";
    oss << format.sectors << ",";
    oss << format.sector_size << ",";
    oss << format.gap3_length << ",";
    oss << static_cast<unsigned int>(format.filler_byte);
    for (int iSide = 0; iSide < static_cast<int>(format.sides); iSide++) {
      for (int iSector = 0; iSector < static_cast<int>(format.sectors);
           iSector++) {
        oss << ","
            << static_cast<unsigned int>(format.sector_ids[iSide][iSector]);
      }
    }
  }
  return oss.str();
}

int snapshot_save(const std::string& filename) {
  if (subcycle::Machine* m = subcycle_bridge_machine()) {
    const Z80Regs regs = subcycle_bridge_settled_regs();
    return snapshot_save_machine(*m, filename, &regs);
  }
  return ERR_SNA_WRITE;  // machine not up yet: nothing to save
}

void dsk_eject_host(t_drive* drive) {
  if (drive == nullptr) return;
  for (auto& track_row : drive->track) {
    for (auto& track : track_row) {
      delete[] track.data;  // release memory allocated for this track
    }
  }
  dword const head_position =
      drive->current_track;           // save the drive head position
  memset(drive, 0, sizeof(t_drive));  // clear drive info structure
  drive->current_track = head_position;
}

namespace {
std::atomic<uint64_t> g_media_generation[kMediaSlotCount] = {};
std::atomic<MediaChangedHook> g_media_changed_hook{nullptr};

// What each slot holds, as the loaders last said. The loaders run on several
// threads (the main loop, the text IPC's), so the paths are behind a lock.
struct MediaNotes {
  std::mutex mutex;
  bool present[kMediaSlotCount] = {};
  std::string path[kMediaSlotCount];
};
MediaNotes& media_notes() {
  static MediaNotes notes;
  return notes;
}

int media_index(MediaSlot slot) {
  return static_cast<int>(slot) % kMediaSlotCount;
}
}  // namespace

uint64_t media_generation(MediaSlot slot) {
  return g_media_generation[media_index(slot)].load(std::memory_order_acquire);
}

MediaState media_state(MediaSlot slot) {
  MediaNotes& notes = media_notes();
  MediaState state;
  std::scoped_lock const lock(notes.mutex);
  state.present = notes.present[media_index(slot)];
  state.path = notes.path[media_index(slot)];
  state.generation = media_generation(slot);
  return state;
}

void media_note(MediaSlot slot, bool present, const std::string& path) {
  std::string absolute;
  if (present && !path.empty()) {
    std::error_code ec;
    absolute = std::filesystem::absolute(path, ec).string();
    if (ec) absolute = path;
  }
  MediaNotes& notes = media_notes();
  std::scoped_lock const lock(notes.mutex);
  notes.present[media_index(slot)] = present;
  notes.path[media_index(slot)] = std::move(absolute);
}

void media_changed(MediaSlot slot) {
  uint64_t const generation = g_media_generation[media_index(slot)].fetch_add(
                                  1, std::memory_order_acq_rel) +
                              1;
  if (MediaChangedHook const hook =
          g_media_changed_hook.load(std::memory_order_acquire)) {
    hook(slot, generation);
  }
}

void media_set_changed_hook(MediaChangedHook hook) {
  g_media_changed_hook.store(hook, std::memory_order_release);
}

uint64_t dsk_media_generation(uint8_t unit) {
  return media_generation((unit & 1) != 0 ? MediaSlot::DriveB
                                          : MediaSlot::DriveA);
}

void dsk_media_changed(uint8_t unit) {
  media_changed((unit & 1) != 0 ? MediaSlot::DriveB : MediaSlot::DriveA);
}

void dsk_eject(t_drive* drive) {
  if (drive == &driveA) {
    subcycle_bridge_eject_media(0);  // mirror to engine
    media_note(MediaSlot::DriveA, false, "");
    dsk_media_changed(0);
  }
  if (drive == &driveB) {
    subcycle_bridge_eject_media(1);
    media_note(MediaSlot::DriveB, false, "");
    dsk_media_changed(1);
  }
  if (drive->eject_hook) drive->eject_hook(drive);  // additional cleanup
  dsk_eject_host(drive);
}

namespace {

// One fread wrapper so every short read is handled the same way.
bool read_exact(FILE* pfile, byte* dst, size_t size) {
  return fread(dst, size, 1, pfile) == 1;
}

// Bytes in a sector of size code N. The FDC takes every code above 7 as 8.
dword dsk_size_from_code(byte code) { return 0x80u << std::min<int>(code, 8); }

// Parses one "Track-Info" block (header + sector table + data) into `track`.
// Standard images give every sector the same size and every track the same
// data length (`track_size`); extended images store per-sector sizes in the
// sector-info table and per-track lengths in the disk header.
int dsk_load_track(FILE* pfile, t_track& track, dword track_size, bool extended,
                   dword track_no, dword side_no) {
  byte header[0x100];
  if (!read_exact(pfile, header, sizeof(header))) {
    LOG_ERROR("Couldn't read DSK track header for track "
              << track_no << " side " << side_no);
    return ERR_DSK_INVALID;
  }
  if (memcmp(header, "Track-Info", 10) != 0) {
    LOG_ERROR("Corrupted DSK track header for track " << track_no << " side "
                                                      << side_no);
    return ERR_DSK_INVALID;
  }

  const dword sectors = header[0x15];
  LOG_DEBUG("with " << sectors << " sectors");
  if (sectors > DSK_SECTORMAX) {
    LOG_ERROR("DSK track with " << sectors << " sectors, expected "
                                << DSK_SECTORMAX << " or less");
    return ERR_DSK_SECTORS;
  }

  if (!extended && sectors > 0 && header[0x14] > 7) {
    LOG_ERROR("DSK track with sector size code "
              << static_cast<int>(header[0x14]) << ", expected 7 or less");
    return ERR_DSK_INVALID;
  }
  const dword standard_size =
      sectors > 0 ? dsk_size_from_code(header[0x14]) : 0;

  // Where a sector's data starts in the track. The sector table can add up to
  // more than the track holds, so a sector past the end starts at the end.
  dword starts[DSK_SECTORMAX] = {};
  // The disc tools read a whole sector of the size its ID names (the M4 board
  // 512 bytes) from any of the stored copies, and an image may store less than
  // that: the buffer covers a read from the end of every sector.
  dword alloc = track_size;
  dword start = 0;
  const byte* info = header + 0x18;
  for (dword sector = 0; sector < sectors; sector++, info += 8) {
    dword const stored_size =
        extended ? (info[6] + (info[7] << 8)) : standard_size;
    dword const read_size = std::max(dword{512}, dsk_size_from_code(info[3]));
    starts[sector] = start;
    alloc = std::max(alloc, start + stored_size + read_size);
    start = std::min(start + stored_size, track_size);
  }

  track.sectors = sectors;
  track.size = track_size;
  track.data = new byte[alloc]();  // sector data lives in one buffer

  info = header + 0x18;
  for (dword sector = 0; sector < sectors; sector++, info += 8) {
    t_sector& s = track.sector[sector];
    memcpy(s.CHRN, info, 4);       // C, H, R, N
    memcpy(s.flags, info + 4, 2);  // ST1 & ST2
    dword const real_size =
        extended ? dsk_size_from_code(info[3]) : standard_size;
    dword const stored_size =
        extended ? (info[6] + (info[7] << 8)) : standard_size;
    // NOLINTNEXTLINE(readability-suspicious-call-argument): argument order
    // verified correct
    s.setSizes(real_size, stored_size);
    s.setData(track.data + starts[sector]);
    LOG_DEBUG("Sector " << sector << " size: " << stored_size << " real size: "
                        << real_size << " CHRN: " << chrn_to_string(s.CHRN));
  }

  if (track_size > 0 && !read_exact(pfile, track.data, track_size)) {
    LOG_ERROR("Couldn't read track data for track " << track_no << " side "
                                                    << side_no);
    return ERR_DSK_INVALID;
  }
  return 0;
}

// Parses a DSK image (standard "MV - CPC" or "EXTENDED") into the drive's
// track structures. Returns 0 or an ERR_DSK_* code; the caller ejects on
// error.
int dsk_parse(FILE* pfile, t_drive* drive) {
  byte dsk_header[0x100];
  if (!read_exact(pfile, dsk_header, sizeof(dsk_header))) {
    LOG_ERROR("Couldn't read DSK header");
    return ERR_DSK_INVALID;
  }

  const bool extended = memcmp(dsk_header, "EXTENDED", 8) == 0;
  if (!extended && memcmp(dsk_header, "MV - CPC", 8) != 0) {
    LOG_ERROR("Unknown DSK type");
    return ERR_DSK_INVALID;
  }
  LOG_DEBUG("Loading " << (extended ? "extended" : "normal") << " disk");

  drive->tracks = dsk_header[0x30];
  drive->tracks =
      std::min<unsigned int>(drive->tracks, DSK_TRACKMAX);  // limit to maximum

  LOG_DEBUG("with " << drive->tracks << " tracks");
  if (drive->tracks == 0) {
    LOG_ERROR("DSK header has no tracks");
    return ERR_DSK_INVALID;
  }

  drive->sides = extended ? (dsk_header[0x31] & 3) : dsk_header[0x31];
  if (drive->sides < 1 || drive->sides > DSK_SIDEMAX) {
    LOG_ERROR("DSK header has " << drive->sides << " sides, expected 1 to "
                                << DSK_SIDEMAX);
    return ERR_DSK_SIDES;
  }
  LOG_DEBUG("with " << drive->sides << " sides");
  drive->sides--;  // zero base number of sides

  if (extended) {
    drive->random_DEs = dsk_header[0x31] & 0x80;  // simulate random data errors
  }

  // Standard images: one track length for the whole disk. Extended images:
  // per-track lengths (in 256-byte units, header included) follow at 0x34.
  const dword standard_track_size = dsk_header[0x32] + (dsk_header[0x33] << 8);
  const byte* track_size_table = dsk_header + 0x34;
  if (!extended && standard_track_size < 0x100) {
    LOG_ERROR("DSK track size " << standard_track_size
                                << " is smaller than its own header");
    return ERR_DSK_INVALID;
  }

  for (dword track = 0; track < drive->tracks; track++) {
    for (dword side = 0; side <= drive->sides; side++) {
      dword const track_size =
          extended ? (*track_size_table++ << 8) : standard_track_size;
      LOG_DEBUG("Track " << track << ", side " << side << ", size "
                         << track_size);
      if (extended && track_size == 0) {
        LOG_DEBUG("empty track");
        memset(&drive->track[track][side], 0,
               sizeof(t_track));  // track not formatted
        continue;
      }
      int const rc = dsk_load_track(pfile, drive->track[track][side],
                                    track_size - 0x100, extended, track, side);
      if (rc != 0) return rc;
    }
  }
  drive->altered = false;  // disk is as yet unmodified
  return 0;
}

// Parses into a drive of its own first, so that the caller's keeps its disc
// when the image is refused, and gives up all its tracks when it is not.
int dsk_replace(FILE* pfile, t_drive* drive) {
  auto parsed = std::make_unique<t_drive>();
  int const rc = dsk_parse(pfile, parsed.get());
  if (rc != 0) {
    dsk_eject_host(parsed.get());
    return rc;
  }
  parsed->current_track = drive->current_track;
  dsk_eject_host(drive);
  *drive = *parsed;  // the track buffers move along
  return 0;
}

}  // namespace

int dsk_load(FILE* pfile, t_drive* drive) {
  LOG_DEBUG("Loading disk");
  int const rc = dsk_replace(pfile, drive);
  if (rc != 0) dsk_eject(drive);
  return rc;
}

int dsk_load(const std::string& filename, t_drive* drive) {
  LOG_DEBUG("Loading disk: " << filename);
  dsk_eject(drive);
  FILE* pfile = fopen(filename.c_str(), "rb");
  if (pfile == nullptr) {
    LOG_ERROR("File not found: " << filename);
    return ERR_FILE_NOT_FOUND;
  }
  int const rc = dsk_load(pfile, drive);
  fclose(pfile);
  return rc;  // dsk_load already ejected on error
}

int dsk_load_bytes(const uint8_t* data, size_t len, t_drive* drive) {
  if (drive == nullptr) return ERR_DSK_INVALID;
  if (data == nullptr || len == 0) return ERR_DSK_INVALID;

  // Prefer tmpfile() (unlinked, no name collision). Some Windows CRTs cannot
  // create tmpfile() in C:\ — fall back to a unique named file then.
  std::filesystem::path named;
  FILE* pfile = tmpfile();
  if (pfile == nullptr) {
    static std::atomic<uint64_t> seq{0};
    named =
        std::filesystem::temp_directory_path() /
        ("koncpc-dsk-load-" +
         std::to_string(seq.fetch_add(1, std::memory_order_relaxed)) + ".dsk");
    pfile = fopen(named.string().c_str(), "w+b");
    if (pfile == nullptr) return ERR_DSK_INVALID;
  }
  const bool wrote = fwrite(data, 1, len, pfile) == len;
  if (!wrote || fflush(pfile) != 0 || fseek(pfile, 0, SEEK_SET) != 0) {
    fclose(pfile);
    if (!named.empty()) {
      std::error_code ec;
      std::filesystem::remove(named, ec);
    }
    return ERR_DSK_INVALID;
  }

  int const rc = dsk_replace(pfile, drive);
  fclose(pfile);
  if (!named.empty()) {
    std::error_code ec;
    std::filesystem::remove(named, ec);
  }
  return rc;
}

// NOLINTNEXTLINE(misc-use-internal-linkage): external API consumed by other
// translation units/tests; internal linkage would break the link
int dsk_to_bytes(t_drive* drive, std::vector<uint8_t>& out) {
  // If there are no tracks, don't serialize
  if (drive->tracks == 0) {
    LOG_ERROR("No tracks to save");
    return ERR_DSK_WRITE;
  }
  out.clear();
  auto append = [&](const void* data, size_t size) {
    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    out.insert(out.end(), bytes, bytes + size);
  };

  t_DSK_header dh = {};
  memcpy(dh.id, "EXTENDED CPC DSK File\r\nDisk-Info\r\n", sizeof(dh.id));
  memcpy(dh.unused1, "konCePCja\r\n", 11);
  dh.tracks = drive->tracks;
  // correct side count, and indicate random DEs if necessary
  dh.sides = (drive->sides + 1) | (drive->random_DEs);
  dword pos = 0;
  for (dword track = 0; track < drive->tracks; track++) {
    for (dword side = 0; side <= drive->sides; side++) {
      if (drive->track[track][side].size) {  // track is formatted?
        dh.track_size[pos] =
            (drive->track[track][side].size + 0x100) >> 8;  // incl. header
      }
      pos++;
    }
  }
  append(&dh, sizeof(dh));

  for (dword track = 0; track < drive->tracks; track++) {
    for (dword side = 0; side <= drive->sides; side++) {
      const t_track& src = drive->track[track][side];
      if (!src.size) continue;  // unformatted track: no Track-Info block

      t_track_header th = {};
      memcpy(th.id, "Track-Info\r\n", sizeof(th.id));
      th.track = track;
      th.side = side;
      th.bps = 2;
      th.sectors = src.sectors;
      th.gap3 = 0x4e;
      th.filler = 0xe5;
      for (dword sector = 0; sector < th.sectors; sector++) {
        memcpy(&th.sector[sector][0], src.sector[sector].CHRN, 4);
        memcpy(&th.sector[sector][4], src.sector[sector].flags, 2);
        const dword stored = src.sector[sector].getTotalSize();
        th.sector[sector][6] = stored & 0xff;
        th.sector[sector][7] = (stored >> 8) & 0xff;
      }
      append(&th, sizeof(th));
      append(src.data, src.size);
    }
  }
  return 0;
}

int dsk_save(const std::string& filename, t_drive* drive) {
  std::vector<uint8_t> bytes;
  const int status = dsk_to_bytes(drive, bytes);
  if (status != 0) return status;

  if (!disc_replace_file(filename, bytes)) {
    LOG_ERROR("Error while writing to the file '" << filename << "'");
    return ERR_DSK_WRITE;
  }
  drive->altered = false;  // Drive is not modified anymore
  return 0;
}

int dsk_format(t_drive* drive, int iFormat) {
  const t_disk_format& fmt = disk_format[iFormat];

  drive->tracks = std::min<dword>(fmt.tracks, DSK_TRACKMAX);
  drive->sides = fmt.sides;
  const dword sector_size = 0x80 << fmt.sector_size;
  const dword sectors = fmt.sectors;
  if (drive->sides > DSK_SIDEMAX) {
    dsk_eject(drive);
    return ERR_DSK_SIDES;
  }
  if (sectors > DSK_SECTORMAX) {
    dsk_eject(drive);
    return ERR_DSK_SECTORS;
  }
  drive->sides--;  // zero base number of sides

  const dword track_size = sector_size * sectors;
  for (dword track = 0; track < drive->tracks; track++) {
    for (dword side = 0; side <= drive->sides; side++) {
      t_track& dst = drive->track[track][side];
      dst.sectors = sectors;
      dst.size = track_size;
      dst.data = new byte[track_size];
      memset(dst.data, fmt.filler_byte, track_size);

      byte* sector_data = dst.data;
      for (dword sector = 0; sector < sectors; sector++) {
        const byte chrn[4] = {static_cast<byte>(track), static_cast<byte>(side),
                              fmt.sector_ids[side][sector],
                              static_cast<byte>(fmt.sector_size)};
        memcpy(dst.sector[sector].CHRN, chrn, 4);
        dst.sector[sector].setSizes(sector_size, sector_size);
        dst.sector[sector].setData(sector_data);
        sector_data += sector_size;
      }
    }
  }
  drive->altered = true;  // flag disk as having been modified
  return 0;
}

namespace {
// Empties the deck without saying so: the first step of an insert, which
// announces the tape it ends with.
void tape_eject_quiet() {
  pbTapeImage.clear();
  pbTapeImageEnd = nullptr;
  subcycle_bridge_eject_tape();  // the deck side (frame-boundary deferred)
}

// Puts a block stream that was read and checked into the deck, in place of
// the tape there. Nothing touches the deck before this: a file that is
// refused leaves it as it was (beads-ow6r).
int tape_take(std::vector<byte>&& image) {
  tape_eject_quiet();
  pbTapeImage = std::move(image);
  pbTapeImageEnd = pbTapeImage.data() + pbTapeImage.size();
  return 0;
}
}  // namespace

void tape_eject() {
  tape_eject_quiet();
  media_note(MediaSlot::Tape, false, "");
  media_changed(MediaSlot::Tape);
}

// --- SNA <-> subcycle::Machine (Wave 1) -------------------------------------
// The legacy loader replayed chip state through z80_OUT_handler; the machine
// version replays it the same way through DMA-style io_write cycles, so any
// engine implementing the bus contract restores identically.

namespace {

// Build the "CPC+" chunk payload (ASIC_PLUS_CHUNK_SIZE bytes) at `p`. RMR2
// as last written: the memory Device keeps the cartridge page and the low-ROM
// slot, the ASIC whether the register page (membank 3) is paged in.
void plus_chunk_build(subcycle::Machine& m, uint8_t* p) {
  asic_plus_chunk_save(m.asic(), p);
  const uint8_t rmr2 = mem_cart_rmr2(m.memory());
  p[ASIC_PLUS_CHUNK_RMR2] =
      asic_page_on(m.asic()) ? static_cast<uint8_t>(rmr2 | 0x18) : rmr2;
  p[ASIC_PLUS_CHUNK_RMR2_WINAPE] = p[ASIC_PLUS_CHUNK_RMR2];
}

// Apply a "CPC+" chunk payload: the ASIC state, then RMR2 replayed through
// the Gate Array port (the ASIC is unlocked so it is honoured), then the
// saved lock state.
void plus_chunk_apply(subcycle::Machine& m, const uint8_t* p) {
  asic_plus_chunk_load(m.asic(), p);  // leaves the ASIC unlocked
  if (const uint8_t rmr2 = asic_plus_chunk_rmr2(p); rmr2 != 0)
    m.io_write(0x7F00, rmr2);
  asic_set_locked(m.asic(), p[ASIC_PLUS_CHUNK_UNLOCKED] == 0);
}

// The register page of a Plus just switched on: no sprites, no split, no
// raster interrupt. A reset keeps it, and a file from a plain CPC says nothing
// about it.
void plus_page_clear(subcycle::Machine& m) {
  uint8_t p[ASIC_PLUS_CHUNK_SIZE] = {};
  p[ASIC_PLUS_CHUNK_IVR] = 1;  // powers up with bit 0 set
  asic_plus_chunk_load(m.asic(), p);
  asic_set_locked(m.asic(), 1);
}

// The machine types of the SNA format: 0-2 as ours, 3 unknown, 4 the 6128
// Plus, 5 the 464 Plus, 6 the GX4000. konCePCja up to 6.11 wrote 3 for the
// Plus.
constexpr byte kSna6128Plus = 4;
byte sna_type_of_model(unsigned int model) {
  return model == 3 ? kSna6128Plus : static_cast<byte>(model);
}
unsigned int model_of_sna_type(byte type) {
  return type >= 3 && type <= 6 ? 3 : type;
}

constexpr size_t kSnaBank = 0x10000;  // what one memory chunk unpacks to

// The 64K bank the chunk `id` holds: "MEM0" the base RAM, "MEM1"-"MEM8" and
// "MX09"-"MX40" (hexadecimal) the expansion. -1: not a memory chunk.
int sna_memory_bank(const std::string& id) {
  if (id.compare(0, 3, "MEM") == 0)
    return id[3] >= '0' && id[3] <= '8' ? id[3] - '0' : -1;
  if (id.compare(0, 2, "MX") != 0) return -1;
  const std::string_view hex = "0123456789ABCDEF";
  const size_t hi = hex.find(id[2]);
  const size_t lo = hex.find(id[3]);
  if (hi == std::string_view::npos || lo == std::string_view::npos) return -1;
  const int bank = static_cast<int>((hi * 16) + lo);
  return bank >= 0x09 && bank <= 0x40 ? bank : -1;
}

// Unpacks a memory chunk into the kSnaBank bytes at `out`. One of exactly that
// size is not packed. In the others E5 n b stands for n times b, and E5 00 for
// one E5. False unless it comes to exactly one bank.
bool sna_unpack_bank(const std::vector<uint8_t>& in, uint8_t* out) {
  if (in.size() == kSnaBank) {
    std::memcpy(out, in.data(), kSnaBank);
    return true;
  }
  size_t at = 0, to = 0;
  while (at < in.size()) {
    size_t count = 1;
    uint8_t value = in[at++];
    if (value == 0xE5) {
      if (at == in.size()) return false;
      if (in[at] == 0) {
        ++at;
      } else {
        if (in.size() - at < 2) return false;
        count = in[at];
        value = in[at + 1];
        at += 2;
      }
    }
    if (count > kSnaBank - to) return false;
    std::memset(out + to, value, count);
    to += count;
  }
  return to == kSnaBank;
}

// What a snapshot holds after its header.
struct SnaBody {
  std::vector<uint8_t> ram;   // from physical address 0
  std::vector<uint8_t> kcdv;  // the KCDV chunk; empty: none
  std::vector<uint8_t> plus;  // the CPC+ chunk; empty: none
};

// Reads the RAM dump and the chunks after it (SNA v3: 4-char id, 32-bit LE
// length, data). KCDV (zakcpc): konCePCja's whole-board device state - exact,
// preferred. "CPC+": the standard Plus chunk (cpcwiki SNA format; what other
// emulators write) - applied when there is no usable KCDV. The memory chunks
// go over the dump, which may be empty when they hold all of the RAM. Unknown
// chunks are skipped. A CPC+ chunk is read only when its length is the
// standard one, and no chunk is ever read past the end of the file.
int sna_read_body(const t_SNA_header& sh, size_t machine_ram, FILE* pfile,
                  SnaBody& body) {
  size_t const snap_kb = (sh.ram_size[0] + (sh.ram_size[1] * 256)) & ~0x3fu;
  if (snap_kb * 1024 > machine_ram) {
    LOG_ERROR("snapshot: " << snap_kb << "K dump exceeds the machine's RAM");
    return ERR_SNA_SIZE;
  }
  body.ram.resize(snap_kb * 1024);
  if (snap_kb != 0 && fread(body.ram.data(), body.ram.size(), 1, pfile) != 1)
    return ERR_SNA_INVALID;
  bool base_ram = snap_kb != 0;

  uint64_t left = 0;
  {
    const long here = ftell(pfile);
    if (here >= 0 && fseek(pfile, 0, SEEK_END) == 0) {
      const long end = ftell(pfile);
      if (end > here) left = static_cast<uint64_t>(end - here);
    }
    if (here < 0 || fseek(pfile, here, SEEK_SET) != 0) left = 0;
  }
  while (left >= 8) {
    uint8_t ch[8];
    if (fread(ch, 8, 1, pfile) != 1) break;
    left -= 8;
    const uint32_t len = static_cast<uint32_t>(ch[4]) |
                         (static_cast<uint32_t>(ch[5]) << 8) |
                         (static_cast<uint32_t>(ch[6]) << 16) |
                         (static_cast<uint32_t>(ch[7]) << 24);
    const std::string id(reinterpret_cast<const char*>(ch), 4);
    const int bank = sna_memory_bank(id);
    if (len > left) {
      LOG_ERROR("snapshot: chunk \"" << id << "\" (" << len
                                     << " bytes) runs past the end of the "
                                        "file - ignored");
      if (bank >= 0) return ERR_SNA_INVALID;  // RAM is missing
      break;
    }
    std::vector<uint8_t> packed;
    std::vector<uint8_t>* want = nullptr;
    if (bank >= 0) {
      if ((static_cast<size_t>(bank) + 1) * kSnaBank > machine_ram) {
        LOG_ERROR("snapshot: chunk \"" << id << "\" exceeds the machine's RAM");
        return ERR_SNA_SIZE;
      }
      want = &packed;
    } else if (id == "KCDV") {
      want = &body.kcdv;  // its size varies; load_devices checks every record
    } else if (id == "CPC+") {
      if (len == ASIC_PLUS_CHUNK_SIZE) {
        want = &body.plus;
      } else {
        LOG_ERROR("snapshot: CPC+ chunk is " << len << " bytes, not "
                                             << ASIC_PLUS_CHUNK_SIZE
                                             << " - ignored");
      }
    }
    if (want != nullptr) {
      want->resize(len);
      if (len != 0 && fread(want->data(), len, 1, pfile) != 1) {
        want->clear();
        if (bank >= 0) return ERR_SNA_INVALID;
        break;
      }
    } else if (fseek(pfile, static_cast<long>(len), SEEK_CUR) != 0) {
      break;  // len <= the bytes left, which ftell measured as a long
    }
    left -= len;
    if (bank >= 0) {
      const size_t from = static_cast<size_t>(bank) * kSnaBank;
      if (body.ram.size() < from + kSnaBank) body.ram.resize(from + kSnaBank);
      if (!sna_unpack_bank(packed, body.ram.data() + from)) {
        LOG_ERROR("snapshot: chunk \"" << id << "\" is damaged");
        return ERR_SNA_INVALID;
      }
      if (bank == 0) base_ram = true;
    }
  }
  if (!base_ram) {
    LOG_ERROR("snapshot: it holds neither a RAM dump nor a MEM0 chunk");
    return ERR_SNA_INVALID;
  }
  return 0;
}

}  // namespace

int snapshot_load_machine(subcycle::Machine& m, FILE* pfile,
                          SnapshotSiliconDisc silicon_disc) {
  t_SNA_header sh{};
  if (fread(&sh, sizeof(sh), 1, pfile) != 1) return ERR_SNA_INVALID;
  if (memcmp(sh.id, "MV - SNA", 8) != 0) return ERR_SNA_INVALID;
  SnaBody body;
  if (const int rc = sna_read_body(sh, m.ram_size(), pfile, body); rc != 0)
    return rc;
  const std::vector<uint8_t>& ram = body.ram;
  const std::vector<uint8_t>& kcdv = body.kcdv;
  const std::vector<uint8_t>& plus = body.plus;

  // Kept, the disc still has what programs saved on it since the snapshot.
  std::vector<uint8_t> silicon;
  if (silicon_disc == SnapshotSiliconDisc::Keep && m.silicon_disc_enabled()) {
    silicon.resize(subcycle::Machine::kSiliconSize);
    m.silicon_disc_save(silicon.data(), silicon.size());
  }

  m.reset();
  if (asic_vid_active(m.asic()) != 0) plus_page_clear(m);
  for (size_t i = 0; i < ram.size(); i++) m.ram_write(i, ram[i]);

  Z80Regs r = m.regs();
  r.af = static_cast<uint16_t>(sh.AF[0] | (sh.AF[1] << 8));
  r.bc = static_cast<uint16_t>(sh.BC[0] | (sh.BC[1] << 8));
  r.de = static_cast<uint16_t>(sh.DE[0] | (sh.DE[1] << 8));
  r.hl = static_cast<uint16_t>(sh.HL[0] | (sh.HL[1] << 8));
  r.af_ = static_cast<uint16_t>(sh.AFx[0] | (sh.AFx[1] << 8));
  r.bc_ = static_cast<uint16_t>(sh.BCx[0] | (sh.BCx[1] << 8));
  r.de_ = static_cast<uint16_t>(sh.DEx[0] | (sh.DEx[1] << 8));
  r.hl_ = static_cast<uint16_t>(sh.HLx[0] | (sh.HLx[1] << 8));
  r.ix = static_cast<uint16_t>(sh.IX[0] | (sh.IX[1] << 8));
  r.iy = static_cast<uint16_t>(sh.IY[0] | (sh.IY[1] << 8));
  r.sp = static_cast<uint16_t>(sh.SP[0] | (sh.SP[1] << 8));
  r.pc = static_cast<uint16_t>(sh.PC[0] | (sh.PC[1] << 8));
  r.i = sh.I;
  r.r = sh.R;
  r.im = (sh.IM <= 2) ? sh.IM : 1;
  r.iff1 = sh.IFF0 ? 1 : 0;
  r.iff2 = sh.IFF1 ? 1 : 0;
  r.halted = 0;
  m.set_regs(r);

  // Gate Array: pen-select + ink for every entry, then pen / ROM / RAM config.
  for (int n = 0; n < 17; n++) {
    m.io_write(0x7F00, static_cast<uint8_t>(n == 16 ? 0x10 : n));
    m.io_write(0x7F00,
               static_cast<uint8_t>((sh.ga_ink_values[n] & 0x1F) | 0x40));
  }
  m.io_write(0x7F00, sh.ga_pen & 0x3F);
  m.io_write(0x7F00, static_cast<uint8_t>((sh.ga_ROM_config & 0x3F) | 0x80));
  m.io_write(0x7F00, static_cast<uint8_t>((sh.ga_RAM_config & 0x3F) | 0xC0));
  // CRTC register file + selection.
  for (int n = 0; n < 18; n++) {
    m.io_write(0xBC00, static_cast<uint8_t>(n));
    m.io_write(0xBD00, sh.crtc_registers[n]);
  }
  m.io_write(0xBC00, sh.crtc_reg_select);
  // Upper ROM select.
  m.io_write(0xDF00, sh.upper_ROM);
  // PPI: mode word FIRST (a real 8255 mode-set clears the latches), then ports.
  m.io_write(0xF700, sh.ppi_control);
  m.io_write(0xF400, sh.ppi_A);
  m.io_write(0xF500, sh.ppi_B);
  m.io_write(0xF600, sh.ppi_C);
  // PSG register file + selection (direct, like the legacy SetAYRegister).
  for (int n = 0; n < 16; n++)
    m.psg_poke(static_cast<uint8_t>(n), sh.psg_registers[n]);
  m.psg_select(sh.psg_reg_select);
  // The header has no place for the envelope's progress.
  psg_restart_env(m.psg());

  if (sh.version > 2) {
    fdc_poke_mechanics(m.fdc(), sh.fdc_motor, sh.drvA_current_track,
                       sh.drvB_current_track);
    printer_poke_latch(m.printer(), sh.printer_data);
    crtc_restore_v3(
        m.crtc(),
        static_cast<uint16_t>(sh.crtc_addr[0] + (sh.crtc_addr[1] * 256)),
        static_cast<uint16_t>(sh.crtc_scanline[0] +
                              (sh.crtc_scanline[1] * 256)),
        sh.crtc_char_count[0], sh.crtc_line_count, sh.crtc_raster_count,
        sh.crtc_hsw_count, sh.crtc_vsw_count, sh.crtc_flags[0],
        sh.crtc_vt_adjust_count);
    ga_poke_counters(m.gate_array(), sh.ga_int_delay, sh.ga_sl_count,
                     sh.z80_int_pending);
  }

  const bool same_model = model_of_sna_type(sh.cpc_model) == CPC.model;
  bool board_restored = false;
  if (!kcdv.empty()) {
    std::string why;
    if (!same_model) {
      LOG_ERROR("snapshot: KCDV chunk is for model "
                << static_cast<int>(sh.cpc_model) << ", machine is model "
                << CPC.model << " - ignored");
    } else if (m.load_devices(kcdv, &why)) {
      board_restored = true;
    } else {
      LOG_ERROR("snapshot: KCDV chunk refused (" << why << ")");
    }
  }
  if (!silicon.empty()) m.silicon_disc_load(silicon.data(), silicon.size());
  if (!board_restored && !plus.empty()) {
    AsicRegs ar{};
    asic_peek(m.asic(), &ar);
    if (CPC.model == 3 && ar.plugged) {
      plus_chunk_apply(m, plus.data());
    } else {
      LOG_ERROR("snapshot: CPC+ chunk on a non-Plus machine - ignored");
    }
  }

  if (sh.version > 2) {
    CrtcRegs cr{};
    crtc_peek(m.crtc(), &cr);
    // Up to 6.11 konCePCja (KCDV) wrote 0 whatever CRTC it had.
    if (sh.crtc_type != cr.type && (sh.crtc_type != 0 || kcdv.empty()))
      LOG_WARNING("snapshot: saved with CRTC type "
                  << static_cast<int>(sh.crtc_type) << ", machine has type "
                  << static_cast<int>(cr.type) << " — state loaded as-is");
  }
  if (sh.version > 1 && !same_model) {
    LOG_ERROR("snapshot: saved for model " << static_cast<int>(sh.cpc_model)
                                           << ", machine is model " << CPC.model
                                           << " — state loaded as-is");
  }
  subcycle_bridge_sync_regs_view();
  subcycle_bridge_sync_chip_views();
  set_osd_message("Snapshot loaded (sub-cycle engine)");
  return 0;
}

int snapshot_save_machine(subcycle::Machine& m, const std::string& filename,
                          const Z80Regs* header_regs) {
  t_SNA_header sh{};
  memcpy(sh.id, "MV - SNA", sizeof(sh.id));
  sh.version = 3;
  const Z80Regs r = header_regs != nullptr ? *header_regs : m.regs();
  sh.AF[0] = r.af & 0xFF;
  sh.AF[1] = r.af >> 8;
  sh.BC[0] = r.bc & 0xFF;
  sh.BC[1] = r.bc >> 8;
  sh.DE[0] = r.de & 0xFF;
  sh.DE[1] = r.de >> 8;
  sh.HL[0] = r.hl & 0xFF;
  sh.HL[1] = r.hl >> 8;
  sh.AFx[0] = r.af_ & 0xFF;
  sh.AFx[1] = r.af_ >> 8;
  sh.BCx[0] = r.bc_ & 0xFF;
  sh.BCx[1] = r.bc_ >> 8;
  sh.DEx[0] = r.de_ & 0xFF;
  sh.DEx[1] = r.de_ >> 8;
  sh.HLx[0] = r.hl_ & 0xFF;
  sh.HLx[1] = r.hl_ >> 8;
  sh.IX[0] = r.ix & 0xFF;
  sh.IX[1] = r.ix >> 8;
  sh.IY[0] = r.iy & 0xFF;
  sh.IY[1] = r.iy >> 8;
  sh.SP[0] = r.sp & 0xFF;
  sh.SP[1] = r.sp >> 8;
  sh.PC[0] = r.pc & 0xFF;
  sh.PC[1] = r.pc >> 8;
  sh.I = r.i;
  sh.R = r.r;
  sh.IM = r.im;
  sh.IFF0 = r.iff1;
  sh.IFF1 = r.iff2;
  GateArrayRegs ga{};
  ga_peek(m.gate_array(), &ga);
  memcpy(sh.ga_ink_values, ga.ink, 17);
  sh.ga_pen = ga.pen;
  sh.ga_ROM_config = ga.rom_config;
  sh.ga_RAM_config = ga.ram_config;  // mode rides in rom_config bits 0-1
  CrtcRegs cr{};
  crtc_peek(m.crtc(), &cr);
  memcpy(sh.crtc_registers, cr.reg, 18);
  sh.crtc_reg_select = cr.reg_select;
  MemRegs mr{};
  mem_peek(m.memory(), &mr);
  sh.upper_ROM = mr.rom_select;
  PpiRegs pp{};
  ppi_peek(m.ppi(), &pp);
  sh.ppi_A = pp.portA;
  sh.ppi_B = pp.portB;
  sh.ppi_C = pp.portC;
  sh.ppi_control = pp.control;
  PsgRegs ps{};
  psg_peek(m.psg(), &ps);
  memcpy(sh.psg_registers, ps.reg, 16);
  sh.psg_reg_select = ps.sel;
  sh.cpc_model = sna_type_of_model(CPC.model);
  FdcRegs fr{};
  fdc_peek(m.fdc(), &fr);
  sh.fdc_motor = fr.motor;
  sh.drvA_current_track = fr.track[0];
  sh.drvB_current_track = fr.track[1];
  PrinterRegs prt{};
  printer_peek(m.printer(), &prt);
  sh.printer_data = prt.latch;
  sh.frame_scanline[0] = cr.scanline & 0xFF;
  sh.frame_scanline[1] = cr.scanline >> 8;
  sh.crtc_type = cr.type;
  sh.crtc_addr[0] = cr.ma & 0xFF;
  sh.crtc_addr[1] = cr.ma >> 8;
  sh.crtc_scanline[0] = cr.scanline & 0xFF;
  sh.crtc_scanline[1] = cr.scanline >> 8;
  sh.crtc_char_count[0] = cr.hcc & 0xFF;
  sh.crtc_line_count = cr.vcc;
  sh.crtc_raster_count = cr.ra;
  sh.crtc_vt_adjust_count = cr.vta;
  sh.crtc_hsw_count = cr.hsw;
  sh.crtc_vsw_count = cr.vsw;
  {
    dword dwFlags = 0;
    if (cr.vsync) dwFlags |= 1;
    if (cr.hsync) dwFlags |= 2;
    if (cr.in_vta) dwFlags |= 0x80;
    sh.crtc_flags[0] = dwFlags & 0xFF;
    sh.crtc_flags[1] = (dwFlags >> 8) & 0xFF;
  }
  sh.ga_int_delay = ga.hs_count;
  sh.ga_sl_count = ga.sl_count;
  sh.z80_int_pending = ga.irq;
  const size_t ram_bytes = m.ram_size();
  sh.ram_size[0] = (ram_bytes / 1024) & 0xFF;
  sh.ram_size[1] = ((ram_bytes / 1024) >> 8) & 0xFF;

  std::vector<uint8_t> file;
  auto append = [&file](const void* data, size_t size) {
    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    file.insert(file.end(), bytes, bytes + size);
  };
  append(&sh, sizeof(sh));
  file.resize(sizeof(sh) + ram_bytes);
  m.ram_copy(0, file.data() + sizeof(sh), ram_bytes);
  if (CPC.model == 3) {  // "CPC+": the standard Plus chunk
    uint8_t ch[8 + ASIC_PLUS_CHUNK_SIZE];
    std::memcpy(ch, "CPC+", 4);
    ch[4] = ASIC_PLUS_CHUNK_SIZE & 0xFF;
    ch[5] = (ASIC_PLUS_CHUNK_SIZE >> 8) & 0xFF;
    ch[6] = 0;
    ch[7] = 0;
    plus_chunk_build(m, ch + 8);
    append(ch, sizeof(ch));
  }
  {  // KCDV: the board, peripherals that are plugged in only
    const std::vector<uint8_t> blob = m.save_devices(true);
    const uint32_t len = static_cast<uint32_t>(blob.size());
    const uint8_t ch[8] = {'K',
                           'C',
                           'D',
                           'V',
                           static_cast<uint8_t>(len),
                           static_cast<uint8_t>(len >> 8),
                           static_cast<uint8_t>(len >> 16),
                           static_cast<uint8_t>(len >> 24)};
    append(ch, sizeof(ch));
    append(blob.data(), blob.size());
  }
  const bool saved = disc_replace_file(filename, file);
  if (!saved) LOG_ERROR("snapshot: cannot write " << filename);
  set_osd_message(saved ? "Snapshot saved (sub-cycle engine)"
                        : "Snapshot save FAILED");
  return saved ? 0 : ERR_SNA_WRITE;
}

int snapshot_load(FILE* pfile, SnapshotSiliconDisc silicon_disc) {
  subcycle::Machine* const m = subcycle_bridge_machine();
  // machine not up yet: nothing to restore into
  if (m == nullptr) return ERR_SNA_INVALID;
  int const rc = snapshot_load_machine(*m, pfile, silicon_disc);
#ifdef KONCPC_ULTRA
  if (rc == 0) subcycle_bridge_disconnect_ultra();
#endif
  // Restore is the replay's own load. One that failed changed nothing.
  if (rc == 0 && silicon_disc == SnapshotSiliconDisc::Keep)
    session_end_playback();
  return rc;
}

int snapshot_load(const std::string& filename,
                  SnapshotSiliconDisc silicon_disc) {
  FILE* pfile = fopen(filename.c_str(), "rb");
  if (pfile == nullptr) {
    LOG_ERROR("Error loading snapshot: file not found: '" << filename << "'");
    return ERR_FILE_NOT_FOUND;
  }
  int const rc = snapshot_load(pfile, silicon_disc);
  fclose(pfile);
  return rc;
}

namespace {
// Runs `load` with the machine held. A snapshot is another program: frontends
// are told, as of a reset, so that they read again what they show.
int load_and_announce(const std::function<int()>& load) {
  return cpc_with_machine_held([&] {
    int const rc = load();
    if (rc == 0) cpc_announce_reset({});
    return rc;
  });
}
}  // namespace

int snapshot_load_alone(const std::string& filename) {
  return load_and_announce([&] { return snapshot_load(filename); });
}

int snapshot_save_alone(const std::string& filename) {
  return cpc_with_machine_held([&] { return snapshot_save(filename); });
}

namespace {
int slot_insert(t_slot& slot, const std::string& path);  // defined below
}  // namespace

int snapshot_insert(const std::string& path) {
  return load_and_announce([&] { return slot_insert(CPC.snapshot, path); });
}

int tape_insert(FILE* pfile) {
  byte header[10];
  if (fread(header, sizeof(header), 1, pfile) != 1) {
    LOG_ERROR("Error loading tape: couldn't read header");
    return ERR_TAP_INVALID;
  }
  // Rewind so the format-specific loader can recheck the header
  fseek(pfile, 0, SEEK_SET);
  if (memcmp(header, "ZXTape!\032", 8) == 0) {  // CDT file?
    LOG_DEBUG("tape_insert CDT file");
    return tape_insert_cdt(pfile);
  }
  if (memcmp(header, "Creative", 8) == 0) {  // VOC file ?
    LOG_DEBUG("tape_insert VOC file");
    return tape_insert_voc(pfile);
  }
  LOG_ERROR("Error loading tape: Unrecognized file type");
  return ERR_TAP_INVALID;
}

int tape_insert(const std::string& filename) {
  LOG_DEBUG("tape_insert " << filename);
  FILE* pfile;
  if ((pfile = fopen(filename.c_str(), "rb")) == nullptr) {
    LOG_ERROR("Error loading tape: File not found: '" << filename << "'");
    return ERR_FILE_NOT_FOUND;
  }

  int const iRetCode = tape_insert(pfile);
  fclose(pfile);

  return iRetCode;
}

int tape_insert_cdt(FILE* pfile) {
  // Host-side CDT/TZX ingest: keep the RAW block stream (the file body after
  // the 10-byte "ZXTape!" header) in pbTapeImage. The deck Device receives
  // the same bytes (file_load hands it the whole file), so the host block
  // table built by tape_scan_blocks and the deck's block ordinals are walks
  // over identical data — the seek UI depends on that.
  byte header[10];
  if (fread(header, sizeof(header), 1, pfile) != 1) {
    LOG_ERROR("Couldn't read CDT header");
    return ERR_TAP_INVALID;
  }
  if (memcmp(header, "ZXTape!\032", 8) != 0) {
    LOG_ERROR("Invalid CDT header");
    return ERR_TAP_INVALID;
  }
  if (header[0x08] != 1) {  // major version must be 1
    LOG_ERROR("Invalid CDT major version");
    return ERR_TAP_INVALID;
  }
  const long lFileSize = file_size(fileno(pfile)) - 10;
  if (lFileSize <= 0) {
    LOG_ERROR("Invalid CDT file size");
    return ERR_TAP_INVALID;
  }
  std::vector<byte> image(static_cast<size_t>(lFileSize));
  if (fread(image.data(), lFileSize, 1, pfile) != 1) {
    LOG_ERROR("Couldn't read CDT file");
    return ERR_TAP_INVALID;
  }
  // Validate: the deck's own block sizing must land exactly on end-of-file.
  {
    const uint32_t len = static_cast<uint32_t>(lFileSize);
    uint32_t pos = 0;
    while (pos < len) {
      const uint32_t sz = tape_cdt_block_len(image.data(), len, pos);
      if (sz == 0 || sz > len - pos) {
        LOG_ERROR("CDT block 0x" << std::hex << static_cast<int>(image[pos])
                                 << std::dec << " extends past end of file");
        return ERR_TAP_INVALID;
      }
      pos += sz;
    }
  }
  return tape_take(std::move(image));
}

int tape_insert_voc(FILE* pfile) {
  // .voc rides the clean VOC->TZX converter (voc_import.cpp); the host keeps
  // the converted block stream so the tape UI table matches what the deck
  // plays (file_load runs the same conversion for the deck).
  const long lFileSize = file_size(fileno(pfile));
  if (lFileSize <= 0) {
    LOG_ERROR("Reading VOC file: empty file");
    return ERR_TAP_BAD_VOC;
  }
  std::vector<uint8_t> voc(static_cast<size_t>(lFileSize));
  if (fread(voc.data(), voc.size(), 1, pfile) != 1) {
    LOG_ERROR("Reading VOC file: read error");
    return ERR_TAP_BAD_VOC;
  }
  std::vector<uint8_t> tzx = voc_to_tzx(voc.data(), voc.size());
  if (tzx.size() <= 10) {
    LOG_ERROR("Reading VOC file: invalid VOC file");
    return ERR_TAP_BAD_VOC;
  }
  // Strip the TZX header.
  return tape_take(std::vector<byte>(tzx.begin() + 10, tzx.end()));
}

void cartridge_load() {
  if (CPC.model >= 3) {
    if (file_load(CPC.cartridge)) {
      fprintf(stderr, "Load of cartridge failed. Aborting.\n");
      cleanExit(-1);
    }
  }
}

int cartridge_load(const std::string& filepath) {
  if (CPC.model >= 3) {
    return cpr_load(filepath);
  }
  LOG_ERROR(
      "Loading cartridge: not supported on the chosen CPC model: CPC.model="
      << CPC.model);
  return ERR_FILE_UNSUPPORTED;
}

int cartridge_load(FILE* file) {
  if (CPC.model >= 3) {
    return cpr_load(file);
  }
  LOG_ERROR(
      "Loading cartridge: not supported on the chosen CPC model: CPC.model="
      << CPC.model);
  return ERR_FILE_UNSUPPORTED;
}

bool drive_takes_image(uint8_t unit) {
#ifdef KONCPC_ULTRA
  return UltraPorts::accepts_image(unit);
#else
  return unit < 2;
#endif
}

bool drive_takes_flux(uint8_t unit) {
  if (!drive_takes_image(unit)) return false;
  if (unit == 0) return true;
#ifdef KONCPC_ULTRA
  const char* b = std::getenv("KONCPC_ULTRA_DRIVE_B");
  return b && std::string_view(b) == "image";
#else
  return false;
#endif
}

std::string drive_extensions(const DRIVE drive) {
  switch (drive) {
    case DRIVE::DSK_A:
      if (!drive_takes_image(0)) return {};
      return ".dsk.ipf.raw.scp.hfe.a2r";
    case DRIVE::DSK_B:
      if (!drive_takes_image(1)) return {};
      return drive_takes_flux(1) ? ".dsk.ipf.raw.scp.hfe" : ".dsk.ipf.raw";
    case DRIVE::TAPE:
      return ".cdt.voc";
    case DRIVE::SNAPSHOT:
      return ".sna";
    case DRIVE::CARTRIDGE:
      return ".cpr.xpr";
  }
  LOG_ERROR("Unsupported drive type: " << static_cast<int>(drive))
  return "";
}

std::string media_extension(const std::string& path) {
  auto const of = [](const std::string& name) {
    return stringutils::lower(std::filesystem::path(name).extension().string());
  };
  if (of(path) != ".zip") return of(path);
  zip::t_zip_info zip_info;
  zip_info.filename = path;
  zip_info.extensions = zip::kAllSupportedZipMediaExtensions;
  if (zip::dir(&zip_info) || zip_info.filesOffsets.empty()) return ".zip";
  return of(zip_info.filesOffsets.front().first);
}

std::string slot_archive_entry(const t_slot& slot) {
  const std::string& f = slot.file;
  if (f.size() < 4) return {};
  if (stringutils::lower(f.substr(f.size() - 4)) != ".zip") return {};
  zip::t_zip_info zi;
  zi.filename = f;
  zi.extensions = drive_extensions(slot.drive);
  if (zip::dir(&zi) != 0 || zi.filesOffsets.empty()) return {};
  return zi.filesOffsets[slot.zip_index % zi.filesOffsets.size()].first;
}

// Read a whole file into memory — for mirroring media into the sub-cycle
// engine, which wants the raw image bytes rather than parsed track structures.
namespace {
std::vector<uint8_t> read_file_bytes(FILE* file) {
  std::vector<uint8_t> bytes;
  if (file == nullptr) return bytes;
  uint8_t buf[65536];
  size_t got;
  while ((got = fread(buf, 1, sizeof(buf), file)) > 0)
    bytes.insert(bytes.end(), buf, buf + got);
  fclose(file);
  return bytes;
}
}  // namespace

namespace {
std::vector<uint8_t> read_file_bytes(const std::string& path) {
  return read_file_bytes(fopen(path.c_str(), "rb"));
}
}  // namespace

namespace {
// The slots' names are written by whoever loads or ejects (the main loop, the
// servers' threads) and shown by the UI.
std::mutex& slot_mutex() {
  static std::mutex mutex;
  return mutex;
}

void slot_set(t_slot& slot, const t_slot& to) {
  std::scoped_lock const lock(slot_mutex());
  slot.file = to.file;
  slot.zip_index = to.zip_index;
}
}  // namespace

t_slot slot_copy(const t_slot& slot) {
  std::scoped_lock const lock(slot_mutex());
  return slot;
}

void slot_clear(t_slot& slot) {
  std::scoped_lock const lock(slot_mutex());
  slot.file.clear();
}

bool slot_rename(t_slot& slot, const std::string& from, const std::string& to) {
  std::scoped_lock const lock(slot_mutex());
  if (slot.file != from) return false;
  slot.file = to;
  slot.zip_index = 0;
  return true;
}

// Still some duplication there... but it cannot really be helped
namespace {

// Whether drive `drive` would take this image, decided on copies so that a
// refusal leaves both drives as they were: 0, or the error the load would end
// in. In drive A the flux formats are the disc (the sub-cycle FDC reads
// flux), so their transcoded capture is left in `scp` for the load to use.
int disc_image_check(DRIVE drive, const std::string& extension, bool from_file,
                     const std::string& file, const std::vector<uint8_t>& bytes,
                     std::vector<uint8_t>& scp) {
  if (bytes.empty()) {
    std::error_code ec;
    bool const missing = from_file && !std::filesystem::exists(file, ec);
    LOG_ERROR((missing ? "File not found: " : "Empty disc image: ") << file);
    return missing ? ERR_FILE_NOT_FOUND : ERR_DSK_INVALID;
  }
  auto scratch = std::make_unique<t_drive>();
  int rc = 0;
  if (extension == ".dsk") {
    rc = dsk_load_bytes(bytes.data(), bytes.size(), scratch.get());
  } else if (drive == DRIVE::DSK_A || extension == ".hfe" ||
             extension == ".scp") {
    if (drive == DRIVE::DSK_B && !drive_takes_flux(1))
      return ERR_FILE_UNSUPPORTED;
    scp = flux::to_scp(bytes.data(), bytes.size(), extension);
    if (scp.empty()) rc = ERR_DSK_INVALID;
  } else {
    // .ipf and .raw in drive B, where the sector view is the disc.
    rc = ipf_load_bytes(bytes.data(), bytes.size(), scratch.get());
  }
  dsk_eject_host(scratch.get());
  return rc;
}

}  // namespace

namespace {
// Loads `path` into `slot`, which names it only if it is taken.
int slot_insert(t_slot& slot, const std::string& path) {
  t_slot incoming = slot_copy(slot);
  incoming.file = path;
  incoming.zip_index = 0;
  int const rc = file_load(incoming);
  if (rc == 0) slot_set(slot, incoming);
  return rc;
}
}  // namespace

int disc_insert(t_slot& slot, const std::string& path) {
  return slot_insert(slot, path);
}

int tape_deck_insert(t_slot& slot, const std::string& path) {
  return slot_insert(slot, path);
}

int disc_insert_next(t_slot& slot) {
  t_slot next = slot_copy(slot);
  next.zip_index += 1;  // file_load() wraps it
  int const rc = file_load(next);
  if (rc == 0) slot_set(slot, next);
  return rc;
}

int file_load(t_slot& slot) {
  if ((slot.drive == DRIVE::DSK_A && !drive_takes_image(0)) ||
      (slot.drive == DRIVE::DSK_B && !drive_takes_image(1))) {
    if (!slot.file.empty())
      LOG_ERROR("Drive is reserved for Ultra or disabled");
    return ERR_FILE_UNSUPPORTED;
  }
  if (slot.file.empty()) {
    // Special casing because this is not an error if called from loadSlots
    LOG_VERBOSE("Ignoring empty filename passed to file_load.")
    return ERR_FILE_NOT_FOUND;
  }
  if (slot.file.length() < 4) {
    LOG_ERROR("File path is too short: '" << slot.file << "'");
    return ERR_FILE_NOT_FOUND;
  }
  int pos = slot.file.length() - 4;
  std::string extension = stringutils::lower(slot.file.substr(pos));

  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  FILE* file = nullptr;
  std::string zip_inner;  // inner filename when loading out of a zip
  if (extension == ".zip") {
    zip::t_zip_info zip_info;
    zip_info.filename = slot.file;
    zip_info.extensions = drive_extensions(slot.drive);
    if (zip::dir(&zip_info)) {
      // error or nothing relevant found
      LOG_ERROR("Error opening or parsing zip file " << slot.file);
      return ERR_FILE_UNZIP_FAILED;
    }

    slot.zip_index = slot.zip_index % zip_info.filesOffsets.size();
    std::string const filename = zip_info.filesOffsets[slot.zip_index].first;
    pos = filename.length() - 4;
    extension = stringutils::lower(
        filename.substr(pos));  // grab the extension in lowercases
    LOG_DEBUG("Extracting " << slot.file << ", " << filename << ", "
                            << extension);
    file = extractFile(slot.file, filename, extension);
    zip_inner = filename;
    if (zip_info.filesOffsets.size() > 1) {
      // Give 5s to the user to read the message.
      set_osd_message(
          "Loaded '" + filename + "' - Press Shift+F5 for next file", 5000);
    }
  }

  // Raw image bytes for mirroring into the sub-cycle engine (the parsed
  // t_drive structures consumed the loader's copy).
  auto slot_bytes = [&]() -> std::vector<uint8_t> {
    return zip_inner.empty()
               ? read_file_bytes(slot.file)
               : read_file_bytes(extractFile(slot.file, zip_inner, extension));
  };

  for (const auto& loader : files_loader_list) {
    if (slot.drive != loader.drive || extension != loader.extension) continue;
    // Flux containers only use the loader below to fill the best-effort legacy
    // sector view (disc-tools/DSK-export). The real medium is the flux
    // transcoded below, so a sector-view failure must NOT abort the load — e.g.
    // ipf_load returns an error for a CAPS-encoder IPF, yet a mainstream SPS
    // IPF must still reach flux::to_scp (the clean-room decoder).
    const bool is_flux = extension == ".ipf" || extension == ".raw" ||
                         extension == ".scp" || extension == ".hfe" ||
                         extension == ".a2r";
    // A disc is tried on copies before either drive is touched: the loaders
    // below empty the drive first, and a file that is then refused would
    // leave it empty (beads-3o1.8). The bytes are read once, for the check
    // and for the machine.
    std::vector<uint8_t> disc_bytes;
    std::vector<uint8_t> disc_scp;
    // Before the read: the disc in the drive may be this same file, and its
    // unsaved writes reach it only when it leaves the drive.
    uint64_t const saves_seen = subcycle_bridge_disc_saves();
    DiscFileStamp as_read;
    if (slot.drive == DRIVE::DSK_A || slot.drive == DRIVE::DSK_B) {
      if (subcycle_bridge_active()) as_read = disc_file_stamp(slot.file);
      disc_bytes = slot_bytes();
      int const refused =
          disc_image_check(slot.drive, extension, zip_inner.empty(), slot.file,
                           disc_bytes, disc_scp);
      if (refused != 0) {
        if (file) fclose(file);
        LOG_ERROR("Refused " << slot.file << ": the drive keeps its disc");
        return refused;
      }
    }
    // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
    // mutated (out-param/compound-assign/loop/reference)
    int ret = file ? loader.load_from_file(file)
                   : loader.load_from_filename(slot.file);
    if (file) fclose(file);
    // The tape and cartridge loaders read and check the whole file before they
    // touch the deck or the port: one that is refused leaves what is there,
    // and is no change.
    if (ret != 0 &&
        (slot.drive == DRIVE::TAPE || slot.drive == DRIVE::CARTRIDGE)) {
      LOG_ERROR("Refused " << slot.file << ": the "
                           << (slot.drive == DRIVE::TAPE
                                   ? "deck keeps its tape"
                                   : "port keeps its cartridge"));
      return ret;
    }
    // Whatever the outcome, the drive no longer holds what it held: a zip
    // member parsed from a FILE* and the flux formats never pass dsk_eject.
    // The bump must land AFTER the swap is queued below, next to the queue
    // write (the way dsk_eject bumps next to subcycle_bridge_eject_media):
    // announced earlier, a render-thread pull landing in the gap would list
    // the outgoing disc and then record this generation as the one it listed.
    // `loaded` is what the slot ends up holding: this file, or nothing. The
    // tape deck and the cartridge port are announced the same way.
    auto announce = [&slot](bool loaded) {
      MediaSlot which = MediaSlot::DriveA;
      switch (slot.drive) {
        case DRIVE::DSK_A:
          break;
        case DRIVE::DSK_B:
          which = MediaSlot::DriveB;
          break;
        case DRIVE::TAPE:
          which = MediaSlot::Tape;
          break;
        case DRIVE::CARTRIDGE:
          which = MediaSlot::Cartridge;
          break;
        case DRIVE::SNAPSHOT:
          return;  // a snapshot is not a medium
      }
      media_note(which, loaded, slot.file);
      media_changed(which);
    };

    if (!subcycle_bridge_active()) {
      announce(ret == 0);
      return ret;
    }
    if (ret != 0 && !is_flux) {
      announce(false);
      return ret;
    }

    if (slot.drive == DRIVE::TAPE) {
      std::vector<uint8_t> bytes = slot_bytes();
      // .voc: the deck speaks TZX — convert (clean-room, voc_import.cpp).
      if (extension == ".voc") bytes = voc_to_tzx(bytes.data(), bytes.size());
      if (!bytes.empty()) subcycle_bridge_insert_tape(std::move(bytes));
      announce(true);
    } else if (extension == ".dsk" &&
               (slot.drive == DRIVE::DSK_A || slot.drive == DRIVE::DSK_B)) {
      // Mirror the new disc into the sub-cycle engine (the Z80 thread
      // applies it at the next frame boundary): the bytes the check read.
      const int unit = (slot.drive == DRIVE::DSK_B) ? 1 : 0;
      subcycle_bridge_insert_media(std::move(disc_bytes), false, unit,
                                   slot.file, zip_inner, saves_seen, &as_read);
      announce(true);
    } else if (is_flux) {
      // The sub-cycle FDC eats flux: run the raw file bytes through the unified
      // content-sniffing dispatcher (flux::to_scp) into an in-memory SCP
      // capture. For .ipf/.raw the loader above ran ipf_load into driveA (the
      // sector view disc-tools/DSK-export need), and to_scp falls back to that
      // mirror only for CAPS-encoder IPFs. IPF/RAW in B retain the sector view.
      if (slot.drive == DRIVE::DSK_A || !disc_scp.empty()) {
        // Transcoded by the check above: no flux, no load, and nothing
        // changed.
        subcycle_bridge_insert_media(
            std::move(disc_scp), true, slot.drive == DRIVE::DSK_B ? 1 : 0,
            slot.file, zip_inner, saves_seen, &as_read);
        announce(true);
        return 0;  // flux transcode is the authority: a successful decode is a
                   // successful load even when the sector-view loader
                   // (ipf_load) failed or was stubbed out in a clean build.
      }
      LOG_INFO(
          "subcycle engine: IPF/RAW in "
          "drive B keeps the host sector view");
      announce(ret == 0);
    } else if (slot.drive == DRIVE::CARTRIDGE) {
      announce(true);
    }
    return ret;
  }
  LOG_ERROR("File format unsupported for " << slot.file);
  return ERR_FILE_UNSUPPORTED;
}
