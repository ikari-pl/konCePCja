#include "koncepcja_ipc_server.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iomanip>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "amx_mouse.h"
#include "configuration.h"
#include "connect_mode.h"
#include "crtc_types.h"
#include "drive_status.h"
#include "errors.h"
#include "host_state.h"
#include "http_guard.h"
#include "hw/gate_array.h"
#include "hw/memory.h"
#include "hw/z80.h"
#include "hw_views.h"
#include "imgui_ui_testable.h"
#include "ipc_args_testable.h"
#include "ipc_commands.h"
#include "ipc_mru.h"
#include "iui_host.h"
#include "kcpc/kcpc_host.h"
#include "keyboard.h"
#include "koncepcja.h"
#include "log.h"
#include "m4board.h"
#include "main_thread_request.h"
#include "memutils.h"
#include "net_socket.h"
#include "phazer_type.h"
#include "serial_interface.h"
#include "silicon_disc.h"
#include "slotshandler.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"
#include "symbiface.h"
#include "updater.h"
#include "video_plugin.h"
#include "z80_view.h"
#include "zip_archive.h"

extern t_z80regs z80;
extern t_CPC CPC;
extern t_CRTC CRTC;
extern t_GateArray GateArray;

extern t_drive driveA;

// g_headless (declared in koncepcja.h) is true when running without a window
// (offscreen/dummy SDL or --headless); the 'gui' IPC command reports it.

using namespace ipc_commands;

// Parse a number from an IPC argument string.
// Accepts CPC-style hex prefixes ($, &, #), C-style 0x, bare decimal,
// and bare hex as fallback (e.g. "C004" → 0xC004). The whole string must be the
// number: "$BB5Q" is a typing mistake, not $BB5.
// Throws std::invalid_argument with the original string on failure.
namespace {
template <typename T, T (*Conv)(const std::string&, size_t*, int)>
T parse_num_impl(const std::string& s) {
  if (s.empty()) throw std::invalid_argument("empty string");
  if (s[0] == '$' || s[0] == '&' || s[0] == '#') {
    try {
      size_t pos = 0;
      T v = Conv(s.substr(1), &pos, 16);
      if (pos == s.size() - 1) return v;
    } catch (const std::logic_error&) {
    }
    throw std::invalid_argument(s);
  }
  // Try base-0 auto-detect first (handles 0x, 0, decimal)
  try {
    size_t pos = 0;
    T v = Conv(s, &pos, 0);
    if (pos == s.size()) return v;
  } catch (const std::logic_error&) {
  }
  // Fallback: try as bare hex (e.g. "C004", "FF")
  try {
    size_t pos = 0;
    T v = Conv(s, &pos, 16);
    if (pos == s.size()) return v;
  } catch (const std::logic_error&) {
  }
  throw std::invalid_argument(s);
}
}  // namespace

namespace ipc_commands {
unsigned long parse_number(const std::string& s) {
  return parse_num_impl<unsigned long, std::stoul>(s);
}

int parse_int(const std::string& s) {
  return parse_num_impl<int, std::stoi>(s);
}

// Helper to prevent path traversal via IPC.
bool is_safe_path(const std::string& path_str) {
  if (path_str.empty()) return false;
  // Neither can be saved in the configuration, and a file call stops at a NUL.
  if (!config::fits_one_line(path_str)) return false;
  std::filesystem::path p;
  try {
    p = path_str;
  } catch (const std::system_error&) {
    return false;  // Windows only: the name is not UTF-8
  }
  // Normalize the path to collapse "." and ".." components.
  std::filesystem::path const normalized = p.lexically_normal();

  // Reject any path that contains a ".." component after normalization.
  for (const auto& comp : normalized) {
    if (comp == "..") {
      return false;
    }
  }

  return true;
}
}  // namespace ipc_commands

// NOLINTNEXTLINE(misc-use-internal-linkage): the KCPC binary server calls it
bool ipc_is_safe_path(const std::string& path) { return is_safe_path(path); }

const char* ipc_symbol_file_refusal(const std::string& path) {
  constexpr std::uintmax_t kMaxBytes = 16U << 20;
  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) return nullptr;
  if (!std::filesystem::is_regular_file(path, ec)) return "not-a-file";
  std::uintmax_t const size = std::filesystem::file_size(path, ec);
  return !ec && size > kMaxBytes ? "file-too-large" : nullptr;
}

namespace {
// An IPC acknowledgement (especially "run") must not wait for a frame:
// the next command may be the one that stops the machine. Keep the last
// complete frame for running replies. Stopped edits and in-frame events
// need the exact registers at the stop or event instead.
struct DebugContext {
  unsigned pc, sp, mode, rom, upper, ram, ram_kb;
  bool halted, iff1;
};

std::mutex context_mutex;
DebugContext last_context{};

// Only on the frame runner or with the machine held still.
DebugContext capture_context() {
  const auto* machine = subcycle_bridge_machine();
  if (!machine) {
    // The IPC unit tests run the server with only the host registers.
    return {z80.PC.w.l,
            z80.SP.w.l,
            GateArray.scr_mode,
            GateArray.ROM_config,
            GateArray.upper_ROM,
            GateArray.RAM_config,
            static_cast<unsigned>(cpc_host_ram_bytes() / 1024),
            z80.HALT != 0,
            z80.IFF1 != 0};
  }
  const Z80Regs regs = subcycle_bridge_shown_regs();
  GateArrayRegs ga{};
  MemRegs mem{};
  ga_peek(machine->gate_array(), &ga);
  mem_peek(machine->mem(), &mem);
  return {regs.pc,
          regs.sp,
          ga.mode,
          mem.rom_config,
          mem.rom_select,
          mem.ram_config,
          static_cast<unsigned>(machine->ram_size() / 1024),
          regs.halted != 0,
          regs.iff1 != 0};
}

DebugContext read_context(bool paused) {
  if (cpc_in_frame_turn()) return capture_context();
  DebugContext view{};
  if (paused && cpc_read_while_stopped([&] { view = capture_context(); }))
    return view;
  std::scoped_lock const lock(context_mutex);
  return last_context;
}
}  // namespace

void ipc_publish_debug_context() {
  const DebugContext view = capture_context();
  std::scoped_lock const lock(context_mutex);
  last_context = view;
}

namespace {
std::string build_debug_context() {
  const bool paused = cpc_announced_stopped();
  const DebugContext view = read_context(paused);
  char buf[256];
  // ROM config: bit2=lower ROM disable, bit3=upper ROM disable
  bool const lo_rom = !(view.rom & 0x04);
  bool const hi_rom = !(view.rom & 0x08);
  std::string rom_str;
  if (lo_rom && hi_rom)
    rom_str = "LO," + std::to_string(view.upper);
  else if (lo_rom)
    rom_str = "LO,--";
  else if (hi_rom)
    rom_str = "--," + std::to_string(view.upper);
  else
    rom_str = "--,--";

  auto const bps = z80_breakpoints_snapshot();
  auto const wps = z80_watchpoints_snapshot();
  auto const ios = z80_io_breakpoints_snapshot();

  // Infer the runtime environment (CP/M vs BASIC) from the screen mode + RAM
  // bank, so a reader doesn't have to memorize the encoding — during the
  // plotter e2e a bare 'reg get PC' (which carries no context) was misread as
  // BASIC while still in CP/M (beads-7hqp). This is a heuristic, not a
  // guarantee (a BASIC program can MODE 2), so ambiguous combinations
  // report '?' rather than guess.
  const char* env = "?";
  const unsigned ram_bank = view.ram & 7;
  if (view.mode == 2 && ram_bank == 1)
    env = "CP/M";
  else if (view.mode == 1 && ram_bank == 0)
    env = "BASIC";

  int const n = snprintf(
      buf, sizeof(buf),
      "[PC=%04X "
      "SP=%04X|%s|mode=%u|rom:%s|ram:%u/%uK|env:%s|bp:%zu,wp:%zu,io:%zu",
      view.pc, view.sp, paused ? "paused" : "running", view.mode,
      rom_str.c_str(), view.ram & 7, view.ram_kb, env, bps.size(), wps.size(),
      ios.size());

  // Clamp to buffer size in case of truncation; n<0 would indicate encoding
  // error
  size_t const len =
      (n < 0) ? 0 : std::min(static_cast<size_t>(n), sizeof(buf) - 1);
  std::string result(buf, len);
  if (view.halted) result += "|HALT";
  if (!view.iff1) result += "|DI";
  result += ']';
  return result;
}
}  // namespace

namespace ipc_commands {
// Append debug context trailer to an OK response.
std::string ok_with_context(const std::string& body) {
  if (body.empty()) return "OK " + build_debug_context() + "\n";
  return "OK " + body + " " + build_debug_context() + "\n";
}

// Append debug context trailer to an ERR response.
std::string err_with_context(int code, const std::string& msg) {
  return "ERR " + std::to_string(code) + " " + msg + " " +
         build_debug_context() + "\n";
}

// Why a copy of the machine's frame (kcpc_host_frame_copy()) was refused, as
// the `ERR 503` replies name it, or nullptr when it was taken.
const char* frame_copy_refusal(kcpc::Status status) {
  switch (status) {
    case kcpc::Status::kOk:
      return nullptr;
    case kcpc::Status::kNotPresent:
      return "no-machine";
    case kcpc::Status::kShuttingDown:
      return "shutting-down";
    default:
      return "busy";
  }
}
}  // namespace ipc_commands
namespace {
// Both drives empty when no machine is built: at startup the main thread is
// still filling the host's view. The names come from media_state(), whose lock
// also covers a load on the main thread.
const char* shown_drives(DriveViews& views) {
  views = {};
  kcpc::Status const got = kcpc_host_read_machine(
      sizeof(views),
      [&](const subcycle::Machine& /*machine*/) { views = drive_views(); });
  if (got != kcpc::Status::kInternal) {
    if (const char* why = frame_copy_refusal(got)) return why;
  }
  views[0].path = media_state(MediaSlot::DriveA).path;
  views[1].path = media_state(MediaSlot::DriveB).path;
  return nullptr;
}

}  // namespace

namespace ipc_commands {
// A pause lease whose bounded wait timed out: the Z80 thread is stuck inside a
// frame, so the command must not touch machine state. Give the machine back
// in the run state the lease found it in and say why.
std::string z80_not_idle(CpcPauseLease& lease) {
  lease.restore_run_state();
  return err_with_context(409, "z80-not-idle");
}

std::string asic_reply(const std::function<std::string(const asic_t&)>& dump) {
  asic_t view{};
  const auto got = kcpc_host_read_machine(
      sizeof(view),
      [&](const subcycle::Machine& m) { capture_asic_view(m.asic(), view); });
  if (const char* why = frame_copy_refusal(got))
    return std::string("ERR 503 ") + why + "\n";
  return "OK\n" + dump(view) + "\n";
}
}  // namespace ipc_commands

namespace {
// Machine-rebuild staging. koncpc_rebuild_machine() frees and reallocates the
// machine's memory and is not reentrant. The UI calls it on the main thread,
// so `config apply` posts a request here and the main thread runs it from
// ipc_drain_input(), between frames. The connection waits for the result,
// koncpc_rebuild_machine()'s error code.
MainThreadRequest<int> g_rebuild_request;

// `config save` staging. The save swaps CPC.printer / CPC.scr_window for the
// captured intent, reads the MRU lists and asks SDL for the window geometry —
// all main-thread state a menu toggle or a file open changes under it. So,
// like `config apply`, the socket thread only asks; ipc_drain_config_save()
// runs the save on the main thread (no pause lease: nothing here touches the
// board). The result is whether the save succeeded.
MainThreadRequest<bool> g_config_save_request;

}  // namespace

