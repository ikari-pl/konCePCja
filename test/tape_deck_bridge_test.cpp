/* The host's side of the cassette deck: the PLAY button follows a deck that
 * stopped by itself, the tape monitor opens a playback device once for each
 * PLAY, and an audio device change closes it on the thread that writes to it.
 */

#include <SDL3/SDL.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "drive_sounds.h"
#include "hw/tape.h"
#include "koncepcja.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"
#include "tape_line_in.h"
#include "test_bridge_rom.h"

extern t_CPC CPC;

namespace {

// DI, the tape motor on, then JR $.
const std::vector<unsigned char> kMotorOn = {0xF3, 0x01, 0x82, 0xF7, 0xED,
                                             0x49, 0x01, 0x10, 0xF6, 0xED,
                                             0x49, 0x18, 0xFE};

std::vector<uint8_t> tape_of(const std::vector<uint8_t>& blocks) {
  std::vector<uint8_t> c = {'Z', 'X', 'T', 'a', 'p', 'e', '!', 0x1a, 1, 20};
  c.insert(c.end(), blocks.begin(), blocks.end());
  return c;
}

size_t count_of(const std::string& text, const std::string& what) {
  size_t n = 0;
  for (size_t at = text.find(what); at != std::string::npos;
       at = text.find(what, at + 1))
    ++n;
  return n;
}

class TapeDeckBridgeTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(rom_.started());
    saved_play_ = CPC.tape_play_button;
    saved_buf_ = std::cerr.rdbuf(log_.rdbuf());
  }
  void TearDown() override {
    if (saved_buf_ != nullptr) std::cerr.rdbuf(saved_buf_);
    CPC.tape_play_button = 0;
    subcycle_bridge_debug_sync();  // closes what PLAY opened
    CPC.tape_play_button = saved_play_;
  }

  static void frames(int n) {
    for (int i = 0; i < n; ++i) {
      subcycle_bridge_machine()->run_frame();
      subcycle_bridge_debug_sync();
    }
  }
  static void insert(const std::vector<uint8_t>& blocks) {
    subcycle_bridge_insert_tape(tape_of(blocks));
    subcycle_bridge_apply_pending_media();
    frames(2);
  }
  static TapeRegs deck() {
    TapeRegs r{};
    tape_peek(subcycle_bridge_machine()->tape(), &r);
    return r;
  }

  TestBridgeRom rom_{kMotorOn};
  std::ostringstream log_;
  std::streambuf* saved_buf_ = nullptr;
  decltype(CPC.tape_play_button) saved_play_{};
};

}  // namespace

// The stop between two parts of a game: the second must wait for PLAY.
TEST_F(TapeDeckBridgeTest, AStopBlockLiftsPlay) {
  insert({0x12, 100, 0, 10, 0,          // a short tone
          0x20, 0, 0,                   // stop the tape
          0x12, 0xE8, 3, 0xFF, 0xFF});  // the next part
  CPC.tape_play_button = 1;
  frames(6);
  EXPECT_EQ(CPC.tape_play_button, 0u);
  EXPECT_EQ(deck().playing, 0);
  EXPECT_EQ(deck().block, 2u);
  EXPECT_EQ(deck().error, 0);

  CPC.tape_play_button = 1;
  frames(3);
  EXPECT_EQ(CPC.tape_play_button, 1u);
  EXPECT_EQ(deck().playing, 1) << "PLAY goes on with the next part";
}

// A seek still waiting when the tape is changed was meant for the old one.
TEST_F(TapeDeckBridgeTest, ANewTapeStartsAtItsBeginning) {
  subcycle_bridge_request_tape_seek(1);
  insert({0x12, 100, 0, 10, 0, 0x12, 0xE8, 3, 0xFF, 0xFF});
  frames(1);
  EXPECT_EQ(deck().block, 0u);

  subcycle_bridge_request_tape_seek(1);
  frames(1);
  EXPECT_EQ(deck().block, 1u) << "a seek on this tape works";
}

