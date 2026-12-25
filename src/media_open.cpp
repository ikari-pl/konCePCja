#include "media_open.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <vector>

#include "errors.h"
#include "hw_views.h"  // tape_scan_blocks
#include "imgui_ui_testable.h"
#include "ipc_mru.h"
#include "koncepcja.h"
#include "slotshandler.h"
#include "subcycle_bridge.h"
#include "zip_archive.h"

extern t_CPC CPC;

namespace {

std::string lower_extension(const std::string& path) {
  std::string ext = std::filesystem::path(path).extension().string();
  std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return ext;
}

int load(MediaKind kind, const std::string& path) {
  switch (kind) {
    case MediaKind::DiskA:
      return cpc_with_machine_held(
          [&] { return disc_insert(CPC.driveA, path); });
    case MediaKind::DiskB:
      return cpc_with_machine_held(
          [&] { return disc_insert(CPC.driveB, path); });
    case MediaKind::Tape:
      return cpc_with_machine_held([&] {
        int const rc = tape_deck_insert(CPC.tape, path);
        if (rc == 0) {
          // The loader queued the deck's half for the next frame. Give the
          // deck the tape now, so it and the block table change together.
          subcycle_bridge_apply_pending_media();
          tape_scan_blocks();
        }
        return rc;
      });
    case MediaKind::Snapshot:
      return snapshot_insert(path);
    case MediaKind::Cartridge:
      return cpc_cartridge_insert(path);
  }
  return ERR_FILE_UNSUPPORTED;
}

const char* loaded_label(MediaKind kind) {
  switch (kind) {
    case MediaKind::DiskA:
      return "Drive A: ";
    case MediaKind::DiskB:
      return "Drive B: ";
    case MediaKind::Tape:
      return "Tape loaded: ";
    case MediaKind::Snapshot:
      return "Snapshot loaded: ";
    case MediaKind::Cartridge:
      return "Cartridge loaded: ";
  }
  return "";
}

std::vector<std::string>& recent_list(MediaKind kind) {
  switch (kind) {
    case MediaKind::Tape:
      return CPC.mru_tapes;
    case MediaKind::Snapshot:
      return CPC.mru_snaps;
    case MediaKind::Cartridge:
      return CPC.mru_carts;
    default:
      return CPC.mru_disks;
  }
}

}  // namespace

std::string media_error_text(int rc) {
  switch (rc) {
    case ERR_FILE_NOT_FOUND:
      return "the file is not there any more, or cannot be read";
    case ERR_FILE_BAD_ZIP:
    case ERR_FILE_EMPTY_ZIP:
    case ERR_FILE_UNZIP_FAILED:
      return "the ZIP is damaged or holds no file this slot takes";
    case ERR_FILE_UNSUPPORTED:
      return "this slot does not take that kind of file";
    case ERR_SNA_INVALID:
      return "not a valid snapshot";
    case ERR_SNA_SIZE:
      return "the snapshot needs more RAM than this CPC has "
             "(Machine > System)";
    case ERR_SNA_CPC_TYPE:
      return "the snapshot is from a CPC model that cannot be used here";
    case ERR_DSK_INVALID:
      return "not a valid disk image";
    case ERR_DSK_SIDES:
      return "the disk image has more sides than a drive can read";
    case ERR_DSK_SECTORS:
      return "the disk image has more sectors on a track than supported";
    case ERR_TAP_INVALID:
      return "not a valid tape image";
    case ERR_TAP_UNSUPPORTED:
      return "the tape image uses a block type that is not supported";
    case ERR_TAP_BAD_VOC:
      return "the VOC recording cannot be read as a tape";
    case ERR_CPR_INVALID:
      return "not a valid cartridge image";
    case ERR_Z80_NOT_IDLE:
      return "the CPC did not stop in time; nothing was changed";
    default:
      return "error " + std::to_string(rc);
  }
}

std::string media_next_step(MediaKind kind, bool disc_rom) {
  switch (kind) {
    case MediaKind::DiskA:
      return "Type CAT to list the disk, then RUN\"name";
    case MediaKind::Tape:
      return disc_rom ? "Type |TAPE, then RUN\", and press Play (F4)"
                      : "Type RUN\" and press Play (F4)";
    default:
      return "";
  }
}

std::optional<MediaKind> media_kind_of(const std::string& path) {
  std::string ext = lower_extension(path);
  if (ext == ".zip") {
    zip::t_zip_info archive;
    archive.filename = path;
    archive.extensions = zip::kAllSupportedZipMediaExtensions;
    if (zip::dir(&archive) != 0 || archive.filesOffsets.empty()) return {};
    ext = lower_extension(archive.filesOffsets.front().first);
  }
  if (extension_in_dotted_list(drive_extensions(DRIVE::DSK_A), ext))
    return MediaKind::DiskA;
  if (extension_in_dotted_list(drive_extensions(DRIVE::TAPE), ext))
    return MediaKind::Tape;
  if (extension_in_dotted_list(drive_extensions(DRIVE::SNAPSHOT), ext))
    return MediaKind::Snapshot;
  if (extension_in_dotted_list(drive_extensions(DRIVE::CARTRIDGE), ext))
    return MediaKind::Cartridge;
  return {};
}

MediaOpenResult media_open(MediaKind kind, const std::string& path) {
  std::string const name = std::filesystem::path(path).filename().string();
  int const rc = load(kind, path);
  if (rc != 0) {
    return {false, "Could not load " + name + ": " + media_error_text(rc)};
  }
  koncpc_mru_push(recent_list(kind), path);
  std::string message = loaded_label(kind) + name;
  std::string const next = media_next_step(kind, CPC.model > 0);
  if (!next.empty()) message += "\n" + next;
  return {true, std::move(message)};
}