namespace ipc_commands {
// The thread ipc_drain_input() runs on (the main thread), recorded by every
// drain. A request/wait command issued on that thread would wait on a drain
// only it can run, so there the work runs inline instead.
std::atomic<std::thread::id> g_ipc_drain_thread{};
}  // namespace ipc_commands

namespace {
// True while execute_event_command() runs an `event` command. That is the
// frame runner, mid-frame: the Z80 thread in the GUI build (the render loop
// waits for the frame it has not finished, so it never reaches the drain),
// the main thread itself under -H. A command that waits for
// ipc_drain_input() (`config save`, `config apply`, `profile load`) must
// refuse there instead of freezing the machine for its whole timeout, through
// refuse_event_command().
thread_local bool t_in_event_command = false;

}  // namespace

namespace ipc_commands {
bool waits_for_the_machine(const Words& parts) {
  if (parts.empty()) return false;
  auto const command = registry().find(parts[0]);
  return command != registry().end() && command->second.waits != nullptr &&
         command->second.waits(parts);
}
}  // namespace ipc_commands

namespace {
// The refusal of a command that may not run as an `event` command. Nobody
// reads an event command's reply, so it is logged here as well.
std::string refuse_event_command(const std::string& line) {
  std::string reply = kNotFromEvent;
  fprintf(stderr, "IPC event command '%s' refused: %s", line.c_str(),
          reply.c_str());
  return reply;
}

}  // namespace

namespace ipc_commands {
// Model staged by `config set model`, committed into CPC.model only by the
// rebuild itself. Writing CPC.model directly made "(apply required)" a lie:
// the running board reads that field, so a 6128 would fit the Plus ASIC on the
// next frame, `config get model` reported a machine that was not running, and
// a `snapshot save` taken in between recorded the wrong model. -1 = nothing
// staged.
std::atomic<int> g_pending_model{-1};

IpcMousePending g_ipc_mouse;

IpcGunPending g_ipc_gun;
}  // namespace ipc_commands

// Host keymap staging — the same deferral again. `config set kbd_layout` runs
// on the IPC thread, but CPC.kbd_layout and the live InputMapper are read by
// the main thread's key-event handler, so the switch is applied by
// ipc_drain_input() through koncpc_reload_host_keymap(), exactly as the
// Settings ▸ Input combo does it.
//
// The IPC thread never reads CPC.kbd_layout or CPC.resources_path either:
// they are std::strings the main thread reassigns (the combo, Settings ▸
// Cancel's whole-struct restore, the drain below), so `config get` answers
// from `live`/`resources_path`, a mirror the main thread publishes under the
// mutex every time it (re)loads the mapper.  Empty until the first load: the
// server starts before the config is read.
namespace {
struct IpcKeymapPending {
  std::mutex mutex;
  std::optional<std::string> name;  // staged layout file; nullopt = none
  std::string live;                 // the map in use, as last published
  std::string resources_path;       // where the *.map files live
};
IpcKeymapPending g_ipc_keymap;
}  // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): external API consumed by other
// translation units/tests; internal linkage would break the link
void ipc_publish_host_keymap(const std::string& layout,
                             const std::string& resources_path) {
  std::scoped_lock const lock(g_ipc_keymap.mutex);
  g_ipc_keymap.live = layout;
  g_ipc_keymap.resources_path = resources_path;
}

// What clients made of the values Settings ▸ Cancel would put back, for the
// baseline of an open Settings dialog, which only the main thread may touch:
// the calls to make there, in the order the changes were made.
namespace {
std::mutex g_settings_news_mutex;
std::vector<std::function<void()>> g_settings_news;

void tell_settings(std::function<void()> news) {
  std::scoped_lock const lock(g_settings_news_mutex);
  g_settings_news.push_back(std::move(news));
}
void tell_settings(SettingsNumber which, int value) {
  tell_settings(
      [which, value] { ui_host().settings_baseline_set(which, value); });
}
void drain_settings_news() {
  std::vector<std::function<void()>> news;
  {
    std::scoped_lock const lock(g_settings_news_mutex);
    news.swap(g_settings_news);
  }
  for (auto const& tell : news) tell();
}
}  // namespace

namespace ipc_commands {
void tell_settings_profile(const NamedSettings& named) {
  tell_settings([named] { ui_host().settings_baseline_set_profile(named); });
}
}  // namespace ipc_commands

// Window state — the main window's live geometry, published by the drain
// every frame so `config get window|fullscreen` can answer without touching
// SDL or CPC.* from the IPC thread — and the fullscreen staging: a `config
// set fullscreen` is applied by the drain through ui_host().request_fullscreen,
// the same deferral the menu item and the Options checkbox use (a fullscreen
// transition tears down video and ImGui, so only the main loop may perform it,
// between frames).

namespace {
struct IpcWindowPending {
  enum class State : uint8_t { Absent, Starting, Ready };
  std::mutex mutex;
  std::condition_variable published;
  State state = State::Absent;
  std::optional<int> fullscreen;  // staged: 1 = go fullscreen, 0 = windowed
  int w = 0;
  int h = 0;
  unsigned int scale = 0;
  bool is_fullscreen = false;

  // Called with mutex held. Only the first publication can have waiters.
  void publish(bool present) {
    bool const starting = state == State::Starting;
    state = present ? State::Ready : State::Absent;
    if (starting) published.notify_all();
  }

  bool ready(std::unique_lock<std::mutex>& lock, bool may_wait = true) {
    // Never hold up the frame runner or a KCPC mutation under its lease.
    if (state == State::Starting && may_wait && !t_in_event_command) {
      published.wait_for(lock, std::chrono::seconds(3),
                         [this] { return state != State::Starting; });
    }
    return state == State::Ready;
  }
};
IpcWindowPending g_ipc_window;

}  // namespace

namespace ipc_commands {
bool is_window_key(const std::string& key) {
  return key == "window" || key == "fullscreen";
}
}  // namespace ipc_commands

namespace {
std::atomic<bool> g_commands_held{false};
std::atomic<std::chrono::milliseconds> g_commands_patience{kIpcStartPatience};
}  // namespace

void ipc_hold_commands(std::chrono::milliseconds patience) {
  g_commands_patience.store(patience, std::memory_order_relaxed);
  g_commands_held.store(true, std::memory_order_release);
}

void ipc_release_commands() {
  g_commands_held.store(false, std::memory_order_release);
}

void ipc_expect_window() {
  std::scoped_lock const lock(g_ipc_window.mutex);
  g_ipc_window.state = IpcWindowPending::State::Starting;
}

// NOLINTNEXTLINE(misc-use-internal-linkage): external API consumed by other
// translation units/tests; internal linkage would break the link
void ipc_publish_window_state() {
  std::optional<bool> const fullscreen = koncpc_main_window_is_fullscreen();
  std::scoped_lock const lock(g_ipc_window.mutex);
  if (fullscreen.has_value()) {
    koncpc_main_window_size(g_ipc_window.w, g_ipc_window.h);
    g_ipc_window.scale = CPC.scr_scale;
    g_ipc_window.is_fullscreen = *fullscreen;
  }
  g_ipc_window.publish(fullscreen.has_value());
}

namespace ipc_commands {
IpcConfigFile g_ipc_config_file;
}  // namespace ipc_commands

// NOLINTNEXTLINE(misc-use-internal-linkage): external API consumed by other
// translation units/tests; internal linkage would break the link
void ipc_publish_config_file(const std::string& path) {
  std::scoped_lock const lock(g_ipc_config_file.mutex);
  g_ipc_config_file.path = path;
}

namespace {
// One 50Hz frame of emulated time. `wait vbl` counts real frames, so this only
// sizes its default deadline: a machine held to real time needs this long per
// blank (an unpaced one needs less, a [system] speed under 4 more).
constexpr int kWaitVblMsPerBlank = 20;
// How often a frame-step wait looks at its stop conditions.
constexpr int kFrameStepPollMs = 10;

}  // namespace

namespace ipc_commands {
// Pause the machine and return once the stop has happened, not just been
// asked for (cpc_wait_announced_stopped(), beads-wrkg).
void pause_until_announced() {
  cpc_pause();
  cpc_wait_announced_stopped(ipc_server_stopping);
}
}  // namespace ipc_commands

// NOLINTNEXTLINE(misc-use-internal-linkage): external API consumed by other
// translation units/tests; internal linkage would break the link
std::chrono::milliseconds ipc_wait_vbl_default_timeout(int count) {
  // The shared 5000ms default expired before any count above 250 could
  // complete — 'ERR 408 timeout' for a wait that was merely long
  // (beads-mtak). The nominal length of the wait plus the usual slack.
  long long const blanks = count > 0 ? count : 0;
  constexpr long long kRealTime = DEF_SPEED_SETTING;
  long long const speed =
      std::min<long long>(subcycle_bridge_speed(), kRealTime);
  return std::chrono::milliseconds(
      kWaitDefaultTimeoutMs +
      (blanks * kWaitVblMsPerBlank * kRealTime / speed));
}

// Drained once per frame on the main thread.  Safe no-op when no input is
// pending and no input device is enabled.  Each lock is held only to copy that
// device's staged group into a local snapshot and reset it, so a field can
// never come from a different update than its siblings (no shearing); the
// device updates run unlocked.
// Runs the machine rebuild requested by `config apply` on the MAIN thread.
// Called from ipc_drain_input(), which every main-loop flavour (GUI render
// path, emulation loop, headless loop) already ticks once per frame.
static void ipc_drain_rebuild() {
  g_rebuild_request.drain([] {
    // What was set before the request is older than the rebuild.
    drain_settings_news();
    // Commit the staged model only for this attempt. On failure, restore both
    // CPC.model and g_pending_model so `config get model` still shows
    // pending=<n> and a bare `config apply` retries the same change.
    const int staged = g_pending_model.exchange(-1);
    const unsigned int previous_model = CPC.model;
    if (staged >= 0) CPC.model = static_cast<unsigned int>(staged);
    const int err = koncpc_rebuild_machine();  // main thread: same as the GUI
    if (err != 0 && staged >= 0) {
      CPC.model = previous_model;
      g_pending_model.store(staged);
    }
    if (err == 0) ui_host().settings_machine_rebuilt();
    return err;
  });
}

// Runs the save requested by `config save` on the MAIN thread. Called from
// ipc_drain_input() once per frame, paused or not, in every main loop.
namespace {
void ipc_drain_config_save() {
  g_config_save_request.drain(
      [] { return koncpc_save_configuration_preserving_intent(); });
}

}  // namespace

namespace ipc_commands {
// Hand a configuration save to the main thread and wait for the drain.
IpcConfigSaveResult ipc_request_config_save_and_wait() {
  bool ok = false;
  switch (g_config_save_request.request_and_wait(ok)) {
    case MainThreadWait::NotDrained:
      return IpcConfigSaveResult::NotDrained;
    case MainThreadWait::StillRunning:
      return IpcConfigSaveResult::StillRunning;
    case MainThreadWait::ShutDown:
      return IpcConfigSaveResult::ShuttingDown;
    case MainThreadWait::Done:
      break;
  }
  return ok ? IpcConfigSaveResult::Ok : IpcConfigSaveResult::Failed;
}
}  // namespace ipc_commands

// Hand a machine rebuild to the main thread and wait for the drain.
// Never call koncpc_rebuild_machine() from a server thread (see
// g_rebuild_request).
// NOLINTNEXTLINE(misc-use-internal-linkage): the KCPC binary server calls it
IpcRebuildResult ipc_config_apply(int& code) {
  code = 0;
  switch (g_rebuild_request.request_and_wait(code)) {
    case MainThreadWait::NotDrained:
      return IpcRebuildResult::NotDrained;
    case MainThreadWait::StillRunning:
      return IpcRebuildResult::StillRunning;
    case MainThreadWait::ShutDown:
      return IpcRebuildResult::ShuttingDown;
    case MainThreadWait::Done:
      break;
  }
  // Refused before anything was torn down: same condition, same answer as
  // every other lease holder.
  if (code == ERR_Z80_NOT_IDLE) return IpcRebuildResult::NotIdle;
  return code != 0 ? IpcRebuildResult::Failed : IpcRebuildResult::Ok;
}

