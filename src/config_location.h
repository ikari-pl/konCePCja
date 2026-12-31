// Where the configuration is written, when that is not the file it was read
// from.
//
// A Mac installed from the DMG has no profile config, so it reads
// Contents/Resources/koncepcja.cfg inside the app bundle. Writing there
// breaks the bundle's code signature, and an update (Sparkle replaces the
// whole .app) throws the settings away. So a config read from the bundle is
// only a template: the first save copies it to the profile path and writes
// the copy, which outranks the bundle file on every later launch (see
// getConfigurationFilename()). The same goes for a file this user cannot
// write (/etc/koncepcja.cfg of the .deb), and a session that read no file at
// all (the AppImage) starts a new one there. Pure, so a unit test covers it
// (test/config_location_test.cpp).

#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

// The profile config: $XDG_CONFIG_HOME/koncepcja/koncepcja.cfg, or
// $HOME/.config/koncepcja/koncepcja.cfg without XDG_CONFIG_HOME (the first
// two entries of getConfigurationFilename()'s lookup list). Empty when
// neither variable is set or both are empty.
inline std::string config_profile_path(const char* xdg_config_home,
                                       const char* home) {
  if (xdg_config_home != nullptr && *xdg_config_home != '\0') {
    return std::string(xdg_config_home) + "/koncepcja/koncepcja.cfg";
  }
  if (home != nullptr && *home != '\0') {
    return std::string(home) + "/.config/koncepcja/koncepcja.cfg";
  }
  return {};
}

// The same on Windows: %APPDATA%\konCePCja\koncepcja.cfg. Empty without
// APPDATA.
inline std::string config_windows_profile_path(const char* appdata) {
  if (appdata == nullptr || *appdata == '\0') return {};
  return std::string(appdata) + "/konCePCja/koncepcja.cfg";
}

// Whether `path` is one of the places under XDG_CONFIG_HOME and HOME, which
// getConfigurationFilename() looks at before the Windows profile.
inline bool config_is_read_before_appdata(const std::string& path,
                                          const char* xdg_config_home,
                                          const char* home) {
  namespace fs = std::filesystem;
  const fs::path file = fs::path(path).lexically_normal();
  const auto is_in = [&file](const char* dir, const char* name) {
    return dir != nullptr && *dir != '\0' &&
           file == fs::path(std::string(dir) + name).lexically_normal();
  };
  return is_in(xdg_config_home, "/koncepcja/koncepcja.cfg") ||
         is_in(home, "/.config/koncepcja/koncepcja.cfg") ||
         is_in(xdg_config_home, "/koncepcja.cfg") ||
         is_in(home, "/.config/koncepcja.cfg") ||
         is_in(home, "/.koncepcja.cfg");
}

// Copies what lives beside a configuration (the window layout imgui.ini, the
// DevTools layouts) along when its place moves. A file that is there already
// stays; the originals are left where they are. The copies are the user's own:
// they do not stay read-only when the originals are.
inline void copy_config_sidecars(const std::filesystem::path& from,
                                 const std::filesystem::path& to) {
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto copy_one = [](const fs::path& src, const fs::path& dst) {
    std::error_code e;
    if (fs::copy_file(src, dst, fs::copy_options::skip_existing, e)) {
      fs::permissions(dst, fs::perms::owner_read | fs::perms::owner_write,
                      fs::perm_options::add, e);
    }
  };
  if (fs::exists(from / "imgui.ini", ec)) {
    copy_one(from / "imgui.ini", to / "imgui.ini");
  }
  if (!fs::is_directory(from / "layouts", ec)) return;
  fs::create_directories(to / "layouts", ec);
  for (fs::recursive_directory_iterator it(from / "layouts", ec), end;
       !ec && it != end; it.increment(ec)) {
    const fs::path dst = to / it->path().lexically_relative(from);
    std::error_code e;
    if (it->is_directory(e)) {
      fs::create_directories(dst, e);
    } else {
      copy_one(it->path(), dst);
    }
  }
}

