#pragma once

// Where the PicoGX cartridge keeps its 16K save (docs/hardware/picogx.md §3):
// <cart dir>/saves/<cart name>.SAV. A cartridge loaded out of an archive is
// named after the archive entry, so each cartridge in one .zip keeps its own
// save (the <entry>.dsk rule for archive-backed discs).

#include <string>

// "dir/game.cpr" -> "game"; "games/sub/game.cpr" -> "game"; "game" -> "game".
// Both separators count: zip entries use '/', Windows paths '\'.
inline std::string picogx_stem(const std::string& path) {
  const size_t slash = path.find_last_of("/\\");
  std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
  const size_t dot = name.find_last_of('.');
  if (dot != std::string::npos && dot != 0) name.resize(dot);
  return name;
}

// `cart_file`: the file the user loaded (a .cpr, or the archive holding it).
// `archive_entry`: the entry inside the archive, empty for a bare .cpr.
inline std::string picogx_save_path(const std::string& cart_file,
                                    const std::string& archive_entry = {}) {
  const size_t slash = cart_file.find_last_of("/\\");
  const std::string dir =
      slash == std::string::npos ? "." : cart_file.substr(0, slash);
  const std::string& named = archive_entry.empty() ? cart_file : archive_entry;
  return dir + "/saves/" + picogx_stem(named) + ".SAV";
}

// The fallback when <cart dir>/saves cannot be written: the same file name
// under <pref dir>/saves (CLAUDE.md: user output falls back to the pref path).
inline std::string picogx_fallback_path(const std::string& pref_dir,
                                        const std::string& save_path) {
  std::string dir = pref_dir;
  if (!dir.empty() && dir.back() != '/' && dir.back() != '\\') dir += '/';
  const size_t slash = save_path.find_last_of("/\\");
  return dir + "saves/" +
         (slash == std::string::npos ? save_path : save_path.substr(slash + 1));
}
