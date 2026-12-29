#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "recording_file.h"
#include "recording_replies.h"

// MJPEG + PCM AVI of the machine's own output (beads-vtww).
//
// The video is the machine's canonical frame (RGB24, the same bytes `hash
// frame` hashes and `screenshot` saves), each row written twice, so a
// 768x272 frame becomes a 768x544 picture in every build. The audio is the
// board's samples, fed by the frame runner whether or not a host audio
// device is open.
//
// Threads: capture_video_frame() and capture_audio_samples() run on the frame
// runner. They only copy into buffers allocated by start() and hand them to a
// writer thread, which encodes the JPEG and writes the file: no file I/O and
// no encoding on the frame runner, and no allocation once the audio buffers
// have grown to a frame's size. When the writer falls behind (an unpaced
// machine runs hundreds of frames a second), the frame runner never waits: a
// frame with no free buffer is written as an empty video chunk, which players
// show as the previous picture, so the video keeps its length and stays in
// step with the audio. start(), stop() and the getters run on any thread.
class AviRecorder {
 public:
  // The machine's frame (subcycle::kFbWidth x kFbHeight).
  static constexpr int kDefaultSourceWidth = 768;
  static constexpr int kDefaultSourceHeight = 272;

  ~AviRecorder();

  // Start recording to `path`: the file is opened and its headers written
  // here, so a path that cannot be written fails now. A file already there
  // is replaced when the recording stops, never by a failed start. The video is
  // source_width x (2 * source_height). Returns empty string on success,
  // error message on failure.
  std::string start(const std::string& path, int quality = 85,
                    uint32_t sample_rate = 44100, uint16_t channels = 2,
                    uint16_t bits_per_sample = 16,
                    int source_width = kDefaultSourceWidth,
                    int source_height = kDefaultSourceHeight);

  // Stop recording: write what is queued, then the index, and close the
  // file. Returns the number of video frames in the file. error() says
  // afterwards whether the file is complete, truncated() whether it ended
  // early at the size limit (a complete, playable file).
  uint32_t stop();
  // stop(), and what it did, read together: the path, the frames in the
  // file, the error and the size-limit note (beads-vtww).
  RecordingStopResult stop_and_report();

  // Frame runner: one frame of tightly packed RGB24, source_width x
  // source_height as given to start().
  void capture_video_frame(const uint8_t* rgb24);

  // Frame runner: interleaved PCM samples, written before the next frame.
  void capture_audio_samples(const int16_t* samples, size_t count);

  // Lock-free: the frame runner asks this every frame.
  bool is_recording() const { return active_.load(std::memory_order_relaxed); }
  // Video frames captured so far (written or queued). Once the file has
  // stopped growing (a write failed or the size limit was reached) it is the
  // frames in the file, and it stays there.
  uint32_t frame_count() const;
  // Of those, the ones written as a repeat of the previous picture because
  // the writer was behind.
  uint32_t repeated_frames() const;
  // Bytes in the file so far.
  uint64_t bytes_written() const;
  std::string current_path() const;
  // Why the last (or current) recording's file is incomplete; empty when it
  // is fine. Kept after stop() until the next start().
  std::string error() const;
  // The file reached the size limit and ended there, complete. Kept after
  // stop() until the next start().
  bool truncated() const { return truncated_.load(std::memory_order_relaxed); }
  // The file has stopped growing (error() or truncated()); the recording
  // still has to be stopped to finish it.
  bool stopped_writing() const {
    return stopped_writing_.load(std::memory_order_relaxed);
  }

  // The largest file a recording may make: AVI 1.0 sizes are 32-bit. Tests
  // lower it; set before start().
  void set_size_limit(uint64_t bytes) { size_limit_ = bytes; }
  // Tests only: the n-th chunk written (1-based) fails after its 8-byte
  // header, as a disc that fills up mid-chunk would. 0 = never. Set before
  // start().
  void set_fail_chunk_for_test(uint32_t n) { fail_chunk_at_ = n; }

