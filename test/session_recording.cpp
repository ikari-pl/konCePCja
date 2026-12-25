#include "session_recording.h"

#include <gtest/gtest.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "file_size_limit.h"

namespace {

class SessionRecorderTest : public ::testing::Test {
 protected:
  void SetUp() override {
    tmp_dir_ = std::filesystem::temp_directory_path() / "ksr_test";
    std::filesystem::create_directories(tmp_dir_);
    rec_ = SessionRecorder();
  }
  void TearDown() override {
    // Ensure any open recording/playback files are closed before cleanup
    // (Windows locks open files, preventing remove_all)
    rec_.stop_recording();
    rec_.stop_playback();
    std::filesystem::remove_all(tmp_dir_);
  }

  // Create a minimal fake SNA file for testing
  std::string create_fake_sna() {
    std::string path = (tmp_dir_ / "test.sna").string();
    std::ofstream f(path, std::ios::binary);
    // Minimal SNA: 256 bytes of header + 64K RAM
    std::vector<uint8_t> data(256 + 65536, 0);
    memcpy(data.data(), "MV - SNA", 8);
    data[16] = 3;  // version 3
    f.write(reinterpret_cast<const char*>(data.data()),
            static_cast<std::streamsize>(data.size()));
    return path;
  }

  std::filesystem::path tmp_dir_;
  SessionRecorder rec_;
};

TEST_F(SessionRecorderTest, InitialStateIsIdle) {
  EXPECT_EQ(rec_.state(), SessionState::IDLE);
  EXPECT_EQ(rec_.frame_count(), 0u);
  EXPECT_EQ(rec_.event_count(), 0u);
}

TEST_F(SessionRecorderTest, StartRecordingChangesState) {
  std::string snap = create_fake_sna();
  std::string ksr = (tmp_dir_ / "test.ksr").string();
  ASSERT_TRUE(rec_.start_recording(ksr, snap));
  EXPECT_EQ(rec_.state(), SessionState::RECORDING);
}

TEST_F(SessionRecorderTest, StartRecordingFailsIfNotIdle) {
  std::string snap = create_fake_sna();
  std::string ksr = (tmp_dir_ / "test.ksr").string();
  ASSERT_TRUE(rec_.start_recording(ksr, snap));
  std::string ksr2 = (tmp_dir_ / "test2.ksr").string();
  EXPECT_FALSE(rec_.start_recording(ksr2, snap));
}

TEST_F(SessionRecorderTest, RecordAndStopUpdatesEventCount) {
  std::string snap = create_fake_sna();
  std::string ksr = (tmp_dir_ / "test.ksr").string();
  ASSERT_TRUE(rec_.start_recording(ksr, snap));

  rec_.record_event(SessionEventType::KEY_DOWN, 0x1234);
  rec_.record_event(SessionEventType::KEY_UP, 0x1234);
  rec_.record_frame_sync();
  rec_.record_event(SessionEventType::KEY_DOWN, 0x5678);
  rec_.record_frame_sync();

  EXPECT_EQ(rec_.event_count(), 5u);  // 2 key + 2 sync + 1 key
  EXPECT_EQ(rec_.frame_count(), 2u);

  ASSERT_TRUE(rec_.stop_recording());
  EXPECT_EQ(rec_.state(), SessionState::IDLE);
}

TEST_F(SessionRecorderTest, RecordAndPlaybackRoundTrip) {
  std::string snap = create_fake_sna();
  std::string ksr = (tmp_dir_ / "test.ksr").string();

  // Record a session
  ASSERT_TRUE(rec_.start_recording(ksr, snap));
  rec_.record_event(SessionEventType::KEY_DOWN, 0x00FF);  // row 0, value 0xFF
  rec_.record_frame_sync();
  rec_.record_event(SessionEventType::KEY_DOWN, 0x01FE);  // row 1, value 0xFE
  rec_.record_event(SessionEventType::KEY_DOWN, 0x02FD);  // row 2, value 0xFD
  rec_.record_frame_sync();
  rec_.record_frame_sync();  // empty frame
  ASSERT_TRUE(rec_.stop_recording());

  // Playback
  std::string snap_out;
  ASSERT_TRUE(rec_.start_playback(ksr, snap_out));
  EXPECT_EQ(rec_.state(), SessionState::PLAYING);
  EXPECT_EQ(rec_.total_frames(), 3u);

  // Frame 1: one KEY_DOWN event
  SessionEvent evt;
  EXPECT_TRUE(rec_.next_event(evt));
  EXPECT_EQ(evt.type, SessionEventType::KEY_DOWN);
  EXPECT_EQ(evt.data, 0x00FF);
  EXPECT_FALSE(rec_.next_event(evt));  // hit frame boundary
  EXPECT_TRUE(rec_.advance_frame());

  // Frame 2: two KEY_DOWN events
  EXPECT_TRUE(rec_.next_event(evt));
  EXPECT_EQ(evt.data, 0x01FE);
  EXPECT_TRUE(rec_.next_event(evt));
  EXPECT_EQ(evt.data, 0x02FD);
  EXPECT_FALSE(rec_.next_event(evt));
  EXPECT_TRUE(rec_.advance_frame());

  // Frame 3: empty
  EXPECT_FALSE(rec_.next_event(evt));
  EXPECT_FALSE(rec_.advance_frame());  // end of recording

  // Clean up temp SNA
  std::filesystem::remove(snap_out);
}

// The header's sizes are a claim: more than the file holds is refused, not
// made room for.
TEST_F(SessionRecorderTest, PlaybackRejectsSizesTheFileDoesNotHold) {
  std::string const ksr = (tmp_dir_ / "claims.ksr").string();
  ASSERT_TRUE(rec_.start_recording(ksr, create_fake_sna()));
  rec_.record_frame_sync();
  ASSERT_TRUE(rec_.stop_recording());

  std::string snap_out;
  auto const claim = [&ksr](std::streamoff at) {
    std::fstream f(ksr, std::ios::binary | std::ios::in | std::ios::out);
    f.seekp(at);
    f.write("\xF0\xFF\xFF\xFF", 4);
  };
  claim(12);  // the number of events, which only sizes a buffer
  ASSERT_TRUE(rec_.start_playback(ksr, snap_out));
  EXPECT_EQ(rec_.total_frames(), 1u);
  rec_.stop_playback();
  std::filesystem::remove(snap_out);

  claim(8);  // the snapshot's size
  EXPECT_FALSE(rec_.start_playback(ksr, snap_out));
  EXPECT_EQ(rec_.state(), SessionState::IDLE);
}

TEST_F(SessionRecorderTest, PlaybackRejectsInvalidFile) {
  std::string bad = (tmp_dir_ / "bad.ksr").string();
  std::ofstream f(bad, std::ios::binary);
  f << "NOT_A_KSR_FILE";
  f.close();

  std::string snap_out;
  EXPECT_FALSE(rec_.start_playback(bad, snap_out));
  EXPECT_EQ(rec_.state(), SessionState::IDLE);
}

TEST_F(SessionRecorderTest, StopPlaybackReturnsToIdle) {
  std::string snap = create_fake_sna();
  std::string ksr = (tmp_dir_ / "test.ksr").string();
  ASSERT_TRUE(rec_.start_recording(ksr, snap));
  rec_.record_frame_sync();
  ASSERT_TRUE(rec_.stop_recording());

  std::string snap_out;
  ASSERT_TRUE(rec_.start_playback(ksr, snap_out));
  ASSERT_TRUE(rec_.stop_playback());
  EXPECT_EQ(rec_.state(), SessionState::IDLE);
  std::filesystem::remove(snap_out);
}

TEST_F(SessionRecorderTest, HeaderMagicAndVersion) {
  std::string snap = create_fake_sna();
  std::string ksr = (tmp_dir_ / "test.ksr").string();
  ASSERT_TRUE(rec_.start_recording(ksr, snap));
  rec_.record_frame_sync();
  ASSERT_TRUE(rec_.stop_recording());

  // Verify file header
  std::ifstream f(ksr, std::ios::binary);
  uint8_t header[KSR_HEADER_SIZE];
  f.read(reinterpret_cast<char*>(header), KSR_HEADER_SIZE);
  EXPECT_EQ(header[0], 'K');
  EXPECT_EQ(header[1], 'S');
  EXPECT_EQ(header[2], 'R');
  EXPECT_EQ(header[3], 0x1A);
  EXPECT_EQ(header[4], KSR_VERSION);
}

TEST_F(SessionRecorderTest, StartRecordingFailsWithBadSnapPath) {
  std::string ksr = (tmp_dir_ / "test.ksr").string();
  EXPECT_FALSE(rec_.start_recording(ksr, "/nonexistent/path.sna"));
  EXPECT_EQ(rec_.state(), SessionState::IDLE);
}

// What a replay plays starts from the keys that were down when the recording
// began, whatever an earlier recording ended with.
TEST_F(SessionRecorderTest, EachRecordingStartsWithTheWholeKeyboard) {
  std::string const snap = create_fake_sna();
  std::string const ksr = (tmp_dir_ / "keys.ksr").string();
  uint8_t rows[16];
  memset(rows, 0xFF, sizeof(rows));
  rows[2] = 0xFB;  // held through both recordings
  for (int take = 0; take < 2; ++take) {
    SCOPED_TRACE(take);
    ASSERT_TRUE(rec_.start_recording(ksr, snap));
    rec_.record_keys(rows);
    rec_.record_frame_sync();
    rec_.record_keys(rows);  // nothing changed
    rec_.record_frame_sync();
    ASSERT_TRUE(rec_.stop_recording());

    std::string snap_out;
    ASSERT_TRUE(rec_.start_playback(ksr, snap_out));
    std::filesystem::remove(snap_out);
    std::vector<uint16_t> first;
    SessionEvent evt;
    while (rec_.next_event(evt)) first.push_back(evt.data);
    ASSERT_EQ(16u, first.size());
    EXPECT_EQ(0x02FB, first[2]);
    ASSERT_TRUE(rec_.advance_frame());
    EXPECT_FALSE(rec_.next_event(evt));
    rec_.stop_playback();
  }
}

TEST_F(SessionRecorderTest, PlaybackLeavesTheFileBesideTheRecordingAlone) {
  std::string const ksr = (tmp_dir_ / "demo").string();
  ASSERT_TRUE(rec_.start_recording(ksr, create_fake_sna()));
  rec_.record_frame_sync();
  ASSERT_TRUE(rec_.stop_recording());
  std::ofstream(ksr + ".sna") << "mine";
  std::string snap_out;
  ASSERT_TRUE(rec_.start_playback(ksr, snap_out));
  std::filesystem::remove(snap_out);
  std::string kept;
  std::ifstream(ksr + ".sna") >> kept;
  EXPECT_EQ("mine", kept);
}

TEST_F(SessionRecorderTest, AWriteErrorIsReportedAtStop) {
  if (!ScopedFileSizeLimit::supported()) {
    GTEST_SKIP() << "no per-process file size limit on this platform";
  }
  std::string const snap = create_fake_sna();
  std::string const ksr = (tmp_dir_ / "full.ksr").string();
  ASSERT_TRUE(rec_.start_recording(ksr, snap));
  bool ok = true;
  {
    ScopedFileSizeLimit const limit(1024);
    ASSERT_TRUE(limit.active());
    for (int i = 0; i < 20000; ++i) rec_.record_frame_sync();
    ok = rec_.stop_recording();
  }
  EXPECT_FALSE(ok);
  EXPECT_FALSE(rec_.error().empty());
  EXPECT_EQ(rec_.state(), SessionState::IDLE);

  // The next recording starts with a clean slate.
  ASSERT_TRUE(rec_.start_recording(ksr, snap));
  EXPECT_TRUE(rec_.stop_recording());
  EXPECT_TRUE(rec_.error().empty()) << rec_.error();
}

TEST_F(SessionRecorderTest, Constants) {
  EXPECT_EQ(KSR_HEADER_SIZE, 32u);
  EXPECT_EQ(KSR_VERSION, 1);
}

}  // namespace

