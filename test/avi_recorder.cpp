#include "avi_recorder.h"

#include <gtest/gtest.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

// A small source frame: the AVI is kWidth x (2 * kHeight).
constexpr int kWidth = 64;
constexpr int kHeight = 24;

struct Chunk {
  std::string id;
  size_t offset;  // of the payload
  uint32_t size;
};

}  // namespace

class AviRecorderTest : public ::testing::Test {
 protected:
  void SetUp() override {
    tmp_dir_ = fs::temp_directory_path() / "avi_recorder_test";
    fs::create_directories(tmp_dir_);
  }

  void TearDown() override {
    recorder_.stop();
    fs::remove_all(tmp_dir_);
  }

  std::string tmp_path(const std::string& name) {
    return (tmp_dir_ / name).string();
  }

  std::string start(const std::string& name, uint32_t rate = 44100,
                    uint16_t channels = 2, uint16_t bits = 16) {
    return recorder_.start(tmp_path(name), 85, rate, channels, bits, kWidth,
                           kHeight);
  }

  static std::vector<uint8_t> read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(f),
                                std::istreambuf_iterator<char>());
  }

  static uint16_t read_u16(const std::vector<uint8_t>& buf, size_t offset) {
    return static_cast<uint16_t>(buf[offset]) |
           (static_cast<uint16_t>(buf[offset + 1]) << 8);
  }

  static uint32_t read_u32(const std::vector<uint8_t>& buf, size_t offset) {
    return static_cast<uint32_t>(buf[offset]) |
           (static_cast<uint32_t>(buf[offset + 1]) << 8) |
           (static_cast<uint32_t>(buf[offset + 2]) << 16) |
           (static_cast<uint32_t>(buf[offset + 3]) << 24);
  }

  static bool bytes_match(const std::vector<uint8_t>& buf, size_t offset,
                          const char* str, size_t len) {
    if (offset + len > buf.size()) return false;
    return memcmp(buf.data() + offset, str, len) == 0;
  }

  // The chunks in [begin, end): their id, payload offset and size.
  static std::vector<Chunk> chunks(const std::vector<uint8_t>& buf,
                                   size_t begin, size_t end) {
    std::vector<Chunk> out;
    size_t pos = begin;
    while (pos + 8 <= end && pos + 8 <= buf.size()) {
      uint32_t const size = read_u32(buf, pos + 4);
      out.push_back({std::string(buf.begin() + static_cast<long>(pos),
                                 buf.begin() + static_cast<long>(pos) + 4),
                     pos + 8, size});
      pos += 8 + size + (size & 1);
    }
    return out;
  }

  // LIST type -> [payload begin after the type, end).
  static std::map<std::string, std::pair<size_t, size_t>> lists(
      const std::vector<uint8_t>& buf) {
    std::map<std::string, std::pair<size_t, size_t>> out;
    for (const Chunk& c : chunks(buf, 12, buf.size())) {
      if (c.id != "LIST") continue;
      std::string const type(buf.begin() + static_cast<long>(c.offset),
                             buf.begin() + static_cast<long>(c.offset) + 4);
      out[type] = {c.offset + 4, c.offset + c.size};
    }
    return out;
  }

  // The 'strh' payload offsets of the video and the audio stream.
  static std::vector<size_t> strh_offsets(const std::vector<uint8_t>& buf) {
    std::vector<size_t> out;
    for (size_t i = 0; i + 4 <= buf.size(); i++) {
      if (memcmp(buf.data() + i, "strh", 4) == 0) out.push_back(i + 8);
    }
    return out;
  }

  // A solid-colour RGB24 source frame.
  static std::vector<uint8_t> make_frame(uint8_t r, uint8_t g, uint8_t b) {
    std::vector<uint8_t> frame(static_cast<size_t>(kWidth) * kHeight * 3);
    for (size_t i = 0; i < frame.size(); i += 3) {
      frame[i] = r;
      frame[i + 1] = g;
      frame[i + 2] = b;
    }
    return frame;
  }

  AviRecorder recorder_;
  fs::path tmp_dir_;
};

// === Tests that work regardless of HAS_LIBJPEG ===

#ifndef HAS_LIBJPEG

