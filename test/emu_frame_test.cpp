// beads-cv2.2: the GUI's Z80 thread and the -H main loop used to carry two
// copies of the per-frame duties, and the -H copy had drifted: it never
// relayed the scanned keyboard rows to the KeyboardManager, and a finished
// step paused by writing CPC.paused instead of calling cpc_pause(). Both loops
// now call emu_run_frame(); these tests pin the GUI behaviour it carries.

#include "emu_frame.h"

#include <SDL3/SDL.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include "autotype.h"
#include "host_clock.h"
#include "host_surface.h"
#include "keyboard_manager.h"
#include "koncepcja.h"
#include "quit_policy.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"
#include "symbiface.h"
#include "video_host.h"
#include "z80_view.h"

extern t_CPC CPC;
extern t_z80regs z80;
extern HostSurface* back_surface;
extern std::atomic<dword> dwFrameCountOverall;

namespace {

// Scans keyboard row 5 forever, the way the firmware does: PSG register 14
// selected, PPI port A switched to input, row 5 put on port C with the PSG in
// read mode, then IN from port A.
const unsigned char kScanRow5[] = {
    0x01, 0x82, 0xF7, 0xED, 0x49,  // LD BC,&F782 : OUT (C),C  PPI A=out
    0x01, 0x0E, 0xF4, 0xED, 0x49,  // LD BC,&F40E : OUT (C),C  port A = 14
    0x01, 0xC0, 0xF6, 0xED, 0x49,  // LD BC,&F6C0 : OUT (C),C  PSG select
    0x01, 0x00, 0xF6, 0xED, 0x49,  // LD BC,&F600 : OUT (C),C  PSG inactive
    0x01, 0x92, 0xF7, 0xED, 0x49,  // LD BC,&F792 : OUT (C),C  PPI A=in
    0x01, 0x45, 0xF6, 0xED, 0x49,  // LD BC,&F645 : OUT (C),C  read row 5
    0x06, 0xF4, 0xED, 0x78,        // LD B,&F4 : IN A,(C)
    0x01, 0x82, 0xF7, 0xED, 0x49,  // LD BC,&F782 : OUT (C),C  PPI A=out
    0x01, 0x00, 0xF6, 0xED, 0x49,  // LD BC,&F600 : OUT (C),C  PSG inactive
    0x18, 0xD2,                    // JR $0000
};
static_assert(sizeof(kScanRow5) == 0x2E, "JR offset assumes 46 bytes");

constexpr CPCScancode kSpace = 0x57;  // row 5, bit 7

// Programs the CRTC with the firmware's 50 Hz screen (R0-R9), then DI : JR $.
// The pacing tests need frames far cheaper than the 20 ms period: with the
// CRTC left at zero (as the scan loop above does) a frame costs ~10-12 ms;
// this one runs in well under a millisecond.
const unsigned char kIdle[] = {
    0xF3, 0x21, 0x18, 0x00, 0x16, 0x00, 0x06, 0xBC, 0xED, 0x51, 0x7E, 0x23,
    0x06, 0xBD, 0xED, 0x79, 0x14, 0x7A, 0xFE, 0x0A, 0x20, 0xF0, 0x18, 0xFE,
    63,   40,   46,   0x8E, 38,   0,    25,   30,   0,    7};

// Brings the sub-cycle board up on a synthetic 32K system ROM and tears it
// down again so no other test sees an active bridge.
class EmuFrameTest : public testing::Test {
 protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() / "koncepcja-emu-frame";
    std::filesystem::create_directories(dir_);
    std::vector<char> rom(0x8000, 0);
    std::vector<unsigned char> const code = rom_code();
    for (size_t i = 0; i < code.size(); ++i)
      rom[i] = static_cast<char>(code[i]);
    std::filesystem::path const rom_file = dir_ / "cpc6128.rom";
    FILE* f = fopen(rom_file.string().c_str(), "wb");
    ASSERT_NE(nullptr, f);
    ASSERT_EQ(rom.size(), fwrite(rom.data(), 1, rom.size(), f));
    ASSERT_EQ(0, fclose(f));
    saved_rom_path_ = CPC.rom_path;
    saved_model_ = CPC.model;
    saved_ram_ = CPC.ram_size;
    saved_mode_ = CPC.keyboard_support_mode;
    saved_limit_ = CPC.limit_speed;
    saved_frameskip_ = CPC.frameskip;
    CPC.rom_path = dir_.string();
    CPC.model = 2;  // chROMFile[2] == "cpc6128.rom"
    CPC.ram_size = 128;
    CPC.limit_speed = 0;
    subcycle_bridge_set_speed(4);
    // A queue another (shuffled) test left behind would type through
    // CPC.InputMapper, which the test binary never builds, and would force
    // real-time pacing on.
    g_autotype_queue.clear();
    ASSERT_TRUE(subcycle_bridge_start());
    started_ = true;
    ASSERT_NE(nullptr, subcycle_bridge_machine());
    subcycle_bridge_machine()->reset();
    for (auto& row : keyboard_matrix) row.store(0xFF);
  }

