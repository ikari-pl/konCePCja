// The TOOLS commands of the text IPC server: DevTools, profiles, settings,
// search, the assembler, pokes, sessions and the telnet console.
// Each handler sits above the registration that names it, at the end of the
// file.
#include "ipc_commands.h"

#ifndef _MSC_VER
#include <unistd.h>  // access()
#endif

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "asm_source.h"
#include "config_profile.h"
#include "ipc_args_testable.h"
#include "ipc_config_save_testable.h"
#include "iui_host.h"
#include "kcpc/kcpc_host.h"
#include "keyboard.h"
#include "koncepcja.h"
#include "pokes.h"
#include "search_engine.h"
#include "session_recording.h"
#include "symfile.h"
#include "telnet_console.h"
#include "z80_assembler.h"
#include "z80_disassembly.h"
#include "z80_view.h"

extern t_CPC CPC;

namespace ipc_commands {
namespace {

std::string cmd_devtools(const Words& parts, const std::string& /*line*/) {
  IUiHost& ui = ui_host();
  // A build or run without the debugger UI says so rather than
  // answering OK for a window nobody will ever see.
  if (!ui.has_debugger_ui()) return "ERR 503 no-ui\n";
  if (parts.size() == 1) {
    ui.set_debugger_visible(true);
    return "OK\n";
  }
  if (parts.size() == 2 && (parts[1] == "on" || parts[1] == "off")) {
    ui.set_debugger_visible(parts[1] == "on");
    return "OK\n";
  }
  if (parts.size() >= 3 && (parts[1] == "show" || parts[1] == "hide")) {
    if (!ui.set_debugger_window_open(parts[2], parts[1] == "show")) {
      return "ERR 404 unknown window\n";
    }
    return "OK\n";
  }
  return "ERR 400 usage: devtools (on|off|show|hide) [name]\n";
}

// --- Poke commands ---
std::string cmd_poke(const Words& parts, const std::string& line) {
  if (parts.size() < 2) return unknown_command(parts[0]);
  if (parts[1] == "load" && parts.size() >= 3) {
    // Reconstruct path (may contain spaces if quoted, but split_ws breaks
    // on space) For simplicity, take everything after "poke load "
    size_t const pos = line.find("load ");
    if (pos == std::string::npos) return "ERR 400 bad-args\n";
    std::string path = line.substr(pos + 5);
    // Strip surrounding quotes if present
    if (path.size() >= 2 && path.front() == '"' && path.back() == '"') {
      path = path.substr(1, path.size() - 2);
    }
    if (!is_safe_path(path)) return "ERR 403 path-traversal-blocked\n";
    auto err = g_poke_manager.load(path);
    if (err.empty()) {
      return "OK loaded " + std::to_string(g_poke_manager.games().size()) +
             " games\n";
    }
    return "ERR " + err + "\n";
  }
  if (parts[1] == "list") {
    const auto& games = g_poke_manager.games();
    if (games.empty()) return "OK (no games loaded)\n";
    std::ostringstream resp;
    resp << "OK\n";
    for (const auto& game : games) {
      resp << game.title << "\n";
      for (const auto& poke : game.pokes) {
        resp << "  Poke: " << poke.description;
        resp << " [" << poke.values.size() << " value";
        if (poke.values.size() != 1) resp << "s";
        resp << "]";
        if (poke.needs_input()) resp << " [value-required]";
        if (poke.applied) resp << " [applied]";
        resp << "\n";
      }
    }
    return resp.str();
  }
  if (parts[1] == "apply" && parts.size() >= 3) {
    size_t game_idx;
    try {
      game_idx = static_cast<size_t>(parse_number(parts[2]));
    } catch (const std::invalid_argument&) {
      return "ERR 400 invalid game index\n";
    } catch (const std::out_of_range&) {
      return "ERR 400 game index out of range\n";
    }
    if (parts.size() >= 4 && parts[3] == "all") {
      PokeManager::AppliedAll applied;
      // Under a lease alone, like every write (beads-nlho).
      if (!config_change_machine(IpcConfigHold::Lease, [&] {
            applied = g_poke_manager.apply_all(
                game_idx,
                [](uint16_t a, uint8_t v) {
                  z80_write_mem(static_cast<word>(a), v);
                },
                [](uint16_t a) -> uint8_t {
                  return z80_read_mem_via_write_bank(static_cast<word>(a));
                });
          }))
        return err_with_context(409, "z80-not-idle");
      if (applied.pokes < 0) return "ERR invalid game index\n";
      std::string reply = "OK applied " + std::to_string(applied.pokes) +
                          " pokes (" + std::to_string(applied.values) +
                          " values total)";
      if (applied.needing_value > 0) {
        reply += ", " + std::to_string(applied.needing_value) +
                 " skipped (value-required)";
      }
      return reply + "\n";
    }
    if (parts.size() >= 4) {
      size_t poke_idx;
      try {
        poke_idx = static_cast<size_t>(parse_number(parts[3]));
      } catch (const std::invalid_argument&) {
        return "ERR 400 invalid poke index\n";
      } catch (const std::out_of_range&) {
        return "ERR 400 poke index out of range\n";
      }
      std::optional<uint8_t> user_value;
      if (parts.size() >= 5) {
        unsigned int value = 256;
        try {
          value = parse_number(parts[4]);
        } catch (const std::exception&) {
          // Reported below, as a value out of range is.
        }
        if (value > 255) return "ERR 400 value must be 0-255\n";
        const auto& games = g_poke_manager.games();
        if (game_idx < games.size() &&
            poke_idx < games[game_idx].pokes.size() &&
            !games[game_idx].pokes[poke_idx].needs_input())
          return "ERR 400 this poke takes no value\n";
        user_value = static_cast<uint8_t>(value);
      }
      int n = 0;
      if (!config_change_machine(IpcConfigHold::Lease, [&] {
            n = g_poke_manager.apply(
                game_idx, poke_idx,
                [](uint16_t a, uint8_t v) {
                  z80_write_mem(static_cast<word>(a), v);
                },
                [](uint16_t a) -> uint8_t {
                  return z80_read_mem_via_write_bank(static_cast<word>(a));
                },
                user_value);
          }))
        return err_with_context(409, "z80-not-idle");
      if (n == PokeManager::kNeedsValue)
        return "ERR 400 value-required (poke apply <game> <poke> "
               "<value>)\n";
      if (n < 0) return "ERR invalid index\n";
      return "OK applied " + std::to_string(n) + " values\n";
    }
    return "ERR 400 bad-args (poke apply <game> <poke|all> [value])\n";
  }
  if (parts[1] == "unapply" && parts.size() >= 4) {
    size_t game_idx, poke_idx;
    try {
      game_idx = static_cast<size_t>(parse_number(parts[2]));
      poke_idx = static_cast<size_t>(parse_number(parts[3]));
    } catch (const std::invalid_argument&) {
      return "ERR 400 invalid index\n";
    } catch (const std::out_of_range&) {
      return "ERR 400 index out of range\n";
    }
    int n = 0;
    if (!config_change_machine(IpcConfigHold::Lease, [&] {
          n = g_poke_manager.unapply(game_idx, poke_idx,
                                     [](uint16_t a, uint8_t v) {
                                       z80_write_mem(static_cast<word>(a), v);
                                     });
        }))
      return err_with_context(409, "z80-not-idle");
    if (n < 0) return "ERR unapply failed (not applied or invalid index)\n";
    return "OK restored " + std::to_string(n) + " values\n";
  }
  if (parts[1] == "write" && parts.size() >= 4) {
    unsigned int addr;
    unsigned int val;
    try {
      addr = parse_number(parts[2]);
      val = parse_number(parts[3]);
    } catch (const std::invalid_argument&) {
      return "ERR 400 bad-args (poke write <addr> <value>)\n";
    } catch (const std::out_of_range&) {
      return "ERR 400 bad-args (poke write <addr> <value>)\n";
    }
    if (val > 255) return "ERR 400 value must be 0-255\n";
    if (!kcpc_host_write_machine(1, [addr, val] {
          z80_write_mem(static_cast<word>(addr), static_cast<byte>(val));
        }))
      return err_with_context(409, "z80-not-idle");
    return "OK\n";
  }
  return "ERR 400 bad-poke-cmd (load|list|apply|unapply|write)\n";
}

// --- Profile commands ---
std::string cmd_profile(const Words& parts, const std::string& /*line*/) {
  if (parts.size() < 2)
    return "ERR 400 missing subcommand (list|current|load|save|delete)\n";
  if (parts[1] == "list") {
    auto names = g_profile_manager.list();
    std::string const cur = g_profile_manager.current();
    std::ostringstream resp;
    resp << "OK\n";
    for (const auto& n : names) {
      if (n == cur)
        resp << "* ";
      else
        resp << "  ";
      resp << n << "\n";
    }
    return resp.str();
  }
  if (parts[1] == "current") {
    std::string const cur = g_profile_manager.current();
    if (cur.empty()) return "OK (default)\n";
    return "OK " + cur + "\n";
  }
  if (parts[1] == "load") {
    if (parts.size() < 3) return "ERR 400 missing profile name\n";
    // ConfigProfileManager::use() is pure state application — it writes
    // CPC.model/ram_size/etc with no idle and no rebuild. At runtime
    // that races the Z80 thread and leaves banks/ASIC/ROMs on the old
    // machine (beads-x3ka). Hold a pause lease across the apply; when
    // the machine identity actually changed, rebuild on the main thread
    // like `config apply` / Options Apply.
    CpcPauseLease lease;
    if (!lease.idle()) return z80_not_idle(lease);
    ConfigProfile const before = config_profile_of(CPC);
    std::string const name_before = g_profile_manager.current();

    NamedSettings named;
    auto err = g_profile_manager.read(parts[2], named);
    if (!err.empty()) {
      lease.restore_run_state();
      return "ERR " + err + "\n";
    }
    g_profile_manager.use(parts[2], named);
    auto const names = [&named](unsigned int ConfigProfile::* field) {
      return std::any_of(
          named.begin(), named.end(),
          [field](auto const& setting) { return setting.first == field; });
    };
    bool const names_model = names(&ConfigProfile::model);
    // A model the profile names replaces an older staged `config set model`,
    // which ipc_drain_rebuild would build instead.
    int const staged_model = names_model ? g_pending_model.exchange(-1) : -1;

    // Only what the profile names asks for a rebuild: a setting staged by
    // someone else waits for its own `config apply`.
    MachineBuild const built = cpc_machine_build();
    if (built.ram_size == 0 || (names_model && CPC.model != built.model) ||
        (names(&ConfigProfile::ram_size) && CPC.ram_size != built.ram_size)) {
      // The rebuild takes a lease of its own on the main thread, which
      // would wait for this one to let go of the machine (beads-nhfy).
      std::string rebuild_err;
      bool const held_again =
          lease.lend([&] { rebuild_err = ipc_request_rebuild_and_wait(); });
      if (!rebuild_err.empty()) {
        // An in-flight rebuild may still finish after 504
        // rebuild-still-running. Leave the profile in CPC.* and stay paused
        // so we do not lie about a machine the drain is still building.
        const bool in_flight =
            rebuild_err.find("rebuild-still-running") != std::string::npos;
        // A failure leaves nothing of the profile, but not while another
        // holder has the machine: the board reads CPC.model.
        if (!in_flight && held_again) {
          config_profile_apply(before, CPC);
          audio_apply_volume();
          update_cpc_speed();
          g_profile_manager.set_current(name_before);
          if (names_model) g_pending_model.store(staged_model);
        } else {
          tell_settings_profile(named);
        }
        if (!in_flight) lease.restore_run_state();
        return rebuild_err;
      }
    } else if (CPC.InputMapper) {
      CPC.InputMapper->set_joystick_emulation();
    }
    tell_settings_profile(named);

    // Inner rebuild saw us already paused (outer lease), so it left the
    // machine stopped. Soft loads also stay paused under the lease.
    // Restore the caller's run state explicitly.
    lease.restore_run_state();
    return "OK\n";
  }
  if (parts[1] == "save") {
    if (parts.size() < 3) return "ERR 400 missing profile name\n";
    auto err = g_profile_manager.save(parts[2]);
    if (!err.empty()) return "ERR " + err + "\n";
    return "OK\n";
  }
  if (parts[1] == "delete") {
    if (parts.size() < 3) return "ERR 400 missing profile name\n";
    auto err = g_profile_manager.remove(parts[2]);
    if (!err.empty()) return "ERR " + err + "\n";
    return "OK\n";
  }
  return "ERR 400 unknown profile subcommand "
         "(list|current|load|save|delete)\n";
}

// --- Config commands ---
std::string cmd_config(const Words& parts, const std::string& line) {
  if (parts.size() < 2) return unknown_command(parts[0]);
  if (parts[1] == "apply") {
    std::string rebuild_err = ipc_request_rebuild_and_wait();
    if (!rebuild_err.empty()) return rebuild_err;
    return "OK\n";
  }
  if (parts[1] == "get" && parts.size() >= 3) {
    // The window mirror needs no machine fields. At startup the main
    // thread can still be writing them as it loads the configuration.
    IpcConfigMachine machine;
    auto const& key = parts[2];
    if (!is_window_key(key) && key != "file" && key != "kbd_layout" &&
        key != "kbd_layouts" && key != "m4_sd_path") {
      // The runner updates even the CRTC type on each chip-view refresh.
      // As for `regs crtc`, only a fixture without a board reads directly.
      auto const status = kcpc_host_read_machine(
          sizeof(machine),
          [&](const subcycle::Machine&) { machine = ipc_config_machine(); });
      if (status == kcpc::Status::kInternal)
        machine = ipc_config_machine();
      else if (const char* why = frame_copy_refusal(status))
        return std::string("ERR 503 ") + why + "\n";
    }
    IpcConfigValue got;
    switch (ipc_config_get(parts[2], machine, got)) {
      case IpcConfigStatus::Ok:
        break;
      case IpcConfigStatus::NotReady:
        return "ERR 503 not-ready\n";
      case IpcConfigStatus::NoWindow:
        return "ERR 503 no-window\n";
      case IpcConfigStatus::UnknownKey:
      case IpcConfigStatus::BadValue:
      case IpcConfigStatus::NotIdle:  // set only
        return "ERR 400 unknown-config-key\n";
    }
    if (parts[2] == "kbd_layouts") {
      // One file per line, after the OK.
      return got.value.empty() ? "OK\n" : "OK\n" + got.value + "\n";
    }
    std::string resp = "OK " + got.value;
    if (got.has_pending) resp += " pending=" + got.pending;
    return resp + "\n";
  }
  if (parts[1] == "set" && parts.size() >= 4) {
    std::string value = parts[3];
    if (parts[2] == "m4_sd_path") {
      // The rest of the line, as a path may hold blanks; one word may be
      // in quotes, which are not part of it.
      size_t const pos = line.find("m4_sd_path ");
      if (pos == std::string::npos) return "ERR 400 bad-args\n";
      if (parts.size() > 4) value = line.substr(pos + 11);
      if (!value.empty() && !is_safe_path(value))
        return "ERR 403 path-traversal-blocked\n";
    }
    IpcConfigEffect effect = IpcConfigEffect::Now;
    std::string note;
    switch (
        ipc_config_set(parts[2], value, effect, note, IpcConfigHold::Lease)) {
      case IpcConfigStatus::Ok:
        break;
      case IpcConfigStatus::NotIdle:
        return err_with_context(409, "z80-not-idle");
      case IpcConfigStatus::NotReady:
        return "ERR 503 not-ready\n";
      case IpcConfigStatus::NoWindow:
        return "ERR 503 no-window\n";
      case IpcConfigStatus::BadValue:
        return "ERR 400 " + note + "\n";
      case IpcConfigStatus::UnknownKey:
        return "ERR 400 unknown-config-key\n";
    }
    return note.empty() ? "OK\n" : "OK (" + note + ")\n";
  }
  if (parts[1] == "save") {
    // Persist the configuration via the autosave-on-exit write-back
    // (printer/scr_window/serial from the captured intent). The target is
    // the file this session loaded, read from the copy published for this
    // thread (as `config get file` does). The save itself runs on the
    // main thread — see g_config_save_request.
    std::string path;
    {
      std::scoped_lock const lock(g_ipc_config_file.mutex);
      path = g_ipc_config_file.path;
    }
    // The save may write another file than the one read: the one named
    // with -c (also when no configuration was read), or the profile
    // config for one that is a template, not writable or not there. It
    // creates that file's directories: check that file.
    const std::string target = koncpc_config_save_target(path);
    switch (config_save_preflight(
        target,
        [](const std::string& p) { return access(p.c_str(), F_OK) == 0; },
        [](const std::string& p) { return access(p.c_str(), W_OK) == 0; },
        target != path)) {
      case ConfigSavePreflight::Ok:
        break;
      case ConfigSavePreflight::NoConfigFile:
        return "ERR 404 no-config-file\n";
      case ConfigSavePreflight::NotWritable:
        return "ERR 403 config-not-writable " + target + "\n";
    }
    path = target;
    // On the main thread (no caller today, but the wait would then be on
    // this very thread) save inline; anywhere else ask the drain.
    IpcConfigSaveResult result = IpcConfigSaveResult::Failed;
    if (std::this_thread::get_id() ==
        g_ipc_drain_thread.load(std::memory_order_relaxed)) {
      result = koncpc_save_configuration_preserving_intent()
                   ? IpcConfigSaveResult::Ok
                   : IpcConfigSaveResult::Failed;
    } else {
      result = ipc_request_config_save_and_wait();
    }
    switch (result) {
      case IpcConfigSaveResult::Ok: {
        // koncpc_save_live_configuration() republished the file when it is not
        // the one that was read: name the one written.
        std::scoped_lock const lock(g_ipc_config_file.mutex);
        return "OK saved to " + g_ipc_config_file.path + "\n";
      }
      case IpcConfigSaveResult::Failed:
        return "ERR 500 config-save-failed " + path + "\n";
      case IpcConfigSaveResult::NotDrained:
        return "ERR 504 config-save-not-drained (main loop did not run)\n";
      case IpcConfigSaveResult::StillRunning:
        return "ERR 504 config-save-still-running\n";
      case IpcConfigSaveResult::ShuttingDown:
        return "ERR 503 shutting-down\n";
    }
    return "ERR 500 config-save-failed " + path + "\n";
  }
  return "ERR 400 bad-config-cmd (get|set|apply|save)\n";
}

// --- Enhanced search command (with wildcard support) ---
std::string cmd_search(const Words& parts, const std::string& /*line*/) {
  if (parts.size() < 3) return unknown_command(parts[0]);
  const std::string& submode = parts[1];
  // Collect pattern from remaining parts. --view= is a flag, not pattern
  // text: hex/text search scans DATA, so it needs the same RAM view
  // `mem read --view=ram` offers. Without it a search for a game variable's
  // value scans the firmware bytes of any paged-in ROM instead -- the exact
  // wrong-value class the RAM view exists to fix.
  bool search_ram_view = false;
  std::string pattern;
  for (size_t pi = 2; pi < parts.size(); pi++) {
    if (parts[pi].rfind("--view=", 0) == 0) {
      std::string const v = parts[pi].substr(7);
      if (v == "ram" || v == "write")
        search_ram_view = true;
      else if (v != "read")
        return "ERR 400 bad-view (read|ram)\n";
      continue;
    }
    if (!pattern.empty()) pattern += " ";
    pattern += parts[pi];
  }
  // Strip surrounding quotes
  if (pattern.size() >= 2 && pattern.front() == '"' && pattern.back() == '"') {
    pattern = pattern.substr(1, pattern.size() - 2);
  }
  if (pattern.empty()) return "ERR 400 empty-pattern\n";

  if (submode == "asm") {
    // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
    // mutated (out-param/compound-assign/loop/reference)
    DisassembledCode code;
    std::vector<dword> entry_points;
    auto const results = search_instructions(
        [&](uint16_t addr) {
          auto const line = disassemble_one(addr, code, entry_points);
          return InstructionText{line.instruction_, line.Size()};
        },
        pattern, 256);
    std::ostringstream resp;
    resp << "OK";
    for (const auto& r : results) {
      resp << " " << std::hex << std::uppercase << std::setfill('0')
           << std::setw(4) << r.address << " " << r.context;
    }
    resp << "\n";
    return resp.str();
  }

  SearchMode mode;
  if (submode == "hex")
    mode = SearchMode::HEX;
  else if (submode == "text")
    mode = SearchMode::TEXT;
  else
    return "ERR 400 bad-search-mode (hex|text|asm)\n";

  if (mode == SearchMode::HEX) {
    // The engine skips what it cannot read; here that is a mistake to
    // report. `*` and a lone `?` are its own wildcards.
    std::string checked;
    for (const std::string& word : split_ws(pattern)) {
      if (word == "*" || word == "?") {
        checked += word + " ";
        continue;
      }
      auto const bytes =
          ipc_args::parse_hex_bytes({word}, 0, /*wildcards=*/true);
      if (!bytes) return kBadHexPattern;
      for (int const b : *bytes) {
        char buf[8];
        snprintf(buf, sizeof(buf), b < 0 ? "?? " : "%02X ", b & 0xFF);
        checked += buf;
      }
    }
    pattern = checked;
  }

  // HEX / TEXT mode: read full 64K into buffer
  std::vector<uint8_t> membuf(65536);
  for (size_t i = 0; i < 65536; i++) {
    membuf[i] = search_ram_view
                    ? z80_read_mem_via_write_bank(static_cast<word>(i))
                    : z80_read_mem(static_cast<word>(i));
  }
  auto results =
      search_memory(membuf.data(), membuf.size(), pattern, mode, 256);
  std::ostringstream resp;
  resp << "OK";
  for (const auto& r : results) {
    resp << " " << std::hex << std::uppercase << std::setfill('0')
         << std::setw(4) << r.address;
  }
  resp << "\n";
  return resp.str();
}

// --- Session recording/playback ---
std::string cmd_session(const Words& parts, const std::string& /*line*/) {
  if (parts.size() < 2) return unknown_command(parts[0]);
  if (parts[1] == "record" && parts.size() >= 3) {
    if (parts.size() > 3) return kSurplusWords;
    if (!is_safe_path(parts[2])) return "ERR 403 path-traversal-blocked\n";
    if (g_session.state() != SessionState::IDLE)
      return "ERR 400 session-already-active\n";
    // Saves a snapshot first, then starts recording
    switch (session_start_recording(parts[2])) {
      case SessionStart::Ok:
        return "OK recording to " + parts[2] + "\n";
      case SessionStart::NotIdle:
        return err_with_context(409, "z80-not-idle");
      case SessionStart::SnapshotFailed:
        return "ERR 500 snapshot-save-failed\n";
      case SessionStart::SessionFailed:
        return "ERR 500 record-start-failed\n";
    }
  }
  if (parts[1] == "play" && parts.size() >= 3) {
    if (parts.size() > 3) return kSurplusWords;
    if (!is_safe_path(parts[2])) return "ERR 403 path-traversal-blocked\n";
    if (g_session.state() != SessionState::IDLE)
      return "ERR 400 session-already-active\n";
    // Loads the embedded snapshot, then starts the replay
    switch (session_start_playback(parts[2])) {
      case SessionStart::Ok:
        return "OK playing from " + parts[2] +
               " frames=" + std::to_string(g_session.total_frames()) + "\n";
      case SessionStart::NotIdle:
        return err_with_context(409, "z80-not-idle");
      case SessionStart::SnapshotFailed:
        return "ERR 500 snapshot-load-failed\n";
      case SessionStart::SessionFailed:
        return "ERR 500 playback-start-failed\n";
    }
  }
  if (parts[1] == "stop") {
    SessionState const was = g_session.state();
    if (was == SessionState::IDLE) return "ERR 400 no-active-session\n";
    if (!session_stop()) return err_with_context(409, "z80-not-idle");
    if (was == SessionState::RECORDING && !g_session.error().empty())
      return "ERR 500 write-failed " + g_session.error() + "\n";
    // Nothing counts any more, so these are the recording's totals.
    if (was == SessionState::RECORDING)
      return "OK stopped recording (frames=" +
             std::to_string(g_session.frame_count()) +
             " events=" + std::to_string(g_session.event_count()) + ")\n";
    return "OK stopped playback\n";
  }
  if (parts[1] == "status") {
    // The frame runner counts frames and events as it runs them, and a
    // stop closes the file: copied while the machine is held.
    CpcPauseLease lease;
    if (!lease.idle()) return z80_not_idle(lease);
    SessionState const state = g_session.state();
    auto const frames = g_session.frame_count();
    auto const events = g_session.event_count();
    // A copy: a stop would change it as soon as the machine is let go.
    // NOLINTNEXTLINE(performance-unnecessary-copy-initialization)
    std::string const path = g_session.path();
    lease.restore_run_state();
    const char* state_str = "idle";
    if (state == SessionState::RECORDING)
      state_str = "recording";
    else if (state == SessionState::PLAYING)
      state_str = "playing";
    return std::string("OK state=") + state_str +
           " frames=" + std::to_string(frames) +
           " events=" + std::to_string(events) +
           " path=" + (path.empty() ? "(none)" : path) + "\n";
  }
  return "ERR 400 usage: session (record|play|stop|status) [path]\n";
}

// ── asm ──
std::string cmd_asm(const Words& parts, const std::string& line) {
  if (parts.size() < 2) return unknown_command(parts[0]);
  if (parts[1] == "text" && parts.size() >= 3) {
    // "asm text <source>" — set assembler source (rest of line after "asm
    // text ")
    size_t const offset = line.find("text ");
    if (offset == std::string::npos) return "ERR 400 bad-args\n";
    g_asm_source.set(line.substr(offset + 5));
    return "OK\n";
  }
  if (parts[1] == "load" && parts.size() >= 3) {
    if (parts.size() > 3) return kSurplusWords;
    const std::string& path = parts[2];
    if (!is_safe_path(path)) return "ERR 403 path-traversal-blocked\n";
    std::ifstream f(path);
    if (!f.good()) return "ERR 404 file-not-found\n";
    std::string content;
    if (!read_rest(f, content)) return "ERR 500 read-failed\n";
    g_asm_source.set(std::move(content));
    return "OK\n";
  }
  if (parts[1] == "assemble") {
    // One change, never beside a running frame or a rebuild (beads-tddf).
    AsmResult const r =
        g_assembler.assemble(g_asm_source.text(), kcpc_host_write_machine);
    if (r.machine_busy) return err_with_context(409, "z80-not-idle");
    if (r.success) {
      char buf[128];
      int const len =
          snprintf(buf, sizeof(buf), "OK bytes=%d start=%04X end=%04X",
                   r.bytes_written, r.start_addr, r.end_addr);
      if (!r.warnings.empty()) {
        snprintf(buf + len, sizeof(buf) - len, " warnings=%zu",
                 r.warnings.size());
      }
      g_symfile.addSymbols(r.labels);
      return std::string(buf) + "\n";
    }
    char buf[64];
    snprintf(buf, sizeof(buf), "ERR asm %d errors\n",
             static_cast<int>(r.errors.size()));
    return {buf};
  }
  if (parts[1] == "errors") {
    // Run check without writing and report errors
    AsmResult const r = g_assembler.check(g_asm_source.text());
    std::string resp = "OK";
    for (auto& e : r.errors) {
      resp += " line=" + std::to_string(e.line) + " " + e.message + "\n";
    }
    if (r.errors.empty()) resp += " no-errors";
    for (auto& w : r.warnings) {
      resp += "\n line=" + std::to_string(w.line) + " " + w.message;
    }
    return resp + "\n";
  }
  if (parts[1] == "symbols") {
    AsmResult r = g_assembler.check(g_asm_source.text());
    std::string resp = "OK";
    for (auto& [name, addr] : r.symbols) {
      char buf[8];
      snprintf(buf, sizeof(buf), "=%04X", static_cast<unsigned>(addr));
      resp += " " + name + buf;
    }
    return resp + "\n";
  }
  if (parts[1] == "source") {
    return "OK " + g_asm_source.text() + "\n";
  }
  return "ERR 400 usage: asm (text|load|assemble|errors|symbols|source)\n";
}

}  // namespace

void register_tools_commands() {
  register_command(
      "devtools", "TOOLS", "devtools <on|off|show|hide> [name]",
      "Manage developer tools",
      "Toggles the developer tool overlay or individual debug windows.",
      cmd_devtools);

  register_command(
      "profile", "TOOLS",
      "profile list|current | profile load|delete <name> | "
      "profile save <name> [description]",
      "Manage configuration profiles",
      "Lists available profiles or switches the emulator to a different "
      "configuration.\n"
      "  load: applies the profile under a pause lease. When model or "
      "ram_size changes, rebuilds the machine on the main thread (same "
      "idle path as `config apply`) so mid-run switches cannot race the "
      "Z80 thread. A profile that cannot be read changes nothing; "
      "`ERR 500 rebuild-failed` leaves the CPC stopped, with no machine, "
      "until a later rebuild succeeds and `run` is sent; "
      "`ERR 504 rebuild-still-running` leaves the machine paused. Refused "
      "as an `event` command: ERR 409 not-from-event.",
      cmd_profile, [](const Words& parts) {
        return parts.size() >= 2 && parts[1] == "load";
      });

  register_command(
      "config", "TOOLS",
      "config get <key> | config set <key> <val> | config apply | config save",
      "Access emulator settings",
      "Reads or modifies internal emulator configuration variables.\n"
      "  Keys include model (0-3), crtc_type, ram_size, silicon_disc, "
      "stereo_width (0-100), channel_b (40-100), "
      "kbd_layout (host keymap file; `config get kbd_layouts` lists the "
      "choices; `set` applies on the next frame, like the Settings combo), "
      "fullscreen (0|1; `set` applies on the next frame, like the View menu), "
      "window (read-only: w=<px> h=<px> scale=<idx> fullscreen=<0|1>), "
      "file (read-only: the configuration file this session loaded; ERR 503 "
      "not-ready when it found none).\n"
      "  `set model` STAGES the change and answers 'OK (apply required)': it "
      "needs `config apply`, not the plain `reset` command -- reset resets the "
      "board and will not reload the model's ROMs. Until apply, `config get "
      "model` reports the live model plus `pending=<n>`.\n"
      "  apply: rebuild the machine with the staged settings (main-thread, "
      "drained once per frame). Refused as an `event` command:\n"
      "         ERR 409 not-from-event.\n"
      "  save:  Write the configuration to the loaded config file (see\n"
      "         `config get file`), or to the profile config when there is\n"
      "         none or it cannot be written (a -c file is never swapped),\n"
      "         via the autosave-on-exit path: printer/\n"
      "         scr_window/serial come from the captured intent. Runs on the\n"
      "         main thread; works in --headless too, where nothing saves\n"
      "         on its own. A staged `config set model` is NOT saved until\n"
      "         `config apply`; ram_size/m4board (apply required) are.\n"
      "         OK saved to <path> | ERR 404 no-config-file |\n"
      "         ERR 403 config-not-writable <path> |\n"
      "         ERR 500 config-save-failed <path> | ERR 504 |\n"
      "         ERR 409 not-from-event (as an `event` command).",
      cmd_config, [](const Words& parts) {
        return parts.size() >= 2 && (parts[1] == "save" || parts[1] == "apply");
      });

  register_command(
      "search", "TOOLS",
      "search hex <pattern> [--view=read|ram] | search text <string> "
      "[--view=read|ram] | search asm <instruction>",
      "Search memory",
      "Searches the 64KB address space for byte sequences or strings.\n"
      "  hex|text: honour --view=ram like mem read (ROM overlays ignored).\n"
      "  asm: always uses the CPU view (disassembles fetched instructions).",
      cmd_search);

  register_command(
      "asm", "TOOLS",
      "asm text <source> | asm load <path> | asm assemble | asm "
      "errors|symbols|source",
      "Z80 Assembler",
      "Enters Z80 assembly source code and assembles it into emulated memory.",
      cmd_asm);

  register_command(
      "telnet", "TOOLS", "telnet status", "Text console for CPC I/O",
      "A telnet interface runs on port IPC+1 (default 6544) that captures all "
      "CPC text output "
      "(TXT_OUTPUT calls) and allows text input. Connecting returns a banner "
      "line followed by "
      "'---', then all accumulated text output since the last read.\n"
      "  The buffer drains on each read — reconnecting returns only new text "
      "since the previous connection.\n"
      "  Input bytes sent to the telnet port are fed into the CPC keyboard "
      "buffer (AutoTypeQueue).\n"
      "  ANSI escape sequences are converted to CPC special keys (arrows, DEL, "
      "ESC, TAB).\n"
      "  Preferred over screenshots for automated regression testing of "
      "text-based programs -- but assert on what the program PRINTS. This "
      "mirrors firmware OUTPUT only: injected keystrokes are never echoed "
      "back here (the line editor does not route through TXT_OUTPUT), so "
      "searching this stream for text you typed always fails no matter how "
      "well typing works.\n"
      "  Example:  nc -w 1 localhost 6544 < /dev/null",
      [](const auto& parts, const auto&) {
        if (parts.size() != 2 || parts[1] != "status")
          return std::string("ERR 400 usage: telnet status\n");
        return std::string("OK port=") + std::to_string(g_telnet.port()) +
               " client=" + (g_telnet.has_client() ? "1\n" : "0\n");
      });

  register_command(
      "poke", "TOOLS",
      "poke load <path> | poke list | poke apply <game> <poke|all> [value] | "
      "poke unapply <game> <poke> | poke write <addr> <val>",
      "Game cheats (.pok files)",
      "Load, apply and manage game cheats in .pok format.\n"
      "  load:    Load a .pok cheat file.\n"
      "  list:    List games and pokes with application status.\n"
      "  apply:   Apply a single poke or all pokes for a game. A poke that\n"
      "           `poke list` marks [value-required] needs a value (0-255),\n"
      "           and `all` skips it.\n"
      "  unapply: Revert a previously applied poke.\n"
      "  write:   Direct single-byte write to memory.",
      cmd_poke);

  register_command(
      "session", "TOOLS",
      "session record <path> | session play <path> | session stop | session "
      "status",
      "Session recording and replay",
      "Record full emulator sessions (input + state) and play them back.\n"
      "  record: Start recording to file.\n"
      "  play:   Play back a recorded session.\n"
      "  stop:   Stop recording or playback.\n"
      "  status: Show state (idle/recording/playing), frame and event counts.",
      cmd_session);
}
}  // namespace ipc_commands
