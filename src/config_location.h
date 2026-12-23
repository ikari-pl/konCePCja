// Where the configuration is written, when that is not the file it was read
// from.
//
// A Mac installed from the DMG has no profile config, so it reads
// Contents/Resources/koncepcja.cfg inside the app bundle. Writing there
// breaks the bundle's code signature, and an update (Sparkle replaces the
// whole .app) throws the settings away. So a config read from the bundle is
// only a template: the first save copies it to the profile path and writes
// the copy, which outranks the bundle file on every later launch (see
// getConfigurationFilename()). Pure, so a unit test covers it
// (test/config_location_test.cpp); only macOS calls it, since only macOS has
// a bundle.

#pragma once

#include <filesystem>
#include <string>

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

// The file a save of `loaded` should write: `profile_path` when `loaded`
// lies directly in `bundle_resources_dir` (the running bundle's
// Contents/Resources), `loaded` otherwise. Paths are compared after
// lexical normalisation ("MacOS/../Resources" is "Resources"). An empty
// `bundle_resources_dir` or `profile_path` means there is no bundle or no
// profile, and `loaded` is kept.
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
  return dir == bundle ? profile_path : loaded;
}
