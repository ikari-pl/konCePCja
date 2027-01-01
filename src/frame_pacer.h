#pragma once

#include <cstdint>

// The real-time deadline that paces the emulation (both loops, through
// subcycle_bridge_frame). Pure clock arithmetic, so it is unit-testable with a
// synthetic clock: the caller reads the clock, asks arrive() when to release
// the frame, and sleeps until then.
//
// The deadline advances by the time each frame took on the machine: 19.968 ms
// for the usual 312 lines, less for a program that sets a shorter frame, 40 ms
// for a call that ran its whole length without a VSYNC. It is drift-corrected:
// a frame that ran (or slept) long on the host is made up by the frames after
// it. A loop more than a quarter second behind -- a stalled host -- resyncs to
// "now" instead of racing to catch up. Time the machine spent stopped is not
// owed at all, however short the stop: see stopped().
//
// [system] speed sets the pace: at `speed` the machine runs at
// speed / kRealTimeSpeed of real time, so a frame is owed that much less (or
// more) host time. The machine itself computes the same at every pace.
class FramePacer {
 public:
  static constexpr uint64_t kMasterHz = 16000000;
  // The speed setting that is real time: the 4 MHz of a CPC.
  static constexpr unsigned kRealTimeSpeed = 4;

  // A frame of `masters` 16 MHz cycles has finished at `now` (perf-counter
  // ticks, `freq` per second). Returns the tick to release it at (<= now:
  // release immediately), and records whether it arrived late.
  //
  // Late means more than a fiftieth of a second behind its deadline. Anything
  // less is jitter the drift correction absorbs on the next frame -- typically
  // the sleep itself overshooting on a busy host, which no amount of skipped
  // rendering wins back. Only a machine that cannot keep up falls that far
  // behind, and that is when auto frameskip should drop renders. The jitter is
  // the host's, so the allowance is the same at every speed.
  //
  // A change of `speed` (1 or more) takes effect with this frame. What the old
  // pace still owed is dropped, as after a stop: a machine that could not keep
  // up with a high speed does not race on when it is set back.
  uint64_t arrive(uint64_t now, uint64_t freq, uint64_t masters,
                  unsigned speed = kRealTimeSpeed) {
    if (speed != speed_) {
      speed_ = speed;
      part_ = 0;  // counted in the old pace's units
      stopped_ = true;
    }
    uint64_t const rate = kMasterHz * speed;
    uint64_t const run = (masters * freq * kRealTimeSpeed) + part_;
    uint64_t const deadline = line_ + (run / rate);
    bool const resync = line_ == 0 || now > deadline + (freq / 4) ||
                        (stopped_ && now > deadline);
    stopped_ = false;
    // A resync is a restart, not lateness: after a pause the stale deadline
    // would otherwise call the first frame back late.
    late_ = !resync && now > deadline + (freq / 50);
    line_ = resync ? now : deadline;
    part_ = resync ? 0 : run % rate;
    return line_;
  }

  // An unpaced frame: forget the deadline, so pacing restarts cleanly.
  void unpaced() {
    line_ = 0;
    late_ = false;
    stopped_ = false;
  }

  // The machine was stopped (a pause, a breakpoint, the end of a step) since
  // the last frame. The frames it would have run meanwhile are not made up:
  // if the next frame arrives past its deadline, pacing restarts there.
  // Without this a stop shorter than the quarter second was repaid as a
  // burst of unpaced frames (beads-drzi). A stop that ends before the
  // deadline costs nothing and keeps the grid: it never releases a frame
  // early.
  void stopped() { stopped_ = true; }

  // The last arrive() found the emulation that far behind.
  bool late() const { return late_; }

 private:
  uint64_t line_ = 0;  // when the last frame was due; 0: not pacing
  uint64_t part_ = 0;  // the fraction of a tick the deadline still owes
  unsigned speed_ = kRealTimeSpeed;
  bool late_ = false;
  bool stopped_ = false;
};

// Whether the frame runner should be a pacing thread (host_pacing_thread,
// beads-fijd): while it runs paced frames that leave it time to sleep. A
// macOS host that coalesces an ordinary thread's timers ends the 19 ms sleep
// to the deadline up to 140 ms late; a pacing thread is woken on time.
//
// An unpaced frame never sleeps, and a frame that computes for a whole period
// means the runner cannot keep up and would never block: the OS demotes a
// time-constraint thread that does that, and it crowds out other threads
// meanwhile. Such a frame turns pacing off, and kRetryFrames frames that fit
// turn it back on. Every tier fits on a healthy host: Faithful computes about
// 14 ms of the 20. At another speed the period is another too (period_us()).
// Pure, like FramePacer: the caller measures the frame.
class PacingThreadRule {
 public:
  static constexpr uint32_t kPeriodUs = 20000;  // at real time
  static constexpr unsigned kRetryFrames = 50;

  // The host time of a 20 ms frame at a [system] speed of 1 or more.
  static constexpr uint32_t period_us(unsigned speed) {
    return kPeriodUs * FramePacer::kRealTimeSpeed / speed;
  }

  // A frame that computed for `busy_us` has finished; `paced` says whether it
  // is about to sleep to its deadline, `period_us` how long after the last
  // one that is. Returns whether the runner should be a pacing thread for that
  // sleep.
  bool frame(bool paced, uint64_t busy_us, uint32_t period_us = kPeriodUs) {
    if (busy_us >= period_us) {
      fit_ = 0;
    } else if (fit_ < kRetryFrames) {
      ++fit_;
    }
    return paced && fit_ >= kRetryFrames;
  }

 private:
  unsigned fit_ = kRetryFrames;
};
