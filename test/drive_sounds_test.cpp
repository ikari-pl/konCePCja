// Drive Sound Lab — synthesis parameter persistence & generation invariants.
//
// The Drive Sound Lab (devtools) edits DriveSoundParams live and persists the
// whole tuning as one CSV token under [sound] drivesnd_params. The two things
// that can silently corrupt a user's saved sound are (a) the serialize field
// order drifting out of sync with the struct, and (b) the built-in defaults
// changing (which would alter the out-of-the-box drive sound). Both are guarded
// here, plus the buffer lengths the generators must produce.

#include "drive_sounds.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <utility>

#include "gtest/gtest.h"

namespace {

// Source rate the generators bake at (drive_sounds.cpp GEN_RATE).
constexpr int kGenRate = 44100;

// A distinctive, non-default tuning whose every field is exactly representable
// at the precisions drive_sounds_params_to_string() prints (so the round-trip
// is loss-free and we can compare tightly).
void set_distinctive(DriveSoundParams& p) {
  p.motor_len_s = 1.25f;
  p.motor_f0 = 73.0f;
  p.motor_a0 = 0.6f;
  p.motor_a1 = 0.3f;
  p.motor_a2 = 0.15f;
  p.motor_rumble = 0.2f;
  p.motor_gain = 5000.0f;
  p.seek_len_ms = 42.0f;
  p.seek_freq = 1234.0f;
  p.seek_decay = 60.0f;
  p.seek_noise = 0.45f;
  p.seek_gain = 9000.0f;
  p.tape_len_s = 1.5f;
  p.tape_noise = 0.8f;
  p.tape_lpf = 0.6f;
  p.tape_gain = 3000.0f;
}

}  // namespace

// Guards the out-of-the-box drive sound: a fresh DriveSoundParams must hold the
// profile dialed in via the Drive Sound Lab. If someone tweaks a default, this
// fails on purpose — the default drive sound is a user-facing decision, not an
// accident.
TEST(DriveSounds, DefaultsMatchTunedProfile) {
  DriveSoundParams p;  // default-constructed
  EXPECT_FLOAT_EQ(p.motor_len_s, 1.0f);
  EXPECT_FLOAT_EQ(p.motor_f0, 43.6f);
  EXPECT_FLOAT_EQ(p.motor_a0, 0.40f);
  EXPECT_FLOAT_EQ(p.motor_a1, 0.67f);
  EXPECT_FLOAT_EQ(p.motor_a2, 0.122f);
  EXPECT_FLOAT_EQ(p.motor_rumble, 0.243f);
  EXPECT_FLOAT_EQ(p.motor_gain, 1778.0f);
  EXPECT_FLOAT_EQ(p.seek_len_ms, 69.0f);
  EXPECT_FLOAT_EQ(p.seek_freq, 208.0f);
  EXPECT_FLOAT_EQ(p.seek_decay, 33.0f);
  EXPECT_FLOAT_EQ(p.seek_noise, 0.111f);
  EXPECT_FLOAT_EQ(p.seek_gain, 8000.0f);
  EXPECT_FLOAT_EQ(p.tape_len_s, 2.0f);
  EXPECT_FLOAT_EQ(p.tape_noise, 1.0f);
  EXPECT_FLOAT_EQ(p.tape_lpf, 0.70f);
  EXPECT_FLOAT_EQ(p.tape_gain, 2000.0f);

  DriveSoundOutput d;  // live playback defaults
  EXPECT_EQ(d.disk_volume, 40);
  EXPECT_EQ(d.tape_volume, 40);
  EXPECT_FLOAT_EQ(d.pan_left, 0.80f);
}