TEST_F(AviRecorderTest, StartReturnsErrorWithoutLibjpeg) {
  auto err = start("test.avi");
  EXPECT_FALSE(err.empty());
  EXPECT_NE(err.find("libjpeg"), std::string::npos);
  EXPECT_FALSE(recorder_.is_recording());
}

#else  // HAS_LIBJPEG

TEST_F(AviRecorderTest, StartAndStopLifecycle) {
  EXPECT_FALSE(recorder_.is_recording());
  EXPECT_EQ(recorder_.frame_count(), 0u);
  EXPECT_TRUE(recorder_.current_path().empty());

  auto err = start("lifecycle.avi");
  ASSERT_TRUE(err.empty()) << "start failed: " << err;
  EXPECT_TRUE(recorder_.is_recording());
  EXPECT_EQ(recorder_.current_path(), tmp_path("lifecycle.avi"));
  EXPECT_EQ(recorder_.frame_count(), 0u);

  uint32_t frames = recorder_.stop();
  EXPECT_EQ(frames, 0u);
  EXPECT_FALSE(recorder_.is_recording());
  EXPECT_TRUE(recorder_.current_path().empty());
  EXPECT_TRUE(recorder_.error().empty()) << recorder_.error();
}

TEST_F(AviRecorderTest, DoubleStartReturnsError) {
  ASSERT_TRUE(start("double1.avi").empty());
  auto err2 = start("double2.avi");
  EXPECT_FALSE(err2.empty());
  EXPECT_NE(err2.find("already recording"), std::string::npos);
  recorder_.stop();
}

TEST_F(AviRecorderTest, StopWithoutStartReturnsZero) {
  EXPECT_FALSE(recorder_.is_recording());
  EXPECT_EQ(recorder_.stop(), 0u);
}

TEST_F(AviRecorderTest, StartWithInvalidPathReturnsError) {
  auto err = recorder_.start("/nonexistent_dir_xyz/test.avi");
  EXPECT_FALSE(err.empty());
  EXPECT_FALSE(recorder_.is_recording());
}

TEST_F(AviRecorderTest, RiffHeaderMagic) {
  ASSERT_TRUE(start("magic.avi").empty());
  recorder_.stop();

  auto data = read_file(tmp_path("magic.avi"));
  ASSERT_GE(data.size(), 12u);
  EXPECT_TRUE(bytes_match(data, 0, "RIFF", 4));
  EXPECT_TRUE(bytes_match(data, 8, "AVI ", 4));
  EXPECT_EQ(read_u32(data, 4), data.size() - 8);
}

TEST_F(AviRecorderTest, HasValidStreamHeaders) {
  ASSERT_TRUE(start("streams.avi").empty());
  recorder_.stop();

  auto data = read_file(tmp_path("streams.avi"));
  bool found_vids = false;
  bool found_mjpg = false;
  bool found_auds = false;
  for (size_t i = 0; i + 4 <= data.size(); i++) {
    if (memcmp(data.data() + i, "vids", 4) == 0) found_vids = true;
    if (memcmp(data.data() + i, "MJPG", 4) == 0) found_mjpg = true;
    if (memcmp(data.data() + i, "auds", 4) == 0) found_auds = true;
  }
  EXPECT_TRUE(found_vids) << "Video stream header 'vids' not found";
  EXPECT_TRUE(found_mjpg) << "MJPG codec identifier not found";
  EXPECT_TRUE(found_auds) << "Audio stream header 'auds' not found";
}

// The picture is the source frame with each row twice.
TEST_F(AviRecorderTest, PictureIsTheSourceWithRowsDoubled) {
  ASSERT_TRUE(start("size.avi").empty());
  recorder_.stop();

  auto data = read_file(tmp_path("size.avi"));
  // avih.dwWidth / dwHeight
  EXPECT_EQ(read_u32(data, 64), static_cast<uint32_t>(kWidth));
  EXPECT_EQ(read_u32(data, 68), static_cast<uint32_t>(kHeight * 2));
}

