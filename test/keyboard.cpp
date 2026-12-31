#include "keyboard.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// The Settings ▸ Input "Host Keyboard Layout" combo offers exactly the *.map
// files under the resources directory, sorted, so a user can see and fix the
// active host layout without editing the config file by hand.
TEST(KeyboardTest, hostLayoutFilesListsTheShippedMapsSorted) {
  auto const files = InputMapper::host_layout_files("./resources");
  ASSERT_FALSE(files.empty());
  EXPECT_NE(std::find(files.begin(), files.end(), "keymap_us.map"),
            files.end());
  EXPECT_TRUE(std::is_sorted(files.begin(), files.end()));
  for (const auto& f : files) {
    EXPECT_EQ(".map", f.substr(f.size() - 4)) << f;
    EXPECT_EQ(std::string::npos, f.find('/'))
        << "bare filename expected: " << f;
  }
}

TEST(KeyboardTest, hostLayoutFilesIgnoresNonMapFilesAndSubdirs) {
  auto const dir =
      std::filesystem::temp_directory_path() /
      ("koncpc_keymaps_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(dir / "keymap_nested.map");  // a dir
  for (const char* name :
       {"keymap_b.map", "keymap_a.map", "notes.txt", "other.map"}) {
    std::ofstream(dir / name) << "# empty\n";
  }

  auto const files = InputMapper::host_layout_files(dir.string());
  std::filesystem::remove_all(dir);

  EXPECT_EQ(
      (std::vector<std::string>{"keymap_a.map", "keymap_b.map", "other.map"}),
      files);
}

// The keymaps live in resources/keymaps; a resources directory without one
// (the layout before they moved) is still read as before.
TEST(KeyboardTest, keymapsAreReadFromTheKeymapsDirectoryWhenThereIsOne) {
  auto const dir =
      std::filesystem::temp_directory_path() /
      ("koncpc_keymapdir_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(dir);
  std::ofstream(dir / "keymap_top.map") << "# empty\n";
  EXPECT_EQ(std::filesystem::path(dir),
            std::filesystem::path(InputMapper::keymap_dir(dir.string())));
  auto const flat = InputMapper::host_layout_files(dir.string());

  std::filesystem::create_directories(dir / "keymaps");
  std::ofstream(dir / "keymaps" / "keymap_inner.map") << "# empty\n";
  EXPECT_EQ(dir / "keymaps",
            std::filesystem::path(InputMapper::keymap_dir(dir.string())));
  auto const nested = InputMapper::host_layout_files(dir.string());
  std::filesystem::remove_all(dir);

  EXPECT_EQ((std::vector<std::string>{"keymap_top.map"}), flat);
  EXPECT_EQ((std::vector<std::string>{"keymap_inner.map"}), nested);
}

TEST(KeyboardTest, hostLayoutFilesOnAMissingDirectoryIsEmpty) {
  EXPECT_TRUE(
      InputMapper::host_layout_files("/nonexistent/koncpc/resources").empty());
}

TEST(KeyboardTest, parseAllLayoutFiles) {
  InputMapper mapper(/*CPC=*/nullptr);
  for (const auto& entry :
       std::filesystem::directory_iterator("./resources/keymaps")) {
    auto path = entry.path().string();
    if (path.substr(path.length() - 4, 4) == ".map") {
      EXPECT_TRUE(mapper.load_layout(path)) << "Error parsing " << path;
    }
  }
}

// SDL mouse-as-joystick pulses are overlaid on the matrix at publication.
// Releasing one must never cancel an overlapping gamepad or IPC press.
TEST(KeyboardTest, MouseMotionLastsTwoFramesPerDirection) {
  kbd_matrix_release_all(keyboard_matrix);
  kbd_matrix_set_line(keyboard_matrix, 9, 0, true);  // up
  SDL_MouseMotionEvent motion{};
  motion.xrel = 5;
  motion.yrel = -4;
  kbd_mouse_motion(motion);
  byte rows[kKbdMatrixRows];
  kbd_matrix_read(keyboard_matrix, rows);
  EXPECT_EQ(rows[9], 0xF6);  // up and right
  publish_keyboard_snapshot();
  EXPECT_EQ(keyboard_matrix_live[9].load(), 0xF6);
  motion.xrel = 2;  // at threshold, must not extend right
  motion.yrel = 3;
  kbd_mouse_motion(motion);
  publish_keyboard_snapshot();
  EXPECT_EQ(keyboard_matrix_live[9].load(), 0xF4);  // up, down and right
  publish_keyboard_snapshot();
  EXPECT_EQ(keyboard_matrix_live[9].load(), 0xFC);  // only up and down
  publish_keyboard_snapshot();
  EXPECT_EQ(keyboard_matrix_live[9].load(), 0xFE);  // up still held
  motion.xrel = -5;
  kbd_mouse_motion(motion);
  kbd_matrix_release_all(keyboard_matrix);
  publish_keyboard_snapshot();
  EXPECT_EQ(keyboard_matrix_live[9].load(), 0xFF);
}
