#include "drive_sounds.h"
#ifndef _USE_MATH_DEFINES
#define _USE_MATH_DEFINES
#endif
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <vector>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

DriveSounds g_drive_sounds;

static const int GEN_RATE = 44100;

// Serialises the generator's playback state between the SDL audio thread (which
// pulls samples via drive_sounds_fill_stereo) and the emulation/UI threads
// (which raise motor/seek/tape events). Created once in drive_sounds_init and
// intentionally never destroyed — a process-lifetime singleton avoids teardown
// races with the audio callback. Null before init: callers fall back to the
// unlocked single-threaded path, which is safe because no audio thread exists
// yet. Recursive, as the SDL_Mutex it replaced was (beads-29zx: the SDL-free
// build links no SDL).
namespace {
std::recursive_mutex* s_drive_mutex = nullptr;
}  // namespace

namespace {
inline void drive_sounds_lock() {
  if (s_drive_mutex) s_drive_mutex->lock();
}
}  // namespace
namespace {
inline void drive_sounds_unlock() {
  if (s_drive_mutex) s_drive_mutex->unlock();
}
}  // namespace

namespace {
inline int16_t clamp_i16(double v) {
  if (v > 32767.0) return 32767;
  if (v < -32768.0) return -32768;
  return static_cast<int16_t>(v);
}
}  // namespace

// Generate procedural motor hum (looped) — fundamental + 2nd/3rd harmonic
// locked to 2*f0 / 3*f0, plus broadband rumble.
namespace {
void generate_motor_samples(std::vector<int16_t>& out,
                            const DriveSoundParams& p) {
  int len = static_cast<int>(p.motor_len_s * GEN_RATE);
  len = std::max(len, 1);
  out.resize(len);
  for (int i = 0; i < len; i++) {
    double const t = static_cast<double>(i) / GEN_RATE;
    double v = (sin(2 * M_PI * p.motor_f0 * t) * p.motor_a0) +
               (sin(2 * M_PI * 2 * p.motor_f0 * t) * p.motor_a1) +
               (sin(2 * M_PI * 3 * p.motor_f0 * t) * p.motor_a2);
    // rand() is intentional for emulator weak-bit/fuzz jitter, not security.
    // NOLINTNEXTLINE(misc-predictable-rand)
    v += ((rand() / static_cast<double>(RAND_MAX)) - 0.5) * p.motor_rumble;
    out[i] = clamp_i16(v * p.motor_gain);
  }
}
}  // namespace

// Generate procedural seek click (one-shot) — decaying tone + mechanical noise.
namespace {
void generate_seek_samples(std::vector<int16_t>& out,
                           const DriveSoundParams& p) {
  int len = static_cast<int>(p.seek_len_ms * GEN_RATE / 1000.0);
  len = std::max(len, 1);
  out.resize(len);
  for (int i = 0; i < len; i++) {
    double const t = static_cast<double>(i) / GEN_RATE;
    double const env = exp(-t * p.seek_decay);
    double v = sin(2 * M_PI * p.seek_freq * t) * env;
    // rand() is intentional for emulator weak-bit/fuzz jitter, not security.
    // NOLINTNEXTLINE(misc-predictable-rand)
    v += ((rand() / static_cast<double>(RAND_MAX)) - 0.5) * p.seek_noise * env;
    out[i] = clamp_i16(v * p.seek_gain);
  }
}
}  // namespace

// Generate procedural tape hiss (looped) — white noise through a one-pole
// low-pass: y[i] = (1-lpf)*x[i] + lpf*y[i-1].
namespace {
void generate_tape_samples(std::vector<int16_t>& out,
                           const DriveSoundParams& p) {
  int len = static_cast<int>(p.tape_len_s * GEN_RATE);
  len = std::max(len, 1);
  out.resize(len);
  for (int i = 0; i < len; i++) {
    double const v =
        // rand() is intentional for emulator weak-bit/fuzz jitter, not
        // security.
        // NOLINTNEXTLINE(misc-predictable-rand)
        ((rand() / static_cast<double>(RAND_MAX)) - 0.5) * p.tape_noise;
    out[i] = clamp_i16(v * p.tape_gain);
  }
  const double fwd = 1.0 - p.tape_lpf;
  for (int i = 1; i < len; i++) {
    out[i] = clamp_i16((out[i] * fwd) + (out[i - 1] * p.tape_lpf));
  }
}
}  // namespace

void drive_sounds_reset_tuning() {
  g_drive_sounds.params = DriveSoundParams{};
  drive_sounds_set_output(
      {g_drive_sounds.output.disk_enabled, g_drive_sounds.output.tape_enabled});
}

