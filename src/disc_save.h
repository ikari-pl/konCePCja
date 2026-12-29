/* disc_save.h — where a disc's unsaved writes go, and how they get there.
 *
 * The bridge (subcycle_bridge.cpp) decides when a disc is saved; this decides
 * what is written and to which file. The rules:
 *   - A disc goes back to the file it came from when that file can hold it
 *     and still is what the disc was read from.
 *   - Otherwise (an archive, a read-only file, a file replaced meanwhile, a
 *     flux dump that would lose something) that file is left alone and the
 *     disc gets a free name beside it, or in the rescue folder.
 * No UI and no machine locks here: callers hold the machine still. */
#ifndef KONCPC_DISC_SAVE_H
#define KONCPC_DISC_SAVE_H

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

struct Device;  // hw/device.h: the live FDC handle

// What a file looked like when a disc was read from it or written to it.
struct DiscFileStamp {
  bool exists = false;
  std::uintmax_t size = 0;
  std::filesystem::file_time_type mtime;
  bool readable = false;  // the contents could be read: `crc` is theirs
  std::uint32_t crc = 0;  // a file clock can be coarse

  // A file that cannot be read is never known to be the same one.
  bool operator==(const DiscFileStamp& other) const {
    if (!exists || !other.exists) return exists == other.exists;
    return readable && other.readable && size == other.size &&
           mtime == other.mtime && crc == other.crc;
  }
  bool operator!=(const DiscFileStamp& other) const {
    return !(*this == other);
  }
};

// `exists` is false only when there is certainly no such file.
DiscFileStamp disc_file_stamp(const std::string& path);

// Reads the whole file. False when it cannot be read to its end. Not with a
// std::ifstream: its iterators throw on a read error in libstdc++.
bool disc_read_file(const std::string& path, std::vector<uint8_t>& bytes);

// Writes `path` whole or leaves it as it was: a temp file beside it, renamed
// over it. A symlink stays one, a read-only file is refused. Where the folder
// takes no new file the bytes go over the old ones. When it did and the write
// failed (a full disk) the old file is worth more than a gamble, except on
// the `last_chance`.
bool disc_replace_file(const std::string& path,
                       const std::vector<uint8_t>& bytes,
                       bool last_chance = false);

// One disc on its way to a file.
struct DiscToSave {
  std::uint8_t unit = 0;       // the drive it is or was in (2, 3: IDE)
  std::string path;            // the file it was read from (may be empty)
  std::string entry;           // its entry, when that file is an archive
  DiscFileStamp stamp;         // that file as the disc knows it
  std::vector<uint8_t> bytes;  // the image to write
  std::string ext;             // of `bytes`: ".dsk", ".scp" or ".hfe"
  bool fits_its_file = false;  // `path` may be overwritten with `bytes`
};

// Fills bytes, ext and fits_its_file for the written flux disc in disc.unit,
// from `path` and `entry`: an HFE as HFE, any other container as SCP. When
// that encoding does not read back with the same sectors, the sectors as a
// DSK. False when the drive holds nothing to save.
bool disc_flux_image(const Device* fdc, DiscToSave& disc);

// Writes the disc by the rules above. `rescue_dir` names the folder of last
// resort (asked only when needed, may answer ""). Returns the file that holds
// the disc now, or "" when nothing could be written. `last_chance`: the disc
// is lost otherwise, so its file is written even where that may fail half way.
std::string disc_save(const DiscToSave& disc,
                      const std::function<std::string()>& rescue_dir,
                      bool last_chance = false);

// The first of those rules alone: true when the disc's own file holds it now.
bool disc_save_to_its_file(const DiscToSave& disc, bool last_chance = false);

// Whether the two names are the same existing file.
bool disc_same_file(const std::string& a, const std::string& b);

#endif  // KONCPC_DISC_SAVE_H
