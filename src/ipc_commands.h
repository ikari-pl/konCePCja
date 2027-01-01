// ipc_commands.h: what the text IPC server (koncepcja_ipc_server.cpp) and the
// files its commands live in (ipc_commands_*.cpp, one per `help` category)
// share. Nothing else includes it, but for the unit tests.
//
// A command is one handler and one register_command() call, side by side in
// the file of its category; the CORE ones are in the server's own file. A
// command that may wait for the machine also passes a Waits (below).
#pragma once

#include <atomic>
#include <cstdint>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "config_profile.h"
#include "kcpc/kcpc_host.h"
#include "koncepcja.h"
#include "koncepcja_ipc_server.h"

struct asic_t;

namespace ipc_commands {

using Words = std::vector<std::string>;
// Gets the words of the command line and the line itself; returns the reply.
using Handler = std::function<std::string(const Words&, const std::string&)>;

// Whether the command with these words waits for the machine to run frames, for
// the main loop to draw one or to drain a request, or steps the machine itself.
// The frame runner holds all of that up while it runs an `event` command, so
// such a command would stop the machine for its whole timeout, or for good;
// `event` refuses it. Null: never.
using Waits = bool (*)(const Words&);
inline bool always_waits(const Words& /*parts*/) { return true; }

struct IpcCommand {
  std::string name;
  std::string category;
  std::string usage;
  std::string description;
  std::string man_page;
  Handler handler;
  Waits waits = nullptr;
};

// Every command `help` lists, filled on the first call. `help` and `commands`
// themselves are not in it.
const std::map<std::string, IpcCommand>& registry();

void register_command(const std::string& name, const std::string& category,
                      const std::string& usage, const std::string& description,
                      const std::string& man_page, Handler handler,
                      Waits waits = nullptr);

void register_debug_commands();
void register_hardware_commands();
void register_input_commands();
void register_media_commands();
void register_tools_commands();

// The reply to a command nobody knows, with the closest name there is. Some
// commands also answer it when they are given no subcommand.
std::string unknown_command(const std::string& cmd);

// ---- arguments
// Decimal, 0x, $, &, # and bare hex; both throw std::invalid_argument, which
// handle_command() answers as bad-number.
unsigned long parse_number(const std::string& s);
int parse_int(const std::string& s);
std::vector<std::string> split_ws(const std::string& s);
// ipc_is_safe_path()'s rule.
bool is_safe_path(const std::string& path_str);
// Why a command that takes a path refuses words it has no use for: a path with
// a space in it used to be cut there, and the command wrote to the wrong file.
constexpr const char* kSurplusWords =
    "ERR 400 too-many-words (put a path that has spaces in double quotes)\n";
constexpr const char* kBadHex =
    "ERR 400 bad-hex (two hex digits per byte, e.g. C3 0040 or 0xC3)\n";
constexpr const char* kBadHexPattern =
    "ERR 400 bad-hex (two hex digits per byte, ?? for any byte)\n";
// Reads the rest of `in`. False on a read error; the stream's iterators would
// throw it instead (libstdc++, for one, opens a directory and then fails).
template <typename Bytes>
bool read_rest(std::ifstream& in, Bytes& out) {
  char chunk[4096];
  while (in) {
    in.read(chunk, sizeof(chunk));
    out.insert(out.end(), chunk, chunk + in.gcount());
  }
  return !in.bad();
}

// ---- replies
// OK and ERR with the debug context (PC, SP, run state ...) at the end.
std::string ok_with_context(const std::string& body = "");
std::string err_with_context(int code, const std::string& msg);
// Why a copy of the machine's frame was refused, or nullptr.
const char* frame_copy_refusal(kcpc::Status status);
// Gives back a lease whose wait timed out; returns the 409 reply.
std::string z80_not_idle(CpcPauseLease& lease);
// Format a private snapshot after releasing the machine.
std::string asic_reply(const std::function<std::string(const asic_t&)>& dump);
// A path as a quoted field, with what would break out of it escaped.
std::string quoted_path(const std::string& path);

// ---- the server and the main thread
// The running server, or nullptr.
extern KoncepcjaIpcServer* g_ipc_instance;
// Every bounded wait gives up on this, or stop() waits the deadline out.
bool ipc_server_stopping();
// Pauses the machine and returns once the stop has happened.
void pause_until_announced();
// Changes the machine alone, under a lease unless the caller holds one. False,
// and nothing changed, when it could not be held still.
bool config_change_machine(IpcConfigHold hold,
                           const std::function<void()>& change);
constexpr const char* kNotFromEvent = "ERR 409 not-from-event\n";
// Whether an `event` command must be refused (kNotFromEvent).
bool waits_for_the_machine(const Words& parts);
constexpr int kWaitDefaultTimeoutMs = 5000;
// The thread ipc_drain_input() runs on.
extern std::atomic<std::thread::id> g_ipc_drain_thread;
// The model `config set model` staged, or -1.
extern std::atomic<int> g_pending_model;
bool is_window_key(const std::string& key);
// An empty string on success, else the reply that says why not.
std::string ipc_request_rebuild_and_wait();
// A profile went into the settings: an open Settings dialog's Cancel keeps it.
// Takes the values, as the profile's file can change before the main thread
// hears of them.
void tell_settings_profile(const NamedSettings& named);
enum class IpcConfigSaveResult : uint8_t {
  Ok,
  Failed,
  NotDrained,
  StillRunning,
  ShuttingDown
};
IpcConfigSaveResult ipc_request_config_save_and_wait();

struct IpcConfigFile {
  std::mutex mutex;
  std::string path;
};
extern IpcConfigFile g_ipc_config_file;

// Mouse input staging.  IPC commands run on the server thread, but the mouse
// devices (AMX, Symbiface PS/2) keep non-atomic accumulators that the main
// thread reads.  So instead of poking them directly, IPC accumulates relative
// deltas + the current button mask here, and ipc_drain_input() (called once per
// frame on the main thread) flushes them through the same amx_mouse_update() /
// symbiface_mouse_update() entry points SDL uses.  Mirrors the deferral pattern
// used by g_m4_http.drain_pending() and g_repaint_pending.
struct IpcMousePending {
  std::mutex mutex;  // guards the dx/dy/buttons group as one snapshot
  int32_t dx{0};
  int32_t dy{0};
  uint32_t buttons{0};  // SDL button mask (Left=1, Middle=2, Right=4)
  std::atomic<bool> dirty{false};  // fast-path: skip the lock when idle
  // Published by the main thread each frame so the IPC thread can gate the
  // "no mouse device" error without reading the peripherals' plain-bool enabled
  // flags cross-thread (those flags are written on the main thread).
  std::atomic<bool> device_active{false};
};
extern IpcMousePending g_ipc_mouse;

// Light-gun input staging — the same deferral as the mouse above.  The IPC
// thread accumulates an absolute window-pixel aim and the trigger level here;
// ipc_drain_input() flushes them on the main thread through the same
// CPC.phazer_* entry points SDL uses (cpc_aim_light_gun()'s window→frame
// mapping, and the Trojan FIRE1 pulse).  CPC.phazer_x/y/pressed are plain
// (non-atomic) main-thread state, so the IPC thread never writes them directly.
struct IpcGunPending {
  std::mutex mutex;  // guards the x/y/trigger group as one snapshot
  // std::optional over a -1 sentinel: negative window px (a left/top monitor in
  // a multi-monitor setup) is a valid aim and must not read as "untouched".
  std::optional<int32_t> x;  // staged window px (headless: screenshot px)
  std::optional<int32_t> y;
  // x/y are already frame pixels (CPC.phazer_x/y's own units: KCPC's GUN),
  // not pixels to map through cpc_aim_light_gun().
  bool aim_in_frame = false;
  std::optional<int> trigger;  // 0 = released, 1 = pressed; nullopt = untouched
  std::atomic<bool> dirty{false};  // fast-path: skip the lock when idle
  // Published by the main thread each frame (phazer_emulation != None) so the
  // IPC thread can gate the "no gun" error without reading CPC.phazer_emulation
  // cross-thread.
  std::atomic<bool> device_active{false};
};
extern IpcGunPending g_ipc_gun;

}  // namespace ipc_commands