  void TearDown() override {
    if (started_) subcycle_bridge_stop();
    g_autotype_queue.clear();
    for (auto& row : keyboard_matrix) row.store(0xFF);
    CPC.rom_path = saved_rom_path_;
    CPC.model = saved_model_;
    CPC.ram_size = saved_ram_;
    CPC.keyboard_support_mode = saved_mode_;
    CPC.limit_speed = saved_limit_;
    subcycle_bridge_set_speed(4);
    CPC.frameskip = saved_frameskip_;
    CPC.skip_rendering = false;
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  virtual std::vector<unsigned char> rom_code() const {
    return {std::begin(kScanRow5), std::end(kScanRow5)};
  }

  std::filesystem::path dir_;
  std::string saved_rom_path_;
  unsigned int saved_model_ = 0;
  unsigned int saved_ram_ = 0;
  KeyboardSupportMode saved_mode_ = KeyboardSupportMode::Direct;
  unsigned int saved_limit_ = 0;
  unsigned int saved_frameskip_ = 0;
  bool started_ = false;
};

class EmuFramePacingTest : public EmuFrameTest {
 protected:
  std::vector<unsigned char> rom_code() const override {
    return {std::begin(kIdle), std::end(kIdle)};
  }
};

}  // namespace

// BufferedUntilRead holds a released key down until the firmware has read its
// row. The frame must relay the scanned rows to the KeyboardManager, or the
// key never comes up (the -H loop's drift).
TEST_F(EmuFrameTest, FrameReleasesABufferedKeyOnceItsRowIsScanned) {
  // The first frame after reset is a short warm-up that ends before the
  // scan loop reads the keyboard.
  ASSERT_EQ(EmuFrameResult::kFrameComplete, emu_run_frame());
  CPC.keyboard_support_mode = KeyboardSupportMode::BufferedUntilRead;
  g_keyboard_manager.handle_keydown(kSpace, keyboard_matrix);
  g_keyboard_manager.handle_keyup(kSpace, keyboard_matrix, false, 0);
  ASSERT_EQ(0, keyboard_matrix[5].load() & 0x80)
      << "the key must stay held until its row is scanned";

  ASSERT_EQ(EmuFrameResult::kFrameComplete, emu_run_frame());

  EXPECT_EQ(0x80, keyboard_matrix[5].load() & 0x80)
      << "the frame scanned row 5 with SPACE down; the held key must be "
         "released";
}

// A finished step pauses through cpc_pause(), so g_emu_paused (what the GUI
// Z80 thread, the render thread and the pause lease read) follows CPC.paused.
TEST_F(EmuFrameTest, FinishedStepPausesThroughCpcPause) {
  // Set the running state directly: cpc_resume() is a no-op when an earlier
  // (shuffled) test left CPC.paused clear or a pause lease held.
  bool const saved_paused = CPC.paused;
  bool const saved_emu_paused = g_emu_paused.load();
  CPC.paused = false;
  g_emu_paused.store(false);
  z80.breakpoint_reached = 0;
  z80.watchpoint_reached = 0;
  z80.step_in = 2;

  EXPECT_EQ(EmuFrameResult::kStopped, emu_handle_stop());

  EXPECT_TRUE(CPC.paused);
  EXPECT_TRUE(g_emu_paused.load());
  EXPECT_EQ(0, z80.step_in);
  CPC.paused = saved_paused;
  g_emu_paused.store(saved_emu_paused);
}

