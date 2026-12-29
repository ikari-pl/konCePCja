// Quit policy: only a user gesture may raise the unsaved-disk dialog.
#include "quit_policy.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

TEST(QuitPolicy, PromptsOnlyForAGestureWithADirtyDiskInTheGui) {
  EXPECT_TRUE(koncpc_quit_should_prompt(/*headless=*/false,
                                        /*ask_if_unsaved=*/true,
                                        /*drive_altered=*/true,
                                        /*dialogs_suppressed=*/false));
}

TEST(QuitPolicy, ProgrammaticQuitNeverPrompts) {
  // IPC `quit`, SIGTERM, --exit-after and --exit-on-break all pass
  // ask_if_unsaved=false. This is the flag that used to be lost on the hop
  // from an auxiliary thread to the main thread.
  EXPECT_FALSE(
      koncpc_quit_should_prompt(false, /*ask_if_unsaved=*/false, true, false));
}

TEST(QuitPolicy, HeadlessNeverPrompts) {
  EXPECT_FALSE(koncpc_quit_should_prompt(/*headless=*/true, true, true, false));
}

TEST(QuitPolicy, CleanDiskNeverPrompts) {
  EXPECT_FALSE(
      koncpc_quit_should_prompt(false, true, /*drive_altered=*/false, false));
}

TEST(QuitPolicy, EnvSuppressionWinsOverAGesture) {
  EXPECT_FALSE(koncpc_quit_should_prompt(false, true, true,
                                         /*dialogs_suppressed=*/true));
}

TEST(QuitPolicy, EnvVariableParsing) {
  EXPECT_FALSE(koncpc_dialogs_suppressed_by_env(nullptr));
  EXPECT_FALSE(koncpc_dialogs_suppressed_by_env(""));
  EXPECT_FALSE(koncpc_dialogs_suppressed_by_env("0"));
  EXPECT_TRUE(koncpc_dialogs_suppressed_by_env("1"));
  EXPECT_TRUE(koncpc_dialogs_suppressed_by_env("yes"));
  // The usual off spellings mean off, in any case: setting the variable to
  // "false" and getting dialogs suppressed anyway is a surprise nobody wants
  // to debug through a modal on their desktop.
  EXPECT_FALSE(koncpc_dialogs_suppressed_by_env("false"));
  EXPECT_FALSE(koncpc_dialogs_suppressed_by_env("FALSE"));
  EXPECT_FALSE(koncpc_dialogs_suppressed_by_env("no"));
  EXPECT_FALSE(koncpc_dialogs_suppressed_by_env("No"));
  EXPECT_FALSE(koncpc_dialogs_suppressed_by_env("off"));
  EXPECT_FALSE(koncpc_dialogs_suppressed_by_env("OFF"));
  // Anything else still suppresses — including a word that merely starts
  // with an off spelling.
  EXPECT_TRUE(koncpc_dialogs_suppressed_by_env("offline"));
  EXPECT_TRUE(koncpc_dialogs_suppressed_by_env("true"));
}

TEST(QuitPolicy, ExitActionAsksOnlyOnTheMainThread) {
  // F10, the ImGui menu and the native Quit item dispatch KONCPC_EXIT on the
  // main thread; `-a KONCPC_EXIT` is replayed on the Z80 thread and used to
  // raise the dialog too.
  EXPECT_TRUE(koncpc_exit_action_asks(/*on_main_thread=*/true));
  EXPECT_FALSE(koncpc_exit_action_asks(/*on_main_thread=*/false));
}

TEST(QuitPolicy, OnlyAUserWhoWasAskedCanDropADiscsWrites) {
  // Nobody asked (IPC `quit`, a signal, --exit-after, KONCPC_NO_DIALOGS):
  // the writes go back to the disc's file, as on an eject (beads-lgul).
  EXPECT_TRUE(koncpc_quit_writes_back_discs(/*user_was_asked=*/false));
  // The user answered "Quit anyway?" with yes: they chose to drop them.
  EXPECT_FALSE(koncpc_quit_writes_back_discs(/*user_was_asked=*/true));
}

TEST(QuitPolicy, SignalExitCodeFollowsTheShellConvention) {
  EXPECT_EQ(koncpc_signal_exit_code(2), 130);   // SIGINT
  EXPECT_EQ(koncpc_signal_exit_code(15), 143);  // SIGTERM
  EXPECT_NE(koncpc_signal_exit_code(15), 0);    // never reads as success
}

TEST(QuitMailbox, EmptyUntilPosted) {
  QuitMailbox box;
  EXPECT_FALSE(box.take().has_value());
}