void drive_sounds_set_output(DriveSoundOutput output) {
  output.disk_volume = std::clamp(output.disk_volume, 0, 100);
  output.tape_volume = std::clamp(output.tape_volume, 0, 100);
  drive_sounds_lock();
  if (g_drive_sounds.output.disk_enabled && !output.disk_enabled) {
    g_drive_sounds.seek_playing = false;
  }
  g_drive_sounds.output = output;
  drive_sounds_unlock();
}

void drive_sounds_regenerate(unsigned which) {
  drive_sounds_lock();
  const DriveSoundParams& p = g_drive_sounds.params;
  if (which & DS_MOTOR) {
    generate_motor_samples(g_drive_sounds.motor_samples, p);
    if (g_drive_sounds.motor_pos >= g_drive_sounds.motor_samples.size())
      g_drive_sounds.motor_pos = 0;
  }
  if (which & DS_SEEK) {
    generate_seek_samples(g_drive_sounds.seek_samples, p);
    if (g_drive_sounds.seek_pos >= g_drive_sounds.seek_samples.size())
      g_drive_sounds.seek_pos = 0;
  }
  if (which & DS_TAPE) {
    generate_tape_samples(g_drive_sounds.tape_samples, p);
    if (g_drive_sounds.tape_pos >= g_drive_sounds.tape_samples.size())
      g_drive_sounds.tape_pos = 0;
  }
  drive_sounds_unlock();
}

void drive_sounds_init(int target_sample_rate) {
  if (!s_drive_mutex) {
    // process-lifetime, never destroyed
    s_drive_mutex =
        new std::recursive_mutex;  // NOLINT(cppcoreguidelines-owning-memory)
  }
  g_drive_sounds.resample_ratio =
      static_cast<double>(target_sample_rate) / GEN_RATE;
  g_drive_sounds.motor_pos = 0;
  g_drive_sounds.seek_pos = 0;
  g_drive_sounds.tape_pos = 0;
  g_drive_sounds.motor_frac = 0.0;
  g_drive_sounds.tape_frac = 0.0;
  drive_sounds_regenerate(DS_ALL);
}

int16_t drive_sounds_next_sample() {
  int32_t mix = 0;
  const DriveSoundOutput& output = g_drive_sounds.output;
  double const disk_vol = output.disk_volume / 100.0;

  if (output.disk_enabled && g_drive_sounds.motor_playing &&
      !g_drive_sounds.motor_samples.empty()) {
    mix += static_cast<int32_t>(
        g_drive_sounds.motor_samples[g_drive_sounds.motor_pos] * disk_vol);
    // Advance with resampling
    g_drive_sounds.motor_frac += 1.0 / g_drive_sounds.resample_ratio;
    while (g_drive_sounds.motor_frac >= 1.0) {
      g_drive_sounds.motor_frac -= 1.0;
      g_drive_sounds.motor_pos++;
      if (g_drive_sounds.motor_pos >= g_drive_sounds.motor_samples.size()) {
        g_drive_sounds.motor_pos = 0;  // loop
      }
    }
  }

  if (g_drive_sounds.seek_playing && !g_drive_sounds.seek_samples.empty()) {
    mix += static_cast<int32_t>(
        g_drive_sounds.seek_samples[g_drive_sounds.seek_pos] * disk_vol);
    g_drive_sounds.seek_pos++;
    if (g_drive_sounds.seek_pos >= g_drive_sounds.seek_samples.size()) {
      g_drive_sounds.seek_playing = false;
      g_drive_sounds.seek_pos = 0;
    }
  }

  if (output.tape_enabled && g_drive_sounds.tape_playing &&
      !g_drive_sounds.tape_samples.empty()) {
    mix += static_cast<int32_t>(
        g_drive_sounds.tape_samples[g_drive_sounds.tape_pos] *
        (output.tape_volume / 100.0));
    g_drive_sounds.tape_frac += 1.0 / g_drive_sounds.resample_ratio;
    while (g_drive_sounds.tape_frac >= 1.0) {
      g_drive_sounds.tape_frac -= 1.0;
      g_drive_sounds.tape_pos++;
      if (g_drive_sounds.tape_pos >= g_drive_sounds.tape_samples.size()) {
        g_drive_sounds.tape_pos = 0;  // loop
      }
    }
  }

  // Clamp
  mix = std::min(mix, 32767);
  mix = std::max(mix, -32768);
  return static_cast<int16_t>(mix);
}