// beads-af0k / beads-o478: the frameskip deadline (perfTicksTarget) was only
// ever advanced by a limiter that no longer runs, so with frameskip on every
// frame ~20 ms after start counted as "late" and none reached the video ring.
// Skipping now keys on the bridge pacer's verdict (FramePacer, unit-tested
// with a synthetic clock), capped so the display never starves. These tests
// run on the real clock, so they only assert what host load cannot change:
// an oversleep makes frames later, never earlier.
TEST_F(EmuFramePacingTest, FrameskipNeverStarvesTheDisplay) {
  CPC.limit_speed = 1;
  CPC.frameskip = 1;
  ASSERT_EQ(EmuFrameResult::kFrameComplete, emu_run_frame());  // warm-up
  int rendered = 0;
  for (int i = 0; i < 12; ++i) {
    ASSERT_EQ(EmuFrameResult::kFrameComplete, emu_run_frame());
    if (!CPC.skip_rendering) ++rendered;
  }
  // However late every frame runs, one in kMaxConsecutiveSkips + 1 renders.
  EXPECT_GE(rendered, 12 / static_cast<int>(kMaxConsecutiveSkips + 1));
}

// The wiring, with an exact oracle: every frame's skip decision is the
// pacer's verdict on the frame before it, fed through frameskip_should_skip()
// with the running skip count. Whatever the host's timing makes of the stall
// (late frames, or a >250 ms resync on a crawling CI Mac), the decision must
// match it.
TEST_F(EmuFramePacingTest, SkipFollowsThePacersVerdictOnThePreviousFrame) {
  CPC.limit_speed = 1;
  CPC.frameskip = 1;
  ASSERT_EQ(EmuFrameResult::kFrameComplete, emu_run_frame());
  unsigned consecutive = 0;
  for (int i = 0; i < 12; ++i) {
    // 100 ms behind (under the pacer's 250 ms resync) leaves the next
    // frames more than a period late until they catch up.
    if (i == 4) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    bool const prev_late = subcycle_bridge_frame_was_late();
    bool const expected =
        frameskip_should_skip(true, true, 1, prev_late, consecutive);
    ASSERT_EQ(EmuFrameResult::kFrameComplete, emu_run_frame());
    EXPECT_EQ(expected, CPC.skip_rendering)
        << "frame " << i << " (previous frame late: " << prev_late << ")";
    consecutive = CPC.skip_rendering ? consecutive + 1 : 0;
  }
}

// The window gets the picture as soon as the machine has drawn it: the wait for
// the frame's deadline comes after, not between.
int g_handed_over = 0;
uint64_t g_slept_before_hand_over = 0;

TEST_F(EmuFramePacingTest, APictureIsHandedOverBeforeThePacersWait) {
  CPC.limit_speed = 1;
  g_handed_over = 0;
  g_slept_before_hand_over = 0;
  (void)subcycle_bridge_take_sleep_ticks();
  for (int i = 0; i < 4; ++i) {
    ASSERT_EQ(EmuFrameResult::kFrameComplete, emu_run_frame([] {
                ++g_handed_over;
                g_slept_before_hand_over += subcycle_bridge_take_sleep_ticks();
              }));
  }
  EXPECT_EQ(g_handed_over, 4);
  EXPECT_EQ(g_slept_before_hand_over, 0U);
}

// Unpaced, only some frames are converted for the window. The others leave an
// earlier picture in the write buffer, and publishing that would step the
// window back in time.
TEST_F(EmuFramePacingTest, OnlyAConvertedFrameIsPublished) {
  constexpr uint32_t kStale = 0x00123456;
  SDL_Surface* const saved = back_surface;
  SDL_Surface* const front =
      SDL_CreateSurface(384, 272, SDL_PIXELFORMAT_XRGB8888);
  ASSERT_NE(front, nullptr);
  back_surface = video_ring_init(front);
  CPC.limit_speed = 0;
  int published = 0;
  int stale = 0;
  for (int i = 0; i < 20000 && published < 4; ++i) {
    SDL_Surface* const written = back_surface;
    SDL_FillSurfaceRect(written, nullptr, kStale);
    EXPECT_EQ(EmuFrameResult::kFrameComplete,
              emu_run_frame(emu_hand_frame_to_render));
    if (back_surface == written) continue;
    ++published;
    if (*static_cast<const uint32_t*>(written->pixels) == kStale) ++stale;
  }
  video_ring_shutdown();
  SDL_DestroySurface(front);
  back_surface = saved;
  EXPECT_EQ(published, 4);
  EXPECT_EQ(stale, 0);
}

TEST_F(EmuFramePacingTest, FrameskipOffNeverSkips) {
  CPC.limit_speed = 1;
  CPC.frameskip = 0;
  ASSERT_EQ(EmuFrameResult::kFrameComplete, emu_run_frame());
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  for (int i = 0; i < 3; ++i) {
    ASSERT_EQ(EmuFrameResult::kFrameComplete, emu_run_frame());
    EXPECT_FALSE(CPC.skip_rendering);
  }
}

