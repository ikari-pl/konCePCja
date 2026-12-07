#pragma once

// Where user exports go (traces, dumps, `remote dbg sym save`): the
// configured dump directory (CPC.sdump_dir) when it is a directory, else
// SDL's preference directory for konCePCja, else the working directory.
// CLAUDE.md, "User-writable output paths": never SDL_GetBasePath(), which is
// read-only in installed builds.

#include <filesystem>
#include <string>
#include <system_error>

#include "koncepcja.h"
#ifdef KONCPC_SDL
#include "SDL3/SDL.h"
#endif

extern t_CPC CPC;

inline std::filesystem::path koncpc_user_export_dir() {
  std::filesystem::path dir = CPC.sdump_dir;
  std::error_code ec;
  if (!dir.empty() && std::filesystem::is_directory(dir, ec)) return dir;
#ifdef KONCPC_SDL
  if (char* pref = SDL_GetPrefPath("konCePCja", "konCePCja")) {
    dir = pref;
    SDL_free(pref);
    return dir;
  }
#endif
  return ".";
}
