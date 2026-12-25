/* recording_file_test.cpp — a recorder's file never costs one that was there.
 */
#include "recording_file.h"

#include <gtest/gtest.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "avi_recorder.h"
#include "file_size_limit.h"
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

TEST_F(RecordingFileTest, ARecordingOverAPrivateFileIsPrivateFromTheStart) {
  put(at("a.wav"), "old");
  auto const only_me = fs::perms::owner_read | fs::perms::owner_write;
  fs::permissions(at("a.wav"), only_me);
  RecordingFile file;
  FILE* f = file.open(at("a.wav"));
  ASSERT_NE(f, nullptr);
  EXPECT_EQ(fs::status(file.work_path()).permissions(), only_me);
  write(f, "new");
  EXPECT_EQ(file.commit(), "");
  EXPECT_EQ(fs::status(at("a.wav")).permissions(), only_me);
}

TEST_F(RecordingFileTest, AReadOnlyFileIsRefusedAndAReadOnlyFolderIsNot) {
  put(at("a.wav"), "old");
  fs::permissions(at("a.wav"), fs::perms::owner_read);
  RecordingFile file;
  FILE* f = file.open(at("a.wav"));
  if (f != nullptr) {
    fclose(f);
    file.discard();
    GTEST_SKIP() << "root may write anything";
  }
  EXPECT_EQ(get(at("a.wav")), "old");

  fs::permissions(at("a.wav"), fs::perms::owner_write, fs::perm_options::add);
  fs::permissions(dir_, fs::perms::owner_read | fs::perms::owner_exec);
  f = file.open(at("a.wav"));
  fs::permissions(dir_, fs::perms::owner_all);
  write(f, "new");
  file.discard();  // not its file to remove
  EXPECT_EQ(get(at("a.wav")), "new");
  EXPECT_EQ(files(), 1);
}

TEST_F(RecordingFileTest, AFileBeingRecordedIsRefusedToASecondRecorder) {
  WavRecorder wav;
  ASSERT_EQ(wav.start(at("a.wav"), 44100, 16, 2), "");
  RecordingFile second;
  EXPECT_EQ(second.open(at("a.wav")), nullptr);
  EXPECT_EQ(errno, EBUSY);
  wav.stop();
  EXPECT_EQ(wav.error(), "");
  EXPECT_EQ(get(at("a.wav")).substr(0, 4), "RIFF");

  // The same over the file that is there now, until the recording ends.
  ASSERT_EQ(wav.start(at("a.wav"), 44100, 16, 2), "");
  EXPECT_EQ(second.open(at("a.wav")), nullptr);
  EXPECT_EQ(errno, EBUSY);
  wav.stop();
  EXPECT_EQ(wav.error(), "");
  write(second.open(at("a.wav")), "new");
  second.discard();
  write(second.open(at("a.wav")), "new");
  static_cast<void>(second.keep());
  write(second.open(at("a.wav")), "new");
  EXPECT_EQ(second.commit(), "");
}

// A YM file is written at the stop, but its path is taken from the start.
TEST_F(RecordingFileTest, AYmRecordingHoldsItsPathFromTheStart) {
  for (const char* before : {"", "old"}) {
    if (*before != 0) put(at("a.ym"), before);
    YmRecorder ym;
    ASSERT_EQ(ym.start(at("a.ym")), "");
    WavRecorder wav;
    EXPECT_NE(wav.start(at("a.ym"), 44100, 16, 2), "");
    ym.stop();
    EXPECT_EQ(ym.error(), "");
    EXPECT_EQ(get(at("a.ym")).substr(0, 4), "YM5!");
    fs::remove(at("a.ym"));
  }
  EXPECT_EQ(files(), 0);
}

TEST_F(RecordingFileTest, AFileWithTheLongestNameCanBeRecordedOver) {
  std::string accents;
  for (int i = 0; i < 125; i++) accents += "\xC3\xB3";  // o acute
  for (std::string const& name :
       {std::string(251, 'a') + ".wav", accents + ".wav", accents + "a.wav",
        "a." + std::string(253, 'b')}) {
    put(at(name.c_str()), "old");
    RecordingFile file;
    write(file.open(at(name.c_str())), "new");
    EXPECT_EQ(get(at(name.c_str())), "old");
    EXPECT_EQ(file.commit(), "");
    EXPECT_EQ(get(at(name.c_str())), "new");
  }
}

TEST_F(RecordingFileTest, ARecordingWhoseFileIsGoneSaysSo) {
  RecordingFile file;
  write(file.open(at("a.wav")), "new");
  fs::remove(at("a.wav"));
  EXPECT_NE(file.commit().find("gone"), std::string::npos);
}

