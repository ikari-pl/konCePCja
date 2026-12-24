/* disc_save.cpp — see disc_save.h. */
#include "disc_save.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <ios>
#include <iterator>
#include <memory>
#include <system_error>

#include "flux_ingest.h"
#include "flux_save.h"
#include "hw/fdc.h"
#include "hw/flux.h"
#include "hw_views.h"
#include "slotshandler.h"
#include "startup_manifest.h"  // startup_manifest_self_pid: the temp name

namespace fs = std::filesystem;

namespace {

std::vector<uint8_t> read_file(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

bool write_file(const std::string& path, const std::vector<uint8_t>& bytes) {
  std::string err;
  return flux_write_file(bytes, path, err);
}

// Writes over a file without truncating it first. Only when it does not have
// to grow: that needs no new space, so a full disk cannot stop it half way.
bool overwrite_in_place(const std::string& path,
                        const std::vector<uint8_t>& bytes) {
  std::error_code ec;
  const std::uintmax_t size = fs::file_size(path, ec);
  if (ec || bytes.size() > size) return false;
  FILE* f = fopen(path.c_str(), "r+b");
  if (f == nullptr) return false;
  const bool wrote = fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
  if (fclose(f) != 0 || !wrote) return false;
  if (bytes.size() < size) fs::resize_file(path, bytes.size(), ec);
  return !ec;
}

// Writes `path` whole or not at all: a temp file beside it, renamed over it.
// Where the folder takes no new file the bytes go over the old ones. When it
// did and the write failed (a full disk) the old file is worth more than a
// gamble, except on the `last_chance`.
bool replace_file(const std::string& path, const std::vector<uint8_t>& bytes,
                  bool last_chance = false) {
  std::error_code ec;
  std::string target = path;
  const bool exists = fs::exists(path, ec);
  if (exists) {
    // A rename would replace a read-only file: ask the file, not its folder.
    FILE* f = fopen(path.c_str(), "r+b");
    if (f == nullptr) return false;
    fclose(f);
    const fs::path real = fs::canonical(path, ec);  // keep a symlink a symlink
    if (!ec) target = real.string();
  }
  const std::string tmp =
      target + "." + std::to_string(startup_manifest_self_pid()) + ".tmp";
  if (write_file(tmp, bytes)) {
    if (exists) fs::permissions(tmp, fs::status(target, ec).permissions(), ec);
    fs::rename(tmp, target, ec);
    if (!ec) return true;
  }
  const bool folder_took_it = fs::remove(tmp, ec);
  return exists && (last_chance || !folder_took_it) &&
         overwrite_in_place(target, bytes);
}

// The first free name of STEM.ext, STEM-2.ext, STEM-3.ext ... in `dir`: a
// file already there is somebody's disc. Empty: none is free.
std::string free_name(const fs::path& dir, const std::string& stem,
                      const std::string& ext) {
  constexpr int kMaxNames = 999;
  for (int n = 1; n <= kMaxNames; ++n) {
    std::string name = stem;
    if (n > 1) name.append("-").append(std::to_string(n));
    const fs::path candidate = dir / name.append(ext);
    std::error_code ec;
    if (!fs::exists(fs::symlink_status(candidate, ec)))
      return candidate.string();
  }
  return {};
}

// The name, without extension, a disc is saved under when not in its file.
std::string stem_of(const DiscToSave& disc) {
  // The entry's own name only: an archive's directories (with either
  // separator) and any ".." in them say nothing about where to write.
  const size_t slash = disc.entry.find_last_of("/\\");
  std::string stem =
      fs::path(slash == std::string::npos ? disc.entry
                                          : disc.entry.substr(slash + 1))
          .stem()
          .string();
  if (stem.empty() || stem == "." || stem == "..")
    stem = fs::path(disc.path).stem().string();
  if (stem.empty()) stem = disc.unit == 0 ? "disk-a" : "disk-b";
  return stem;
}

std::string save_under_free_name(const DiscToSave& disc, const fs::path& dir) {
  const std::string name = free_name(dir, stem_of(disc), disc.ext);
  return !name.empty() && replace_file(name, disc.bytes) ? name : std::string{};
}

// The sectors a drive would read, side 0 and 1, in the order they pass the
// head. Gaps and filler bytes are free to differ.
bool same_sectors(const t_drive& a, const t_drive& b) {
  static const t_track kUnformatted{};
  const unsigned tracks = std::max(a.tracks, b.tracks);
  for (unsigned t = 0; t < tracks; ++t) {
    for (unsigned side = 0; side < DSK_SIDEMAX; ++side) {
      const t_track& ta = t < a.tracks ? a.track[t][side] : kUnformatted;
      const t_track& tb = t < b.tracks ? b.track[t][side] : kUnformatted;
      if (ta.sectors != tb.sectors || ta.size != tb.size) return false;
      if (ta.size != 0 && std::memcmp(ta.data, tb.data, ta.size) != 0)
        return false;
      for (unsigned s = 0; s < ta.sectors; ++s) {
        if (std::memcmp(ta.sector[s].CHRN, tb.sector[s].CHRN, 4) != 0 ||
            std::memcmp(ta.sector[s].flags, tb.sector[s].flags, 2) != 0 ||
            ta.sector[s].getTotalSize() != tb.sector[s].getTotalSize())
          return false;
      }
    }
  }
  return true;
}

// Whether a flux file, loaded again, gives the sectors of `dsk`.
bool reads_back_as(const std::vector<uint8_t>& flux_file,
                   const std::string& ext, const uint8_t* dsk, size_t dsk_len) {
  const std::vector<uint8_t> scp =
      flux::to_scp(flux_file.data(), flux_file.size(), ext);
  if (scp.empty()) return false;
  // The room Machine::insert_flux() gives the same conversion.
  constexpr size_t kDskCap = 0x100 + (DSK_TRACKMAX * (0x100 + DSK_BPTMAX));
  std::vector<uint8_t> back(kDskCap);
  const long back_len = flux_scp_to_dsk(scp.data(), scp.size(), back.data(),
                                        back.size(), nullptr);
  if (back_len <= 0) return false;
  auto want = std::make_unique<t_drive>();
  auto got = std::make_unique<t_drive>();
  const bool same = dsk_load_bytes(dsk, dsk_len, want.get()) == 0 &&
                    dsk_load_bytes(back.data(), static_cast<size_t>(back_len),
                                   got.get()) == 0 &&
                    same_sectors(*want, *got);
  dsk_eject_host(want.get());
  dsk_eject_host(got.get());
  return same;
}

// Whether the encoders can write this file again without dropping a part of
// it. They write side 0 only, on 25 ns ticks, and a rewritten track has one
// fixed revolution, so a two-sided or re-timed dump stays as it is, and so
// does a multi-revolution capture with every track rewritten.
bool flux_file_can_be_rewritten(const std::vector<uint8_t>& file,
                                const std::string& ext, bool every_track) {
  constexpr size_t kScpTable = 0x10;
  constexpr size_t kScpSlots = 168;
  switch (flux::sniff(file.data(), file.size(), ext)) {
    case flux::Container::Hfe:
      return ext == ".hfe" && file.size() > 0x0A && file[0x0A] == 1;
    case flux::Container::Scp:
      break;
    default:
      return false;
  }
  if (ext != ".scp" || file.size() < kScpTable + (4 * kScpSlots)) return false;
  if (file[0x0B] != 0) return false;
  if (every_track && file[0x05] > 1) return false;
  if (file[0x0A] == 1) return true;  // side 0 only, whatever the slots
  static const uint8_t kAbsent[4] = {};
  for (size_t slot = 1; slot < kScpSlots; slot += 2) {
    if (std::memcmp(&file[kScpTable + (4 * slot)], kAbsent, 4) != 0)
      return false;
  }
  return true;
}

std::string lower_extension(const std::string& name) {
  std::string ext = fs::path(name).extension().string();
  for (char& c : ext)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return ext;
}

}  // namespace

DiscFileStamp disc_file_stamp(const std::string& path) {
  DiscFileStamp stamp;
  if (path.empty()) return stamp;
  std::error_code ec;
  stamp.size = fs::file_size(path, ec);
  if (ec) return {};
  stamp.mtime = fs::last_write_time(path, ec);
  if (ec) return {};
  stamp.exists = true;
  return stamp;
}

bool disc_same_file(const std::string& a, const std::string& b) {
  if (a.empty() || b.empty()) return false;
  std::error_code ec;
  return a == b || (fs::equivalent(a, b, ec) && !ec);
}

bool disc_flux_image(const Device* fdc, DiscToSave& disc) {
  size_t dsk_len = 0;
  const uint8_t* dsk = fdc_media_image_unit(fdc, 0, dsk_len);
  if (dsk == nullptr || dsk_len == 0) return false;
  const std::string ext =
      lower_extension(disc.entry.empty() ? disc.path : disc.entry);
  disc.ext = ext == ".hfe" ? ".hfe" : ".scp";
  std::string err;
  disc.bytes = flux_save_bytes_dev(
      fdc, 0, ext == ".hfe" ? SaveFormat::Hfe : SaveFormat::Scp, err);
  if (disc.bytes.empty() ||
      !reads_back_as(disc.bytes, disc.ext, dsk, dsk_len)) {
    disc.bytes.assign(dsk, dsk + dsk_len);
    disc.ext = ".dsk";
    disc.fits_its_file = false;
    return true;
  }
  int tracks = 0;
  const bool* written = fdc_media_track_dirty(fdc, tracks);
  const bool every_track =
      written != nullptr &&
      std::all_of(written, written + tracks, [](bool w) { return w; });
  disc.fits_its_file =
      disc.entry.empty() && !disc.path.empty() &&
      flux_file_can_be_rewritten(read_file(disc.path), ext, every_track);
  return true;
}

std::string disc_save(const DiscToSave& disc,
                      const std::function<std::string()>& rescue_dir,
                      bool last_chance) {
  if (disc.bytes.empty()) return {};
  if (disc.fits_its_file) {
    const DiscFileStamp now = disc_file_stamp(disc.path);
    // Another program (or New Disk) put something else under this name since
    // the disc was read: that is not this disc's old state to overwrite.
    const bool replaced = now.exists && now != disc.stamp;
    if (!replaced && replace_file(disc.path, disc.bytes, last_chance))
      return disc.path;
    if (replaced && read_file(disc.path) == disc.bytes) return disc.path;
  }
  std::string saved;
  if (!disc.path.empty())
    saved = save_under_free_name(disc, fs::path(disc.path).parent_path());
  if (!saved.empty()) return saved;
  const std::string dir = rescue_dir();
  return dir.empty() ? std::string{} : save_under_free_name(disc, dir);
}