// [system] speed did nothing (beads-kxrj). At 50 % three deadlines are 120 ms
// apart, and a frame is still the same length on the machine.
TEST_F(EmuFramePacingTest, TheSpeedSettingPacesTheFrames) {
  uint8_t rows[16];
  for (auto& r : rows) r = 0xFF;
  for (int i = 0; i < 2; ++i)
    subcycle_bridge_frame(rows, nullptr, /*limit=*/false);
  auto const cycles_of_4 = [&] {
    uint64_t const first = subcycle_bridge_machine()->master_cycle();
    for (int i = 0; i < 4; ++i) {
      subcycle_bridge_frame(rows, nullptr, /*limit=*/true);
      subcycle_bridge_pace();
    }
    return subcycle_bridge_machine()->master_cycle() - first;
  };
  uint64_t const at_real_time = cycles_of_4();
  subcycle_bridge_frame(rows, nullptr, /*limit=*/false);
  subcycle_bridge_set_speed(2);
  uint64_t const start = host_perf_counter();
  uint64_t const at_half = cycles_of_4();
  double const wall_ms = static_cast<double>(host_perf_counter() - start) *
                         1000.0 / static_cast<double>(host_perf_frequency());
  EXPECT_GE(wall_ms, 119.5);
  EXPECT_EQ(at_real_time, at_half);
}

// The pacer's sleep is what the DevTools "sleep" stat reports; it was never
// accumulated once the bridge took over pacing (beads-af0k).
TEST_F(EmuFramePacingTest, PacedFramesReportTheirSleep) {
  uint8_t rows[16];
  for (auto& r : rows) r = 0xFF;
  // The first frame ends just after reset. The next one starts while
  // kIdle is still programming the CRTC. Measure three full frames, like
  // the ones the pacer will see (beads-uzkd).
  for (int i = 0; i < 2; ++i)
    subcycle_bridge_frame(rows, nullptr, /*limit=*/false);
  // The pacer only sleeps for the part of each 20 ms period a frame leaves
  // unused. A -O0 or MSVC Debug runner can take most of a period to emulate
  // one frame, so assuming headroom made this test flaky there (beads-6tr9).
  // Measure the headroom first: three unpaced frames, then three paced ones.
  auto const t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < 3; ++i)
    subcycle_bridge_frame(rows, nullptr, /*limit=*/false);
  double const work_ms = std::chrono::duration<double, std::milli>(
                             std::chrono::steady_clock::now() - t0)
                             .count();
  double const headroom_ms = 60.0 - work_ms;
  double const freq = static_cast<double>(host_perf_frequency());
  // A host that holds the thread up between its sleeps (a shared CI Mac
  // descheduling it for tens of ms, beads-7ik5) leaves the pacer nothing to
  // sleep: the deadlines pass while the thread waits, and drift correction
  // rightly sleeps that much less. That says nothing about the counter, so a
  // short sleep is measured again; a counter that loses the sleep fails
  // every attempt.
  // The same host can also slow down after the measurement: frames that take
  // longer than measured overrun their deadlines and leave nothing to sleep
  // (a 90 ms window, 0 ms slept). Such an attempt is not judged. A counter
  // that loses the sleep still fails, since its pacer waits out the window
  // (about 60 ms) and reports nothing.
  std::string attempts;
  bool slept_enough = false;
  bool judged = false;
  for (int attempt = 0; attempt < 5 && !slept_enough; ++attempt) {
    // An unpaced frame forgets the deadline: the first paced frame sets it,
    // the next three wait for theirs.
    subcycle_bridge_frame(rows, nullptr, /*limit=*/false);
    (void)subcycle_bridge_take_sleep_ticks();
    uint64_t const start = host_perf_counter();
    for (int i = 0; i < 4; ++i) {
      subcycle_bridge_frame(rows, nullptr, /*limit=*/true);
      subcycle_bridge_pace();
    }
    double const wall_ms =
        static_cast<double>(host_perf_counter() - start) * 1000.0 / freq;
    double const slept_ms =
        static_cast<double>(subcycle_bridge_take_sleep_ticks()) * 1000.0 / freq;
    // Whatever the host does, the three deadlines are 60 ms apart and the
    // sleep happened inside the window.
    EXPECT_GE(wall_ms, 59.99) << "attempt " << attempt;
    EXPECT_LE(slept_ms, wall_ms) << "attempt " << attempt;
    // Ideal sleep is three periods minus three frames of work. Ask for half
    // of it: a descheduled frame can eat into the rest.
    bool const overran = wall_ms > 60.0 + headroom_ms / 2;
    judged = judged || !overran;
    slept_enough =
        headroom_ms < 20.0 || (!overran && slept_ms > headroom_ms / 2);
    attempts += "\n  attempt " + std::to_string(attempt) + ": slept " +
                std::to_string(slept_ms) + " ms of a " +
                std::to_string(wall_ms) + " ms window, so " +
                std::to_string(wall_ms - slept_ms) + " ms awake" +
                (overran ? " (frames overran, not judged)" : "");
  }
  if (headroom_ms >= 20.0 && judged) {
    EXPECT_TRUE(slept_enough)
        << "3 frames took " << work_ms << " ms of 60 ms; the pacer never slept "
        << "more than half the " << headroom_ms
        << " ms of headroom:" << attempts;
  } else {
    // Too slow to leave a measurable margin, or every attempt overran: the
    // sleep claim cannot be judged here, but the counter must still be sane
    // and the rest still holds.
    std::printf(
        "[ note ] 3 frames took %.1f ms of 60 ms; sleep claim not judged on "
        "this host:%s\n",
        work_ms, attempts.c_str());
  }
  EXPECT_EQ(0u, subcycle_bridge_take_sleep_ticks()) << "take must reset";
  // Paced frames made this thread a pacing thread (host_pacing_thread); an
  // unpaced one hands it back to the tests after this one as an ordinary one.
  subcycle_bridge_frame(rows, nullptr, /*limit=*/false);

  subcycle_bridge_frame(rows, nullptr, /*limit=*/false);
  EXPECT_EQ(0u, subcycle_bridge_take_sleep_ticks())
      << "an unpaced frame never sleeps";
}

