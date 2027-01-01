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
#include <istream>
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
// False leaves the original location active so the next launch can retry.
bool copy_config_sidecars(const std::filesystem::path& from,
                          const std::filesystem::path& to);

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

// `path` without the empty last element a trailing '/' leaves.
inline std::filesystem::path bundle_strip_slash(std::filesystem::path path) {
  return path.has_filename() ? path : path.parent_path();
}

// `value` (read against `cwd` when relative) as the volume spells it when it
// lies inside the .app holding `bundle_resources_dir`: a Mac volume finds
// Resources/ROM at Resources/rom, and the program folder may be reached by
// another name. Everything after this compares paths element by element. A
// link inside the bundle keeps its own name. A path outside the bundle comes
// back normalised only.
inline std::filesystem::path bundle_disk_path(
    const std::string& value, const std::string& bundle_resources_dir,
    const std::filesystem::path& cwd) {
  namespace fs = std::filesystem;
  const fs::path app =
      bundle_strip_slash(fs::path(bundle_resources_dir).lexically_normal())
          .parent_path()
          .parent_path();
  fs::path p = bundle_strip_slash((cwd / value).lexically_normal());
  fs::path rel = p.lexically_relative(app);
  std::error_code ec;
  if (rel.empty() || *rel.begin() == "..") {
    fs::path above;
    bool found = false;
    for (const auto& part : p) {
      above /= part;
      found = fs::equivalent(above, app, ec);
      if (found) break;
    }
    if (!found) return p;
    rel = p.lexically_relative(above);
  }
  fs::path out = app;
  for (const auto& part : rel) {
    if (part == ".") continue;
    const fs::path child = out / part;
    fs::path name = part;
    const auto status = fs::symlink_status(child, ec);
    if (!ec && fs::exists(status) && !fs::is_symlink(status)) {
      for (fs::directory_iterator it(out, ec), end; !ec && it != end;
           it.increment(ec)) {
        const fs::path found = it->path().filename();
        std::error_code entry_error;
        if (found == part) {
          name = part;
          break;
        }
        if (!it->is_symlink(entry_error) &&
            fs::equivalent(it->path(), child, entry_error)) {
          name = found;
        }
      }
    }
    out /= name;
  }
  return out;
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
  const fs::path resources =
      bundle_strip_slash(fs::path(bundle_resources_dir).lexically_normal());
  const fs::path contents = resources.parent_path();
  const fs::path app = contents.parent_path();
  if (cwd.empty() && fs::path(value).is_relative()) return value;
  const fs::path p = bundle_disk_path(value, bundle_resources_dir, cwd);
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
    std::error_code& ec, bool verify_spelling = false) {
  namespace fs = std::filesystem;
  auto status = fs::symlink_status(root, ec);
  for (const auto& part : relative) {
    if (ec || fs::is_symlink(status) || !fs::exists(status)) break;
    const auto child = root / part;
    status = fs::symlink_status(child, ec);
    // A searchable directory need not be listable. A successful stat of
    // DOCS alone cannot prove it is distinct from the shipped docs folder.
    if (verify_spelling && !ec && fs::exists(status) && part != "." &&
        part != "..") {
      fs::directory_iterator it(root, ec), end;
      while (!ec && it != end && it->path().filename() != part)
        it.increment(ec);
      if (ec) break;
      if (it == end) {
        ec = std::make_error_code(std::errc::invalid_argument);
        break;
      }
    }
    root = child;
  }
  return status;
}

// The list of the files this bundle shipped, relative to Contents, one per
// line. `make macos_bundle` writes it from the finished bundle just before
// signing, so it cannot miss a file that was added to the package. The
// signature's own list (_CodeSignature/CodeResources) will not do: signing
// the app again on the user's Mac would add the user's files to it.
inline constexpr const char* kShippedFilesList = "Resources/shipped-files.txt";

class ShippedFiles {
 public:
  explicit ShippedFiles(const std::filesystem::path& contents)
      : contents_(contents) {
    std::ifstream in(contents / kShippedFilesList, std::ios::binary);
    read(in);
  }
  ShippedFiles(std::filesystem::path contents, std::istream& list)
      : contents_(std::move(contents)) {
    read(list);
  }

  // False for a bundle put together without the list, or when it could not
  // be read whole: nothing in the bundle can be told apart then.
  bool known() const { return !files_.empty(); }

