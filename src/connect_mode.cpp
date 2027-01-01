#include "connect_mode.h"

#include <zlib.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

#include "debug_target_remote.h"
#include "devtools_windows.h"
#include "host_chords.h"
#include "host_present.h"
#include "host_surface.h"
#include "ipc_args_testable.h"
#include "keyboard.h"
#include "koncepcja.h"
#include "koncepcja_ipc_server.h"
#include "log.h"
#include "remote_input.h"
#include "vjoystick_map.h"

extern t_CPC CPC;

#ifdef KONCPC_SDL
#include "SDL3/SDL.h"
#include "imgui_state.h"
#include "iui_host.h"
#include "macos_menu.h"
#include "test_window.h"
#include "video_host.h"
#include "video_plugin.h"

extern SDL_Window* mainSDLWindow;
extern HostSurface* back_surface;
extern video_plugin* vid_plugin;
void video_display();  // kon_cpc_ja.cpp: the plugin's flip, Phase A
#endif

namespace {

std::atomic<int> g_connect_port{0};

// The session and the DevTools data it serves, alive for the whole process
// once started: the render thread, the text IPC and the teardown all reach
// them. The session thread calls the debug target, so the target is declared
// first and destroyed last, after ~Session has stopped that thread.
struct Remote {
  remote::DebugTarget debug{session};  // only keeps the reference
  remote::Session session;
};

Remote& remote_link() {
  static Remote r;
  return r;
}

remote::Session& session() { return remote_link().session; }
// The window's keys, the joysticks, paste and the virtual keyboard, sent to
// the core (beads-3sp.4). Installed as the input sink by
// koncpc_connect_start().
void input_notice(const std::string& why) {
#ifdef KONCPC_SDL
  ui_host().toast(UiToastLevel::Info, why);
#else
  LOG_INFO("--connect: " << why);
#endif
}

// What a person tried needs a machine in this process: said, so the key or
// the drop does not look broken.
void not_in_connect(const std::string& what) {
  input_notice(what + " needs a machine in this window: do it on the core");
}

remote::RemoteInputSink& remote_input() {
  static remote::RemoteInputSink sink(session(), input_notice);
  return sink;
}

// How long a request sent from the text IPC waits for the core. Above the
// client's own call timeout, so the client says why first.
constexpr int kIpcWaitMs = 8000;

#ifdef KONCPC_SDL
// The frame's way to the window: the presenter and back_surface belong to
// whichever thread holds this: the session's frame pump presenting a frame
// (or its session thread, for `remote refresh`), or the main thread
// rebuilding the video (fullscreen). Taken under the session's frame lock,
// never the other way round.
std::mutex g_present_mutex;
HostPresenter g_presenter;

// g_present_mutex held.
void present_locked(const std::uint8_t* rgb24) {
  if (back_surface == nullptr) return;
  host_present_frame(g_presenter, rgb24, back_surface, koncpc_present_params());
  back_surface = video_ring_publish();
  g_frame_signal.signal_ready(false);
}

void present_to_window(const std::uint8_t* rgb24, int width, int height) {
  if (width != kHostFrameWidth || height != kHostFrameHeight) {
    static bool said = false;
    if (!said) {
      LOG_ERROR("--connect: the core's frame is "
                << width << "x" << height << ", not " << kHostFrameWidth << "x"
                << kHostFrameHeight);
      said = true;
    }
    return;
  }
  std::scoped_lock const lock(g_present_mutex);
  present_locked(rgb24);
}

// IPC `remote joy`: an SDL event of our own, so the main loop presses the
// control as it does for a gamepad (controller state is the main thread's).
Uint32 remote_joy_event() {
  static Uint32 const type = SDL_RegisterEvents(1);
  return type;
}

Sint32 encode_remote_joy(int slot, unsigned bit, bool pressed) {
  return static_cast<Sint32>((static_cast<unsigned>(slot) << 16) |
                             (pressed ? 1U << 8 : 0U) | (bit & 0xFFU));
}

// IPC `remote fullscreen`: the main loop applies the request and counts it
// done (the IPC thread waits for the count to move).
constexpr int kNoFullscreenRequest = -1;
constexpr int kFullscreenToggle = 2;  // 0 = fullscreen, 1 = windowed
std::atomic<int> g_fullscreen_request{kNoFullscreenRequest};
std::atomic<std::uint64_t> g_fullscreen_done{0};
std::atomic<bool> g_fullscreen_now{false};  // as the main loop last saw it
#endif

std::string status_line(const remote::Status& s) {
  char buf[384];
  std::snprintf(
      buf, sizeof(buf),
      "link=%s port=%d client=%u controller=%u role=%s paused=%d ring=%d "
      "shown=%llu pump=%llu seq=%llu interval=%u failures=%d pid=%u "
      "input_sent=%llu input_dropped=%llu last_drop=%s",
      remote::link_name(s.link), s.port, s.client_id, s.controller,
      s.is_controller() ? "controller" : "observer", s.paused ? 1 : 0,
      s.ring ? 1 : 0, static_cast<unsigned long long>(s.shown),
      static_cast<unsigned long long>(s.pump_looks),
      static_cast<unsigned long long>(s.seq), s.interval, s.failures,
      s.core_pid, static_cast<unsigned long long>(s.input_sent),
      static_cast<unsigned long long>(s.input_dropped),
      remote::drop_reason_name(s.last_drop));
  std::string line = buf;
  if (!s.command_error.empty())
    line += " command_error=" + ipc_args::quoted_field(s.command_error);
  if (!s.why.empty()) line += " why=" + s.why;
  return line;
}

std::string result_reply(const kcpc::Result& r) {
  if (r.ok()) return "OK " + status_line(session().status()) + "\n";
  switch (r.outcome) {
    case kcpc::Outcome::kClosed:
      return "ERR 503 not-connected " + r.message + "\n";
    case kcpc::Outcome::kTimeout:
      return "ERR 504 timeout " + r.message + "\n";
    case kcpc::Outcome::kBadReply:
      return "ERR 502 bad-reply " + r.message + "\n";
    case kcpc::Outcome::kReplied:
      break;
  }
  if (r.status == kcpc::Status::kNotController) {
    return "ERR 409 not-controller another client holds control (remote "
           "take)\n";
  }
  return "ERR 500 core-refused status=" +
         std::to_string(static_cast<int>(r.status)) + " " + r.message + "\n";
}

// The frame the window shows, read again from the ring first.
std::string frame_copy_reply(std::vector<std::uint8_t>& rgb, std::uint64_t& seq,
                             bool& paused) {
  switch (session().refresh_and_copy(rgb, seq, paused, kIpcWaitMs)) {
    case kcpc::Status::kOk:
      return {};
    case kcpc::Status::kNotPresent:
      return "ERR 503 no-frame not connected to a core that publishes a "
             "frame ring\n";
    default:
      return "ERR 503 busy\n";
  }
}

#ifdef KONCPC_SDL
// Input the text IPC hands to the window is refused up front when it could
// not be sent: the same answers as `pause` and `run`. Empty when it may go.
std::string input_refusal() {
  remote::Status const st = session().status();
  if (st.link != remote::Link::kConnected) {
    return "ERR 503 not-connected input is not sent while the link is down\n";
  }
  if (!st.is_controller()) {
    return "ERR 409 not-controller another client holds control (remote "
           "take)\n";
  }
  return {};
}
#endif

std::string queued_reply(remote::InputQueued queued) {
  switch (queued) {
    case remote::InputQueued::kQueued:
      return "OK\n";
    case remote::InputQueued::kObserver:
      return "ERR 409 not-controller another client holds control (remote "
             "take)\n";
    case remote::InputQueued::kNotConnected:
      return "ERR 503 not-connected input is not sent while the link is "
             "down\n";
    case remote::InputQueued::kFull:
      return "ERR 503 busy the input queue is full\n";
  }
  return "ERR 500\n";
}

// `remote type`'s text: the rest of the line after "type " verbatim, spaces
// included, as the core's own `input type` takes it.
std::string raw_type_text(const std::string& line) {
  std::size_t pos = line.find("remote");
  pos = pos == std::string::npos ? pos : line.find("type", pos + 6);
  if (pos == std::string::npos || pos + 5 > line.size()) return {};
  return line.substr(pos + 5);
}

std::string remote_command(const std::vector<std::string>& parts,
                           const std::string& line) {
  if (parts.size() == 1) return "OK " + status_line(session().status()) + "\n";
  if (parts[1] == "dbg") {
    // What the DevTools windows read and do, through their cache.
    return remote::debug_ipc(
        remote_link().debug,
        std::vector<std::string>(parts.begin() + 2, parts.end()));
  }
  if (parts[1] == "take") {
    return result_reply(
        session().call(remote::Command::kTakeControl, kIpcWaitMs));
  }
  if (parts[1] == "wait" && parts.size() >= 3) {
    remote::Link link = remote::Link::kConnected;
    if (parts[2] == "disconnected") {
      link = remote::Link::kDisconnected;
    } else if (parts[2] != "connected") {
      return "ERR 400 usage: remote wait (connected|disconnected) [ms]\n";
    }
    int timeout_ms = 10000;
    if (parts.size() >= 4) {
      try {
        timeout_ms = std::stoi(parts[3]);
      } catch (const std::invalid_argument&) {
        return "ERR 400 bad-number\n";
      } catch (const std::out_of_range&) {
        return "ERR 400 bad-number\n";
      }
    }
    remote::Status seen;
    if (!session().wait_link(link, timeout_ms, &seen)) {
      return "ERR 504 timeout " + status_line(seen) + "\n";
    }
    return "OK " + status_line(seen) + "\n";
  }
#ifdef KONCPC_SDL
  if (parts[1] == "fullscreen") {
    // The window's own: fullscreen on, off, or the other way (default).
    int request = kFullscreenToggle;
    if (parts.size() >= 3 && parts[2] == "on") {
      request = 0;
    } else if (parts.size() >= 3 && parts[2] == "off") {
      request = 1;
    } else if (parts.size() >= 3 && parts[2] != "toggle") {
      return "ERR 400 usage: remote fullscreen [on|off|toggle]\n";
    }
    std::uint64_t const before = g_fullscreen_done.load();
    g_fullscreen_request.store(request);
    auto const deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(5000);
    while (g_fullscreen_done.load() == before) {
      if (std::chrono::steady_clock::now() >= deadline) {
        return "ERR 504 timeout\n";
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return std::string("OK fullscreen=") +
           (g_fullscreen_now.load() ? "1" : "0") + "\n";
  }
  if ((parts[1] == "keydown" || parts[1] == "keyup") && parts.size() >= 3) {
    // One host key event in this window, down or up, with modifiers
    // (shift, ctrl, alt, gui): the window's own handling runs, the host
    // chords and the keymap included, so a script holds a key as a person
    // does.
    SDL_Keycode const key = SDL_GetKeyFromName(parts[2].c_str());
    if (key == SDLK_UNKNOWN) return "ERR 400 unknown-key " + parts[2] + "\n";
    unsigned mod = SDL_KMOD_NONE;
    for (std::size_t i = 3; i < parts.size(); ++i) {
      if (parts[i] == "shift") {
        mod |= SDL_KMOD_LSHIFT;
      } else if (parts[i] == "ctrl") {
        mod |= SDL_KMOD_LCTRL;
      } else if (parts[i] == "alt") {
        mod |= SDL_KMOD_LALT;
      } else if (parts[i] == "gui") {
        mod |= SDL_KMOD_LGUI;
      } else {
        return "ERR 400 unknown-modifier " + parts[i] + "\n";
      }
    }
    if (std::string refused = input_refusal(); !refused.empty()) {
      return refused;
    }
    bool const down = parts[1] == "keydown";
    SDL_Event e = {};
    e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    e.key.key = key;
    e.key.mod = static_cast<SDL_Keymod>(mod);
    e.key.scancode = SDL_GetScancodeFromKey(key, nullptr);
    e.key.down = down;
    if (!SDL_PushEvent(&e)) {
      return "ERR 500 " + std::string(SDL_GetError()) + "\n";
    }
    return "OK\n";
  }
  if (parts[1] == "focus" && parts.size() == 3 && parts[2] == "lost") {
    // The window lost the keyboard focus, as when a person switches away.
    if (std::string refused = input_refusal(); !refused.empty()) {
      return refused;
    }
    SDL_Event e = {};
    e.type = SDL_EVENT_WINDOW_FOCUS_LOST;
    e.window.windowID =
        mainSDLWindow != nullptr ? SDL_GetWindowID(mainSDLWindow) : 0;
    if (!SDL_PushEvent(&e)) {
      return "ERR 500 " + std::string(SDL_GetError()) + "\n";
    }
    return "OK\n";
  }
#endif
  if (parts[1] == "type" && parts.size() >= 3) {
    // Text typed as paste and the virtual keyboard type it (the autocmd
    // encoding, through the input sink): the rest of the line verbatim, and
    // "\\n" is RETURN. The answer says whether it was queued.
    std::string const text = raw_type_text(line);
    std::string typed;
    for (std::size_t i = 0; i < text.size(); ++i) {
      if (text[i] == '\\' && i + 1 < text.size() && text[i + 1] == 'n') {
        typed += '\n';
        ++i;
      } else {
        typed += text[i];
      }
    }
    std::size_t cut_at = 0;
    remote::InputQueued const queued = remote_input().type_text(typed, &cut_at);
    if (queued == remote::InputQueued::kQueued && cut_at != 0) {
      return "OK truncated=" + std::to_string(cut_at) + "\n";
    }
    return queued_reply(queued);
  }
#ifdef KONCPC_SDL
  if (parts[1] == "joy" && parts.size() == 5) {
    // A joystick direction or fire button, as a gamepad presses it: the
    // main loop runs controller_apply_bit() (joystick-presses-keys mode
    // applies), as it does for a gamepad's event.
    static const std::pair<const char*, unsigned> kBits[] = {
        {"up", vjoy::VJOY_UP},       {"down", vjoy::VJOY_DOWN},
        {"left", vjoy::VJOY_LEFT},   {"right", vjoy::VJOY_RIGHT},
        {"fire1", vjoy::VJOY_FIRE1}, {"fire2", vjoy::VJOY_FIRE2}};
    unsigned bit = 0;
    for (const auto& [name, value] : kBits) {
      if (parts[3] == name) bit = value;
    }
    if ((parts[2] != "0" && parts[2] != "1") || bit == 0 ||
        (parts[4] != "down" && parts[4] != "up")) {
      return "ERR 400 usage: remote joy <0|1> "
             "<up|down|left|right|fire1|fire2> <down|up>\n";
    }
    if (std::string refused = input_refusal(); !refused.empty()) {
      return refused;
    }
    SDL_Event e = {};
    e.type = remote_joy_event();
    e.user.code =
        encode_remote_joy(parts[2] == "1" ? 1 : 0, bit, parts[4] == "down");
    if (e.type == 0 || !SDL_PushEvent(&e)) {
      return "ERR 500 " + std::string(SDL_GetError()) + "\n";
    }
    return "OK\n";
  }
  if (parts[1] == "key" && parts.size() == 3) {
    // A host key pressed and released in this window, as if typed: the
    // window's own key handling runs (the keymap, then the action), so a
    // script can check the path a person's F1 takes. A test window
    // (KONCPC_TEST_WINDOW) drops host keys, these included.
    SDL_Keycode const key = SDL_GetKeyFromName(parts[2].c_str());
    if (key == SDLK_UNKNOWN) return "ERR 400 unknown-key " + parts[2] + "\n";
    SDL_Event e = {};
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.key = key;
    e.key.scancode = SDL_GetScancodeFromKey(key, nullptr);
    e.key.down = true;
    if (!SDL_PushEvent(&e))
      return "ERR 500 " + std::string(SDL_GetError()) + "\n";
    e.type = SDL_EVENT_KEY_UP;
    e.key.down = false;
    SDL_PushEvent(&e);
    return "OK\n";
  }
#endif
  return "ERR 400 usage: remote [take | key <name> | (keydown|keyup) <name> "
         "[shift|ctrl|alt|gui]... | type <text> | joy <0|1> <dir> <down|up> | "
         "focus lost | fullscreen [on|off|toggle] | wait "
         "(connected|disconnected) [ms] | dbg ...]\n";
}

}  // namespace

bool koncpc_connect_mode() {
  return g_connect_port.load(std::memory_order_relaxed) != 0;
}

int koncpc_connect_port() {
  return g_connect_port.load(std::memory_order_relaxed);
}

void koncpc_connect_set_port(int port) {
  g_connect_port.store(port, std::memory_order_relaxed);
}

bool koncpc_action_available(int action) {
  if (!koncpc_connect_mode()) return true;
  switch (action) {
    case KONCPC_GUI:       // pause/run the core
    case KONCPC_EXIT:      // the frontend's own
    case KONCPC_FULLSCRN:  // the window's
    case KONCPC_SCRNSHOT:  // the shown frame
    case KONCPC_DEBUG:     // this process's log
    case KONCPC_DEVTOOLS:  // the core's, over the wire (beads-3sp.6)
    // Input goes to the core through the input sink (beads-3sp.4); the
    // joystick emulation mode is the frontend's own keymap (decision D-E).
    case KONCPC_VKBD:
    case KONCPC_VJOY:
    case KONCPC_PASTE:
    case KONCPC_JOY:
      return true;
    default:
      return false;
  }
}

bool koncpc_debug_window_on_the_wire(const char* key) {
  int const i = devtools_window_index(key);
  return i >= 0 && kDevToolsWindows[i].on_the_wire;
}

bool koncpc_debug_window_available(const char* key) {
  if (!koncpc_connect_mode() || koncpc_debug_window_on_the_wire(key)) {
    return true;
  }
  // These only press keys, which the input sink sends to the core.
  return key != nullptr &&
         (std::strcmp(key, "$vkbd") == 0 || std::strcmp(key, "$vjoy") == 0);
}

dbg::IDebugTarget& koncpc_connect_debug_target() { return remote_link().debug; }

void koncpc_connect_debug_frame() {
#ifdef KONCPC_SDL
  static std::uint64_t seen = 0;
  std::uint64_t const stops = remote_link().debug.breakpoint_stops();
  if (stops != seen) {
    seen = stops;
    imgui_state.show_devtools = true;
  }
#endif
}

bool koncpc_connect_menu_action(int action) {
  if (!koncpc_action_available(action)) {
    not_in_connect("This action");
    return false;
  }
  switch (action) {
    case KONCPC_GUI:
      // F1 pauses a local machine and opens its menu; that menu acts on a
      // machine, so a frontend only pauses or runs the core.
      if (session().status().is_controller()) {
        session().post(remote::Command::kTogglePause);
      }
#ifdef KONCPC_SDL
      else {
        ui_host().toast(UiToastLevel::Info,
                        "Another client controls the core: take control "
                        "to pause or run it");
      }
#endif
      return false;
    case KONCPC_SCRNSHOT:
      dumpScreen();  // the shown frame, see dumpScreenTo()
      return false;
    default:
      return true;
  }
}

std::optional<std::string> koncpc_connect_ipc(
    const std::vector<std::string>& parts, const std::string& line) {
  const std::string& cmd = parts[0];
  // `devtools` opens the frontend's DevTools, whose core windows read the
  // core over the wire.
  if (cmd == "devtools" && parts.size() >= 3 && parts[1] == "show" &&
      devtools_window_index(parts[2].c_str()) >= 0 &&
      !koncpc_debug_window_on_the_wire(parts[2].c_str())) {
    return "ERR 409 not-on-the-wire '" + parts[2] +
           "' reads state a --connect frontend does not get yet\n";
  }
  if (cmd == "ping" || cmd == "version" || cmd == "gui" || cmd == "quit" ||
      cmd == "devtools") {
    return std::nullopt;
  }
  if (cmd == "help" || cmd == "commands") {
    return std::string(
        "OK --connect frontend of the core on port " +
        std::to_string(koncpc_connect_port()) +
        ": ping, version, gui, quit [code], pause, run, hash frame, "
        "screenshot [path | window path], devtools <on|off|show|hide> "
        "[name], remote [take | key <name> | (keydown|keyup) <name> "
        "[shift|ctrl|alt|gui]... | type <text> | joy <0|1> <dir> <down|up> | "
        "focus lost | fullscreen [on|off|toggle] | wait "
        "(connected|disconnected) [ms] | dbg (state | regs | mem <addr> <len> "
        "[ram] | disasm <addr> <count> | step [in|over|out] | poke <addr> "
        "<byte>)]. Everything else acts on a machine: ask the core.\n");
  }
  if (cmd == "remote") return remote_command(parts, line);
  if (cmd == "pause") {
    return result_reply(session().call(remote::Command::kPause, kIpcWaitMs));
  }
  if (cmd == "run") {
    return result_reply(session().call(remote::Command::kRun, kIpcWaitMs));
  }
  if (cmd == "hash" && parts.size() >= 2 && parts[1] == "frame") {
    std::vector<std::uint8_t> rgb;
    std::uint64_t seq = 0;
    bool paused = false;
    if (std::string refused = frame_copy_reply(rgb, seq, paused);
        !refused.empty()) {
      return refused;
    }
    uLong crc = crc32(0L, nullptr, 0);
    crc = crc32(crc, rgb.data(), static_cast<uInt>(rgb.size()));
    char reply[160];
    std::snprintf(reply, sizeof(reply),
                  "OK crc32=%08lX seq=%llu paused=%d width=%d height=%d "
                  "stride=%d format=rgb24\n",
                  crc, static_cast<unsigned long long>(seq), paused ? 1 : 0,
                  kHostFrameWidth, kHostFrameHeight, kHostFrameWidth * 3);
    return std::string(reply);
  }
#ifdef KONCPC_SDL
  if (cmd == "screenshot" && parts.size() == 3 && parts[1] == "window") {
    // The whole window, chrome included, as the next present draws it.
    const std::string& path = parts[2];
    if (!ipc_is_safe_path(path)) return "ERR 403 path-traversal-blocked\n";
    std::uint64_t const before = video_window_screenshots_taken();
    video_request_window_screenshot(path);
    auto const deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(5000);
    // Done when the flip served the request: the file is whole (or failed).
    while (std::chrono::steady_clock::now() < deadline) {
      if (video_window_screenshots_taken() != before) {
        return std::string(video_window_screenshot_written()
                               ? "OK\n"
                               : "ERR 500 write-failed\n");
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return std::string("ERR 504 timeout\n");
  }
#endif
  if (cmd == "screenshot" && parts.size() == 1) {
    kcpc::Status const saved = dumpScreen();
    if (saved == kcpc::Status::kNotPresent)
      return std::string("ERR 503 no-frame\n");
    return std::string(saved == kcpc::Status::kOk ? "OK\n"
                                                  : "ERR 500 write-failed\n");
  }
  if (cmd == "screenshot" && parts.size() == 2) {
    if (!ipc_is_safe_path(parts[1])) return "ERR 403 path-traversal-blocked\n";
    std::vector<std::uint8_t> rgb;
    std::uint64_t seq = 0;
    bool paused = false;
    if (std::string refused = frame_copy_reply(rgb, seq, paused);
        !refused.empty()) {
      return refused;
    }
    if (koncpc_save_frame_png(rgb, parts[1]) != kcpc::Status::kOk) {
      return std::string("ERR 500 write-failed\n");
    }
    return std::string("OK\n");
  }
  return "ERR 409 no-local-machine '" + cmd +
         "' acts on a machine, and a --connect frontend builds none: ask "
         "the core\n";
}

remote::Status koncpc_connect_status() { return session().status(); }

void koncpc_connect_post(remote::Command command) { session().post(command); }

bool koncpc_connect_copy_shown(std::vector<std::uint8_t>& rgb24,
                               std::uint64_t& seq, bool& paused) {
  return session().copy_shown(rgb24, seq, paused);
}

void koncpc_connect_start() {
  input_sink_set(&remote_input());
  remote::Options options;
  options.port = koncpc_connect_port();
  options.service = &remote_link().debug;
  options.notice = input_notice;
#ifdef KONCPC_SDL
  options.sink = present_to_window;
  // A refused edit, a step that timed out: told as a local one is.
  remote_link().debug.set_notify([](const std::string& note) {
    ui_host().toast(UiToastLevel::Info, note);
  });
#endif
  session().start(options);
}

void koncpc_connect_stop() {
  if (koncpc_connect_mode()) session().stop();
}

#ifdef KONCPC_SDL
namespace {

// Fullscreen rebuilds the window and its surfaces. The session's frame pump
// presents into back_surface, so it waits on g_present_mutex meanwhile; the
// new surface may be of another pixel format, which the presenter's staging
// surfaces would keep (host_present.h), so it starts again.
void toggle_fullscreen() {
  bool failed = false;
  bool windowless = false;
  {
    std::scoped_lock const lock(g_present_mutex);
    std::optional<bool> fullscreen_now;
    if (mainSDLWindow != nullptr) {
      fullscreen_now =
          (SDL_GetWindowFlags(mainSDLWindow) & SDL_WINDOW_FULLSCREEN) != 0;
    }
    video_shutdown();
    CPC.scr_window =
        koncpc_fullscreen_toggle_target(-1, CPC.scr_window, fullscreen_now);
    failed = video_init() != 0;
    // video_init() falls back to the headless plugin when no window opens.
    windowless = g_headless;
    g_presenter.reset();
    // The new surface is empty: show the last frame again from here, so it
    // does not wait for the session (which serves nothing while the core is
    // away). The copy goes when this returns, so the presenter forgets it.
    std::vector<std::uint8_t> rgb;
    std::uint64_t seq = 0;
    bool paused = false;
    if (!failed && !windowless && session().copy_shown(rgb, seq, paused) &&
        rgb.size() ==
            static_cast<std::size_t>(kHostFrameWidth) * kHostFrameHeight * 3) {
      present_locked(rgb.data());
      g_presenter.reset();
    }
  }
  // Outside the lock: the teardown stops the session's frame pump, which may
  // be waiting on it.
  if (failed || windowless) {
    fprintf(stderr, "ERROR: --connect needs a window, and none opened.\n");
    cleanExit(-1, false);
  }
#ifdef __APPLE__
  koncpc_setup_macos_menu();
#endif
}

void handle_event(const SDL_Event& event) {
  static HostKeys host_keys;
  switch (event.type) {
    case SDL_EVENT_KEY_DOWN: {
      if (ui_host().any_keyboard_ui_active() ||
          ui_host().debugger_takes_key(event)) {
        break;
      }
      // The host's chords (Cmd/Ctrl+K/O/S) are the frontend's and never
      // reach the CPC, as locally; their actions need a local machine.
      bool const ctrl = (event.key.mod & SDL_KMOD_CTRL) != 0;
      bool const cmd_key = (event.key.mod & SDL_KMOD_GUI) != 0;
      if (host_chord_for(event.key.key, ctrl, cmd_key, kHostChordApple,
                         CPC.host_chords != 0) != HostChord::None) {
        if (!event.key.repeat) not_in_connect("This shortcut");
        break;
      }
      CPCScancode const scancode =
          CPC.InputMapper->CPCscancodeFromKeysym(event.key.key, event.key.mod);
      if (scancode & MOD_EMU_KEY) {
        // Emulator commands stay in the frontend: one per physical press.
        if (!event.key.repeat) koncpc_menu_action(static_cast<int>(scancode));
      } else if (!event.key.repeat && host_keys.press(event.key, scancode)) {
        // The CPC repeats a held key itself.
        input_sink().key(scancode, true, true);
      }
      break;
    }
    case SDL_EVENT_KEY_UP: {
      // Always sent, open dialog or not: a release the core misses would
      // leave the key down there.
      if (auto const held = host_keys.release(event.key)) {
        input_sink().key(*held, false, true);
      }
      break;
    }
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
    case SDL_EVENT_WINDOW_MOVED:
      koncpc_handle_window_geometry_event(event);
      break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
    case SDL_EVENT_WINDOW_MINIMIZED:
      // Decision D-H: release what this window held down, after the keys
      // sent before, and do not pause a core others may be watching.
      remote_input().release_all();
      host_keys.clear();
      break;
    case SDL_EVENT_GAMEPAD_ADDED:
    case SDL_EVENT_GAMEPAD_REMOVED:
    case SDL_EVENT_JOYSTICK_ADDED:
    case SDL_EVENT_JOYSTICK_REMOVED:
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
    case SDL_EVENT_JOYSTICK_BUTTON_DOWN:
    case SDL_EVENT_JOYSTICK_BUTTON_UP:
    case SDL_EVENT_JOYSTICK_AXIS_MOTION:
      koncpc_handle_controller_event(event);
      break;
    case SDL_EVENT_DROP_FILE:
      not_in_connect("Dropping a file");
      break;
    case SDL_EVENT_QUIT:
      koncpc_quit_from_sdl_event();
      break;
    default:
      if (event.type == remote_joy_event() && event.type != 0) {
        auto const code = static_cast<unsigned>(event.user.code);
        controller_apply_bit(static_cast<int>(code >> 16), code & 0xFFU,
                             (code & (1U << 8)) != 0);
      }
      break;
  }
}

// One render iteration: wait up to a 50 Hz period for a frame from the
// session (pumping events, which keeps the macOS run loop alive), take it
// when it came, and draw the window either way, so the UI stays live on a
// paused or lost core.
void render() {
  constexpr auto kMaxWait = std::chrono::milliseconds(20);
  auto const deadline = std::chrono::steady_clock::now() + kMaxWait;
  bool skip = false;
  bool fresh = false;
  while (!(fresh = g_frame_signal.try_wait_ready_for(1, skip))) {
    SDL_PumpEvents();
    if (std::chrono::steady_clock::now() >= deadline) break;
  }
  if (fresh && !skip) video_ring_present();
  video_display();
  if (vid_plugin->flip_b != nullptr) vid_plugin->flip_b(vid_plugin);
  video_take_pending_window_screenshot();
}

// The window's title names the core it shows, so two frontends on one
// desktop can be told apart. Read back from the window each time: a rebuilt
// window (fullscreen) comes with the plugin's title.
void update_title() {
  if (mainSDLWindow == nullptr) return;
  remote::Status const st = session().status();
  char title[128];
  if (st.link == remote::Link::kConnected) {
    std::snprintf(title, sizeof(title), "konCePCja - core %u on port %d",
                  st.core_pid, st.port);
  } else {
    std::snprintf(title, sizeof(title), "konCePCja - %s (port %d)",
                  remote::link_name(st.link), st.port);
  }
  const char* current = SDL_GetWindowTitle(mainSDLWindow);
  if (current == nullptr || std::strcmp(current, title) != 0) {
    SDL_SetWindowTitle(mainSDLWindow, title);
  }
}

}  // namespace

void koncpc_connect_main_loop() {
  SDL_Event event;
  while (true) {
    koncpc_quit_on_signal();
    update_title();
    while (SDL_PollEvent(&event)) {
      if (koncpc_test_window_drops_event(event.type)) continue;
      if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED &&
          mainSDLWindow != nullptr &&
          event.window.windowID == SDL_GetWindowID(mainSDLWindow)) {
        cleanExit(0);
        SDL_FlushEvent(SDL_EVENT_QUIT);  // see the local loop
      }
      ui_host().process_event(event);
      handle_event(event);
    }
    render();
    int const ipc_request = g_fullscreen_request.exchange(kNoFullscreenRequest);
    if (ipc_request != kNoFullscreenRequest) {
      bool const fullscreen_now =
          mainSDLWindow != nullptr &&
          (SDL_GetWindowFlags(mainSDLWindow) & SDL_WINDOW_FULLSCREEN) != 0;
      // scr_window values: 0 = fullscreen, 1 = windowed.
      int target = ipc_request;
      if (ipc_request == kFullscreenToggle) target = fullscreen_now ? 1 : 0;
      imgui_state.fullscreen_request = target;
    }
    if (imgui_state.fullscreen_request != -1) {
      int const requested = imgui_state.fullscreen_request;
      imgui_state.fullscreen_request = -1;
      int actual = CPC.scr_window;
      if (mainSDLWindow != nullptr) {
        actual =
            (SDL_GetWindowFlags(mainSDLWindow) & SDL_WINDOW_FULLSCREEN) ? 0 : 1;
      }
      CPC.scr_window = actual;
      if (actual != requested) toggle_fullscreen();
    }
    if (ipc_request != kNoFullscreenRequest) {
      g_fullscreen_now.store(
          mainSDLWindow != nullptr &&
          (SDL_GetWindowFlags(mainSDLWindow) & SDL_WINDOW_FULLSCREEN) != 0);
      g_fullscreen_done.fetch_add(1);
    }
  }
}
#endif  // KONCPC_SDL
