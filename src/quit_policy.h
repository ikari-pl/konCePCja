// konCePCja — quit policy: when may an exit raise the "unsaved disk" dialog?
//
// Pure decisions, no SDL, so the rules are unit-testable. The host shell
// (kon_cpc_ja.cpp) feeds in the live state.
#pragma once

#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>

// A quit reaches cleanExit() either from a user gesture (window close, F10,
// the native Quit item) or programmatically (IPC `quit`, SIGTERM/SIGINT,
// -E/--exit-after, -B/--exit-on-break). Only a gesture may block on a
// native modal: nobody is there to answer one raised by a script, and a
// test harness that terminates the emulator with a dirty disk would hang
// on it — or, worse, pop it onto the maintainer's desktop.
//
// KONCPC_NO_DIALOGS=1 in the environment suppresses the dialog for every
// path. Harnesses set it so no test can ever raise a modal.
inline bool koncpc_quit_can_prompt(bool headless, bool ask_if_unsaved,
                                   bool dialogs_suppressed) {
  return !headless && !dialogs_suppressed && ask_if_unsaved;
}

inline bool koncpc_quit_should_prompt(bool headless, bool ask_if_unsaved,
                                      bool drive_altered,
                                      bool dialogs_suppressed) {
  return koncpc_quit_can_prompt(headless, ask_if_unsaved, dialogs_suppressed) &&
         drive_altered;
}

// What a quit with nothing written back would lose: a disc in either drive
// with unsaved writes, or a Symbiface II IDE image with them (the board works
// on a copy of each image). Quit only: driveAltered() alone still gates the
// other prompts (reset, an Options restart), which leave the IDE image's
// writes alone or write them back on the rebuild (beads-nfz8).
inline bool koncpc_quit_has_unsaved(bool disc_altered, bool ide_altered) {
  return disc_altered || ide_altered;
}

// The first line of the quit dialog, naming what has unsaved writes.
inline std::string koncpc_quit_unsaved_message(bool disc_altered,
                                               bool ide_altered) {
  const char* what = "a disk";
  if (ide_altered) {
    what = disc_altered ? "a disk and to the Symbiface II IDE hard disk image"
                        : "the Symbiface II IDE hard disk image";
  }
  return std::string("You have unsaved changes to ") + what + ".";
}

// Whether an exit writes a disc's unsaved writes back to its file, as an
// eject does. Every exit nobody was asked about does: a real CPC's writes are
// on the disc. Only a user who was shown the dialog and answered "Quit
// anyway?" with yes has chosen to drop them (a "no" never reaches the exit).
inline bool koncpc_quit_writes_back_discs(bool user_was_asked) {
  return !user_was_asked;
}

// What is unsaved at a moment, as a mask: drive A, drive B, the IDE image.
inline unsigned koncpc_unsaved_mask(bool drive_a, bool drive_b, bool ide) {
  return (drive_a ? 1U : 0U) | (drive_b ? 2U : 0U) | (ide ? 4U : 0U);
}

// How long the answer to an update's quit stands. The updater quits the app
// a moment after it is told to go ahead (Sparkle's installer sends the quit
// within a second or two); anything later is some other quit.
inline constexpr int64_t kUpdateQuitAnswerMs = 5000;

// Whether the answer the user gave to an update's quit (asked before the
// installer was told to go ahead) also covers this quit, so it is not asked
// again. Only a quit that would ask (`ask_if_unsaved`: a gesture, or the
// updater's own quit; never a scripted one, which writes the discs back),
// only while what is unsaved is what it was when the user answered, and only
// within kUpdateQuitAnswerMs of the answer. The answer is used once: whatever
// this returns, the caller forgets it.
inline bool koncpc_update_quit_answer_holds(bool ask_if_unsaved,
                                            unsigned unsaved_then,
                                            unsigned unsaved_now,
                                            int64_t elapsed_ms) {
  return ask_if_unsaved && unsaved_then == unsaved_now && elapsed_ms >= 0 &&
         elapsed_ms <= kUpdateQuitAnswerMs;
}