void drive_sounds_fill_stereo(int16_t* out, int frames) {
  // Called from SDL's audio thread; hold the lock for the whole chunk so
  // motor/seek/tape events on the emulation thread cannot tear the playback
  // state mid-render.
  drive_sounds_lock();
  const float pan_left = g_drive_sounds.output.pan_left;
  for (int i = 0; i < frames; i++) {
    int16_t const ds = drive_sounds_next_sample();
    // Right-pan bias (tunable in the Drive Sound Lab):
    // the left channel is attenuated relative to the right for the historical
    // drive-sound feel. pan_left == 1.0 is dead-centre.
    out[2 * i] = static_cast<int16_t>(ds * pan_left);
    out[(2 * i) + 1] = ds;
  }
  drive_sounds_unlock();
}

void drive_sounds_motor(bool on) {
  drive_sounds_lock();
  g_drive_sounds.motor_playing = on;
  if (!on) {
    g_drive_sounds.motor_pos = 0;
    g_drive_sounds.motor_frac = 0.0;
  }
  drive_sounds_unlock();
}

void drive_sounds_seek() {
  drive_sounds_lock();
  if (g_drive_sounds.output.disk_enabled) {
    g_drive_sounds.seek_playing = true;
    g_drive_sounds.seek_pos = 0;
  }
  drive_sounds_unlock();
}

void drive_sounds_tape(bool playing) {
  drive_sounds_lock();
  g_drive_sounds.tape_playing = playing;
  if (!playing) {
    g_drive_sounds.tape_pos = 0;
    g_drive_sounds.tape_frac = 0.0;
  }
  drive_sounds_unlock();
}

// ── Tuning persistence ─────────────────────────
//
// The whole tuning (live volume/pan + all generation params) round-trips as one
// compact, versioned CSV token so it fits a single [sound] drivesnd_params key.
// v2 keeps the v1 fields in order and appends the tape volume. The original
// shared volume now controls the disk motor and seek.

std::string drive_sounds_params_to_string() {
  const DriveSoundParams& p = g_drive_sounds.params;
  const auto& output = g_drive_sounds.output;
  char buf[512];
  snprintf(buf, sizeof(buf),
           "v2,%d,%.4f,"
           "%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.1f,"  // motor
           "%.2f,%.2f,%.2f,%.4f,%.1f,"            // seek
           "%.4f,%.4f,%.4f,%.1f,%d",              // tape
           output.disk_volume, output.pan_left, p.motor_len_s, p.motor_f0,
           p.motor_a0, p.motor_a1, p.motor_a2, p.motor_rumble, p.motor_gain,
           p.seek_len_ms, p.seek_freq, p.seek_decay, p.seek_noise, p.seek_gain,
           p.tape_len_s, p.tape_noise, p.tape_lpf, p.tape_gain,
           output.tape_volume);
  return {buf};
}

void drive_sounds_params_from_string(const std::string& s) {
  if (s.empty()) return;
  std::vector<std::string> tok;
  size_t start = 0;
  while (start <= s.size()) {
    size_t const comma = s.find(',', start);
    if (comma == std::string::npos) {
      tok.push_back(s.substr(start));
      break;
    }
    tok.push_back(s.substr(start, comma - start));
    start = comma + 1;
  }
  // "v1" tag + 2 live + 7 motor + 5 seek + 4 tape = 19 tokens.
  if (tok.size() < 19) return;
  bool const legacy = tok[0] == "v1";
  if (!legacy && (tok[0] != "v2" || tok.size() < 20)) return;
  auto flt = [&](int i) { return strtof(tok[i].c_str(), nullptr); };
  DriveSoundParams& p = g_drive_sounds.params;
  auto read_volume = [&](int i, int& value) {
    const char* text = tok[i].c_str();
    char* end = nullptr;
    long const parsed = strtol(text, &end, 10);
    if (end == text || *end != '\0') return false;
    value = static_cast<int>(std::clamp(parsed, 0L, 100L));
    return true;
  };
  auto output = g_drive_sounds.output;
  if (!read_volume(1, output.disk_volume)) return;
  output.tape_volume = output.disk_volume;
  if (!legacy && !read_volume(19, output.tape_volume)) return;
  output.pan_left = flt(2);
  drive_sounds_set_output(output);
  p.motor_len_s = flt(3);
  p.motor_f0 = flt(4);
  p.motor_a0 = flt(5);
  p.motor_a1 = flt(6);
  p.motor_a2 = flt(7);
  p.motor_rumble = flt(8);
  p.motor_gain = flt(9);
  p.seek_len_ms = flt(10);
  p.seek_freq = flt(11);
  p.seek_decay = flt(12);
  p.seek_noise = flt(13);
  p.seek_gain = flt(14);
  p.tape_len_s = flt(15);
  p.tape_noise = flt(16);
  p.tape_lpf = flt(17);
  p.tape_gain = flt(18);
}