 private:
  struct Slot {
    std::vector<uint8_t> video;  // source frame, RGB24
    std::vector<int16_t> audio;  // the samples that came before it
    uint32_t repeats_before = 0;
  };
  // Half a second of pictures: a disc write may stall for a few hundred ms,
  // and a frame that finds no slot repeats the picture before it.
  static constexpr size_t kSlots = 25;

  struct IndexEntry {
    uint32_t chunk_id;
    uint32_t flags;
    uint32_t offset;
    uint32_t size;
  };

  // --- start/stop, serialised ---
  std::mutex control_mutex_;
  std::thread writer_;

  // --- shared between the frame runner and the writer, under queue_mutex_
  std::mutex queue_mutex_;
  std::condition_variable queue_cv_;
  bool accepting_ = false;  // captures are taken (cleared by stop, or by the
                            // writer once the file stops growing)
  std::vector<Slot> slots_;
  size_t head_ = 0;  // the next slot the frame runner fills
  size_t tail_ = 0;  // the next slot the writer writes
  size_t queued_ = 0;
  std::vector<int16_t> pending_audio_;
  uint32_t pending_repeats_ = 0;

  std::atomic<bool> active_{false};
  std::atomic<uint32_t> captured_frames_{0};
  std::atomic<uint32_t> repeated_frames_{0};
  std::atomic<uint64_t> bytes_{0};
  std::atomic<bool> truncated_{false};
  std::atomic<bool> stopped_writing_{false};

  // --- the writer's (and start()'s, before the writer exists) ---
  FILE* file_ = nullptr;
  RecordingFile out_;
  int quality_ = 85;
  int source_width_ = kDefaultSourceWidth;
  int source_height_ = kDefaultSourceHeight;
  uint32_t sample_rate_ = 44100;
  uint16_t channels_ = 2;
  uint16_t bits_per_sample_ = 16;
  uint32_t video_frames_ = 0;
  uint32_t audio_bytes_ = 0;
  uint64_t pos_ = 0;         // where the next write lands
  uint64_t good_end_ = 0;    // the end of the last chunk written in full
  uint32_t movi_start_ = 0;  // offset of the 'movi' fourcc
  // Where patch_sizes() writes the frame length and the frame and sample
  // counts.
  uint32_t avih_frame_us_at_ = 0;
  uint32_t avih_total_frames_at_ = 0;
  uint32_t video_scale_at_ = 0;
  uint32_t video_length_at_ = 0;
  uint32_t audio_length_at_ = 0;
  std::vector<IndexEntry> index_entries_;
  // The JPEG of the frame being written: libjpeg writes into it through a
  // destination manager of ours, so the buffer is never libjpeg's to free,
  // and it is reused (grown, never shrunk) across frames.
  std::vector<uint8_t> jpeg_;
  size_t jpeg_size_ = 0;
  std::string jpeg_error_;  // libjpeg's message for the last failed encode
  uint32_t fail_chunk_at_ = 0;
  uint32_t chunks_tried_ = 0;

  // --- read by any thread ---
  mutable std::mutex info_mutex_;
  std::string path_;
  std::string error_;

  void writer_loop();
  void write_slot(Slot& slot);
  void stop_growing();
  void write_repeats(uint32_t count);
  void write_audio_chunk(const std::vector<int16_t>& samples);
  void write_chunk(uint32_t fourcc, const uint8_t* data, uint32_t size,
                   uint32_t index_flags);
  bool fits(uint64_t chunk_bytes, size_t chunks) const;
  void finish_file();
  void salvage_file();
  bool encode_frame(const uint8_t* rgb24);

  bool write_headers();
  void write_idx1();
  uint32_t frame_us() const;
  void patch_sizes();
  void close_file();

  bool ok() const;
  // os_error: append strerror(errno) to `what`.
  void fail(const std::string& what, bool os_error = true);
  void put(const void* data, size_t size);
  void put_u16(uint16_t val);
  void put_u32(uint32_t val);
  void put_fourcc(const char* cc);
  void patch_u32(uint32_t header_offset, uint32_t val);
  bool io_failed_ = false;
  bool full_ = false;  // the size limit was reached: no more chunks
  uint64_t size_limit_ = UINT32_MAX;
};

extern AviRecorder g_avi_recorder;