TEST_F(AviRecorderTest, AudioStreamFormatIsPCM) {
  ASSERT_TRUE(start("pcm.avi", 44100, 2, 16).empty());
  recorder_.stop();

  auto data = read_file(tmp_path("pcm.avi"));
  int strf_count = 0;
  size_t audio_strf_offset = 0;
  for (size_t i = 0; i + 4 <= data.size(); i++) {
    if (memcmp(data.data() + i, "strf", 4) == 0) {
      strf_count++;
      if (strf_count == 2) {
        audio_strf_offset = i + 8;  // skip "strf" + size field
        break;
      }
    }
  }
  ASSERT_GT(strf_count, 1) << "Could not find audio strf chunk";
  ASSERT_LT(audio_strf_offset + 18, data.size());

  EXPECT_EQ(read_u16(data, audio_strf_offset), 1u);           // PCM
  EXPECT_EQ(read_u16(data, audio_strf_offset + 2), 2u);       // channels
  EXPECT_EQ(read_u32(data, audio_strf_offset + 4), 44100u);   // rate
  EXPECT_EQ(read_u32(data, audio_strf_offset + 8), 176400u);  // byte rate
  EXPECT_EQ(read_u16(data, audio_strf_offset + 12), 4u);      // align
  EXPECT_EQ(read_u16(data, audio_strf_offset + 14), 16u);     // bits
}

// stop() writes the frame and sample counts into dwTotalFrames and each
// stream's dwLength, and leaves dwScale/dwRate alone (they used to be
// overwritten by the counts, so a player saw 1 fps and no duration).
TEST_F(AviRecorderTest, StreamHeadersCarryTheLengths) {
  ASSERT_TRUE(start("lengths.avi", 44100, 2, 16).empty());
  auto frame = make_frame(10, 20, 30);
  std::vector<int16_t> samples(882 * 2, 100);
  for (int i = 0; i < 3; i++) {
    recorder_.capture_audio_samples(samples.data(), samples.size());
    recorder_.capture_video_frame(frame.data());
  }
  EXPECT_EQ(recorder_.stop(), 3u);
  EXPECT_TRUE(recorder_.error().empty()) << recorder_.error();

  auto data = read_file(tmp_path("lengths.avi"));
  EXPECT_EQ(read_u32(data, 48), 3u);  // avih.dwTotalFrames
  auto strh = strh_offsets(data);
  ASSERT_EQ(strh.size(), 2u);
  // strh: fccType 0, fccHandler 4, dwFlags 8, wPriority/wLanguage 12,
  // dwInitialFrames 16, dwScale 20, dwRate 24, dwStart 28, dwLength 32.
  EXPECT_EQ(read_u32(data, strh[0] + 20), 1u);   // video dwScale
  EXPECT_EQ(read_u32(data, strh[0] + 24), 50u);  // video dwRate
  EXPECT_EQ(read_u32(data, strh[0] + 32), 3u);   // video dwLength
  EXPECT_EQ(read_u32(data, strh[1] + 20), 4u);   // audio dwScale
  EXPECT_EQ(read_u32(data, strh[1] + 24), 176400u);
  EXPECT_EQ(read_u32(data, strh[1] + 32), 3u * 882u);  // sample frames
}

TEST_F(AviRecorderTest, VideoFrameCaptureIncrementsCount) {
  ASSERT_TRUE(start("frames.avi").empty());
  auto frame = make_frame(255, 0, 0);
  recorder_.capture_video_frame(frame.data());
  EXPECT_EQ(recorder_.frame_count(), 1u);
  recorder_.capture_video_frame(frame.data());
  EXPECT_EQ(recorder_.frame_count(), 2u);
  recorder_.capture_video_frame(frame.data());
  EXPECT_EQ(recorder_.frame_count(), 3u);
  EXPECT_EQ(recorder_.stop(), 3u);
}

TEST_F(AviRecorderTest, BytesWrittenCountsHeaders) {
  ASSERT_TRUE(start("bytes.avi").empty());
  EXPECT_GT(recorder_.bytes_written(), 0u);  // headers written by start()
  recorder_.stop();
}

TEST_F(AviRecorderTest, DestructorFinalizesFile) {
  std::string path = tmp_path("destructor.avi");
  {
    AviRecorder local_rec;
    ASSERT_TRUE(
        local_rec.start(path, 85, 44100, 2, 16, kWidth, kHeight).empty());
    auto frame = make_frame(0, 0, 255);
    local_rec.capture_video_frame(frame.data());
    // Destructor should call stop() and finalize the file
  }

  auto data = read_file(path);
  ASSERT_GE(data.size(), 12u);
  EXPECT_TRUE(bytes_match(data, 0, "RIFF", 4));
  EXPECT_TRUE(bytes_match(data, 8, "AVI ", 4));
  EXPECT_EQ(read_u32(data, 4), static_cast<uint32_t>(data.size() - 8));
}

