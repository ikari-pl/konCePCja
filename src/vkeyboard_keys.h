#pragma once

#include <string>

// The virtual keyboard's sticky keys, as they are when a key is clicked.
struct VKeyModifiers {
  bool shift = false;
  bool ctrl = false;
  bool caps = false;  // CAPS LOCK: letters only, as on the CPC
};

// What to type, in AutoTypeQueue::enqueue() syntax, for a click on `key`: the
// character it gives on its own, or its ~NAME~. SHIFT and CONTROL are held
// around it as on the real keyboard, so what the pair gives is the firmware's
// business, and every key takes them.
inline std::string vkeyboard_tap(const std::string& key,
                                 const VKeyModifiers& held) {
  bool const letter = key.size() == 1 && key[0] >= 'a' && key[0] <= 'z';
  bool const shift = held.shift || (held.caps && letter);
  std::string text;
  if (held.ctrl) text += "~+CTRL~";
  if (shift) text += "~+SHIFT~";
  text += key;
  if (shift) text += "~-SHIFT~";
  if (held.ctrl) text += "~-CTRL~";
  return text;
}
