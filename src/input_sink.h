#pragma once

// The input seam (beads-3sp.4): where the host's keys, joysticks and typed
// text go once the keymap (InputMapper) has turned them into CPC terms.
//
// A local machine's sink is the keyboard manager (applyKeypress() and
// KeyboardManager::apply_direct()) and the AutoTypeQueue, so the GUI without
// --connect pays one indirect call per event. A --connect frontend installs a
// sink of its own (remote_input.h) that sends the same matrix lines and text to
// the core over KCPC.
//
// Who calls it: the joystick paths (gamepads, raw joysticks, the keys a
// joystick presses in joystick-presses-keys mode), the virtual joystick,
// paste and the virtual keyboard, and in --connect the window's own keys.
// The local main loop's keyboard handling calls applyKeypress() directly, as
// it always has: it never runs in --connect. So do its mouse paths (the
// mouse as a joystick, the AMX and Symbiface mice, the light gun), which a
// frontend does not send yet (beads-bhwn).

#include <atomic>
#include <string>

#include "keyboard.h"

class InputSink {
 public:
  InputSink() = default;
  virtual ~InputSink() = default;
  InputSink(const InputSink&) = delete;
  InputSink& operator=(const InputSink&) = delete;
  InputSink(InputSink&&) = delete;
  InputSink& operator=(InputSink&&) = delete;

  // A host key, as applyKeypress(): locally through the keyboard manager
  // (which may hold a release back until the firmware has read the key) and
  // a press dropped while the local CPC is paused.
  virtual void key(CPCScancode key, bool pressed, bool release_modifiers) = 0;
  // Straight into the matrix, no release held back: also while paused
  // (the virtual joystick, releases on a mode change or an unplug).
  virtual void key_direct(CPCScancode key, bool pressed,
                          bool release_modifiers) = 0;
  // Text in the autocmd encoding of AutoTypeQueue::enqueue_legacy(): plain
  // characters, '\a' + a CPC key code, '\f' + an emulator command. Typed in
  // step with the firmware's keyboard scans.
  virtual void type_autocmd(const std::string& text) = 0;
  // Text in the syntax of AutoTypeQueue::enqueue(): characters, ~NAME~ for a
  // key, ~+NAME~ and ~-NAME~ to hold one and let it go.
  virtual void type_keys(const std::string& text) = 0;
};

namespace input_sink_detail {
extern std::atomic<InputSink*> g_sink;
}

// The sink in use: the local machine's unless a --connect frontend installed
// its own. One relaxed load.
inline InputSink& input_sink() {
  return *input_sink_detail::g_sink.load(std::memory_order_relaxed);
}

// Installs `sink` (nullptr: the local machine's again). Called once, before
// any thread that sends input starts; `sink` must outlive every caller.
void input_sink_set(InputSink* sink);