// The file a save of `loaded` should write: `profile_path` when `loaded`
// lies directly in `bundle_resources_dir` (the running bundle's
// Contents/Resources; on Windows the program's folder, which an update
// unpacks over), `loaded` otherwise. Paths are compared after
// lexical normalisation ("MacOS/../Resources" is "Resources"), then on disk.
// An empty `bundle_resources_dir` or `profile_path` means there is no bundle
// or no profile, and `loaded` is kept.
inline std::string config_save_path(const std::string& loaded,
                                    const std::string& bundle_resources_dir,
                                    const std::string& profile_path) {
  if (loaded.empty() || bundle_resources_dir.empty() || profile_path.empty()) {
    return loaded;
  }
  namespace fs = std::filesystem;
  const fs::path dir = fs::path(loaded).lexically_normal().parent_path();
  fs::path bundle = fs::path(bundle_resources_dir).lexically_normal();
  // "Resources/" normalises to "Resources/" (an empty last element).
  if (!bundle.has_filename()) bundle = bundle.parent_path();
  // The same folder can be spelled two ways: in another letter case, or
  // through a link.
  std::error_code ec;
  return dir == bundle || fs::equivalent(dir, bundle, ec) ? profile_path
                                                          : loaded;
}

// The file a save of `loaded` (not named with -c) should write when that is
// not a template: `profile_path` when no configuration was read or when
// `cannot_write(loaded)`, `loaded` otherwise. A read-only profile stays the
// target, so the save reports the failure.
template <typename CannotWrite>
std::string config_writable_save_path(const std::string& loaded,
                                      const std::string& profile_path,
                                      CannotWrite&& cannot_write) {
  if (profile_path.empty()) return loaded;
  return loaded.empty() || cannot_write(loaded) ? profile_path : loaded;
}

// Whether a save nobody asked for (at exit, for the Recent lists) may move the
// settings of `loaded`, which cannot be written, to the profile: only when no
// configuration was read or it is the installed `system_file`. A read-only
// file in some working folder would otherwise become the profile, and with it
// the ROM folder it names, for every later start.
inline bool config_autosave_may_move(const std::string& loaded,
                                     const std::string& system_file) {
  return loaded.empty() ||
         std::filesystem::path(loaded) == std::filesystem::path(system_file);
}

// What to save for a ROM slot. An AppImage (`appdir`, its $APPDIR, is set) is
// mounted in another folder on every run, so a ROM picked from the folder it
// ships is saved by its name, which is read against that folder. That holds
// only while `rom_dir`, the ROM folder in use, is the shipped one.
inline std::string config_rom_slot_value(const std::string& rom,
                                         const std::string& rom_dir,
                                         const char* appdir) {
  namespace fs = std::filesystem;
  if (appdir == nullptr || *appdir == '\0') return rom;
  const fs::path path(rom);
  std::error_code ec;
  const fs::path mount = fs::weakly_canonical(appdir, ec);
  if (ec) return rom;
  const fs::path dir = fs::weakly_canonical(rom_dir, ec);
  if (ec) return rom;
  const fs::path below = dir.lexically_relative(mount);
  if (below.empty() || *below.begin() == "..") return rom;
  return path.is_absolute() && fs::equivalent(path.parent_path(), dir, ec)
             ? path.filename().string()
             : rom;
}

// ── Which config keys name a path, and of which kind ──────────────────────
//
// The app bundle is replaced whole by every update (Sparkle, or a drag from
// the DMG) and is code-signed: nothing may be written inside it. So the path
// keys split in two (koncepcja.cfg.tmpl stamps them with two placeholders):
//
//  kUserData  the program writes there, or it is where the user keeps their
//             own media: file.snap_path (Shift+F3 snapshots, the save-state
//             slots), file.sdump_dir (F3 screenshots), file.printer_file,
//             and the start folders of the disc/tape/cartridge dialogs
//             (file.dsk_path, tape_path, cart_path), where "Save as" lands.
//             The bundle never ships these. __USER_PATH__ in the template.
//  kShipped   read-only content the package ships: system.resources_path
//             and rom.rom_path. In a bundle they stay on ../Resources.
//             __SHARE_PATH__ in the template.
//  kOther     files the user names and the template leaves empty: the IDE
//             images, the M4 SD folder, the serial capture files.
enum class ConfigPathKind : uint8_t { kNotAPath, kUserData, kShipped, kOther };