TEST_F(TapeDeckBridgeTest, ABlockItCannotPlayIsSaidOnce) {
  insert({0x99, 0, 0});
  CPC.tape_play_button = 1;
  frames(8);
  EXPECT_EQ(CPC.tape_play_button, 0u);
  EXPECT_EQ(deck().error, 1);
  EXPECT_EQ(count_of(log_.str(), "block 1 is of a kind (0x99)"), 1u)
      << log_.str();
}

// PLAY with no tape in stays down, for the tape that is put in next.
TEST_F(TapeDeckBridgeTest, PlayWaitsForATape) {
  CPC.tape_play_button = 1;
  frames(3);
  EXPECT_EQ(CPC.tape_play_button, 1u);
  insert({0x12, 0xE8, 3, 0xFF, 0xFF});
  EXPECT_EQ(deck().playing, 1);
}

// The test binary has no audio, as a computer with no playback device.
// What came in since the last frame is queued before the frame runs, and with
// it before a sample of the Speed Test.
TEST_F(TapeDeckBridgeTest, TheSpeedTestLeavesTheLineInToTheProgram) {
  frames(2);
  subcycle::Machine* const m = subcycle_bridge_machine();
  ASSERT_TRUE(m->tape_motor());
  m->tape_line_in(true);
  subcycle_bridge_bench_request();
  const std::vector<uint8_t> no_keys(16, 0xFF);
  for (int i = 0; i < 6; ++i) {
    const bool level = (i % 2) == 0;
    const std::vector<uint8_t> levels(700, level ? 1 : 0);  // 0.8 of a frame
    m->feed_line_levels(levels.data(), 700, 44100);
    subcycle_bridge_frame(no_keys.data(), nullptr, /*limit=*/false);
    EXPECT_EQ(level, m->tape_read_level()) << "frame " << i;
    EXPECT_EQ(700U, m->line_in_pos().at) << "frame " << i;
  }
  subcycle_bridge_bench_drop_for_test();
}

TEST_F(TapeDeckBridgeTest, NoPlaybackDeviceIsTriedOnceForEachPlay) {
  if (SDL_WasInit(SDL_INIT_AUDIO) != 0) GTEST_SKIP() << "audio is up";
  insert({0x12, 0xE8, 3, 0xFF, 0xFF});
  CPC.tape_play_button = 1;
  frames(10);
  EXPECT_EQ(count_of(log_.str(), "no playback device"), 1u) << log_.str();
  CPC.tape_play_button = 0;
  frames(1);
  CPC.tape_play_button = 1;
  frames(5);
  EXPECT_EQ(count_of(log_.str(), "no playback device"), 2u);
}

TEST_F(TapeDeckBridgeTest, ADeviceChangeClosesTheMonitorInThePump) {
  if (SDL_WasInit(SDL_INIT_AUDIO) != 0) GTEST_SKIP() << "audio is up";
  SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "dummy", SDL_HINT_OVERRIDE);
  const bool up = SDL_InitSubSystem(SDL_INIT_AUDIO | SDL_INIT_EVENTS);
  SDL_ResetHint(SDL_HINT_AUDIO_DRIVER);
  if (!up) GTEST_SKIP() << SDL_GetError();
  insert({0x12, 0xE8, 3, 0xFF, 0xFF});
  CPC.tape_play_button = 1;
  frames(2);
  EXPECT_TRUE(tape_line_out_active());

  SDL_Event ev{};
  ev.type = SDL_EVENT_AUDIO_DEVICE_REMOVED;
  SDL_PushEvent(&ev);  // runs the event watches on this thread
  EXPECT_TRUE(tape_line_out_active()) << "closed beside a pump";
  tape_line_out_pump(*subcycle_bridge_machine());
  EXPECT_FALSE(tape_line_out_active());
  frames(5);
  EXPECT_FALSE(tape_line_out_active()) << "it stays off";

  CPC.tape_play_button = 0;
  frames(1);
  CPC.tape_play_button = 1;
  frames(1);
  EXPECT_TRUE(tape_line_out_active()) << "until PLAY is pressed again";
  tape_line_audio_shutdown();
  SDL_QuitSubSystem(SDL_INIT_AUDIO | SDL_INIT_EVENTS);
}

