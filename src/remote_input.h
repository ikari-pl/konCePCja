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
// path does). Text goes as TEXT, so the core's AutoTypeQueue types it in step
// with its own keyboard scans.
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
#include <string>
#include <vector>

#include "input_sink.h"
#include "kcpc/kcpc_proto.h"
#include "remote_session.h"

namespace remote {

// The matrix lines applyKeypressDirect(key, pressed, release_modifiers)
// writes, in the order it writes them. Empty for an unmapped key (low byte
// 0xFF) and for a line outside the ten rows the CPC scans.
std::vector<kcpc::KeyRequest> key_lines(CPCScancode key, bool pressed,
                                        bool release_modifiers);

// Text in AutoTypeQueue::enqueue_legacy()'s encoding, as TEXT's ~KEY~ syntax,
// split into requests of at most `max_bytes` (never inside a token). What
// TEXT cannot say is left out and counted in `skipped`: an emulator command
// ('\f' + code) and a CPC key no token names (CONTROL + a letter or digit
// from the virtual keyboard). A '~', which the CPC cannot type, is left out
// as the local queue leaves it out.
std::vector<std::string> legacy_to_text(const std::string& legacy,
                                        std::size_t max_bytes, int& skipped);

class RemoteInputSink final : public InputSink {
 public:
  // `notice` (may be empty) is told why input was not sent: observer,
  // disconnected, or text the protocol cannot carry. At most once every few
  // seconds per reason, from the thread that sent the input.
  using Notice = std::function<void(const std::string&)>;
  RemoteInputSink(Session& session, Notice notice);

  void key(CPCScancode key, bool pressed, bool release_modifiers) override;
  void key_direct(CPCScancode key, bool pressed,
                  bool release_modifiers) override;
  void type_legacy(const std::string& text) override;
  // KEYS_RELEASE, after everything queued before it: focus left the window
  // (decision D-H; the shared core is not paused).
  void release_all();

 private:
  void post(InputOp op);
  void tell(InputQueued why);

  Session& session_;
  Notice notice_;
  std::mutex notice_mutex_;  // the two below: the window and the text IPC
  std::int64_t last_notice_ms_ = 0;
  InputQueued last_notice_ = InputQueued::kQueued;
};

}  // namespace remote
