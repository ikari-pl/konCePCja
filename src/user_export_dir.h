#pragma once

// Where user exports go (traces, dumps, `remote dbg sym save`): the
// configured dump directory (CPC.sdump_dir) when this process can write
// there (it is created when missing), else SDL's preference directory for
// konCePCja, else empty: nowhere, which the caller reports (writable_dir_or()
// in config_location.h; F3 screenshots and Shift+F3 snapshots choose the same
// way). CLAUDE.md, "User-writable output paths": never SDL_GetBasePath(),
// which is read-only in installed builds.

#include <filesystem>

#include "config_location.h"
#include "koncepcja.h"

extern t_CPC CPC;

inline std::filesystem::path koncpc_user_export_dir() {
  return writable_dir_or(CPC.sdump_dir, koncpc_pref_dir);
}