inline ConfigPathKind config_path_kind(const std::string& section,
                                       const std::string& key) {
  if (section == "file") {
    if (key == "snap_path" || key == "sdump_dir" || key == "printer_file" ||
        key == "dsk_path" || key == "tape_path" || key == "cart_path") {
      return ConfigPathKind::kUserData;
    }
  } else if (section == "system" && key == "resources_path") {
    return ConfigPathKind::kShipped;
  } else if (section == "rom" && key == "rom_path") {
    return ConfigPathKind::kShipped;
  } else if (section == "peripheral") {
    if (key == "ide_master" || key == "ide_slave" || key == "m4_sd_path" ||
        key == "serial_input_file" || key == "serial_output_file") {
      return ConfigPathKind::kOther;
    }
  }
  return ConfigPathKind::kNotAPath;
}

inline bool config_key_is_path(const std::string& section,
                               const std::string& key) {
  return config_path_kind(section, key) != ConfigPathKind::kNotAPath;
}

// Where a macOS user's own files go: SDL_GetPrefPath("konCePCja",
// "konCePCja") on macOS, without its trailing '/'. Computed from $HOME so the
// UI-free build (no SDL) agrees. Empty without a home.
inline std::string macos_user_data_dir(const char* home) {
  if (home == nullptr || *home == '\0') return {};
  return std::string(home) + "/Library/Application Support/konCePCja/konCePCja";
}

// A value of "~" or "~/..." with the home directory in place of the "~"; any
// other value, or an empty `home`, as given. The bundle config names the
// user's folders this way, since no absolute path fits every user.
inline std::string config_expand_home(const std::string& value,
                                      const std::string& home) {
  if (home.empty() || value.empty() || value[0] != '~') return value;
  if (value.size() == 1) return home;
  if (value[1] != '/') return value;  // "~user/..." is not expanded
  return home + value.substr(1);
}

// The value a kUserData key should hold, given that this binary runs from a
// bundle whose Contents/Resources is `bundle_resources_dir`. A value inside
// the .app (relative values are read against the effective working
// directory, which stays at the launch directory for an external -c) moves to
// `user_dir`. Preserve the path below Resources or MacOS so nested
// settings still point into the same tree regardless of migration order.
// "./printer.dat" becomes "<user_dir>/printer.dat". Keep a trailing '/'.
// Other keys, values outside the bundle and an empty bundle or user
// directory leave the value as it is.
inline std::string config_relocate_out_of_bundle(
    const std::string& section, const std::string& key,
    const std::string& value, const std::string& bundle_resources_dir,
    const std::string& user_dir, const std::filesystem::path& cwd) {
  if (config_path_kind(section, key) != ConfigPathKind::kUserData) {
    return value;
  }
  if (value.empty() || bundle_resources_dir.empty() || user_dir.empty()) {
    return value;
  }
  namespace fs = std::filesystem;
  fs::path resources = fs::path(bundle_resources_dir).lexically_normal();
  if (!resources.has_filename()) resources = resources.parent_path();
  const fs::path contents = resources.parent_path();
  const fs::path app = contents.parent_path();
  fs::path p(value);
  if (p.is_relative()) {
    if (cwd.empty()) return value;
    p = cwd / p;
  }
  p = p.lexically_normal();
  if (!p.has_filename()) p = p.parent_path();
  const auto inside = [](const fs::path& path, const fs::path& dir) {
    const fs::path rel = path.lexically_relative(dir);
    return !rel.empty() && *rel.begin() != "..";
  };
  if (!inside(p, app)) return value;
  fs::path moved = fs::path(user_dir);
  const auto macos = contents / "MacOS";
  const auto& parent = inside(p, resources) ? resources : macos;
  if (inside(p, parent)) {
    const auto rel = p.lexically_relative(parent);
    if (rel != ".") moved /= rel;
  } else {
    moved /= p.filename();
  }
  std::string out = moved.generic_string();
  const char last = value.back();
  if ((last == '/' || last == '\\') && out.back() != '/') out += '/';
  return out;
}

// Inspect one component at a time, including on a later launch when
// the only record of the source may be in .pending-bundle-moves.
inline std::filesystem::file_status bundle_path_status(
    std::filesystem::path root, const std::filesystem::path& relative,
    std::error_code& ec) {
  namespace fs = std::filesystem;
  auto status = fs::symlink_status(root, ec);
  for (const auto& part : relative) {
    if (ec || fs::is_symlink(status) || !fs::exists(status)) break;
    root /= part;
    status = fs::symlink_status(root, ec);
  }
  return status;
}