void ipc_main_thread_work_ended() {
  g_rebuild_request.shut_down();
  g_config_save_request.shut_down();
}

void ipc_main_thread_work_begins() {
  g_rebuild_request.reopen();
  g_config_save_request.reopen();
}

namespace ipc_commands {
// The text IPC's answer to a rebuild: an empty string on success, otherwise
// a full `ERR …\n` response ready to send to the client.
std::string ipc_request_rebuild_and_wait() {
  int code = 0;
  switch (ipc_config_apply(code)) {
    case IpcRebuildResult::Ok:
      break;
    case IpcRebuildResult::NotDrained:
      return "ERR 504 rebuild-not-drained (main loop did not run)\n";
    case IpcRebuildResult::StillRunning:
      return "ERR 504 rebuild-still-running\n";
    case IpcRebuildResult::NotIdle:
      return err_with_context(409, "z80-not-idle");
    case IpcRebuildResult::Failed:
      return "ERR 500 rebuild-failed code=" + std::to_string(code) + "\n";
    case IpcRebuildResult::ShuttingDown:
      return "ERR 503 shutting-down\n";
  }
  return {};
}
}  // namespace ipc_commands

// The configuration keys: one table for the text IPC and the binary server.
// NOLINTNEXTLINE(misc-use-internal-linkage): the KCPC binary server calls it
IpcConfigMachine ipc_config_machine() {
  IpcConfigMachine m;
  m.model = CPC.model;
  m.crtc_type = CRTC.crtc_type;
  m.ram_size = CPC.ram_size;
  m.ram_built = static_cast<unsigned int>(cpc_host_ram_bytes() / 1024);
  m.silicon_disc = g_silicon_disc.enabled;
  m.m4board = g_m4board.enabled;
  m.m4_rom_slot = g_m4board.rom_slot;
  m.stereo_width = CPC.snd_stereo_width;
  m.channel_b = CPC.snd_channel_b;
  std::string const sd_path = g_m4board.sd_root_path;
  m.m4_sd_path_len = std::min(sd_path.size(), m.m4_sd_path.size());
  std::memcpy(m.m4_sd_path.data(), sd_path.data(), m.m4_sd_path_len);
  return m;
}

// NOLINTNEXTLINE(misc-use-internal-linkage): the KCPC binary server calls it
IpcConfigStatus ipc_config_get(const std::string& key,
                               const IpcConfigMachine& machine,
                               IpcConfigValue& out) {
  out = IpcConfigValue{};
  if (key == "model") {
    // The live board's model, plus the staged one when they differ, so a
    // client can see that a rebuild is still owed.
    out.value = std::to_string(machine.model);
    const int staged = g_pending_model.load();
    if (staged >= 0 && static_cast<unsigned int>(staged) != machine.model) {
      out.has_pending = true;
      out.pending = std::to_string(staged);
    }
    return IpcConfigStatus::Ok;
  }
  if (key == "crtc_type") {
    out.value = std::to_string(machine.crtc_type);
    return IpcConfigStatus::Ok;
  }
  if (key == "crtc_info") {
    char buf[128];
    snprintf(buf, sizeof(buf), "type=%d chip=%s manufacturer=%s",
             machine.crtc_type, crtc_type_chip_name(machine.crtc_type),
             crtc_type_manufacturer(machine.crtc_type));
    out.value = buf;
    return IpcConfigStatus::Ok;
  }
  if (key == "ram_size") {
    // As `model`: what the machine was built with, and the staged size when
    // it differs. With no machine built the staged one is all there is.
    if (machine.ram_built != 0 && machine.ram_built != machine.ram_size) {
      out.value = std::to_string(machine.ram_built);
      out.has_pending = true;
      out.pending = std::to_string(machine.ram_size);
    } else {
      out.value = std::to_string(machine.ram_size);
    }
    return IpcConfigStatus::Ok;
  }
  if (key == "silicon_disc") {
    out.value = machine.silicon_disc ? "1" : "0";
    return IpcConfigStatus::Ok;
  }
  if (key == "m4board") {
    out.value = machine.m4board ? "1" : "0";
    return IpcConfigStatus::Ok;
  }
  if (key == "m4_sd_path") {
    out.value.assign(machine.m4_sd_path.data(), machine.m4_sd_path_len);
    return IpcConfigStatus::Ok;
  }
  if (key == "m4_rom_slot") {
    out.value = std::to_string(machine.m4_rom_slot);
    return IpcConfigStatus::Ok;
  }
  if (key == "kbd_layout") {
    // The live map, plus the staged one while a `set` awaits the drain.
    std::scoped_lock const lock(g_ipc_keymap.mutex);
    if (g_ipc_keymap.live.empty()) return IpcConfigStatus::NotReady;
    out.value = g_ipc_keymap.live;
    if (g_ipc_keymap.name) {
      out.has_pending = true;
      out.pending = *g_ipc_keymap.name;
    }
    return IpcConfigStatus::Ok;
  }
  if (key == "stereo_width") {
    out.value = std::to_string(machine.stereo_width);
    return IpcConfigStatus::Ok;
  }
  if (key == "channel_b") {
    out.value = std::to_string(machine.channel_b);
    return IpcConfigStatus::Ok;
  }
  if (key == "kbd_layouts") {
    std::string resources_path;
    {
      std::scoped_lock const lock(g_ipc_keymap.mutex);
      if (g_ipc_keymap.live.empty()) return IpcConfigStatus::NotReady;
      resources_path = g_ipc_keymap.resources_path;
    }
    for (const auto& f : InputMapper::host_layout_files(resources_path)) {
      if (!out.value.empty()) out.value += "\n";
      out.value += f;
    }
    return IpcConfigStatus::Ok;
  }
  if (is_window_key(key)) {
    std::unique_lock lock(g_ipc_window.mutex);
    if (!g_ipc_window.ready(lock)) return IpcConfigStatus::NoWindow;
    if (key == "fullscreen") {
      out.value = g_ipc_window.is_fullscreen ? "1" : "0";
      if (g_ipc_window.fullscreen) {
        out.has_pending = true;
        out.pending = std::to_string(*g_ipc_window.fullscreen);
      }
      return IpcConfigStatus::Ok;
    }
    out.value = "w=" + std::to_string(g_ipc_window.w) +
                " h=" + std::to_string(g_ipc_window.h) +
                " scale=" + std::to_string(g_ipc_window.scale) +
                " fullscreen=" + (g_ipc_window.is_fullscreen ? "1" : "0");
    return IpcConfigStatus::Ok;
  }
  if (key == "file") {
    std::scoped_lock const lock(g_ipc_config_file.mutex);
    if (g_ipc_config_file.path.empty()) return IpcConfigStatus::NotReady;
    out.value = g_ipc_config_file.path;
    return IpcConfigStatus::Ok;
  }
  return IpcConfigStatus::UnknownKey;
}

namespace {
// A number for a configuration key. False for text that is not one.
bool config_number(const std::string& text, int& out) {
  try {
    out = parse_int(text);
    return true;
  } catch (const std::invalid_argument&) {
    return false;
  } catch (const std::out_of_range&) {
    return false;
  }
}

}  // namespace

namespace ipc_commands {
// Runs change() with the machine held still as `hold` says: nothing clocking
// it and no other lease holder beside it (the main thread rebuilds the
// machine under a lease of its own). False when that could not be had, and
// change() was not called; the run state is put back either way.
bool config_change_machine(IpcConfigHold hold,
                           const std::function<void()>& change) {
  if (hold == IpcConfigHold::Caller) {
    change();
    return true;
  }
  // How long to wait for other holders: they hold the machine for one
  // operation each (the KCPC server waits as long for its writes).
  constexpr int kAloneWaitMs = 250;
  CpcPauseLease lease;
  // Also when change() throws: the lease alone would leave the machine paused.
  auto const restore = [&] { lease.restore_run_state(); };
  memutils::scope_exit<decltype(restore)> const at_exit(restore);
  return lease.change_alone(change, kAloneWaitMs);
}
}  // namespace ipc_commands

// NOLINTNEXTLINE(misc-use-internal-linkage): the KCPC binary server calls it
IpcConfigStatus ipc_config_set(const std::string& key, const std::string& value,
                               IpcConfigEffect& effect, std::string& note,
                               IpcConfigHold hold) {
  effect = IpcConfigEffect::Now;
  note.clear();
  if (!config::fits_one_line(value)) {
    note = "a value must be one line";
    return IpcConfigStatus::BadValue;
  }
  if (key == "model") {
    int model = 0;
    if (!config_number(value, model) || model < 0 || model > 3) {
      note = "model must be 0-3";
      return IpcConfigStatus::BadValue;
    }
    g_pending_model.store(model);  // staged; `config apply` commits it
    effect = IpcConfigEffect::Staged;
    note = "apply required";
    return IpcConfigStatus::Ok;
  }
  if (key == "crtc_type") {
    int t = 0;
    if (!config_number(value, t) || t < 0 || t > 3) {
      note = "crtc_type must be 0-3";
      return IpcConfigStatus::BadValue;
    }
    bool const changed = config_change_machine(hold, [t] {
      CRTC.crtc_type = static_cast<unsigned char>(t);
      if (subcycle::Machine* m = subcycle_bridge_machine())
        m->set_crtc_type(static_cast<uint8_t>(t));
    });
    if (!changed) return IpcConfigStatus::NotIdle;
    tell_settings(SettingsNumber::CrtcType, t);
    return IpcConfigStatus::Ok;
  }
  if (key == "ram_size") {
    int sz = 0;
    if (!config_number(value, sz) ||
        !is_valid_ram_size(static_cast<unsigned int>(sz))) {
      note = "invalid ram_size";
      return IpcConfigStatus::BadValue;
    }
    CPC.ram_size = static_cast<unsigned int>(sz);
    tell_settings(SettingsNumber::RamSize, sz);
    effect = IpcConfigEffect::Staged;
    note = "apply required";
    return IpcConfigStatus::Ok;
  }
  if (key == "silicon_disc") {
    int v = 0;
    if (!config_number(value, v)) {
      note = "bad-value";
      return IpcConfigStatus::BadValue;
    }
    bool const changed = config_change_machine(hold, [v] {
      subcycle_bridge_silicon_disc_fit(v != 0);
      ga_memory_manager();
    });
    return changed ? IpcConfigStatus::Ok : IpcConfigStatus::NotIdle;
  }
  if (key == "m4board") {
    int v = 0;
    if (!config_number(value, v)) {
      note = "bad-value";
      return IpcConfigStatus::BadValue;
    }
    g_m4board.enabled = (v != 0);
    tell_settings(SettingsNumber::M4Enabled, v != 0 ? 1 : 0);
    effect = IpcConfigEffect::Staged;
    note = "apply required";
    return IpcConfigStatus::Ok;
  }
  if (key == "stereo_width" || key == "channel_b") {
    bool const width = key == "stereo_width";
    int const lowest = width ? 0 : 40;
    int v = 0;
    if (!config_number(value, v) || v < lowest || v > 100) {
      note = key + " must be " + std::to_string(lowest) + "-100";
      return IpcConfigStatus::BadValue;
    }
    bool const changed = config_change_machine(hold, [v, width] {
      (width ? CPC.snd_stereo_width : CPC.snd_channel_b) =
          static_cast<unsigned int>(v);
    });
    if (!changed) return IpcConfigStatus::NotIdle;
    tell_settings(
        width ? SettingsNumber::StereoWidth : SettingsNumber::ChannelB, v);
    return IpcConfigStatus::Ok;
  }
  if (key == "m4_sd_path") {
    if (!value.empty() && !is_safe_path(value)) {
      note = "m4_sd_path leads out through ..";
      return IpcConfigStatus::BadValue;
    }
    g_m4board.sd_root_path = value;
    return IpcConfigStatus::Ok;
  }
  if (key == "kbd_layout") {
    std::string resources_path;
    {
      std::scoped_lock const lock(g_ipc_keymap.mutex);
      if (g_ipc_keymap.live.empty()) return IpcConfigStatus::NotReady;
      resources_path = g_ipc_keymap.resources_path;
    }
    const auto files = InputMapper::host_layout_files(resources_path);
    if (std::find(files.begin(), files.end(), value) == files.end()) {
      note = "unknown-kbd-layout (see config get kbd_layouts)";
      return IpcConfigStatus::BadValue;
    }
    {
      std::scoped_lock const lock(g_ipc_keymap.mutex);
      g_ipc_keymap.name = value;
    }
    effect = IpcConfigEffect::NextFrame;
    note = "applied on next frame";
    return IpcConfigStatus::Ok;
  }
  if (key == "fullscreen") {
    if (value != "0" && value != "1") {
      note = "fullscreen must be 0 or 1";
      return IpcConfigStatus::BadValue;
    }
    std::unique_lock lock(g_ipc_window.mutex);
    if (!g_ipc_window.ready(lock, hold == IpcConfigHold::Lease))
      return IpcConfigStatus::NoWindow;
    g_ipc_window.fullscreen = value == "1" ? 1 : 0;
    effect = IpcConfigEffect::NextFrame;
    note = "applied on next frame";
    return IpcConfigStatus::Ok;
  }
  return IpcConfigStatus::UnknownKey;
}

