#include "avi_recorder.h"

#include <gtest/gtest.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "file_size_limit.h"

#ifdef HAS_LIBJPEG
#include <cstdio>
extern "C" {
#include <jpeglib.h>
}
#endif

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
// stream's dwLength; the counts stay out of dwScale and dwRate (they used to
// be written there, so a player saw 1 fps and no duration).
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
  EXPECT_EQ(read_u32(data, strh[0] + 20), 20000u);    // video dwScale
  EXPECT_EQ(read_u32(data, strh[0] + 24), 1000000u);  // video dwRate
  EXPECT_EQ(read_u32(data, strh[0] + 32), 3u);        // video dwLength
  EXPECT_EQ(read_u32(data, strh[1] + 20), 4u);        // audio dwScale
  EXPECT_EQ(read_u32(data, strh[1] + 24), 176400u);
  EXPECT_EQ(read_u32(data, strh[1] + 32), 3u * 882u);  // sample frames
}

// The pictures last as long as the sound recorded with them, or the two drift
// apart: a standard CPC frame is 19968 us, not the 20000 of 50 fps.
TEST_F(AviRecorderTest, PicturesLastAsLongAsTheSound) {
  struct Case {
    const char* name;
    uint32_t frames;
    size_t pairs;  // of samples, over all the frames
    uint32_t frame_us;
  };
  for (Case const& c : {
           Case{"silent.avi", 5, 0, 19968},  // no sound to go by
           Case{"standard.avi", 500, 440295, 19968},
           Case{"short.avi", 100, 70560, 16000},  // 250-line frames
           Case{"scrap.avi", 5, 100, 19968},      // sound for no frame at all
       }) {
    SCOPED_TRACE(c.name);
    ASSERT_TRUE(start(c.name, 44100, 2, 16).empty());
    auto frame = make_frame(10, 20, 30);
    std::vector<int16_t> samples(c.pairs * 2, 100);
    if (!samples.empty())
      recorder_.capture_audio_samples(samples.data(), samples.size());
    // A dropped picture still takes its time, and costs the test none.
    for (uint32_t i = 0; i < c.frames; i++)
      recorder_.capture_video_frame(frame.data());
    EXPECT_EQ(recorder_.stop(), c.frames);
    auto data = read_file(tmp_path(c.name));
    EXPECT_EQ(read_u32(data, 32), c.frame_us);  // avih.dwMicroSecPerFrame
    auto strh = strh_offsets(data);
    ASSERT_EQ(strh.size(), 2u);
    EXPECT_EQ(read_u32(data, strh[0] + 20), c.frame_us);
    EXPECT_EQ(read_u32(data, strh[0] + 24), 1000000u);
  }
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

namespace {
// The first picture of an AVI the recorder wrote, decoded to RGB24.
struct Decoded {
  int width = 0;
  int height = 0;
  std::vector<uint8_t> rgb;
};

Decoded decode_jpeg(const uint8_t* data, size_t size) {
  Decoded out;
  jpeg_decompress_struct cinfo;
  jpeg_error_mgr jerr;
  cinfo.err = jpeg_std_error(&jerr);
  jpeg_create_decompress(&cinfo);
  jpeg_mem_src(&cinfo, data, static_cast<unsigned long>(size));
  jpeg_read_header(&cinfo, TRUE);
  cinfo.out_color_space = JCS_RGB;
  jpeg_start_decompress(&cinfo);
  out.width = static_cast<int>(cinfo.output_width);
  out.height = static_cast<int>(cinfo.output_height);
  out.rgb.resize(static_cast<size_t>(out.width) * out.height * 3);
  while (cinfo.output_scanline < cinfo.output_height) {
    JSAMPROW row = out.rgb.data() +
                   (static_cast<size_t>(cinfo.output_scanline) * out.width * 3);
    jpeg_read_scanlines(&cinfo, &row, 1);
  }
  jpeg_finish_decompress(&cinfo);
  jpeg_destroy_decompress(&cinfo);
  return out;
}
}  // namespace

// Decoded, the picture is the source frame with each row twice, in R, G, B
// order. Four bands of eight source rows, each one flat colour, so JPEG's
// loss stays inside a small tolerance away from the band edges.
TEST_F(AviRecorderTest, PictureDecodesToTheSourceRowsDoubledInRgbOrder) {
  constexpr int kW = 32;
  constexpr int kH = 32;
  struct Rgb {
    int r, g, b;
  };
  Rgb const bands[4] = {
      {220, 30, 30}, {30, 200, 40}, {40, 40, 210}, {230, 220, 40}};
  std::vector<uint8_t> frame(static_cast<size_t>(kW) * kH * 3);
  for (int y = 0; y < kH; y++) {
    for (int x = 0; x < kW; x++) {
      size_t const i = (static_cast<size_t>(y) * kW + x) * 3;
      frame[i] = static_cast<uint8_t>(bands[y / 8].r);
      frame[i + 1] = static_cast<uint8_t>(bands[y / 8].g);
      frame[i + 2] = static_cast<uint8_t>(bands[y / 8].b);
    }
  }
  ASSERT_TRUE(recorder_.start(tmp_path("decode.avi"), 95, 44100, 2, 16, kW, kH)
                  .empty());
  recorder_.capture_video_frame(frame.data());
  recorder_.stop();

  auto data = read_file(tmp_path("decode.avi"));
  auto list = lists(data);
  auto movi = chunks(data, list["movi"].first, list["movi"].second);
  ASSERT_EQ(movi.size(), 1u);
  Decoded const pic = decode_jpeg(data.data() + movi[0].offset, movi[0].size);
  ASSERT_EQ(pic.width, kW);
  ASSERT_EQ(pic.height, kH * 2);
  auto px = [&](int x, int y, int c) {
    return static_cast<int>(pic.rgb[(static_cast<size_t>(y) * kW + x) * 3 +
                                    static_cast<size_t>(c)]);
  };
  for (int k = 0; k < kH; k++) {
    // The decoder's chroma upsampling blends across a band's edge, so the
    // first and last source row of each band are left out.
    if (k % 8 == 0 || k % 8 == 7) continue;
    for (int x = 0; x < kW; x++) {
      for (int c = 0; c < 3; c++) {
        // Rows 2k and 2k+1 are source row k: the same pixels.
        EXPECT_NEAR(px(x, 2 * k, c), px(x, (2 * k) + 1, c), 6)
            << "row " << k << " x " << x << " channel " << c;
      }
    }
  }
  // Each band is 16 output rows of its colour, channel by channel: near its
  // top, middle and bottom (an undoubled picture would put the next band's
  // colour at row 13).
  for (int band = 0; band < 4; band++) {
    for (int dy : {3, 8, 12}) {
      int const y = (band * 16) + dy;
      EXPECT_NEAR(px(kW / 2, y, 0), bands[band].r, 24)
          << "band " << band << " row " << y;
      EXPECT_NEAR(px(kW / 2, y, 1), bands[band].g, 24)
          << "band " << band << " row " << y;
      EXPECT_NEAR(px(kW / 2, y, 2), bands[band].b, 24)
          << "band " << band << " row " << y;
    }
  }
}

// A picture libjpeg refuses (wider than its 65500-pixel limit) fails the
// recording with libjpeg's own reason, instead of exit() from inside
// libjpeg: the process goes on, the file is finished, and the recorder
// starts again.
TEST_F(AviRecorderTest, AnEncodeErrorFailsTheRecordingWithLibjpegsReason) {
  constexpr int kTooWide = 65501;
  std::vector<uint8_t> frame(static_cast<size_t>(kTooWide) * 3, 0x40);
  ASSERT_TRUE(
      recorder_.start(tmp_path("toowide.avi"), 85, 44100, 2, 16, kTooWide, 1)
          .empty());
  std::vector<int16_t> samples(64, 5);
  recorder_.capture_audio_samples(samples.data(), samples.size());
  recorder_.capture_video_frame(frame.data());
  auto const r = recorder_.stop_and_report();
  EXPECT_TRUE(r.was_recording);
  EXPECT_NE(r.error.find("cannot encode the picture: "), std::string::npos)
      << r.error;
  EXPECT_NE(r.error.find("65500"), std::string::npos) << r.error;
  EXPECT_EQ(r.error.find("I/O error"), std::string::npos) << r.error;
  EXPECT_TRUE(recorder_.stopped_writing());
  EXPECT_EQ(r.count, 0u);

  auto data = read_file(tmp_path("toowide.avi"));
  ASSERT_GE(data.size(), 12u);
  EXPECT_EQ(read_u32(data, 4), data.size() - 8);
  auto list = lists(data);
  ASSERT_TRUE(list.count("movi"));
  EXPECT_TRUE(bytes_match(data, list["movi"].second, "idx1", 4));

  EXPECT_TRUE(start("after.avi").empty());
  recorder_.stop();
  EXPECT_TRUE(recorder_.error().empty()) << recorder_.error();
}

// A write that fails mid-recording (the disc fills up inside a chunk) stops
// the file growing; the chunks that landed are kept and the file is finished
// best effort: an index of them where the failed chunk began, and the sizes
// and counts in the headers. The error is the failed write's.
TEST_F(AviRecorderTest, AWriteFailureLeavesAPlayableFileOfWhatLanded) {
  recorder_.set_fail_chunk_for_test(3);  // frame 2's audio chunk
  ASSERT_TRUE(start("fails.avi").empty());
  auto frame = make_frame(60, 70, 80);
  std::vector<int16_t> samples(882 * 2, 9);
  for (int i = 0; i < 4; i++) {
    recorder_.capture_audio_samples(samples.data(), samples.size());
    recorder_.capture_video_frame(frame.data());
  }
  auto const r = recorder_.stop_and_report();
  EXPECT_NE(r.error.find("cannot write"), std::string::npos) << r.error;
  EXPECT_TRUE(recorder_.stopped_writing());
  EXPECT_FALSE(r.truncated);
  EXPECT_EQ(r.count, 1u);  // frame 1 landed, frame 2 did not

  auto data = read_file(tmp_path("fails.avi"));
  EXPECT_EQ(read_u32(data, 4), data.size() - 8);
  auto list = lists(data);
  ASSERT_TRUE(list.count("movi"));
  auto movi = chunks(data, list["movi"].first, list["movi"].second);
  ASSERT_EQ(movi.size(), 2u);  // frame 1's audio and picture
  EXPECT_EQ(movi[0].id, "01wb");
  EXPECT_EQ(movi[1].id, "00dc");
  size_t const idx1 = list["movi"].second;
  ASSERT_TRUE(bytes_match(data, idx1, "idx1", 4));
  EXPECT_EQ(read_u32(data, idx1 + 4), 32u);
  EXPECT_EQ(idx1 + 8 + 32, data.size());
  EXPECT_EQ(read_u32(data, 48), 1u);  // avih.dwTotalFrames
  auto strh = strh_offsets(data);
  ASSERT_EQ(strh.size(), 2u);
  EXPECT_EQ(read_u32(data, strh[0] + 32), 1u);    // video dwLength
  EXPECT_EQ(read_u32(data, strh[1] + 32), 882u);  // audio dwLength

  recorder_.set_fail_chunk_for_test(0);
  EXPECT_TRUE(start("again.avi").empty());
  recorder_.stop();
  EXPECT_TRUE(recorder_.error().empty()) << recorder_.error();
}

#ifndef _WIN32  // an open file keeps its name there
// The file is moved away while it is recorded and another one takes the name:
// nothing is repaired in that one after a failed write.
TEST_F(AviRecorderTest, AFailedRecordingLeavesAFileThatTookItsNameAlone) {
  recorder_.set_fail_chunk_for_test(3);
  ASSERT_TRUE(start("taken.avi").empty());
  auto frame = make_frame(60, 70, 80);
  recorder_.capture_video_frame(frame.data());
  std::filesystem::rename(tmp_path("taken.avi"), tmp_path("moved.avi"));
  std::string const other(200000, 'o');
  std::ofstream(tmp_path("taken.avi"), std::ios::binary) << other;
  for (int i = 0; i < 4; i++) recorder_.capture_video_frame(frame.data());
  auto const r = recorder_.stop_and_report();
  EXPECT_NE(r.error.find("cannot write"), std::string::npos) << r.error;
  EXPECT_NE(r.error.find("the file is gone"), std::string::npos) << r.error;
  auto const data = read_file(tmp_path("taken.avi"));
  EXPECT_EQ(other, std::string(data.begin(), data.end()));
}
#endif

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

// A start that fails leaves a file that was already there as it was, and
// nothing beside it.
TEST_F(AviRecorderTest, AFailedStartKeepsTheFileThatWasThere) {
  if (!ScopedFileSizeLimit::supported()) GTEST_SKIP() << "POSIX only";
  std::ofstream(tmp_path("holiday.avi"), std::ios::binary) << "old video";
  std::string err;
  {
    ScopedFileSizeLimit const limit(16);
    ASSERT_TRUE(limit.active());
    err = start("holiday.avi");
  }
  ASSERT_FALSE(err.empty());
  EXPECT_FALSE(recorder_.is_recording());
  auto const kept = read_file(tmp_path("holiday.avi"));
  EXPECT_EQ(std::string(kept.begin(), kept.end()), "old video");
  EXPECT_EQ(std::distance(fs::directory_iterator(tmp_dir_), {}), 1);
}

TEST_F(AviRecorderTest, AFinishedRecordingReplacesTheFileThatWasThere) {
  std::ofstream(tmp_path("again.avi"), std::ios::binary) << "old video";
  ASSERT_TRUE(start("again.avi").empty());
  auto frame = make_frame(1, 2, 3);
  recorder_.capture_video_frame(frame.data());
  EXPECT_EQ(fs::file_size(tmp_path("again.avi")), 9u);
  auto const r = recorder_.stop_and_report();
  EXPECT_TRUE(r.error.empty()) << r.error;
  EXPECT_EQ(r.path, tmp_path("again.avi"));
  auto const data = read_file(tmp_path("again.avi"));
  EXPECT_TRUE(bytes_match(data, 0, "RIFF", 4));
  EXPECT_EQ(std::distance(fs::directory_iterator(tmp_dir_), {}), 1);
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