// Only move custom entries below Resources or MacOS. A missing entry or
// shipped payload needs no move. An unsafe or unreadable path needs a retry.
enum class BundleSource : std::uint8_t { Skip, Move, Pending };

inline BundleSource bundle_user_source(const std::filesystem::path& source,
                                       const std::filesystem::path& resources) {
  namespace fs = std::filesystem;
  const auto contents = resources.parent_path();
  for (const auto& parent : {resources, contents / "MacOS"}) {
    const fs::path rel = source.lexically_relative(parent);
    if (rel.empty() || rel == "." || *rel.begin() == "..") continue;
    std::error_code ec;
    const auto status =
        bundle_path_status(contents, source.lexically_relative(contents), ec);
    if (ec == std::errc::no_such_file_or_directory) return BundleSource::Skip;
    if (ec || fs::is_symlink(status)) return BundleSource::Pending;
    if (!fs::exists(status)) return BundleSource::Skip;
    const fs::path top = parent / *rel.begin();
    // equivalent also catches a case or spelling alias on a Mac volume.
    for (const auto* name : {"resources", "rom", "docs", "layouts", "koncepcja",
                             "koncepcja.cfg", "koncepcja.icns", "LICENSE.md",
                             "NOTICE.md", "README.md", "imgui.ini"}) {
      if (top == parent / name || fs::equivalent(top, parent / name, ec))
        return BundleSource::Skip;
    }
    return BundleSource::Move;
  }
  return BundleSource::Skip;
}

// What the first launch of a fixed build moves out of the bundle: the
// folders and the printer file the kUserData keys pointed at in 6.10.0
// ("../Resources/<leaf>", and "./printer.dat" read in Contents/MacOS) to
// `user_dir`, and the ImGui sidecars (imgui.ini, layouts/) from beside the
// bundle config to `profile_dir`, beside the profile config that is read
// now. An empty `user_dir` or `profile_dir` drops its entries. Never list a
// folder the bundle ships (tools/runtime_files.txt: resources/, rom/);
// ConfigLocation.MigrationNeverTouchesShippedFiles holds that. Paths come
// back with '/' separators on every host (generic_string()).
inline std::vector<std::pair<std::string, std::string>> bundle_user_file_moves(
    const std::string& bundle_resources_dir, const std::string& user_dir,
    const std::string& profile_dir) {
  std::vector<std::pair<std::string, std::string>> moves;
  if (bundle_resources_dir.empty()) return moves;
  namespace fs = std::filesystem;
  fs::path resources = fs::path(bundle_resources_dir).lexically_normal();
  if (!resources.has_filename()) resources = resources.parent_path();
  if (!user_dir.empty()) {
    for (const char* leaf : {"snap", "screenshots", "disk", "tape", "cart"}) {
      moves.emplace_back((resources / leaf).generic_string(),
                         (fs::path(user_dir) / leaf).generic_string());
    }
    moves.emplace_back(
        (resources.parent_path() / "MacOS" / "printer.dat").generic_string(),
        (fs::path(user_dir) / "printer.dat").generic_string());
  }
  if (!profile_dir.empty()) {
    for (const char* leaf : {"imgui.ini", "layouts"}) {
      moves.emplace_back((resources / leaf).generic_string(),
                         (fs::path(profile_dir) / leaf).generic_string());
    }
  }
  return moves;
}

// What move_user_files() did, one line per file, for the log.
struct UserFileMoves {
  std::vector<std::string> moved;   // "<from> -> <to>"
  std::vector<std::string> kept;    // left in place: the destination exists
  std::vector<std::string> failed;  // "<path>: <error>"
};

// Only the live session uses a relocated path until all its files are
// safe. Keep the original INI key for a retry, and keep Sparkle from
// replacing the bundle while any migration (including sidecars) is pending.
class BundleMigration {
 public:
  void record(const UserFileMoves& report, const std::string& key = {},
              const std::filesystem::path& source = {}) {
    if (report.kept.empty() && report.failed.empty()) return;
    if (problem_.empty()) {
      problem_ =
          report.failed.empty() ? report.kept.front() : report.failed.front();
    }
    if (!key.empty()) retry_.insert(key);
    if (!source.empty()) sources_.insert(source);
  }

