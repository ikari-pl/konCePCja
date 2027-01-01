#pragma once

// How the board's sound follows the pace of the machine ([system] speed): the
// pure decisions of audio_push_buffer() and tape_line_out_pump(), without SDL
// or a clock, for test/audio_pace_test.cpp.

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "frame_pacer.h"

// The frequency ratio the sound stream plays at: 1 is the ordinary pitch.
//
// A machine held to a speed makes its sound that much faster or slower, so the
// stream plays it at speed / 4 and the queue neither runs dry nor fills up.
// Above real time the host may not manage the speed. Playing at the speed asked
// for would then empty the queue all the time and fill it with silence, so the
// stream plays at the pace the machine achieved, never below 1.
//
// The achieved pace is the sound made in half a second of host time, not the
// frame count: a program sets the length of its frames. It counts only while
// the pacer reports late frames, so a short stop or the jitter of a healthy
// host does not touch the pitch, and kDeadBand keeps a slow host's own jitter
// from wobbling it.
class AudioPace {
 public:
  static constexpr double kDeadBand = 0.02;

  // `samples` stereo samples, made at `rate` a second of machine time, are
  // about to be queued at `now` (`freq` ticks a second). `late`: the pacer's
  // verdict on their frame. Returns the ratio to play at.
  float ratio(uint64_t now, uint64_t freq, unsigned samples, unsigned rate,
              unsigned speed, bool late) {
    double const wanted =
        static_cast<double>(speed) / FramePacer::kRealTimeSpeed;
    bool const changed = speed != speed_;
    if (changed || speed <= FramePacer::kRealTimeSpeed) {
      speed_ = speed;
      ratio_ = wanted;
    }
    // A gap of a quarter second is a stop, as it is to the pacer.
    if (changed || start_ == 0 || now - last_ > freq / 4) {
      restart(now);
      return static_cast<float>(ratio_);
    }
    last_ = now;
    samples_ += samples;
    late_ = late_ || late;
    if (now - start_ >= freq / 2) {
      if (speed > FramePacer::kRealTimeSpeed) {
        double const seconds =
            static_cast<double>(now - start_) / static_cast<double>(freq);
        judge(wanted, static_cast<double>(samples_) / rate / seconds);
      }
      restart(now);
    }
    return static_cast<float>(ratio_);
  }

 private:
  void judge(double wanted, double achieved) {
    double const pace =
        late_ ? std::max(1.0, std::min(achieved, wanted)) : wanted;
    if (!late_ || std::abs(pace - ratio_) > kDeadBand * ratio_) ratio_ = pace;
  }
  void restart(uint64_t now) {
    start_ = last_ = now;
    samples_ = 0;
    late_ = false;
  }

  unsigned speed_ = FramePacer::kRealTimeSpeed;
  double ratio_ = 1.0;
  uint64_t start_ = 0;  // of the half second being measured; 0: none yet
  uint64_t last_ = 0;   // the last push
  uint64_t samples_ = 0;
  bool late_ = false;
};

// How many buffers of about 20 ms of machine time the queue holds. A fast
// machine's are played sooner, so it needs more for the same headroom.
struct AudioQueueBounds {
  int floor;  // topped up to this
  int cap;    // from here on new sound is dropped
};
inline AudioQueueBounds audio_queue_bounds(float ratio) {
  int const floor =
      std::max(4, static_cast<int>(std::ceil((ratio * 4.0f) - 0.001f)));
  return {floor, floor * 2};
}

// The bounds went from `was` to `now` with `queued` bytes in the queue. What a
// fast machine queued would play for most of a second at a lower speed, with
// the new sound dropped meanwhile: true when the queue is to start afresh.
inline bool audio_queue_starts_afresh(AudioQueueBounds was,
                                      AudioQueueBounds now, int queued,
                                      int buffer_bytes) {
  return now.floor < was.floor && queued >= now.cap * buffer_bytes;
}

// How often the line-out plays the next sample of the tape at `speed` times
// real time: 0 or 1 above it (samples are left out), 1 or more below it. `owed`
// carries the fraction from sample to sample; start it at 0.
inline int tape_sample_copies(double& owed, double speed) {
  owed += 1.0;
  int copies = 0;
  for (; owed >= speed; owed -= speed) ++copies;
  return copies;
}

// The motor carrier, soft start and de-click filter run on the 44.1 kHz
// output clock. Only the tape wire changes pace with the emulated machine.
class TapeLineOutput {
 public:
  template <typename Emit>
  void render(uint8_t wire, double speed, float volume, Emit emit) {
    constexpr float kCarrierStep = 2.0f * 3.14159265f * 19000.0f / 44100.0f;
    for (int copies = tape_sample_copies(owed_, speed); copies > 0; --copies) {
      gain_ += (1.0f - gain_) * 0.00002f;  // ~2 s soft-start (per emitted)
      const bool data = (wire & 1) != 0;
      const bool motor = (wire & 2) != 0;
      const float amp = 24000.0f * gain_ * volume;
      const float d_target = data ? amp : -amp;
      // De-click only near realtime: the full-scale square's hard edges click
      // on sparse transitions. In turbo the transitions are dense (a continuous
      // high buzz, no discrete clicks) and the low-pass would kill the
      // pitched-up brightness, so pass the square straight through.
      if (speed < 2.0)
        lp_ += (d_target - lp_) * 0.35f;
      else
        lp_ = d_target;
      const int16_t d = static_cast<int16_t>(lp_);
      int16_t carrier = 0;
      if (motor) {
        carrier = static_cast<int16_t>(std::sin(phase_) * amp);
        phase_ += kCarrierStep;
        if (phase_ > 6.2831853f) phase_ -= 6.2831853f;
      }
      emit(d, carrier);
    }
  }

 private:
  double owed_ = 0.0;
  float gain_ = 0.0f;
  float lp_ = 0.0f;
  float phase_ = 0.0f;
};
