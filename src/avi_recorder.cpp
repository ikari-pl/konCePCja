#include "avi_recorder.h"

#include <algorithm>
#include <cerrno>
#include <csetjmp>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>
#include <system_error>

#ifdef HAS_LIBJPEG
extern "C" {
// clang-format off: jpeglib.h needs <cstdio> first, jerror.h needs jpeglib.h
#include <jpeglib.h>
#include <jerror.h>
// clang-format on
}
#endif

AviRecorder g_avi_recorder;

namespace {

// AVI chunk IDs used for index entries (little-endian)
constexpr uint32_t FOURCC_00dc = 0x63643030;  // "00dc" - video data chunk
constexpr uint32_t FOURCC_01wb = 0x62773130;  // "01wb" - audio data chunk

constexpr uint32_t AVIF_HASINDEX = 0x00000010;
constexpr uint32_t AVIIF_KEYFRAME = 0x00000010;
// The video's time base is the microsecond. A standard CPC frame is 312
// lines of 64 us, so 50.08 frames a second, not 50.
constexpr uint32_t kVideoRate = 1000000;
constexpr uint32_t kFrameUs = 312 * 64;
// Every field patch_u32() rewrites lies in the headers, before 'movi'.
constexpr uint32_t kMaxHeaderOffset = 4096;

// A seek to any position in the file, past 2 GiB too (`long` is 32 bits on
// Windows). Only the salvage after a failed write needs one.
int seek_to(FILE* f, uint64_t pos) {
#ifdef _WIN32
  return _fseeki64(f, static_cast<__int64>(pos), SEEK_SET);
#else
  return fseeko(f, static_cast<off_t>(pos), SEEK_SET);
#endif
}

bool write_le_u32(FILE* f, uint32_t val) {
  uint8_t const b[4] = {static_cast<uint8_t>(val & 0xff),
                        static_cast<uint8_t>((val >> 8) & 0xff),
                        static_cast<uint8_t>((val >> 16) & 0xff),
                        static_cast<uint8_t>((val >> 24) & 0xff)};
  return fwrite(b, 1, sizeof(b), f) == sizeof(b);
}

}  // namespace

// Every exit that cleans up stops the recorders first (doCleanUp(),
// beads-vtww); quitNow() ends in _exit(), so this destructor runs only for
// recorders that are not the global one (tests).
AviRecorder::~AviRecorder() { stop(); }

std::string AviRecorder::start(const std::string& path, int quality,
                               uint32_t sample_rate, uint16_t channels,
                               uint16_t bits_per_sample, int source_width,
                               int source_height) {
#ifndef HAS_LIBJPEG
  (void)path;
  (void)quality;
  (void)sample_rate;
  (void)channels;
  (void)bits_per_sample;
  (void)source_width;
  (void)source_height;
  return "AVI recording requires libjpeg (not found at build time)";
#else
  std::scoped_lock const control(control_mutex_);
  if (writer_.joinable()) {
    return "already recording";
  }
  if (source_width <= 0 || source_height <= 0) {
    return "bad frame size";
  }

  file_ = out_.open(path);
  if (!file_) {
    return std::string("cannot open file: ") + strerror(errno);
  }
  {
    std::scoped_lock const info(info_mutex_);
    path_ = path;
    error_.clear();
  }
  quality_ = std::clamp(quality, 1, 100);
  source_width_ = source_width;
  source_height_ = source_height;
  sample_rate_ = sample_rate;
  channels_ = channels;
  bits_per_sample_ = bits_per_sample;
  video_frames_ = 0;
  audio_bytes_ = 0;
  pos_ = 0;
  good_end_ = 0;
  movi_start_ = 0;
  chunks_tried_ = 0;
  jpeg_error_.clear();
  io_failed_ = false;
  full_ = false;
  index_entries_.clear();
  captured_frames_.store(0);
  repeated_frames_.store(0);
  truncated_.store(false);
  stopped_writing_.store(false);

  if (!write_headers()) {
    std::string const why = error();
    close_file();
    out_.discard();
    std::scoped_lock const info(info_mutex_);
    path_.clear();
    return why;
  }
  good_end_ = pos_;
  bytes_.store(pos_);

  // Allocated here, published under the lock: the frame runner never waits
  // for the allocation.
  std::vector<Slot> slots(kSlots);
  for (Slot& slot : slots) {
    slot.video.resize(static_cast<size_t>(source_width) * source_height * 3);
  }
  {
    std::scoped_lock const queue(queue_mutex_);
    slots_.swap(slots);
    head_ = tail_ = queued_ = 0;
    pending_audio_.clear();
    pending_repeats_ = 0;
    accepting_ = true;
  }
  try {
    writer_ = std::thread([this] { writer_loop(); });
  } catch (const std::system_error& e) {
    {
      std::scoped_lock const queue(queue_mutex_);
      accepting_ = false;
      slots_.clear();
    }
    close_file();
    out_.discard();
    std::scoped_lock const info(info_mutex_);
    path_.clear();
    return std::string("cannot start the writer thread: ") + e.what();
  }
  active_.store(true);
  return "";
#endif
}