  // An earlier move may have left files in a parent folder after a
  // conflict. Keep all settings for that tree available for a retry.
  bool defer_if_pending(const std::filesystem::path& source,
                        const std::string& key) {
    for (const auto& pending : sources_) {
      const auto relative = source.lexically_relative(pending);
      if (!relative.empty() && *relative.begin() != "..") {
        retry_.insert(key);
        return true;
      }
    }
    return false;
  }

  // A later launch can use a different -c or omit an -O. Remember custom
  // sources outside the bundle, independently of any one config. Only check
  // for leftovers here: a saved name never authorizes moving a file.
  bool read_sources(const std::filesystem::path& contents,
                    const std::filesystem::path& user,
                    std::set<std::filesystem::path>& saved) {
    namespace fs = std::filesystem;
    if (contents.empty() || user.empty()) return true;
    const auto file = user / ".pending-bundle-moves";
    std::error_code ec;
    const auto status = fs::symlink_status(file, ec);
    if (ec && ec != std::errc::no_such_file_or_directory) {
      problem_ = file.string() + ": " + ec.message();
      return false;
    }
    if (fs::exists(status)) {
      std::ifstream in;
      if (fs::is_regular_file(status)) in.open(file, std::ios::binary);
      if (!in.is_open()) {
        problem_ = "Cannot read " + file.string();
        return false;
      }
      std::string name;
      while (std::getline(in, name, '\0')) {
        const auto relative = fs::path(name).lexically_normal();
        if (in.eof() || relative.empty() ||
            (*relative.begin() != "Resources" &&
             *relative.begin() != "MacOS")) {
          problem_ = "Invalid entry in " + file.string();
          return false;
        }
        saved.insert(contents / relative);
      }
      if (!in.eof()) {
        problem_ = "Cannot read " + file.string();
        return false;
      }
    }
    return true;
  }

  void check_sources(const std::filesystem::path& contents,
                     const std::filesystem::path& user) {
    namespace fs = std::filesystem;
    if (contents.empty() || user.empty()) return;
    std::set<fs::path> saved;
    if (!read_sources(contents, user, saved)) return;
    std::error_code ec;
    for (const auto& source : saved) {
      sources_.erase(source);
      const auto st =
          bundle_path_status(contents, source.lexically_relative(contents), ec);
      if (ec == std::errc::no_such_file_or_directory) continue;
      if (fs::is_directory(st) && fs::is_empty(source, ec) && !ec) continue;
      if (problem_.empty()) problem_ = source.string();
    }
    const auto file = user / ".pending-bundle-moves";
    if (sources_.empty()) return;
    fs::create_directories(user, ec);
    std::ofstream out(file, std::ios::binary | std::ios::app);
    for (const auto& source : sources_) {
      out << source.lexically_relative(contents).generic_string() << '\0';
    }
    out.close();
    if (!out)
      problem_ += " (cannot record for next launch in " + file.string() + ")";
  }

  bool pending() const { return !problem_.empty(); }
  const std::string& problem() const { return problem_; }
  bool retry(const std::string& key) const { return retry_.count(key) != 0; }

 private:
  std::set<std::string> retry_;
  std::set<std::filesystem::path> sources_;
  std::string problem_;
};

