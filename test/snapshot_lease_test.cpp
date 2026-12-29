/* Every GUI way to save or load a snapshot, or to start and stop a session
 * recording, holds the machine still while it works: beside a running frame
 * the state read or written would be from different moments.
 *
 * A frame that never ends (StuckZ80Thread) shows it: the operation must give
 * up, touch nothing and leave the run state as it was.
 */

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#include "emu_frame.h"
#include "errors.h"
#include "ipc_mru.h"
#include "keyboard.h"
#include "koncepcja.h"
#include "session_recording.h"
#include "slotshandler.h"
#include "startup_manifest.h"
#include "stuck_z80_thread.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"
#include "test_bridge_rom.h"

extern t_CPC CPC;

namespace {

using koncpc_test::StuckZ80Thread;

constexpr size_t kProbe = 0x8000;

class SnapshotLeaseTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(rom_.started());
    dir_ = std::filesystem::temp_directory_path() /
           ("koncepcja-snapshot-lease-" +
            std::to_string(startup_manifest_self_pid()));
    std::filesystem::remove_all(dir_);
    std::filesystem::create_directories(dir_);
    saved_snap_path_ = CPC.snap_path;
    saved_mru_ = CPC.mru_snaps;
    saved_slot_ = CPC.snapshot;
    CPC.snap_path = dir_.string();
    was_paused_ = CPC.paused;
    if (!CPC.paused) g_emu_paused.store(false);
    cpc_resume();
    ASSERT_FALSE(CPC.paused);
  }
  void TearDown() override {
    session_stop();
    ipc_mru_apply_staged(false);  // what Quick Save put on the Recent list
    CPC.mru_snaps = saved_mru_;
    CPC.snap_path = saved_snap_path_;
    CPC.snapshot = saved_slot_;
    if (was_paused_) cpc_pause();
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  size_t files() const {
    size_t n = 0;
    for ([[maybe_unused]] auto const& entry :
         std::filesystem::directory_iterator(dir_))
      ++n;
    return n;
  }
  std::string path(const char* name) const { return (dir_ / name).string(); }
  static uint8_t probe() { return subcycle_bridge_machine()->ram_read(kProbe); }
  static void set_probe(uint8_t value) {
    subcycle_bridge_machine()->ram_write(kProbe, value);
  }

  TestBridgeRom rom_{{0xF3, 0x18, 0xFE}};  // DI : JR $
  std::filesystem::path dir_;
  std::string saved_snap_path_;
  std::vector<std::string> saved_mru_;
  t_slot saved_slot_;
  bool was_paused_ = false;
};

TEST_F(SnapshotLeaseTest, QuickSaveAndQuickLoadDoNotTouchARunningFrame) {
  {
    StuckZ80Thread const stuck(30);
    koncpc_menu_action(KONCPC_SNAPSHOT);
    EXPECT_EQ(0u, files()) << "saved beside a running frame";
    EXPECT_FALSE(CPC.paused);
  }
  set_probe(0x11);
  koncpc_menu_action(KONCPC_SNAPSHOT);
  EXPECT_EQ(1u, files());
  EXPECT_FALSE(CPC.paused);

  set_probe(0x22);
  {
    StuckZ80Thread const stuck(30);
    // The refused save must not become what Quick Load loads.
    koncpc_menu_action(KONCPC_SNAPSHOT);
    koncpc_menu_action(KONCPC_LD_SNAP);
    EXPECT_EQ(0x22, probe()) << "loaded beside a running frame";
  }
  koncpc_menu_action(KONCPC_LD_SNAP);
  EXPECT_EQ(0x11, probe());
  EXPECT_FALSE(CPC.paused);
}

// Quick Load with nothing saved in this session takes the newest quick
// snapshot of an earlier one, and leaves other snapshots alone.
TEST_F(SnapshotLeaseTest, QuickLoadFindsTheLastSnapshotOfAnEarlierSession) {
  set_probe(0x11);
  koncpc_menu_action(KONCPC_LD_SNAP);  // none there: nothing happens
  EXPECT_EQ(0x11, probe());

  set_probe(0x44);
  EXPECT_EQ(0, snapshot_save_alone(path("snapshot_20200101_000000.sna")));
  set_probe(0x55);
  EXPECT_EQ(0, snapshot_save_alone(path("snapshot_20250101_000000.sna")));
  set_probe(0x66);
  EXPECT_EQ(0, snapshot_save_alone(path("zz-other.sna")));
  set_probe(0x77);
  koncpc_menu_action(KONCPC_LD_SNAP);
  EXPECT_EQ(0x55, probe());
}

