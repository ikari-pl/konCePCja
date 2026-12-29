#pragma once

#include <cstdint>
#include <optional>
#include <string>

// Opening a media file on the user's behalf: what the file dialogs, Open
// Recent and drag and drop share, so that all three hold the machine for the
// load, give the same reasons and keep the same Recent lists.

enum class MediaKind : std::uint8_t { DiskA, DiskB, Tape, Snapshot, Cartridge };

struct MediaOpenResult {
  bool ok = false;
  std::string message;  // for a toast: what was loaded, or why it was not
};

// Why a load ended in `rc` (an ERR_* code), as a sentence for the user.
std::string media_error_text(int rc);

// What to type next for a medium that does not start on its own; empty for
// one that does. `disc_rom` is false on a CPC 464, whose RUN" reads tape
// without being told to.
std::string media_next_step(MediaKind kind, bool disc_rom);

// Which slot takes this file, by its extension; for a .zip, by that of the
// first file in it the emulator knows. Empty when no slot does.
std::optional<MediaKind> media_kind_of(const std::string& path);

// Loads `path`, on the main thread. The machine is held still for it; a file
// that loads goes on its Recent list, one that is refused changes nothing.
MediaOpenResult media_open(MediaKind kind, const std::string& path);