namespace bundle_detail {
inline void move_entry(const std::filesystem::path& src,
                       const std::filesystem::path& dst, UserFileMoves& out) {
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto fail = [&out](const fs::path& p, const std::error_code& e) {
    out.failed.push_back(p.string() + ": " + e.message());
  };
  const fs::file_status st = fs::symlink_status(src, ec);
  // Nothing there is the normal case (moved already, or never written); any
  // other error (no permission to look) is a failure worth reporting.
  if (ec) {
    if (ec != std::errc::no_such_file_or_directory) fail(src, ec);
    return;
  }
  if (!fs::exists(st)) return;
  if (fs::is_directory(st)) {
    const fs::file_status dst_st = fs::symlink_status(dst, ec);
    if (fs::exists(dst_st) && !fs::is_directory(dst_st)) {
      out.kept.push_back(src.string());
      return;
    }
    fs::create_directories(dst, ec);
    if (ec) {
      fail(dst, ec);
      return;
    }
    std::vector<fs::path> entries;
    for (fs::directory_iterator it(src, ec), end; !ec && it != end;
         it.increment(ec)) {
      entries.push_back(it->path());
    }
    if (ec) {
      fail(src, ec);
      return;
    }
    for (const fs::path& e : entries) {
      move_entry(e, dst / e.filename(), out);
    }
    if (fs::is_empty(src, ec) && !ec) {
      fs::remove(src, ec);
      if (ec) fail(src, ec);
    }
    return;
  }
  const fs::file_status dst_st = fs::symlink_status(dst, ec);
  if (fs::exists(dst_st)) {
    out.kept.push_back(src.string());
    return;
  }
  fs::create_directories(dst.parent_path(), ec);
  if (ec) {
    fail(dst.parent_path(), ec);
    return;
  }
  // Recheck each entry in case a link appeared after the tree scan.
  if (fs::is_symlink(st)) {
    out.failed.push_back(src.string() + ": move this symbolic link manually");
    return;
  }
  {
    // Only clean up a name we claimed ourselves. A stale-looking temporary
    // may be a user's file. The directory is on the destination volume so
    // linking the finished copy into place is atomic and never clobbers.
    fs::path staging;
    // Keep staging distinct even for a file called .koncepcja-move-0
    // on a case-insensitive volume.
    const std::string prefix = dst.filename().native().find('.') == 0
                                   ? "_koncepcja-move-"
                                   : ".koncepcja-move-";
    for (unsigned int attempt = 0; attempt < 100; ++attempt) {
      auto candidate = dst.parent_path() / (prefix + std::to_string(attempt));
      if (fs::create_directory(candidate, ec)) {
        staging = std::move(candidate);
        break;
      }
      if (ec && ec != std::errc::file_exists) break;
    }
    if (staging.empty()) {
      fail(dst, ec ? ec : std::make_error_code(std::errc::file_exists));
      return;
    }
    const auto tmp = staging / "copy";
    fs::copy_file(src, tmp, ec);
    if (!ec) fs::create_hard_link(tmp, dst, ec);
    std::error_code ignored;
    fs::remove(tmp, ignored);
    fs::remove(staging, ignored);
  }
  if (ec) {
    if (ec == std::errc::file_exists)
      out.kept.push_back(src.string());
    else
      fail(src, ec);
    return;
  }
  fs::remove(src, ec);
  if (ec) {
    fail(src, ec);
    return;
  }
  out.moved.push_back(src.string() + " -> " + dst.string());
}

}  // namespace bundle_detail

// Check each path component and the entire subtree without following
// symbolic links. A missing source needs no move.
inline void inspect_bundle_source(const std::filesystem::path& root,
                                  const std::filesystem::path& src,
                                  UserFileMoves& out) {
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto status =
      bundle_path_status(root, src.lexically_relative(root), ec);
  if (ec == std::errc::no_such_file_or_directory) return;
  if (ec || fs::is_symlink(status)) {
    out.failed.push_back(src.string() + ": linked or inaccessible path");
    return;
  }
  if (fs::is_directory(status)) {
    for (fs::recursive_directory_iterator it(src, ec), end; !ec && it != end;
         it.increment(ec)) {
      if (it->is_symlink(ec)) {
        out.failed.push_back(it->path().string() +
                             ": move this symbolic link manually");
        return;
      }
      if (ec) break;
    }
    if (ec) {
      out.failed.push_back(src.string() + ": " + ec.message());
      return;
    }
  }
}

// Moves `src` to `dst` by copying, then deleting the original. A file moves
// only when nothing is at `dst`; a folder merges into `dst` entry by entry,
// so a file already at the destination is never replaced (the original is
// left where it was and reported as kept), and a source folder left empty
// is removed. A missing `src` does nothing, so running it again is safe.
inline void move_user_files(const std::filesystem::path& src,
                            const std::filesystem::path& dst,
                            UserFileMoves& out) {
  const auto failures = out.failed.size();
  inspect_bundle_source(src.parent_path(), src, out);
  if (out.failed.size() == failures) bundle_detail::move_entry(src, dst, out);
}

struct BundleSettingMove {
  std::filesystem::path source;
  std::filesystem::path destination;
  std::string key;
};