TEST_F(RecordingFileTest, AFileMovedAsideLeavesItsNameToTheNextRecording) {
  put(at("a.wav"), "old");
  RecordingFile first;
  write(first.open(at("a.wav")), "first");
  fs::rename(at("a.wav"), at("a.bak"));
  RecordingFile second;
  FILE* f = second.open(at("a.wav"));
  ASSERT_NE(f, nullptr);
  EXPECT_NE(first.commit().find(first.work_path()), std::string::npos);
  write(f, "second");
  EXPECT_EQ(second.commit(), "");
  EXPECT_EQ(get(at("a.wav")), "second");
  EXPECT_EQ(get(at("a.bak")), "old");
  EXPECT_EQ(get(first.work_path()), "first");
}

TEST_F(RecordingFileTest, ANewFileWhoseNameWasTakenIsGone) {
  for (bool const whole : {true, false}) {
    RecordingFile first;
    FILE* f = first.open(at("a.wav"));
    ASSERT_NE(f, nullptr);
    fs::remove(at("a.wav"));
    put(at("a.wav"), "other");
    write(f, "first");
    if (whole)
      EXPECT_NE(first.commit().find("gone"), std::string::npos);
    else
      first.discard();
    EXPECT_EQ(get(at("a.wav")), "other");
    fs::remove(at("a.wav"));
  }
}
#endif

TEST_F(RecordingFileTest, ARecordingThatCannotBeMovedIsKeptAndNamed) {
  put(at("a.wav"), "old");
  RecordingFile file;
  write(file.open(at("a.wav")), "new");
  fs::remove(at("a.wav"));  // a folder in its place takes no rename
  fs::create_directory(at("a.wav"));
  EXPECT_NE(file.commit().find(file.work_path()), std::string::npos);
  EXPECT_EQ(get(file.work_path()), "new");
}

// The disc fills up part-way: the old file is whole, the new one is not.
TEST_F(RecordingFileTest, AFailedRecordingDoesNotReplaceTheOldFile) {
  if (!ScopedFileSizeLimit::supported()) GTEST_SKIP() << "no file size limit";
  put(at("a.wav"), "old");
  WavRecorder wav;
  ASSERT_EQ(wav.start(at("a.wav"), 44100, 16, 2), "");
  {
    ScopedFileSizeLimit const full(8192);
    std::vector<uint8_t> const sound(65536);
    wav.write_samples(sound.data(), static_cast<uint32_t>(sound.size()));
    wav.stop();
  }
  EXPECT_NE(wav.error().find(".recording-"), std::string::npos) << wav.error();
  EXPECT_EQ(get(at("a.wav")), "old");
  EXPECT_EQ(files(), 2);

#ifdef HAS_LIBJPEG
  put(at("a.avi"), "old");
  AviRecorder avi;
  ASSERT_EQ(avi.start(at("a.avi"), 85, 44100, 2, 16, 64, 48), "");
  {
    ScopedFileSizeLimit const full(8192);
    std::vector<int16_t> const sound(65536);
    std::vector<uint8_t> const picture(size_t{64} * 48 * 3);
    avi.capture_audio_samples(sound.data(), sound.size());
    avi.capture_video_frame(picture.data());
    avi.stop();
  }
  EXPECT_NE(avi.error().find(".recording-"), std::string::npos) << avi.error();
  EXPECT_EQ(get(at("a.avi")), "old");
  EXPECT_EQ(files(), 4);
#endif
}

// A YM file is written at the stop; what there is of it stays too.
TEST_F(RecordingFileTest, AFailedYmRecordingIsKeptAndNamed) {
  if (!ScopedFileSizeLimit::supported()) GTEST_SKIP() << "no file size limit";
  uint8_t const regs[14] = {};
  for (bool const over_old : {false, true}) {
    if (over_old) put(at("a.ym"), "old");
    YmRecorder ym;
    ASSERT_EQ(ym.start(at("a.ym")), "");
    for (int i = 0; i < 4096; i++) ym.capture_frame(regs, false);
    {
      ScopedFileSizeLimit const full(8192);
      ym.stop();
    }
    EXPECT_NE(ym.error().find("cannot write"), std::string::npos) << ym.error();
    EXPECT_EQ(ym.error().find(".recording-") != std::string::npos, over_old);
    EXPECT_EQ(files(), over_old ? 2 : 1);
    if (over_old)
      EXPECT_EQ(get(at("a.ym")), "old");
    else
      EXPECT_EQ(get(at("a.ym")).substr(0, 4), "YM5!");
  }
}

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