namespace {
// The -H loop's frame runner on a thread of its own, turning frames back to
// back, with a watchdog: past the deadline it stops the runner, which frees
// whatever was waiting on it (a lease starved of g_pause_mutex never returns
// on its own), so a test that would hang fails instead.
class BackToBackRunner {
 public:
  explicit BackToBackRunner(std::chrono::seconds budget)
      : runner_([this] {
          while (!stop_.load()) {
            if (emu_headless_turn())
              turns_.fetch_add(1);
            else
              std::this_thread::yield();
          }
        }),
        watchdog_([this, budget] {
          auto const deadline = std::chrono::steady_clock::now() + budget;
          while (!done_.load() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
          if (!done_.load()) {
            timed_out_.store(true);
            stop_.store(true);
          }
        }) {}
  ~BackToBackRunner() { finish(); }
  BackToBackRunner(const BackToBackRunner&) = delete;
  BackToBackRunner& operator=(const BackToBackRunner&) = delete;

  // Lets the runner get back into its stride: n more frames. False once the
  // watchdog has fired.
  bool wait_turns(unsigned n) {
    unsigned const before = turns_.load();
    while (turns_.load() < before + n) {
      if (timed_out_.load()) return false;
      std::this_thread::yield();
    }
    return true;
  }
  bool timed_out() const { return timed_out_.load(); }
  void finish() {
    done_.store(true);
    if (watchdog_.joinable()) watchdog_.join();
    stop_.store(true);
    if (runner_.joinable()) runner_.join();
  }

 private:
  std::atomic<bool> stop_{false};
  std::atomic<bool> done_{false};
  std::atomic<bool> timed_out_{false};
  std::atomic<unsigned> turns_{0};
  std::thread runner_;
  std::thread watchdog_;
};

// Runs the machine for a BackToBackRunner test. A stray g_emu_paused that an
// earlier (shuffled) test left beside a clear CPC.paused makes cpc_resume()
// return early, and the runner then never enters a turn: the test hung until
// its watchdog fired instead of saying why (beads-uykx). As in
// EmuFrameTurnTest::SetUp(). Returns whether the machine was paused before.
bool run_the_machine() {
  bool const was_paused = CPC.paused;
  if (!CPC.paused) g_emu_paused.store(false);
  cpc_resume();
  return was_paused;
}
}  // namespace

// beads-b0bj: under -H the main thread runs the frames, and it never marked
// itself busy, so a pause lease taken on another thread (IPC reset, snapshot
// load, disk swap...) reported the machine idle at once and mutated it under
// a running frame. With the lease held, no frame may complete.
TEST_F(EmuFramePacingTest, HeadlessTurnHoldsOffAPauseLease) {
  bool const was_paused = run_the_machine();
  ASSERT_FALSE(g_emu_paused.load())
      << "a previous test left the machine paused (a pause lease held?)";
  BackToBackRunner runner(std::chrono::seconds(60));
  int overlaps = 0;
  for (int i = 0; i < 50; ++i) {
    if (!runner.wait_turns(2)) break;
    CpcPauseLease lease;
    if (!lease.idle()) {
      ADD_FAILURE() << "lease never went idle";
      lease.restore_run_state();
      break;
    }
    dword const frames = dwFrameCountOverall;
    // A frame here costs well under a millisecond: one in flight when the
    // lease was granted has finished by now.
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    if (dwFrameCountOverall != frames) ++overlaps;
    lease.restore_run_state();
  }
  runner.finish();
  if (was_paused) cpc_pause();
  EXPECT_FALSE(runner.timed_out())
      << "no progress for 60 s: a lease or the runner never got its turn";
  EXPECT_EQ(0, overlaps) << "frames completed while a pause lease was held";
}

// beads-m1lz: the runner holds g_pause_mutex for every machine frame and
// lets go of it for only a few microseconds before the next one. A
// std::mutex lets the thread that just unlocked take it straight back, so a
// lease waiting on another thread starved: the test above hung on a 2-core
// MSVC runner until CI cancelled it, and took up to 0.9 s per lease on an
// M-series Mac. A pauser must get the mutex within a frame or two.
TEST_F(EmuFramePacingTest, ALeaseBesideBackToBackFramesIsGrantedPromptly) {
  bool const was_paused = run_the_machine();
  ASSERT_FALSE(g_emu_paused.load())
      << "a previous test left the machine paused (a pause lease held?)";
  BackToBackRunner runner(std::chrono::seconds(20));
  double worst_ms = 0;
  for (int i = 0; i < 50; ++i) {
    if (!runner.wait_turns(2)) break;
    auto const t0 = std::chrono::steady_clock::now();
    CpcPauseLease lease(CpcPauseLeaseMode::PauseOnly);
    double const ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - t0)
                          .count();
    worst_ms = std::max(worst_ms, ms);
    lease.restore_run_state();
  }
  runner.finish();
  if (was_paused) cpc_pause();
  EXPECT_FALSE(runner.timed_out())
      << "no progress for 20 s: a lease or the runner never got its turn";
  // A frame here is well under a millisecond, and a waiter queues behind at
  // most the one in flight. Generous for a descheduled CI runner.
  EXPECT_LT(worst_ms, 250.0) << "slowest lease acquire beside the runner";
}