// A start that fails leaves a file that was already there as it was.
TEST_F(SessionRecorderTest, AFailedStartKeepsTheFileThatWasThere) {
  if (!ScopedFileSizeLimit::supported()) GTEST_SKIP() << "POSIX only";
  std::string const snap = create_fake_sna();
  std::string const ksr = (tmp_dir_ / "old.ksr").string();
  std::ofstream(ksr, std::ios::binary) << "old session";
  {
    ScopedFileSizeLimit const limit(1024);
    ASSERT_TRUE(limit.active());
    EXPECT_FALSE(rec_.start_recording(ksr, snap));
  }
  EXPECT_EQ(rec_.state(), SessionState::IDLE);
  EXPECT_EQ(std::filesystem::file_size(ksr), 11u);
  ASSERT_TRUE(rec_.start_recording(ksr, snap));
  ASSERT_TRUE(rec_.stop_recording()) << rec_.error();
  EXPECT_GT(std::filesystem::file_size(ksr), 65536u);
}

// Nor does a recording that fails later.
TEST_F(SessionRecorderTest, AFailedRecordingKeepsTheFileThatWasThere) {
  if (!ScopedFileSizeLimit::supported()) GTEST_SKIP() << "POSIX only";
  std::string const snap = create_fake_sna();
  std::string const ksr = (tmp_dir_ / "old.ksr").string();
  std::ofstream(ksr, std::ios::binary) << "old session";
  ASSERT_TRUE(rec_.start_recording(ksr, snap));
  {
    ScopedFileSizeLimit const limit(1024);
    for (int i = 0; i < 20000; ++i) rec_.record_frame_sync();
    EXPECT_FALSE(rec_.stop_recording());
  }
  EXPECT_NE(rec_.error().find(".recording-"), std::string::npos);
  EXPECT_EQ(std::filesystem::file_size(ksr), 11u);
}