TEST(QuitMailbox, CarriesCodeAndAskAcrossTheHop) {
  // The flag that used to be lost: an IPC `quit 3` posts ask=false, and the
  // main thread must read exactly that, not the gesture default.
  QuitMailbox box;
  box.post(3, /*ask_if_unsaved=*/false);
  auto quit = box.take();
  ASSERT_TRUE(quit.has_value());
  EXPECT_EQ(quit->code, 3);
  EXPECT_FALSE(quit->ask_if_unsaved);
}

TEST(QuitMailbox, TakingEmptiesTheBox) {
  // A second QUIT (SDL raising one on its own) must not replay the first
  // request's code or its ask=false.
  QuitMailbox box;
  box.post(1, false);
  ASSERT_TRUE(box.take().has_value());
  EXPECT_FALSE(box.take().has_value());
}

TEST(QuitMailbox, LatestPostWins) {
  QuitMailbox box;
  box.post(1, true);
  box.post(4, false);
  auto quit = box.take();
  ASSERT_TRUE(quit.has_value());
  EXPECT_EQ(quit->code, 4);
  EXPECT_FALSE(quit->ask_if_unsaved);
}

TEST(QuitMailbox, ExitCodesRoundTripThroughTheLowByte) {
  // The box carries the exit code in 8 bits because that is all a process
  // exit status has: _exit() hands the low byte to the parent's wait status,
  // so `quit -1` is 255 and `quit 256` is 0 either way. Pinned here so the
  // packing can never quietly start eating a bit of the code.
  const struct {
    int posted;
    int expected;
  } cases[] = {{0, 0},     {1, 1},      {3, 3},           {143, 143},
               {255, 255}, {256, 0},    {257, 1},         {-1, 255},
               {-2, 254},  {1000, 232}, {0x7FFFFFFF, 255}};
  for (const auto& c : cases) {
    QuitMailbox box;
    box.post(c.posted, false);
    auto quit = box.take();
    ASSERT_TRUE(quit.has_value()) << "posted " << c.posted;
    EXPECT_EQ(quit->code, c.expected) << "posted " << c.posted;
    EXPECT_FALSE(quit->ask_if_unsaved) << "posted " << c.posted;
    EXPECT_GE(quit->code, 0);
    EXPECT_LE(quit->code, 255);
  }
}

TEST(QuitMailbox, PostIsObservedAsAWholeRequest) {
  // Two threads quitting at the same instant must never have the main thread
  // read one poster's code beside the other's ask flag. Written as separate
  // atomics that mix happens often enough to catch here: an aux caller that
  // forgets ask_if_unsaved=false would then resurrect the dialog this policy
  // exists to suppress.
  //
  // Only two pairings are ever posted, so any other pairing is a tear.
  //
  // The take loop runs until it has seen enough requests, not for a fixed
  // number of spins: on Windows a std::thread can take longer to get going
  // than 200000 empty take() calls do, so a fixed count finished before
  // either poster had posted once and the test failed as vacuous.
  std::atomic<int> started{0};
  std::atomic<bool> go{false};
  std::atomic<bool> stop{false};
  QuitMailbox box;

  std::thread poster_a([&] {
    started.fetch_add(1);
    while (!go.load()) {
    }
    while (!stop.load()) {
      box.post(7, false);
    }
  });
  std::thread poster_b([&] {
    started.fetch_add(1);
    while (!go.load()) {
    }
    while (!stop.load()) {
      box.post(200, true);
    }
  });

  while (started.load() < 2) {
    std::this_thread::yield();
  }
  go.store(true);
  constexpr int kWantedTakes = 20000;
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  int taken = 0;
  int torn = 0;
  while (taken < kWantedTakes && std::chrono::steady_clock::now() < deadline) {
    if (auto quit = box.take()) {
      ++taken;
      const bool a = quit->code == 7 && !quit->ask_if_unsaved;
      const bool b = quit->code == 200 && quit->ask_if_unsaved;
      if (!a && !b) {
        ++torn;
      }
    }
  }
  stop.store(true);
  poster_a.join();
  poster_b.join();

  EXPECT_GT(taken, 0) << "the racers never landed a request; test is vacuous";
  EXPECT_EQ(torn, 0);
}

TEST(QuitPolicy, AnUnsavedIdeImageCountsAsMuchAsADisc) {
  // The board keeps the Symbiface II IDE image in memory: quitting without a
  // write-back loses the sectors the CPC wrote, just as for a floppy
  // (beads-nfz8).
  EXPECT_FALSE(koncpc_quit_has_unsaved(/*disc=*/false, /*ide=*/false));
  EXPECT_TRUE(koncpc_quit_has_unsaved(/*disc=*/true, /*ide=*/false));
  EXPECT_TRUE(koncpc_quit_has_unsaved(/*disc=*/false, /*ide=*/true));
  // IDE dirty, both floppies clean: the gesture is asked about.
  EXPECT_TRUE(koncpc_quit_should_prompt(
      false, true, koncpc_quit_has_unsaved(false, true), false));
}