// The handshake itself, without a machine. Each test leaves the run state it
// found.
class EmuFrameTurnTest : public testing::Test {
 protected:
  void SetUp() override {
    was_paused_ = g_emu_paused.load();
    // These tests drive the turn handshake directly, so they need a running
    // machine and an idle runner whatever --gtest_shuffle ran before them.
    // cpc_resume() returns early when CPC.paused is already false, which
    // leaves a stray g_emu_paused (PausedFlag pins only that flag) in place;
    // a turn then refuses to enter and the tests fail confusingly.
    if (!CPC.paused) g_emu_paused.store(false);
    cpc_resume();
    g_z80_idle.store(true);
    ASSERT_FALSE(g_emu_paused.load())
        << "a previous test left the machine paused (a pause lease held?)";
  }
  void TearDown() override {
    cpc_set_idle_timeout_ms(kCpcIdleTimeoutMs);
    if (was_paused_) cpc_pause();
  }
  bool was_paused_ = false;
};

// A lease taken on another thread waits for the turn to end.
TEST_F(EmuFrameTurnTest, ALeaseWaitsForTheTurnToEnd) {
  std::atomic<bool> in_turn{false};
  std::atomic<bool> turn_over{false};
  std::thread runner([&] {
    EmuFrameTurn const turn(/*idle_after=*/true);
    ASSERT_TRUE(turn.entered());
    in_turn.store(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    turn_over.store(true);
  });
  while (!in_turn.load()) std::this_thread::yield();
  CpcPauseLease lease;
  EXPECT_TRUE(lease.idle());
  EXPECT_TRUE(turn_over.load()) << "the lease went idle inside the turn";
  lease.restore_run_state();
  runner.join();
}

// A turn that starts after the pause landed runs nothing and stays idle.
TEST_F(EmuFrameTurnTest, ATurnAfterThePauseDoesNotEnter) {
  CpcPauseLease lease;
  ASSERT_TRUE(lease.idle());
  {
    EmuFrameTurn const turn(/*idle_after=*/false);
    EXPECT_FALSE(turn.entered());
  }
  EXPECT_TRUE(cpc_wait_until_idle(0)) << "a refused turn must leave it idle";
  lease.restore_run_state();
}

// A pause can land after the runner last looked and before its turn. What it
// still has to do with the frame before happens while it counts as busy.
TEST_F(EmuFrameTurnTest, ARefusedTurnFinishesItsWorkBeforeItGoesIdle) {
  static int calls;
  static bool idle_then;
  calls = 0;
  idle_then = true;
  CpcPauseLease lease;
  ASSERT_TRUE(lease.idle());
  auto const work = [] {
    ++calls;
    idle_then = g_z80_idle.load();
  };
  {
    EmuFrameTurn const turn(/*idle_after=*/false, work);
    EXPECT_FALSE(turn.entered());
  }
  EXPECT_EQ(calls, 1);
  EXPECT_FALSE(idle_then);
  EXPECT_TRUE(cpc_wait_until_idle(0));
  lease.restore_run_state();
  {
    EmuFrameTurn const turn(/*idle_after=*/true, work);
    ASSERT_TRUE(turn.entered());
  }
  EXPECT_EQ(calls, 1) << "a turn that runs has a new frame";
}

// The GUI's Z80 thread stays busy between frames (its video-ring publish
// follows the frame); -H goes idle as soon as the turn ends.
TEST_F(EmuFrameTurnTest, OnlyTheHeadlessTurnGoesIdleWhenItEnds) {
  {
    EmuFrameTurn const turn(/*idle_after=*/false);
    ASSERT_TRUE(turn.entered()) << "a refused turn proves nothing here";
  }
  EXPECT_FALSE(cpc_wait_until_idle(1));
  {
    EmuFrameTurn const turn(/*idle_after=*/true);
    ASSERT_TRUE(turn.entered());
  }
  EXPECT_TRUE(cpc_wait_until_idle(1));
}

// A lease the frame runner takes on itself (an autotype ~KONCPC_RESET~ handled
// in the frame epilogue) must not wait for its own frame. It used to time out
// after kCpcIdleTimeoutMs and skip the reset on the GUI's Z80 thread.
TEST_F(EmuFrameTurnTest, ALeaseTheRunnerTakesOnItselfDoesNotWait) {
  cpc_set_idle_timeout_ms(2000);
  EmuFrameTurn const turn(/*idle_after=*/true);
  ASSERT_TRUE(turn.entered());
  auto const t0 = std::chrono::steady_clock::now();
  CpcPauseLease lease;
  auto const ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - t0)
                      .count();
  EXPECT_TRUE(lease.idle());
  EXPECT_LT(ms, 1000) << "the runner waited on its own frame";
  lease.restore_run_state();
}

