#pragma once
// The pre-flight check of the IPC `config save` command, kept pure (the
// filesystem probes are passed in) so test/ipc_config_save_test.cpp can drive
// every branch without a real file.

#include <cstdint>
#include <filesystem>
#include <string>

enum class ConfigSavePreflight : uint8_t {
  Ok,            // the save may go ahead
  NoConfigFile,  // no config file read and none named: ERR 404 no-config-file
  NotWritable,   // ERR 403 config-not-writable <path>
};

// Decides, before the main thread is asked to save, whether `path` (the file
// this session loaded, or the -c name it was given) can be written.
// `exists(p)` and `writable(p)` are the probes: access(F_OK) / access(W_OK) in
// the server, fakes in the tests.
//
// An existing file must itself be writable. A file that does not exist yet
// (a -c name used for the first time) is created by the save, so what must be
// writable is its directory, and a bare relative name lives in ".".
// With `parents_created` (the first save to a file other than the one read, a
// new -c file or the profile path for a config that cannot be written:
// koncpc_config_write_path() creates the directories), the nearest directory
// that exists is what must be writable.
template <class Exists, class Writable>
ConfigSavePreflight config_save_preflight(const std::string& path,
                                          Exists&& exists, Writable&& writable,
                                          bool parents_created = false) {
  if (path.empty()) return ConfigSavePreflight::NoConfigFile;
  std::string target = path;
  if (!exists(path)) {
    std::filesystem::path dir = std::filesystem::path(path).parent_path();
    while (parents_created && !dir.empty() && !exists(dir.string()) &&
           dir.has_relative_path()) {
      dir = dir.parent_path();
    }
    target = dir.string();
    if (target.empty()) target = ".";
  }
  return writable(target) ? ConfigSavePreflight::Ok
                          : ConfigSavePreflight::NotWritable;
}
