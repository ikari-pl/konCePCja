#pragma once

// A --connect frontend's input sink (beads-3sp.4): the window's keys, the
// joysticks, paste and the virtual keyboard, sent to the remote core over
// KCPC instead of into a local matrix.
//
// The keymap stays here, in the frontend (protocol decision 10): a host key
// becomes a CPCScancode exactly as it does for a local machine, and that
// scancode becomes the matrix lines applyKeypressDirect() would write, each
// one a KEY (SHIFT, row 2 bit 5, and CONTROL, row 2 bit 7, included: on the
// wire they are keys like any other, so the frontend drives them as the local
// path does). The lines of one key go as one input event, all or none.
//
// Order. The core applies each KEY at once, and its keyboard snapshot may be
// taken between two of them; locally applyKeypressDirect() writes all three
// under one lock. So a press sends the modifier lines first and the key line
// last, and a release the key line first: the firmware never scans a key
// without the modifiers it came with. (KCPC has no request that carries
// several lines; the order is what makes it safe.)
//
// Timing. Lines are sent as they happen, and a release is not held back: the
// local keyboard manager's deferred releases count local frames, which a
// frontend does not have. A key held for less than a CPC frame (20 ms) may
// therefore go unseen, as on the real keyboard; a person's keypress lasts
// several frames. Typing that must not lose a character (paste, the virtual
// keyboard) goes as TEXT.
//
// Nothing here waits on the socket: every call queues on the session
// (remote::Session::post_input) and returns.

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "input_sink.h"
#include "kcpc/kcpc_proto.h"
#include "remote_session.h"

namespace remote {

// The matrix lines applyKeypressDirect(key, pressed, release_modifiers)
// writes, in the order they are sent (see "Order"). Empty for an unmapped key
// (low byte 0xFF); a line outside the ten rows the CPC scans is left out.
std::vector<kcpc::KeyRequest> key_lines(CPCScancode key, bool pressed,
                                        bool release_modifiers);
// The same for applyKeyLines(): SHIFT and CONTROL as `modifiers` says.
std::vector<kcpc::KeyRequest> key_lines_with(
    CPCScancode key, bool pressed, std::optional<CPCScancode> modifiers);

// Text in the autocmd encoding of AutoTypeQueue::enqueue_legacy() (plain
// characters, '\a' + a CPC key code, '\f' + an emulator command), as TEXT's
// ~KEY~ syntax, split into requests of at most `max_bytes` (never inside a
// token). What TEXT cannot say is left out and counted in `skipped`: an
// emulator command and a CPC key no token names (CONTROL + a letter or digit
// from the virtual keyboard). A '~', which the CPC cannot type, is left out
// as the local queue leaves it out.
std::vector<std::string> autocmd_to_text(const std::string& autocmd,
                                         std::size_t max_bytes, int& skipped);

// The most TEXT one paste sends; the rest is left out, and the user told.
inline constexpr std::size_t kMaxPasteBytes = 64 * 1024;

class RemoteInputSink final : public InputSink {
 public:
  // `notice` (may be empty) is told why input was not sent: observer,
  // disconnected, queue full, or text the protocol cannot carry. At most once
  // every few seconds per reason, from the thread that sent the input.
  using Notice = std::function<void(const std::string&)>;
  RemoteInputSink(Session& session, Notice notice);

  void key(CPCScancode key, bool pressed, bool release_modifiers) override;
  void key_direct(CPCScancode key, bool pressed,
                  bool release_modifiers) override;
  void type_autocmd(const std::string& text) override;
  // The same, saying how the session took the paste (the text IPC's
  // `remote type`). kQueued also when nothing was left to send. When the
  // paste was cut at kMaxPasteBytes, `cut_at` (may be null) gets the bytes
  // of TEXT queued; it is 0 otherwise.
  InputQueued type_text(const std::string& autocmd,
                        std::size_t* cut_at = nullptr);
  // Focus left the window (decision D-H; the shared core is not paused):
  // after everything queued before it, the keys this frontend holds go up,
  // and only those (see kFocusRelease in remote_input.cpp).
  void release_all();

 private:
  // Queues text, and tells the user when it was not taken.
  InputQueued post(std::vector<InputOp> event);
  void tell(InputQueued why);

  Session& session_;
  Notice notice_;
  std::mutex keys_mutex_;  // modifiers_, and the order keys are queued in
  ModifierLines modifiers_;
  std::mutex mutex_;  // the three below: the window and the text IPC
  std::int64_t last_notice_ms_ = 0;
  InputQueued last_notice_ = InputQueued::kQueued;
  std::uint32_t next_paste_ = 0;
};

}  // namespace remote