// Audio comes before the frame it was fed before, every chunk is in the
// index at its offset from the 'movi' fourcc, and nothing is lost.
TEST_F(AviRecorderTest, ChunksAreInOrderAndIndexed) {
  ASSERT_TRUE(start("index.avi").empty());
  auto frame = make_frame(128, 128, 128);
  std::vector<int16_t> samples(1024, 0x1234);
  recorder_.capture_audio_samples(samples.data(), samples.size());
  recorder_.capture_video_frame(frame.data());
  recorder_.capture_audio_samples(samples.data(), samples.size());
  recorder_.capture_video_frame(frame.data());
  recorder_.capture_audio_samples(samples.data(), 6);  // after the last frame
  recorder_.stop();

  auto data = read_file(tmp_path("index.avi"));
  auto list = lists(data);
  ASSERT_TRUE(list.count("movi"));
  size_t const movi_fourcc = list["movi"].first - 4;
  auto movi = chunks(data, list["movi"].first, list["movi"].second);
  std::vector<std::string> ids;
  for (const Chunk& c : movi) ids.push_back(c.id);
  EXPECT_EQ(ids,
            (std::vector<std::string>{"01wb", "00dc", "01wb", "00dc", "01wb"}));
  EXPECT_EQ(movi[0].size, 2048u);
  EXPECT_EQ(movi[4].size, 12u);
  EXPECT_TRUE(bytes_match(data, movi[1].offset, "\xFF\xD8", 2));  // JPEG SOI

  // idx1 follows movi
  size_t const idx1 = list["movi"].second;
  ASSERT_TRUE(bytes_match(data, idx1, "idx1", 4));
  ASSERT_EQ(read_u32(data, idx1 + 4), movi.size() * 16);
  for (size_t i = 0; i < movi.size(); i++) {
    size_t const entry = idx1 + 8 + i * 16;
    EXPECT_TRUE(bytes_match(data, entry, movi[i].id.c_str(), 4)) << i;
    EXPECT_EQ(read_u32(data, entry + 8), movi[i].offset - 8 - movi_fourcc) << i;
    EXPECT_EQ(read_u32(data, entry + 12), movi[i].size) << i;
  }
}

// However far the writer falls behind, every captured frame is a video
// chunk: the ones with no free buffer are empty (a repeat of the previous
// picture), so the video keeps its length beside the audio.
TEST_F(AviRecorderTest, EveryCapturedFrameIsAVideoChunk) {
  ASSERT_TRUE(start("burst.avi").empty());
  auto frame = make_frame(1, 2, 3);
  constexpr uint32_t kFrames = 200;
  for (uint32_t i = 0; i < kFrames; i++) {
    recorder_.capture_video_frame(frame.data());
  }
  uint32_t const repeated = recorder_.repeated_frames();
  EXPECT_EQ(recorder_.stop(), kFrames);
  EXPECT_TRUE(recorder_.error().empty()) << recorder_.error();

  auto data = read_file(tmp_path("burst.avi"));
  auto list = lists(data);
  uint32_t video = 0;
  uint32_t empty = 0;
  for (const Chunk& c : chunks(data, list["movi"].first, list["movi"].second)) {
    if (c.id != "00dc") continue;
    video++;
    if (c.size == 0) empty++;
  }
  EXPECT_EQ(video, kFrames);
  EXPECT_EQ(empty, repeated);
  EXPECT_EQ(read_u32(data, 48), kFrames);  // avih.dwTotalFrames
}