// to_string -> from_string must reconstruct every field. Catches the CSV field
// order drifting out of sync with the struct.
TEST(DriveSounds, ParamsRoundTrip) {
  const auto saved_params = g_drive_sounds.params;
  const auto saved_output = g_drive_sounds.output;
  set_distinctive(g_drive_sounds.params);
  g_drive_sounds.output.disk_volume = 55;
  g_drive_sounds.output.tape_volume = 23;
  g_drive_sounds.output.pan_left = 0.5f;

  const std::string blob = drive_sounds_params_to_string();

  // Wipe to defaults, then restore from the serialized blob.
  g_drive_sounds.params = DriveSoundParams{};
  g_drive_sounds.output.disk_volume = 0;
  g_drive_sounds.output.tape_volume = 0;
  g_drive_sounds.output.pan_left = 1.0f;
  drive_sounds_params_from_string(blob);

  const DriveSoundParams& p = g_drive_sounds.params;
  EXPECT_EQ(g_drive_sounds.output.disk_volume, 55);
  EXPECT_EQ(g_drive_sounds.output.tape_volume, 23);
  EXPECT_NEAR(g_drive_sounds.output.pan_left, 0.5f, 1e-4);
  EXPECT_NEAR(p.motor_len_s, 1.25f, 1e-4);
  EXPECT_NEAR(p.motor_f0, 73.0f, 1e-3);
  EXPECT_NEAR(p.motor_a0, 0.6f, 1e-4);
  EXPECT_NEAR(p.motor_a1, 0.3f, 1e-4);
  EXPECT_NEAR(p.motor_a2, 0.15f, 1e-4);
  EXPECT_NEAR(p.motor_rumble, 0.2f, 1e-4);
  EXPECT_NEAR(p.motor_gain, 5000.0f, 0.1);
  EXPECT_NEAR(p.seek_len_ms, 42.0f, 0.01);
  EXPECT_NEAR(p.seek_freq, 1234.0f, 0.01);
  EXPECT_NEAR(p.seek_decay, 60.0f, 0.01);
  EXPECT_NEAR(p.seek_noise, 0.45f, 1e-4);
  EXPECT_NEAR(p.seek_gain, 9000.0f, 0.1);
  EXPECT_NEAR(p.tape_len_s, 1.5f, 1e-4);
  EXPECT_NEAR(p.tape_noise, 0.8f, 1e-4);
  EXPECT_NEAR(p.tape_lpf, 0.6f, 1e-4);
  EXPECT_NEAR(p.tape_gain, 3000.0f, 0.1);

  g_drive_sounds.params = saved_params;
  drive_sounds_set_output(saved_output);
}

TEST(DriveSounds, LegacyPresetSetsBothVolumes) {
  const auto saved = drive_sounds_params_to_string();
  drive_sounds_params_from_string(
      "v1,67,0.7000,0.9000,43.6000,0.4000,0.6700,0.1220,0.2430,1778.0,"
      "69.00,208.00,33.00,0.1110,8000.0,2.0000,1.0000,0.7000,2100.0");
  EXPECT_EQ(67, g_drive_sounds.output.disk_volume);
  EXPECT_EQ(67, g_drive_sounds.output.tape_volume);
  EXPECT_FLOAT_EQ(2100.0f, g_drive_sounds.params.tape_gain);
  const auto upgraded = drive_sounds_params_to_string();
  drive_sounds_reset_tuning();
  drive_sounds_params_from_string(upgraded);
  EXPECT_EQ(67, g_drive_sounds.output.disk_volume);
  EXPECT_EQ(67, g_drive_sounds.output.tape_volume);
  drive_sounds_params_from_string(saved);
}

TEST(DriveSounds, LiveVolumesSeparateMotorAndSeekFromHiss) {
  auto saved = std::move(g_drive_sounds);
  g_drive_sounds = DriveSounds{};
  g_drive_sounds.motor_samples = {1000};
  g_drive_sounds.seek_samples = {200, 200, 200, 200};
  g_drive_sounds.tape_samples = {-400};
  drive_sounds_set_output({true, true, 50, 25, 0.5f});
  drive_sounds_motor(true);
  drive_sounds_seek();
  drive_sounds_tape(true);

  int16_t stereo[2] = {};
  drive_sounds_fill_stereo(stereo, 1);
  EXPECT_EQ(500, stereo[1]);  // (1000 + 200) * .5 - 400 * .25
  EXPECT_EQ(250, stereo[0]);
  drive_sounds_set_output({true, true, 0, 100});
  EXPECT_EQ(-400, drive_sounds_next_sample());
  drive_sounds_set_output({true, true, 100, 0});
  EXPECT_EQ(1200, drive_sounds_next_sample());
  drive_sounds_set_output({true, true, 0, 0});
  EXPECT_EQ(0, drive_sounds_next_sample());
  drive_sounds_set_output({true, true, 100, 100});
  EXPECT_EQ(600, drive_sounds_next_sample()) << "the muted seek finished";
  g_drive_sounds = std::move(saved);
}