// A boolean KONCPC_* environment switch: unset, empty, or one of the usual
// off spellings ("0", "false", "no", "off", any case) is off; anything else is
// on. Spelling `KONCPC_NO_DIALOGS=false` and getting dialogs suppressed is the
// kind of surprise that only ever shows up as a modal on someone's desktop.
inline bool koncpc_env_flag_on(const char* value) {
  if (value == nullptr || value[0] == '\0') {
    return false;
  }
  std::string lowered;
  for (const char* p = value; *p != '\0'; ++p) {
    lowered.push_back(
        static_cast<char>(std::tolower(static_cast<unsigned char>(*p))));
  }
  return !(lowered == "0" || lowered == "false" || lowered == "no" ||
           lowered == "off");
}

// KONCPC_NO_DIALOGS: on suppresses every native modal.
inline bool koncpc_dialogs_suppressed_by_env(const char* value) {
  return koncpc_env_flag_on(value);
}

// A start that fails is told in a native box, since a program opened from the
// desktop has no terminal to print in. Not in a scripted run, and not without
// a real screen (`video_driver` is SDL's name for it, null when there is none:
// the box is then the only thing that can still be shown).
inline bool koncpc_startup_failure_in_a_box(bool headless,
                                            bool dialogs_suppressed,
                                            bool scripted_exit,
                                            const char* video_driver) {
  if (headless || dialogs_suppressed || scripted_exit) return false;
  std::string const driver = video_driver != nullptr ? video_driver : "";
  return driver != "dummy" && driver != "offscreen";
}

// KONCPC_EXIT is both a gesture (F10, the ImGui menu, the native Quit item —
// all dispatched on the main thread) and a script step (`-a KONCPC_EXIT`,
// replayed by the autotype queue on the Z80 thread). Only the gesture asks.
inline bool koncpc_exit_action_asks(bool on_main_thread) {
  return on_main_thread;
}

// A signalled exit reports the shell convention 128+signo (130 for SIGINT,
// 143 for SIGTERM) rather than a success code — and, being non-zero, it also
// skips the settings save that only a clean exit performs.
inline int koncpc_signal_exit_code(int sig) { return 128 + sig; }

// Carries a quit requested off the main thread (IPC, Z80, HTTP, telnet) to the
// main thread, which alone may prompt and tear down. The main thread takes it
// from SDL_EVENT_QUIT in the GUI and from the loop top in headless mode, where
// no SDL events are polled. Taking empties the box, so a later QUIT that SDL
// raises on its own reads "nothing posted" instead of a stale request.
//
// The whole request lives in ONE atomic word, so a post() is observed as a
// unit. Written as three separate atomics, two threads quitting at the same
// instant (IPC `quit 5` while an --exit-after deadline fires on the Z80
// thread) could have the main thread read one poster's code next to the
// other's ask flag — and an aux-thread caller that ever forgets the
// ask_if_unsaved=false argument (the parameter defaults to true) would then
// reintroduce the very dialog this policy exists to suppress.
//
// Layout of the word:
//   bit 31     pending
//   bit 30     ask_if_unsaved
//   bits 0-7   exit code
// Eight bits is the whole exit code a process can report: _exit() hands the
// low byte to the parent's wait status. So the box stores `code & 0xFF` and
// take() reports 0..255 — `quit -1` becomes 255 and `quit 256` becomes 0,
// which is exactly what the shell would have seen anyway.
class QuitMailbox {
 public:
  struct Request {
    int code;
    bool ask_if_unsaved;
  };

  void post(int code, bool ask_if_unsaved) {
    word_.store(pack(code, ask_if_unsaved), std::memory_order_release);
  }

  std::optional<Request> take() {
    const uint32_t word = word_.exchange(0, std::memory_order_acquire);
    if ((word & kPending) == 0) {
      return std::nullopt;
    }
    return Request{static_cast<int>(word & kCodeMask), (word & kAsk) != 0};
  }

 private:
  static constexpr uint32_t kPending = 1U << 31;
  static constexpr uint32_t kAsk = 1U << 30;
  static constexpr uint32_t kCodeMask = 0xFFU;

  static uint32_t pack(int code, bool ask_if_unsaved) {
    return kPending | (ask_if_unsaved ? kAsk : 0U) |
           (static_cast<uint32_t>(code) & kCodeMask);
  }

  static_assert(std::atomic<uint32_t>::is_always_lock_free,
                "the quit mailbox is posted from aux threads and must not "
                "take a lock");
  std::atomic<uint32_t> word_{0};
};