  // `file` is one of the bundle's own: listed, or added by the signing and
  // notarising that come after the list is written.
  bool holds(const std::filesystem::path& file) const {
    const auto rel = file.lexically_relative(contents_);
    if (files_.count(rel) != 0 || rel == "CodeResources") return true;
    // Only the code seal is added by signing. A user folder may also
    // be named _CodeSignature, even below Resources.
    return rel == "_CodeSignature/CodeResources" ||
           (!rel.empty() && *rel.begin() == "Frameworks" &&
            rel.parent_path().filename() == "_CodeSignature" &&
            rel.filename() == "CodeResources");
  }

 private:
  void read(std::istream& in) {
    for (std::string line; std::getline(in, line);) {
      if (!line.empty()) files_.insert(std::filesystem::path(line));
    }
    // The list names itself. One that does not was cut short; a standard
    // library may report a failed read as the end of the file.
    if (in.bad() || files_.count(kShippedFilesList) == 0) files_.clear();
  }

  std::filesystem::path contents_;
  std::set<std::filesystem::path> files_;
};

// Finder's note on a folder's window: nobody's data, wherever it turns up.
inline bool is_finder_file(const std::filesystem::path& file,
                           std::filesystem::file_status status) {
  return std::filesystem::is_regular_file(status) &&
         file.filename() == ".DS_Store";
}

// What a configured location in the bundle needs before an update may replace
// the bundle. Skip: nothing, it is missing or holds no file of the user's.
// Move: every file in it is the user's. Pending: the user has to look, since
// it is linked or unreadable, or holds the user's files beside shipped ones.
// Those stay where they are: a ROM of the user's in rom/ may be one a ROM
// slot names, and nothing here can tell it from a stray snapshot.
enum class BundleSource : std::uint8_t { Skip, Move, Pending };