int g_resets = 0;

// A frontend shows another program from here on, so it is told, whichever
// way the snapshot came.
TEST_F(SnapshotLeaseTest, EveryLoadIsAnnouncedAsAReset) {
  std::string const sna = path("state.sna");
  std::string const ksr = path("state.ksr");
  ASSERT_EQ(0, snapshot_save_alone(sna));
  ASSERT_EQ(SessionStart::Ok, session_start_recording(ksr));
  g_session.record_frame_sync();
  ASSERT_TRUE(session_stop());

  g_resets = 0;
  cpc_set_run_state_observer([](const CpcRunEvent& event) {
    if (event.kind == CpcRunEventKind::Reset) ++g_resets;
  });
  EXPECT_EQ(0, snapshot_load_alone(sna));
  EXPECT_EQ(1, g_resets);
  EXPECT_EQ(0, snapshot_insert(sna));
  EXPECT_EQ(2, g_resets);
  EXPECT_EQ(SessionStart::Ok, session_start_playback(ksr));
  EXPECT_EQ(3, g_resets);
  EXPECT_NE(0, snapshot_load_alone(ksr));
  EXPECT_EQ(3, g_resets) << "nothing was loaded";
  cpc_set_run_state_observer(nullptr);
}

TEST_F(SnapshotLeaseTest, TheHelpersFailClosedAndPutTheRunStateBack) {
  std::string const sna = path("state.sna");
  set_probe(0x11);
  ASSERT_EQ(0, snapshot_save_alone(sna));
  set_probe(0x22);
  {
    StuckZ80Thread const stuck(30);
    EXPECT_EQ(ERR_Z80_NOT_IDLE, snapshot_save_alone(path("other.sna")));
    EXPECT_EQ(ERR_Z80_NOT_IDLE, snapshot_load_alone(sna));
    EXPECT_EQ(ERR_Z80_NOT_IDLE, snapshot_insert(sna));
    EXPECT_FALSE(CPC.paused);
  }
  EXPECT_EQ(1u, files());
  EXPECT_EQ(0x22, probe());

  EXPECT_EQ(0, snapshot_load_alone(sna));
  EXPECT_EQ(0x11, probe());
  set_probe(0x22);
  EXPECT_EQ(0, snapshot_insert(sna));
  EXPECT_EQ(0x11, probe());
  EXPECT_FALSE(CPC.paused);

  cpc_pause();
  EXPECT_EQ(0, snapshot_load_alone(sna));
  EXPECT_TRUE(CPC.paused) << "a paused machine stays paused";
  cpc_resume();
}

// The pause hub holds no lease but an IPC command may, and an autotype
// ~KONCPC_SNAPSHOT~ runs on the frame runner inside its own turn.
TEST_F(SnapshotLeaseTest, TheyWorkUnderAnOuterLeaseAndInsideAFrameTurn) {
  cpc_set_idle_timeout_ms(200);
  {
    CpcPauseLease outer;
    ASSERT_TRUE(outer.idle());
    EXPECT_EQ(0, snapshot_save_alone(path("nested.sna")));
    EXPECT_TRUE(CPC.paused) << "still the outer holder's";
    outer.restore_run_state();
  }
  EXPECT_FALSE(CPC.paused);
  {
    EmuFrameTurn const turn(/*idle_after=*/true);
    ASSERT_TRUE(turn.entered());
    EXPECT_EQ(0, snapshot_save_alone(path("turn.sna")));
  }
  EXPECT_FALSE(CPC.paused);
  cpc_set_idle_timeout_ms(kCpcIdleTimeoutMs);
}