TEST(FrameskipDecision, SkipsOnlyALateCompletedPacedFrameUpToTheCap) {
  // prev_complete, limit, frameskip, prev_late, consecutive
  EXPECT_TRUE(frameskip_should_skip(true, true, 1, true, 0));
  EXPECT_FALSE(frameskip_should_skip(true, true, 1, false, 0));  // on time
  EXPECT_FALSE(frameskip_should_skip(true, true, 0, true, 0));   // option off
  EXPECT_FALSE(frameskip_should_skip(true, false, 1, true, 0));  // unpaced
  EXPECT_FALSE(frameskip_should_skip(false, true, 1, true, 0));  // mid-frame
  EXPECT_TRUE(
      frameskip_should_skip(true, true, 1, true, kMaxConsecutiveSkips - 1));
  EXPECT_FALSE(frameskip_should_skip(true, true, 1, true, kMaxConsecutiveSkips))
      << "a machine that can never keep up must still show a frame";
}

// Writes sector 0 of the Symbiface II IDE master full of 0xA5 (ports
// &FD08-&FD0F, the ATA register file), then DI : JR $.
const unsigned char kIdeWriteSector0[] = {
    0xF3,                          // di
    0x01, 0x0A, 0xFD,              // ld bc,&FD0A
    0x3E, 0x01, 0xED, 0x79,        // sector count = 1
    0xAF,                          // xor a
    0x0C, 0xED, 0x79,              // LBA low = 0
    0x0C, 0xED, 0x79,              // LBA mid = 0
    0x0C, 0xED, 0x79,              // LBA high = 0
    0x0C, 0x3E, 0xE0, 0xED, 0x79,  // drive/head: master, LBA
    0x0C, 0x3E, 0x30, 0xED, 0x79,  // command: WRITE SECTORS
    0x0E, 0x08,                    // ld c,&08: the data register
    0x3E, 0xA5,                    // ld a,&A5
    0x16, 0x02, 0x1E, 0x00,        // 2 x 256 bytes
    0xED, 0x79,                    // loop: out (c),a
    0x1D, 0x20, 0xFB,              // dec e : jr nz,loop
    0x15, 0x20, 0xF8,              // dec d : jr nz,loop
    0x18, 0xFE,                    // jr $
};