// Malformed / empty input must be a no-op (leave the current tuning intact),
// never a partial-parse or crash — a corrupt config line can't wipe the sound.
TEST(DriveSounds, FromStringRejectsMalformed) {
  set_distinctive(g_drive_sounds.params);
  const auto before = drive_sounds_params_to_string();

  drive_sounds_params_from_string("");              // empty
  drive_sounds_params_from_string("not,a,tuning");  // wrong tag, too short
  drive_sounds_params_from_string("v1,1,2,3");      // right tag, too few fields

  const auto partial = before.substr(0, before.rfind(','));
  drive_sounds_params_from_string(partial);
  drive_sounds_params_from_string(partial + ",bad");
  EXPECT_EQ(before, drive_sounds_params_to_string());
}

// Regenerate must bake buffers whose lengths follow the length knobs, and
// honour the DriveSoundBuffer mask (only the selected buffer changes).
TEST(DriveSounds, RegenerateHonoursLengthsAndMask) {
  g_drive_sounds.params = DriveSoundParams{};
  g_drive_sounds.params.motor_len_s = 0.5f;    // -> 22050
  g_drive_sounds.params.seek_len_ms = 100.0f;  // -> 4410
  g_drive_sounds.params.tape_len_s = 1.0f;     // -> 44100
  drive_sounds_regenerate(DS_ALL);

  EXPECT_EQ(g_drive_sounds.motor_samples.size(),
            static_cast<size_t>(0.5f * kGenRate));
  EXPECT_EQ(g_drive_sounds.seek_samples.size(),
            static_cast<size_t>(100.0f * kGenRate / 1000.0));
  EXPECT_EQ(g_drive_sounds.tape_samples.size(), static_cast<size_t>(kGenRate));

  // Change only the seek length and rebake only DS_SEEK: motor/tape untouched.
  const size_t motor_before = g_drive_sounds.motor_samples.size();
  g_drive_sounds.params.seek_len_ms = 50.0f;  // -> 2205
  drive_sounds_regenerate(DS_SEEK);
  EXPECT_EQ(g_drive_sounds.seek_samples.size(),
            static_cast<size_t>(50.0f * kGenRate / 1000.0));
  EXPECT_EQ(g_drive_sounds.motor_samples.size(), motor_before);
}

// Turning the sounds off silences a running motor or tape at once, and a motor
// that stops meanwhile stays silent when they come back.
TEST(DriveSounds, TheSwitchesSilenceWhatIsPlaying) {
  const bool saved_disk = g_drive_sounds.output.disk_enabled;
  const bool saved_tape = g_drive_sounds.output.tape_enabled;
  drive_sounds_init(kGenRate);
  const auto audible = [] {
    int peak = 0;
    for (int i = 0; i < 4410; ++i)
      peak = std::max(peak, std::abs(int{drive_sounds_next_sample()}));
    return peak > 0;
  };
  g_drive_sounds.output.disk_enabled = g_drive_sounds.output.tape_enabled =
      true;
  drive_sounds_motor(true);
  EXPECT_TRUE(audible());
  drive_sounds_seek();
  auto muted = g_drive_sounds.output;
  muted.disk_enabled = false;
  drive_sounds_set_output(muted);
  EXPECT_FALSE(audible());
  g_drive_sounds.output.disk_enabled = true;
  EXPECT_TRUE(audible()) << "the motor still turns";
  g_drive_sounds.output.disk_enabled = false;
  drive_sounds_motor(false);
  g_drive_sounds.output.disk_enabled = true;
  EXPECT_FALSE(audible()) << "the motor stopped meanwhile";

  drive_sounds_tape(true);
  EXPECT_TRUE(audible());
  g_drive_sounds.output.tape_enabled = false;
  drive_sounds_tape(false);
  g_drive_sounds.output.tape_enabled = true;
  EXPECT_FALSE(audible()) << "the tape stopped meanwhile";

  g_drive_sounds.output.disk_enabled = saved_disk;
  g_drive_sounds.output.tape_enabled = saved_tape;
}

TEST(DriveSoundParams, ResetGivesTheShippedTuning) {
  set_distinctive(g_drive_sounds.params);
  g_drive_sounds.output.disk_volume = 7;
  g_drive_sounds.output.tape_volume = 85;
  g_drive_sounds.output.pan_left = 0.1f;
  drive_sounds_reset_tuning();
  std::string const after_reset = drive_sounds_params_to_string();

  g_drive_sounds.params = DriveSoundParams{};
  g_drive_sounds.output.disk_volume = DriveSoundOutput{}.disk_volume;
  g_drive_sounds.output.tape_volume = DriveSoundOutput{}.tape_volume;
  g_drive_sounds.output.pan_left = DriveSoundOutput{}.pan_left;
  EXPECT_EQ(drive_sounds_params_to_string(), after_reset);
}