uint32_t AviRecorder::stop() {
  return static_cast<uint32_t>(stop_and_report().count);
}

RecordingStopResult AviRecorder::stop_and_report() {
  std::scoped_lock const control(control_mutex_);
  RecordingStopResult result;
  if (!writer_.joinable()) {
    return result;
  }
  active_.store(false);
  {
    std::scoped_lock const queue(queue_mutex_);
    accepting_ = false;
  }
  queue_cv_.notify_all();
  writer_.join();  // it writes what is queued, the index, and closes the file

  // The writer is gone: what it wrote is what the file holds.
  uint32_t const frames = video_frames_;
  captured_frames_.store(0);
  repeated_frames_.store(0);
  bytes_.store(0);
  {
    std::scoped_lock const queue(queue_mutex_);
    slots_.clear();
    pending_audio_ = std::vector<int16_t>();
  }
  index_entries_ = std::vector<IndexEntry>();
  result.was_recording = true;
  result.count = frames;
  result.truncated = truncated();
  {
    std::scoped_lock const info(info_mutex_);
    result.path = path_;
    result.error = error_;
    path_.clear();
  }
  return result;
}

void AviRecorder::capture_video_frame(const uint8_t* rgb24) {
  if (!is_recording() || stopped_writing() || rgb24 == nullptr) return;
  std::scoped_lock const queue(queue_mutex_);
  if (!accepting_) return;
  captured_frames_.fetch_add(1, std::memory_order_relaxed);
  if (queued_ == kSlots) {
    // The writer is behind: this frame shows the previous picture.
    ++pending_repeats_;
    repeated_frames_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  Slot& slot = slots_[head_];
  std::memcpy(slot.video.data(), rgb24, slot.video.size());
  // The slot's audio was emptied by the writer; swapping keeps both
  // buffers' capacity, so nothing is allocated once they have grown.
  slot.audio.swap(pending_audio_);
  pending_audio_.clear();
  slot.repeats_before = pending_repeats_;
  pending_repeats_ = 0;
  head_ = (head_ + 1) % kSlots;
  ++queued_;
  queue_cv_.notify_one();
}

void AviRecorder::capture_audio_samples(const int16_t* samples, size_t count) {
  if (!is_recording() || stopped_writing() || samples == nullptr ||
      count == 0) {
    return;
  }
  std::scoped_lock const queue(queue_mutex_);
  if (!accepting_) return;
  pending_audio_.insert(pending_audio_.end(), samples, samples + count);
}

uint32_t AviRecorder::frame_count() const {
  return captured_frames_.load(std::memory_order_relaxed);
}

uint32_t AviRecorder::repeated_frames() const {
  return repeated_frames_.load(std::memory_order_relaxed);
}

uint64_t AviRecorder::bytes_written() const {
  return bytes_.load(std::memory_order_relaxed);
}

std::string AviRecorder::current_path() const {
  std::scoped_lock const info(info_mutex_);
  return path_;
}

std::string AviRecorder::error() const {
  std::scoped_lock const info(info_mutex_);
  return error_;
}

// --- the writer thread ---

void AviRecorder::writer_loop() {
  for (;;) {
    Slot* slot = nullptr;
    {
      std::unique_lock<std::mutex> queue(queue_mutex_);
      queue_cv_.wait(queue, [this] { return queued_ > 0 || !accepting_; });
      if (queued_ == 0) break;  // stopped, and everything is written
      slot = &slots_[tail_];
    }
    write_slot(*slot);
    {
      std::scoped_lock const queue(queue_mutex_);
      slot->audio.clear();
      tail_ = (tail_ + 1) % kSlots;
      --queued_;
    }
  }
  // What came after the last queued frame: frames with no free buffer, and
  // the samples of the frames since.
  std::vector<int16_t> rest;
  uint32_t repeats = 0;
  {
    std::scoped_lock const queue(queue_mutex_);
    rest.swap(pending_audio_);
    repeats = pending_repeats_;
    pending_repeats_ = 0;
  }
  write_repeats(repeats);
  write_audio_chunk(rest);
  finish_file();
}

void AviRecorder::write_slot(Slot& slot) {
  // Once the file has stopped growing, the frames still queued are dropped
  // without being encoded.
  if (io_failed_ || full_) return;
  if (!encode_frame(slot.video.data())) {
    fail("cannot encode the picture: " + jpeg_error_, false);
    return;
  }
  // The frame goes in whole or not at all: at the size limit, its audio is
  // not written without its picture.
  uint64_t const audio_bytes = slot.audio.size() * sizeof(int16_t);
  uint64_t bytes =
      (uint64_t{8} * slot.repeats_before) + 8 + jpeg_size_ + (jpeg_size_ & 1);
  size_t chunks = slot.repeats_before + 1;
  if (audio_bytes > 0) {
    bytes += 8 + audio_bytes;
    chunks++;
  }
  if (!fits(bytes, chunks)) {
    full_ = true;
    truncated_.store(true, std::memory_order_relaxed);
    stop_growing();
    return;
  }
  write_repeats(slot.repeats_before);
  write_audio_chunk(slot.audio);
  write_chunk(FOURCC_00dc, jpeg_.data(), static_cast<uint32_t>(jpeg_size_),
              AVIIF_KEYFRAME);
}

// Whether `chunks` more chunks of `chunk_bytes` in all (headers and padding
// included), and the index that will follow them, keep the file within the
// size limit. AVI 1.0 counts its sizes in 32 bits.
bool AviRecorder::fits(uint64_t chunk_bytes, size_t chunks) const {
  uint64_t const after =
      pos_ + chunk_bytes + 8 + ((index_entries_.size() + chunks) * 16);
  return after <= size_limit_;
}

// The file stops growing (a write failed, or the size limit): no more
// captures are taken, the frame count stays at the frames in the file, and
// the writer finishes the file as soon as it has dropped what is queued.
// Writer thread (or start(), before there is one).
void AviRecorder::stop_growing() {
  {
    std::scoped_lock const queue(queue_mutex_);
    accepting_ = false;
    captured_frames_.store(video_frames_, std::memory_order_relaxed);
  }
  stopped_writing_.store(true, std::memory_order_relaxed);
  queue_cv_.notify_all();
}

void AviRecorder::write_repeats(uint32_t count) {
  // An empty video chunk: players hold the previous picture.
  for (uint32_t i = 0; i < count; i++) write_chunk(FOURCC_00dc, nullptr, 0, 0);
}

void AviRecorder::write_audio_chunk(const std::vector<int16_t>& samples) {
  if (samples.empty()) return;
  write_chunk(FOURCC_01wb, reinterpret_cast<const uint8_t*>(samples.data()),
              static_cast<uint32_t>(samples.size() * sizeof(int16_t)), 0);
}

void AviRecorder::write_chunk(uint32_t fourcc, const uint8_t* data,
                              uint32_t size, uint32_t index_flags) {
  if (io_failed_ || full_) return;
  // An AVI 1.0 file counts its sizes in 32 bits: end the recording before
  // this chunk and the index after it would pass that rather than write
  // sizes that wrap. A clean end, not an error: the file is finished as it
  // stands.
  if (!fits(uint64_t{8} + size + (size & 1), 1)) {
    full_ = true;
    truncated_.store(true, std::memory_order_relaxed);
    stop_growing();
    return;
  }
  // idx1 offsets count from the 'movi' fourcc.
  IndexEntry const entry{fourcc, index_flags,
                         static_cast<uint32_t>(pos_ - movi_start_), size};
  put_u32(fourcc);
  put_u32(size);
  if (fail_chunk_at_ != 0 && ++chunks_tried_ == fail_chunk_at_) {
    errno = ENOSPC;  // the test seam: the disc fills up mid-chunk
    fail("cannot write");
  }
  if (size > 0) put(data, size);
  if (size & 1) {  // chunks are word-aligned
    uint8_t const pad = 0;
    put(&pad, 1);
  }
  if (io_failed_) return;  // it did not land: not counted, not indexed
  index_entries_.push_back(entry);
  if (fourcc == FOURCC_00dc) {
    video_frames_++;
  } else {
    audio_bytes_ += size;
  }
  good_end_ = pos_;
  bytes_.store(pos_, std::memory_order_relaxed);
}

void AviRecorder::finish_file() {
  if (file_ == nullptr) return;
  if (!io_failed_) {
    // LIST 'movi' counts from its fourcc to the end of the last chunk.
    patch_u32(movi_start_ - 4, static_cast<uint32_t>(pos_ - movi_start_));
    write_idx1();
    patch_sizes();
    if (!io_failed_ && fflush(file_) != 0) fail("cannot write");
  }
  close_file();
  if (io_failed_ && out_.still_there()) salvage_file();
  std::string const kept = io_failed_ ? out_.keep() : out_.commit();
  if (kept.empty()) return;
  std::scoped_lock const info(info_mutex_);
  error_ += error_.empty() ? kept : "; " + kept;
}

// After a failed write, make what did land playable, best effort: the index
// of the chunks written in full goes where the failed chunk began (over its
// partial bytes), and the headers get the sizes and counts of those chunks.
// The headers are rewritten in place, so they need no new space; the index
// may not fit on a full disc, and the file is then left without one (players
// scan 'movi'). The error stays the one that stopped the recording.
// Writer thread, after close_file(): the file is reopened, so nothing the
// failed stream still buffered is written over what this writes.
void AviRecorder::salvage_file() {
  if (movi_start_ == 0) return;  // the headers never made it
  FILE* f = fopen(out_.work_path().c_str(), "r+b");
  if (f == nullptr) return;
  uint64_t end = good_end_;
  bool index_ok =
      seek_to(f, good_end_) == 0 && fwrite("idx1", 1, 4, f) == 4 &&
      write_le_u32(f, static_cast<uint32_t>(index_entries_.size() * 16));
  for (const IndexEntry& e : index_entries_) {
    if (!index_ok) break;
    index_ok = write_le_u32(f, e.chunk_id) && write_le_u32(f, e.flags) &&
               write_le_u32(f, e.offset) && write_le_u32(f, e.size);
  }
  if (index_ok && fflush(f) == 0) {
    end = good_end_ + 8 + (index_entries_.size() * 16);
  }
  uint16_t const block_align =
      static_cast<uint16_t>(channels_ * (bits_per_sample_ / 8));
  struct Patch {
    uint32_t at;
    uint32_t val;
  };
  Patch const patches[] = {
      {4, static_cast<uint32_t>(end - 8)},
      {movi_start_ - 4, static_cast<uint32_t>(good_end_ - movi_start_)},
      {avih_total_frames_at_, video_frames_},
      {video_length_at_, video_frames_},
      {avih_frame_us_at_, frame_us()},
      {video_scale_at_, frame_us()},
      {audio_length_at_, block_align > 0 ? audio_bytes_ / block_align : 0},
  };
  for (const Patch& p : patches) {
    if (fseek(f, static_cast<long>(p.at), SEEK_SET) != 0 ||
        !write_le_u32(f, p.val)) {
      break;
    }
  }
  // Best effort: the recording already failed, and that is its error.
  static_cast<void>(fclose(f));
}

#ifdef HAS_LIBJPEG
namespace {
// libjpeg's default error_exit() calls exit(). On the writer thread that
// would run the exit handlers under a live recording; this one keeps
// libjpeg's message and jumps back to encode_frame(), which reports the
// recording as failed with it.
struct JpegError {
  struct jpeg_error_mgr mgr;
  jmp_buf back;
  char message[JMSG_LENGTH_MAX];
};

void jpeg_error_exit(j_common_ptr cinfo) {
  auto* err = reinterpret_cast<JpegError*>(cinfo->err);
  (*cinfo->err->format_message)(cinfo, err->message);
  // Only C structs live between the setjmp and here.
  // NOLINTNEXTLINE(modernize-avoid-setjmp-longjmp)
  longjmp(err->back, 1);
}

// libjpeg writes into a buffer the recorder owns (AviRecorder::jpeg_), so
// nothing libjpeg allocates needs freeing on any path, and the buffer is
// reused frame after frame.
struct JpegDest {
  struct jpeg_destination_mgr mgr;
  std::vector<uint8_t>* buf;
  size_t* used;
};

void dest_init(j_compress_ptr cinfo) {
  auto* d = reinterpret_cast<JpegDest*>(cinfo->dest);
  if (d->buf->size() < 65536) d->buf->resize(65536);
  d->mgr.next_output_byte = d->buf->data();
  d->mgr.free_in_buffer = d->buf->size();
}

boolean dest_grow(j_compress_ptr cinfo) {
  auto* d = reinterpret_cast<JpegDest*>(cinfo->dest);
  size_t const old = d->buf->size();
  try {
    d->buf->resize(old * 2);
  } catch (const std::bad_alloc&) {
    // No exception may cross libjpeg's C frames: report it its own way.
    cinfo->err->msg_code = JERR_OUT_OF_MEMORY;
    (*cinfo->err->error_exit)(reinterpret_cast<j_common_ptr>(cinfo));
  }
  d->mgr.next_output_byte = d->buf->data() + old;
  d->mgr.free_in_buffer = d->buf->size() - old;
  return TRUE;
}

void dest_term(j_compress_ptr cinfo) {
  auto* d = reinterpret_cast<JpegDest*>(cinfo->dest);
  *d->used = d->buf->size() - d->mgr.free_in_buffer;
}
}  // namespace
#endif

bool AviRecorder::encode_frame(const uint8_t* rgb24) {
#ifndef HAS_LIBJPEG
  (void)rgb24;
  return false;
#else
// Suppress old-style-cast warnings from libjpeg macros (jpeg_create_compress,
// etc.)
#ifndef _MSC_VER
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wold-style-cast"
#endif
  struct jpeg_compress_struct cinfo;
  JpegError jerr;
  JpegDest dest;
  dest.mgr.init_destination = dest_init;
  dest.mgr.empty_output_buffer = dest_grow;
  dest.mgr.term_destination = dest_term;
  dest.buf = &jpeg_;
  dest.used = &jpeg_size_;
  jpeg_size_ = 0;

  cinfo.err = jpeg_std_error(&jerr.mgr);
  jerr.mgr.error_exit = jpeg_error_exit;
  jerr.message[0] = '\0';
  // Only C structs and plain pointers are live across the jump, and the
  // output buffer is ours: the error path has nothing of libjpeg's to free.
  // NOLINTNEXTLINE(modernize-avoid-setjmp-longjmp)
  if (setjmp(jerr.back) != 0) {
    jpeg_destroy_compress(&cinfo);
    jpeg_error_ = jerr.message;
    jpeg_size_ = 0;
    return false;
  }
  jpeg_create_compress(&cinfo);
  cinfo.dest = &dest.mgr;

  cinfo.image_width = static_cast<JDIMENSION>(source_width_);
  cinfo.image_height = static_cast<JDIMENSION>(source_height_ * 2);
  cinfo.input_components = 3;
  cinfo.in_color_space = JCS_RGB;

  jpeg_set_defaults(&cinfo);
  jpeg_set_quality(&cinfo, quality_, TRUE);
  jpeg_start_compress(&cinfo, TRUE);

  // Each source row twice: the frame's shape on a 4:3 screen, as
  // `screenshot` saves it.
  size_t const stride = static_cast<size_t>(source_width_) * 3;
  while (cinfo.next_scanline < cinfo.image_height) {
    // libjpeg only reads the row; JSAMPROW is not const.
    const uint8_t* const src = rgb24 + ((cinfo.next_scanline / 2) * stride);
    JSAMPROW row = const_cast<uint8_t*>(src);
    jpeg_write_scanlines(&cinfo, &row, 1);
  }

  jpeg_finish_compress(&cinfo);
  jpeg_destroy_compress(&cinfo);
  return jpeg_size_ > 0;
#ifndef _MSC_VER
#pragma GCC diagnostic pop
#endif
#endif
}

// --- file layout ---

// Write the full AVI header structure.
// Layout:
//   RIFF 'AVI '
//     LIST 'hdrl'
//       avih (main AVI header)
//       LIST 'strl' (video stream)
//         strh (stream header - vids)
//         strf (stream format - BITMAPINFOHEADER)
//       LIST 'strl' (audio stream)
//         strh (stream header - auds)
//         strf (stream format - WAVEFORMATEX)
//     LIST 'movi'
//       ... chunks ...
//     idx1
//       ... index ...
bool AviRecorder::write_headers() {
  uint32_t const width = static_cast<uint32_t>(source_width_);
  uint32_t const height = static_cast<uint32_t>(source_height_) * 2;

  // RIFF header
  put_fourcc("RIFF");
  put_u32(0);  // file size, patched by patch_sizes()
  put_fourcc("AVI ");

  // LIST 'hdrl'
  put_fourcc("LIST");
  put_u32(0);  // hdrl size, patched below
  uint32_t const hdrl_start = static_cast<uint32_t>(pos_);
  put_fourcc("hdrl");

  // Main AVI header (avih) - 56 bytes
  put_fourcc("avih");
  put_u32(56);
  avih_frame_us_at_ = static_cast<uint32_t>(pos_);
  put_u32(kFrameUs);       // dwMicroSecPerFrame, patched by patch_sizes()
  put_u32(0);              // dwMaxBytesPerSec
  put_u32(0);              // dwPaddingGranularity
  put_u32(AVIF_HASINDEX);  // dwFlags
  avih_total_frames_at_ = static_cast<uint32_t>(pos_);
  put_u32(0);       // dwTotalFrames, patched by patch_sizes()
  put_u32(0);       // dwInitialFrames
  put_u32(2);       // dwStreams (video + audio)
  put_u32(0);       // dwSuggestedBufferSize
  put_u32(width);   // dwWidth
  put_u32(height);  // dwHeight
  for (int i = 0; i < 4; i++) put_u32(0);  // dwReserved[4]

  // --- Video stream ---
  put_fourcc("LIST");
  put_u32(0);  // strl size, patched below
  uint32_t const vstrl_start = static_cast<uint32_t>(pos_);
  put_fourcc("strl");

  // strh (stream header) - 56 bytes
  put_fourcc("strh");
  put_u32(56);
  put_fourcc("vids");  // fccType
  put_fourcc("MJPG");  // fccHandler
  put_u32(0);          // dwFlags
  put_u16(0);          // wPriority
  put_u16(0);          // wLanguage
  put_u32(0);          // dwInitialFrames
  video_scale_at_ = static_cast<uint32_t>(pos_);
  put_u32(kFrameUs);    // dwScale, patched by patch_sizes()
  put_u32(kVideoRate);  // dwRate (dwRate / dwScale = frames a second)
  put_u32(0);           // dwStart
  video_length_at_ = static_cast<uint32_t>(pos_);
  put_u32(0);           // dwLength (frames), patched by patch_sizes()
  put_u32(0);           // dwSuggestedBufferSize
  put_u32(0xFFFFFFFF);  // dwQuality (-1 = default)
  put_u32(0);           // dwSampleSize
  put_u16(0);           // rcFrame.left
  put_u16(0);           // rcFrame.top
  put_u16(static_cast<uint16_t>(width));   // rcFrame.right
  put_u16(static_cast<uint16_t>(height));  // rcFrame.bottom

  // strf (stream format) - BITMAPINFOHEADER - 40 bytes
  put_fourcc("strf");
  put_u32(40);
  put_u32(40);                  // biSize
  put_u32(width);               // biWidth
  put_u32(height);              // biHeight
  put_u16(1);                   // biPlanes
  put_u16(24);                  // biBitCount (MJPEG outputs 24bpp)
  put_fourcc("MJPG");           // biCompression
  put_u32(width * height * 3);  // biSizeImage
  put_u32(0);                   // biXPelsPerMeter
  put_u32(0);                   // biYPelsPerMeter
  put_u32(0);                   // biClrUsed
  put_u32(0);                   // biClrImportant
  patch_u32(vstrl_start - 4, static_cast<uint32_t>(pos_ - vstrl_start));

  // --- Audio stream ---
  put_fourcc("LIST");
  put_u32(0);  // strl size, patched below
  uint32_t const astrl_start = static_cast<uint32_t>(pos_);
  put_fourcc("strl");

  uint16_t const block_align =
      static_cast<uint16_t>(channels_ * (bits_per_sample_ / 8));
  uint32_t const byte_rate = sample_rate_ * block_align;

  // strh (stream header) - 56 bytes
  put_fourcc("strh");
  put_u32(56);
  put_fourcc("auds");    // fccType
  put_u32(0);            // fccHandler (not used for PCM)
  put_u32(0);            // dwFlags
  put_u16(0);            // wPriority
  put_u16(0);            // wLanguage
  put_u32(0);            // dwInitialFrames
  put_u32(block_align);  // dwScale
  put_u32(byte_rate);    // dwRate
  put_u32(0);            // dwStart
  audio_length_at_ = static_cast<uint32_t>(pos_);
  put_u32(0);            // dwLength (samples), patched by patch_sizes()
  put_u32(0);            // dwSuggestedBufferSize
  put_u32(0xFFFFFFFF);   // dwQuality
  put_u32(block_align);  // dwSampleSize
  put_u16(0);            // rcFrame.left
  put_u16(0);            // rcFrame.top
  put_u16(0);            // rcFrame.right
  put_u16(0);            // rcFrame.bottom

  // strf (stream format) - WAVEFORMATEX - 18 bytes
  put_fourcc("strf");
  put_u32(18);
  put_u16(1);  // wFormatTag = PCM
  put_u16(channels_);
  put_u32(sample_rate_);
  put_u32(byte_rate);
  put_u16(block_align);
  put_u16(bits_per_sample_);
  put_u16(0);  // cbSize (extra format bytes)
  patch_u32(astrl_start - 4, static_cast<uint32_t>(pos_ - astrl_start));

  patch_u32(hdrl_start - 4, static_cast<uint32_t>(pos_ - hdrl_start));

  // LIST 'movi'
  put_fourcc("LIST");
  put_u32(0);  // movi size, patched by finish_file()
  movi_start_ = static_cast<uint32_t>(pos_);
  put_fourcc("movi");

  return ok();
}

void AviRecorder::write_idx1() {
  put_fourcc("idx1");
  put_u32(static_cast<uint32_t>(index_entries_.size() * 16));
  for (const auto& entry : index_entries_) {
    put_u32(entry.chunk_id);
    put_u32(entry.flags);
    put_u32(entry.offset);
    put_u32(entry.size);
  }
}

// How long each picture is shown, in microseconds: the length of the sound
// over the number of pictures, so the two end together. A program that sets
// the CRTC up for shorter or longer frames gets its own rate that way. The
// standard frame when there is no sound to go by, or only a scrap of it (the
// machine cuts a frame at twice the standard length).
uint32_t AviRecorder::frame_us() const {
  uint64_t const bytes_per_second =
      uint64_t{sample_rate_} * channels_ * (bits_per_sample_ / 8);
  if (video_frames_ == 0 || bytes_per_second == 0) return kFrameUs;
  uint64_t const per_frame = bytes_per_second * video_frames_;
  uint64_t const us =
      ((uint64_t{audio_bytes_} * 1000000) + (per_frame / 2)) / per_frame;
  if (us < kFrameUs / 2 || us > uint64_t{kFrameUs} * 2) return kFrameUs;
  return static_cast<uint32_t>(us);
}

void AviRecorder::patch_sizes() {
  // RIFF size: the whole file but the RIFF header's 8 bytes.
  patch_u32(4, static_cast<uint32_t>(pos_ - 8));
  patch_u32(avih_total_frames_at_, video_frames_);
  patch_u32(video_length_at_, video_frames_);
  patch_u32(avih_frame_us_at_, frame_us());
  patch_u32(video_scale_at_, frame_us());
  uint16_t const block_align =
      static_cast<uint16_t>(channels_ * (bits_per_sample_ / 8));
  patch_u32(audio_length_at_, block_align > 0 ? audio_bytes_ / block_align : 0);
}

void AviRecorder::close_file() {
  if (file_ == nullptr) return;
  if (fclose(file_) != 0 && !io_failed_) fail("cannot close");
  file_ = nullptr;
}

// --- checked I/O ---

bool AviRecorder::ok() const { return !io_failed_; }

void AviRecorder::fail(const std::string& what, bool os_error) {
  int const err = errno;
  io_failed_ = true;
  {
    std::scoped_lock const info(info_mutex_);
    if (error_.empty()) {
      error_ = !os_error
                   ? what
                   : what + ": " + (err != 0 ? strerror(err) : "I/O error");
    }
  }
  stop_growing();
}

void AviRecorder::put(const void* data, size_t size) {
  if (io_failed_) return;
  errno = 0;
  if (fwrite(data, 1, size, file_) != size) {
    fail("cannot write");
    return;
  }
  pos_ += size;
}

void AviRecorder::put_u16(uint16_t val) {
  uint8_t const b[2] = {static_cast<uint8_t>(val & 0xff),
                        static_cast<uint8_t>((val >> 8) & 0xff)};
  put(b, sizeof(b));
}

void AviRecorder::put_u32(uint32_t val) {
  uint8_t const b[4] = {static_cast<uint8_t>(val & 0xff),
                        static_cast<uint8_t>((val >> 8) & 0xff),
                        static_cast<uint8_t>((val >> 16) & 0xff),
                        static_cast<uint8_t>((val >> 24) & 0xff)};
  put(b, sizeof(b));
}

void AviRecorder::put_fourcc(const char* cc) { put(cc, 4); }

// Rewrites a field in the headers (all in the first few hundred bytes), then
// goes back to the end, where every write appends. No absolute seek ever
// takes a position past the headers: `long` is 32 bits on Windows, and a
// seek back to a position above 2 GiB would fail there.
void AviRecorder::patch_u32(uint32_t header_offset, uint32_t val) {
  if (io_failed_) return;
  if (header_offset > kMaxHeaderOffset) {
    fail("bad header offset", false);
    return;
  }
  uint8_t const b[4] = {static_cast<uint8_t>(val & 0xff),
                        static_cast<uint8_t>((val >> 8) & 0xff),
                        static_cast<uint8_t>((val >> 16) & 0xff),
                        static_cast<uint8_t>((val >> 24) & 0xff)};
  errno = 0;
  if (fseek(file_, static_cast<long>(header_offset), SEEK_SET) != 0 ||
      fwrite(b, 1, sizeof(b), file_) != sizeof(b) ||
      fseek(file_, 0, SEEK_END) != 0) {
    fail("cannot write");
  }
}
