#pragma once

// The pure decisions of a --connect frontend's session (beads-3sp.3): which
// remote frames it shows, and when it tries the core's port again. No
// threads, no clock of their own and no I/O, so test_runner checks them with
// made-up times.

#include <algorithm>
#include <cstdint>

namespace remote {

// Which remote frames the session shows (decision D-B on beads-cv2): it
// wakes on EVT_FRAME and shows the ring's latest frame, and drops to every
// second frame while the core runs unpaced or the frontend falls behind.
//
// Every second frame means two things: the session subscribes with an
// EVT_FRAME interval of 2 (interval()), and it shows at most one frame per
// two 50 Hz periods, so an unpaced core's hundreds of frames a second come
// out at 25 Hz. It judges once a second: the core is unpaced when its frame
// numbers advanced faster than kUnpacedFps of wall time; the frontend is
// behind when showing a frame took longer than a 50 Hz period on average,
// or when a paced core's frames advanced by more than 5 for every 4 it
// showed at its interval (it was busy, EVT_FRAMEs piled up into one wake
// and the ring moved on). Two good seconds in a row restore every frame.
class FramePacing {
 public:
  static constexpr std::int64_t kPeriodNs = 20'000'000;  // 50 Hz
  static constexpr std::int64_t kWindowNs = 1'000'000'000;
  static constexpr double kUnpacedFps = 62.5;  // 50 Hz and a quarter
  static constexpr int kGoodWindowsToRecover = 2;

  // An EVT_FRAME for the core's frame `frame` arrived at `now_ns`. True:
  // show the ring's latest frame now. False: skip it, a later one follows.
  bool on_frame(std::uint64_t frame, std::int64_t now_ns) {
    if (window_start_ns_ < 0) {
      window_start_ns_ = now_ns;
      window_first_frame_ = frame;
    } else if (now_ns - window_start_ns_ >= kWindowNs) {
      judge(frame, now_ns);
    }
    // Three quarters of the target period, so a paced core's frames, which
    // arrive with some jitter, are never dropped at full rate.
    std::int64_t const min_gap = (degraded_ ? 2 : 1) * kPeriodNs * 3 / 4;
    if (last_shown_ns_ >= 0 && now_ns - last_shown_ns_ < min_gap) {
      return false;
    }
    last_shown_ns_ = now_ns;
    return true;
  }

  // The frame on_frame() asked for was shown; showing it took `cost_ns`.
  void shown(std::int64_t cost_ns) {
    ++shown_;
    cost_ns_ += std::max<std::int64_t>(cost_ns, 0);
  }

  // The EVT_FRAME interval to subscribe with.
  std::uint32_t interval() const { return degraded_ ? 2 : 1; }
  bool degraded() const { return degraded_; }
  // Why the last judgement degraded (for the status line).
  bool unpaced() const { return unpaced_; }
  bool behind() const { return behind_; }

  // A new connection: nothing measured yet.
  void reset() { *this = FramePacing(); }

 private:
  void judge(std::uint64_t frame, std::int64_t now_ns) {
    double const seconds = static_cast<double>(now_ns - window_start_ns_) / 1e9;
    double const fps =
        static_cast<double>(frame - window_first_frame_) / seconds;
    unpaced_ = fps > kUnpacedFps;
    bool const slow =
        shown_ > 0 && cost_ns_ / static_cast<std::int64_t>(shown_) > kPeriodNs;
    // Only a paced core's frames can all be shown: an unpaced one's are
    // dropped on purpose.
    std::uint64_t const expected = (frame - window_first_frame_) / interval();
    bool const missed = !unpaced_ && shown_ * 5 < expected * 4;
    behind_ = slow || missed;
    if (unpaced_ || behind_) {
      degraded_ = true;
      good_windows_ = 0;
    } else if (degraded_ && ++good_windows_ >= kGoodWindowsToRecover) {
      degraded_ = false;
      good_windows_ = 0;
    }
    window_start_ns_ = now_ns;
    window_first_frame_ = frame;
    shown_ = 0;
    cost_ns_ = 0;
  }

  std::int64_t window_start_ns_ = -1;
  std::uint64_t window_first_frame_ = 0;
  std::uint64_t shown_ = 0;
  std::int64_t cost_ns_ = 0;
  std::int64_t last_shown_ns_ = -1;
  int good_windows_ = 0;
  bool degraded_ = false;
  bool unpaced_ = false;
  bool behind_ = false;
};

// When to try the core's port again after a connection failed or ended
// (decision D-G: the window stays, says it is disconnected, and retries the
// same port). Quickly at first, so a core that restarts is found again at
// once, then every two seconds.
class ReconnectBackoff {
 public:
  static constexpr int kFirstDelayMs = 250;
  static constexpr int kMaxDelayMs = 2000;

  // The wait before the next attempt, counting this failure.
  int failed() {
    int const delay =
        std::min(kFirstDelayMs << std::min(failures_, 3), kMaxDelayMs);
    ++failures_;
    return delay;
  }
  void connected() { failures_ = 0; }
  // Attempts that failed since the last connection.
  int failures() const { return failures_; }

 private:
  int failures_ = 0;
};

}  // namespace remote
