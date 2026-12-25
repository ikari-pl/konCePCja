/* recording_file_test.cpp — a recorder's file never costs one that was there.
 */
#include "recording_file.h"

#include <gtest/gtest.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "wav_recorder.h"
#include "ym_recorder.h"

namespace fs = std::filesystem;

namespace {

class RecordingFileTest : public ::testing::Test {
 protected:
  void SetUp() override {
    fs::remove_all(dir_);
    fs::create_directories(dir_);
  }
  void TearDown() override { fs::remove_all(dir_); }

  std::string at(const char* name) const { return (dir_ / name).string(); }
  static void put(const std::string& path, const char* text) {
    std::ofstream(path, std::ios::binary) << text;
  }
  static std::string get(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f),
            std::istreambuf_iterator<char>()};
  }
  long files() const {
    return static_cast<long>(std::distance(fs::directory_iterator(dir_), {}));
  }
  static void write(FILE* f, const char* text) {
    ASSERT_NE(f, nullptr);
    fputs(text, f);
    ASSERT_EQ(fclose(f), 0);
  }

  fs::path dir_ = fs::temp_directory_path() / "recording_file_test";
};

TEST_F(RecordingFileTest, ANewPathIsWrittenDirectlyAndRemovedByDiscard) {
  RecordingFile file;
  write(file.open(at("new.wav")), "new");
  EXPECT_EQ(file.work_path(), at("new.wav"));
  EXPECT_EQ(file.commit(), "");
  EXPECT_EQ(get(at("new.wav")), "new");
  file.discard();  // committed: no longer its to remove
  EXPECT_EQ(files(), 1);

  write(file.open(at("other.wav")), "new");
  file.discard();
  EXPECT_FALSE(fs::exists(at("other.wav")));
}

TEST_F(RecordingFileTest, AnExistingFileIsReplacedOnlyByCommit) {
  put(at("a.wav"), "old");
  RecordingFile file;
  write(file.open(at("a.wav")), "new");
  EXPECT_EQ(get(at("a.wav")), "old");
  EXPECT_EQ(fs::path(file.work_path()).extension(), ".wav");
  file.discard();
  EXPECT_EQ(get(at("a.wav")), "old");
  EXPECT_EQ(files(), 1);

  write(file.open(at("a.wav")), "new");
  EXPECT_EQ(file.commit(), "");
  EXPECT_EQ(get(at("a.wav")), "new");
  EXPECT_EQ(files(), 1);
}

#ifndef _WIN32
TEST_F(RecordingFileTest, ASymlinkStaysOneAndADeviceIsNeverRemoved) {
  put(at("real.wav"), "old");
  fs::create_symlink(at("real.wav"), at("link.wav"));
  RecordingFile file;
  write(file.open(at("link.wav")), "new");
  EXPECT_EQ(file.commit(), "");
  EXPECT_TRUE(fs::is_symlink(at("link.wav")));
  EXPECT_EQ(get(at("real.wav")), "new");

  fs::create_symlink("/dev/null", at("null.wav"));
  write(file.open(at("null.wav")), "new");
  file.discard();
  EXPECT_TRUE(fs::is_symlink(at("null.wav")));

  fs::create_symlink(at("nowhere"), at("dangling.wav"));
  write(file.open(at("dangling.wav")), "new");
  file.discard();
  EXPECT_TRUE(fs::is_symlink(at("dangling.wav")));
}
#endif

// The recorders keep the old file until they have a whole new one.
TEST_F(RecordingFileTest, WavAndYmLeaveTheOldFileUntilTheyStop) {
  put(at("a.wav"), "old");
  WavRecorder wav;
  ASSERT_EQ(wav.start(at("a.wav"), 44100, 16, 2), "");
  EXPECT_EQ(get(at("a.wav")), "old");
  wav.stop();
  EXPECT_EQ(wav.error(), "");
  EXPECT_EQ(get(at("a.wav")).substr(0, 4), "RIFF");

  put(at("a.ym"), "old");
  YmRecorder ym;
  ASSERT_EQ(ym.start(at("a.ym")), "");
  EXPECT_EQ(get(at("a.ym")), "old");
  ym.stop();
  EXPECT_EQ(ym.error(), "");
  EXPECT_EQ(get(at("a.ym")).substr(0, 4), "YM5!");
  EXPECT_EQ(files(), 2);
}

}  // namespace