// `user_file`, when given, receives the first file found that is not the
// bundle's own.
inline BundleSource bundle_user_source(
    const std::filesystem::path& source, const std::filesystem::path& resources,
    const ShippedFiles& shipped, std::filesystem::path* user_file = nullptr) {
  namespace fs = std::filesystem;
  const auto contents = resources.parent_path();
  const auto in_app = source.lexically_relative(contents.parent_path());
  if (in_app.empty() || *in_app.begin() == "..") return BundleSource::Skip;
  std::error_code ec;
  const auto status =
      bundle_path_status(contents, source.lexically_relative(contents), ec);
  if (ec == std::errc::no_such_file_or_directory) return BundleSource::Skip;
  if (ec || fs::is_symlink(status)) return BundleSource::Pending;
  if (!fs::exists(status)) return BundleSource::Skip;

  bool has_shipped = false;
  bool has_user = false;
  const auto look = [&](const fs::path& file, fs::file_status file_status) {
    if (is_finder_file(file, file_status)) return;
    if (shipped.holds(file)) {
      has_shipped = true;
      return;
    }
    if (!has_user && user_file != nullptr) *user_file = file;
    has_user = true;
  };
  if (fs::is_directory(status)) {
    for (fs::recursive_directory_iterator it(source, ec), end;
         !ec && it != end && !(has_shipped && has_user); it.increment(ec)) {
      const auto entry = it->symlink_status(ec);
      if (ec) break;
      if (!fs::is_directory(entry)) look(it->path(), entry);
    }
    if (ec) return BundleSource::Pending;
  } else {
    look(source, status);
  }
  if (!has_user) return BundleSource::Skip;
  return has_shipped || !shipped.known() ? BundleSource::Pending
                                         : BundleSource::Move;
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
  const fs::path resources =
      bundle_strip_slash(fs::path(bundle_resources_dir).lexically_normal());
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
        const auto source =
            bundle_strip_slash((contents / name).lexically_normal());
        const auto in_app = source.lexically_relative(contents.parent_path());
        if (in.eof() || name.empty() || in_app.empty() ||
            *in_app.begin() == "..") {
          problem_ = "Invalid entry in " + file.string();
          return false;
        }
        // An earlier launch may have lacked permission to discover
        // the spelling on disk. Try again before checking the manifest.
        saved.insert(bundle_disk_path(source.string(),
                                      (contents / "Resources").string(), {}));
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
    const ShippedFiles shipped(contents);
    for (const auto& source : saved) {
      sources_.erase(source);
      fs::path left = source;
      if (bundle_user_source(source, contents / "Resources", shipped, &left) !=
              BundleSource::Skip &&
          problem_.empty()) {
        problem_ = left.string();
      }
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
  if (is_finder_file(src, st)) return;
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
// symbolic links. A missing source needs no move. Links the bundle ships (in
// a framework) are not the user's.
inline void inspect_bundle_source(const std::filesystem::path& root,
                                  const std::filesystem::path& src,
                                  UserFileMoves& out,
                                  const ShippedFiles* shipped = nullptr) {
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto status = bundle_path_status(root, src.lexically_relative(root), ec,
                                         shipped != nullptr);
  if (ec == std::errc::no_such_file_or_directory) return;
  if (ec || fs::is_symlink(status)) {
    out.failed.push_back(src.string() + ": linked or inaccessible path");
    return;
  }
  if (fs::is_directory(status)) {
    for (fs::recursive_directory_iterator it(src, ec), end; !ec && it != end;
         it.increment(ec)) {
      if (it->is_symlink(ec) &&
          (shipped == nullptr || !shipped->holds(it->path()))) {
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

// A setting that names a file or folder and is not moved out of the bundle:
// the ROM folder and slots, the IDE images, the M4 SD folder and so on.
struct BundleSettingInPlace {
  std::string name;  // "rom.slot07"
  std::filesystem::path path;

  bool writable() const {
    return name == "peripheral.serial_output_file" ||
           name == "peripheral.m4_sd_path" || name == "peripheral.ide_master" ||
           name == "peripheral.ide_slave";
  }
};

// The first of `in_place` that names `source` or something in it, by whatever
// spelling or link; null when none does. An output needs its containing folder
// even before the device has written its first file.
inline const BundleSettingInPlace* bundle_setting_inside(
    const std::filesystem::path& source,
    const std::vector<BundleSettingInPlace>& in_place) {
  namespace fs = std::filesystem;
  for (const auto& setting : in_place) {
    std::error_code ec;
    const fs::path file = setting.writable()
                              ? fs::weakly_canonical(setting.path, ec)
                              : fs::canonical(setting.path, ec);
    if (ec) continue;
    fs::path above;
    for (const auto& part : file) {
      above /= part;
      if (fs::equivalent(above, source, ec)) return &setting;
    }
  }
  return nullptr;
}

// A link inside one setting can point into *any* other setting, including
// a legacy folder. Without following it we cannot tell which moves are safe.
// Check all sources before the first move, even those from a previous -c.
// Saved names only participate in the check, never in the move list.
// A folder that one of `in_place` names something in stays: moving it would
// leave that setting pointing at nothing (a ROM slot is then saved empty).
inline std::vector<UserFileMoves> migrate_bundle_settings(
    std::vector<BundleSettingMove> settings,
    const std::filesystem::path& resources, const std::filesystem::path& user,
    BundleMigration& migration, const std::string& profile_dir = {},
    const std::vector<BundleSettingInPlace>& in_place = {}) {
  namespace fs = std::filesystem;
  if (resources.empty()) return {};
  const auto contents = resources.parent_path();
  std::set<fs::path> sources;
  UserFileMoves inspection;
  if (!migration.read_sources(contents, user, sources)) {
    inspection.failed.push_back(migration.problem());
  }
  // Serial capture can open a new file just after this check. The M4
  // can populate an empty card at any time. Reserve writable locations
  // before moving anything, and remember them even across a change of -c.
  std::vector<UserFileMoves> reports;
  for (const auto& setting : in_place) {
    if (!setting.writable()) continue;
    auto source =
        bundle_disk_path(setting.path.string(), resources.string(), {});
    const auto inside_app = [&] {
      const auto relative = source.lexically_relative(contents.parent_path());
      return !relative.empty() && *relative.begin() != "..";
    };
    if (!inside_app()) {
      // An external alias can lead back into the app. A link inside
      // the app needs protection in its own right, even if it points out.
      std::error_code ec;
      const auto resolved = fs::weakly_canonical(setting.path, ec);
      if (ec) continue;
      source = bundle_disk_path(resolved.string(), resources.string(), {});
      if (!inside_app()) continue;
    }
    UserFileMoves report;
    report.failed.push_back(
        setting.name + " points inside the app at " + source.string() +
        ". Back up any data and choose a location outside the app");
    migration.record(report, {}, source);
    reports.push_back(std::move(report));
  }
  const ShippedFiles shipped(contents);
  const auto needs = [&](const BundleSettingMove& setting) {
    return bundle_user_source(setting.source, resources, shipped);
  };
  // Parents move before children, so a failed copy cannot be bypassed
  // by a second setting for a subdirectory.
  std::sort(settings.begin(), settings.end(),
            [](const BundleSettingMove& a, const BundleSettingMove& b) {
              return a.source < b.source;
            });
  // Legacy entries have no INI key. Put them first so that the profile
  // sidecars go to the profile even when an enclosing folder also moves.
  // All entries need the same check against the shipped-file list.
  std::vector<BundleSettingMove> legacy;
  for (const auto& [from, to] :
       bundle_user_file_moves(resources.string(), user.string(), profile_dir))
    legacy.push_back({from, to, {}});
  settings.insert(settings.begin(), legacy.begin(), legacy.end());
  settings.erase(std::remove_if(settings.begin(), settings.end(),
                                [&](const BundleSettingMove& setting) {
                                  return needs(setting) == BundleSource::Skip;
                                }),
                 settings.end());
  for (const auto& setting : settings) sources.insert(setting.source);
  for (const auto& source : sources)
    inspect_bundle_source(contents, source, inspection, &shipped);
  if (!inspection.failed.empty()) {
    migration.record(inspection);
    for (const auto& setting : settings)
      migration.record(inspection, setting.key, setting.source);
    reports.push_back(std::move(inspection));
    // Cancel the moves, but still record unrelated ROMs and serial input
    // below. The next launch may use a different configuration.
    settings.clear();
  }

  // A location with shipped files in it is never moved as a whole.
  const auto mixed = std::stable_partition(
      settings.begin(), settings.end(), [&](const BundleSettingMove& setting) {
        return needs(setting) == BundleSource::Move;
      });
  for (auto it = settings.begin(); it != mixed; ++it) {
    auto& [source, destination, key] = *it;
    if (migration.defer_if_pending(source, key)) continue;
    destination = bundle_strip_slash(destination);
    const auto root = key.empty() ? destination.parent_path() : user;
    std::error_code ec;
    const auto status =
        bundle_path_status(root, destination.lexically_relative(root), ec);
    UserFileMoves report;
    if (fs::is_symlink(status) ||
        (ec && ec != std::errc::no_such_file_or_directory)) {
      report.failed.push_back(destination.string() +
                              ": linked or inaccessible destination");
    } else if (const auto* setting = bundle_setting_inside(source, in_place)) {
      report.failed.push_back(
          source.string() + ": in use by the setting " + setting->name +
          ", move it to " + destination.string() + " and change that setting");
    } else {
      bundle_detail::move_entry(source, destination, report);
    }
    migration.record(report, key, source);
    reports.push_back(std::move(report));
  }
  // With no manifest even a ROM supplied by the app looks unlisted.
  // Never advise moving an unidentified file out of the installation.
  const auto unknown_files = [&] {
    return (contents / kShippedFilesList).string() +
           ": missing or incomplete. Back up your files before reinstalling "
           "the app";
  };
  // Looked at again now: the moves above may have taken the user's files out
  // of it (the old snap/ and disk/ below a location that is Resources).
  for (auto it = mixed; it != settings.end(); ++it) {
    std::filesystem::path file = it->source;
    if (bundle_user_source(it->source, resources, shipped, &file) ==
        BundleSource::Skip) {
      continue;
    }
    UserFileMoves report;
    report.failed.push_back(
        shipped.known()
            ? file.string() + ": among the app's own files, move yours to " +
                  it->destination.string()
            : unknown_files());
    migration.record(report, it->key, it->source);
    reports.push_back(std::move(report));
  }
  // A ROM slot or serial input can point into the app without sharing any
  // folder the migration moves. Check what remains after the moves. Record
  // it for later launches too, even if they use another configuration.
  for (const auto& setting : in_place) {
    if (setting.writable()) continue;
    const auto source =
        bundle_disk_path(setting.path.string(), resources.string(), {});
    auto file = source;
    if (bundle_user_source(source, resources, shipped, &file) ==
        BundleSource::Skip)
      continue;
    UserFileMoves report;
    report.failed.push_back(
        shipped.known()
            ? file.string() + ": move outside the app and check " + setting.name
            : unknown_files());
    migration.record(report, {}, source);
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
