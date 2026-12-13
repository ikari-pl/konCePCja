#pragma once

// Where the PicoGX cartridge keeps its 16K save (docs/hardware/picogx.md §3):
// <cart dir>/saves/<cart name>.SAV. A cartridge loaded out of an archive is
// named after the archive entry, so each cartridge in one .zip keeps its own
// save (the <entry>.dsk rule for archive-backed discs).

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>

// "dir/game.cpr" -> "game"; "games/sub/game.cpr" -> "game"; "game" -> "game".
// Both separators count: zip entries use '/', Windows paths '\'. So does
// ':': a zip entry named "D:game.cpr" would otherwise give the stem
// "D:game", and <dir>/saves/D:game.SAV is drive D's current directory on
// Windows, outside the saves directory.
inline std::string picogx_stem(const std::string& path) {
  const size_t slash = path.find_last_of("/\\:");
  std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
  const size_t dot = name.find_last_of('.');
  if (dot != std::string::npos && dot != 0) name.resize(dot);
  return name;
}

// `cart_file`: the file the user loaded (a .cpr, or the archive holding it).
// `archive_entry`: the entry inside the archive, empty for a bare .cpr.
// The path is joined with std::filesystem's operator/ and returned in the
// native form (make_preferred().string()): one separator style on each
// platform - C:/g/x.cpr saves to C:\g\saves\x.SAV - the same string
// the bridge logs and the user's file manager shows.
inline std::string picogx_save_path(const std::string& cart_file,
                                    const std::string& archive_entry = {}) {
  const size_t slash = cart_file.find_last_of("/\\");
  std::string dir =
      slash == std::string::npos ? "." : cart_file.substr(0, slash);
  // A root ("/game.cpr", "C:\\game.cpr") keeps its separator: "C:" alone is
  // the drive's current directory on Windows, and "" is no directory at all.
  if (slash != std::string::npos && (dir.empty() || dir.back() == ':'))
    dir = cart_file.substr(0, slash + 1);
  const std::string& named = archive_entry.empty() ? cart_file : archive_entry;
  return (std::filesystem::path(dir) / "saves" / (picogx_stem(named) + ".SAV"))
      .make_preferred()
      .string();
}

// FNV-1a, 32 bits: a hash that is the same on every run and every platform
// (std::hash is neither), so a fallback name found once is found again.
inline uint32_t picogx_fnv1a(const std::string& s) {
  uint32_t h = 2166136261u;
  for (const char ch : s) {
    h ^= static_cast<uint8_t>(ch);
    h *= 16777619u;
  }
  return h;
}

// The fallback when <cart dir>/saves cannot be written: <pref dir>/saves/
// <stem>-<hash>.SAV. The pref directory is one namespace for every cartridge,
// so the name carries a hash of where the cartridge is (`cart_file` made
// absolute by the caller, plus the archive entry): two "game.cpr" in two
// directories keep two saves.
inline std::string picogx_fallback_path(const std::string& pref_dir,
                                        const std::string& cart_file,
                                        const std::string& archive_entry = {}) {
  const std::string& named = archive_entry.empty() ? cart_file : archive_entry;
  char hash[9];
  std::snprintf(
      hash, sizeof(hash), "%08x",
      static_cast<unsigned>(picogx_fnv1a(cart_file + '\0' + archive_entry)));
  return (std::filesystem::path(pref_dir) / "saves" /
          (picogx_stem(named) + "-" + hash + ".SAV"))
      .make_preferred()
      .string();
}

// system.picogx_busy_ms as the Device's busy count: frames of 20 ms, rounded
// up (a busy time never ends early), a negative setting as 0, and at most
// what a uint16_t holds.
inline uint16_t picogx_busy_frames(int64_t ms) {
  const int64_t clamped = std::max<int64_t>(0, ms);
  const int64_t frames = (clamped / 20) + (clamped % 20 != 0 ? 1 : 0);
  return static_cast<uint16_t>(std::min<int64_t>(frames, 0xFFFF));
}