TEST_F(SnapshotLeaseTest, ASessionStartsAndStopsOnlyWithTheMachineHeld) {
  std::string const ksr = path("run.ksr");
  {
    StuckZ80Thread const stuck(30);
    EXPECT_EQ(SessionStart::NotIdle, session_start_recording(ksr));
    EXPECT_EQ(0u, files());
  }
  EXPECT_EQ(SessionState::IDLE, g_session.state());

  set_probe(0x11);
  ASSERT_EQ(SessionStart::Ok, session_start_recording(ksr));
  EXPECT_EQ(SessionStart::SessionFailed, session_start_recording(ksr));
  g_session.record_frame_sync();
  {
    StuckZ80Thread const stuck(30);
    EXPECT_FALSE(session_stop());
    EXPECT_EQ(SessionState::RECORDING, g_session.state());
  }
  EXPECT_TRUE(session_stop());
  EXPECT_EQ(SessionState::IDLE, g_session.state());

  set_probe(0x22);
  {
    StuckZ80Thread const stuck(30);
    EXPECT_EQ(SessionStart::NotIdle, session_start_playback(ksr));
    EXPECT_EQ(SessionState::IDLE, g_session.state());
    EXPECT_EQ(0x22, probe());
  }
  EXPECT_EQ(SessionStart::Ok, session_start_playback(ksr));
  EXPECT_EQ(SessionState::PLAYING, g_session.state());
  EXPECT_EQ(0x11, probe());
  EXPECT_FALSE(CPC.paused);
}

// A recording whose snapshot the machine refuses is not a replay.
TEST_F(SnapshotLeaseTest, PlaybackEndsWhenItsSnapshotDoesNotLoad) {
  std::string const sna = path("bad.sna");
  std::string const ksr = path("bad.ksr");
  FILE* f = fopen(sna.c_str(), "wb");
  ASSERT_NE(nullptr, f);
  EXPECT_EQ(1u, fwrite("not a snapshot", 14, 1, f));
  ASSERT_EQ(0, fclose(f));
  SessionRecorder rec;
  ASSERT_TRUE(rec.start_recording(ksr, sna));
  ASSERT_TRUE(rec.stop_recording());

  EXPECT_EQ(SessionStart::SnapshotFailed, session_start_playback(ksr));
  EXPECT_EQ(SessionState::IDLE, g_session.state());
}

}  // namespace

namespace {

std::vector<uint8_t> bytes_of(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// The header is what other emulators start from; KCDV holds the exact cycle.
constexpr size_t kHeaderPc = offsetof(t_SNA_header, PC);
constexpr size_t kHeaderR = offsetof(t_SNA_header, R);

}  // namespace

// Stopped on a breakpoint, the machine has fetched the instruction there and
// not run it.
TEST_F(SnapshotLeaseTest, HeaderAtABreakpointStartsWithItsInstruction) {
  subcycle::Machine* m = subcycle_bridge_machine();
  for (int i = 0; i < 3; ++i) m->run_frame();
  m->finish_instruction();
  ASSERT_EQ(m->regs().pc, 1);
  const uint8_t r = m->regs().r;
  ASSERT_TRUE(subcycle_bridge_park_on_fetch(1));
  const std::vector<uint8_t> before = m->save_devices(true);
  ASSERT_EQ(0, snapshot_save(path("bp.sna")));
  EXPECT_TRUE(m->save_devices(true) == before) << "the machine moved";
  const std::vector<uint8_t> f = bytes_of(path("bp.sna"));
  ASSERT_GT(f.size(), sizeof(t_SNA_header));
  EXPECT_EQ(f[kHeaderPc], 1);
  EXPECT_EQ(f[kHeaderPc + 1], 0);
  EXPECT_EQ(f[kHeaderR], r);
}

// Parked inside an instruction, a snapshot is of the moment after it.
TEST_F(SnapshotLeaseTest, HeaderIsOfAnInstructionBoundary) {
  subcycle::Machine* m = subcycle_bridge_machine();
  m->set_run_tier(subcycle::Machine::RunTier::Faithful);
  // JR $ is longer than its fetch: a frame ends inside it sooner or later.
  int frames = 0;
  do {
    m->run_frame();
  } while (m->at_instruction_boundary() && ++frames < 50);
  ASSERT_FALSE(m->at_instruction_boundary());
  ASSERT_EQ(0, snapshot_save(path("mid.sna")));
  EXPECT_TRUE(m->at_instruction_boundary());
  const std::vector<uint8_t> f = bytes_of(path("mid.sna"));
  ASSERT_GT(f.size(), sizeof(t_SNA_header));
  EXPECT_EQ(f[kHeaderPc], 1);
  EXPECT_EQ(f[kHeaderPc + 1], 0);
}