void ipc_publish_device_gates(bool mouse_fitted, bool gun_fitted) {
  g_ipc_mouse.device_active.store(mouse_fitted, std::memory_order_relaxed);
  g_ipc_gun.device_active.store(gun_fitted, std::memory_order_relaxed);
}

bool ipc_mouse_gate_open() {
  return g_ipc_mouse.device_active.load(std::memory_order_relaxed);
}

bool ipc_gun_gate_open() {
  return g_ipc_gun.device_active.load(std::memory_order_relaxed);
}

bool ipc_stage_gun(std::optional<IpcGunAim> frame_aim,
                   std::optional<bool> pulled) {
  if (!ipc_gun_gate_open()) return false;
  std::scoped_lock const lock(g_ipc_gun.mutex);
  if (frame_aim) {
    g_ipc_gun.x = frame_aim->x;
    g_ipc_gun.y = frame_aim->y;
    g_ipc_gun.aim_in_frame = true;
  }
  if (pulled) g_ipc_gun.trigger = *pulled ? 1 : 0;
  g_ipc_gun.dirty.store(true, std::memory_order_release);
  return true;
}

bool ipc_stage_mouse(int dx, int dy, std::optional<uint32_t> buttons) {
  if (!ipc_mouse_gate_open()) return false;
  std::scoped_lock const lock(g_ipc_mouse.mutex);
  g_ipc_mouse.dx += dx;
  g_ipc_mouse.dy += dy;
  if (buttons) g_ipc_mouse.buttons = *buttons;
  g_ipc_mouse.dirty.store(true, std::memory_order_release);
  return true;
}

namespace ipc_commands {
// A path as a quoted field of a line-oriented reply: what would break out of
// it is escaped.
std::string quoted_path(const std::string& path) {
  static const char* hex = "0123456789abcdef";
  std::string quoted = "\"";
  for (char const c : path) {
    if (c == '"' || c == '\\') {
      quoted += '\\';
      quoted += c;
    } else if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) {
      quoted += "\\x";
      quoted += hex[(static_cast<unsigned char>(c) >> 4) & 0xF];
      quoted += hex[static_cast<unsigned char>(c) & 0xF];
    } else {
      quoted += c;
    }
  }
  return quoted + '"';
}
}  // namespace ipc_commands

void ipc_drain_input() {
  g_ipc_drain_thread.store(std::this_thread::get_id(),
                           std::memory_order_relaxed);
  ipc_drain_rebuild();
  {
    std::optional<std::string> name;
    {
      std::scoped_lock const lock(g_ipc_keymap.mutex);
      name.swap(g_ipc_keymap.name);
    }
    if (name) {
      CPC.kbd_layout = *name;
      koncpc_reload_host_keymap();
      // Settings ▸ Cancel restores the CPC snapshot taken when the dialog
      // opened.  A switch applied while it is open must become part of that
      // baseline, or Cancel silently undoes it after the client was told OK.
      ui_host().settings_baseline_set_kbd_layout(*name);
    }
  }
  drain_settings_news();
  {
    std::optional<int> fullscreen;
    // A request the menu, F2 or the Options checkbox posted this frame is
    // applied first; the staged IPC value waits for the next drain rather
    // than overwriting it (last-writer-wins would swallow the user's click).
    if (!ui_host().fullscreen_request_pending()) {
      std::scoped_lock const lock(g_ipc_window.mutex);
      fullscreen.swap(g_ipc_window.fullscreen);
    }
    if (fullscreen && koncpc_main_window_is_fullscreen().has_value()) {
      // scr_window is 1 for windowed; the main loop compares the request
      // against the window's real flags and toggles only on a difference.
      CPC.scr_window = *fullscreen ? 0u : 1u;
      ui_host().request_fullscreen(CPC.scr_window);
      // Settings ▸ Cancel restores the snapshot taken when the dialog opened
      // and re-posts its scr_window; fold the switch into that snapshot or
      // Cancel silently undoes it (as for kbd_layout above).
      ui_host().settings_baseline_set_scr_window(CPC.scr_window);
    }
    ipc_publish_window_state();
  }
  // Publish device-enabled state for the IPC thread's gates (read of the plain
  // bool flags is safe here — this runs on the main thread that writes them).
  ipc_publish_device_gates(g_amx_mouse.enabled || g_symbiface.enabled,
                           static_cast<bool>(CPC.phazer_emulation));
  // A headless run is automation (CI, an agent's scratch session): its loads
  // go on the Recent list but never rewrite the user's config file.
  ipc_mru_apply_staged(!g_headless);
  subcycle_bridge_apply_disc_renames();

  if (g_ipc_mouse.dirty.load(std::memory_order_acquire)) {
    int32_t dx = 0;
    int32_t dy = 0;
    uint32_t buttons = 0;
    {
      std::scoped_lock const lock(g_ipc_mouse.mutex);
      if (g_ipc_mouse.dirty.load(std::memory_order_relaxed)) {
        dx = g_ipc_mouse.dx;
        dy = g_ipc_mouse.dy;
        buttons = g_ipc_mouse.buttons;
        g_ipc_mouse.dx = 0;
        g_ipc_mouse.dy = 0;
        g_ipc_mouse.dirty.store(false, std::memory_order_relaxed);
      }
    }
    auto f_dx = static_cast<float>(dx);
    auto f_dy = static_cast<float>(dy);
    // Feed whichever device(s) are active; SDL feeds both the same way.
    if (g_amx_mouse.enabled) amx_mouse_update(f_dx, f_dy, buttons);
    if (g_symbiface.enabled) symbiface_mouse_update(f_dx, f_dy, buttons);
  }

  if (g_ipc_gun.dirty.load(std::memory_order_acquire)) {
    std::optional<int32_t> gx, gy;
    std::optional<int> trig;
    bool in_frame = false;
    {
      std::scoped_lock const lock(g_ipc_gun.mutex);
      if (g_ipc_gun.dirty.load(std::memory_order_relaxed)) {
        gx = g_ipc_gun.x;
        gy = g_ipc_gun.y;
        trig = g_ipc_gun.trigger;
        in_frame = g_ipc_gun.aim_in_frame;
        g_ipc_gun.x.reset();
        g_ipc_gun.y.reset();
        g_ipc_gun.trigger.reset();
        g_ipc_gun.dirty.store(false, std::memory_order_relaxed);
      }
    }
    if (CPC.phazer_emulation) {
      if (in_frame) {
        // Frame pixels, which the KCPC server has checked against the frame:
        // there is no window to map them through.
        if (gx) CPC.phazer_x = static_cast<unsigned int>(std::max(0, *gx));
        if (gy) CPC.phazer_y = static_cast<unsigned int>(std::max(0, *gy));
      } else {
        cpc_aim_light_gun(gx, gy);
      }
      if (trig) {
        // Trojan wires the trigger to joystick Fire 1 (see the SDL button
        // path).
        if (CPC.phazer_emulation == PhazerType::TrojanLightPhazer &&
            CPC.InputMapper != nullptr) {
          auto scancode = CPC.InputMapper->CPCscancodeFromCPCkey(CPC_J0_FIRE1);
          applyKeypressDirect(scancode, keyboard_matrix, *trig == 1);
        }
        CPC.phazer_pressed = (*trig == 1);
      }
    }
  }
  // Last, so a `config save` sent after a `config set` that applies on the
  // next frame (kbd_layout) writes the applied value.
  ipc_drain_config_save();
}

namespace {
constexpr int kBasePort = 6543;
constexpr int kMaxPortAttempts = 10;  // try 6543..6552
}  // namespace

namespace ipc_commands {
KoncepcjaIpcServer* g_ipc_instance = nullptr;

// The server handles commands on its one thread and stop() joins it, so every
// bounded wait must give up when the server is stopping or process exit hangs
// for the rest of that wait's deadline. One definition, shared by the polling
// waits and by the run-to-address walks they hand to z80_run_until_ephemeral().
bool ipc_server_stopping() {
  return g_ipc_instance != nullptr && !g_ipc_instance->is_running();
}
}  // namespace ipc_commands

namespace {
std::map<std::string, IpcCommand> g_ipc_commands;
std::once_flag g_ipc_init_once;
}  // namespace

namespace ipc_commands {
void register_command(const std::string& name, const std::string& category,
                      const std::string& usage, const std::string& description,
                      const std::string& man_page, Handler handler,
                      Waits waits) {
  g_ipc_commands[name] = {name,     category,           usage, description,
                          man_page, std::move(handler), waits};
}

std::string unknown_command(const std::string& cmd) {
  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
  // mutated (out-param/compound-assign/loop/reference)
  std::string suggestion;
  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
  // mutated (out-param/compound-assign/loop/reference)
  size_t best_dist = SIZE_MAX;
  // Stack-based Levenshtein — command names are short (<20 chars)
  static constexpr size_t MAX_CMD_LEN = 32;
  size_t prev[MAX_CMD_LEN + 1], curr[MAX_CMD_LEN + 1];
  for (const auto& kv : g_ipc_commands) {
    const std::string& name = kv.first;
    size_t const n = cmd.size();
    size_t const m = name.size();
    if (n > MAX_CMD_LEN || m > MAX_CMD_LEN) continue;
    for (size_t j = 0; j <= m; j++) prev[j] = j;
    for (size_t i = 1; i <= n; i++) {
      curr[0] = i;
      for (size_t j = 1; j <= m; j++) {
        size_t const cost = (cmd[i - 1] == name[j - 1]) ? 0 : 1;
        size_t const del = prev[j] + 1;
        size_t const ins = curr[j - 1] + 1, sub = prev[j - 1] + cost;
        curr[j] =
            // NOLINTNEXTLINE(readability-avoid-nested-conditional-operator):
            // compact min() selection kept intentionally
            del < ins ? (del < sub ? del : sub) : (ins < sub ? ins : sub);
      }
      for (size_t j = 0; j <= m; j++) prev[j] = curr[j];
    }
    size_t const dist = prev[m];
    if (dist < best_dist && dist <= 3) {
      best_dist = dist;
      suggestion = name;
    }
  }
  std::string msg = "unknown-command: '" + cmd + "' is not recognized";
  if (!suggestion.empty()) msg += ". Did you mean '" + suggestion + "'?";
  msg += " (Type 'help' for a list of commands)";
  return "ERR 404 " + msg + "\n";
}
}  // namespace ipc_commands