// A cassette plays in real time: the line-in cannot load at another speed.
TEST_F(TapeDeckBridgeTest, ASpeedChangeStopsTheLineInInThePump) {
  if (SDL_WasInit(SDL_INIT_AUDIO) != 0) GTEST_SKIP() << "audio is up";
  SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "dummy", SDL_HINT_OVERRIDE);
  const bool up = SDL_InitSubSystem(SDL_INIT_AUDIO);
  SDL_ResetHint(SDL_HINT_AUDIO_DRIVER);
  if (!up) GTEST_SKIP() << SDL_GetError();
  subcycle::Machine* const m = subcycle_bridge_machine();
  const std::vector<uint8_t> no_keys(16, 0xFF);
  const auto frame = [&](bool limit) {
    subcycle_bridge_frame(no_keys.data(), nullptr, limit);
    tape_line_in_pump(*m);
  };
  subcycle_bridge_set_speed(4);
  if (tape_line_in_start(0)) {
    m->tape_line_in(true);
    frame(true);
    EXPECT_TRUE(tape_line_in_active());
    subcycle_bridge_set_speed(8);
    frame(false);
    EXPECT_TRUE(tape_line_in_active()) << "an unpaced machine is left alone";
    frame(true);
    EXPECT_FALSE(tape_line_in_active());
    EXPECT_EQ(0, deck().line_mode);
    EXPECT_EQ(1u, count_of(log_.str(), "tape line-in: the speed"));
  } else {
    ADD_FAILURE() << "the dummy driver has a recording device";
  }
  subcycle_bridge_set_speed(4);
  tape_line_audio_shutdown();
  SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

TEST(BridgeStop, ClosesTheRecordingStreamBeforeARebuild) {
  if (SDL_WasInit(SDL_INIT_AUDIO) != 0) GTEST_SKIP() << "audio is up";
  TestBridgeRom rom(kMotorOn);
  ASSERT_TRUE(rom.started());
  SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "dummy", SDL_HINT_OVERRIDE);
  const bool up = SDL_InitSubSystem(SDL_INIT_AUDIO);
  SDL_ResetHint(SDL_HINT_AUDIO_DRIVER);
  if (!up) GTEST_SKIP() << SDL_GetError();
  std::string error;
  EXPECT_FALSE(tape_line_in_start(0, &error, [](SDL_AudioStream*) {
    return SDL_SetError("forced resume failure");
  }));
  EXPECT_EQ("forced resume failure", error);
  EXPECT_FALSE(tape_line_in_active());
  EXPECT_TRUE(tape_line_in_start(0));
  EXPECT_TRUE(tape_line_in_active());
  subcycle_bridge_machine()->tape_line_in(true);
  rom.stop();
  EXPECT_FALSE(tape_line_in_active());
  tape_line_audio_shutdown();
  SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

// The next machine starts with both motors off and never reports them stopping,
// so the noises of the one taken down must end with it.
TEST(BridgeStop, SilencesTheDriveAndTheTape) {
  // DI, OUT &FA7E,1 (the drive motor), the tape motor on, then JR $.
  TestBridgeRom rom({0xF3, 0x01, 0x7E, 0xFA, 0x3E, 0x01, 0xED,
                     0x79, 0x01, 0x82, 0xF7, 0xED, 0x49, 0x01,
                     0x10, 0xF6, 0xED, 0x49, 0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  const auto saved_play = CPC.tape_play_button;
  CPC.tape_play_button = 1;
  for (int i = 0; i < 3; ++i) {
    subcycle_bridge_machine()->run_frame();
    subcycle_bridge_debug_sync();
  }
  EXPECT_TRUE(g_drive_sounds.motor_playing);
  EXPECT_TRUE(g_drive_sounds.tape_playing);
  rom.stop();
  EXPECT_FALSE(g_drive_sounds.motor_playing);
  EXPECT_FALSE(g_drive_sounds.tape_playing);
  CPC.tape_play_button = saved_play;
}