// A board with a Symbiface II whose IDE master is a blank 64K image.
class EmuFrameIdeTest : public EmuFrameTest {
 protected:
  void SetUp() override {
    image_ = std::filesystem::temp_directory_path() / "koncepcja-quit-ide.img";
    FILE* f = fopen(image_.string().c_str(), "wb");
    ASSERT_NE(nullptr, f);
    std::vector<char> const blank(64 * 1024, 0);
    ASSERT_EQ(blank.size(), fwrite(blank.data(), 1, blank.size(), f));
    ASSERT_EQ(0, fclose(f));
    saved_enabled_ = g_symbiface.enabled;
    saved_master_ = g_symbiface.ide_master.image_path;
    g_symbiface.enabled = true;
    g_symbiface.ide_master.image_path = image_.string();
    EmuFrameTest::SetUp();
  }

  void TearDown() override {
    EmuFrameTest::TearDown();
    g_symbiface.enabled = saved_enabled_;
    g_symbiface.ide_master.image_path = saved_master_;
    std::error_code ec;
    std::filesystem::remove(image_, ec);
  }

  std::vector<unsigned char> rom_code() const override {
    return {std::begin(kIdeWriteSector0), std::end(kIdeWriteSector0)};
  }

  std::filesystem::path image_;
  bool saved_enabled_ = false;
  std::string saved_master_;
};

// The quit dialog asks about an IDE image the CPC has written to and not yet
// saved (beads-nfz8). It reads that off the host side, which the frame runner
// brings up to date at every frame boundary, never the board's own flag.
TEST_F(EmuFrameIdeTest, TheQuitDialogSeesUnsavedIdeWrites) {
  subcycle_bridge_debug_sync();  // the frame runner syncs before each frame
  EXPECT_FALSE(subcycle_bridge_ide_altered()) << "nothing written yet";
  uint8_t rows[16];
  for (auto& r : rows) r = 0xFF;
  for (int i = 0; i < 3; ++i) {
    subcycle_bridge_frame(rows, nullptr, /*limit=*/false);
    subcycle_bridge_debug_sync();
  }
  ASSERT_TRUE(subcycle_bridge_machine()->symbiface_dirty())
      << "the program never wrote the sector; the test proves nothing";
  EXPECT_FALSE(driveAltered()) << "no floppy is involved";
  EXPECT_TRUE(subcycle_bridge_ide_altered());
  EXPECT_TRUE(koncpc_quit_should_prompt(
      /*headless=*/false, /*ask_if_unsaved=*/true,
      koncpc_quit_has_unsaved(driveAltered(), subcycle_bridge_ide_altered()),
      /*dialogs_suppressed=*/false));

  // Written back (an exit nobody was asked about), there is nothing to ask.
  subcycle_bridge_write_back_discs();
  EXPECT_FALSE(subcycle_bridge_ide_altered());
}

// Above real time 60 frames a second are converted for the window; at real
// time and below, every one (beads-kxrj).
TEST(BlitThrottle, SixtyASecondAboveRealTime) {
  constexpr uint64_t kFreq = 1000000;
  auto const converted = [](uint64_t period, bool every_frame) {
    BlitThrottle throttle;
    int n = 0;
    for (uint64_t t = 0; t < 10 * kFreq; t += period)
      n += throttle.due(5 * kFreq + t, kFreq, every_frame) ? 1 : 0;
    return n / 10;
  };
  EXPECT_EQ(50, converted(20000, true));
  EXPECT_EQ(25, converted(40000, true));
  EXPECT_NEAR(60, converted(2500, false), 1);   // speed 32
  EXPECT_NEAR(60, converted(10000, false), 1);  // speed 8
  EXPECT_NEAR(60, converted(16000, false), 1);  // speed 5: no beat down to 31
}