// A link inside one setting can point into *any* other setting, including
// a legacy folder. Without following it we cannot tell which moves are safe.
// Check all sources before the first move, even those from a previous -c.
// Saved names only participate in the check, never in the move list.
inline std::vector<UserFileMoves> migrate_bundle_settings(
    std::vector<BundleSettingMove> settings,
    const std::filesystem::path& resources, const std::filesystem::path& user,
    BundleMigration& migration, const std::string& profile_dir = {}) {
  namespace fs = std::filesystem;
  if (resources.empty()) return {};
  const auto contents = resources.parent_path();
  std::set<fs::path> sources;
  UserFileMoves inspection;
  if (!migration.read_sources(contents, user, sources)) {
    inspection.failed.push_back(migration.problem());
  }
  settings.erase(std::remove_if(settings.begin(), settings.end(),
                                [&](const BundleSettingMove& setting) {
                                  return bundle_user_source(setting.source,
                                                            resources) ==
                                         BundleSource::Skip;
                                }),
                 settings.end());
  // Legacy entries have no INI key. They include the profile sidecars.
  std::vector<BundleSettingMove> moves;
  for (const auto& [from, to] :
       bundle_user_file_moves(resources.string(), user.string(), profile_dir)) {
    std::error_code ec;
    bundle_path_status(contents, fs::path(from).lexically_relative(contents),
                       ec);
    if (ec != std::errc::no_such_file_or_directory)
      moves.push_back({from, to, {}});
  }
  // Parents move before children, so a failed copy cannot be bypassed
  // by a second setting for a subdirectory.
  std::sort(settings.begin(), settings.end(),
            [](const BundleSettingMove& a, const BundleSettingMove& b) {
              return a.source < b.source;
            });
  moves.insert(moves.end(), settings.begin(), settings.end());
  for (const auto& move : moves) sources.insert(move.source);
  for (const auto& source : sources)
    inspect_bundle_source(contents, source, inspection);
  if (!inspection.failed.empty()) {
    migration.record(inspection);
    for (const auto& setting : settings)
      migration.record(inspection, setting.key, setting.source);
    return {inspection};
  }

  std::vector<UserFileMoves> reports;
  for (auto& [source, destination, key] : moves) {
    if (migration.defer_if_pending(source, key)) continue;
    if (!destination.has_filename()) destination = destination.parent_path();
    const auto root = key.empty() ? destination.parent_path() : user;
    std::error_code ec;
    const auto status =
        bundle_path_status(root, destination.lexically_relative(root), ec);
    UserFileMoves report;
    if (fs::is_symlink(status) ||
        (ec && ec != std::errc::no_such_file_or_directory)) {
      report.failed.push_back(destination.string() +
                              ": linked or inaccessible destination");
    } else {
      bundle_detail::move_entry(source, destination, report);
    }
    migration.record(report, key, source);
    reports.push_back(std::move(report));
  }
  return reports;
}

// True when this process can create a file in `dir` (which is created first
// when missing). The mode bits say nothing about ACLs or a read-only volume,
// so a probe file is written and removed.
inline bool dir_is_writable(const std::string& dir) {
  if (dir.empty()) return false;
  namespace fs = std::filesystem;
  std::error_code ec;
  fs::create_directories(dir, ec);
  if (!fs::is_directory(dir, ec) || ec) return false;
  const fs::path probe = fs::path(dir) / ".koncepcja-write-probe";
  {
    const std::ofstream f(probe, std::ios::binary);
    if (!f) return false;
  }
  fs::remove(probe, ec);
  return true;
}

// The folder a user export (screenshot, snapshot) goes to: `dir` when it is
// writable, else what `fallback()` names (the SDL pref path; only asked
// when `dir` will not do) when that is, else "" -- nowhere: the caller
// reports it instead of writing. Not ".", which inside a macOS bundle is
// Contents/MacOS. Each call creates and removes a probe file, so a caller
// that runs every frame keeps the answer (WritableDirCache).
template <typename Fallback>
std::string writable_dir_or(const std::string& dir, Fallback&& fallback) {
  if (dir_is_writable(dir)) return dir;
  std::string other = fallback();
  if (dir_is_writable(other)) return other;
  return {};
}

// writable_dir_or()'s answer for one `key`, worked out again only when the
// key changes: the save-state grid asks for its folder for every slot on
// every frame. `resolve(key)` is called once per new key.
class WritableDirCache {
 public:
  template <typename Resolve>
  const std::string& get(const std::string& key, Resolve&& resolve) {
    if (!valid_ || key != key_) {
      value_ = resolve(key);
      key_ = key;
      valid_ = true;
    }
    return value_;
  }
  void reset() { valid_ = false; }

 private:
  bool valid_ = false;
  std::string key_;
  std::string value_;
};