namespace {
// `disconnect` alone never gets here: run_line() closes the connection. With
// words after it, or as an `event` command, it means nothing.
std::string cmd_disconnect(const Words& parts, const std::string& /*line*/) {
  return unknown_command(parts[0]);
}

std::string cmd_quit(const Words& parts, const std::string& /*line*/) {
  int code = 0;
  if (parts.size() >= 2) {
    try {
      code = parse_int(parts[1]);
    } catch (const std::exception&) {
      return "ERR 400 bad-exit-code\n";
    }
  }
  cleanExit(code, false);
  return "OK\n";  // unreachable, but satisfies return type
}

std::string cmd_pause(const Words& /*parts*/, const std::string& /*line*/) {
  pause_until_announced();
  return ok_with_context();
}

std::string cmd_run(const Words& /*parts*/, const std::string& /*line*/) {
  if (!cpc_resume_applied()) return "ERR 409 pause-lease-held\n";
  return ok_with_context();
}

std::string cmd_reset(const Words& parts, const std::string& /*line*/) {
  // No client gets here before the machine is built (dispatch()). One
  // that is being rebuilt has up to 1 s before the reset is refused. The
  // wait holds no lease (the rebuild needs none of ours), and the check
  // under the lease below stays the one that decides.
  auto const ready_by =
      std::chrono::steady_clock::now() + std::chrono::seconds(1);
  while (!cpc_machine_ready() && !ipc_server_stopping() &&
         std::chrono::steady_clock::now() < ready_by) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  if (ipc_server_stopping()) return "ERR 503 shutting-down\n";
  CpcPauseLease lease;
  if (!lease.idle()) return z80_not_idle(lease);
  if (!cpc_machine_ready()) {
    // Still not built after the wait: nothing to reset (beads-nzhe).
    lease.restore_run_state();
    return err_with_context(409, "machine-not-ready");
  }
  emulator_reset();
  bool no_resume = false;
  for (size_t i = 1; i < parts.size(); i++) {
    if (parts[i] == "--no-resume") no_resume = true;
  }
  // `reset` promises a running machine and `reset --no-resume` a stopped
  // one, whichever it was before.
  if (no_resume) {
    lease.release_stopped();
  } else {
    lease.release_running();
  }
  return ok_with_context();
}

std::string cmd_load(const Words& parts, const std::string& /*line*/) {
  if (parts.size() < 2) return "ERR 400 bad-args\n";
  const std::string& path = parts[1];
  if (parts.size() > 2) return kSurplusWords;
  if (!is_safe_path(path)) return "ERR 403 path-traversal-blocked\n";
  std::string lower = path;
  for (auto& c : lower)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  auto dot = lower.find_last_of('.');
  if (dot == std::string::npos) return "ERR 415 unsupported\n";
  std::string ext = lower.substr(dot);
  if (ext == ".zip") {
    zip::t_zip_info zip_info;
    zip_info.filename = path;
    zip_info.extensions = zip::kAllSupportedZipMediaExtensions;
    if (zip::dir(&zip_info) || zip_info.filesOffsets.empty())
      return "ERR 415 no-supported-media-in-zip\n";
    std::string inner = zip_info.filesOffsets.front().first;
    if (inner.size() < 4) return "ERR 415 no-supported-media-in-zip\n";
    ext = inner.substr(inner.size() - 4);
    for (auto& c : ext)
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  // Every drive-A disk format, from the one list slotshandler exports:
  // .dsk/.ipf/.raw plus the flux containers .scp/.hfe/.a2r. This arm used
  // to hard-code ".dsk" alone, so `load game.hfe` returned ERR 415 even
  // though the loader handles it — the same front-door drift the drop
  // handler had.
  if (extension_in_dotted_list(drive_extensions(DRIVE::DSK_A), ext)) {
    // Hold the machine still for the load, like the .sna arm below: the
    // render thread's Disc Tools pull takes the same lease, so a load
    // interleaved with it would be listed as the outgoing disc while the
    // new one is still only queued. Fail closed like every other lease
    // holder: a lease that timed out means the Z80 thread is stuck inside
    // a frame, and swapping the medium under it would corrupt the drive.
    CpcPauseLease lease;
    if (!lease.idle()) return z80_not_idle(lease);
    int const rc = disc_insert(CPC.driveA, path);
    lease.restore_run_state();
    if (rc != 0) return "ERR 500 load-disk\n";
    // Only a load that actually happened goes on the Recent list, and it
    // goes on after the lease has restored the run state -- staging is
    // just a queue for the main thread, so it must not sit inside the
    // window where the machine is still held still.
    ipc_mru_stage(&t_CPC::mru_disks, path);
    return ok_with_context();
  }
  if (ext == ".sna") {
    int const rc = snapshot_insert(path);
    if (rc == ERR_Z80_NOT_IDLE) return err_with_context(409, "z80-not-idle");
    if (rc != 0) return "ERR 500 load-sna\n";
    ipc_mru_stage(&t_CPC::mru_snaps, path);
    return ok_with_context();
  }
  if (ext == ".cdt" || ext == ".voc") {
    CpcPauseLease lease;
    if (!lease.idle()) return z80_not_idle(lease);
    int const rc = tape_deck_insert(CPC.tape, path);
    if (rc == 0) {
      // The loader queued the deck's half for the next frame. Give the
      // deck the tape now, so it and the block table change together.
      subcycle_bridge_apply_pending_media();
      tape_scan_blocks();
    }
    lease.restore_run_state();
    if (rc != 0) return "ERR 500 load-tape\n";
    ipc_mru_stage(&t_CPC::mru_tapes, path);
    return ok_with_context();
  }
  if (ext == ".cpr" || ext == ".xpr") {
    // Through the one function that swaps a cartridge under a built
    // machine: it holds the machine, points the board at the new image
    // and resets, as the menu and a dropped file do.
    int const rc = cpc_cartridge_insert(path);
    if (rc == ERR_Z80_NOT_IDLE) {
      return err_with_context(409, "z80-not-idle");
    }
    if (rc != 0) return "ERR 500 load-cpr\n";
    ipc_mru_stage(&t_CPC::mru_carts, path);
    return ok_with_context();
  }
  if (ext == ".bin") {
    switch (bin_load(path, 0x6000)) {
      case BinLoadResult::Ok:
        return ok_with_context();
      case BinLoadResult::NotIdle:
        return err_with_context(409, "z80-not-idle");
      case BinLoadResult::FileError:
        break;
    }
    return "ERR 500 load-bin\n";
  }
  return "ERR 415 unsupported\n";
}

// --- Status command ---
std::string cmd_status(const Words& parts, const std::string& /*line*/) {
  DriveViews drives;
  if (const char* why = shown_drives(drives))
    return std::string("ERR 503 ") + why + "\n";
  if (parts.size() >= 2 && parts[1] == "drives") {
    return "OK " + drive_status_detailed(drives) + "\n";
  }
  return "OK " + emulator_status_summary() +
         " gui=" + (g_headless ? "0" : "1") + "\n" +
         drive_status_summary(drives) + "\n";
}

void init_command_registry() {
  if (!g_ipc_commands.empty()) return;

  register_command("ping", "CORE", "ping", "Check if server is alive",
                   "Pings the IPC server. The server will respond with 'OK "
                   "pong' if it is operational.",
                   [](const auto&, const auto&) { return "OK pong\n"; });

  register_command(
      "version", "CORE", "version", "Get emulator and protocol version",
      "Returns the emulator version string and the active IPC port number.",
      [](const auto&, const auto&) {
        int const p = g_ipc_instance ? g_ipc_instance->port() : 0;
        return "OK koncepcja-" VERSION_STRING " port=" + std::to_string(p) +
               " gui=" + (g_headless ? "0" : "1") + "\n";
      });

  register_command(
      "update", "CORE", "update status|check",
      "Update check: report its state, or check now",
      "update status answers 'OK enabled=<0|1> current=<X.Y.Z> "
      "consent=<-1|0|1> state=<idle|checking|uptodate|offer|couldnotcheck> "
      "latest=<X.Y.Z|-> last_check=<unix seconds>'. enabled=0 when this "
      "build has no updater or this launch turned it off (-H, --connect, "
      "a scripted exit, KONCPC_NO_DIALOGS, KONCPC_NO_UPDATE_CHECK). consent "
      "is the [updates] check setting (-1 not asked). latest is the release "
      "on offer, or '-'. update check starts a background check (it opens no "
      "window unless an update is found; then Sparkle shows its own alert, as "
      "for a scheduled check), "
      "sets state=checking and answers OK at once; poll update status until "
      "state leaves checking. With updates off it answers "
      "'ERR 409 updates-off'.",
      [](const auto& parts, const auto&) {
        const char* const usage = "ERR 400 usage: update status|check\n";
        if (parts.size() != 2) return std::string(usage);
        if (parts[1] == "check") {
          if (!updater_enabled()) return std::string("ERR 409 updates-off\n");
          updater_check_now_background();
          return std::string("OK\n");
        }
        if (parts[1] != "status") return std::string(usage);
        const UpdaterView v = updater_view();
        return "OK enabled=" + std::string(v.enabled ? "1" : "0") +
               " current=" + updater_running_version().to_string() +
               " consent=" + std::to_string(update::consent_to_int(v.consent)) +
               " state=" + updater_state_name(v.state) + " latest=" +
               (v.offered_version.empty() ? "-" : v.offered_version) +
               " last_check=" + std::to_string(v.last_check) + "\n";
      });

  register_command(
      "gui", "CORE", "gui", "Report whether this instance has a GUI window",
      "Returns 'gui=1' for a windowed instance, 'gui=0' for a headless one\n"
      "(started with --headless, or a video init that fell back to the\n"
      "headless loop). SDL's dummy driver still runs the GUI build: gui=1.\n"
      "Lets a client discover, before driving an instance, whether it can see\n"
      "the screen — useful when several emulators share the host and a tool\n"
      "must pick the windowed one.",
      [](const auto&, const auto&) {
        return std::string("OK gui=") + (g_headless ? "0" : "1") + "\n";
      });

  register_command(
      "metrics", "CORE", "metrics", "Get current performance / timing metrics",
      "Returns the timing counters the render thread updates once per second:\n"
      "  frame_time_avg_us   — full frame wall-clock (Z80 + render)\n"
      "  display_time_avg_us — drawing wall-clock (framebuffer upload + ImGui "
      "render)\n"
      "  z80_time_avg_us     — Z80 execution wall-clock\n"
      "  sleep_time_avg_us   — idle sleep between frames\n"
      "  audio_queue_avg_ms  — avg SDL audio queue depth over the last second\n"
      "  audio_queue_min_ms  — min SDL audio queue depth (underrun indicator)\n"
      "  audio_underruns     — actual underrun count since last sample\n"
      "  audio_near_underruns — near-underrun count (queue < 1 buffer)\n"
      "Useful to compare video plugins.",
      [](const auto&, const auto&) {
        // Snapshot under the lock, format outside — avoids holding the
        // mutex during string formatting and keeps the render thread
        // unblocked.
        HostFrameMetrics const m = host_frame_metrics();
        char buf[512];
        std::snprintf(buf, sizeof(buf),
                      "OK frame_time_avg_us=%.1f display_time_avg_us=%.1f "
                      "z80_time_avg_us=%.1f sleep_time_avg_us=%.1f "
                      "audio_queue_avg_ms=%.1f audio_queue_min_ms=%.1f "
                      "audio_underruns=%d audio_near_underruns=%d\n",
                      m.frame_time_avg_us, m.display_time_avg_us,
                      m.z80_time_avg_us, m.sleep_time_avg_us,
                      m.audio_queue_avg_ms, m.audio_queue_min_ms,
                      m.audio_underruns, m.audio_near_underruns);
        return std::string(buf);
      });

  register_command(
      "plugins", "CORE", "plugins",
      "List available video plugins (one per line: idx=I name=...)",
      "Returns the current video-plugin table — the same data the CLI -L flag\n"
      "prints — over IPC for tools and scripts that need it programmatically.\n"
      "Useful when an automation needs to map a config's scr_style value to\n"
      "a human-readable plugin name, e.g. after the plugin list changed.\n"
      "Format:\n"
      "    OK count=N\n"
      "    idx=I name=...    (× N)",
      [](const auto&, const auto&) {
        // Stack buffer keyed off plugin-list size: 28 plugins × ~64 bytes per
        // line is ~1.8 KiB, so 4 KiB has ample headroom for any realistic
        // plugin-table growth.  snprintf return-value handling treats any
        // negative or truncating result as "stop appending" so the buffer
        // stays nul-terminated.
        char buf[4096];
        size_t pos = 0;
        const size_t cap = sizeof(buf);
        int n =
            std::snprintf(buf, cap, "OK count=%zu\n", video_plugin_list.size());
        if (n > 0 && static_cast<size_t>(n) < cap) pos = static_cast<size_t>(n);
        for (size_t i = 0; i < video_plugin_list.size() && pos + 1 < cap; ++i) {
          n = std::snprintf(buf + pos, cap - pos, "idx=%zu name=%s\n", i,
                            video_plugin_list[i].name);
          if (n <= 0 || static_cast<size_t>(n) >= cap - pos) break;
          pos += static_cast<size_t>(n);
        }
        return std::string(buf, pos);
      });

  register_command("quit", "CORE", "quit [code]",
                   "Exit the emulator with optional exit code",
                   "Terminates the emulator process immediately. An optional "
                   "integer exit code can be provided.",
                   cmd_quit);

  register_command("disconnect", "CORE", "disconnect",
                   "Close the current IPC connection",
                   "Closes the current persistent IPC connection. The client "
                   "socket is closed and the server "
                   "returns to listening for new connections. Note: 'quit' "
                   "always terminates the emulator "
                   "(with optional exit code); use 'disconnect' to close only "
                   "the connection.",
                   cmd_disconnect);

  register_command("pause", "CORE", "pause", "Pause emulation",
                   "Stops the Z80 CPU and machine timers. The UI remains "
                   "responsive and can still be used to inspect state.",
                   cmd_pause);

  register_command("run", "CORE", "run", "Resume emulation",
                   "Resumes the machine from a paused state. Returns "
                   "`ERR 409 pause-lease-held` when a pause lease still owns "
                   "the machine (disk/profile/reset critical sections) so a "
                   "successful `run` always means emulation is running.",
                   cmd_run);

  register_command("reset", "CORE", "reset [--no-resume]",
                   "Reset the machine and resume (unless --no-resume is used)",
                   "Performs a hardware reset of the CPC. By default, "
                   "emulation resumes immediately after reset. "
                   "Use --no-resume to keep the machine paused (useful for "
                   "setting breakpoints before BIOS startup).",
                   cmd_reset);

  register_command(
      "tier", "CORE",
      "tier [get|status] | tier set auto|fast|wake|soldered|faithful",
      "Get or set the sub-cycle engine's run-tier policy",
      "Policies: auto (Fast; Wake while the debugger is engaged — the "
      "default), fast, wake, soldered, faithful. Reports the effective tier "
      "and whether a KONCPC_TIER/KONCPC_WAKE environment pin overrides the "
      "policy.",
      [](const auto& parts, const auto&) {
        if (!subcycle_bridge_active()) return std::string("ERR 503 no-board\n");
        if (parts.size() >= 2 && parts[1] == "set") {
          if (parts.size() < 3)
            return std::string(
                "ERR 400 usage: tier set "
                "auto|fast|wake|soldered|faithful\n");
          BridgeTierPolicy policy;
          if (parts[2] == "auto")
            policy = BridgeTierPolicy::Auto;
          else if (parts[2] == "fast")
            policy = BridgeTierPolicy::Fast;
          else if (parts[2] == "wake")
            policy = BridgeTierPolicy::Wake;
          else if (parts[2] == "soldered")
            policy = BridgeTierPolicy::Soldered;
          else if (parts[2] == "faithful")
            policy = BridgeTierPolicy::Faithful;
          else
            return std::string(
                "ERR 400 usage: tier set "
                "auto|fast|wake|soldered|faithful\n");
          if (subcycle_bridge_tier_env_pinned())
            return std::string(
                "ERR 409 pinned-by-KONCPC_TIER-or-KONCPC_WAKE\n");
          subcycle_bridge_set_tier_policy(policy);
        } else if (parts.size() >= 2 && parts[1] != "get" &&
                   parts[1] != "status") {
          return std::string(
              "ERR 400 usage: tier [get|status] | tier set "
              "auto|fast|wake|soldered|faithful\n");
        }
        return std::string("OK policy=") +
               subcycle_bridge_tier_policy_name(subcycle_bridge_tier_policy()) +
               " effective=" + subcycle_bridge_effective_tier_name() +
               " pinned=" + (subcycle_bridge_tier_env_pinned() ? "1\n" : "0\n");
      });

  register_command(
      "load", "CORE", "load <file>", "Load a disk, tape, snapshot or cartridge",
      "Loads a media or state file; the type is determined by the "
      "extension.\n"
      "  Disks   (.dsk .ipf .raw) and flux images (.scp .hfe .a2r) load into "
      "Drive A.\n"
      "          Flux formats are Drive A only — the FDC's flux capture is "
      "side-0/drive-A.\n"
      "  Tapes   (.cdt .voc), snapshots (.sna), cartridges (.cpr .xpr), raw "
      "binaries (.bin at 0x6000).\n"
      "  Archives (.zip) load their first supported media member, matching the "
      "CLI and drag/drop paths.",
      cmd_load);

  register_command(
      "status", "CORE", "status | status drives", "Emulator status summary",
      "Shows CPU state, clock speed, frame count, and paused status.\n"
      "  drives: Detailed drive info (loaded image, track position, format).",
      cmd_status);

  register_debug_commands();
  register_hardware_commands();
  register_input_commands();
  register_media_commands();
  register_tools_commands();
}
}  // namespace

namespace ipc_commands {
const std::map<std::string, IpcCommand>& registry() {
  std::call_once(g_ipc_init_once, init_command_registry);
  return g_ipc_commands;
}
}  // namespace ipc_commands

namespace {
void breakpoint_hit_hook(word pc, bool watchpoint, uint64_t arming_generation) {
  if (g_ipc_instance) {
    g_ipc_instance->notify_breakpoint_hit(pc, watchpoint, arming_generation);
  }
}

// Split a line on semicolons for command chaining (e.g. "pause; bp add $4000;
// run"). Trims leading/trailing whitespace from each segment. Skips empty
// segments. A ';' inside a double-quoted word does not split.
std::vector<std::string> split_semicolons(const std::string& s) {
  std::vector<std::string> out;
  size_t start = 0;
  while (start < s.size()) {
    // Trim leading whitespace from the segment -- harmless, and needed for
    // a consistent command-keyword match just below.
    size_t seg_start = start;
    while (seg_start < s.size() && ipc_args::is_blank(s[seg_start]))
      seg_start++;
    // `input type <text>` and `autotype <text>` consume the REST OF THE
    // LINE verbatim as their text argument (see their handlers: they find
    // the first space and take everything after it, with no further
    // tokenization) -- unlike every other command, whose arguments are
    // later re-split on whitespace by split_ws(), which already treats
    // trailing whitespace as insignificant. Trimming a trailing space/tab
    // here silently eats the last character of THEIR argument whenever it
    // happens to be one: `input type "hi "` loses the space before ever
    // reaching AutoTypeQueue::enqueue(), deterministically, on every call
    // (not a race -- confirmed via direct single-call repro, beads-u00m).
    bool const is_raw_text_command =
        s.compare(seg_start, 11, "input type ") == 0 ||
        s.compare(seg_start, 9, "autotype ") == 0 ||
        // A --connect frontend's own (connect_mode.cpp).
        s.compare(seg_start, 12, "remote type ") == 0;
    size_t const pos = ipc_args::command_end(s, seg_start, is_raw_text_command);
    size_t seg_end = pos;
    if (!is_raw_text_command) {
      while (seg_end > seg_start &&
             (s[seg_end - 1] == ' ' || s[seg_end - 1] == '\t'))
        seg_end--;
    }
    if (seg_end > seg_start)
      out.push_back(s.substr(seg_start, seg_end - seg_start));
    start = pos + 1;
  }
  return out;
}

}  // namespace

namespace ipc_commands {
std::vector<std::string> split_ws(const std::string& s) {
  return ipc_args::split_words(s);
}
}  // namespace ipc_commands

namespace {

std::string handle_command(const std::string& line) {
  registry();
  if (line.empty()) return "OK\n";
  auto parts = split_ws(line);
  if (parts.empty()) return "OK\n";

  try {
    const auto& cmd = parts[0];

    // A --connect frontend has no machine: it answers its own few commands
    // and refuses the rest, before anything here reaches for one.
    if (koncpc_connect_mode()) {
      if (auto reply = koncpc_connect_ipc(parts, line)) return *reply;
    }

    if (t_in_event_command && waits_for_the_machine(parts))
      return refuse_event_command(line);

    auto cmd_it = g_ipc_commands.find(cmd);
    if (cmd_it != g_ipc_commands.end()) {
      return cmd_it->second.handler(parts, line);
    }

    if (cmd == "help") {
      if (parts.size() > 1) {
        auto it = g_ipc_commands.find(parts[1]);
        if (it != g_ipc_commands.end()) {
          std::ostringstream oss;
          oss << "OK usage: " << it->second.usage << "\n";
          oss << "DESCRIPTION: " << it->second.description << "\n";
          if (!it->second.man_page.empty()) {
            oss << "\n" << it->second.man_page << "\n";
          }
          return oss.str();
        }
        return "ERR 404 no specific help for '" + parts[1] +
               "'. Try 'help' for the list.\n";
      }

      std::map<std::string, std::vector<std::string>> categories;
      for (const auto& [name, info] : g_ipc_commands) {
        categories[info.category].push_back(info.usage);
      }

      std::ostringstream oss;
      oss << "OK available commands (usage: help <command>):\n"
          << "  Protocol: persistent connections, ';' chains commands, "
             "'disconnect' closes.\n"
          << "  Numbers: 0x, $, &, # hex prefixes accepted (e.g. $C000, &4000, "
             "#BB5A).\n"
          << "  Paths with spaces: in double quotes (load \"My "
             "Games/a.dsk\").\n";
      static const std::vector<std::string> order = {
          "CORE", "DEBUG", "HARDWARE", "INPUT", "MEDIA", "TOOLS"};
      for (const auto& cat : order) {
        if (categories.find(cat) == categories.end()) continue;
        oss << "  " << std::setw(10) << std::left << (cat + ":") << " ";
        const auto& cmds = categories[cat];
        for (size_t i = 0; i < cmds.size(); i++) {
          oss << cmds[i] << (i == cmds.size() - 1 ? "" : ", ");
        }
        oss << "\n";
      }
      return oss.str();
    }

    if (cmd == "commands") {
      std::string resp = "OK\n";
      for (const auto& [name, info] : g_ipc_commands) {
        resp += name + "\n";
      }
      return resp;
    }

    return unknown_command(cmd);

  } catch (const std::invalid_argument& e) {
    std::string const val = e.what();
    std::string msg = "bad-number";
    if (!val.empty() && val != "stoi" && val != "stoul")
      msg += ": '" + val + "' is not a valid number";
    msg += " (accepted: 0x, $, &, # prefixes, decimal, or bare hex)";
    return err_with_context(400, msg);
  } catch (const std::out_of_range&) {
    return err_with_context(
        400, "number-out-of-range (value too large for target type)");
  } catch (const std::system_error& e) {
    // std::filesystem's: on Windows it throws on a path that is not UTF-8.
    return err_with_context(400, std::string("bad-path: ") + e.what());
  } catch (const std::exception& e) {
    // The last resort: an exception that left the server thread would end the
    // whole program.
    LOG_ERROR("IPC: '" << line << "' failed: " << e.what());
    return err_with_context(500, std::string("internal: ") + e.what());
  }
}
}  // namespace

KoncepcjaIpcServer::~KoncepcjaIpcServer() { stop(); }

void KoncepcjaIpcServer::start() {
  if (running.load()) return;
  running.store(true);
  g_ipc_instance = this;
  z80_set_breakpoint_hit_hook(&breakpoint_hit_hook);
  server_thread = std::thread(&KoncepcjaIpcServer::run, this);
}

void KoncepcjaIpcServer::stop() {
  running.store(false);
  if (g_ipc_instance == this) {
    // Video setup may have aborted before the first publication.
    std::scoped_lock const lock(g_ipc_window.mutex);
    g_ipc_window.publish(false);
  }
  if (server_thread.joinable()) server_thread.join();
  // port() is how a caller learns that the server listens: after a restart the
  // old number would say so before the new listener is up.
  actual_port.store(0);
  if (g_ipc_instance == this) {
    g_ipc_instance = nullptr;
    z80_set_breakpoint_hit_hook(nullptr);
  }
}

void KoncepcjaIpcServer::notify_breakpoint_hit(uint16_t pc, bool watchpoint,
                                               uint64_t arming_generation) {
  breakpoint_pc.store(pc);
  breakpoint_watchpoint.store(watchpoint);
  breakpoint_hit_generation.store(arming_generation);
  // Called from cpc_commit_breakpoint_stop(), under the pause mutex and after
  // the stop was checked against this epoch: no run can slip in between.
  breakpoint_hit_epoch.store(cpc_resume_epoch());
  breakpoint_hit.store(true);
}

bool KoncepcjaIpcServer::latched_hit_is_current() const {
  return breakpoint_hit_generation.load() == z80_breakpoint_generation() &&
         breakpoint_hit_epoch.load() == cpc_resume_epoch();
}

bool KoncepcjaIpcServer::breakpoint_hit_pending() const {
  // Agrees with consume_breakpoint_hit() on purpose: a hit stamped under a
  // previous arming is one the consumer would drop, so it must not count as
  // "a breakpoint is pending" and suppress `input key`'s resume.
  return breakpoint_hit.load() && latched_hit_is_current();
}

bool KoncepcjaIpcServer::consume_breakpoint_hit(uint16_t& pc,
                                                bool& watchpoint) {
  if (!breakpoint_hit.load()) return false;
  if (!latched_hit_is_current()) {
    // Fired under a breakpoint set that has since changed. Reporting it would
    // answer "did the breakpoint I just armed fire?" with someone else's hit,
    // which is how test_conditional_debug_matrix's carry step could pass while
    // measuring nothing (beads-6561). Or the machine was run out of the stop
    // it made, and an OK would be for a machine that is running (beads-1ew8).
    // Drop it and say no.
    breakpoint_hit.store(false);
    return false;
  }
  pc = breakpoint_pc.load();
  watchpoint = breakpoint_watchpoint.load();
  breakpoint_hit.store(false);
  return true;
}

// --- Frame step synchronization ---

uint64_t KoncepcjaIpcServer::arm_frame_step(int n, uint64_t after_serial) {
  std::lock_guard<std::mutex> const owner(frame_step_owner_mutex);
  if (frame_step_active.load()) return 0;
  frame_step_after_serial.store(after_serial);
  frame_step_remaining.store(n);
  uint64_t const ticket = frame_step_ticket.load() + 1;
  frame_step_ticket.store(ticket);
  // Last: the frame runner counts nothing until the step is whole.
  frame_step_active.store(true);
  return ticket;
}

bool KoncepcjaIpcServer::frame_step_running(uint64_t ticket) const {
  std::lock_guard<std::mutex> const owner(frame_step_owner_mutex);
  return frame_step_active.load() && frame_step_ticket.load() == ticket;
}

void KoncepcjaIpcServer::cancel_frame_step(uint64_t ticket) {
  std::lock_guard<std::mutex> const owner(frame_step_owner_mutex);
  if (frame_step_ticket.load() != ticket) return;
  frame_step_active.store(false);
  frame_step_remaining.store(0);
}

bool KoncepcjaIpcServer::frame_step_tick(uint64_t frame_kbd_serial) {
  if (!frame_step_active.load()) return false;
  // A frame that was already running when the step was armed began with an
  // older snapshot; it does not count (see frame_step_after_serial).
  if (frame_kbd_serial <= frame_step_after_serial.load()) return false;
  return frame_step_remaining.fetch_sub(1) - 1 <= 0;
}

void KoncepcjaIpcServer::notify_frame_step_done() {
  frame_step_active.store(false);
  frame_step_cv.notify_all();
}

void KoncepcjaIpcServer::wait_frame_step_done(uint64_t ticket) {
  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  std::unique_lock<std::mutex> lock(frame_step_mutex);
  // Bounded on purpose. The main loop only clears frame_step_active when the
  // hold counts down, and it stops counting the moment anything else pauses
  // the machine -- a breakpoint landing mid-hold is the common case. An
  // unbounded wait here therefore blocked the IPC connection FOREVER: `input
  // key a` with a breakpoint armed at a hot address (0x1BD9, the BASIC idle
  // poll) wedged the socket and every later command on it (beads-7983).
  // Poll instead, and abandon the step if the machine stopped under us; the
  // breakpoint's own pause is the caller's to observe via `wait bp`.
  auto const done = [this, ticket] { return !frame_step_running(ticket); };
  while (!done()) {
    if (frame_step_cv.wait_for(lock, std::chrono::milliseconds(50), done)) {
      return;
    }
    // cpc_stopped(), not CPC.paused: a pause lease held by another client
    // (a KCPC request, a UI action) pauses the machine for a moment and then
    // lets it run on. Taking that for a stop abandoned the step after a few
    // frames and left the machine running (beads-3o1.1).
    if (cpc_stopped()) {
      cancel_frame_step(ticket);
      return;
    }
    // stop() joins this thread: a long step must not hold the exit up.
    if (!running.load()) {
      cancel_frame_step(ticket);
      return;
    }
  }
}

KoncepcjaIpcServer::FrameStepWait KoncepcjaIpcServer::wait_frame_step_until(
    uint64_t ticket, std::chrono::steady_clock::time_point deadline,
    const std::function<bool()>& should_abort) {
  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is mutated
  // (out-param/compound-assign/loop/reference)
  std::unique_lock<std::mutex> lock(frame_step_mutex);
  auto const done = [this, ticket] { return !frame_step_running(ticket); };
  for (;;) {
    // Sliced: notify_frame_step_done() signals without the mutex, so a wakeup
    // can be missed, and the stop conditions below are not signalled at all.
    auto const slice =
        std::min(deadline, std::chrono::steady_clock::now() +
                               std::chrono::milliseconds(kFrameStepPollMs));
    if (frame_step_cv.wait_until(lock, slice, done)) return FrameStepWait::Done;
    FrameStepWait why = FrameStepWait::Done;
    // The frame-step mutex does not protect CPC.paused. Only report
    // a breakpoint once the stop has landed, never for a pause lease.
    if (cpc_announced_stopped() && breakpoint_hit_pending()) {
      why = FrameStepWait::Breakpoint;
    } else if (should_abort && should_abort()) {
      why = FrameStepWait::Aborted;
    } else if (std::chrono::steady_clock::now() >= deadline) {
      why = FrameStepWait::Timeout;
    } else {
      continue;
    }
    cancel_frame_step(ticket);
    return why;
  }
}

// --- Event system ---

void KoncepcjaIpcServer::update_event_flags() {
  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is mutated
  bool pc = false;
  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is mutated
  bool mem = false;
  // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is mutated
  bool vbl = false;
  for (const auto& e : events) {
    if (e.trigger == EventTrigger::PC)
      pc = true;
    else if (e.trigger == EventTrigger::MEM_WRITE)
      mem = true;
    else if (e.trigger == EventTrigger::VBL)
      vbl = true;
  }
  has_pc_events.store(pc);
  has_mem_events.store(mem);
  has_vbl_events.store(vbl);
}

int KoncepcjaIpcServer::add_event(const IpcEvent& ev) {
  std::scoped_lock const lock(events_mutex);
  IpcEvent e = ev;
  e.id = next_event_id++;
  events.push_back(e);
  update_event_flags();
  return e.id;
}

bool KoncepcjaIpcServer::remove_event(int id) {
  std::scoped_lock const lock(events_mutex);
  for (auto it = events.begin(); it != events.end(); ++it) {
    if (it->id == id) {
      events.erase(it);
      update_event_flags();
      return true;
    }
  }
  return false;
}

std::vector<IpcEvent> KoncepcjaIpcServer::list_events() const {
  std::scoped_lock const lock(events_mutex);
  return events;
}

void KoncepcjaIpcServer::execute_event_command(const std::string& cmd) const {
  // Guard against infinite recursion (e.g. event triggers command that
  // re-triggers the same event: "event on mem=0xC000 mem write 0xC000 1")
  static thread_local int recursion_depth = 0;
  if (recursion_depth >= 4) {
    fprintf(stderr, "IPC event recursion limit reached, dropping: %s\n",
            cmd.c_str());
    return;
  }
  recursion_depth++;
  {
    // Restored however handle_command() leaves (refusals log themselves:
    // see refuse_event_command()).
    struct InEventCommand {
      bool const outer = t_in_event_command;
      InEventCommand() { t_in_event_command = true; }
      ~InEventCommand() { t_in_event_command = outer; }
      InEventCommand(const InEventCommand&) = delete;
      InEventCommand& operator=(const InEventCommand&) = delete;
    } const in_event;
    handle_command(cmd);
  }
  recursion_depth--;
}

// The three checks below share one shape: decide under events_mutex which
// commands are due (and drop the one-shots), then run them with the lock
// released. A command runs through handle_command(), and holding the lock
// across it deadlocked any command that edits the list, `event off` first.
void KoncepcjaIpcServer::check_pc_events(uint16_t pc) {
  if (!has_pc_events.load(std::memory_order_relaxed)) return;
  std::vector<std::string> due;
  {
    std::scoped_lock const lock(events_mutex);
    bool removed = false;
    for (auto it = events.begin(); it != events.end();) {
      if (it->trigger == EventTrigger::PC && it->address == pc) {
        due.push_back(it->command);
        if (it->one_shot) {
          it = events.erase(it);
          removed = true;
          continue;
        }
      }
      ++it;
    }
    if (removed) update_event_flags();
  }
  for (const auto& cmd : due) execute_event_command(cmd);
}

void KoncepcjaIpcServer::check_mem_write_events(uint16_t addr, uint8_t val) {
  if (!has_mem_events.load(std::memory_order_relaxed)) return;
  std::vector<std::string> due;
  {
    std::scoped_lock const lock(events_mutex);
    bool removed = false;
    for (auto it = events.begin(); it != events.end();) {
      if (it->trigger == EventTrigger::MEM_WRITE && it->address == addr &&
          (!it->match_value || it->value == val)) {
        due.push_back(it->command);
        if (it->one_shot) {
          it = events.erase(it);
          removed = true;
          continue;
        }
      }
      ++it;
    }
    if (removed) update_event_flags();
  }
  for (const auto& cmd : due) execute_event_command(cmd);
}

void KoncepcjaIpcServer::check_vbl_events() {
  if (!has_vbl_events.load(std::memory_order_relaxed)) return;
  std::vector<std::string> due;
  {
    std::scoped_lock const lock(events_mutex);
    bool removed = false;
    for (auto it = events.begin(); it != events.end();) {
      if (it->trigger == EventTrigger::VBL) {
        it->vbl_counter--;
        if (it->vbl_counter <= 0) {
          due.push_back(it->command);
          if (it->one_shot) {
            it = events.erase(it);
            removed = true;
            continue;
          }
          it->vbl_counter = it->vbl_interval;  // reset for next fire
        }
      }
      ++it;
    }
    if (removed) update_event_flags();
  }
  for (const auto& cmd : due) execute_event_command(cmd);
}

int KoncepcjaIpcServer::event_addresses(EventTrigger trigger, uint16_t* out,
                                        int max) const {
  const std::atomic<bool>& armed =
      trigger == EventTrigger::PC ? has_pc_events : has_mem_events;
  if (!armed.load(std::memory_order_relaxed)) return 0;
  std::scoped_lock const lock(events_mutex);
  int n = 0;
  for (const auto& e : events) {
    if (e.trigger != trigger || n >= max) continue;
    if (std::find(out, out + n, e.address) == out + n) out[n++] = e.address;
  }
  return n;
}

// Free functions for z80.cpp / main loop
void ipc_check_pc_events(uint16_t pc) {
  if (g_ipc_instance) g_ipc_instance->check_pc_events(pc);
}
void ipc_check_mem_write_events(uint16_t addr, uint8_t val) {
  if (g_ipc_instance) g_ipc_instance->check_mem_write_events(addr, val);
}
void ipc_check_vbl_events() {
  if (g_ipc_instance) g_ipc_instance->check_vbl_events();
}
int ipc_event_pc_addresses(uint16_t* out, int max) {
  return g_ipc_instance
             ? g_ipc_instance->event_addresses(EventTrigger::PC, out, max)
             : 0;
}
int ipc_event_mem_addresses(uint16_t* out, int max) {
  return g_ipc_instance ? g_ipc_instance->event_addresses(
                              EventTrigger::MEM_WRITE, out, max)
                        : 0;
}

namespace {
// The commands that touch neither the configuration nor the machine.
bool answers_during_start(const std::string& line) {
  auto const words = split_ws(line);
  if (words.empty()) return true;
  const std::string& cmd = words[0];
  return cmd == "ping" || cmd == "version" || cmd == "help" ||
         cmd == "commands";
}
}  // namespace

std::string KoncepcjaIpcServer::dispatch(const std::string& line) const {
  auto const held = [] {
    return g_commands_held.load(std::memory_order_acquire);
  };
  if (held() && !answers_during_start(line)) {
    // No lease and no lock: the start waits for nothing of ours.
    auto const give_up = std::chrono::steady_clock::now() +
                         g_commands_patience.load(std::memory_order_relaxed);
    while (held()) {
      if (!running.load()) return "ERR 503 shutting-down\n";
      if (std::chrono::steady_clock::now() >= give_up)
        return "ERR 409 machine-not-ready\n";
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  }
  return handle_command(line);
}

namespace {
using ServerClock = std::chrono::steady_clock;
// How long a wait on a socket lasts before the server looks at its stop flag.
constexpr int kStopCheckMs = 200;
// A client that sends nothing for this long is dropped.
constexpr auto kClientIdleTimeout = std::chrono::seconds(60);
// A client that takes nothing of its reply for this long is dropped: nobody
// else is answered while the server waits for it.
constexpr auto kReplyStallTimeout = std::chrono::seconds(10);
// Clients served at once. More wait in the listener's queue.
constexpr std::size_t kMaxClients = 32;
// Connections the kernel holds until the server takes them.
constexpr int kListenBacklog = 16;
// A line is capped, so a client that never sends a newline cannot grow the
// buffer without bound.
constexpr std::size_t kMaxLineBytes = 4UL * 1024 * 1024;

// The answer to a web browser: said once, and the connection is closed.
constexpr const char* kHttpRefused = "ERR 400 http-not-supported\n";

using Dispatch = std::function<std::string(const std::string&)>;

// One open connection. Its commands run on the server thread, one line per
// turn, so a client with a long queue holds the others up by one line only.
struct Client {
  net::Socket socket = net::kInvalidSocket;
  std::string buffer;
  // Set when a line outgrew the cap: its remaining bytes, through the next
  // newline, are dropped rather than run as a command of their own.
  bool discarding_line = false;
  bool done = false;  // close the connection
  ServerClock::time_point idle_deadline;

  // Where the first line ends, or npos. Only bytes not looked at before are
  // searched: searching a long line from its start at every read costs its
  // length squared.
  std::size_t line_end() {
    std::size_t const nl = buffer.find('\n', searched_);
    searched_ = nl == std::string::npos ? buffer.size() : nl;
    return nl;
  }
  bool has_line() { return line_end() != std::string::npos; }
  // Takes n bytes (npos = all) off the front of the buffer.
  void drop(std::size_t n) {
    buffer.erase(0, n);
    searched_ = 0;
  }

 private:
  std::size_t searched_ = 0;  // no newline before this offset
};

// Sends all of `reply`. The client socket is non-blocking, so a reply larger
// than what the socket buffers hold goes out in pieces as the client reads.
// False when the client stopped reading or the server is stopping. A client
// that has gone is not a failure: the commands it sent before leaving still
// run.
bool send_reply(net::Socket s, const std::string& reply,
                const std::atomic<bool>& running) {
  auto const* p = reinterpret_cast<const std::uint8_t*>(reply.data());
  std::size_t left = reply.size();
  auto give_up = ServerClock::now() + kReplyStallTimeout;
  while (left > 0) {
    net::IoResult const r = net::send_some(s, p, left);
    if (r.status == net::IoStatus::kOk) {
      p += r.bytes;
      left -= r.bytes;
      give_up = ServerClock::now() + kReplyStallTimeout;
    } else if (r.status == net::IoStatus::kWouldBlock) {
      if (!running.load() || ServerClock::now() >= give_up) return false;
      net::wait_writable(s, kStopCheckMs);
    } else {
      return true;
    }
  }
  return true;
}

// Runs one line's commands, which semicolons separate.
void run_line(Client& c, std::string line, const Dispatch& dispatch,
              const std::atomic<bool>& running) {
  if (!line.empty() && line.back() == '\r') line.pop_back();
  // Before the split: a request's path may hold semicolons.
  if (http_guard::is_foreign_to_ipc(line)) {
    (void)send_reply(c.socket, kHttpRefused, running);
    c.done = true;
    return;
  }
  for (const auto& cmd : split_semicolons(line)) {
    if (cmd == "disconnect" || !send_reply(c.socket, dispatch(cmd), running)) {
      c.done = true;
      return;
    }
  }
}

// Reads what the client has sent, once. False when it has closed its side.
bool read_input(Client& c, const std::atomic<bool>& running) {
  std::uint8_t buf[16384];
  net::IoResult const r = net::recv_some(c.socket, buf, sizeof(buf));
  if (r.status == net::IoStatus::kWouldBlock) return true;
  if (r.status != net::IoStatus::kOk) return false;
  c.idle_deadline = ServerClock::now() + kClientIdleTimeout;
  c.buffer.append(reinterpret_cast<const char*>(buf), r.bytes);
  std::size_t nl = c.line_end();
  if (c.discarding_line) {
    if (nl == std::string::npos) {
      c.drop(std::string::npos);
      return true;
    }
    c.drop(nl + 1);
    c.discarding_line = false;
    nl = c.line_end();
  }
  // The line is measured, not the buffer: its newline may already be here.
  if ((nl == std::string::npos ? c.buffer.size() : nl) <= kMaxLineBytes)
    return true;
  if (http_guard::is_foreign_to_ipc(std::string_view(c.buffer).substr(0, nl))) {
    (void)send_reply(c.socket, kHttpRefused, running);
    c.done = true;
    return true;
  }
  if (!send_reply(c.socket, "ERR 400 line-too-long\n", running)) c.done = true;
  c.discarding_line = nl == std::string::npos;
  c.drop(c.discarding_line ? nl : nl + 1);
  return true;
}

// One turn for one client: read if no whole line is waiting, then run one.
void serve_client(Client& c, const Dispatch& dispatch,
                  const std::atomic<bool>& running) {
  if (!c.has_line()) {
    bool const open = read_input(c, running);
    if (c.done) return;
    if (!open || (!c.has_line() && ServerClock::now() >= c.idle_deadline)) {
      // A last line without a newline (`echo -n ping | nc`) still runs. The
      // rest of a web request is dropped without an answer.
      if (!c.buffer.empty() && !http_guard::is_foreign_to_ipc(c.buffer))
        run_line(c, std::move(c.buffer), dispatch, running);
      c.done = true;
      return;
    }
  }
  std::size_t const nl = c.line_end();
  if (nl == std::string::npos) return;
  std::string line = c.buffer.substr(0, nl);
  c.drop(nl + 1);
  run_line(c, std::move(line), dispatch, running);
}
}  // namespace

void KoncepcjaIpcServer::run() {
  if (!net::startup()) return;

  net::ListenResult const listening =
      net::listen_loopback_from(kBasePort, kMaxPortAttempts, kListenBacklog);
  if (listening.status != net::ListenStatus::kOk) {
    LOG_ERROR("IPC: could not bind to any port");
    net::cleanup();
    return;
  }

  actual_port.store(listening.port);
  LOG_INFO("IPC: listening on port " << listening.port);

  Dispatch const run_command = [this](const std::string& cmd) {
    return dispatch(cmd);
  };
  std::vector<Client> clients;
  while (running.load()) {
    std::vector<net::Socket> waiting;
    bool line_ready = false;
    if (clients.size() < kMaxClients) waiting.push_back(listening.socket);
    for (Client& c : clients) {
      waiting.push_back(c.socket);
      line_ready = line_ready || c.has_line();
    }
    // Waits in short slices, so stop() is not held up by quiet clients.
    net::wait_any_readable(waiting, line_ready ? 0 : kStopCheckMs);
    while (clients.size() < kMaxClients) {
      net::Socket const s = net::accept_client(listening.socket);
      if (s == net::kInvalidSocket) break;
      Client c;
      c.socket = s;
      c.idle_deadline = ServerClock::now() + kClientIdleTimeout;
      clients.push_back(std::move(c));
    }
    for (Client& c : clients) {
      if (!running.load()) break;
      auto const begin = ServerClock::now();
      serve_client(c, run_command, running);
      // The time a command took is not time the clients were silent.
      auto const busy = ServerClock::now() - begin;
      for (Client& other : clients) other.idle_deadline += busy;
      if (c.done) net::close_socket(c.socket);
    }
    clients.erase(std::remove_if(clients.begin(), clients.end(),
                                 [](const Client& c) { return c.done; }),
                  clients.end());
  }
  for (const Client& c : clients) net::close_socket(c.socket);

  net::close_socket(listening.socket);
  net::cleanup();
}