// A recording that reaches the AVI's size limit ends there: a complete,
// playable file, reported as truncated (not as an error). From then on no
// capture is taken or encoded, and the frame count is the frames in the file.
TEST_F(AviRecorderTest, SizeLimitEndsTheFileCleanly) {
  recorder_.set_size_limit(4096);
  ASSERT_TRUE(start("limit.avi").empty());
  std::vector<int16_t> samples(400, 7);  // 800 bytes a chunk
  auto frame = make_frame(5, 5, 5);
  for (int i = 0; i < 10 && !recorder_.stopped_writing(); i++) {
    recorder_.capture_audio_samples(samples.data(), samples.size());
    recorder_.capture_video_frame(frame.data());
  }
  // The writer stops the file on its own thread; wait for it by stopping.
  uint32_t const frames = recorder_.stop();
  EXPECT_TRUE(recorder_.error().empty()) << recorder_.error();
  EXPECT_TRUE(recorder_.truncated());

  auto data = read_file(tmp_path("limit.avi"));
  EXPECT_LE(data.size(), 4096u);
  EXPECT_EQ(read_u32(data, 4), data.size() - 8);
  auto list = lists(data);
  ASSERT_TRUE(list.count("movi"));
  size_t const idx1 = list["movi"].second;
  ASSERT_TRUE(bytes_match(data, idx1, "idx1", 4));
  auto movi = chunks(data, list["movi"].first, list["movi"].second);
  EXPECT_EQ(read_u32(data, idx1 + 4), movi.size() * 16);
  uint32_t video = 0;
  for (const Chunk& c : movi) video += c.id == "00dc" ? 1 : 0;
  EXPECT_EQ(read_u32(data, 48), video);  // avih.dwTotalFrames
  EXPECT_EQ(frames, video);              // what stop() reports is in the file
}

// Once the file has stopped growing, captures are refused and the count
// holds at the frames written.
TEST_F(AviRecorderTest, CapturesStopWhenTheFileStopsGrowing) {
  recorder_.set_size_limit(2048);
  ASSERT_TRUE(start("held.avi").empty());
  auto frame = make_frame(1, 2, 3);
  std::vector<int16_t> samples(2000, 3);  // 4000 bytes: over the limit
  recorder_.capture_audio_samples(samples.data(), samples.size());
  recorder_.capture_video_frame(frame.data());
  // The writer reaches the limit on the first chunk; stop() waits for it.
  EXPECT_EQ(recorder_.stop(), 0u);
  EXPECT_TRUE(recorder_.truncated());
  EXPECT_TRUE(recorder_.stopped_writing());
}

TEST_F(AviRecorderTest, StatusReportsCorrectValues) {
  EXPECT_FALSE(recorder_.is_recording());
  EXPECT_TRUE(recorder_.current_path().empty());
  EXPECT_EQ(recorder_.frame_count(), 0u);
  EXPECT_EQ(recorder_.bytes_written(), 0u);

  ASSERT_TRUE(start("status.avi").empty());
  EXPECT_TRUE(recorder_.is_recording());
  EXPECT_EQ(recorder_.current_path(), tmp_path("status.avi"));

  auto frame = make_frame(100, 100, 100);
  recorder_.capture_video_frame(frame.data());
  EXPECT_EQ(recorder_.frame_count(), 1u);
  EXPECT_GT(recorder_.bytes_written(), 0u);

  recorder_.stop();
  EXPECT_FALSE(recorder_.is_recording());
  EXPECT_TRUE(recorder_.current_path().empty());
}

TEST_F(AviRecorderTest, CaptureWhenNotRecordingIsIgnored) {
  auto frame = make_frame(1, 1, 1);
  std::vector<int16_t> samples(16, 1);
  recorder_.capture_video_frame(frame.data());
  recorder_.capture_audio_samples(samples.data(), samples.size());
  EXPECT_EQ(recorder_.frame_count(), 0u);
}

#ifdef __linux__
// A file that cannot be written is reported, not swallowed.
TEST_F(AviRecorderTest, WriteFailureIsReported) {
  if (!fs::exists("/dev/full")) GTEST_SKIP() << "no /dev/full";
  // start() fails when its header patching flushes; otherwise stop() does.
  std::string const err =
      recorder_.start("/dev/full", 85, 44100, 2, 16, kWidth, kHeight);
  if (!err.empty()) {
    EXPECT_NE(err.find("cannot write"), std::string::npos) << err;
    EXPECT_FALSE(recorder_.is_recording());
    return;
  }
  auto frame = make_frame(9, 9, 9);
  recorder_.capture_video_frame(frame.data());
  recorder_.stop();
  EXPECT_FALSE(recorder_.error().empty());
}
#endif

#endif  // HAS_LIBJPEG
