#include "silicon_disc.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "disc_save.h"  // disc_read_file, disc_replace_file
#include "log.h"

SiliconDisc g_silicon_disc;

namespace {
constexpr size_t kHeader = 8;  // of a Silicon Disc file
constexpr uint8_t kVersion = 1;
}  // namespace

void silicon_disc_init(SiliconDisc& sd) {
  if (sd.data) return;                         // already allocated
  sd.data = new uint8_t[SILICON_DISC_SIZE]();  // value-initialized (zero)
}

void silicon_disc_free(SiliconDisc& sd) {
  delete[] sd.data;
  sd.data = nullptr;
  sd.enabled = false;
}

void silicon_disc_clear(SiliconDisc& sd) {
  if (sd.data) {
    memset(sd.data, 0, SILICON_DISC_SIZE);
  }
}

bool silicon_disc_save(const SiliconDisc& sd, const std::string& path) {
  if (!sd.data) return false;
  // Header: "KSDX" + version byte + 3 reserved bytes
  std::vector<uint8_t> file = {'K', 'S', 'D', 'X', kVersion, 0, 0, 0};
  file.insert(file.end(), sd.data, sd.data + SILICON_DISC_SIZE);
  return disc_replace_file(path, file);
}

bool silicon_disc_load(SiliconDisc& sd, const std::string& path) {
  if (!sd.data) silicon_disc_init(sd);
  std::vector<uint8_t> file;
  if (!disc_read_file(path, file)) return false;
  if (file.size() < kHeader + SILICON_DISC_SIZE ||
      memcmp(file.data(), "KSDX", 4) != 0 || file[4] != kVersion)
    return false;
  memcpy(sd.data, file.data() + kHeader, SILICON_DISC_SIZE);
  return true;
}

namespace {
struct KeptDisc {
  std::string path;            // "": the contents go with the process
  std::string original;        // read here if the first copy failed
  bool restored = false;       // the file was looked at
  std::vector<uint8_t> saved;  // what it has; empty: blank, or no file
};
KeptDisc g_kept;
}  // namespace

void silicon_disc_keep_in(const std::string& path) {
  g_kept = {path, {}, false, {}};
}

bool silicon_disc_adopt(const std::vector<std::filesystem::path>& places,
                        const std::string& name,
                        const std::filesystem::path& kept) {
  namespace fs = std::filesystem;
  std::error_code ec;
  silicon_disc_keep_in(kept.string());
  if (fs::exists(kept, ec) || ec) return false;
  for (const fs::path& place : places) {
    if (place.empty()) continue;
    const auto status = fs::status(place / name, ec);
    if (status.type() == fs::file_type::not_found) continue;
    if (ec || !fs::is_regular_file(status)) {
      LOG_ERROR("Silicon Disc: cannot inspect "
                << (place / name).string() << "; changes will not be saved");
      silicon_disc_keep_in("");
      return false;
    }
    const std::string from = (place / name).string();
    // Written as a new file: a read-only original gives a writable copy.
    std::vector<uint8_t> bytes;
    if (disc_read_file(from, bytes) && disc_replace_file(kept.string(), bytes))
      return true;
    // Restore from the original and retry at the next store. Never let a
    // blank image take precedence over a disc we could not copy.
    g_kept.original = from;
    LOG_ERROR("Silicon Disc: cannot copy " << from << " to " << kept.string());
    return false;
  }
  return false;
}

void silicon_disc_restore(SiliconDisc& sd) {
  if (g_kept.path.empty() || g_kept.restored || !sd.data) return;
  g_kept.restored = true;
  std::error_code ec;
  const auto& from = g_kept.original.empty() ? g_kept.path : g_kept.original;
  if (g_kept.original.empty() && std::filesystem::status(from, ec).type() ==
                                     std::filesystem::file_type::not_found)
    return;
  if (!silicon_disc_load(sd, from)) {
    LOG_ERROR("Silicon Disc: cannot read "
              << from << "; the disc starts blank and is not saved");
    g_kept.path.clear();
    return;
  }
  g_kept.saved.assign(sd.data, sd.data + SILICON_DISC_SIZE);
  LOG_INFO("Silicon Disc: contents loaded from " << from);
}

void silicon_disc_store(const SiliconDisc& sd) {
  if (g_kept.path.empty() || !sd.data) return;
  const uint8_t* const begin = sd.data;
  const uint8_t* const end = begin + SILICON_DISC_SIZE;
  const bool same =
      g_kept.saved.empty()
          ? std::all_of(begin, end, [](uint8_t v) { return v == 0; })
          : std::equal(begin, end, g_kept.saved.begin());
  if (!g_kept.original.empty()) {
    if (!g_kept.restored) return;
  } else if (same) {
    return;
  }
  if (!silicon_disc_save(sd, g_kept.path)) {
    LOG_ERROR("Silicon Disc: cannot write " << g_kept.path);
    return;
  }
  g_kept.original.clear();
  g_kept.saved.assign(begin, end);
  LOG_INFO("Silicon Disc: contents saved to " << g_kept.path);
}
