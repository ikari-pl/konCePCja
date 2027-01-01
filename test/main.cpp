#include <SDL3/SDL_main.h>
#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>

#include "koncepcja.h"
#include "startup_manifest.h"

extern t_CPC CPC;

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  // A test that leaves a written disc with no file in a drive has it saved in
  // the export folder: not the preferences folder of whoever runs the tests.
  auto const exports =
      std::filesystem::temp_directory_path() /
      ("koncepcja-test-exports-" + std::to_string(startup_manifest_self_pid()));
  CPC.sdump_dir = exports.string();
  // The configuration and the window layouts are not theirs either.
  for (const char* name : {"HOME", "XDG_CONFIG_HOME", "APPDATA"}) {
    const std::string dir = (exports / name).string();
#ifdef _WIN32
    _putenv_s(name, dir.c_str());
#else
    setenv(name, dir.c_str(), 1);
#endif
  }
  int const rc = RUN_ALL_TESTS();
  std::error_code ec;
  std::filesystem::remove_all(exports, ec);
  return rc;
}
