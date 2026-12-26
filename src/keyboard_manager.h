#pragma once

#include <map>
#include <mutex>
#include <vector>

#include "keyboard.h"
#include "koncepcja.h"
#include "types.h"

struct PendingKeyRelease {
  CPCScancode scancode;
  dword release_frame;
  bool release_modifiers;
};

// The local machine's keys between the host and the matrix: holds a release
// back until the firmware has read the key (keyboard support mode), and keeps
// SHIFT and CONTROL right while several keys are down.
//
// Called by the window's thread (keys) and by the frame runner (scans,
// update()); mutex_ guards all of it. Lock order: g_pause_mutex (the frame
// runner holds it for the whole frame, a CpcPauseLease for its scope), then
// mutex_, then g_kbd_matrix_mutex. Nothing here waits or calls out while
// holding mutex_, and nothing reached from here takes g_pause_mutex.
class KeyboardManager {
 public:
  KeyboardManager();

  void handle_keydown(CPCScancode scancode,
                      std::atomic<byte> keyboard_matrix[]);
  void handle_keyup(CPCScancode scancode, std::atomic<byte> keyboard_matrix[],
                    bool release_modifiers, dword current_frame);
  // Straight into the matrix, no release held back.
  void apply_direct(CPCScancode scancode, std::atomic<byte> keyboard_matrix[],
                    bool pressed, bool release_modifiers);
  // The key is down and no release of it is waiting.
  bool is_held(CPCScancode scancode) const;
  void update(std::atomic<byte> keyboard_matrix[], dword current_frame);
  void notify_scanned(int line);
  // engine=1 variant: `read_value` is the published snapshot the firmware
  // actually scanned for `line`. Confirm only keys that were PRESSED there, so
  // a key set AFTER the frame-start publish (not in this scan) stays held until
  // it is really seen — fixes the row-only false-confirm drop under engine=1.
  void notify_scanned(int line, byte read_value);

 private:
  mutable std::mutex mutex_;  // everything below
  ModifierLines modifiers_;
  std::vector<PendingKeyRelease> pending_releases;

  // For Buffered mode
  std::map<byte, bool> key_needs_scan;  // by matrix line
  bool line_scanned[16];

  // mutex_ held.
  void release_key(CPCScancode scancode, std::atomic<byte> keyboard_matrix[],
                   bool release_modifiers);
};

extern KeyboardManager g_keyboard_manager;