TEST(QuitPolicy, TheDialogNamesWhatWouldBeLost) {
  std::string const disc = koncpc_quit_unsaved_message(true, false);
  std::string const ide = koncpc_quit_unsaved_message(false, true);
  std::string const both = koncpc_quit_unsaved_message(true, true);
  EXPECT_EQ("You have unsaved changes to a disk.", disc);
  EXPECT_NE(std::string::npos, ide.find("Symbiface II IDE"));
  EXPECT_EQ(std::string::npos, ide.find("a disk "));
  EXPECT_NE(std::string::npos, both.find("a disk"));
  EXPECT_NE(std::string::npos, both.find("Symbiface II IDE"));
}

// The answer to an update's quit covers only the updater's own quit, the one
// that follows within a few seconds with nothing more left unsaved.
TEST(UpdateQuitAnswer, HoldsForTheUpdatersQuitThatFollows) {
  const unsigned dirty_a = koncpc_unsaved_mask(true, false, false);
  EXPECT_TRUE(koncpc_update_quit_answer_holds(true, dirty_a, dirty_a, 0));
  EXPECT_TRUE(koncpc_update_quit_answer_holds(true, dirty_a, dirty_a,
                                              kUpdateQuitAnswerMs));
  EXPECT_TRUE(koncpc_update_quit_answer_holds(true, 0, 0, 1200));
}

TEST(UpdateQuitAnswer, AScriptedQuitIsNeverCovered) {
  // A scripted quit writes the discs back; an answer to drop them must not
  // reach it.
  const unsigned dirty_a = koncpc_unsaved_mask(true, false, false);
  EXPECT_FALSE(koncpc_update_quit_answer_holds(false, dirty_a, dirty_a, 10));
  EXPECT_FALSE(koncpc_update_quit_answer_holds(false, 0, 0, 10));
}

TEST(UpdateQuitAnswer, AnythingWrittenSinceAsksAgain) {
  const unsigned none = koncpc_unsaved_mask(false, false, false);
  const unsigned a = koncpc_unsaved_mask(true, false, false);
  const unsigned a_and_ide = koncpc_unsaved_mask(true, false, true);
  EXPECT_FALSE(koncpc_update_quit_answer_holds(true, none, a, 10));
  EXPECT_FALSE(koncpc_update_quit_answer_holds(true, a, a_and_ide, 10));
}

TEST(UpdateQuitAnswer, ALaterQuitAsksAgain) {
  const unsigned a = koncpc_unsaved_mask(true, false, false);
  EXPECT_FALSE(
      koncpc_update_quit_answer_holds(true, a, a, kUpdateQuitAnswerMs + 1));
  EXPECT_FALSE(koncpc_update_quit_answer_holds(true, a, a, 120000));
  // A clock that went backwards proves nothing about how long it was.
  EXPECT_FALSE(koncpc_update_quit_answer_holds(true, a, a, -1));
}

TEST(UpdateQuitAnswer, TheMaskNamesEachMediumApart) {
  EXPECT_EQ(0U, koncpc_unsaved_mask(false, false, false));
  EXPECT_NE(koncpc_unsaved_mask(true, false, false),
            koncpc_unsaved_mask(false, true, false));
  EXPECT_NE(koncpc_unsaved_mask(false, true, false),
            koncpc_unsaved_mask(false, false, true));
  EXPECT_EQ(7U, koncpc_unsaved_mask(true, true, true));
}

TEST(QuitPolicy, AFailedStartIsShownOnlyToSomebodyAtAScreen) {
  EXPECT_TRUE(koncpc_startup_failure_in_a_box(false, false, false, "cocoa"));
  EXPECT_TRUE(koncpc_startup_failure_in_a_box(false, false, false, nullptr));
  EXPECT_FALSE(koncpc_startup_failure_in_a_box(true, false, false, nullptr));
  EXPECT_FALSE(koncpc_startup_failure_in_a_box(false, true, false, "cocoa"));
  EXPECT_FALSE(koncpc_startup_failure_in_a_box(false, false, true, "cocoa"));
  EXPECT_FALSE(koncpc_startup_failure_in_a_box(false, false, false, "dummy"));
  EXPECT_FALSE(
      koncpc_startup_failure_in_a_box(false, false, false, "offscreen"));
}
