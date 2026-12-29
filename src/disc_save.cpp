/* disc_save.cpp — see disc_save.h. */
#include "disc_save.h"

#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <system_error>

#include "flux_ingest.h"
#include "flux_save.h"
#include "hw/fdc.h"
#include "hw/flux.h"
#include "hw_views.h"
#include "scp_write.h"         // scp_track_has_flux
#include "startup_manifest.h"  // startup_manifest_self_pid: the temp name

namespace fs = std::filesystem;

namespace {

constexpr size_t kScpTable = 0x10;  // an SCP file's track offsets
constexpr size_t kScpSlots = 168;

bool write_file(const std::string& path, const std::vector<uint8_t>& bytes) {
  FILE* f = fopen(path.c_str(), "wb");
  if (f == nullptr) return false;
  const bool wrote = fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
  return fclose(f) == 0 && wrote;
}

// Writes over a file without truncating it first. What it has to grow by is
// written first: that is the part a full disk can stop, and cutting it off
// again leaves the old contents.
bool overwrite_in_place(const std::string& path,
                        const std::vector<uint8_t>& bytes) {
  std::error_code ec;
  const std::uintmax_t size = fs::file_size(path, ec);
  if (ec) return false;
  if (bytes.size() > size) {
    const auto old_size = static_cast<size_t>(size);
    const size_t more = bytes.size() - old_size;
    FILE* f = fopen(path.c_str(), "ab");
    if (f == nullptr) return false;
    const bool wrote = fwrite(bytes.data() + old_size, 1, more, f) == more;
    if (fclose(f) != 0 || !wrote) {
      fs::resize_file(path, size, ec);
      return false;
    }
  }
  FILE* f = fopen(path.c_str(), "r+b");
  if (f == nullptr) return false;
  const bool wrote = fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
  if (fclose(f) != 0 || !wrote) return false;
  if (bytes.size() < size) fs::resize_file(path, bytes.size(), ec);
  return !ec;
}

// Unused by any other write, of this process or another.
std::string temp_name_for(const std::string& target) {
  static std::atomic<unsigned> count{0};
  return target + "." + std::to_string(startup_manifest_self_pid()) + "-" +
         std::to_string(count.fetch_add(1)) + ".tmp";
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
  return !name.empty() && disc_replace_file(name, disc.bytes) ? name
                                                              : std::string{};
}

// One side of one track of a DSK image, pointing into it.
struct DskTrack {
  struct Sector {
    const uint8_t* info;  // C, H, R, N, ST1, ST2
    const uint8_t* data;
    size_t size;
  };
  std::vector<Sector> sectors;
};

// The tracks of a DSK image (cylinder * sides + side), by the rules the FDC
// attaches it with. Empty: no such image. Read here and not with
// dsk_load_bytes(), which goes through a temporary file: a full disk is when
// a disc most needs saving.
std::vector<DskTrack> dsk_tracks(const uint8_t* dsk, size_t len) {
  constexpr size_t kHeader = 0x100;  // the disc's and each track's
  constexpr size_t kInfo = 0x18;     // of a track: 8 bytes a sector
  if (dsk == nullptr || len < kHeader) return {};
  const bool extended = std::memcmp(dsk, "EXTENDED", 8) == 0;
  const size_t count = static_cast<size_t>(dsk[0x30]) * dsk[0x31];
  if (0x34 + count > kHeader) return {};
  std::vector<DskTrack> tracks(count);
  size_t at = kHeader;
  for (size_t t = 0; t < count; ++t) {
    const size_t block = extended ? static_cast<size_t>(dsk[0x34 + t]) << 8
                                  : dsk[0x32] | (dsk[0x33] << 8);
    if (block == 0) continue;  // unformatted
    if (at + kHeader > len) return {};
    const uint8_t* head = dsk + at;
    if (kInfo + (8 * static_cast<size_t>(head[0x15])) > kHeader) return {};
    size_t data = at + kHeader;
    for (size_t s = 0; s < head[0x15]; ++s) {
      const uint8_t* info = head + kInfo + (8 * s);
      const size_t size = extended ? info[6] | (info[7] << 8)
                                   : size_t{0x80} << (head[0x14] & 7);
      if (data + size > len) return {};
      tracks[t].sectors.push_back({info, dsk + data, size});
      data += size;
    }
    at += block;
  }
  return tracks;
}

// Whether a drive would read the same sectors from both, in the order they
// pass the head. Gaps and filler bytes are free to differ.
bool same_sectors(std::vector<DskTrack> a, std::vector<DskTrack> b) {
  if (a.empty() || b.empty()) return false;
  const size_t count = std::max(a.size(), b.size());
  a.resize(count);  // a track that is not there has no sectors
  b.resize(count);
  const auto same = [](const DskTrack::Sector& x, const DskTrack::Sector& y) {
    return x.size == y.size && std::memcmp(x.info, y.info, 6) == 0 &&
           std::memcmp(x.data, y.data, x.size) == 0;
  };
  for (size_t t = 0; t < count; ++t) {
    if (!std::equal(a[t].sectors.begin(), a[t].sectors.end(),
                    b[t].sectors.begin(), b[t].sectors.end(), same))
      return false;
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
  // Both have one side: flux is side 0 only.
  return same_sectors(dsk_tracks(dsk, dsk_len),
                      dsk_tracks(back.data(), static_cast<size_t>(back_len)));
}

// Whether the encoders can write this file again without dropping a part of
// it. They write side 0 only, on 25 ns ticks, and a rewritten track has one
// fixed revolution, so a two-sided or re-timed dump stays as it is, and so
// does a multi-revolution capture with every track rewritten.
bool flux_file_can_be_rewritten(const std::vector<uint8_t>& file,
                                const std::string& ext, bool every_track) {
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

// Whether a track that counts as written held flux in the dump but has no
// sectors: it is encoded from its sectors, so it would come out empty.
bool loses_a_track(const Device* fdc, uint8_t unit, const uint8_t* dsk,
                   size_t dsk_len) {
  int tracks = 0;
  const bool* written = fdc_media_track_dirty(fdc, tracks, unit);
  size_t scp_len = 0;
  const uint8_t* scp = fdc_media_flux_scp(fdc, scp_len, unit);
  if (written == nullptr || scp == nullptr) return false;
  const std::vector<DskTrack> image = dsk_tracks(dsk, dsk_len);
  for (int t = 0; t < tracks; ++t) {
    const auto cyl = static_cast<size_t>(t);
    const bool empty = cyl >= image.size() || image[cyl].sectors.empty();
    if (written[t] && empty && scp_track_has_flux(scp, scp_len, t)) return true;
  }
  return false;
}

std::string lower_extension(const std::string& name) {
  std::string ext = fs::path(name).extension().string();
  for (char& c : ext)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return ext;
}

}  // namespace

bool disc_read_file(const std::string& path, std::vector<uint8_t>& bytes) {
  bytes.clear();
  FILE* f = fopen(path.c_str(), "rb");
  if (f == nullptr) return false;
  std::vector<uint8_t> chunk(size_t{64} * 1024);
  size_t got = 0;
  while ((got = fread(chunk.data(), 1, chunk.size(), f)) > 0)
    bytes.insert(bytes.end(), chunk.data(), chunk.data() + got);
  const bool ok = ferror(f) == 0;
  fclose(f);
  return ok;
}

bool disc_replace_file(const std::string& path,
                       const std::vector<uint8_t>& bytes, bool last_chance) {
  std::error_code ec;
  std::string target = path;
  const fs::file_status there = fs::status(path, ec);
  const bool exists = fs::exists(there);
  if (exists) {
    // A device or a pipe holds nothing to keep, and must not be replaced.
    if (!fs::is_regular_file(there))
      return !fs::is_directory(there) && write_file(path, bytes);
    // A rename would replace a read-only file: ask the file, not its folder.
    FILE* f = fopen(path.c_str(), "r+b");
    if (f == nullptr) return false;
    fclose(f);
    const fs::path real = fs::canonical(path, ec);  // keep a symlink a symlink
    if (!ec) target = real.string();
  }
  const std::string tmp = temp_name_for(target);
  const bool whole = write_file(tmp, bytes);
  if (whole) {
    if (exists) fs::permissions(tmp, there.permissions(), ec);
    fs::rename(tmp, target, ec);
    if (!ec) return true;
  }
  const bool folder_took_it = fs::remove(tmp, ec);
  // Whole but not renamed (a file mounted on its own, or open elsewhere):
  // there was room for it.
  return exists && (last_chance || whole || !folder_took_it) &&
         overwrite_in_place(target, bytes);
}

DiscFileStamp disc_file_stamp(const std::string& path) {
  DiscFileStamp stamp;
  if (path.empty()) return stamp;
  std::error_code ec;
  if (fs::status(path, ec).type() == fs::file_type::not_found) return stamp;
  // Anything else is a file, even one that cannot be looked at now: it stays
  // unreadable, which matches nothing.
  stamp.exists = true;
  stamp.size = fs::file_size(path, ec);
  if (ec) return stamp;
  stamp.mtime = fs::last_write_time(path, ec);
  if (ec) return stamp;
  std::vector<uint8_t> bytes;
  stamp.readable = disc_read_file(path, bytes) && bytes.size() == stamp.size;
  stamp.crc = static_cast<std::uint32_t>(
      crc32(0L, bytes.data(), static_cast<uInt>(bytes.size())));
  return stamp;
}

bool disc_same_file(const std::string& a, const std::string& b) {
  if (a.empty() || b.empty()) return false;
  std::error_code ec;
  return a == b || (fs::equivalent(a, b, ec) && !ec);
}

bool disc_flux_image(const Device* fdc, DiscToSave& disc) {
  size_t dsk_len = 0;
  const uint8_t* dsk = fdc_media_image_unit(fdc, disc.unit, dsk_len);
  if (dsk == nullptr || dsk_len == 0) return false;
  const std::string ext =
      lower_extension(disc.entry.empty() ? disc.path : disc.entry);
  disc.ext = ext == ".hfe" ? ".hfe" : ".scp";
  std::string err;
  disc.bytes = flux_save_bytes_dev(
      fdc, disc.unit, ext == ".hfe" ? SaveFormat::Hfe : SaveFormat::Scp, err);
  if (disc.bytes.empty() ||
      !reads_back_as(disc.bytes, disc.ext, dsk, dsk_len)) {
    disc.bytes.assign(dsk, dsk + dsk_len);
    disc.ext = ".dsk";
    disc.fits_its_file = false;
    return true;
  }
  int tracks = 0;
  const bool* written = fdc_media_track_dirty(fdc, tracks, disc.unit);
  const bool every_track =
      written != nullptr &&
      std::all_of(written, written + tracks, [](bool w) { return w; });
  std::vector<uint8_t> old;
  disc.fits_its_file = disc.entry.empty() && !disc.path.empty() &&
                       disc_read_file(disc.path, old) &&
                       flux_file_can_be_rewritten(old, ext, every_track) &&
                       !loses_a_track(fdc, disc.unit, dsk, dsk_len);
  return true;
}

bool disc_save_to_its_file(const DiscToSave& disc, bool last_chance) {
  if (!disc.fits_its_file) return false;
  const DiscFileStamp now = disc_file_stamp(disc.path);
  // Another program (or New Disk) put something else under this name since
  // the disc was read: that is not this disc's old state to overwrite.
  if (!now.exists || now == disc.stamp)
    return disc_replace_file(disc.path, disc.bytes, last_chance);
  std::vector<uint8_t> there;
  return disc_read_file(disc.path, there) && there == disc.bytes;
}

std::string disc_save(const DiscToSave& disc,
                      const std::function<std::string()>& rescue_dir,
                      bool last_chance) {
  if (disc.bytes.empty()) return {};
  if (disc_save_to_its_file(disc, last_chance)) return disc.path;
  std::string saved;
  if (!disc.path.empty())
    saved = save_under_free_name(disc, fs::path(disc.path).parent_path());
  if (!saved.empty()) return saved;
  const std::string dir = rescue_dir();
  return dir.empty() ? std::string{} : save_under_free_name(disc, dir);
}
