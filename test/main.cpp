#include <SDL3/SDL_main.h>
#include <gtest/gtest.h>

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
  int const rc = RUN_ALL_TESTS();
  std::error_code ec;
  std::filesystem::remove_all(exports, ec);
  return rc;
}
