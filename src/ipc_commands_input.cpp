// The INPUT commands of the text IPC server: keys, joystick, mouse, light gun
// and typed text.
// Each handler sits above the registration that names it, at the end of the
// file.
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

#include "autotype.h"
#include "cpc_key_tables.h"
#include "ipc_args_testable.h"
#include "ipc_commands.h"
#include "keyboard.h"
#include "koncepcja.h"

extern t_CPC CPC;

extern byte bit_values[];

namespace ipc_commands {
namespace {
// One balanced pair of surrounding quotes is stripped from injected text.
// `input type` has always done this; `autotype` did not, even though the two
// are documented as the same path -- so the natural shell-like form
// `autotype 'cat~RETURN~'` typed a literal apostrophe, and a leading ' is the
// COMMENT marker in Amstrad BASIC, making the whole line a silent no-op
// (beads-qgxr burned three sessions on exactly that). Only a MATCHED pair is
// stripped, so an unbalanced leading apostrophe -- a real BASIC comment the
// user means to type -- still goes through verbatim.
std::string strip_wrapping_quotes(std::string text) {
  if (text.size() >= 2 && ((text.front() == '"' && text.back() == '"') ||
                           (text.front() == '\'' && text.back() == '\''))) {
    return text.substr(1, text.size() - 2);
  }
  return text;
}

// Input replay commands
std::string cmd_input(const Words& parts, const std::string& line) {
  if (parts.size() < 2)
    return "ERR 400 usage: input "
           "(keydown|keyup|key|chord|type|joy|mouse|gun|state)\n";
  // Key/joystick injection resolves key names through CPC.InputMapper,
  // which koncpc_main constructs AFTER the IPC server starts accepting
  // (g_ipc->start() at kon_cpc_ja.cpp:3664 < CPC.InputMapper at :3752). A
  // key/joy command arriving in that window would dereference a null
  // InputMapper (SIGSEGV at 0x48), so reject it as not-ready instead.
  // 'state' and the mouse/gun device paths have their own guards; 'type'
  // only queues text and needs none.
  if ((parts[1] == "keydown" || parts[1] == "keyup" || parts[1] == "key" ||
       parts[1] == "chord" || parts[1] == "joy") &&
      !CPC.InputMapper) {
    return "ERR 503 emulator-not-ready\n";
  }
  // Helper: resolve a key name to CPC scancode
  auto resolve_key =
      [](const std::string& name) -> std::pair<bool, CPCScancode> {
    // Try friendly short names first (case-insensitive)
    // NOLINTNEXTLINE(misc-const-correctness,performance-unnecessary-copy-initialization):
    // clang-tidy FP — variable is mutated
    // (out-param/compound-assign/loop/reference)
    std::string upper = name;
    for (auto& c : upper)
      c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    auto it = cpc_key_names().find(upper);
    if (it != cpc_key_names().end()) {
      return {true, CPC.InputMapper->CPCscancodeFromCPCkey(it->second)};
    }
    // Single char shortcut: "A" → CPC_A, "a" → CPC_a, "1" → CPC_1
    if (name.size() == 1) {
      auto charIt = cpc_char_to_key().find(name[0]);
      if (charIt != cpc_char_to_key().end()) {
        return {true, CPC.InputMapper->CPCscancodeFromCPCkey(charIt->second)};
      }
    }
    return {false, 0};
  };

  // Tap a scancode: press it (the modifier flags in its high byte set their
  // matrix rows atomically in the same locked applyKeypressDirect call),
  // hold hold_frames frames via the frame-step counter so the CPC firmware
  // scans the chord, then release every row it set.
  // False, with nothing pressed, while another actor's frame step holds
  // the counter the hold is measured on.
  auto tap_scancode = [&](CPCScancode scancode, int hold_frames) -> bool {
    if (g_ipc_instance && g_ipc_instance->frame_step_active.load()) {
      return false;
    }
    // A tap must not change whether the emulator is running. The frame
    // step it rides on ends with cpc_pause() (kon_cpc_ja.cpp, "IPC frame
    // step"), so without this the machine is left STOPPED even when the
    // caller had it running — the key lands in the matrix and the firmware
    // then never scans it. That is why `input key a; wait bp` could not
    // see a carry-true hit: nothing was executing (beads-7983).
    bool const was_paused = CPC.paused;
    applyKeypressDirect(scancode, keyboard_matrix, true);
    if (g_ipc_instance) {
      // Count the hold from the first keyboard snapshot published after
      // the press, not from whatever frame happens to be running: that
      // frame began with the old matrix, so counting it let the release
      // land before the firmware ever scanned the key (beads-cjej). The
      // serial is read AFTER the press — a publish racing in between
      // only makes the hold one frame longer, never shorter.
      uint64_t const ticket = g_ipc_instance->arm_frame_step(
          hold_frames, g_kbd_publish_serial.load(std::memory_order_acquire));
      if (ticket == 0) {
        applyKeypressDirect(scancode, keyboard_matrix, false);
        return false;
      }
      // A run that is not lost to another actor's pause lease
      // (beads-pja3): the hold needs its frames.
      cpc_run();
      // Block on the frame-step condvar until the hold completes — no
      // busy-wait.
      g_ipc_instance->wait_frame_step_done(ticket);
    }
    applyKeypressDirect(scancode, keyboard_matrix, false);
    // Resume only if the tap itself stopped us. If a breakpoint fired
    // during the hold, that pause is the user's and resuming would drive
    // straight through it.
    if (!was_paused && g_ipc_instance != nullptr &&
        !g_ipc_instance->breakpoint_hit_pending()) {
      cpc_run();
    }
    return true;
  };

  // Parse optional trailing "hold=<frames>" args (start = index of the
  // first arg after the key/chord name). Returns the frame count (>=1), or
  // a negative sentinel for a malformed/unknown extra arg.
  auto parse_hold_args = [&](size_t start, int default_hold) -> int {
    int hold = default_hold;
    for (size_t i = start; i < parts.size(); ++i) {
      const std::string& a = parts[i];
      if (a.rfind("hold=", 0) != 0) return -1;  // unexpected extra arg
      int v = -1;
      try {
        v = parse_int(a.substr(5));
      } catch (const std::exception&) {
        return -1;
      }
      if (v < 1) return -1;  // a tap must hold at least one frame
      hold = v;
    }
    return hold;
  };

  // Reverse map: matrix position (row<<4 | bit) -> a canonical short key
  // name, for 'input state' readback. Built lazily from the shared key
  // tables, deferred until CPC.InputMapper is non-null (the IPC server can
  // be queried before koncpc_main constructs it, so a static-on-first-call
  // map would deref null — and stay permanently empty). Among the aliases
  // mapping to one position, the SHORTEST name wins (CTRL over CONTROL,
  // SHIFT over LSHIFT, ESC over ESCAPE).
  auto scancode_to_name = []() -> const std::map<uint16_t, std::string>& {
    static std::map<uint16_t, std::string> tbl;
    static bool initialized = false;
    if (!initialized && CPC.InputMapper) {
      auto add = [](std::map<uint16_t, std::string>& m, const std::string& name,
                    CPC_KEYS key) {
        const uint16_t pos = static_cast<uint16_t>(
            CPC.InputMapper->CPCscancodeFromCPCkey(key) & 0xFF);
        auto it = m.find(pos);
        if (it == m.end() || name.size() < it->second.size()) m[pos] = name;
      };
      for (const auto& [name, key] : cpc_key_names()) add(tbl, name, key);
      for (const auto& [ch, key] : cpc_char_to_key()) {
        // Only GRAPHIC characters make usable readback names. The char
        // table also carries ' ' -> CPC_SPACE and '\n'/'\r' -> CPC_RETURN,
        // and being one character long those beat every alias under the
        // shortest-name rule above: 'input state' then reported SPACE as an
        // invisible blank and RETURN as a literal newline, which truncated
        // the response mid-line and read as "no key is held" (beads-fiy4).
        if (std::isgraph(static_cast<unsigned char>(ch)) == 0) continue;
        add(tbl, std::string(1, ch), key);
      }
      initialized = true;
    }
    return tbl;
  };

  // Report held keys in one matrix row as "<name>,<name>,..." (empty if
  // none). The matrix is active-LOW: a clear bit is a held key.
  auto row_held_names = [&](int row) -> std::string {
    const auto& names = scancode_to_name();
    const byte cur = keyboard_matrix[row].load(std::memory_order_relaxed);
    std::string out;
    for (int b = 0; b < 8; ++b) {
      if (cur & bit_values[b]) continue;  // bit set = released
      const auto it = names.find(static_cast<uint16_t>((row << 4) | b));
      if (it == names.end()) continue;
      if (!out.empty()) out += ",";
      out += it->second;
    }
    return out;
  };

  if (parts[1] == "keydown" && parts.size() >= 3) {
    auto [found, scancode] = resolve_key(parts[2]);
    if (!found) return "ERR 400 unknown-key\n";
    applyKeypressDirect(scancode, keyboard_matrix, true);
    return "OK\n";
  }
  if (parts[1] == "keyup" && parts.size() >= 3) {
    auto [found, scancode] = resolve_key(parts[2]);
    if (!found) return "ERR 400 unknown-key\n";
    applyKeypressDirect(scancode, keyboard_matrix, false);
    return "OK\n";
  }
  if (parts[1] == "key" && parts.size() >= 3) {
    // Tap: press, hold `hold` frames (default 2), release.
    auto [found, scancode] = resolve_key(parts[2]);
    if (!found) return "ERR 400 unknown-key\n";
    const int hold = parse_hold_args(3, 2);
    if (hold < 0)
      return "ERR 400 bad-hold (usage: input key <name> "
             "[hold=<frames>=1+])\n";
    if (!tap_scancode(scancode, hold)) {
      return err_with_context(409, "frame-step-busy");
    }
    return "OK\n";
  }
  if (parts[1] == "chord" && parts.size() >= 3) {
    // Chord: leading modifier tokens then one base key — "CTRL+SHIFT+ESC".
    // The modifier flags ride in the scancode's high byte, so the press
    // sets the key AND its modifiers in one atomic applyKeypressDirect call
    // (an interleaved SHIFT-then-ESC would let the firmware see ESC alone).
    const auto tokens = cpc_chord_tokens(parts[2]);
    CPCScancode mods = 0;
    std::string base;
    for (size_t i = 0; i < tokens.size(); ++i) {
      if (tokens[i].empty()) return "ERR 400 bad-chord (empty token)\n";
      const CPCScancode flag = cpc_modifier_flag(tokens[i]);
      if (i + 1 < tokens.size()) {
        if (flag == 0)
          return "ERR 400 unknown-modifier (expected CTRL|SHIFT)\n";
        mods |= flag;
      } else {
        if (flag != 0) return "ERR 400 chord-needs-key (ends in a modifier)\n";
        base = tokens[i];
      }
    }
    if (base.empty()) return "ERR 400 bad-chord (usage: input chord MOD+KEY)\n";
    auto [found, scancode] = resolve_key(base);
    if (!found) return "ERR 400 unknown-key\n";
    const int hold = parse_hold_args(3, 2);
    if (hold < 0)
      return "ERR 400 bad-hold (usage: input chord <MOD+KEY> "
             "[hold=<frames>=1+])\n";
    if (!tap_scancode(static_cast<CPCScancode>(scancode | mods), hold)) {
      return err_with_context(409, "frame-step-busy");
    }
    return "OK\n";
  }
  if (parts[1] == "type") {
    // Route through the AutoTypeQueue — the SAME path as 'autotype' — so
    // WinAPE ~KEY~ tokens and newlines work identically (one typing path,
    // not two). The queue's parser types plain chars via cpc_char_to_key
    // (the map is the char fallback) and expands ~KEY~ tokens; typing then
    // drains asynchronously over the next keyboard scans (see 'autotype
    // status'), unlike the old synchronous per-char loop.
    size_t const pos = line.find("type ");
    if (pos == std::string::npos) return "ERR 400 bad-args\n";
    // Same helper as `autotype` -- one quoting rule for the one typing
    // path, so the two commands really do behave identically.
    std::string const text = strip_wrapping_quotes(line.substr(pos + 5));
    auto err = g_autotype_queue.enqueue(text);
    if (!err.empty()) return "ERR 400 " + err + "\n";
    return "OK\n";
  }
  if (parts[1] == "joy" && parts.size() >= 4) {
    int const joy_num = parse_int(parts[2]);
    std::string dir = parts[3];
    for (auto& c : dir)
      c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    bool const release = (dir[0] == '-');
    if (release) dir = dir.substr(1);
    CPC_KEYS key;
    if (dir == "U" || dir == "UP") {
      key = (joy_num == 0) ? CPC_J0_UP : CPC_J1_UP;
    } else if (dir == "D" || dir == "DOWN") {
      key = (joy_num == 0) ? CPC_J0_DOWN : CPC_J1_DOWN;
    } else if (dir == "L" || dir == "LEFT") {
      key = (joy_num == 0) ? CPC_J0_LEFT : CPC_J1_LEFT;
    } else if (dir == "R" || dir == "RIGHT") {
      key = (joy_num == 0) ? CPC_J0_RIGHT : CPC_J1_RIGHT;
    } else if (dir == "F" || dir == "F1" || dir == "FIRE1") {
      key = (joy_num == 0) ? CPC_J0_FIRE1 : CPC_J1_FIRE1;
    } else if (dir == "F2" || dir == "FIRE2") {
      key = (joy_num == 0) ? CPC_J0_FIRE2 : CPC_J1_FIRE2;
    } else if (dir == "0") {
      // Release all directions
      for (auto k : {CPC_J0_UP, CPC_J0_DOWN, CPC_J0_LEFT, CPC_J0_RIGHT,
                     CPC_J0_FIRE1, CPC_J0_FIRE2}) {
        CPC_KEYS const jk =
            (joy_num == 0) ? k
                           : static_cast<CPC_KEYS>(k + (CPC_J1_UP - CPC_J0_UP));
        applyKeypressDirect(CPC.InputMapper->CPCscancodeFromCPCkey(jk),
                            keyboard_matrix, false);
      }
      return "OK\n";
    } else {
      return "ERR 400 bad-dir\n";
    }
    CPCScancode const scancode = CPC.InputMapper->CPCscancodeFromCPCkey(key);
    applyKeypressDirect(scancode, keyboard_matrix, !release);
    return "OK\n";
  }
  if (parts[1] == "mouse" && parts.size() >= 3) {
    // Mouse input is staged here and flushed on the main thread by
    // ipc_drain_input() — see the IpcMousePending comment above.
    if (!ipc_mouse_gate_open())
      return "ERR 409 no-mouse-device (enable AMX or Symbiface mouse)\n";
    if (parts[2] == "move" && parts.size() >= 5) {
      int const dx = parse_int(parts[3]);
      int const dy = parse_int(parts[4]);
      ipc_stage_mouse(dx, dy, std::nullopt);
      return "OK\n";
    }
    if (parts[2] == "button" && parts.size() >= 5) {
      std::string btn = parts[3];
      for (auto& c : btn)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
      uint32_t bit = 0;
      if (btn == "L" || btn == "LEFT")
        bit = 1u;  // SDL_BUTTON_LMASK
      else if (btn == "M" || btn == "MIDDLE")
        bit = 2u;  // SDL_BUTTON_MMASK
      else if (btn == "R" || btn == "RIGHT")
        bit = 4u;  // SDL_BUTTON_RMASK
      else
        return "ERR 400 bad-button (L|M|R)\n";
      {
        std::scoped_lock const lock(g_ipc_mouse.mutex);
        if (parts[4] == "down")
          g_ipc_mouse.buttons |= bit;
        else if (parts[4] == "up")
          g_ipc_mouse.buttons &= ~bit;
        else
          return "ERR 400 bad-button-state (down|up)\n";
        g_ipc_mouse.dirty.store(true, std::memory_order_release);
      }
      return "OK\n";
    }
    if (parts[2] == "buttons" && parts.size() >= 4) {
      auto const mask = static_cast<uint32_t>(parse_int(parts[3]));
      ipc_stage_mouse(0, 0, mask);
      return "OK\n";
    }
    return "ERR 400 bad-mouse-cmd (move <dx> <dy> | button <L|M|R> "
           "<down|up> | buttons <mask>)\n";
  }
  if (parts[1] == "gun" && parts.size() >= 3) {
    // Light-gun (phazer) input is staged here and flushed on the main
    // thread by ipc_drain_input() — see the IpcGunPending comment above.
    if (!ipc_gun_gate_open())
      return "ERR 409 no-light-gun (enable a phazer type)\n";
    if (parts[2] == "move" && parts.size() >= 5) {
      std::scoped_lock const lock(g_ipc_gun.mutex);
      g_ipc_gun.x = parse_int(parts[3]);
      g_ipc_gun.y = parse_int(parts[4]);
      g_ipc_gun.aim_in_frame = false;
      g_ipc_gun.dirty.store(true, std::memory_order_release);
      return "OK\n";
    }
    if (parts[2] == "trigger" && parts.size() >= 4) {
      int trig = -1;
      if (parts[3] == "down")
        trig = 1;
      else if (parts[3] == "up")
        trig = 0;
      else
        return "ERR 400 bad-trigger-state (down|up)\n";
      {
        std::scoped_lock const lock(g_ipc_gun.mutex);
        g_ipc_gun.trigger = trig;
        g_ipc_gun.dirty.store(true, std::memory_order_release);
      }
      return "OK\n";
    }
    return "ERR 400 bad-gun-cmd (move <x> <y> | trigger <down|up>)\n";
  }
  if (parts[1] == "state") {
    // The key-name reverse map needs CPC.InputMapper; it is constructed in
    // koncpc_main after the IPC server starts, so a query during early
    // startup must not deref it.
    if (!CPC.InputMapper) return "ERR 503 emulator-not-ready\n";
    // Input-state readback: report which keys are currently held
    // from keyboard_matrix[] (active-LOW). 'input state' lists every held
    // key by name; 'input state <row>' reports one row's raw byte + names.
    if (parts.size() >= 3) {
      int row = -1;
      try {
        row = parse_int(parts[2]);
      } catch (const std::exception&) {
        return "ERR 400 bad-row\n";
      }
      if (row < 0 || row > 9) return "ERR 400 bad-row (0-9)\n";
      const byte cur = keyboard_matrix[row].load(std::memory_order_relaxed);
      std::string const names = row_held_names(row);
      char buf[256];  // fits a full row of long key names
      snprintf(buf, sizeof(buf), "OK row%d=0x%02X held=%s\n", row, cur,
               names.empty() ? "(none)" : names.c_str());
      return buf;
    }
    // All rows: collect held key names; report "(none)" if the matrix is
    // fully released.
    std::string all;
    for (int row = 0; row <= 9; ++row) {
      std::string const names = row_held_names(row);
      if (names.empty()) continue;
      if (!all.empty()) all += ",";
      all += names;
    }
    return "OK held=" + (all.empty() ? std::string("(none)") : all) + "\n";
  }
  return "ERR 400 bad-input-cmd "
         "(keydown|keyup|key|chord|type|joy|mouse|gun|state)\n";
}

// Auto-type command: queue text/key sequences for injection
std::string cmd_autotype(const Words& parts, const std::string& line) {
  if (parts.size() >= 2 && parts[1] == "status") {
    if (g_autotype_queue.is_active()) {
      return "OK active: " + std::to_string(g_autotype_queue.remaining()) +
             " actions remaining\n";
    }
    return "OK idle\n";
  }
  if (parts.size() >= 2 && parts[1] == "clear") {
    g_autotype_queue.clear();
    return "OK\n";
  }
  // Everything after "autotype " is the text to type
  size_t const pos = line.find(' ');
  if (pos == std::string::npos || pos + 1 >= line.size()) {
    return "ERR 400 bad-args (autotype TEXT|status|clear)\n";
  }
  std::string const text = strip_wrapping_quotes(line.substr(pos + 1));
  auto err = g_autotype_queue.enqueue(text);
  if (!err.empty()) {
    return "ERR 400 " + err + "\n";
  }
  return "OK\n";
}

}  // namespace

void register_input_commands() {
  register_command(
      "input", "INPUT",
      "input keydown|keyup|key <name> [hold=N] | input chord <M+K> [hold=N] | "
      "input type <text> | input joy <0|1> <dir> | "
      "input mouse <move|button|buttons> | input gun <move|trigger> ...",
      "Simulate user input",
      "Injects keyboard/joystick/mouse/light-gun events directly into the "
      "emulated hardware.\n"
      "  <name> is a friendly key name (RETURN, SPACE, ESC, F1, UP, ...) or a "
      "single character (a, A, 1). See the cpc_key_names table.\n"
      "  keydown: Presses and holds <name> (matrix bit stays set).\n"
      "  keyup:   Releases <name>.\n"
      "  key:     Taps <name> (press, hold, release). Optional hold=<frames> "
      "overrides the default 2-frame hold. The hold counts frames that began "
      "with the key down, so the firmware's keyboard scan sees it that many "
      "times.\n"
      "  chord:   Atomic modified tap, e.g. 'chord CTRL+SHIFT+ESC'. Leading "
      "modifier tokens (CTRL|SHIFT) then one base key; all rows go down in one "
      "atomic write. Optional hold=<frames>.\n"
      "  type:    Types a string through the AutoTypeQueue (the same path as "
      "'autotype'), so WinAPE ~KEY~ tokens and newlines work. Typing is queued "
      "and drains over the next keyboard scans (see 'autotype status'). A "
      "literal ';' cannot appear in the text (the IPC line parser splits on "
      "it for command chaining before this command sees it) -- use "
      "~SEMICOLON~ instead.\n"
      "  joy:     Sets joystick <0|1> direction <dir> (U/D/L/R/F1/F2, or 0 to "
      "release all). Prefix <dir> with '-' to release a single direction.\n"
      "  mouse:   Drives the AMX/Symbiface mouse. 'move <dx> <dy>' feeds "
      "relative motion; 'button <L|M|R> <down|up>' sets one button; "
      "'buttons <mask>' sets the whole SDL button mask. Requires a mouse "
      "device to be enabled.\n"
      "  gun:     Drives the light gun (phazer). 'move <x> <y>' sets the "
      "absolute aim in pixels of the window that shows the CPC screen, or, "
      "without a window, of the 768x544 picture 'screenshot' saves; "
      "'trigger <down|up>' sets the trigger "
      "(Trojan also pulses joystick Fire 1). Requires a phazer type to be "
      "enabled.\n"
      "  state:   Reads back which keys are currently held. 'input state' "
      "lists "
      "every held key by name; 'input state <row 0-9>' reports one row's raw "
      "matrix byte (active-low) plus its held key names.",
      cmd_input, [](const Words& parts) {
        return parts.size() >= 2 && (parts[1] == "key" || parts[1] == "chord");
      });

  register_command(
      "autotype", "INPUT", "autotype <text> | autotype status | autotype clear",
      "Queue text for keyboard injection",
      "Types text into the CPC using AutoTypeQueue. Supports "
      "WinAPE ~KEY~ syntax (e.g. ~ENTER~, ~CLR~).\n"
      "  Everything after 'autotype ' is typed verbatim, except that ONE "
      "balanced pair of surrounding quotes or apostrophes is stripped, so "
      "`autotype |cpm~RETURN~` and `autotype '|cpm~RETURN~'` are equivalent "
      "(same rule as `input type`). An UNBALANCED leading apostrophe is kept "
      "-- that is a real BASIC comment. A literal ';' cannot appear in the "
      "text -- the IPC line parser splits on ';' for command chaining "
      "before this command ever sees it -- use ~SEMICOLON~ instead.\n"
      "  status: Show pending queue length.\n"
      "  clear:  Cancel pending input.",
      cmd_autotype);
}
}  // namespace ipc_commands
