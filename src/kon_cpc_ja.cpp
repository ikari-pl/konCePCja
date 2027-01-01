// konCePCja — host shell: emulator entry point and main loop, Z80/render
// thread orchestration, ROM setup and gate-array banking view, SDL event
// dispatch, audio push, and lifecycle (pause/reset/cleanup).

#include <algorithm>
#include <cctype>
#include <chrono>
#include <climits>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>
#ifndef _MSC_VER
#include <unistd.h>
#endif

#ifdef _WIN32
/* clang-format off */
#include <windows.h>
#include <timeapi.h>
/* clang-format on */
#endif

#ifdef HAS_LIBCURL
#include <curl/curl.h>
#endif

#ifdef KONCPC_SDL
#include "SDL3/SDL.h"
#include "macos_menu.h"
#include "test_window.h"
#include "video_gpu.h"
#include "video_host.h"
#endif

#include "amdrum.h"
#include "amx_mouse.h"
#include "asic_debug.h"
#include "audio_pace_testable.h"
#include "autotype.h"
#include "avi_recorder.h"
#include "chip_view.h"
#include "config_location.h"
#include "configuration.h"
#include "connect_mode.h"
#include "cpc_key_tables.h"
#include "crtc_types.h"
#include "data_areas.h"
#include "drive_sounds.h"
#include "emu_frame.h"
#include "fifo_mutex.h"
#include "frame_pacer.h"
#include "gfx_finder.h"
#include "host_clock.h"
#include "host_present.h"
#include "host_state.h"  // g_host_tape / host_status / frame metrics
#include "host_surface.h"
#include "hw_views.h"
#include "input_sink.h"
#include "joy_key_capture.h"
#include "kcpc/fb_publish.h"
#include "kcpc/kcpc_host.h"
#include "keyboard.h"
#include "keyboard_manager.h"
#include "koncepcja.h"
#include "koncepcja_ipc_server.h"
#include "launch_echo.h"
#include "m4_net_job.h"
#include "m4board.h"
#include "m4board_http.h"
#include "memutils.h"
#include "plotter_view.h"
#include "quit_policy.h"
#include "serial_interface.h"
#include "smartwatch.h"
#include "startup_manifest.h"
#include "stringutils.h"
#include "symbiface.h"
#include "symfile.h"
#include "telnet_console.h"
#include "trace.h"
#include "update_core.h"
#include "updater.h"
#include "video_fallback.h"
#include "video_plugin.h"
#include "vjoystick_map.h"
#include "wav_recorder.h"
#include "window_rescue.h"
#include "ym_recorder.h"
#include "z80_view.h"
#include "zip_archive.h"

// No ImGui or DevTools header here: the main loop talks to the UI through
// IUiHost only (P1.5.1, beads-cv2.6).  imgui_state.h carries the UI request
// flags (show_devtools, fullscreen_request, ...) and links in every build;
// see iui_host.h for why those stay outside the host interface.
#include "host_chords.h"
#include "imgui_state.h"
#include "ipc_mru.h"
#include "iui_host.h"
#ifdef KONCPC_MODERN_UI
#include "debug_target.h"
#include "imgui_ui_host.h"
#endif
#include "menu_actions.h"

Symfile g_symfile;

namespace {
KoncepcjaIpcServer* g_ipc = new KoncepcjaIpcServer();
}
#include <errno.h>

#include <cstring>

#include "argparse.h"
#include "cartridge.h"
#include "disc_save.h"  // disc_read_file, disc_replace_file
#include "errors.h"
#include "fileutils.h"
#include "imgui_ui_testable.h"
#include "log.h"
#include "media_open.h"
#include "portable-file-dialogs.h"
#include "ram_fill.h"
#include "savepng.h"
#include "session_recording.h"
#include "silicon_disc.h"
#include "slotshandler.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"
#include "tape_line_in.h"

inline constexpr int MAX_NB_JOYSTICKS = 2;
inline constexpr int POLL_INTERVAL_MS = 1;

#ifndef DESTDIR
#define DESTDIR ""
#endif

extern t_z80regs z80;
extern std::vector<Breakpoint> breakpoints;

extern t_disk_format disk_format[];

extern byte* pbCartridgePages[];

#ifdef KONCPC_SDL
extern SDL_Window* mainSDLWindow;
extern SDL_Renderer* renderer;

namespace {
SDL_AudioStream* audio_stream = nullptr;
}  // namespace
// Independent host cosmetic-sound stream (drive/tape SFX). It owns its own
// logical audio device on the default output, so SDL/the OS mixes it with the
// emulated AY device at the output layer — physically decoupled from the AY
// stream (audio_stream), never summed into the AY buffer. SDL's own audio
// thread pulls samples from it via drive_sounds_audio_callback.
namespace {
SDL_AudioStream* drive_audio_stream = nullptr;
}  // namespace
#endif
extern HostSurface* back_surface;
HostSurface* back_surface = nullptr;
extern video_plugin* vid_plugin;
video_plugin* vid_plugin;

namespace {
bool g_take_screenshot = false;
}  // namespace
bool g_headless = false;
extern bool g_debug;
bool g_debug = false;
namespace {
bool g_log_fps = false;  // --fps: log once-per-second FPS to stdout

bool g_exit_on_break = false;

enum : std::uint8_t { EXIT_NONE, EXIT_FRAMES, EXIT_MS } g_exit_mode = EXIT_NONE;

dword g_exit_target = 0;

dword g_exit_start_ticks = 0;
}  // namespace

// Autotype keyboard-scan synchronization:
// Set when the Z80 reads the keyboard matrix via PPI Port A (PSG reg 14).
// The autotype tick is gated on this flag so key changes happen between scan
// cycles.
namespace {
bool g_keyboard_scanned = false;
// Engine=1: the rows the firmware actually read this frame (machine
// take_key_scanned_rows(), read-and-clear — captured ONCE per frame here and
// shared by the autotype scan gate and the KeyboardManager relay).
uint16_t g_engine1_scanned_rows = 0;
// A break fired while a KONCPC_WAITBREAK was still queued (e.g. `-a 'call 0'
// -a KONCPC_WAITBREAK` where BASIC executes the CALL before the queue reaches
// the WAITBREAK). The WAITBREAK consumes the latch instead of blocking on a
// breakpoint that already came and went.
bool g_waitbreak_latch = false;
}  // namespace

bool autotype_waitbreak_in_flight() {
  return g_autotype_queue.is_blocked() ||
         g_autotype_queue.has_pending_command(KONCPC_WAITBREAK);
}
namespace {
int g_keyboard_scan_timeout = 0;  // frames since last scan, for fallback

const int kAutotypeScanTimeoutFrames =
    10;  // inject anyway after N frames without a scan
}  // namespace

#ifdef KONCPC_SDL
namespace {
int topbar_height_px = 24;
}  // namespace
#endif

extern t_CPC CPC;
// Two device slots -> CPC joystick 0 and 1.  A slot holds EITHER a high-level
// SDL_Gamepad (preferred) OR a raw SDL_Joystick (fallback for non-gamepad
// devices); device_instance[] maps an SDL event's instance id back to its slot
// for hotplug and per-slot input routing.
#ifdef KONCPC_SDL
namespace {
SDL_Joystick* joysticks[MAX_NB_JOYSTICKS];

SDL_Gamepad* gamepads[MAX_NB_JOYSTICKS] = {nullptr};

SDL_JoystickID device_instance[MAX_NB_JOYSTICKS] = {0};
}  // namespace
#endif

// Emulation/render thread split (P1.2a)
// g_emu_paused: authoritative pause flag shared between threads.
// cpc_pause()/cpc_resume() keep CPC.paused and g_emu_paused in sync.
// Z80 thread reads g_emu_paused; render thread reads it for the paused-overlay
// path.
std::atomic<bool> g_emu_paused{false};
// Set true when main() wants the Z80 thread to exit cleanly.
namespace {
std::atomic<bool> g_z80_thread_quit{false};
}  // namespace
// A quit requested off the main thread (IPC `quit`, the Z80 thread, HTTP,
// telnet): exit code plus whether it may raise the unsaved-disk dialog. IPC
// `quit` and the break/exit-after paths pass askIfUnsaved=false, and that has
// to survive the hop to the main thread or the main thread re-asks.
namespace {
QuitMailbox g_quit_mailbox;
}  // namespace
// SIGTERM/SIGINT land here (SDL's own handlers are disabled). A signal is a
// programmatic exit: the main loop polls this and quits without a dialog. A
// second signal before that happens restores the default action and re-raises
// it, so a wedged main thread can still be killed with another Ctrl+C.
namespace {
std::atomic<int> g_signal_quit{0};
static_assert(std::atomic<int>::is_always_lock_free,
              "the signal handler needs a lock-free flag");
void on_terminate_signal(int sig) {
  if (g_signal_quit.exchange(sig) != 0) {
    std::signal(sig, SIG_DFL);
    std::raise(sig);
  }
}
}  // namespace
// KONCPC_NO_DIALOGS=1: never raise a native modal (test harnesses set it).
namespace {
bool g_no_dialogs = false;
// The user's answer to an update's quit (koncpc_confirm_update_quit()).
// Main thread only.
struct UpdateQuitAnswer {
  bool asked;        // the dialog was shown and answered "Quit anyway"
  unsigned unsaved;  // koncpc_unsaved_mask() when the user answered
  std::chrono::steady_clock::time_point when;
};
std::optional<UpdateQuitAnswer> g_update_quit_answered;
}  // namespace
// Captured at the top of koncpc_main() so cleanExit() can tell whether it's
// running on the main (render) thread vs. an auxiliary thread (IPC / HTTP /
// telnet).  Only the main thread owns SDL teardown; anything else must push
// SDL_EVENT_QUIT and let the main loop handle the teardown.
namespace {
std::thread::id g_main_thread_id{};
}  // namespace
// Handle for the Z80 emulation thread (non-headless mode only). Stored so
// doCleanUp() can join it instead of letting it run past global destruction.
namespace {
std::thread g_z80_thread;
}  // namespace
// True when no thread is running a frame (i.e. safe to touch Z80 state from
// another thread). Starts true because no frame has run yet. The frame runner
// -- the GUI's Z80 thread, or the main thread under -H -- clears it for each
// frame through EmuFrameTurn (emu_frame.h: the handshake with the pausers).
std::atomic<bool> g_z80_idle{true};
namespace {
// True on the frame runner for the length of its turn (EmuFrameTurn). A pause
// lease the runner takes on itself -- an autotype ~KONCPC_RESET~ handled in the
// frame epilogue -- must not wait for its own frame to end.
thread_local bool t_frame_turn = false;
}  // namespace
// The Z80 thread wakes the render thread with this once a frame is published;
// nothing is signalled back.
FrameSignal g_frame_signal;

// High-resolution timing using host_perf_counter (nanosecond-class)
namespace {
uint64_t perfFreq;  // host_perf_frequency() — ticks per second

uint64_t perfTicksTargetFPS;  // next 1-second FPS sample point
}  // namespace
dword dwFPS, dwFrameCount;
namespace {
dword dwXScale, dwYScale;
}  // namespace

// Frame timing measurement (1-second reporting window).
// frameTimeAccum/z80TimeAccum/sleepTimeAccum are Z80-thread-only (no atomic
// needed). displayTimeAccum is written by the render thread and read+reset by
// the Z80 thread's FPS publisher — use atomic to avoid a data race.
namespace {
uint64_t frameTimeAccum = 0;

uint64_t frameTimeMin = UINT64_MAX;

uint64_t frameTimeMax = 0;

std::atomic<uint64_t> displayTimeAccum{0};

uint64_t sleepTimeAccum = 0;

uint64_t z80TimeAccum = 0;

uint32_t frameTimeSamples = 0;

uint64_t lastFrameStart =
    0;  // perf counter at EC_FRAME_COMPLETE (for frame-to-frame stats)

// set_osd_message() is called from any thread (a reset over the text IPC
// sets "Machine reset"); the render thread draws the text (beads-um90).
std::mutex osd_mutex;
dword osd_timing;
std::string osd_message;

std::string lastSavedSnapshot;

}  // namespace

extern byte* pbGPBuffer;
byte* pbGPBuffer = nullptr;
extern byte *membank_read[4], *membank_write[4], *memmap_ROM[256];
byte *membank_read[4], *membank_write[4], *memmap_ROM[256];
extern byte* pbRAM;
byte* pbRAM = nullptr;
// Bytes actually allocated behind pbRAM (0 while it is null). CPC.ram_size is
// the staged setting (`config set ram_size` changes it before any rebuild),
// so bounds checks on the host buffer use this instead.
// External linkage on purpose: test/ipc_server.cpp plants a buffer size.
// NOLINTNEXTLINE(misc-use-internal-linkage)
std::atomic<size_t> g_host_ram_bytes{0};
// True once emulator_init() has allocated the machine's memory, cleared by
// release_previous_machine(). The IPC/KCPC servers start listening before
// emulator_init() runs, so a reset (or a cart load, which resets) can arrive
// before the machine exists; emulator_reset() fails closed on this flag
// (beads-nzhe: the wipes below ran through a null pbRAM and SIGSEGV'd).
// External linkage on purpose: test/ram_expansion.cpp resets a planted buffer.
// NOLINTNEXTLINE(misc-use-internal-linkage)
std::atomic<bool> g_machine_memory_ready{false};
namespace {
byte* pbRAMbuffer = nullptr;

byte* pbROM = nullptr;
}  // namespace
extern byte* pbROMlo;
byte* pbROMlo = nullptr;
extern byte* pbROMhi;
byte* pbROMhi = nullptr;
extern byte* pbExpansionROM;
byte* pbExpansionROM = nullptr;
namespace {
byte* pbMF2ROMbackup = nullptr;

byte* pbMF2ROM = nullptr;
}  // namespace
extern std::vector<byte> pbTapeImage;
std::vector<byte> pbTapeImage;
// `keyboard_matrix` is the pending/authoritative key state: every writer (main
// thread SDL/virtual keys, IPC thread, Z80-thread autotype) mutates it.
// `keyboard_matrix_live` is the snapshot the CPC firmware actually scans; the
// Z80 thread copies pending->live once per frame, before z80_execute(), so the
// firmware never observes a partially-applied (multi-line) keypress.
// `g_kbd_matrix_mutex` makes each writer's key+shift+ctrl write sequence atomic
// with respect to that snapshot copy — without it, a scan could read a shifted
// key's digit line before its SHIFT line and decode the unshifted glyph
// (e.g. '1'->'&' on shifted-digit layouts).  See beads-2qg / beads-d1n.
std::atomic<byte> keyboard_matrix[16];
std::atomic<byte> keyboard_matrix_live[16];
std::mutex g_kbd_matrix_mutex;
std::atomic<uint64_t> g_kbd_publish_serial{0};

extern std::atomic<dword> dwFrameCountOverall;
std::atomic<dword> dwFrameCountOverall{0};

namespace {
t_MemBankConfig membank_config;
}  // namespace

// External linkage: the engine=1 bridge drains the printer Device's
// strobe-clocked bytes into this capture file (see koncepcja.h).
FILE* pfoPrinter;

#ifdef DEBUG
dword dwDebugFlag = 0;
FILE* pfoDebug = nullptr;
#endif

enum : std::uint8_t { MAX_FREQ_ENTRIES = 5 };
namespace {
dword freq_table[MAX_FREQ_ENTRIES] = {11025, 22050, 44100, 48000, 96000};
}  // namespace

#include "font.h"

void set_osd_message(const std::string& message, uint32_t for_milliseconds) {
  {
    std::scoped_lock const lock(osd_mutex);
    osd_timing = host_ticks_ms() + for_milliseconds;
    osd_message = " " + message;
  }
  // Unify feedback channels (beads-49l): in GUI mode also surface the message
  // as a toast, so the same action gives consistent feedback whether it was
  // triggered by a shortcut/menu (this OSD path) or a file dialog (which
  // toasts directly).  Headless keeps the OSD-only behavior.
  if (!g_headless) {
    ui_host().toast(UiToastLevel::Info, message);
  }
}

extern double colours_rgb[32][3];
double colours_rgb[32][3] = {
    {0.5, 0.5, 0.5}, {0.5, 0.5, 0.5}, {0.0, 1.0, 0.5}, {1.0, 1.0, 0.5},
    {0.0, 0.0, 0.5}, {1.0, 0.0, 0.5}, {0.0, 0.5, 0.5}, {1.0, 0.5, 0.5},
    {1.0, 0.0, 0.5}, {1.0, 1.0, 0.5}, {1.0, 1.0, 0.0}, {1.0, 1.0, 1.0},
    {1.0, 0.0, 0.0}, {1.0, 0.0, 1.0}, {1.0, 0.5, 0.0}, {1.0, 0.5, 1.0},
    {0.0, 0.0, 0.5}, {0.0, 1.0, 0.5}, {0.0, 1.0, 0.0}, {0.0, 1.0, 1.0},
    {0.0, 0.0, 0.0}, {0.0, 0.0, 1.0}, {0.0, 0.5, 0.0}, {0.0, 0.5, 1.0},
    {0.5, 0.0, 0.5}, {0.5, 1.0, 0.5}, {0.5, 1.0, 0.0}, {0.5, 1.0, 1.0},
    {0.5, 0.0, 0.0}, {0.5, 0.0, 1.0}, {0.5, 0.5, 0.0}, {0.5, 0.5, 1.0}};

// original RGB color to GREEN LUMA converted by Ulrich Doewich
// unknown formula.
namespace {
double colours_green_classic[32] = {
    0.5647, 0.5647, 0.7529, 0.9412, 0.1882, 0.3765, 0.4706, 0.6588,
    0.3765, 0.9412, 0.9098, 0.9725, 0.3451, 0.4078, 0.6275, 0.6902,
    0.1882, 0.7529, 0.7216, 0.7843, 0.1569, 0.2196, 0.4392, 0.5020,
    0.2824, 0.8471, 0.8157, 0.8784, 0.2510, 0.3137, 0.5333, 0.5961};
}  // namespace

// added by a proposal from libretro project,
// see https://github.com/ikari-pl/konCePCja/issues/135

namespace {
double colours_green_libretro[32] = {
    0.5755, 0.5755, 0.7534, 0.9718, 0.1792, 0.3976, 0.4663, 0.6847,
    0.3976, 0.9718, 0.9136, 1.0300, 0.3394, 0.4558, 0.6265, 0.7429,
    0.1792, 0.7534, 0.6952, 0.8116, 0.1210, 0.2374, 0.4081, 0.5245,
    0.2884, 0.8626, 0.8044, 0.9208, 0.2302, 0.3466, 0.5173, 0.6337};
}  // namespace

// interface to use the palette also from tests
double* video_get_green_palette(int mode) {
  if (!mode) return colours_green_classic;
  return colours_green_libretro;
}

double* video_get_rgb_color(int color) { return colours_rgb[color]; }

namespace {
HostColor colours[32];
}  // namespace

extern byte bit_values[8];
byte bit_values[8] = {0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80};

#include "rom_mods.h"

extern char chAppPath[_MAX_PATH + 1];
char chAppPath[_MAX_PATH + 1];
extern std::filesystem::path binPath;
std::filesystem::path binPath;  // Where the binary is
extern CapriceArgs args;        // test/configuration.cpp names a -c file here
CapriceArgs args;
std::string chROMFile[4] = {"cpc464.rom", "cpc664.rom", "cpc6128.rom",
                            "system.cpr"};

JoystickEmulation nextJoystickEmulation(JoystickEmulation current) {
  return static_cast<JoystickEmulation>(
      (static_cast<int>(current) + 1) %
      static_cast<int>(JoystickEmulation::Last));
}

std::string JoystickEmulationToString(JoystickEmulation value) {
  switch (value) {
    case JoystickEmulation::None:
      return "off";
    case JoystickEmulation::Keyboard:
      return "arrow keys move, Z = Fire 1, X = Fire 2";
    case JoystickEmulation::Mouse:
      return "mouse. " + koncpc_action_shortcut(KONCPC_JOY) +
             " releases the pointer";
    case JoystickEmulation::JoystickToKeys:
      return "the stick presses keys";
    case JoystickEmulation::Last:
      return "<invalid joystick emulation: last>";
  }
  return "<invalid joystick emulation>";
}

t_CPC::t_CPC() {
  driveA.drive = DRIVE::DSK_A;
  driveB.drive = DRIVE::DSK_B;
  tape.drive = DRIVE::TAPE;
  cartridge.drive = DRIVE::CARTRIDGE;
  snapshot.drive = DRIVE::SNAPSHOT;
}

t_CPC CPC;
// The Settings stick-to-keys capture (joy_key_capture.h).
JoyKeyCapture g_joy_key_capture;

// True once loadConfiguration() has populated CPC.  Gates every write-back
// of the real config, so a process that never read it leaves the user file
// alone.
bool g_config_loaded = false;

// The config-file values of the fields that later hold runtime state.
// Captured at load, written back on exit so a failed printer start or a live
// fullscreen toggle cannot rewrite the user's intent.
unsigned int g_cfg_intent_printer = 0;
unsigned int g_cfg_intent_scr_window = 1;
// The serial settings the user last meant to persist: the file's values, or
// the staged ones Options wrote on "save without restart". The live config
// can differ from both (a backend that failed to open, a session-scoped
// `serial config set` over IPC), and an incidental write-back — an MRU push
// on the next file open, or clean exit — must not promote that difference
// into the file, nor undo the deliberate save.
SerialConfig g_cfg_intent_serial;

namespace {
// Every value as loaded from the config file this session. saveConfiguration
// hands it to the Config as the baseline: a key still holding its loaded value
// is not written back, so the file keeps any edit made by hand while the
// emulator ran (see config::Config::setBaseline).
config::ConfigMap g_config_baseline;
// The folders this session worked out from the one it was started in, for path
// keys its configuration lacks. They are no settings: only a changed one is
// saved, so that the next start works them out again.
config::ConfigMap g_launch_folder_defaults;
// The file loadConfiguration() last read (main thread; the IPC thread gets
// its own published copy).
std::string g_config_file;
// Serializes every configuration write-back (MRU drain, Options Save, IPC
// `config save` drained on the main thread, autosave-on-exit): same global
// state (g_config_baseline, CPC.printer/...) and the same INI file. Recursive
// because koncpc_save_configuration_preserving_intent() calls
// koncpc_save_live_configuration().
std::recursive_mutex g_config_save_mutex;
}  // namespace

void koncpc_capture_config_intent() {
  g_cfg_intent_printer = CPC.printer;
  g_cfg_intent_scr_window = CPC.scr_window;
  // CPC.devices.serial holds what the save just wrote: the override when
  // Options staged one, otherwise the live config.
  g_cfg_intent_serial = CPC.devices.serial;
}

namespace {
// The configuration the package ships, saved to the profile path. Its
// relative paths hold there too: getConfigurationFilename() goes to the
// program's folder for both.
bool is_shipped_template(const std::string& path);
}  // namespace

bool koncpc_save_configuration_preserving_intent() {
  if (!g_config_loaded) return false;
  // Serialize against every other save path — see g_config_save_mutex.
  std::scoped_lock const save_lock(g_config_save_mutex);
  // printer / scr_window hold runtime state; write the captured intent so a
  // failed printer_start() or a live fullscreen toggle cannot poison the file.
  // Still required alongside Config::setBaseline(): that guard only skips a
  // key whose live value EQUALS the loaded one, and a toggled scr_window
  // differs. CPC itself is not touched: other threads read it meanwhile.
  ConfigIntent const intent{g_cfg_intent_printer, g_cfg_intent_scr_window};
  std::string const& cfg = koncpc_config_file();
  // The serial settings get the same treatment through the override: a
  // "save without restart" edit would otherwise be overwritten by the live
  // (still old) config the next time anything writes the file.
  bool const ok =
      koncpc_save_live_configuration(cfg, &g_cfg_intent_serial, &intent);
  if (!ok) {
    LOG_ERROR("Failed to save configuration to '"
              << koncpc_config_save_target(cfg) << "'");
  }
  return ok;
}

bool koncpc_autosave_configuration() {
  if (!g_config_loaded) return false;
  std::string const& cfg = koncpc_config_file();
  // Another instance may have created the profile since we started.
  // We have no baseline for it: an automatic save would replace its choices
  // with our defaults. An explicit Save still writes the current settings.
  if (cfg.empty() && args.cfgFilePath.empty()) {
    const auto target = koncpc_config_save_target(cfg);
    if (!target.empty() && access(target.c_str(), F_OK) == 0) {
      LOG_WARNING("Skipping automatic save: " << target
                                              << " appeared after startup");
      return false;
    }
  }
  if (args.cfgFilePath.empty() && koncpc_config_save_target(cfg) != cfg &&
      !is_shipped_template(cfg) &&
      !config_autosave_may_move(cfg, DESTDIR "/etc/koncepcja.cfg")) {
    static std::string told;  // main thread; every opened file comes here
    if (told != cfg) {
      told = cfg;
      LOG_WARNING("'" << cfg
                      << "' cannot be written, so changes are not saved on "
                         "their own; save in Settings to keep them in '"
                      << koncpc_config_save_target(cfg) << "'");
    }
    return false;
  }
  return koncpc_save_configuration_preserving_intent();
}
extern t_CRTC CRTC;
t_CRTC CRTC;
extern t_FDC FDC;
t_FDC FDC;
extern t_GateArray GateArray;
t_GateArray GateArray;
extern t_PSG PSG;
t_PSG PSG;

extern t_drive driveA;
t_drive driveA;
extern t_drive driveB;
t_drive driveB;

namespace {
enum ApplicationWindowState : std::uint8_t {
  Minimized,    // application window has been iconified
  Restored,     // application window has been restored
  GainedFocus,  // application window got input focus
  LostFocus     // application window lost input focus
};
}  // namespace

void ga_init_banking(t_MemBankConfig& membank_config, unsigned char RAM_bank) {
  // Eight 16K banks feed the decode: 0-3 are base RAM, 4-7 the selected
  // expansion bank (or a Silicon Disc bank when the index falls in its
  // range).
  byte* expansion =
      g_silicon_disc.owns_bank(RAM_bank)
          ? g_silicon_disc.bank_ptr(RAM_bank - SILICON_DISC_FIRST_BANK)
          : pbRAM + ((RAM_bank + 1) * 65536);
  byte* banks[8];
  for (int i = 0; i < 4; ++i) {
    banks[i] = pbRAM + (i * 16384);
    banks[4 + i] = expansion + (i * 16384);
  }

  // Gate-array RAM configurations 0-7: which bank appears in each 16K slot
  // (the classic PAL decode table from the 6128 service manual).
  static constexpr int kBankLayout[8][4] = {
      {0, 1, 2, 3}, {0, 1, 2, 7}, {4, 5, 6, 7}, {0, 3, 2, 7},
      {0, 4, 2, 3}, {0, 5, 2, 3}, {0, 6, 2, 3}, {0, 7, 2, 3},
  };
  for (int config = 0; config < 8; ++config) {
    for (int slot = 0; slot < 4; ++slot) {
      membank_config[config][slot] = banks[kBankLayout[config][slot]];
    }
  }
}

void ga_memory_manager() {
  dword mem_bank;
  // The RAM this machine was built with. CPC.ram_size may already hold the
  // size of the next one.
  auto const built_kb = static_cast<dword>(cpc_host_ram_bytes() / 1024);
  if (built_kb <= 64) {        // 64KB of RAM?
    mem_bank = 0;              // no expansion memory
    GateArray.RAM_config = 0;  // the only valid configuration is 0
  } else if (built_kb > 576) {
    // Yarek 4MB expansion: 6-bit bank number from data bits 5-3 (low) and
    // inverted port address bits 5-3 (high), stored in GateArray.RAM_ext
    mem_bank = (static_cast<dword>(GateArray.RAM_ext) << 3) |
               ((GateArray.RAM_config >> 3) & 7);
    if (((mem_bank + 2) * 64) >
        built_kb) {  // selection is beyond available memory?
      mem_bank = 0;  // force default mapping
    }
  } else {
    mem_bank =
        (GateArray.RAM_config >> 3) & 7;  // extract expansion memory bank
    if (!g_silicon_disc.owns_bank(mem_bank) &&
        ((mem_bank + 2) * 64) >
            built_kb) {  // selection is beyond available memory?
      mem_bank = 0;      // force default mapping
    }
  }
  if (mem_bank !=
      GateArray.RAM_bank) {  // requested bank is different from the active one?
    GateArray.RAM_bank = mem_bank;
    ga_init_banking(membank_config, GateArray.RAM_bank);
  }
  for (int n = 0; n < 4; n++) {  // remap active memory banks
    memory_set_read_bank(n, membank_config[GateArray.RAM_config & 7][n]);
    memory_set_write_bank(n, membank_config[GateArray.RAM_config & 7][n]);
  }
  if (!(GateArray.ROM_config & 0x04)) {  // lower ROM is enabled?
    memory_set_read_bank(GateArray.lower_ROM_bank,
                         pbROMlo);  // 'page in' lower ROM
  }
  if (CPC.model > 2 && GateArray.registerPageOn) {
    memory_set_read_bank(1, pbRegisterPage);
    memory_set_write_bank(1, pbRegisterPage);
  }
  if (!(GateArray.ROM_config & 0x08)) {       // upper/expansion ROM is enabled?
    memory_set_read_bank(3, pbExpansionROM);  // 'page in' upper/expansion ROM
  }
}

void memory_set_read_bank(int slot, byte* ptr) { membank_read[slot] = ptr; }

void memory_set_write_bank(int slot, byte* ptr) { membank_write[slot] = ptr; }

// OSD text renderer: draws `pchStr` at pbAddr in the back surface with the
// built-in 8x8 font (font.h). Each glyph pixel is doubled vertically
// (scr_bps offsets the second half-line) and casts a one-pixel black drop
// shadow right and below; bolColour selects white or black text. One
// depth-generic implementation — the pixel width in bytes derives from
// CPC.scr_bpp (RGBA32 and RGB565 are the live plugin formats), replacing
// four hand-unrolled copies whose 8-bit variant clobbered its own second
// scanline.
#ifdef KONCPC_SDL  // the OSD text; only the GUI draws it
namespace {
void print(byte* pbAddr, const char* pchStr, bool bolColour) {
  const unsigned int px = (CPC.scr_bpp + 7) / 8;  // bytes per pixel
  if (px == 0 || px > 4) return;                  // no surface / unknown depth

  // White truncates to all-ones at every depth; 8-bit palettized surfaces
  // ask SDL for the palette entry instead.
  uint32_t colour = bolColour ? 0xffffffffu : 0u;
  if (CPC.scr_bpp == 8) {
    colour = bolColour ? host_surface_map_rgb(back_surface, 255, 255, 255)
                       : host_surface_map_rgb(back_surface, 0, 0, 0);
  }

  // Little-endian partial store: paints one pixel of any byte width.
  const auto put = [px](byte* p, uint32_t v) {
    for (unsigned int i = 0; i < px; i++)
      p[i] = static_cast<byte>(v >> (8 * i));
  };

  const size_t len = strlen(pchStr);
  for (size_t n = 0; n < len; n++) {
    int idx = static_cast<unsigned char>(pchStr[n]);
    if (idx < FNT_MIN_CHAR || idx >= FNT_MAX_CHAR) idx = FNT_BAD_CHAR;
    idx -= FNT_MIN_CHAR;  // zero-base into the font strip
    byte* line = pbAddr;
    for (int row = 0; row < FNT_CHAR_HEIGHT; row++) {
      byte* pixel = line;
      byte bits = bFont[idx];  // one glyph scanline, MSB first
      for (int col = 0; col < FNT_CHAR_WIDTH; col++) {
        if (bits & 0x80) {
          put(pixel, colour);                      // glyph pixel
          put(pixel + CPC.scr_bps, colour);        // doubled half-line
          put(pixel + px, 0);                      // shadow right
          put(pixel + CPC.scr_bps + px, 0);        //  ... doubled
          put(pixel + CPC.scr_line_offs, 0);       // shadow below
          put(pixel + CPC.scr_line_offs + px, 0);  // shadow below-right
        }
        pixel += px;
        bits <<= 1;
      }
      line += CPC.scr_line_offs;  // next surface line
      idx += FNT_CHARS;           // next row in the font strip
    }
    pbAddr += FNT_CHAR_WIDTH * px;  // next character cell
  }
}
}  // namespace
#endif

namespace {

// RAII stdio handle for the ROM loaders below.
struct FileCloser {
  void operator()(std::FILE* f) const { std::fclose(f); }
};
using FilePtr = std::unique_ptr<std::FILE, FileCloser>;

FilePtr open_file(const std::string& path, const char* mode) {
  return FilePtr(std::fopen(path.c_str(), mode));
}

}  // namespace

bool rom_patch_keyboard(byte* rom, size_t rom_size, unsigned int model,
                        unsigned int keyboard) {
  if (keyboard == 0) return true;  // English firmware ships as-is
  constexpr size_t kCharset = 0x3800;
  if (keyboard > MAX_ROM_MODS) return false;
  // The 464 keeps its keyboard table elsewhere than the later models.
  size_t const table = model == 0 ? 0x1d69 : 0x1eef;
  if (rom_size < kCharset + sizeof(cpc_charset[0])) return false;
  // Every table, English ones included, begins with the cursor and function
  // keys. A ROM without them there is another firmware: it stays as it is.
  constexpr size_t kSameInAll = 16;
  if (memcmp(rom + table, cpc_keytrans[0], kSameInAll) != 0) return false;
  memcpy(rom + table, cpc_keytrans[keyboard - 1], sizeof(cpc_keytrans[0]));
  memcpy(rom + kCharset, cpc_charset[keyboard - 1], sizeof(cpc_charset[0]));
  return true;
}

// Load the system ROM and apply the configured keyboard-layout firmware
// patch. Models 0-2 read a plain 32K OS+BASIC image from rom_path; the Plus
// boots from cartridge bank 0 (already extracted by cartridge_load()). For a
// non-English layout the firmware's keyboard-translation table and character
// set are patched in place — on a Plus only when the system cartridge is
// mounted, never a game cartridge.
namespace {
int emulator_patch_ROM() {
  if (CPC.model <= 2) {
    const std::string rom_file = CPC.rom_path + "/" + chROMFile[CPC.model];
    FilePtr const f = open_file(rom_file, "rb");
    if (!f) {
      LOG_ERROR("Couldn't open ROM file '" << rom_file << "'");
      return ERR_CPC_ROM_MISSING;
    }
    if (fread(pbROM, 2 * 16384, 1, f.get()) != 1) {
      LOG_ERROR("Couldn't read ROM file '" << rom_file << "'");
      return ERR_NOT_A_CPC_ROM;
    }
    pbROMlo = pbROM;
  } else if (pbCartridgePages[0] != nullptr) {
    pbROMlo = pbCartridgePages[0];
  }

  // A game cartridge is not the firmware.
  if (CPC.model > 2 &&
      CPC.cartridge.file != CPC.rom_path + "/" + chROMFile[3]) {
    return 0;
  }
  if (!rom_patch_keyboard(pbROMlo, 0x4000, CPC.model, CPC.keyboard)) {
    LOG_ERROR(
        "The system ROM holds no keyboard table to change, so the "
        "keyboard language stays the ROM's own");
  }
  return 0;
}
}  // namespace

// system.ram_fill (ram_fill.h), parsed by loadConfiguration().
namespace {
RamFill g_ram_fill;
// What RAM held at &BD16..&BD18 right after the power-on fill: a fill of &C3 or
// &CF looks like a jumpblock entry before the firmware has built one.
constexpr size_t kJumpblockProbe = 3;
constexpr word kMcStartProgram =
    0xBD16;  // firmware jumpblock: MC START PROGRAM
byte g_jumpblock_at_power_on[kJumpblockProbe] = {};
// The frame runner owns the probe. The GUI only consumes its result.
enum class InjectionState : uint8_t { Off, Waiting, Ready };
std::atomic<InjectionState> g_injection{InjectionState::Off};
unsigned int g_injection_frames = 0;  // frame runner or reset under its lease
}  // namespace

void emulator_reset(const CpcRunCause& cause) {
  // Reset mutates the entire board. Under engine=1 the Z80 runs on its own
  // thread, so board_reset() must not race a concurrent run_frame() — a torn
  // reset can leave the machine unable to complete a frame, and the Fast tier
  // then free-runs the char clock (observed: tens of GB of audio, PC frozen at
  // 0x0000, the emulator wedged). Most reset callers on the render thread (the
  // Machine-menu button, F5, drag-drop cartridge load) reach here without
  // going idle; the IPC path already does. Go idle here so every path is safe,
  // and restore the caller's pause state: a paused caller (menu/IPC) stays
  // paused and resumes itself; a running caller (F5) keeps running. Cheap and
  // idempotent — in headless/single-threaded mode g_z80_idle is always
  // true, and at init (before the Z80 thread exists) it is too.
  //
  // Hold a pause lease for the whole destructive section so a concurrent
  // IPC/UI Run cannot restart the Z80 while we wipe board state.
  CpcPauseLease lease;
  if (!lease.idle()) {
    // Fail closed: never wipe board state under a frame still running.
    lease.restore_run_state();
    set_osd_message("Reset skipped: Z80 thread is not responding", 3000);
    return;
  }
  if (!g_machine_memory_ready.load(std::memory_order_acquire)) {
    // The IPC/KCPC servers listen before emulator_init() builds the machine, so
    // a reset can land before there is anything to reset (beads-nzhe). The
    // boot reset at the end of emulator_init() does the real one; skip here
    // rather than wipe state through null pbRAM/pbROM.
    lease.restore_run_state();
    set_osd_message("Reset skipped: machine not initialized yet", 3000);
    return;
  }
  session_end_playback();
  // A reset invalidates the previous firmware's readiness.
  g_injection_frames = 0;
  auto ready = InjectionState::Ready;
  g_injection.compare_exchange_strong(ready, InjectionState::Waiting);
  subcycle_bridge_reset();  // no-op unless the sub-cycle engine is active
  g_telnet.clear_output();  // drop pre-reset console output (beads-dr4)
  if (CPC.model > 2) {
    if (pbCartridgePages[0] != nullptr) {
      pbROMlo = pbCartridgePages[0];
    }
  }

  video_set_palette();

  // CPC
  CPC.cycle_count = CYCLE_COUNT_INIT;
  kbd_matrix_release_all(keyboard_matrix);
  for (auto& row : keyboard_matrix_live)
    row.store(0xff, std::memory_order_relaxed);  // and its per-frame snapshot
  CPC.tape_motor = 0;
  CPC.tape_play_button = 0;
  CPC.printer_port = 0xff;

  // Chip views: value-reset to power-on state (the Devices themselves reset
  // with the machine; these are the host-side mirrors the tools read).
  CRTC.crtc_type = crtc_type_to_fit(CPC.crtc_type, CPC.model);

  GateArray = {};
  GateArray.scr_mode = GateArray.requested_scr_mode = 1;  // mode 1 at power-on
  ga_init_banking(membank_config, GateArray.RAM_bank);

  PSG.control = 0;

  // Peripheral expansions
  amx_mouse_reset();
  symbiface_reset();
  m4board_reset();

  FDC = {};
  FDC.phase = CMD_PHASE;
  FDC.flags = STATUSDRVA_flag | STATUSDRVB_flag;

  // memory
  // All of the host RAM buffer, by its own size: a reset does not reallocate
  // it, so a staged CPC.ram_size does not describe it.
  memset(pbRAM, 0, cpc_host_ram_bytes());
  if (pbMF2ROM) {
    memset(pbMF2ROM + 8192, 0, 8192);  // clear the MF2's RAM area
  }
  for (int n = 0; n < 4;
       n++) {  // initialize active read/write bank configuration
    memory_set_read_bank(n, membank_config[0][n]);
    memory_set_write_bank(n, membank_config[0][n]);
  }
  memory_set_read_bank(0, pbROMlo);  // 'page in' lower ROM
  memory_set_read_bank(3, pbROMhi);  // 'page in' upper ROM

  // Multiface 2
  if (pbMF2ROM && pbMF2ROMbackup) {
    memcpy(pbMF2ROM, pbMF2ROMbackup,
           8192);  // copy the MF2 ROM to its proper place
  }

  // The first reset happens during emulator_init() (boot), where an OSD
  // message would be wrong / premature. Suppress feedback on that very first
  // call; every subsequent (user-initiated) reset shows confirmation.
  static bool first_reset = true;
  if (first_reset) {
    first_reset = false;
  } else {
    set_osd_message("Machine reset");
  }

  // Before the lease lets go: a client hears of the reset first and of the
  // run state it left behind second.
  cpc_announce_reset(cause);
  lease.restore_run_state();  // a running caller keeps running post-reset
}

namespace {
// init() rebuilds the host-key map from CPC.kbd_layout alone; the joystick
// emulation keys are layered on top afterwards. Startup and a live layout
// change must do exactly the same two steps — and publish the result for the
// IPC thread, which never reads CPC.kbd_layout itself.
void reload_input_mapper() {
  CPC.InputMapper->init();
  CPC.InputMapper->set_joystick_emulation();
  ipc_publish_host_keymap(CPC.kbd_layout, CPC.resources_path);
}
}  // namespace

// Main thread only: the key-event handler that reads these maps runs there too.
void koncpc_reload_host_keymap() {
  if (CPC.InputMapper == nullptr) return;
  // A host key held across the switch was pressed through the old map and
  // would be released through the new one — a different CPC key, leaving the
  // original matrix bit stuck down.  Release everything first; the user gets
  // one keyup they did not type, not a key that never comes up.
  kbd_matrix_release_all(keyboard_matrix);
  for (auto& row : keyboard_matrix_live)
    row.store(0xFF, std::memory_order_relaxed);
  reload_input_mapper();
}

namespace {
int input_init() {
  reload_input_mapper();
#ifdef KONCPC_SDL
  SDL_SetWindowRelativeMouseMode(
      mainSDLWindow, CPC.joystick_emulation == JoystickEmulation::Mouse);
#endif
  return 0;
}
}  // namespace

// Read one expansion-ROM image: a CPC ROM of up to 16K, optionally prefixed by
// a 128-byte AMSDOS header.
std::unique_ptr<byte[]> read_expansion_rom(const std::string& path,
                                           RomImageError& why) {
  why = RomImageError::None;
  FilePtr const f = open_file(path, "rb");
  if (!f) {
    why = RomImageError::Missing;
    return nullptr;
  }

  auto rom = std::make_unique<byte[]>(16384);  // value-initialized (zeroed)
  if (fread(rom.get(), 128, 1, f.get()) != 1) {
    why = RomImageError::TooShort;
    return nullptr;
  }

  // Graduate Software accessory ROMs use a non-standard format: a '$'-
  // terminated string in the first 0x43 bytes plus a RET (0xc9) at 0x38.
  // https://www.cpcwiki.eu/index.php/Graduate_Software#Structure_of_a_utility_ROM
  bool graduate = rom[0x38] == 0xc9;
  if (graduate) {
    graduate = false;
    for (int n = 0; n < 0x43; n++) graduate = graduate || rom[n] == 0x24;
  }

  // AMSDOS header detection: 16-bit checksum of bytes 0x00-0x42 stored
  // big-endian at 0x43/0x44. When present, drop the header and reload the
  // first 128 bytes of the ROM body over it.
  word checksum = 0;
  for (int n = 0; n < 0x43; n++) checksum += rom[n];
  const bool has_amsdos_header = checksum == ((rom[0x43] << 8) + rom[0x44]);
  if (has_amsdos_header && fread(rom.get(), 128, 1, f.get()) != 1) {
    why = RomImageError::TooShort;
    return nullptr;
  }

  const long total_size = file_size(fileno(f.get()));
  const long header_bytes = has_amsdos_header ? 128 : 0;
  if (total_size > 16384 + header_bytes) {
    why = RomImageError::TooBig;
    return nullptr;
  }

  // ROM type byte: 0 = foreground, 1 = background, 2 = extension — or 'G'
  // for a Graduate accessory ROM.
  const bool valid_cpc_rom = !(rom[0] & 0xfc);
  if (!valid_cpc_rom && (rom[0] != 0x47 || !graduate)) {
    why = RomImageError::NotARom;
    return nullptr;
  }

  // 128 body bytes are already in the buffer; header_bytes more were
  // consumed from the file when the AMSDOS header was dropped.
  const long remaining = total_size - 128 - header_bytes;
  if (remaining > 0 && fread(rom.get() + 128, remaining, 1, f.get()) != 1) {
    why = RomImageError::ReadError;
    return nullptr;
  }
  return rom;
}

void fit_expansion_rom(int slot, std::unique_ptr<byte[]> image) {
  // Swap the new image in, repoint everything that was reading the old one,
  // and only then free it. Freeing first would leave a window — however
  // short — in which the board and the host's paging both point at released
  // memory, and this runs while the machine is live: the ROMs dialog fits a
  // ROM without a reset.
  byte* const previous = memmap_ROM[slot];
  memmap_ROM[slot] = image.release();

  // At boot the board is not up yet and this is a no-op —
  // subcycle_bridge_start() fits every configured slot on the way up.
  subcycle_bridge_attach_rom_slot(slot, memmap_ROM[slot]);

  // The host's own paging caches the selected upper ROM, so replacing the ROM
  // that is currently selected has to move that pointer too.
  if (GateArray.upper_ROM == static_cast<unsigned char>(slot)) {
    pbExpansionROM = memmap_ROM[slot];
    if (!(GateArray.ROM_config & 0x08)) {
      memory_set_read_bank(3, pbExpansionROM);
    }
  }

  // Deferred, not deleted here: lock-free readers may still hold this pointer
  // (it is freed at the next machine build / shutdown).
  cpc_defer_free(previous);
}

void unload_expansion_rom(int slot) {
  // Repoint the bank at BASIC first: a lock-free memory reader must never see
  // membank_read[3] dangling (beads-nzhe).
  if (GateArray.upper_ROM == static_cast<unsigned char>(slot)) {
    pbExpansionROM = pbROMhi;
    if (!(GateArray.ROM_config & 0x08)) {
      memory_set_read_bank(3, pbExpansionROM);
    }
  }
  // Then the board must stop reading the image, and only then is it released.
  subcycle_bridge_attach_rom_slot(slot, nullptr);
  // Deferred: a lock-free reader may still hold this pointer.
  cpc_defer_free(memmap_ROM[slot]);
  memmap_ROM[slot] = nullptr;
  CPC.rom_file[slot] = "";
}

// Load an expansion ROM into memmap_ROM[slot] and fit it in the CPC.
//
// Mirrors the classic slot semantics: a missing file or a non-CPC image is a
// SOFT failure — the slot is cleared with a message and boot continues; a
// file that identifies as a ROM but cannot be read in full (truncated,
// oversized, I/O error) is a HARD failure that aborts emulator_init.
// Returns 0 on success or soft failure, an ERR_* code on hard failure.
int load_expansion_rom_slot(int slot, const std::string& rom_file) {
  // `rom_file` is a bare name in CPC.rom_path (the [rom] slotNN config form)
  // or a full path, which is what the ROMs dialog hands in.
  const std::string path = std::filesystem::path(rom_file).is_absolute()
                               ? rom_file
                               : CPC.rom_path + "/" + rom_file;
  RomImageError why = RomImageError::None;
  auto image = read_expansion_rom(path, why);
  switch (why) {
    case RomImageError::None:
      break;
    case RomImageError::Missing:
      fprintf(stderr, "ERROR: The %s file is missing - clearing ROM slot %d.\n",
              rom_file.c_str(), slot);
      CPC.rom_file[slot] = "";
      return 0;
    case RomImageError::NotARom:
      fprintf(stderr,
              "ERROR: %s is not a CPC ROM file - clearing ROM slot %d.\n",
              rom_file.c_str(), slot);
      CPC.rom_file[slot] = "";
      return 0;
    case RomImageError::TooShort:
      LOG_ERROR("Invalid ROM '" << path
                                << "': too short to hold a ROM. Not a CPC "
                                   "ROM?");
      return ERR_NOT_A_CPC_ROM;
    case RomImageError::TooBig:
      LOG_ERROR("Invalid ROM '"
                << path
                << "': total ROM size is greater than 16kB. Not a CPC ROM?");
      return ERR_NOT_A_CPC_ROM;
    case RomImageError::ReadError:
      LOG_ERROR("Internal error: couldn't read the expected ROM size from "
                << path);
      return ERR_NOT_A_CPC_ROM;
  }
  fit_expansion_rom(slot, std::move(image));
  return 0;
}

namespace {

// Load the Multiface II ROM: 8K firmware image kept twice — a pristine
// backup (pbMF2ROMbackup, restored on every reset) and the live 8K ROM + 8K
// RAM window (pbMF2ROM). A bad image disables MF2 support for the session.
void load_mf2_rom() {
  if (pbMF2ROM != nullptr) return;  // already resident
  const std::string path = CPC.rom_path + "/" + CPC.rom_mf2;
  auto backup = std::make_unique<byte[]>(8192);
  bool ok = false;
  if (FilePtr const f = open_file(path, "rb")) {
    ok = fread(backup.get(), 8192, 1, f.get()) == 1 &&
         memcmp(backup.get() + 0x0d32, "MULTIFACE 2", 11) == 0;
    if (!ok) {
      fprintf(stderr,
              "ERROR: The file selected as the MF2 ROM is either corrupt "
              "or invalid.\n");
    }
  } else {
    fprintf(stderr,
            "ERROR: The file selected as the MF2 ROM (%s) couldn't be "
            "opened.\n",
            path.c_str());
  }
  if (ok) {
    pbMF2ROMbackup = backup.release();
    pbMF2ROM = new byte[16384]();  // 8K ROM window + 8K RAM, zeroed
  } else {
    CPC.rom_mf2 = "";
    CPC.mf2 = 0;  // disable MF2 support
  }
}

}  // namespace

// True once a machine exists, so the first init does not try to free one.
static bool s_machine_built = false;
// pbRegisterPage starts life pointing at a STATIC buffer (hw_views.cpp), which
// must never be deleted. Only a page this function allocated may be freed.
static bool s_register_page_owned = false;

namespace {
// Buffers detached in the previous release_previous_machine() call, freed
// here one full build later. Lock-free IPC readers (mem read/disasm, no lease)
// can load a bank pointer just before the table is nulled and dereference it
// after the free; deferring the delete[] keeps that stale pointer valid for a
// whole rebuild cycle instead of nanoseconds (beads-nzhe residual UAF, review
// r4). The rom load/unload handlers route their frees through here too.
std::vector<byte*> s_deferred_free;
}  // namespace

// Queue a buffer for deferred release (freed at the next machine build, or at
// shutdown once the servers are stopped). For replacing live machine memory
// that lock-free readers may still point at. Bounded: past the cap the oldest
// entries are dropped — a reader can hold a stale pointer for nanoseconds
// (load-then-deref), not across thousands of replacements, so the slack the
// graveyard buys is unaffected (beads-nzhe review r5: unbounded growth).
void cpc_defer_free(byte* ptr) {
  if (ptr == nullptr) return;
  constexpr size_t kDeferredFreeCap = 4096;
  constexpr size_t kDeferredFreeEvict = kDeferredFreeCap / 2;
  if (s_deferred_free.size() >= kDeferredFreeCap) {
    for (size_t i = 0; i < kDeferredFreeEvict; i++) delete[] s_deferred_free[i];
    s_deferred_free.erase(s_deferred_free.begin(),
                          s_deferred_free.begin() +
                              static_cast<std::ptrdiff_t>(kDeferredFreeEvict));
  }
  s_deferred_free.push_back(ptr);
}

// Release what the previous machine owned. emulator_init() used to allocate
// straight over the top, leaking the RAM, ROM and scratch buffers and orphaning
// every expansion-ROM image on each rebuild.
//
// Order matters: the board keeps RAW pointers to the expansion ROMs
// (mem_attach_rom stores, it does not copy), so each slot is detached from the
// board before its image is released. The caller has already idled the Z80
// thread; this only keeps the board from holding a released pointer afterwards.
static void release_previous_machine() {
  // Free what the PREVIOUS build deferred: a full rebuild cycle has passed
  // since those pointers were detached, so no reader can still hold one.
  for (byte const* const p : s_deferred_free) delete[] p;
  s_deferred_free.clear();

  // Clear the ready flag and null the bank tables BEFORE anything they point
  // at is released: lock-free IPC readers (mem read/write, disasm, ...) go
  // through z80_view's host-bank fallback, which guards on a null bank — with
  // dangling non-null banks they would read freed memory during a rebuild
  // (beads-nzhe UAF, same crash class). This runs on every build, including
  // the first: a pre-init `rom load` can have planted memmap_ROM entries and
  // pointed a bank at one (GateArray is zero-initialized pre-init, so slot 0
  // counts as the active upper ROM).
  g_machine_memory_ready.store(false, std::memory_order_release);
  for (int n = 0; n < 4; n++) {
    membank_read[n] = nullptr;
    membank_write[n] = nullptr;
  }
  pbRAM = nullptr;
  g_host_ram_bytes.store(0, std::memory_order_release);  // after pbRAM
  pbROMlo = pbROMhi = pbExpansionROM = nullptr;
  // Every memmap_ROM entry is a heap image of its own (load_expansion_rom_slot,
  // IPC `rom load`, the M4/SI loaders); the system ROMs live in pbROM and are
  // never stored here, so each slot is ours to release.
  for (int slot = 0; slot < MAX_ROM_SLOTS; slot++) {
    if (memmap_ROM[slot] == nullptr) continue;
    subcycle_bridge_attach_rom_slot(slot, nullptr);
    cpc_defer_free(memmap_ROM[slot]);
    memmap_ROM[slot] = nullptr;
  }
  if (!s_machine_built) return;

  cpc_defer_free(pbGPBuffer);
  pbGPBuffer = nullptr;
  cpc_defer_free(pbRAMbuffer);
  pbRAMbuffer = nullptr;
  cpc_defer_free(pbROM);
  pbROM = nullptr;
  if (s_register_page_owned) {
    cpc_defer_free(pbRegisterPage);
    pbRegisterPage = nullptr;
    s_register_page_owned = false;
  }
  // pbMF2ROM/pbMF2ROMbackup are deliberately kept: load_mf2_rom() treats an
  // already-resident image as done, and re-reading it every rebuild would be
  // churn for no gain.
}

int emulator_init() {
  if (input_init()) {
    fprintf(stderr, "input_init() failed. Aborting.\n");
    _exit(-1);
  }

  // Cartridge must be loaded before init as ROM needs to be present.
  cartridge_load();

  // Host-side memory: all value-initialized (zeroed).
  release_previous_machine();

  pbGPBuffer = new byte[128 * 1024]();  // general-purpose scratch buffer
  // One guard byte sits before pbRAM: prerender_normal*_plus may read it.
  size_t const ram_bytes = CPC.ram_size * size_t{1024};
  pbRAMbuffer = new byte[ram_bytes + 1]();
  // The size before the pointer (and the pointer cleared before the size on
  // release): a lock-free reader loads the size first, so it never pairs a
  // buffer with a bound larger than that buffer.
  g_host_ram_bytes.store(ram_bytes, std::memory_order_release);
  pbRAM = pbRAMbuffer + 1;
  pbROM = new byte[32 * 1024]();  // system ROM: OS + BASIC
  pbRegisterPage = new byte[16 * 1024]();
  s_register_page_owned = true;
  pbROMlo = pbROM;
  pbROMhi = pbExpansionROM = pbROM + 16384;
  // memmap_ROM is already clear here: release_previous_machine() freed any
  // images planted by a pre-init `rom load` and nulled the bank tables.
  ga_init_banking(membank_config,
                  GateArray.RAM_bank);  // init the CPC memory banking map
  if (int const err = emulator_patch_ROM()) {
    LOG_ERROR("Failed patching the ROM");
    return err;
  }

  for (int slot = 0; slot < MAX_ROM_SLOTS; slot++) {
    if (CPC.rom_file[slot].empty()) continue;
    std::string rom_file = CPC.rom_file[slot];
    if (rom_file == "DEFAULT") {
      // On 464, there's no AMSDOS by default.
      // We still allow users to override this if they want.
      // More details: https://github.com/ikari-pl/konCePCja/issues/227
      if (CPC.model == 0) continue;
      rom_file = "amsdos.rom";
    }
    if (int const err = load_expansion_rom_slot(slot, rom_file)) return err;
  }
  if (CPC.mf2) load_mf2_rom();  // Multiface 2 enabled?

  // Auto-load M4 Board ROM if enabled and slot is free
  m4board_load_rom(memmap_ROM, CPC.rom_path, CPC.resources_path);

  // Auto-load Serial Interface ROM if enabled and slot is free
  if (g_serial_interface.get_config().enabled) {
    g_si_rom.load(memmap_ROM, CPC.rom_path);
  }

  // Publish the machine as ready only once it is fully built: the caller
  // holds a pause lease across the first init while the IPC server is
  // already listening, so a reset arriving before this point is still refused
  // (beads-nzhe).
  g_machine_memory_ready.store(true, std::memory_order_release);
  emulator_reset();
  // RAM at power-on: system.ram_fill (ram_fill.h). Real hardware powers up with
  // arbitrary contents; a program that reads RAM it never wrote shows up under
  // a non-zero fill. Only here, at power-on and machine rebuild: a reset keeps
  // RAM, as on hardware. subcycle_bridge_start() (the caller's next step)
  // copies this image into the machine's own RAM, which the CPU runs on.
  ram_fill_apply(g_ram_fill, pbRAM, cpc_host_ram_bytes());
  std::memcpy(g_jumpblock_at_power_on, &pbRAM[kMcStartProgram],
              kJumpblockProbe);
  CPC.paused = false;
  // The cartridge was reloaded above, which freed the image the board was
  // attached to. Point it at the new one — the board holds it raw, and nothing
  // else re-attaches it outside subcycle_bridge_start().
  subcycle_bridge_attach_cartridge();
  s_machine_built = true;

  return 0;
}

void emulator_shutdown() {
  // Unpublish before freeing: doCleanUp stops the IPC/telnet/M4-HTTP servers
  // before this runs, so no command can land in between; the unpublish here
  // is defense-in-depth for any other caller (beads-nzhe invariant).
  g_machine_memory_ready.store(false, std::memory_order_release);
  for (int n = 0; n < 4; n++) {
    membank_read[n] = nullptr;
    membank_write[n] = nullptr;
  }
  pbRAM = nullptr;
  g_host_ram_bytes.store(0, std::memory_order_release);
  pbROMlo = pbROMhi = pbExpansionROM = nullptr;
  delete[] pbMF2ROMbackup;
  delete[] pbMF2ROM;
  pbMF2ROM = nullptr;
  pbMF2ROMbackup = nullptr;
  g_si_rom.unload(
      memmap_ROM);  // free auto-loaded SI ROM before general cleanup
  m4board_unload_rom(
      memmap_ROM);  // free auto-loaded M4 ROM before general cleanup
  // Every remaining slot is a heap image of its own (see
  // release_previous_machine), slots 0/1 included.
  for (int slot = 0; slot < MAX_ROM_SLOTS; slot++) {
    if (memmap_ROM[slot] == nullptr) continue;
    delete[] memmap_ROM[slot];
    memmap_ROM[slot] = nullptr;
  }
  // The servers are stopped before this runs (doCleanUp), so no reader can
  // still hold a deferred pointer: free the graveyard and everything live.
  for (byte const* const p : s_deferred_free) delete[] p;
  s_deferred_free.clear();

  delete[] pbROM;
  pbROM = nullptr;
  delete[] pbRAMbuffer;
  pbRAMbuffer = nullptr;
  delete[] pbGPBuffer;
  pbGPBuffer = nullptr;
}

namespace {
std::atomic<CpcMachineRebuiltHook> g_machine_rebuilt_hook{nullptr};

std::mutex s_machine_build_mutex;
MachineBuild s_machine_build;

// The board for the memory emulator_init() has set up.
bool start_board() {
  // Read first: a value staged meanwhile then counts as not built.
  size_t const ram_bytes = cpc_host_ram_bytes();
  MachineBuild const build{CPC.model,
                           static_cast<unsigned int>(ram_bytes / 1024),
                           CPC.keyboard, g_m4board.enabled};
  if (!subcycle_bridge_start(pbRAM, ram_bytes)) return false;
  ipc_publish_debug_context();
  cpc_note_machine_build(build);
  return true;
}
}  // namespace

MachineBuild cpc_machine_build() {
  std::scoped_lock const lock(s_machine_build_mutex);
  return s_machine_build;
}

void cpc_note_machine_build(const MachineBuild& build) {
  std::scoped_lock const lock(s_machine_build_mutex);
  s_machine_build = build;
}

void cpc_set_machine_rebuilt_hook(CpcMachineRebuiltHook hook) {
  g_machine_rebuilt_hook.store(hook, std::memory_order_release);
}

int koncpc_rebuild_machine() {
  // Quiesce first. cpc_pause() only raises a flag; the Z80 thread may still be
  // inside a frame until it observes it, and emulator_init() frees memory that
  // frame is reading (the cartridge image, the expansion ROMs) and wipes the
  // I/O dispatch table underneath it. Hold a pause lease so concurrent Resume
  // cannot restart execution while we tear down and rebuild.
  CpcPauseLease lease;
  if (!lease.idle()) {
    // Fail closed: emulator_init() would free memory the stuck frame reads.
    lease.restore_run_state();
    return ERR_Z80_NOT_IDLE;
  }
  subcycle_bridge_stop();
  // No machine from here until start_board() notes the new one.
  MachineBuild none = cpc_machine_build();
  none.ram_size = 0;
  cpc_note_machine_build(none);
  // Serial backends are raw callback contexts in the Machine. Replace them
  // only after the bridge has been stopped, then let bridge_start() attach the
  // new backend. Every rebuild lands here, including ones triggered by an
  // unrelated setting (RAM size, CRTC type, model) -- only reapply when the
  // staged config actually differs from what's already open, or a File
  // backend's output gets truncated and a live TCP/plotter session dropped
  // for no reason.
  if (!g_serial_interface.config_applied()) g_serial_interface.apply_config();

  int err = emulator_init();
  if (err == 0 && !start_board()) {
    err = ERR_CPC_ROM_MISSING;
  }

  // emulator_init() ends with CPC.paused = false without touching g_emu_paused,
  // so the two flags that are meant to agree no longer do. The lease puts
  // both back, rather than trusting what it left behind. A machine that
  // failed to build stays stopped, and as a real stop, so that no other
  // holder runs it: it never reached emulator_reset() and must not be run.
  if (err != 0) {
    lease.release_stopped();
  } else {
    // Whoever shows the machine (a KCPC frontend) is told now, while it is
    // still held: what the hook reads is the machine the next frame runs.
    if (CpcMachineRebuiltHook const hook =
            g_machine_rebuilt_hook.load(std::memory_order_acquire)) {
      hook(lease.was_paused());
    }
    lease.restore_run_state();
  }
  return err;
}

int cpc_cartridge_swap(const std::string& path) {
  const t_slot previous = CPC.cartridge;
  CPC.cartridge.file = path;
  CPC.cartridge.zip_index = 0;
  int const rc = file_load(CPC.cartridge);
  if (rc != 0) {
    // Nothing was swapped. The slot must go on naming the cartridge that is
    // in the port: a rebuild loads what it names and exits when that fails.
    CPC.cartridge = previous;
    return rc;
  }
  subcycle_bridge_attach_cartridge();
  return 0;
}

int cpc_with_machine_held(const std::function<int()>& work) {
  CpcPauseLease lease;
  if (!lease.idle()) {
    lease.restore_run_state();
    return ERR_Z80_NOT_IDLE;
  }
  // Also when work() throws: the lease alone would leave the machine paused.
  auto const restore = [&] { lease.restore_run_state(); };
  memutils::scope_exit<decltype(restore)> const at_exit(restore);
  return work();
}

int cpc_cartridge_insert(const std::string& path) {
  CpcPauseLease lease;
  if (!lease.idle()) {
    // Fail closed: the load frees the image the stuck frame is reading.
    lease.restore_run_state();
    return ERR_Z80_NOT_IDLE;
  }
  auto const restore = [&] { lease.restore_run_state(); };
  memutils::scope_exit<decltype(restore)> const at_exit(restore);
  int const rc = cpc_cartridge_swap(path);
  if (rc == 0) emulator_reset();
  return rc;
}

namespace {
BinLoadResult load_binary(const std::string& filename, size_t offset,
                          bool startup) {
  LOG_INFO("Load " << filename << " in memory at offset 0x" << std::hex
                   << offset);
  FILE* file;
  if ((file = fopen(filename.c_str(), "rb")) == nullptr) {
    LOG_ERROR("File not found: " << filename);
    return BinLoadResult::FileError;
  }

  auto closure = [&]() { fclose(file); };
  memutils::scope_exit<decltype(closure)> const cs(closure);

  size_t const ram_size = cpc_host_ram_bytes();
  if (ram_size == 0) {
    LOG_ERROR("Binary not loaded: machine not initialized yet");
    return BinLoadResult::FileError;
  }
  if (offset >= ram_size) {  // the subtraction below would wrap
    LOG_ERROR("Bin load offset 0x" << std::hex << offset
                                   << " is beyond the end of RAM");
    return BinLoadResult::FileError;
  }
  size_t const max_size = ram_size - offset;
  std::vector<uint8_t> chunk(max_size);
  size_t const read = fread(chunk.data(), 1, max_size, file);
  if (!feof(file)) {
    LOG_ERROR("Bin file too big to fit in memory");
    return BinLoadResult::FileError;
  }
  if (ferror(file)) {
    LOG_ERROR("Error reading the bin file: " << ferror(file));
    return BinLoadResult::FileError;
  }
  if (read == 0) {
    LOG_ERROR("Empty bin file");
    return BinLoadResult::FileError;
  }
  // The Z80 thread must not be mid-frame while RAM and the registers are
  // rewritten and pushed to the machine (same contract as
  // koncpc_toggle_fullscreen()).
  CpcPauseLease lease;
  if (!lease.idle()) {
    lease.restore_run_state();
    LOG_ERROR("Binary not loaded: Z80 thread is not responding");
    return BinLoadResult::NotIdle;
  }
  // A reset or rebuild during file I/O invalidates the startup probe.
  // Leave the new machine alone until its own firmware is ready.
  if (startup && g_injection.load() != InjectionState::Ready) {
    lease.restore_run_state();
    return BinLoadResult::NotIdle;
  }
  // The size was checked before the lease; re-check under it. A rebuild
  // (config apply, KCPC CONFIG_APPLY) can shrink the machine's RAM
  // between the fread and here, and writing past the current buffer with
  // file-controlled bytes is a heap overflow (beads-nzhe review round 3).
  if (subcycle::Machine* m = subcycle_bridge_machine()) {
    if (offset + read > m->ram_size()) {
      lease.restore_run_state();
      LOG_ERROR("Binary not loaded: does not fit the machine's RAM anymore");
      return BinLoadResult::FileError;
    }
    for (size_t i = 0; i < read; ++i) m->ram_write(offset + i, chunk[i]);
  } else if (pbRAM == nullptr) {
    // The IPC server listens before emulator_init() allocates pbRAM; a
    // `load x.bin` in that window must not memcpy through null (beads-nzhe).
    lease.restore_run_state();
    LOG_ERROR("Binary not loaded: machine not initialized yet");
    return BinLoadResult::FileError;
  } else {
    if (offset + read > cpc_host_ram_bytes()) {
      lease.restore_run_state();
      LOG_ERROR("Binary not loaded: does not fit RAM anymore");
      return BinLoadResult::FileError;
    }
    std::memcpy(&pbRAM[offset], chunk.data(), read);
  }
  // Decide with the same test the readiness wait uses: a bare opcode at &BD16
  // is faked by a &C3/&CF ram_fill, so on the grace-period path (no firmware)
  // report "no jumpblock" (0) instead of the lookalike byte.
  koncpc_inject_launch_regs(z80, static_cast<word>(offset),
                            koncpc_firmware_jumpblock_ready()
                                ? z80_read_mem(kMcStartProgram)
                                : byte{0});
  if (subcycle_bridge_active()) subcycle_bridge_regs_to_machine();
  lease.restore_run_state();
  return BinLoadResult::Ok;
}

}  // namespace

BinLoadResult bin_load(const std::string& filename, const size_t offset) {
  return load_binary(filename, offset, false);
}

bool koncpc_firmware_jumpblock_present(byte opcode_at_bd16) {
  // The firmware builds its RAM jumpblock from RST 1 (LOW JUMP, &CF) and JP
  // (&C3) entries; zeroed or random RAM holds neither. Until the firmware has
  // written it, MC START PROGRAM is not there to be called.
  constexpr byte kRst1LowJump = 0xCF;
  constexpr byte kJp = 0xC3;
  return opcode_at_bd16 == kRst1LowJump || opcode_at_bd16 == kJp;
}

// External API consumed by other translation units/tests; internal linkage
// would break the link.
// NOLINTNEXTLINE(misc-use-internal-linkage)
bool koncpc_firmware_jumpblock_built(const byte* now, const byte* at_power_on) {
  // A fill of &C3 or &CF (or a seeded one) can leave an entry opcode at &BD16
  // before the firmware has run. The firmware's entry is opcode + address, so
  // the three bytes are never the power-on ones: require them to have changed.
  return koncpc_firmware_jumpblock_present(now[0]) &&
         std::memcmp(now, at_power_on, kJumpblockProbe) != 0;
}

bool koncpc_firmware_jumpblock_ready() {
  byte now[kJumpblockProbe];
  for (size_t i = 0; i < kJumpblockProbe; ++i)
    now[i] = z80_read_mem(static_cast<word>(kMcStartProgram + i));
  return koncpc_firmware_jumpblock_built(now, g_jumpblock_at_power_on);
}

void koncpc_inject_launch_regs(t_z80regs& regs, word entry,
                               byte opcode_at_bd16) {
  if (koncpc_firmware_jumpblock_present(opcode_at_bd16)) {
    koncpc_firmware_launch_regs(regs, entry);
    return;
  }
  // No firmware to hand the program to (a prepared test ROM, or a boot_time
  // that fires before the firmware has built its jumpblock): enter it
  // directly, as before. Interrupts and the firmware packs are then whatever
  // the program finds.
  LOG_INFO("no firmware jumpblock at &BD16 - entering the program directly");
  regs.PC.w.l = entry;
}

// Hand a program in RAM to the firmware's own launcher, MC START PROGRAM
// (&BD16) — what RUN" does once the file is loaded: HL = entry, C = &FF (a
// RAM program selects no ROM). It resets the stack, re-initialises the
// firmware packs and indirections and enables interrupts before entering the
// program, so the program starts with the state it is entitled to. Setting PC
// to the entry point behind the firmware's back, with a faked BASIC return
// stack, left the interrupt-driven keyboard scan dead — a game reading keys
// through KM READ CHAR never saw one (beads-scrl).
void koncpc_firmware_launch_regs(t_z80regs& regs, word entry) {
  constexpr byte kNoRomSelect = 0xFF;
  regs.HL.w.l = entry;
  regs.BC.b.l = kNoRomSelect;
  regs.PC.w.l = kMcStartProgram;
}

int printer_start() {
  if (!pfoPrinter) {
    if (!(pfoPrinter = fopen(CPC.printer_file.c_str(), "wb"))) {
      return 0;  // failed to open/create file
    }
  }
  return 1;  // ready to capture printer output
}

void printer_stop() {
  if (pfoPrinter != nullptr && fclose(pfoPrinter) != 0) {
    LOG_ERROR("Error closing printer output file '" << CPC.printer_file << "'");
  }
  pfoPrinter = nullptr;
}

bool koncpc_apply_printer_setting() {
  bool done = true;
  // The frame runner writes the file between frames.
  int const rc = cpc_with_machine_held([&done] {
    if (CPC.printer) {
      done = printer_start() != 0;
    } else {
      printer_stop();
    }
    return 0;
  });
  if (rc == 0 && done) return true;
  CPC.printer = pfoPrinter != nullptr ? 1 : 0;
  return false;
}

// ── Audio diagnostics ──
#ifdef KONCPC_SDL
namespace {
uint64_t audio_last_push_tick = 0;  // perf counter of last push
}  // namespace
#endif
namespace {
int audio_underrun_count = 0;  // underruns: queue was empty

int audio_near_underrun_count = 0;  // near-underruns: queue < half buffer

// Successful pushes this reporting period; the render thread reads it too.
std::atomic<int> audio_push_count{0};

double audio_queue_sum_bytes = 0;  // sum of queue depths (for average)

// Min queue depth this period: the frame runner and the render thread both
// take a sample.
std::atomic<int> audio_queue_min_bytes{INT_MAX};

uint64_t audio_push_interval_max =
    0;  // longest gap between pushes (perf ticks)
}  // namespace

namespace {
// The pace the board's sound plays at (AudioPace). Frame runner only.
float audio_ratio = 1.0f;
}  // namespace

#ifdef KONCPC_SDL
namespace {
void audio_note_queue_depth(int queued) {
  int least = audio_queue_min_bytes.load(std::memory_order_relaxed);
  while (queued < least && !audio_queue_min_bytes.compare_exchange_weak(
                               least, queued, std::memory_order_relaxed)) {
  }
}

// Push one frame of board audio (subcycle_bridge_frame's samples) into the SDL
// stream. SDL handles internal queuing and feeds the hardware at the
// correct rate.
void audio_push_buffer(const byte* data, int len) {
  if (!audio_stream || !CPC.snd_ready || len <= 0) return;

  uint64_t const now = host_perf_counter();

  // Measure queue depth BEFORE pushing.
  int queued = SDL_GetAudioStreamQueued(audio_stream);
  queued = std::max(queued, 0);  // SDL error — treat as empty

  // The sound plays at the pace the machine runs at. An unpaced machine keeps
  // the ordinary pitch and loses what is too much to the cap below.
  static AudioPace pace;
  unsigned const speed = subcycle_bridge_paced() ? subcycle_bridge_speed()
                                                 : FramePacer::kRealTimeSpeed;
  constexpr unsigned kSampleBytes = 2 * sizeof(int16_t);
  audio_ratio =
      pace.ratio(now, perfFreq, static_cast<unsigned>(len) / kSampleBytes,
                 freq_table[CPC.snd_playback_rate], speed,
                 subcycle_bridge_frame_was_late());
  SDL_SetAudioStreamFrequencyRatio(audio_stream, audio_ratio);
  AudioQueueBounds const bounds = audio_queue_bounds(audio_ratio);

  // Cap total latency (beads-49ir). With the speed limiter off the emulation is
  // unpaced and produces audio hundreds of times faster than the 44.1kHz sink
  // drains it; with no ceiling the SDL queue grows without bound and audio lags
  // the picture by seconds. Drop the buffer once the queue already holds more
  // than ~160ms. That is well above the 80ms underrun floor topped up below, so
  // paced playback (queue ~80ms) never trips it; unpaced audio then tracks
  // realtime with bounded latency (skipping ahead) instead of backlogging.
  const int buffer_bytes = static_cast<int>(CPC.snd_buffersize);
  const int max_queue_bytes = buffer_bytes * bounds.cap;
  static AudioQueueBounds last_bounds = bounds;
  if (audio_queue_starts_afresh(last_bounds, bounds, queued, buffer_bytes)) {
    SDL_ClearAudioStream(audio_stream);
    queued = 0;
    audio_last_push_tick = 0;  // the empty queue is not an underrun
  }
  last_bounds = bounds;
  if (queued >= max_queue_bytes) return;

  // Detect underruns (skip if we have no previous push timestamp to
  // compute an interval from — e.g. the very first push after init).
  if (audio_last_push_tick > 0) {
    // [[maybe_unused]]: consumed only by LOG_DEBUG, which release compiles out.
    [[maybe_unused]] double const interval_ms =
        static_cast<double>(now - audio_last_push_tick) * 1000.0 / perfFreq;
    if (queued == 0) {
      audio_underrun_count++;
      LOG_DEBUG("Audio UNDERRUN: queue empty, interval " << interval_ms
                                                         << "ms");
    } else if (queued < len / 2) {
      // Below half a buffer — real danger of audible artifact
      audio_near_underrun_count++;
      LOG_DEBUG("Audio near-underrun: queue " << queued << "B (< " << len / 2
                                              << "B), interval " << interval_ms
                                              << "ms");
    }
  }
  audio_queue_sum_bytes += queued;
  audio_note_queue_depth(queued);

  // Push to SDL — only update timing/count on success
  if (!SDL_PutAudioStreamData(audio_stream, data, len)) {
    LOG_DEBUG("Audio: SDL_PutAudioStreamData failed: " << SDL_GetError());
    return;
  }

  // Maintain minimum queue depth to absorb macOS compositor stalls
  // (observed up to ~70ms). Target: 4 frames = 80ms headroom.
  // Top-up with silence so the hardware never runs dry mid-stall.
  // Adds at most 80ms audio latency — acceptable for emulation (below 100 %
  // speed the same sound lasts longer).
  {
    // Use snd_buffersize (one full CPC frame) as the chunk unit, not the
    // current push size which can be a small partial frame at end-of-frame.
    const int frame_bytes = static_cast<int>(CPC.snd_buffersize);
    const int target_bytes = frame_bytes * bounds.floor;  // ~80ms
    int const queued_now = SDL_GetAudioStreamQueued(audio_stream);
    if (queued_now >= 0 && queued_now < target_bytes) {
      static std::vector<byte> silence_frame;
      if (static_cast<int>(silence_frame.size()) != frame_bytes)
        silence_frame.assign(static_cast<size_t>(frame_bytes), 0);
      int deficit = target_bytes - queued_now;
      while (deficit >= frame_bytes) {
        SDL_PutAudioStreamData(audio_stream, silence_frame.data(), frame_bytes);
        deficit -= frame_bytes;
      }
    }
  }

  // Measure push interval (after successful push)
  if (audio_last_push_tick > 0) {
    uint64_t const interval = now - audio_last_push_tick;
    audio_push_interval_max = std::max(interval, audio_push_interval_max);
  }
  audio_last_push_tick = now;
  audio_push_count++;
}

int audio_align_samples(int given) {
  int actual = 1;
  while (actual < given) {
    actual <<= 1;
  }
  return actual;  // return the closest match as 2^n
}
}  // namespace

// SDL get-callback for the independent drive/tape SFX stream. Runs on SDL's
// audio thread: renders the requested amount of interleaved-stereo int16 SFX
// and hands it to SDL, which mixes it with the AY stream at the device. The
// generator self-gates on its enable flags, so this is silence when the effects
// are off. `additional_amount` is in the stream's source format (stereo S16 =>
// 4 bytes/frame).
namespace {
void SDLCALL drive_sounds_audio_callback(void* /*userdata*/,
                                         SDL_AudioStream* stream,
                                         int additional_amount,
                                         int /*total_amount*/) {
  if (additional_amount <= 0) return;
  constexpr int kBytesPerFrame = 2 * static_cast<int>(sizeof(int16_t));
  int frames_needed = additional_amount / kBytesPerFrame;
  int16_t chunk[512 * 2];  // 512 stereo frames per iteration
  while (frames_needed > 0) {
    int const n = frames_needed < 512 ? frames_needed : 512;
    drive_sounds_fill_stereo(chunk, n);
    SDL_PutAudioStreamData(stream, chunk, n * kBytesPerFrame);
    frames_needed -= n;
  }
}
}  // namespace

int audio_init() {
  SDL_AudioSpec desired;

  CPC.snd_ready = false;

  desired.freq = freq_table[CPC.snd_playback_rate];
  desired.format = CPC.snd_bits ? SDL_AUDIO_S16LE : SDL_AUDIO_S8;
  desired.channels = CPC.snd_stereo + 1;

  int const sample_frames =
      audio_align_samples(desired.freq * FRAME_PERIOD_MS / 1000);
  char frames_hint[32];
  snprintf(frames_hint, sizeof(frames_hint), "%d", sample_frames);
  SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, frames_hint);

  audio_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,
                                           &desired, nullptr, nullptr);
  if (audio_stream == nullptr) {
    LOG_ERROR("Could not open audio: " << SDL_GetError());
    return 1;
  }

  LOG_VERBOSE("Audio: Desired: Freq: "
              << desired.freq << ", Format: " << desired.format
              << ", Channels: " << static_cast<int>(desired.channels)
              << ", Frames: " << sample_frames);

  CPC.snd_buffersize = sample_frames * SDL_AUDIO_FRAMESIZE(desired);

  // Pre-buffer 2 silent buffers (~46ms at 44100Hz) so the SDL queue has
  // enough margin to absorb occasional compositor stalls (~69ms observed).
  // Done BEFORE resuming the device so SDL doesn't start draining immediately.
  // Adds ~46ms of audio latency — acceptable for an emulator.
  {
    std::vector<byte> silence(CPC.snd_buffersize, 0);
    for (int i = 0; i < 2; i++) {
      if (!SDL_PutAudioStreamData(audio_stream, silence.data(),
                                  static_cast<int>(CPC.snd_buffersize))) {
        LOG_ERROR("Audio: pre-buffer failed: " << SDL_GetError());
      }
    }
  }
  audio_apply_volume();

  drive_sounds_init(desired.freq);

  // Open the independent drive/tape SFX path as its OWN audio device stream on
  // the default output. SDL's audio thread pulls samples via the get-callback,
  // and SDL/the OS mixes this device with the AY device at the output layer —
  // the emulated AY buffer is never perturbed. (A device opened via
  // SDL_OpenAudioDeviceStream cannot accept extra bound streams, so the SFX get
  // their own logical device rather than sharing the AY one.) Done AFTER
  // drive_sounds_init so the generator and its lock are ready before the audio
  // thread starts pulling.
  {
    SDL_AudioSpec drive_spec;
    drive_spec.freq = desired.freq;
    drive_spec.format = SDL_AUDIO_S16;  // generator emits int16
    drive_spec.channels = 2;            // stereo so we can pan (right bias)
    drive_audio_stream = SDL_OpenAudioDeviceStream(
        SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &drive_spec,
        drive_sounds_audio_callback, nullptr);
    if (drive_audio_stream) {
      SDL_ResumeAudioDevice(SDL_GetAudioStreamDevice(drive_audio_stream));
      LOG_DEBUG("Audio: drive/tape SFX stream ready (independent of AY)");
    } else {
      LOG_ERROR(
          "Audio: could not open drive/tape SFX stream: " << SDL_GetError());
    }
  }

  // Last, with both streams open. SDL 3.2.0 gives a device's only stream a
  // shortcut that, for a 16-bit device and a volume under 100, writes twice
  // the size of the device's buffer. vendor/sdl-patches/0002 fixes that in our
  // SDL; a build may use the system's.
  SDL_ResumeAudioDevice(SDL_GetAudioStreamDevice(audio_stream));
  CPC.snd_ready = true;
  LOG_VERBOSE("Audio: Sound buffer ready");

  return 0;
}

void audio_shutdown() {
  // Each stream came from SDL_OpenAudioDeviceStream, so destroying it also
  // closes its own logical device. The AY stream goes first: it must not play
  // as the device's only stream (see the end of audio_init()).
  if (audio_stream) {
    SDL_DestroyAudioStream(audio_stream);
    audio_stream = nullptr;
  }
  if (drive_audio_stream) {
    SDL_DestroyAudioStream(drive_audio_stream);
    drive_audio_stream = nullptr;
  }
}

// Guard on the stream, not CPC.snd_enabled: snd_enabled is the user's config
// INTENT (persisted by saveConfiguration); whether a device is actually open
// is runtime state. Mixing the two is what allowed a sound-off session to
// leave the device in a stale pause/resume state.
void audio_pause() {
  if (audio_stream) {
    SDL_PauseAudioDevice(SDL_GetAudioStreamDevice(audio_stream));
    // Halt the host SFX device too, so drive/tape sounds stop with emulation.
    if (drive_audio_stream) {
      SDL_PauseAudioDevice(SDL_GetAudioStreamDevice(drive_audio_stream));
    }
  }
}

void audio_resume() {
  if (audio_stream) {
    SDL_ResumeAudioDevice(SDL_GetAudioStreamDevice(audio_stream));
    if (drive_audio_stream) {
      SDL_ResumeAudioDevice(SDL_GetAudioStreamDevice(drive_audio_stream));
    }
  }
}

// Map the 0..100 config volume onto the AY stream's output gain. The legacy
// core baked snd_volume into its PSG level tables; the sub-cycle machine
// renders at a fixed reference gain (kAudioGain) and knows nothing about the
// host, so the volume knob has to act host-side — on the SDL stream — or it
// is wired to nothing at all (which is exactly what shipped with Gate C).
// The drive/tape SFX stream keeps its own level model, matching the legacy
// scope of snd_volume (PSG mixer only).
void audio_apply_volume() {
  if (audio_stream) {
    SDL_SetAudioStreamGain(audio_stream,
                           static_cast<float>(CPC.snd_volume) / 100.0f);
  }
}

// Runtime "Enable Sound": a session that booted with sound disabled never
// opened a device (audio_init is skipped entirely), so the checkbox must be
// able to create the stream lazily — otherwise enabling sound silently does
// nothing until the next restart. Disable is just audio_pause(): the stream
// is kept for cheap re-enable, and the frame-loop push gate (CPC.snd_enabled)
// stops feeding it. Called from the UI thread; safe against the Z80 thread's
// audio_push_buffer because that gate is only opened (snd_enabled=1) after
// this returns, and audio_init publishes CPC.snd_ready last.
void audio_enable() {
  if (!audio_stream) {
    if (audio_init()) {
      LOG_ERROR("Audio: could not enable sound: " << SDL_GetError());
      return;
    }
  }
  audio_resume();
  audio_apply_volume();
}
#else
// The SDL-free build opens no audio device: `koncepcja -H` never did
// (audio_init was not called), so every entry point is the no-op the GUI
// build's would be with no stream open. CPC.snd_enabled stays the user's
// config intent.
namespace {
void audio_push_buffer(const byte* /*data*/, int /*len*/) {}
}  // namespace
int audio_init() { return 1; }
void audio_shutdown() {}
void audio_pause() {}
void audio_resume() {}
void audio_apply_volume() {}
void audio_enable() {}
#endif

namespace {
std::atomic<int> g_idle_timeout_ms{kCpcIdleTimeoutMs};
// Set when a lease wait times out, cleared when the thread is next seen idle.
std::atomic<bool> g_z80_unresponsive{false};
}  // namespace

int cpc_idle_timeout_ms() {
  return g_idle_timeout_ms.load(std::memory_order_relaxed);
}

void cpc_set_idle_timeout_ms(int timeout_ms) {
  g_idle_timeout_ms.store(timeout_ms > 0 ? timeout_ms : kCpcIdleTimeoutMs,
                          std::memory_order_relaxed);
}

namespace {
// FIFO, not std::mutex: the frame runner takes it again microseconds after
// every frame, and an unfair mutex let it starve a pauser (beads-m1lz).
FifoMutex g_pause_mutex;
// Written under g_pause_mutex. Atomic for cpc_resume_epoch(), which the step
// walks poll beside a running machine and which must not wait for the mutex
// the frame runner holds for the whole of every frame.
std::atomic<uint64_t> g_resume_epoch{0};
unsigned g_pause_lease_count = 0;
// The thread whose holders have the machine to change it, and how many of
// its leases count (beads-nhfy). Leases overlap, and each used to find the
// runner idle and go ahead: the text IPC loading a snapshot beside a rebuild
// on the main thread. A holder that went idle claims the machine; a holder
// on another thread waits for it (CpcPauseLease::wait()). Per thread, not
// per lease: one holder nests another (a cartridge insert resets under its
// own lease). Written and read under g_pause_mutex.
std::thread::id g_machine_holder;
unsigned g_machine_holds = 0;
// Names each hold: a lease lets go only of the hold it counted in, never of
// one somebody else took after its own was lent away (CpcPauseLease::lend()).
uint64_t g_machine_hold_id = 0;
uint64_t g_machine_hold_ids = 0;
// How many of the leases counted in g_pause_lease_count are still waiting in
// claim_machine() for a holder on another thread. They change nothing until
// that holder lets go, so read_alone() does not count them: it waited for
// them while they waited for it (beads-0nj8).
unsigned g_machine_claim_waiters = 0;
// Whether the machine was paused before the first of the leases now held was
// taken. Leases overlap (two KCPC clients, a client and the text IPC, IPC and
// the UI), and a holder that arrives while another holds one finds
// CPC.paused set by that other lease, not by anyone who wanted the machine
// stopped. Every holder of the chain is given this value instead, so whoever
// lets go last puts back the run state that existed before the first.
//
// A real stop that lands while leases are held (a breakpoint in the frame a
// lease is waiting out, the end of a frame step, somebody's Pause) also sets
// it: the machine is then meant to stay stopped, and
// CpcPauseLease::restore_run_state() must not run it again.
bool g_lease_chain_was_paused = false;
// Somebody asked for the machine to run while the leases now held kept it
// (cpc_run(), release_running()). The holder that lets go last then starts a
// new run. Without it that holder only puts back a run that was in progress
// before the leases, which is not a new one: the resume epoch stays, so a
// step walk that started the run does not take another actor's memory write
// for somebody having stopped and restarted the machine (beads-pja3).
bool g_lease_chain_run_requested = false;
uint64_t cpc_resume_unlocked(bool new_epoch = true);
// Counts the stops somebody asked for (cpc_stop_requested_locked()), as
// g_resume_epoch counts the runs. Written and read under g_pause_mutex.
uint64_t g_stop_epoch = 0;
// The pause system.auto_pause applied (cpc_auto_pause()): the epochs it left
// behind. It still holds while neither has moved: nobody has stopped or run
// the machine since.
struct AutoPauseClaim {
  bool held = false;
  uint64_t stop_epoch = 0;
  uint64_t resume_epoch = 0;
};
AutoPauseClaim g_auto_pause_claim;

// The announced run state (koncepcja.h). Everything here is written under
// g_pause_mutex; the atomics are there for the lock-free readers.
std::atomic<bool> g_announced_stopped{false};
// A stop that was asked for while a frame was running: the runner announces
// it when it parks (cpc_runner_parked()).
std::atomic<bool> g_stop_unannounced{false};
std::atomic<bool> g_step_active{false};
// What the observer was last told. The same as g_announced_stopped except
// inside a walk (CpcWalk in koncepcja.h), whose stops on the way settle the
// state without being announced.
bool g_told_stopped = false;
CpcRunStateObserver g_run_state_observer = nullptr;
// What the latest stop request and the latest run request said about
// themselves. The latest one stands, as it does for the lease chain.
CpcRunCause g_stop_note;
CpcRunCause g_run_note;
// The step in progress: who is told when it ends.
uint32_t g_step_client = 0;
uint32_t g_step_request = 0;

// Walks (koncepcja.h). How many are open, what stopped the machine inside
// the outermost one (a stop that was not the walk's own doing), and the
// verdict the walk gave last.
unsigned g_walk_depth = 0;
std::atomic<bool> g_walk_interrupted{false};
CpcRunCause g_walk_stop;
bool g_walk_stop_valid = false;
CpcRunCause g_walk_verdict;
bool g_walk_verdict_other = true;

void cpc_reconcile_run_state_locked();
}  // namespace

bool cpc_in_frame_turn() { return t_frame_turn; }

// External API consumed by other translation units (the step-out walk in
// z80_view.cpp waits here after each callee skip); internal linkage would
// break the link.
// NOLINTNEXTLINE(misc-use-internal-linkage)
bool cpc_wait_until_idle(int timeout_ms) {
  if (timeout_ms < 0) timeout_ms = cpc_idle_timeout_ms();
  // The frame runner asking: it cannot race its own frame, and whatever asks
  // runs after the machine frame returned (the epilogue). Waiting would only
  // time out (beads-b0bj; it stalled 5 s and skipped the reset in the GUI).
  if (t_frame_turn) return true;
  // Spin until the frame runner is between frames or parked by the pause.
  // seq_cst pairs with EmuFrameTurn (emu_frame.h).
  auto const deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (!g_z80_idle.load(std::memory_order_seq_cst)) {
    if (std::chrono::steady_clock::now() > deadline) return false;
    std::this_thread::sleep_for(std::chrono::microseconds(100));
  }
  return true;
}

// External API: the text IPC's replies and the walks of z80_view.cpp wait
// here before saying the machine has stopped.
// NOLINTNEXTLINE(misc-use-internal-linkage)
bool cpc_wait_announced_stopped(const std::function<bool()>& should_abort) {
  auto const deadline = std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(cpc_idle_timeout_ms());
  while (!cpc_announced_stopped()) {
    if (should_abort && should_abort()) return false;
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
  return true;
}

namespace {
// A stop somebody asked for, as opposed to the pause a lease applies for the
// length of its own operation.
//
// `by_walk`: the walk in progress stops the machine itself (its deadline).
// Any other stop inside a walk is remembered as what ended it, unless it is
// part of the step (the lease a step request lets go of before its walk).
void cpc_stop_requested_locked(const CpcRunCause& cause, bool by_walk = false) {
  ++g_stop_epoch;
  if (g_pause_lease_count > 0) g_lease_chain_was_paused = true;
  g_lease_chain_run_requested = false;
  g_stop_note = cause;
  g_run_note = {};
  if (cause.step && !g_step_active.load(std::memory_order_relaxed)) {
    g_step_client = cause.client;
    g_step_request = cause.request;
    g_step_active.store(true, std::memory_order_release);
  }
  if (g_walk_depth > 0 && !by_walk && !cause.step) {
    g_walk_stop = cause;
    g_walk_stop_valid = true;
  }
}

// Somebody's pause: the walk in progress, if any, is over. The walks poll
// this because the machine may be stopped already (a walk single-steps a
// stopped machine), and then no stop follows that they could wait for.
void cpc_interrupt_walk_locked(const CpcRunCause& cause) {
  if (g_walk_depth > 0 && !cause.step) {
    g_walk_interrupted.store(true, std::memory_order_release);
  }
}

// A run somebody asked for.
void cpc_run_requested_locked(const CpcRunCause& cause) {
  g_run_note = cause;
  g_stop_note = {};
  if (cause.step) {
    g_step_client = cause.client;
    g_step_request = cause.request;
    g_step_active.store(true, std::memory_order_release);
  }
}

void cpc_emit_run_event(const CpcRunEvent& event) {
  if (g_run_state_observer != nullptr) g_run_state_observer(event);
}

// Compares the run state that now holds with the one last announced and
// tells the observer when they differ. Called wherever the state settles.
void cpc_reconcile_run_state_locked() {
  // A lease holds the machine: whatever CPC.paused says is the lease's, and
  // the holder that lets go last settles the state.
  if (g_pause_lease_count > 0) return;
  if (!CPC.paused) {
    g_stop_unannounced.store(false, std::memory_order_release);
    g_stop_note = {};
    g_walk_stop_valid = false;
    g_announced_stopped.store(false, std::memory_order_release);
    if (g_told_stopped) {
      g_told_stopped = false;
      CpcRunEvent event;
      event.kind = CpcRunEventKind::Resumed;
      event.cause_client = g_run_note.client;
      event.cause_request = g_run_note.request;
      cpc_emit_run_event(event);
    }
    g_run_note = {};
    return;
  }
  bool const step = g_step_active.load(std::memory_order_relaxed);
  if (g_told_stopped && !step) {
    g_stop_note = {};
    return;
  }
  // Stopped, but has it happened? A frame that was in flight when the stop
  // was asked for holds g_z80_idle false until it has ended (the handshake
  // of emu_frame.h, as in cpc_read_while_stopped()). On the runner itself
  // the machine is not being clocked whenever this code runs.
  if (!t_frame_turn && !g_z80_idle.load(std::memory_order_seq_cst)) {
    g_stop_unannounced.store(true, std::memory_order_release);
    return;
  }
  g_stop_unannounced.store(false, std::memory_order_release);
  g_announced_stopped.store(true, std::memory_order_release);
  // A stop on a walk's way: the state is settled, which is what the walk
  // waits for, and the observer hears of the step when the walk closes.
  if (g_walk_depth > 0) return;
  g_told_stopped = true;
  CpcRunEvent event;
  event.kind = CpcRunEventKind::Stopped;
  event.reason = g_stop_note.reason;
  event.cause_client = g_stop_note.client;
  event.cause_request = g_stop_note.request;
  event.pc =
      g_stop_note.has_pc ? g_stop_note.pc : subcycle_bridge_shown_regs().pc;
  event.addr = g_stop_note.addr;
  event.access = g_stop_note.access;
  event.value = g_stop_note.value;
  event.old_value = g_stop_note.old_value;
  if (step) {
    event.step_client = g_step_client;
    // A step that ran into a breakpoint, or simply finished: the stop is
    // the step's. Somebody's pause is the pauser's.
    if (event.reason != CpcStopReason::Paused && event.cause_client == 0) {
      event.cause_client = g_step_client;
      event.cause_request = g_step_request;
    }
    g_step_client = 0;
    g_step_request = 0;
    g_step_active.store(false, std::memory_order_release);
  }
  g_stop_note = {};
  g_run_note = {};
  cpc_emit_run_event(event);
}

void cpc_pause_locked() {
  audio_pause();
  CPC.paused = true;
  // seq_cst: the pauser's half of the EmuFrameTurn handshake.
  g_emu_paused.store(true, std::memory_order_seq_cst);
}
}  // namespace

CpcStopCoordinationGuard::CpcStopCoordinationGuard() {
  g_pause_mutex.lock();
  resume_epoch_ = g_resume_epoch;
  breakpoint_generation_ = z80_breakpoint_generation();
}

CpcStopCoordinationGuard::~CpcStopCoordinationGuard() {
  g_pause_mutex.unlock();
}

void CpcPauseLease::acquire(CpcPauseLeaseMode mode) {
  {
    std::scoped_lock const lock(g_pause_mutex);
    if (g_pause_lease_count == 0) {
      g_lease_chain_was_paused = CPC.paused;
      g_lease_chain_run_requested = false;
    }
    was_paused_ = g_lease_chain_was_paused;
    ++g_pause_lease_count;
    active_ = true;
    cpc_pause_locked();
  }
  if (mode == CpcPauseLeaseMode::WaitImmediately) wait();
}

CpcPauseLease::CpcPauseLease(CpcPauseLeaseMode mode, int idle_timeout_ms)
    : idle_timeout_ms_(idle_timeout_ms) {
  acquire(mode);
}

CpcPauseLease::CpcPauseLease(CpcPauseLease&& other) noexcept
    : was_paused_(other.was_paused_),
      active_(other.active_),
      idle_(other.idle_),
      owns_(other.owns_),
      hold_id_(other.hold_id_),
      idle_timeout_ms_(other.idle_timeout_ms_) {
  other.active_ = false;
  other.owns_ = false;
}

CpcPauseLease::~CpcPauseLease() {
  if (std::uncaught_exceptions() > exceptions_) {
    restore_run_state();
  } else {
    release();
  }
}

bool CpcPauseLease::wait() {
  if (!active_ || idle_) return idle_;
  int bound = idle_timeout_ms_ < 0 ? cpc_idle_timeout_ms() : idle_timeout_ms_;
  bool const known_stuck = g_z80_unresponsive.load(std::memory_order_relaxed);
  if (known_stuck) bound = std::min(bound, kCpcIdleRetryMs);
  auto const start = std::chrono::steady_clock::now();
  idle_ = cpc_wait_until_idle(bound);
  g_z80_unresponsive.store(!idle_, std::memory_order_relaxed);
  if (!idle_) {
    LOG_ERROR("Z80 thread did not go idle within "
              << bound
              << " ms; not touching machine state (the holder restores the "
                 "run state it found)");
    return idle_;
  }
  auto const spent = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - start);
  idle_ = claim_machine(std::max(0, bound - static_cast<int>(spent.count())));
  if (!idle_) {
    LOG_ERROR("Another pause-lease holder kept the machine for "
              << bound
              << " ms; not touching machine state (the holder restores the "
                 "run state it found)");
  }
  return idle_;
}

// Called once the runner is idle, so whoever holds the machine is not
// running it: they are changing it, and this waits for them to let go.
bool CpcPauseLease::claim_machine(int timeout_ms) {
  // The frame runner inside its own turn (an autotype ~KONCPC_RESET~): no
  // holder on another thread can be idle while that turn runs, and the
  // runner must never wait for one (beads-b0bj).
  if (t_frame_turn) return true;
  auto const me = std::this_thread::get_id();
  auto const deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  bool waiting = false;
  for (;;) {
    {
      std::scoped_lock const lock(g_pause_mutex);
      if (g_machine_holds == 0 || g_machine_holder == me) {
        if (waiting) --g_machine_claim_waiters;
        if (g_machine_holds == 0) {
          g_machine_holder = me;
          g_machine_hold_id = ++g_machine_hold_ids;
        }
        ++g_machine_holds;
        hold_id_ = g_machine_hold_id;
        owns_ = true;
        return true;
      }
      if (std::chrono::steady_clock::now() >= deadline) {
        if (waiting) --g_machine_claim_waiters;
        return false;
      }
      if (!waiting) ++g_machine_claim_waiters;
      waiting = true;
    }
    std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
}

void CpcPauseLease::let_go_of_machine_locked() {
  if (!owns_) return;
  owns_ = false;
  if (hold_id_ != g_machine_hold_id || g_machine_holds == 0) return;
  if (--g_machine_holds == 0) g_machine_holder = std::thread::id();
}

bool CpcPauseLease::lend(const std::function<void()>& wait_for_it) {
  unsigned lent = 0;
  if (owns_) {
    std::scoped_lock const lock(g_pause_mutex);
    // Every lease of this thread is waiting here with this one, so the
    // machine is lent on behalf of all of them. Still paused: the count
    // stays.
    if (hold_id_ == g_machine_hold_id) {
      lent = g_machine_holds;
      g_machine_holds = 0;
      g_machine_holder = std::thread::id();
    }
  }
  wait_for_it();
  if (lent == 0) return idle_;
  int const bound =
      idle_timeout_ms_ < 0 ? cpc_idle_timeout_ms() : idle_timeout_ms_;
  auto const deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(bound);
  for (;;) {
    {
      std::scoped_lock const lock(g_pause_mutex);
      if (g_machine_holds == 0) {
        g_machine_holder = std::this_thread::get_id();
        g_machine_holds = lent;
        g_machine_hold_id = hold_id_;
        return idle_;
      }
    }
    if (std::chrono::steady_clock::now() >= deadline) break;
    std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
  LOG_ERROR("Another pause-lease holder kept the machine for "
            << bound << " ms after it was lent; not touching machine state");
  // Not this thread's any more. Its other leases, if any, still name the
  // lent hold and so let go of nothing.
  owns_ = false;
  idle_ = false;
  return false;
}

void CpcPauseLease::release() {
  if (!active_) return;
  std::scoped_lock const lock(g_pause_mutex);
  if (g_pause_lease_count > 0) --g_pause_lease_count;
  active_ = false;
  let_go_of_machine_locked();
  cpc_reconcile_run_state_locked();
}

void CpcPauseLease::restore_run_state() {
  if (!active_) return;
  // One critical section for both halves. Released and resumed separately,
  // there is an instant in which the machine is paused and nobody holds a
  // lease, which is what a real stop looks like to cpc_stopped().
  std::scoped_lock const lock(g_pause_mutex);
  if (g_pause_lease_count > 0) --g_pause_lease_count;
  active_ = false;
  let_go_of_machine_locked();
  // With other leases still held the machine stays theirs, and the last
  // holder does this. The chain's flag, not what this holder was told when
  // it arrived: a stop that landed since stands, and so does a
  // release_running().
  //
  // A lease holds the machine paused, so CPC.paused is true here whatever
  // the holder's own work did to it: emulator_init() clears it during a
  // rebuild, and cpc_resume_unlocked() would take that for a machine that is
  // already running and leave g_emu_paused set.
  CPC.paused = true;
  if (!g_lease_chain_was_paused && g_pause_lease_count == 0) {
    cpc_resume_unlocked(/*new_epoch=*/g_lease_chain_run_requested);
    g_lease_chain_run_requested = false;
  }
  cpc_reconcile_run_state_locked();
}

void CpcPauseLease::release_stopped(const CpcRunCause& cause) {
  if (!active_) return;
  std::scoped_lock const lock(g_pause_mutex);
  if (g_pause_lease_count > 0) --g_pause_lease_count;
  active_ = false;
  let_go_of_machine_locked();
  cpc_stop_requested_locked(cause);
  cpc_interrupt_walk_locked(cause);
  cpc_pause_locked();
  cpc_reconcile_run_state_locked();
}

void CpcPauseLease::release_running(const CpcRunCause& cause) {
  if (!active_) return;
  std::scoped_lock const lock(g_pause_mutex);
  if (g_pause_lease_count > 0) --g_pause_lease_count;
  active_ = false;
  let_go_of_machine_locked();
  cpc_run_requested_locked(cause);
  if (g_pause_lease_count > 0) {
    // Not ours to run yet. The last holder's restore_run_state() will.
    g_lease_chain_was_paused = false;
    g_lease_chain_run_requested = true;
    return;
  }
  CPC.paused = true;  // as in restore_run_state()
  cpc_resume_unlocked();
  cpc_reconcile_run_state_locked();
}

bool CpcPauseLease::read_alone(const std::function<void()>& read,
                               int timeout_ms) {
  if (!active_ || !idle_) return false;
  auto const deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  for (;;) {
    {
      // Paused and idle already (this lease). Under the mutex nobody can
      // take another lease, so being the only holder now is being the only
      // holder until read() returns. A lease waiting for the machine this
      // one has is not a holder yet, and cannot become one before this
      // lease lets go.
      std::scoped_lock const lock(g_pause_mutex);
      if (g_pause_lease_count - g_machine_claim_waiters == 1) {
        read();
        return true;
      }
    }
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
}

bool cpc_stopped() {
  std::scoped_lock const lock(g_pause_mutex);
  return CPC.paused && g_pause_lease_count == 0;
}

bool cpc_machine_ready() {
  // The board is running. At boot that is after subcycle_bridge_start(), not
  // when emulator_init() sets the memory flag: loadSlots() and the bridge
  // start still follow, and no command runs beside them (ipc_hold_commands()).
  // The answer is only good on the main thread, or under a lease that is
  // idle: the bridge's flag is a plain bool. A rebuild stops
  // the bridge under its own lease; a unit test may run a bridge machine
  // without init, which counts too.
  return subcycle_bridge_active();
}

size_t cpc_host_ram_bytes() {
  return g_host_ram_bytes.load(std::memory_order_acquire);
}

bool cpc_read_while_stopped(const std::function<void()>& read) {
  std::scoped_lock const lock(g_pause_mutex);
  if (!CPC.paused || g_pause_lease_count != 0) return false;
  // Paused, and under this mutex it stays paused, so no frame can start. What
  // is left is a frame that was already in flight when the stop landed: it
  // holds g_z80_idle false until it has ended (seq_cst: emu_frame.h).
  if (!g_z80_idle.load(std::memory_order_seq_cst)) return false;
  read();
  return true;
}

uint64_t cpc_resume_epoch() {
  // Lock-free on purpose: see g_resume_epoch.
  return g_resume_epoch.load(std::memory_order_acquire);
}

namespace {
void cpc_pause_requested_locked(const CpcRunCause& cause) {
  cpc_stop_requested_locked(cause);
  cpc_interrupt_walk_locked(cause);
  cpc_pause_locked();
  cpc_reconcile_run_state_locked();
}
}  // namespace

void cpc_pause(const CpcRunCause& cause) {
  std::scoped_lock const lock(g_pause_mutex);
  cpc_pause_requested_locked(cause);
}

void cpc_walk_begin(const CpcRunCause& step) {
  std::scoped_lock const lock(g_pause_mutex);
  if (g_walk_depth++ > 0) return;
  g_walk_interrupted.store(false, std::memory_order_release);
  g_walk_stop_valid = false;
  g_walk_verdict = {};
  g_walk_verdict_other = true;
  // A walk is a step. One that opens while a step is in progress (a frame
  // step somebody armed) joins it: that step's owner is told how it ends.
  if (!g_step_active.load(std::memory_order_relaxed)) {
    g_step_client = step.client;
    g_step_request = step.request;
    g_step_active.store(true, std::memory_order_release);
  }
}

void cpc_walk_end() {
  std::scoped_lock const lock(g_pause_mutex);
  if (g_walk_depth == 0 || --g_walk_depth > 0) return;
  g_walk_interrupted.store(false, std::memory_order_release);
  // The stop the step ends with. With the machine running (somebody else
  // ran it under the walk) there is none yet: the step stays in progress and
  // whatever stops the machine next ends it, as it does for a frame step.
  if (CPC.paused) {
    if (!g_walk_verdict_other) {
      g_stop_note = g_walk_verdict;
    } else if (g_walk_stop_valid) {
      g_stop_note = g_walk_stop;
    } else {
      g_stop_note = {};
    }
  }
  g_walk_stop_valid = false;
  cpc_reconcile_run_state_locked();
}

void cpc_walk_verdict(const CpcRunCause& outcome) {
  std::scoped_lock const lock(g_pause_mutex);
  if (g_walk_depth == 0) return;
  g_walk_verdict = outcome;
  g_walk_verdict_other = false;
  // Whatever stopped the machine before this was the walk's own doing.
  g_walk_stop_valid = false;
}

void cpc_walk_verdict(CpcStopReason reason) {
  CpcRunCause outcome;
  outcome.reason = reason;
  cpc_walk_verdict(outcome);
}

void cpc_walk_stopped_by_other() {
  std::scoped_lock const lock(g_pause_mutex);
  g_walk_verdict_other = true;
}

bool cpc_walk_interrupted() {
  return g_walk_interrupted.load(std::memory_order_acquire);
}

void cpc_walk_interrupt() {
  std::scoped_lock const lock(g_pause_mutex);
  if (g_walk_depth > 0) {
    g_walk_interrupted.store(true, std::memory_order_release);
  }
}

void cpc_set_run_state_observer(CpcRunStateObserver observer) {
  std::scoped_lock const lock(g_pause_mutex);
  g_run_state_observer = observer;
}

bool cpc_announced_stopped() {
  return g_announced_stopped.load(std::memory_order_acquire);
}

bool cpc_step_active() { return g_step_active.load(std::memory_order_acquire); }

void cpc_announce_reset(const CpcRunCause& cause) {
  std::scoped_lock const lock(g_pause_mutex);
  CpcRunEvent event;
  event.kind = CpcRunEventKind::Reset;
  event.cause_client = cause.client;
  event.cause_request = cause.request;
  cpc_emit_run_event(event);
}

void cpc_runner_parked() {
  if (!g_stop_unannounced.load(std::memory_order_relaxed)) return;
  std::scoped_lock const lock(g_pause_mutex);
  cpc_reconcile_run_state_locked();
}

namespace {
// `new_epoch` false: a pause lease puts back the run it interrupted.
uint64_t cpc_resume_unlocked(bool new_epoch) {
  // A resume issued while the machine is already running is not a real
  // pause->run transition -- bumping the epoch here would invalidate a
  // breakpoint stop that was legitimately classified moments ago (between
  // the Z80 thread staging it and debug_sync committing it) even though
  // nothing about the debugger's authority over the machine actually
  // changed. A caller that cares about the current epoch already has
  // cpc_resume_epoch() for that; this only guards the two real transition
  // side effects (lastFrameStart reset, audio_resume) from re-firing too.
  if (!CPC.paused) return g_resume_epoch;
  if (new_epoch) ++g_resume_epoch;
  CPC.paused = false;
  g_emu_paused.store(false, std::memory_order_release);
  lastFrameStart =
      0;  // reset so first frame after resume isn't measured as huge
  audio_resume();
  return g_resume_epoch;
}
}  // namespace

uint64_t cpc_resume() {
  std::scoped_lock const lock(g_pause_mutex);
  // A destructive pause lease owns the machine until its critical section
  // finishes. Concurrent IPC/UI Run must not clear pause mid-wait (unbounded
  // idle spin) or mid-teardown (use-after-free on shared state).
  if (g_pause_lease_count > 0) return g_resume_epoch;
  uint64_t const epoch = cpc_resume_unlocked();
  cpc_reconcile_run_state_locked();
  return epoch;
}

bool cpc_resume_applied(const CpcRunCause& cause) {
  std::scoped_lock const lock(g_pause_mutex);
  if (g_pause_lease_count > 0) return false;
  cpc_run_requested_locked(cause);
  cpc_resume_unlocked();
  cpc_reconcile_run_state_locked();
  return true;
}

namespace {
bool cpc_run_locked(const CpcRunCause& cause) {
  cpc_run_requested_locked(cause);
  if (g_pause_lease_count > 0) {
    // As release_running(): the last holder's restore_run_state() runs it.
    g_lease_chain_was_paused = false;
    g_lease_chain_run_requested = true;
    return false;
  }
  cpc_resume_unlocked();
  cpc_reconcile_run_state_locked();
  return true;
}
}  // namespace

bool cpc_run(const CpcRunCause& cause) {
  std::scoped_lock const lock(g_pause_mutex);
  return cpc_run_locked(cause);
}

// Getting the window back runs the machine only when losing it was what
// stopped it, and nothing has stopped or run it since: a breakpoint, the
// user's Pause or a KCPC PAUSE stands (beads-z6yz).
void cpc_auto_pause(CpcAutoPauseSignal signal) {
  if (!CPC.auto_pause) return;
  std::scoped_lock const lock(g_pause_mutex);
  bool const ours = g_auto_pause_claim.held &&
                    g_auto_pause_claim.stop_epoch == g_stop_epoch &&
                    g_auto_pause_claim.resume_epoch == g_resume_epoch;
  if (signal == CpcAutoPauseSignal::Returned) {
    g_auto_pause_claim.held = false;
    if (ours) cpc_run_locked({});
    return;
  }
  // FOCUS_LOST and MOUSE_LEAVE come in pairs: the second finds its own stop.
  if (ours) return;
  g_auto_pause_claim.held = false;
  // Under leases CPC.paused is theirs; the chain knows whether it is a stop.
  bool const stopped =
      g_pause_lease_count > 0 ? g_lease_chain_was_paused : CPC.paused;
  if (stopped) return;
  cpc_pause_requested_locked({});
  g_auto_pause_claim = {true, g_stop_epoch, g_resume_epoch};
}

CpcWalkRun cpc_walk_run(uint64_t& epoch) {
  std::scoped_lock const lock(g_pause_mutex);
  if (g_walk_interrupted.load(std::memory_order_relaxed)) {
    return CpcWalkRun::Interrupted;
  }
  // Not recorded for the lease chain, as cpc_run() would: the walk needs the
  // epoch its run belongs to, and a run the last holder applies later has
  // one the walk never sees.
  if (g_pause_lease_count > 0) return CpcWalkRun::LeaseHeld;
  CpcRunCause run;
  run.client = g_step_client;
  run.request = g_step_request;
  g_run_note = run;
  g_stop_note = {};
  epoch = cpc_resume_unlocked();
  cpc_reconcile_run_state_locked();
  return CpcWalkRun::Running;
}

bool cpc_pause_if_epoch(uint64_t expected_epoch) {
  std::scoped_lock const lock(g_pause_mutex);
  if (expected_epoch != g_resume_epoch) return false;

  cpc_stop_requested_locked({}, /*by_walk=*/true);
  cpc_pause_locked();
  cpc_reconcile_run_state_locked();
  return true;
}

bool cpc_commit_breakpoint_stop(uint64_t hit_epoch, uint64_t arming_generation,
                                const CpcRunCause& hit, word hook_pc,
                                bool watchpoint) {
  std::scoped_lock const lock(g_pause_mutex);
  if (hit_epoch != g_resume_epoch ||
      arming_generation != z80_breakpoint_generation())
    return false;

  cpc_stop_requested_locked(hit);
  cpc_pause_locked();
  // The hit before the announcement: a walk reads both without this mutex,
  // and one that saw the stop first took it for an arrival with no hit, so
  // `step to` onto its own breakpoint answered stopped-elsewhere
  // (beads-1meo).
  z80_call_breakpoint_hit_hook(hook_pc, watchpoint, arming_generation);
  cpc_reconcile_run_state_locked();
  return true;
}

PresentParams koncpc_present_params() {
  PresentParams p;
  p.scanlines = CPC.scr_scanlines != 0;
  p.scanline_intensity = CPC.scr_oglscanlines;
  p.green = CPC.scr_tube != 0;
  p.green_libretro = CPC.scr_green_mode != 0;
  p.green_blue_percent = CPC.scr_green_blue_percent;
  p.intensity = CPC.scr_intensity;
  return p;
}

// Only for surfaces with an indexed palette: the picture itself gets the
// monitor colour and intensity from koncpc_present_params().
int video_set_palette() {
  if (!CPC.scr_tube) {
    for (int n = 0; n < 32; n++) {
      dword red = static_cast<dword>(colours_rgb[n][0] *
                                     (CPC.scr_intensity / 10.0) * 255);
      red = std::min<dword>(red, 255);  // limit to the maximum

      dword green = static_cast<dword>(colours_rgb[n][1] *
                                       (CPC.scr_intensity / 10.0) * 255);
      green = std::min<dword>(green, 255);
      dword blue = static_cast<dword>(colours_rgb[n][2] *
                                      (CPC.scr_intensity / 10.0) * 255);
      blue = std::min<dword>(blue, 255);
      colours[n].r = static_cast<Uint8>(red);
      colours[n].g = static_cast<Uint8>(green);
      colours[n].b = static_cast<Uint8>(blue);
    }
  } else {
    for (int n = 0; n < 32; n++) {
      double const* colours_green = video_get_green_palette(CPC.scr_green_mode);

      dword green = static_cast<dword>(colours_green[n] *
                                       (CPC.scr_intensity / 10.0) * 255);
      green = std::min<dword>(green, 255);

      dword blue = static_cast<dword>(0.01 * CPC.scr_green_blue_percent *
                                      colours_green[n] *
                                      (CPC.scr_intensity / 10.0) * 255);

      // unlikely, but we care though
      blue = std::min<dword>(blue, 255);

      colours[n].r = 0;
      colours[n].g = static_cast<Uint8>(green);
      colours[n].b = static_cast<Uint8>(blue);
    }
  }

  vid_plugin->set_palette(colours);

  return 0;
}

namespace {
void video_set_style() {
  // Always render at native Mode 2 width (768px). dwXScale=2 selects full
  // ModeMap tables in crtc_init(). dwYScale controls scanline doubling only.
  dwXScale = 2;
  dwYScale = vid_plugin->half_pixels ? 1 : 2;
  CPC.dwYScale = dwYScale;
}
}  // namespace

void mouse_init() {
  // hide the mouse cursor unless we emulate phazer
  set_cursor_visibility(CPC.phazer_emulation);
}

#ifdef KONCPC_SDL
// Pull `win` back onto a display if it has ended up (almost) entirely off every
// monitor's usable area — windows drift off-screen from a saved position on a
// now-disconnected display, or from OS window-management nudges. `min_visible`
// is how many points must overlap a display in BOTH axes to count as "on
// screen": pass a titlebar-ish value (~48) at startup so the window is
// grabbable, or 1 on live moves so we only rescue a truly-lost window and never
// fight an intentional partial drag. The window is only re-positioned (never
// resized), so a large window on a small display keeps its size with its
// top-left made visible.
namespace {
void koncpc_rescue_window_onscreen(SDL_Window* win, int min_visible) {
  if (!win) return;
  koncpc::Rect w{};
  SDL_GetWindowPosition(win, &w.x, &w.y);
  SDL_GetWindowSize(win, &w.w, &w.h);

  int count = 0;
  SDL_DisplayID* ids = SDL_GetDisplays(&count);
  if (!ids || count <= 0) {
    if (ids) SDL_free(ids);
    return;
  }
  std::vector<koncpc::Rect> displays;
  displays.reserve(count);
  for (int i = 0; i < count; ++i) {
    SDL_Rect b;
    if (SDL_GetDisplayUsableBounds(ids[i], &b)) {
      displays.push_back({b.x, b.y, b.w, b.h});
    }
  }
  SDL_free(ids);

  int nx = 0, ny = 0;
  if (koncpc::compute_onscreen_position(w, displays.data(),
                                        static_cast<int>(displays.size()),
                                        min_visible, nx, ny)) {
    SDL_SetWindowPosition(win, nx, ny);
    LOG_DEBUG("Rescued off-screen window from " << w.x << "," << w.y << " to "
                                                << nx << "," << ny);
  }
}
}  // namespace

int video_init() {
  unsigned int const original_scr_style = CPC.scr_style;
  vid_plugin = &video_plugin_list[CPC.scr_style];
  LOG_DEBUG("video_init: vid_plugin = " << vid_plugin->name)

  // Always init at scale=2 for best surface quality (768×540, doubled
  // scanlines). The actual display size is controlled by scr_scale via
  // compute_scale.
  back_surface = vid_plugin->init(vid_plugin, 2, CPC.scr_window == 0);

  if (!back_surface) {
    // The GPU device or one style's shader may be more than this computer has.
    LOG_ERROR("Could not set requested video mode: the style '"
              << vid_plugin->name << "' does not start: " << SDL_GetError());
    std::vector<std::string> names;
    names.reserve(video_plugin_list.size());
    for (const video_plugin& plugin : video_plugin_list) {
      names.emplace_back(plugin.name);
    }
    for (size_t const i :
         koncpc::video_fallback_order(names, original_scr_style)) {
      vid_plugin = &video_plugin_list[i];
      LOG_INFO("Falling back to: " << vid_plugin->name);
      back_surface = vid_plugin->init(vid_plugin, 2, CPC.scr_window == 0);
      if (!back_surface) continue;
      CPC.scr_style = static_cast<unsigned int>(i);
      CPC.style_fallback.fell_back(original_scr_style, CPC.scr_style);
      ui_host().toast(UiToastLevel::Error,
                      "The video style '" + names[original_scr_style] +
                          "' does not start on this computer. Using '" +
                          names[i] + "' for now.");
      break;
    }
  }
  if (!back_surface) {
    // Last resort: headless rendering (no window).
    LOG_ERROR("SDL_Renderer fallback also failed — falling back to headless");
    static video_plugin hp = video_headless_plugin();
    vid_plugin = &hp;
    g_headless = true;
    back_surface = vid_plugin->init(vid_plugin, CPC.scr_scale, false);
    if (!back_surface) {
      CPC.scr_style = original_scr_style;
      LOG_ERROR("Headless fallback also failed. Aborting.");
      return ERR_VIDEO_SET_MODE;
    }
  }

  // A fallback above shows up here as another name than the one asked for.
  // test/integrated/scr_style/test.sh reads this line, and fails without it.
  LOG_INFO("Video style in use: " << vid_plugin->name);

  // The GPU styles create the GPU device in their init functions; the
  // SDL_Renderer styles never touch it.  video_shutdown() calls
  // video_gpu_shutdown() for all of them (no-op when device is null).

  // Triple-buffer the CPC frame so the Z80 thread never blocks on render.  Only
  // the threaded (GUI) path uses the ring; the headless fallback is
  // single-threaded and keeps writing the plugin's single surface directly.
  if (!g_headless) {
    back_surface = video_ring_init(back_surface);
  }

  // bit depth of the surface
  CPC.scr_bpp = host_surface_bits_per_pixel(back_surface);
  video_set_style();  // select rendering style

  int const iErrCode = video_set_palette();  // init CPC colours
  if (iErrCode) {
    return iErrCode;
  }

  CPC.scr_bps = back_surface->pitch;  // rendered screen line length in bytes
  CPC.scr_line_offs = CPC.scr_bps * dwYScale;

  // Size the window.  The plugin always creates it at the surface's own
  // 768x540 — video_init() inits every plugin at scale 2 — which is a 2.84:1
  // letterbox, not a window size anyone asked for.  Every windowed init must
  // therefore set the real size, including the inits that happen mid-session
  // when a fullscreen toggle or a renderer switch tears the window down and
  // builds a new one.
  //
  // At a fixed scr_scale that size is derived from the scale.  In Fit mode
  // (scr_scale == 0) there is nothing to derive from, so restore the size the
  // window had before this reinit (recorded by video_shutdown()) — after an
  // aspect-ratio sanity check, since a stale degenerate size on disk would
  // otherwise reproduce the squish; only a genuinely fresh window falls back
  // to the 1x default.  The decision lives in video_reinit_window_size().
  if (mainSDLWindow && CPC.scr_window != 0) {
    int new_w = 0;
    int new_h = 0;
    video_reinit_window_size(new_w, new_h);
    if (new_w > 0 && new_h > 0) SDL_SetWindowSize(mainSDLWindow, new_w, new_h);
  }

  // A saved/derived position may land on a display that no longer exists (or is
  // arranged differently); make sure the freshly-sized window is reachable.
  koncpc_rescue_window_onscreen(mainSDLWindow, 48);

  return 0;
}

void video_shutdown() {
  // Remember the windowed geometry before the plugin destroys the window: the
  // next video_init() creates a brand-new one and, in Fit mode, this is the
  // only record of the size the user chose.  A fullscreen window's size belongs
  // to the display, not the user, so it is never recorded.
  video_capture_windowed_geometry(mainSDLWindow, CPC.win_w, CPC.win_h);
  // Plugin close must run first so the GPU plugin can tear down ImGui
  // SDLGPU3 and other device-dependent state before the GPU device
  // itself is destroyed.  For non-GPU plugins the order is irrelevant
  // (video_gpu_shutdown is a no-op when the device was never created).
  video_ring_shutdown();  // free ring write buffers before the plugin frees its
                          // front-end surface (restyle re-allocates the ring)
  vid_plugin->close();
  video_gpu_shutdown();  // safety net — idempotent no-op after plugin close
}
#else
// The SDL-free build only ever runs the headless plugin, which main() sets up
// directly; there is no window to (re)build, so no video_init().
void video_shutdown() { vid_plugin->close(); }
#endif

void video_display() {  // NOLINT(misc-use-internal-linkage): called from
                        // video_host (cross-TU)
  vid_plugin->flip(vid_plugin);
}

// Phase B: floating viewports + window swap. Call after pushing audio.
namespace {
void video_display_b() {
  if (vid_plugin->flip_b) vid_plugin->flip_b(vid_plugin);
}
}  // namespace

// The CPC keys controller `slot` presses for `mask` in the current joystick
// emulation mode: the bound keys in JoystickToKeys, else the joystick bits.
namespace {
vjoy::VJoyKeys controller_keys(int slot, unsigned mask) {
  bool const to_keys =
      CPC.joystick_emulation == JoystickEmulation::JoystickToKeys;
  return vjoy::vjoy_controller_keys(slot, mask,
                                    to_keys ? CPC.joy_to_keys : nullptr);
}

// The controls (vjoy::VJOY_* bits) each controller slot holds down. In
// JoystickToKeys both slots press the same keys, so a key goes up only when
// no slot holds a control bound to it any more.
unsigned controller_held[MAX_NB_JOYSTICKS] = {};

// Whether any slot still holds a control that presses `key`.
bool controller_key_still_held(CPC_KEYS key) {
  for (int s = 0; s < MAX_NB_JOYSTICKS; ++s) {
    if (vjoy::vjoy_keys_contain(controller_keys(s, controller_held[s]), key))
      return true;
  }
  return false;
}
}  // namespace

// Press/release one direction/fire (single bit) for a slot, via the shared
// vjoystick mapping — the same keyboard-matrix row-9/row-6 path the on-screen
// virtual joystick and IPC `input joy` drive, or the bound keys in
// JoystickToKeys mode.  applyKeypress() respects the pause guard, matching the
// historic raw-joystick handlers.
void controller_apply_bit(int slot, unsigned bit, bool pressed) {
  if (slot < 0 || slot >= MAX_NB_JOYSTICKS) return;
  if (pressed) {
    controller_held[slot] |= bit;
  } else {
    controller_held[slot] &= ~bit;
  }
  // controller_keys() drops a binding that is not a CPC key, so k.keys[0]
  // always indexes the CPC key table.
  vjoy::VJoyKeys const k = controller_keys(slot, bit);
  if (k.count != 1) return;
  if (!pressed && controller_key_still_held(k.keys[0])) return;
  input_sink().key(CPC.InputMapper->CPCscancodeFromCPCkey(k.keys[0]), pressed,
                   true);
}

#ifdef KONCPC_SDL
namespace {
// The controller's menu button opens the menu and closes it again, so a player
// with a gamepad and no keyboard is never stuck in it.
void controller_menu_button() {
  if (imgui_state.show_menu) {
    imgui_state.show_menu = false;
    if (!imgui_state.show_options && !imgui_state.show_quit_confirm) cpc_run();
  } else if (!ui_host().any_keyboard_ui_active()) {
    koncpc_menu_action(KONCPC_GUI);
  }
}
}  // namespace
#endif

void controller_release_all() {
  for (int s = 0; s < MAX_NB_JOYSTICKS; ++s) {
    vjoy::VJoyKeys const held = controller_keys(s, controller_held[s]);
    controller_held[s] = 0;
    // Direct: the Settings window that changes the mode pauses the CPC, and
    // applyKeypress() drops keys while paused.
    for (int i = 0; i < held.count; ++i) {
      input_sink().key_direct(
          CPC.InputMapper->CPCscancodeFromCPCkey(held.keys[i]), false, true);
    }
  }
}

void set_joystick_emulation_mode(JoystickEmulation mode) {
  if (mode == CPC.joystick_emulation) return;
  controller_release_all();  // as the old mode pressed them
  CPC.joystick_emulation = mode;
  // The host map is built from the mode (cursor keys and Z/X become joystick
  // bits in one of them).
  if (CPC.InputMapper != nullptr) CPC.InputMapper->set_joystick_emulation();
}

#ifdef KONCPC_SDL
// ── Controller device tracking (gamepad + raw joystick, hotplug-aware) ──────
// Return the slot (0/1) a given SDL instance id is mapped to, or -1 if unknown.
namespace {
int controller_slot_of_instance(SDL_JoystickID id) {
  if (id == 0) return -1;
  for (int i = 0; i < MAX_NB_JOYSTICKS; i++) {
    if (device_instance[i] == id) return i;
  }
  return -1;
}
}  // namespace

// First free slot, or -1 when both CPC joysticks are already assigned.
namespace {
int controller_free_slot() {
  for (int i = 0; i < MAX_NB_JOYSTICKS; i++) {
    if (device_instance[i] == 0) return i;
  }
  return -1;
}
}  // namespace

// Open a newly-seen device into a free slot.  Prefers the high-level
// SDL_Gamepad API (auto-mapped buttons/axes); falls back to raw SDL_Joystick
// otherwise.
namespace {
void controller_open(SDL_JoystickID id) {
  if (id == 0 || controller_slot_of_instance(id) >= 0) return;  // already open
  int const slot = controller_free_slot();
  if (slot < 0) return;  // only two CPC joysticks — ignore extra devices
  if (SDL_IsGamepad(id)) {
    SDL_Gamepad* gp = SDL_OpenGamepad(id);
    if (gp != nullptr) {
      gamepads[slot] = gp;
      device_instance[slot] = id;
      const char* name = SDL_GetGamepadNameForID(id);
      fprintf(stderr, "Opened gamepad in slot %d: %s\n", slot,
              name ? name : "(unknown)");
      return;
    }
    fprintf(stderr, "Failed to open gamepad %u: %s\n",
            static_cast<unsigned>(id), SDL_GetError());
  }
  SDL_Joystick* js = SDL_OpenJoystick(id);
  if (js != nullptr) {
    joysticks[slot] = js;
    device_instance[slot] = id;
    const char* name = SDL_GetJoystickNameForID(id);
    fprintf(stderr, "Opened joystick in slot %d: %s\n", slot,
            name ? name : "(unknown)");
  } else {
    fprintf(stderr, "Failed to open joystick %u: %s\n",
            static_cast<unsigned>(id), SDL_GetError());
  }
}
}  // namespace

// Close a device and free its slot, releasing any matrix bits it still held.
namespace {
void controller_close(SDL_JoystickID id) {
  int const slot = controller_slot_of_instance(id);
  if (slot < 0) return;
  if (gamepads[slot] != nullptr) {
    SDL_CloseGamepad(gamepads[slot]);
    gamepads[slot] = nullptr;
  }
  if (joysticks[slot] != nullptr) {
    SDL_CloseJoystick(joysticks[slot]);
    joysticks[slot] = nullptr;
  }
  device_instance[slot] = 0;
  // Release every direction/fire this slot could have been holding down,
  // except a key the other slot still holds (JoystickToKeys shares them).
  controller_held[slot] = 0;
  vjoy::VJoyKeys const all = controller_keys(slot, vjoy::VJOY_ALL);
  for (int i = 0; i < all.count; i++) {
    if (controller_key_still_held(all.keys[i])) continue;
    input_sink().key_direct(CPC.InputMapper->CPCscancodeFromCPCkey(all.keys[i]),
                            false, true);
  }
  fprintf(stderr, "Closed controller in slot %d\n", slot);
}

int joysticks_init() {
  if (CPC.joysticks == 0) {
    return 0;
  }

  // Disable HIDAPI drivers known to crash inside SDL3 during device
  // negotiation (null-deref in SetEnhancedReportHint / WriteSubcommand).
  // The standard system joystick driver still works for these devices.
  // Users can override with env vars (e.g. SDL_JOYSTICK_HIDAPI_SWITCH=1).
  SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_SWITCH, "0");
  SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_JOY_CONS, "0");
  SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_NINTENDO_CLASSIC, "0");

  // GAMEPAD implies JOYSTICK, but request both explicitly for clarity.
  if (!SDL_InitSubSystem(SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD)) {
    fprintf(stderr, "Failed to initialize joystick subsystem. Error: %s\n",
            SDL_GetError());
    return ERR_JOYSTICKS_INIT;
  }

  SDL_SetJoystickEventsEnabled(true);
  SDL_SetGamepadEventsEnabled(true);

  // Open whatever is already present.  SDL_GetJoysticks() lists every device
  // (gamepad-capable or not); controller_open() picks the right API per device.
  int nbJoysticks = 0;
  SDL_JoystickID* ids = SDL_GetJoysticks(&nbJoysticks);
  if (ids != nullptr) {
    for (int i = 0; i < nbJoysticks && controller_free_slot() >= 0; i++) {
      controller_open(ids[i]);
    }
    SDL_free(ids);
  }

  // Do NOT fail when nothing is plugged in — hotplug (SDL_EVENT_*_ADDED) will
  // pick devices up at runtime.
  if (device_instance[0] == 0 && device_instance[1] == 0) {
    fprintf(stderr, "No controller yet; hotplug enabled.\n");
  }
  return 0;
}
}  // namespace

// Gamepads and raw joysticks: hotplug, buttons and axes, for the local main
// loop and a --connect frontend's alike. What they press goes through
// controller_apply_bit(), hence the input sink (input_sink.h).
void koncpc_handle_controller_event(const SDL_Event& event) {
  switch (event.type) {
    // ── Hotplug ──────────────────────────────────────────────────────
    case SDL_EVENT_GAMEPAD_ADDED:
      controller_open(event.gdevice.which);
      break;
    case SDL_EVENT_GAMEPAD_REMOVED:
      controller_close(event.gdevice.which);
      break;
    case SDL_EVENT_JOYSTICK_ADDED:
      // Gamepad-capable devices are opened via GAMEPAD_ADDED (both events
      // fire for them); only take raw joysticks here.
      if (!SDL_IsGamepad(event.jdevice.which)) {
        controller_open(event.jdevice.which);
      }
      break;
    case SDL_EVENT_JOYSTICK_REMOVED:
      controller_close(event.jdevice.which);  // idempotent if already gone
      break;

    // ── High-level gamepad input (auto-mapped) ───────────────────────
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: {
      int const slot = controller_slot_of_instance(event.gbutton.which);
      if (slot < 0) break;
      bool const pressed = (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN);
      switch (event.gbutton.button) {
        case SDL_GAMEPAD_BUTTON_SOUTH:  // A -> Fire 1
          controller_apply_bit(slot, vjoy::VJOY_FIRE1, pressed);
          break;
        case SDL_GAMEPAD_BUTTON_EAST:  // B -> Fire 2
          controller_apply_bit(slot, vjoy::VJOY_FIRE2, pressed);
          break;
        case SDL_GAMEPAD_BUTTON_DPAD_UP:
          controller_apply_bit(slot, vjoy::VJOY_UP, pressed);
          break;
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN:
          controller_apply_bit(slot, vjoy::VJOY_DOWN, pressed);
          break;
        case SDL_GAMEPAD_BUTTON_DPAD_LEFT:
          controller_apply_bit(slot, vjoy::VJOY_LEFT, pressed);
          break;
        case SDL_GAMEPAD_BUTTON_DPAD_RIGHT:
          controller_apply_bit(slot, vjoy::VJOY_RIGHT, pressed);
          break;
        case SDL_GAMEPAD_BUTTON_START:
          if (pressed) controller_menu_button();
          break;
        default:
          break;
      }
    } break;

    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
      int const slot = controller_slot_of_instance(event.gaxis.which);
      if (slot < 0) break;
      Sint16 const v = event.gaxis.value;
      // Left stick past the threshold -> directions (opposite bit released
      // when centered — idempotent, no per-axis state needed).
      if (event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX) {
        controller_apply_bit(slot, vjoy::VJOY_LEFT,
                             v < -JOYSTICK_AXIS_THRESHOLD);
        controller_apply_bit(slot, vjoy::VJOY_RIGHT,
                             v > JOYSTICK_AXIS_THRESHOLD);
      } else if (event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY) {
        controller_apply_bit(slot, vjoy::VJOY_UP, v < -JOYSTICK_AXIS_THRESHOLD);
        controller_apply_bit(slot, vjoy::VJOY_DOWN,
                             v > JOYSTICK_AXIS_THRESHOLD);
      }
    } break;

    // ── Raw joystick fallback (non-gamepad devices only) ─────────────
    case SDL_EVENT_JOYSTICK_BUTTON_DOWN:
    case SDL_EVENT_JOYSTICK_BUTTON_UP: {
      int const slot = controller_slot_of_instance(event.jbutton.which);
      if (slot < 0 || joysticks[slot] == nullptr) break;  // gamepad-managed
      bool const pressed = (event.type == SDL_EVENT_JOYSTICK_BUTTON_DOWN);
      if (pressed && event.jbutton.button == CPC.joystick_menu_button) {
        controller_menu_button();
      } else if (pressed &&
                 event.jbutton.button == CPC.joystick_vkeyboard_button) {
        koncpc_menu_action(KONCPC_VKBD);
      } else if (event.jbutton.button == 0) {
        controller_apply_bit(slot, vjoy::VJOY_FIRE1, pressed);
      } else if (event.jbutton.button == 1) {
        controller_apply_bit(slot, vjoy::VJOY_FIRE2, pressed);
      }
    } break;

    case SDL_EVENT_JOYSTICK_AXIS_MOTION: {
      int const slot = controller_slot_of_instance(event.jaxis.which);
      if (slot < 0 || joysticks[slot] == nullptr) break;  // gamepad-managed
      Sint16 const v = event.jaxis.value;
      if (event.jaxis.axis == 0) {  // X
        controller_apply_bit(slot, vjoy::VJOY_LEFT,
                             v < -JOYSTICK_AXIS_THRESHOLD);
        controller_apply_bit(slot, vjoy::VJOY_RIGHT,
                             v > JOYSTICK_AXIS_THRESHOLD);
      } else if (event.jaxis.axis == 1) {  // Y
        controller_apply_bit(slot, vjoy::VJOY_UP, v < -JOYSTICK_AXIS_THRESHOLD);
        controller_apply_bit(slot, vjoy::VJOY_DOWN,
                             v > JOYSTICK_AXIS_THRESHOLD);
      }
    } break;
    default:
      break;
  }
}

namespace {
void joysticks_shutdown() {
  for (int i = 0; i < MAX_NB_JOYSTICKS; i++) {
    if (gamepads[i] != nullptr) {
      SDL_CloseGamepad(gamepads[i]);
      gamepads[i] = nullptr;
    }
    if (joysticks[i] != nullptr) {
      SDL_CloseJoystick(joysticks[i]);
      joysticks[i] = nullptr;
    }
    device_instance[i] = 0;
  }
  SDL_QuitSubSystem(SDL_INIT_GAMEPAD | SDL_INIT_JOYSTICK);
}
}  // namespace

bool koncpc_apply_joysticks_setting() {
  if (CPC.joysticks != 0) return joysticks_init() == 0;
  controller_release_all();
  joysticks_shutdown();
  return true;
}
#endif  // KONCPC_SDL: controllers

namespace {
// The frame deadline itself lives in the bridge's pacer
// (subcycle_bridge_frame); this only restarts the 1-second FPS sample window.
void update_timings() {
  perfFreq = host_perf_frequency();
  perfTicksTargetFPS = host_perf_counter() + perfFreq;  // 1 s from now
  LOG_VERBOSE("Timing: perfFreq=" << perfFreq);
}
}  // namespace

void update_cpc_speed() { subcycle_bridge_set_speed(CPC.speed); }

namespace {
// The running bundle's Contents/Resources, when this binary runs from a
// macOS .app that ships a koncepcja.cfg; empty everywhere else.
std::string bundle_resources_dir() {
#ifdef __APPLE__
  if (binPath.empty()) return {};
  std::error_code ec;
  const std::filesystem::path dir =
      (binPath / ".." / "Resources").lexically_normal();
  if (std::filesystem::exists(dir / "koncepcja.cfg", ec)) return dir.string();
#endif
  return {};
}

// Where the package put the koncepcja.cfg it ships, which an update replaces:
// the bundle's Resources on a Mac, the program's own folder on Windows. Empty
// elsewhere, and without such a file.
std::string shipped_config_dir() {
#ifdef _WIN32
  std::error_code ec;
  if (binPath.empty() ||
      !std::filesystem::exists(binPath / "koncepcja.cfg", ec))
    return {};
  return binPath.string();
#else
  return bundle_resources_dir();
#endif
}

std::string profile_config_path() {
#ifdef _WIN32
  const std::string windows = config_windows_profile_path(getenv("APPDATA"));
  if (!windows.empty()) return windows;
#endif
  return config_profile_path(getenv("XDG_CONFIG_HOME"), getenv("HOME"));
}

std::string home_dir() {
  const char* home = getenv("HOME");
  return home != nullptr ? home : "";
}

// Where a bundled Mac app keeps the user's files (save states, screenshots,
// the printer file); empty when this binary is not in a bundle.
std::string bundle_user_data_dir() {
  if (bundle_resources_dir().empty()) return {};
  return macos_user_data_dir(getenv("HOME"));
}

BundleMigration g_bundle_migration;

void log_bundle_moves(const UserFileMoves& report) {
  for (const std::string& m : report.moved) {
    LOG_INFO("Moved out of the app bundle: " << m);
  }
  for (const std::string& k : report.kept) {
    LOG_WARNING(
        "Left in the app bundle (the destination already exists; an "
        "update will delete it): "
        << k);
  }
  for (const std::string& f : report.failed) {
    LOG_ERROR("Could not move out of the app bundle: " << f);
  }
}
}  // namespace

std::string koncpc_pref_dir() {
#ifdef KONCPC_SDL
  if (char* pref = SDL_GetPrefPath("konCePCja", "konCePCja")) {
    std::string dir = pref;
    SDL_free(pref);
    return dir;
  }
#endif
  return {};
}

std::string getConfigurationFilename() {
  int const mode = R_OK;

  const char* PATH_OK = "";

  std::string binPathStr;
  try {
    binPathStr = binPath.string();
  } catch (const std::system_error&) {  // Windows: not in our code page
    LOG_ERROR("The program's folder has a name that cannot be used here");
  }
  // The user's profile outranks whatever koncepcja.cfg the working directory
  // happens to hold: a debug-style build run from a source checkout used the
  // checkout's untracked file — months of stale values nobody could see from
  // inside the app — ahead of the config the user actually maintains
  // (beads-825s). A checkout-local file is now the fallback for a machine
  // with no profile config, or an explicit choice via -c.
  std::vector<std::pair<const char*, std::string>> const configPaths = {
      {PATH_OK, args.cfgFilePath},  // First look in any user supplied
                                    // configuration file path
      {getenv("XDG_CONFIG_HOME"), "/koncepcja/koncepcja.cfg"},
      {getenv("HOME"), "/.config/koncepcja/koncepcja.cfg"},
      {getenv("XDG_CONFIG_HOME"), "/koncepcja.cfg"},  // legacy flat paths
      {getenv("HOME"), "/.config/koncepcja.cfg"},
      {getenv("HOME"), "/.koncepcja.cfg"},
#ifdef _WIN32
      {getenv("APPDATA"), "/konCePCja/koncepcja.cfg"},
#endif
      {chAppPath,
       "/koncepcja.cfg"},  // koncepcja.cfg in the current working directory
      {binPathStr.c_str(),
       "/koncepcja.cfg"},  // koncepcja.cfg next to the binary (Finder launch)
      {DESTDIR, "/etc/koncepcja.cfg"},
      // binPathStr, not binPath.string().c_str(): that temporary is gone by
      // the time the list is read, and the bundled app then found no config
      // and no ROMs (beads-7f0u).
      {binPathStr.c_str(),
       "/../Resources/koncepcja.cfg"},  // To find the configuration from the
                                        // bundle on MacOS
  };

  for (const auto& p : configPaths) {
    // Skip paths using getenv if it returned NULL (i.e environment variable not
    // defined)
    if (!p.first) continue;
    std::string s = std::string(p.first) + p.second;
    if (access(s.c_str(), mode) == 0) {
      // Write the whole line under the log lock so scripts can read the path.
      log_write_line(std::cout, "Using configuration file: " + s + "\n");
      // When config is found relative to the binary (not CWD), change
      // to the binary dir so relative paths in the config resolve correctly.
      // This handles Finder double-click (CWD=~) and macOS bundles.
      if (s == binPathStr + "/koncepcja.cfg") {
        std::filesystem::current_path(binPath);
        snprintf(chAppPath, sizeof(chAppPath), "%s", binPath.string().c_str());
      } else if (p.second == "/../Resources/koncepcja.cfg") {
        std::filesystem::current_path(binPath);
      } else if ((p.second == "/koncepcja/koncepcja.cfg" ||
                  p.second == "/.config/koncepcja/koncepcja.cfg") &&
                 !bundle_resources_dir().empty()) {
        // A profile config, read by a binary inside a macOS .app: the
        // first save copied it from the bundle (koncpc_config_write_path),
        // so its paths ("../Resources/rom") are relative to Contents/MacOS,
        // as the bundle file's are. A Finder launch starts in "/", where no
        // relative path would work anyway.
        std::filesystem::current_path(binPath);
      }
#ifdef _WIN32
      if (s == profile_config_path() && !binPath.empty()) {
        // Copied from beside the program by the first save, so its relative
        // paths ("rom") are relative to the program's folder.
        std::filesystem::current_path(binPath);
        snprintf(chAppPath, sizeof(chAppPath), "%s", binPathStr.c_str());
      }
#endif
      return s;
    }
  }

  log_write_line(std::cout,
                 "No valid configuration file found, using empty config.\n");
  return "";
}

const std::string& koncpc_config_file() { return g_config_file; }

namespace {
bool is_shipped_template(const std::string& path) {
  return config_save_path(path, shipped_config_dir(), profile_config_path()) !=
         path;
}
}  // namespace

std::string koncpc_config_save_target(const std::string& path) {
  // A session started with -c saves to that file, also when it was not there
  // and the settings were read from another one.
  const std::string& named = args.cfgFilePath;
#ifdef _WIN32
  // In place, also beside the program: that is how a copy on a USB stick
  // keeps its settings with it.
  if (!named.empty()) return named;
#endif
  std::string profile = profile_config_path();
  if (!named.empty())
    return config_save_path(named, shipped_config_dir(), profile);
  if (is_shipped_template(path)) return profile;
#ifdef _WIN32
  // A copy under %APPDATA% would never be read: the next start finds this
  // one first.
  if (!config_windows_profile_path(getenv("APPDATA")).empty() &&
      config_is_read_before_appdata(path, getenv("XDG_CONFIG_HOME"),
                                    getenv("HOME")))
    return path;
#endif
  // The order is right: `path` is what was loaded.
  // NOLINTNEXTLINE(readability-suspicious-call-argument)
  return config_writable_save_path(path, profile, [](const std::string& p) {
    // A file deleted since it was read is not read-only: the save makes it.
    return access(p.c_str(), F_OK) == 0 && access(p.c_str(), W_OK) != 0;
  });
}

namespace {
// Copies the configuration `from` to the new file `to`, whole or not at all: a
// piece of one would outrank the original on the next start. With
// `absolute_paths`, its relative paths, which this session reads against its
// working folder, hold wherever the program is started from.
bool copy_config(const std::string& from, const std::string& to,
                 bool absolute_paths) {
  std::vector<uint8_t> bytes;
  if (!disc_read_file(from, bytes)) return false;
  if (!absolute_paths) return disc_replace_file(to, bytes);
  std::error_code ec;
  const std::filesystem::path base = std::filesystem::current_path(ec);
  if (ec) {
    LOG_ERROR("Could not read the working folder: " << ec.message());
    return false;
  }
  config::Config conf;
  conf.parseString(std::string(bytes.begin(), bytes.end()));
  const config::ConfigMap values = conf.parsedValues();
  for (const auto& [section, items] : values) {
    for (const auto& [key, value] : items) {
      if (config_key_is_path(section, key) && !value.empty() &&
          value[0] != '~') {
        conf.setStringValue(section, key, koncpc_launch_path(value, base));
      }
    }
  }
  return conf.saveToFile(to);
}
}  // namespace

bool copy_config_sidecars(const std::filesystem::path& from,
                          const std::filesystem::path& to) {
  namespace fs = std::filesystem;
  std::error_code ec;
  const auto copy_one = [&](const fs::path& src, const fs::path& dst) {
    const auto status = fs::symlink_status(dst, ec);
    if (fs::exists(status)) return fs::is_regular_file(status);
    if (status.type() != fs::file_type::not_found) return false;
    std::vector<uint8_t> bytes;
    if (!disc_read_file(src.string(), bytes)) return false;
    // Create exclusively. Only a file we created may be removed on a short
    // write. A partial layout must never count as a successful earlier copy.
    FILE* out = fopen(dst.string().c_str(), "wbx");
    if (out == nullptr) return false;
    const bool whole = bytes.empty() || fwrite(bytes.data(), 1, bytes.size(),
                                               out) == bytes.size();
    if (fclose(out) == 0 && whole) return true;
    fs::remove(dst, ec);
    return false;
  };
  const auto ini = fs::status(from / "imgui.ini", ec);
  if (ini.type() != fs::file_type::not_found &&
      (!fs::is_regular_file(ini) ||
       !copy_one(from / "imgui.ini", to / "imgui.ini")))
    return false;
  const auto layouts = from / "layouts";
  const auto status = fs::status(layouts, ec);
  if (status.type() == fs::file_type::not_found) return true;
  if (!fs::is_directory(status)) return false;
  fs::create_directories(to / "layouts", ec);
  if (ec) return false;
  for (fs::recursive_directory_iterator it(layouts, ec), end; !ec && it != end;
       it.increment(ec)) {
    const fs::path dst = to / it->path().lexically_relative(from);
    const auto entry = it->symlink_status(ec);
    if (ec) return false;
    if (fs::is_directory(entry)) {
      fs::create_directories(dst, ec);
      if (ec) return false;
    } else if (!fs::is_regular_file(entry) || !copy_one(it->path(), dst)) {
      return false;
    }
  }
  return !ec;
}

namespace {
bool prepare_config_sidecars(const std::string& cfg,
                             const std::string& target) {
  if (cfg.empty() || target == cfg) return true;
#ifndef _WIN32
  // Bundle migration handles these. A new -c file is a separate choice.
  if (!args.cfgFilePath.empty() || is_shipped_template(cfg)) return true;
#endif
  if (copy_config_sidecars(std::filesystem::path(cfg).parent_path(),
                           std::filesystem::path(target).parent_path()))
    return true;
  LOG_ERROR("Cannot copy window layouts from beside '" << cfg << "' to beside '"
                                                       << target << "'");
  return false;
}
}  // namespace

std::string koncpc_config_write_path(const std::string& path) {
  std::string target = koncpc_config_save_target(path);
  if (target == path) return path;
  namespace fs = std::filesystem;
  std::error_code ec;
  const bool is_new = !fs::exists(target, ec);
  if (is_new) {
    const fs::path dir = fs::path(target).parent_path();
    if (!dir.empty()) fs::create_directories(dir, ec);
  }
  // With no configuration read there is nothing to copy: the save writes a
  // new file.
  if (is_new && !path.empty()) {
    // Publishing the profile first would hide the original layouts on restart.
    if (!prepare_config_sidecars(path, target)) return {};
    // The file read is the template: comments, keys this build does not
    // set and the bundle's relative paths all carry over, and the save then
    // edits the copy (saveConfiguration() reads before it writes).
    // It is a new file, so not read-only when the original is.
    if (ec ||
        !copy_config(path, target,
                     !args.cfgFilePath.empty() || !is_shipped_template(path))) {
      if (!args.cfgFilePath.empty()) {
        LOG_ERROR("Could not copy the configuration to '" << target << "'");
        return target;  // never into a file the user did not name
      }
      LOG_ERROR("Could not copy the configuration to '"
                << target << "'; saving to '" << path << "'");
      return path;
    }
    LOG_INFO("Configuration copied to '" << target << "'");
  }
  return target;
}

std::string koncpc_config_sidecar_file() {
  std::string cfg = getConfigurationFilename();
  std::string target = koncpc_config_save_target(cfg);
  if (target != cfg) {
    std::error_code ec;
    std::filesystem::create_directories(
        std::filesystem::path(target).parent_path(), ec);
    if (!prepare_config_sidecars(cfg, target)) return cfg;
  }
  return target;
}

namespace {
// Opens the images the config names that are not open yet.
bool open_ide_images(const t_DeviceConfig& d, std::string& failed) {
  bool ok = true;
  auto const open_one = [&](int drive, const IDE_Device& dev,
                            const std::string& path) {
    if (path.empty() || (dev.present && dev.image_path == path)) return;
    // An empty file is no drive to the CPC.
    if (symbiface_ide_attach(drive, path) && dev.total_sectors > 0) return;
    ok = false;
    failed = path;
  };
  open_one(0, g_symbiface.ide_master, d.ide_master);
  open_one(1, g_symbiface.ide_slave, d.ide_slave);
  return ok;
}
}  // namespace

bool koncpc_mount_ide_images(std::string& failed) {
  bool const opened = open_ide_images(CPC.devices, failed);
  bool fitted = true;
  if (cpc_with_machine_held([&fitted, &failed] {
        fitted = subcycle_bridge_attach_ide(failed);
        return 0;
      }) != 0) {
    failed = "the hard disc images";
    return false;
  }
  return opened && fitted;
}

void apply_device_config(const t_CPC& CPC) {
  const t_DeviceConfig& d = CPC.devices;
  g_silicon_disc.enabled = d.silicon_disc;
  if (g_silicon_disc.enabled) {
    silicon_disc_init(g_silicon_disc);
  }
  g_amdrum.enabled = d.amdrum;
  auto output = g_drive_sounds.output;
  output.disk_enabled = d.disk_sounds;
  output.tape_enabled = d.tape_sounds;
  drive_sounds_set_output(output);
  g_smartwatch.enabled = d.smartwatch;
  g_amx_mouse.enabled = d.amx_mouse;
  g_symbiface.enabled = d.symbiface;
  if (g_symbiface.enabled) {
    std::string failed;  // symbiface_ide_attach() logs it
    open_ide_images(d, failed);
  }
  g_serial_interface.set_config(d.serial);
  g_serial_interface.apply_config();
}

namespace {
// The Silicon Disc's battery is a file beside the configuration this session
// saves to, or in the preferences folder when that one takes no file.
void keep_silicon_disc_beside_config() {
  const std::string config = koncpc_config_save_target(g_config_file);
  if (config.empty()) return;
  std::filesystem::path beside = std::filesystem::path(config).parent_path();
  if (beside.empty()) beside = ".";
  const std::string dir = writable_dir_or(beside.string(), koncpc_pref_dir);
  if (dir.empty()) return;
  namespace fs = std::filesystem;
  const char* const name = "silicon-disc.ksdx";
  const fs::path kept = fs::absolute(dir) / name;
  if (config == profile_config_path()) {
    // The disc of a configuration that is saved here now was beside that
    // one, or in the preferences folder when that took no file (/etc).
    std::vector<fs::path> places;
    if (!g_config_file.empty())
      places.push_back(fs::path(g_config_file).parent_path());
    places.emplace_back(koncpc_pref_dir());
    silicon_disc_adopt(places, name, kept);
    return;
  }
  silicon_disc_keep_in(kept.string());
}
}  // namespace

void capture_device_config(t_CPC& CPC) {
  t_DeviceConfig& d = CPC.devices;
  d.silicon_disc = g_silicon_disc.enabled;
  d.amdrum = g_amdrum.enabled;
  d.disk_sounds = g_drive_sounds.output.disk_enabled;
  d.tape_sounds = g_drive_sounds.output.tape_enabled;
  d.smartwatch = g_smartwatch.enabled;
  d.amx_mouse = g_amx_mouse.enabled;
  d.symbiface = g_symbiface.enabled;
  // The configured images are only mounted while the Symbiface is on; with it
  // off, with the board switched on at runtime, or after a mount that failed
  // (symbiface_ide_attach() detaches first, so the live path is left empty)
  // there is no live path to copy, and copying the empty one would erase the
  // user's image choice on the next save. `present` is set only after the
  // image really opened, so it is the flag that matches the intent.
  if (g_symbiface.ide_master.present)
    d.ide_master = g_symbiface.ide_master.image_path;
  if (g_symbiface.ide_slave.present)
    d.ide_slave = g_symbiface.ide_slave.image_path;
  d.serial = g_serial_interface.get_config();
}

bool koncpc_save_live_configuration(const std::string& path,
                                    const SerialConfig* serial_override,
                                    const ConfigIntent* intent) {
  // Same serialization as the intent-preserving path; recursive because that
  // path calls this one while holding the mutex.
  std::scoped_lock const save_lock(g_config_save_mutex);
  capture_device_config(CPC);
  if (serial_override != nullptr) CPC.devices.serial = *serial_override;
  const std::string target = koncpc_config_write_path(path);
  if (target.empty() || !saveConfiguration(CPC, target, intent)) return false;
  // Until the first successful write, a session that loaded no file still
  // has none to show in Settings or publish to IPC.
  if (g_config_file != target &&
      (g_config_file.empty() || g_config_file == path)) {
    g_config_file = target;
    ipc_publish_config_file(target);
  }
  return true;
}

namespace {
// The settings loadConfiguration() reads and saveConfiguration() writes the
// same way, each on one line: a key is read there and written here, or it is in
// neither. What needs code of its own (an enum, a mask, a value kept outside
// t_CPC, a numbered list) is written out in the two functions.
struct Limits {
  enum class Kind : std::uint8_t {
    Any,    // as it stands
    Flag,   // bit 0: any even value reads as off
    Range,  // the default when it is outside lo..hi, negatives included
  };
  Kind kind = Kind::Any;
  int lo = 0;
  int hi = 0;
};

struct NumberSetting {
  const char* section;
  const char* key;
  int fallback;
  Limits limits;
  // A bool is 0 or 1 in the file.
  std::variant<int*, unsigned int*, std::uint16_t*, bool*> value;
};

struct TextSetting {
  const char* section;
  const char* key;
  std::string fallback;
  // A path: "~/" is the home directory, and a folder inside the app bundle is
  // moved out of it (read_path()).
  bool path;
  std::string* value;
};

std::vector<NumberSetting> number_settings(t_CPC& cpc) {
  constexpr Limits any{};
  constexpr Limits flag{Limits::Kind::Flag};
  auto const range = [](int lo, int hi) {
    return Limits{Limits::Kind::Range, lo, hi};
  };
  return {
      {"system", "model", 2, range(0, 3), &cpc.model},
      {"system", "crtc_type", -1, range(-1, 3), &cpc.crtc_type},
      {"system", "speed", DEF_SPEED_SETTING,
       range(MIN_SPEED_SETTING, MAX_SPEED_SETTING), &cpc.speed},
      {"system", "limit_speed", 1, flag, &cpc.limit_speed},
      {"system", "frameskip", 0, flag, &cpc.frameskip},
      {"system", "auto_pause", 1, flag, &cpc.auto_pause},
      {"system", "boot_time", 5, range(0, 30000), &cpc.boot_time},
      {"system", "mf2", 0, flag, &cpc.mf2},
      {"system", "keyboard", 0, range(0, MAX_ROM_MODS), &cpc.keyboard},
      {"system", "joysticks", 1, flag, &cpc.joysticks},
      // Battery-backed 256K RAM (banks 4-7).
      {"system", "silicon_disc", 0, any, &cpc.devices.silicon_disc},
      {"system", "smartwatch", 0, flag, &cpc.devices.smartwatch},
      {"system", "picogx", 0, flag, &cpc.devices.picogx},
      {"system", "picogx_busy_ms", 100, any, &cpc.devices.picogx_busy_ms},

      // Default 1x (index 1). NOTE: scr_scale indexes sf[]={0,1,1.5,2,3}, so
      // "2" means 1.5x, not 2x — the old default started every fresh launch
      // at 1.5x.
      {"video", "scr_scale", 1, range(0, 4), &cpc.scr_scale},
      {"video", "scr_preserve_aspect_ratio", 1, any,
       &cpc.scr_preserve_aspect_ratio},
      {"video", "scr_crt_aspect", 1, any, &cpc.scr_crt_aspect},
      {"video", "vsync", 1, any, &cpc.scr_vsync},
      {"video", "scr_oglscanlines", 30, range(0, 100), &cpc.scr_oglscanlines},
      {"video", "scr_scanlines", 0, flag, &cpc.scr_scanlines},
      {"video", "scr_fps", 0, flag, &cpc.scr_fps},
      {"video", "scr_tube", 0, flag, &cpc.scr_tube},
      {"video", "scr_intensity", 10, range(5, 15), &cpc.scr_intensity},
      // Bounded like the neighbouring keys: a corrupt or hand-edited value must
      // not produce a window that cannot be resized back.  0 means "derive".
      {"video", "win_w", 0, range(0, 16384), &cpc.win_w},
      {"video", "win_h", 0, range(0, 16384), &cpc.win_h},
      {"video", "scr_green_mode", 0, flag, &cpc.scr_green_mode},
      {"video", "scr_green_blue_percent", 0, any, &cpc.scr_green_blue_percent},

      {"sound", "enabled", 1, flag, &cpc.snd_enabled},
      {"sound", "playback_rate", 2, range(0, MAX_FREQ_ENTRIES - 1),
       &cpc.snd_playback_rate},
      {"sound", "bits", 1, flag, &cpc.snd_bits},
      {"sound", "stereo", 1, flag, &cpc.snd_stereo},
      {"sound", "volume", 80, range(0, 100), &cpc.snd_volume},
      {"sound", "stereo_width", 100, range(0, 100), &cpc.snd_stereo_width},
      {"sound", "channel_b", 45, range(40, 100), &cpc.snd_channel_b},
      {"sound", "pp_device", 0, flag, &cpc.snd_pp_device},
      {"sound", "amdrum", 0, flag, &cpc.devices.amdrum},
      {"sound", "disk_sounds", 0, flag, &cpc.devices.disk_sounds},
      {"sound", "tape_sounds", 0, flag, &cpc.devices.tape_sounds},

      {"input", "amx_mouse", 0, flag, &cpc.devices.amx_mouse},
      // Cmd/Ctrl+K/O/S as host chords (host_chords.h); 0 gives Ctrl+K/O/S back
      // to the CPC on Linux/Windows (CP/M software uses them).
      {"input", "host_chords", 1, flag, &cpc.host_chords},

      {"peripheral", "symbiface", 0, flag, &cpc.devices.symbiface},
      {"peripheral", "m4_http_port", 8080, any, &cpc.m4_http_port},
      {"ipc", "binary_port_enabled", 1, flag, &cpc.binary_port_enabled},
      {"peripheral", "serial_enabled", 0, any, &cpc.devices.serial.enabled},
      {"peripheral", "serial_tcp_port", 23, any, &cpc.devices.serial.tcp_port},
      {"peripheral", "serial_baud", 9600, any, &cpc.devices.serial.baud_rate},
  };
}

// `app` is the folder the paths default to.
std::vector<TextSetting> text_settings(t_CPC& cpc, const std::string& app) {
  return {
      {"system", "resources_path", app + "/resources", true,
       &cpc.resources_path},
      {"file", "snap_path", app + "/snap/", true, &cpc.snap_path},
      {"file", "cart_path", app + "/cart/", true, &cpc.cart_path},
      {"file", "dsk_path", app + "/disk/", true, &cpc.dsk_path},
      {"file", "tape_path", app + "/tape/", true, &cpc.tape_path},
      {"file", "printer_file", app + "/printer.dat", true, &cpc.printer_file},
      {"file", "sdump_dir", app + "/screenshots", true, &cpc.sdump_dir},
      {"rom", "rom_path", app + "/rom/", true, &cpc.rom_path},
      {"rom", "rom_mf2", "", false, &cpc.rom_mf2},
      {"control", "kbd_layout", "keymap_us.map", false, &cpc.kbd_layout},
      {"updates", "skipped", "", false, &cpc.updates.skipped},
      {"peripheral", "m4_bind_ip", "127.0.0.1", false, &cpc.m4_bind_ip},
      {"peripheral", "ide_master", "", false, &cpc.devices.ide_master},
      {"peripheral", "ide_slave", "", false, &cpc.devices.ide_slave},
      {"peripheral", "serial_input_file", "", false,
       &cpc.devices.serial.input_file},
      {"peripheral", "serial_output_file", "", false,
       &cpc.devices.serial.output_file},
      {"peripheral", "serial_device", "", false,
       &cpc.devices.serial.device_path},
      {"peripheral", "serial_tcp_host", "127.0.0.1", false,
       &cpc.devices.serial.tcp_host},
  };
}

// The Recent lists: "<key>_00" to "<key>_09" in [file].
struct RecentList {
  const char* key;
  std::vector<std::string> t_CPC::* files;
};
constexpr RecentList kRecentLists[] = {
    {"mru_disk", &t_CPC::mru_disks},
    {"mru_tape", &t_CPC::mru_tapes},
    {"mru_snap", &t_CPC::mru_snaps},
    {"mru_cart", &t_CPC::mru_carts},
};
std::string recent_key(const RecentList& list, int i) {
  char key[16];
  snprintf(key, sizeof(key), "%s_%02d", list.key, i);
  return key;
}

// The [rom] key of a ROM slot: "slot07".
std::string rom_slot_key(int slot) {
  return (slot < 10 ? "slot0" : "slot") + std::to_string(slot);
}
}  // namespace

void loadConfiguration(t_CPC& CPC, const std::string& configFilename) {
  config::Config conf;
  conf.parseFile(configFilename);
  g_config_baseline = conf.parsedValues();
  g_launch_folder_defaults.clear();
  // Which file this session runs on is otherwise invisible from inside the
  // app; the Settings dialog and `config get file` show it.
  g_config_file = configFilename;
  ipc_publish_config_file(configFilename);
  conf.setOverrides(args.cfgOverrides);

  // A path key's value: "~/" is the home directory, and in a macOS bundle a
  // folder the program writes to is moved out of the bundle, which every
  // update replaces (config_location.h). The save then writes the new value.
  const std::string home = home_dir();
  const std::string bundle = bundle_resources_dir();
  const std::string user_dir = bundle_user_data_dir();
  std::error_code cwd_error;
  const auto cwd = bundle.empty() ? std::filesystem::path{}
                                  : std::filesystem::current_path(cwd_error);
  std::vector<BundleSettingMove> bundle_moves;
  const auto read_path = [&](const char* section, const char* key,
                             const std::string& fallback) {
    const std::string value =
        config_expand_home(conf.getStringValue(section, key, fallback), home);
    std::string moved = config_relocate_out_of_bundle(section, key, value,
                                                      bundle, user_dir, cwd);
    if (moved != value) {
      // Inspect these paths together with the legacy 6.10 folders.
      bundle_moves.push_back(
          {bundle_disk_path(value, bundle, cwd), moved, key});
      LOG_INFO(section << "." << key << ": '" << value
                       << "' is inside the app bundle; using '" << moved
                       << "'");
    }
    return moved;
  };

  // Limits::Kind::Flag and Range.
  const auto read_flag = [&conf](const char* sect, const char* key, int def) {
    return conf.getIntValue(sect, key, def) & 1;
  };
  const auto read_clamped = [&conf](const char* sect, const char* key, int def,
                                    int lo, int hi) {
    const int v = conf.getIntValue(sect, key, def);
    if (v >= lo && v <= hi) return v;
    LOG_WARNING(sect << "." << key << "=" << v << " is not in " << lo << ".."
                     << hi << "; using " << def);
    return def;
  };

  for (const NumberSetting& n : number_settings(CPC)) {
    int v = 0;
    switch (n.limits.kind) {
      case Limits::Kind::Any:
        v = conf.getIntValue(n.section, n.key, n.fallback);
        break;
      case Limits::Kind::Flag:
        v = read_flag(n.section, n.key, n.fallback);
        break;
      case Limits::Kind::Range:
        v = read_clamped(n.section, n.key, n.fallback, n.limits.lo,
                         n.limits.hi);
        break;
    }
    std::visit(
        [v](auto* value) {
          *value = static_cast<std::remove_pointer_t<decltype(value)>>(v);
        },
        n.value);
  }
  for (const TextSetting& t : text_settings(CPC, chAppPath)) {
    *t.value = t.path ? read_path(t.section, t.key, t.fallback)
                      : conf.getStringValue(t.section, t.key, t.fallback);
    // Not one moved out of a macOS bundle: that is no launch folder.
    if (t.path && *t.value == t.fallback)
      g_launch_folder_defaults[t.section][t.key] = *t.value;
  }
  const auto profile_dir =
      bundle.empty()
          ? std::string()
          : std::filesystem::path(profile_config_path()).parent_path().string();
  // What stays where it is: nothing these name may be moved away.
  std::vector<BundleSettingInPlace> in_place;
  if (!bundle.empty()) {
    const auto stays = [&](const std::string& name,
                           const std::filesystem::path& dir,
                           const std::string& value) {
      if (!value.empty()) in_place.push_back({name, cwd / dir / value});
    };
    stays("system.resources_path", {}, CPC.resources_path);
    stays("rom.rom_path", {}, CPC.rom_path);
    stays("rom.rom_mf2", CPC.rom_path, CPC.rom_mf2);
    for (int slot = 0; slot < MAX_ROM_SLOTS; slot++) {
      const std::string key = rom_slot_key(slot);
      stays("rom." + key, CPC.rom_path, conf.getStringValue("rom", key, ""));
    }
    for (const char* key : {"ide_master", "ide_slave", "m4_sd_path",
                            "serial_input_file", "serial_output_file"}) {
      stays(std::string("peripheral.") + key, {},
            conf.getStringValue("peripheral", key, ""));
    }
  }
  for (const auto& report :
       migrate_bundle_settings(std::move(bundle_moves), bundle, user_dir,
                               g_bundle_migration, profile_dir, in_place)) {
    log_bundle_moves(report);
  }
  CPC.current_snap_path = CPC.snap_path;
  CPC.current_cart_path = CPC.cart_path;
  CPC.current_dsk_path = CPC.dsk_path;
  CPC.current_tape_path = CPC.tape_path;

  CPC.jumpers = conf.getIntValue("system", "jumpers", 0x1e) &
                0x1e;  // OEM is Amstrad, video refresh is 50Hz
  CPC.ram_size = conf.getIntValue("system", "ram_size", 128);
  asic_set_dma_psg_restore(conf.getIntValue("asic", "dma_psg_restore", 1));
  {
    const std::string fill = conf.getStringValue("system", "ram_fill", "0");
    if (const auto parsed = ram_fill_parse(fill)) {
      g_ram_fill = *parsed;
    } else {
      LOG_WARNING("system.ram_fill=" << fill
                                     << " is not understood; using 0 (RAM "
                                        "starts zeroed). Expected a byte (255 "
                                        "or 0xFF), aa55, rand:<seed> or "
                                        "sparse:<seed>[:<per mille>]");
      g_ram_fill = RamFill{};
    }
  }
  if (!is_valid_ram_size(CPC.ram_size)) {
    CPC.ram_size = 128;  // default to 128KB
  }
  if ((CPC.model >= 2) && (CPC.ram_size < 128)) {
    CPC.ram_size = 128;  // minimum RAM size for CPC 6128 is 128KB
    // Raised for a model of this run only, so the RAM is too: as an override
    // it is not written to the configuration.
    auto const system = args.cfgOverrides.find("system");
    if (system != args.cfgOverrides.end() && system->second.count("model") != 0)
      system->second["ram_size"] = "128";
  }

  CPC.printer = read_flag("system", "printer", 0);

  // The sub-cycle board scans the keyboard matrix per-cycle, so a Direct
  // release can drop a key pressed after the frame-start snapshot but before
  // its row is scanned; BufferedUntilRead holds each key until the firmware
  // actually reads its row. An explicit value in the config or a
  // `-O system.keyboard_support_mode=N` override always wins (getIntValue
  // only returns the default when the key is absent).
  const int ksm_default =
      static_cast<int>(KeyboardSupportMode::BufferedUntilRead);
  int ksm = conf.getIntValue("system", "keyboard_support_mode", ksm_default);
  if (ksm < 0 || ksm >= static_cast<int>(KeyboardSupportMode::Last)) {
    ksm = ksm_default;
  }
  CPC.keyboard_support_mode = static_cast<KeyboardSupportMode>(ksm);

  {
    int joy_emu_val = conf.getIntValue("system", "joystick_emulation", 0);
    if (joy_emu_val < 0 ||
        joy_emu_val >= static_cast<int>(JoystickEmulation::Last)) {
      LOG_WARNING("Invalid joystick_emulation value "
                  << joy_emu_val << " in configuration. Defaulting to 'off'.");
      joy_emu_val = static_cast<int>(JoystickEmulation::None);
    }
    CPC.joystick_emulation = static_cast<JoystickEmulation>(joy_emu_val);
  }
  {
    // Which CPC keys a stick presses in JoystickToKeys mode. Any name from
    // the keyboard layout's CPC key table works (the same names the .map
    // layout files use).
    for (int i = 0; i < 6; ++i) {
      std::string const name = conf.getStringValue("system", kJoyToKeySlots[i],
                                                   kJoyToKeyDefaults[i]);
      int key = InputMapper::CPCkeyFromName(name);
      // The name table also holds the emulator commands (KONCPC_*); a stick
      // can only press a CPC key.
      if (!isCPCKey(key)) {
        LOG_WARNING("'" << name << "' is not a CPC key name, for system."
                        << kJoyToKeySlots[i] << "; using "
                        << kJoyToKeyDefaults[i]);
        key = InputMapper::CPCkeyFromName(kJoyToKeyDefaults[i]);
      }
      if (isCPCKey(key)) CPC.joy_to_keys[i] = key;
    }
  }
  // Counted from 1 in the file; 0 is no button (it wraps to one no pad has).
  CPC.joystick_menu_button =
      read_clamped("system", "joystick_menu_button", 9, 0, 256) - 1;
  CPC.joystick_vkeyboard_button =
      read_clamped("system", "joystick_vkeyboard_button", 10, 0, 256) - 1;

  g_trace_default_size = std::clamp(
      conf.getIntValue("devtools", "trace_buffer_size", 65536), 1, 16777216);

  {
    int const wl = conf.getIntValue("ui", "workspace_layout", 0);
    CPC.workspace_layout = (wl == 1) ? t_CPC::WorkspaceLayoutMode::Docked
                                     : t_CPC::WorkspaceLayoutMode::Classic;
    int const ss = conf.getIntValue("ui", "cpc_screen_scale", 0);
    CPC.cpc_screen_scale = (ss >= 0 && ss <= 3)
                               ? static_cast<t_CPC::ScreenScale>(ss)
                               : t_CPC::ScreenScale::Fit;
  }

  CPC.ui_text_size = static_cast<unsigned>(
      std::clamp(conf.getIntValue("video", "text_size", 100), 100, 200));
  CPC.scr_style = conf.getIntValue("video", "scr_style", 1);
  CPC.style_fallback.chosen();
  // The SDL-free build has no presentation plugins to choose from (its list
  // holds only the headless one), so it keeps scr_style as read: it is the
  // user's config intent for the GUI build, like snd_enabled.
#ifdef KONCPC_SDL
  CPC.scr_style =
      koncpc::migrate_scr_style(CPC.scr_style, video_plugin_list.size());
  if (CPC.scr_style >= video_plugin_list.size()) {
    CPC.scr_style = DEFAULT_VIDEO_PLUGIN;
    LOG_ERROR("Unsupported video plugin specified - defaulting to plugin "
              << video_plugin_list[DEFAULT_VIDEO_PLUGIN].name);
  }
#endif
  CPC.scr_window = read_flag("video", "scr_window", 1);

  // Sub-cycle engine (Milestone B): its audio contract is fixed at stereo
  // s16 44.1 kHz, so force the SDL stream format to match before audio init.
  // The sub-cycle pin-level board is THE engine (Gate C retired the legacy
  // core; the [system] engine flag is gone with it — an `engine=` line in an
  // old config is simply never read).
  {  // [system] run_tier: 0=auto (Fast; Wake while debugging — the default,
    // user decision 2026-07-10), 1=fast, 2=wake, 3=soldered, 4=faithful.
    int pol = conf.getIntValue("system", "run_tier", 0);
    if (pol < 0 || pol > 4) pol = 0;
    subcycle_bridge_set_tier_policy(static_cast<BridgeTierPolicy>(pol));
  }
  cpc_force_board_audio_format(CPC);
  tape_line_out_set_volume(conf.getIntValue("sound", "tape_data_volume", 35) /
                           100.0f);
  // Drive Sound Lab tuning (params + volume/pan). Applied to
  // g_drive_sounds.params here; drive_sounds_init() re-bakes from them later,
  // in audio_init().
  drive_sounds_params_from_string(
      conf.getStringValue("sound", "drivesnd_params", ""));
  // Light gun selection (0=off, 1=Amstrad Magnum Phaser, 2=Trojan Light
  // Phazer). Mirrors the F-key toggle; lets headless/CI runs and config files
  // enable a gun (the IPC 'input gun' contract keys off phazer_emulation).
  // Clamp to the valid enum range: a bad config value (e.g. 99) must not
  // produce an out-of-range PhazerType.
  CPC.phazer_emulation = static_cast<PhazerType::Value>(
      std::clamp(conf.getIntValue("input", "lightgun", 0), 0,
                 static_cast<int>(PhazerType::TrojanLightPhazer)));
  if (!CPC.phazer_emulation) CPC.phazer_pressed = false;

  // The IPC `input mouse`/`input gun` gates must be right from here, not from
  // the main loop's first drain: a client can reach a running Z80 before it.
  ipc_publish_device_gates(CPC.devices.amx_mouse || CPC.devices.symbiface,
                           static_cast<bool>(CPC.phazer_emulation));
  g_m4board.enabled = read_flag("peripheral", "m4board", 0) != 0;
  g_m4board.sd_root_path = conf.getStringValue("peripheral", "m4_sd_path", "");
  g_m4board.rom_slot =
      read_clamped("peripheral", "m4_rom_slot", 6, 0, MAX_ROM_SLOTS - 1);
  g_m4board.allow_loopback =
      read_flag("peripheral", "m4_allow_loopback", 0) != 0;
  CPC.updates.check =
      update::consent_from_int(read_clamped("updates", "check", -1, -1, 1));
  // getIntValue is an int: unix seconds go through the string reader so they
  // keep all 64 bits. strtoll keeps atoi's no-throw, garbage-is-0 semantics.
  CPC.updates.last_check = std::strtoll(
      conf.getStringValue("updates", "last_check", "0").c_str(), nullptr, 10);
  CPC.updates.launches =
      std::max(0, conf.getIntValue("updates", "launches", 0));
  // Load port mappings (m4_port_map_N = cpc_port:host_port:user_override)
  for (int i = 0; i < 16; i++) {
    char key[32];
    snprintf(key, sizeof(key), "m4_port_map_%d", i);
    std::string const val = conf.getStringValue("peripheral", key, "");
    if (val.empty()) break;
    // Parse "cpc:host:override"
    uint16_t cpc_port = 0, host_port = 0;
    int user_override = 0;
    if (sscanf(val.c_str(), "%hu:%hu:%d", &cpc_port, &host_port,
               &user_override) >= 2) {
      g_m4_http.set_port_mapping(cpc_port, host_port, user_override != 0);
    }
  }

  CPC.devices.serial.backend_type = static_cast<SerialBackendType>(
      conf.getIntValue("peripheral", "serial_backend", 0));

  int iFmt = FIRST_CUSTOM_DISK_FORMAT;
  // None may stay from a configuration loaded before.
  std::fill(disk_format + iFmt, disk_format + MAX_DISK_FORMAT, t_disk_format{});
  for (int i = iFmt; i < MAX_DISK_FORMAT;
       i++) {  // loop through all user definable disk formats
    char chFmtId[14];
    snprintf(chFmtId, sizeof(chFmtId), "fmt%02d", i);  // build format ID
    std::string const formatString = conf.getStringValue("file", chFmtId, "");
    disk_format[iFmt] = parseDiskFormat(formatString);
    if (!disk_format[iFmt]
             .label.empty()) {  // found format definition for this slot?
      iFmt++;                   // entry is valid
    }
  }

  for (int iRomNum = 0; iRomNum < MAX_ROM_SLOTS;
       iRomNum++) {  // loop for ROMs 0-31
    CPC.rom_file[iRomNum] =
        conf.getStringValue("rom", rom_slot_key(iRomNum), "");
  }

  // Load MRU (recent files) lists
  for (const RecentList& list : kRecentLists) {
    (CPC.*list.files).clear();
    for (int i = 0; i < t_CPC::MRU_MAX; i++) {
      std::string val = conf.getStringValue("file", recent_key(list, i), "");
      if (!val.empty()) (CPC.*list.files).push_back(std::move(val));
    }
  }

  CPC.cartridge.file =
      CPC.rom_path +
      "/system.cpr";  // Only default path defined. Needed for CPC6128+
}

// Serialize the live settings back into the INI model and write it out.
// Mirror image of loadConfiguration: every key written here is read there,
// same section, same name, same encoding (flags as 0/1 ints).
bool saveConfiguration(t_CPC& CPC, const std::string& configFilename,
                       const ConfigIntent* intent) {
  // Record the live window size, so both "Save" and the save-on-exit keep
  // whatever the user last dragged the window to.  In fullscreen the stored
  // value stands, since that size belongs to the display.
#ifdef KONCPC_SDL
  video_capture_windowed_geometry(mainSDLWindow, CPC.win_w, CPC.win_h);
#endif
  config::Config conf;
  // Read before write. Building a fresh Config here deleted every comment in
  // the file and every key this build does not set — and because the MRU list
  // auto-saves on each file open, that happened constantly. Parsing first
  // turns the save into an edit: unknown keys, hand-written notes and any
  // setting a newer build understands all survive.
  conf.parseFile(configFilename);
  // The same -O overrides the session launched with. The setters below echo
  // the LIVE state, which carries every override's value — and the Config's
  // echo guard (configuration.h, beads-iorb) needs the launch map to tell a
  // one-run override apart from a genuine in-session change. Without this, a
  // `-O peripheral.m4_sd_path=/tmp/...` became a permanent config entry on
  // the first save.
  conf.setOverrides(args.cfgOverrides);
  // Only keys that changed in this session are written; the rest keep the
  // file's current text, so a hand edit made while running survives the
  // exit-time save instead of being overwritten from stale live state.
  conf.setBaseline(g_config_baseline);

  for (const NumberSetting& n : number_settings(CPC)) {
    std::visit(
        [&](auto* value) {
          conf.setIntValue(n.section, n.key, static_cast<int>(*value));
        },
        n.value);
  }
  for (const TextSetting& t : text_settings(CPC, "")) {
    if (t.path && g_bundle_migration.retry(t.key)) continue;
    // The baseline has the keys that were loaded, or saved by this session.
    if (config::hasValue(g_launch_folder_defaults, t.section, t.key) &&
        g_launch_folder_defaults[t.section][t.key] == *t.value &&
        !config::hasValue(g_config_baseline, t.section, t.key))
      continue;
    conf.setStringValue(t.section, t.key, *t.value);
  }

  conf.setIntValue("system", "jumpers", CPC.jumpers);
  conf.setIntValue("system", "ram_size", CPC.ram_size);
  conf.setIntValue("system", "run_tier",
                   static_cast<int>(subcycle_bridge_tier_policy()));
  conf.setIntValue("system", "printer",
                   intent != nullptr ? intent->printer : CPC.printer);
  conf.setIntValue("system", "keyboard_support_mode",
                   static_cast<int>(CPC.keyboard_support_mode));
  conf.setIntValue("system", "joystick_emulation",
                   static_cast<int>(CPC.joystick_emulation));
  for (int i = 0; i < 6; ++i) {
    conf.setStringValue("system", kJoyToKeySlots[i],
                        InputMapper::CPCkeyToString(
                            static_cast<CapriceKey>(CPC.joy_to_keys[i])));
  }
  conf.setIntValue("system", "joystick_menu_button",
                   CPC.joystick_menu_button + 1);
  conf.setIntValue("system", "joystick_vkeyboard_button",
                   CPC.joystick_vkeyboard_button + 1);

  conf.setIntValue("video", "text_size", static_cast<int>(CPC.ui_text_size));
  conf.setIntValue("video", "scr_style",
                   CPC.style_fallback.to_save(CPC.scr_style));
  conf.setIntValue("video", "scr_window",
                   intent != nullptr ? intent->scr_window : CPC.scr_window);

  conf.setIntValue("ui", "workspace_layout",
                   static_cast<int>(CPC.workspace_layout));
  conf.setIntValue("ui", "cpc_screen_scale",
                   static_cast<int>(CPC.cpc_screen_scale));

  conf.setIntValue("sound", "tape_data_volume",
                   static_cast<int>((tape_line_out_volume() * 100.0f) + 0.5f));
  conf.setStringValue("sound", "drivesnd_params",
                      drive_sounds_params_to_string());
  // Via Value, not int: PhazerType converts implicitly to both Value and
  // bool, so a direct static_cast<int> is ambiguous.
  conf.setIntValue("input", "lightgun",
                   static_cast<PhazerType::Value>(CPC.phazer_emulation));

  conf.setIntValue("peripheral", "m4board", g_m4board.enabled ? 1 : 0);
  conf.setStringValue("peripheral", "m4_sd_path", g_m4board.sd_root_path.get());
  conf.setIntValue("peripheral", "m4_rom_slot", g_m4board.rom_slot);
  conf.setIntValue("peripheral", "m4_allow_loopback",
                   g_m4board.allow_loopback ? 1 : 0);
  conf.setIntValue("updates", "check",
                   update::consent_to_int(CPC.updates.check));
  conf.setStringValue("updates", "last_check",
                      std::to_string(CPC.updates.last_check));
  conf.setIntValue("updates", "launches", CPC.updates.launches);

  conf.setIntValue("peripheral", "serial_backend",
                   static_cast<int>(CPC.devices.serial.backend_type));

  // Save port mappings and clear stale keys
  {
    auto mappings = g_m4_http.get_port_mappings_snapshot();
    size_t const count = mappings.size() < 16 ? mappings.size() : 16;
    for (size_t i = 0; i < count; i++) {
      char key[48], val[64];
      snprintf(key, sizeof(key), "m4_port_map_%zu", i);
      snprintf(val, sizeof(val), "%d:%d:%d", mappings[i].cpc_port,
               mappings[i].host_port, mappings[i].user_override ? 1 : 0);
      conf.setStringValue("peripheral", key, val);
    }
    // Clear remaining keys up to 15 to remove stale entries
    for (size_t i = count; i < 16; i++) {
      char key[32];
      snprintf(key, sizeof(key), "m4_port_map_%zu", i);
      conf.setStringValue("peripheral", key, "");
    }
  }

  for (int iFmt = FIRST_CUSTOM_DISK_FORMAT; iFmt < MAX_DISK_FORMAT;
       iFmt++) {  // loop through all user definable disk formats
    char chFmtId[14];
    snprintf(chFmtId, sizeof(chFmtId), "fmt%02d", iFmt);  // build format ID
    conf.setStringValue("file", chFmtId,
                        serializeDiskFormat(disk_format[iFmt]));
  }

  for (int iRomNum = 0; iRomNum < MAX_ROM_SLOTS;
       iRomNum++) {  // loop for ROMs 0-31
    char chRomId[14];
    snprintf(chRomId, sizeof(chRomId), "slot%02d", iRomNum);  // build ROM ID
    conf.setStringValue("rom", chRomId,
                        config_rom_slot_value(CPC.rom_file[iRomNum],
                                              CPC.rom_path, getenv("APPDIR")));
  }

  // Save MRU (recent files) lists
  for (const RecentList& list : kRecentLists) {
    const std::vector<std::string>& files = CPC.*list.files;
    for (int i = 0; i < t_CPC::MRU_MAX; i++) {
      conf.setStringValue("file", recent_key(list, i),
                          i < static_cast<int>(files.size()) ? files[i] : "");
    }
  }

  bool const ok = conf.saveToFile(configFilename);
  // What this save persisted is the reference for the next one: a key the
  // MRU auto-save (every file open) or Options▸Save just wrote must not be
  // judged against the boot-time value later, or reverting it never persists.
  if (ok) g_config_baseline = conf.baseline();
  return ok;
}

// Launch files that the window manager may echo back as a drop.
//
// The old guard compared *filenames* against whatever was mounted, forever —
// so dropping a different game.dsk from another folder was silently ignored,
// and re-dropping a mounted disk did nothing and said nothing about it. The
// filter (src/launch_echo.h) is the narrow version: whole paths, consumed once
// each, only during the moment after launch when an echo can arrive.
namespace {
LaunchEchoFilter g_launch_echo;

std::string canonical_path(const std::string& p) {
  std::error_code ec;
  const std::filesystem::path c = std::filesystem::weakly_canonical(p, ec);
  return ec ? p : c.string();
}
}  // namespace

void register_launch_files(const std::vector<std::string>& slot_list) {
  std::vector<std::string> canonical;
  canonical.reserve(slot_list.size());
  for (const auto& f : slot_list) canonical.push_back(canonical_path(f));
  // Generous: the echo arrives within the first frames. Anything later is the
  // user dropping a file they also passed on the command line, which is an
  // ordinary thing to do and must behave like any other drop.
  g_launch_echo.arm(canonical, host_ticks_ms(), 5000);
}

bool drop_is_launch_echo(const std::string& drop_path) {
  return g_launch_echo.consume(canonical_path(drop_path), host_ticks_ms());
}

// As long as a GUI is enabled, we must show the cursor.
// Because we can activate multiple GUIs at a time, we need to keep track of how
// many times we've been asked to show or hide cursor.
void set_cursor_visibility(bool show) {
  static int shows_count = 1;
  if (show) {
    shows_count++;
  } else {
    shows_count--;
  }
  shows_count = std::max(shows_count, 0);
#ifdef KONCPC_SDL
  if (shows_count > 0) {
    SDL_ShowCursor();
  } else {
    SDL_HideCursor();
  }
#endif
}

void cpc_aim_light_gun(std::optional<float> x, std::optional<float> y,
                       uint32_t window_id) {
  // The video plugin is set up on this same thread, but an IPC command can
  // come before that.
  if (vid_plugin == nullptr) return;
  if (g_headless) {
    // No window: a point is a pixel of what `screenshot` saves, the whole frame
    // with every row twice.
    constexpr auto kWidth = static_cast<float>(kHostFrameWidth);
    constexpr auto kHeight = static_cast<float>(kHostFrameHeight * 2);
    if (x) CPC.phazer_x = host_frame_x_at(*x, 0, kWidth);
    if (y) CPC.phazer_y = host_frame_y_at(*y, 0, kHeight, kHostFrameHeight);
    return;
  }
  HostPicture shown{static_cast<float>(vid_plugin->x_offset),
                    static_cast<float>(vid_plugin->y_offset),
                    static_cast<float>(vid_plugin->width),
                    static_cast<float>(vid_plugin->height)};
  // The surface the window shows, not back_surface: the Z80 thread swaps that.
  const HostSurface* surface = nullptr;
#ifdef KONCPC_SDL
  if (mainSDLWindow != nullptr) {
    shown.window_id = SDL_GetWindowID(mainSDLWindow);
  }
  surface = video_render_surface();
#endif
  if (surface == nullptr) surface = back_surface;  // no ring, nothing swaps it
  if (CPC.workspace_layout == t_CPC::WorkspaceLayoutMode::Docked &&
      imgui_state.docked_picture.width > 0) {
    shown = imgui_state.docked_picture;
  }
  if (window_id != 0 && window_id != shown.window_id) return;
  if (x) CPC.phazer_x = host_frame_x_at(*x, shown.left, shown.width);
  if (y) {
    CPC.phazer_y =
        host_frame_y_at(*y, shown.top, shown.height,
                        surface != nullptr ? surface->h : kHostFrameHeight);
  }
}

namespace {
bool userConfirmsQuitWithoutSaving(unsigned mask) {
  std::string const message =
      koncpc_quit_unsaved_message((mask & 3U) != 0, (mask & 4U) != 0);
  std::string const text = message + " Quit anyway?";
#ifdef KONCPC_SDL
  // No zenity, kdialog or the like: portable-file-dialogs would answer "ok",
  // which is not "yes", and quitting would do nothing without a word.
  if (!pfd::settings::available()) {
    SDL_MessageBoxButtonData const buttons[] = {
        {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "No"},
        {0, 1, "Yes"},
    };
    SDL_MessageBoxData box = {};
    box.flags = SDL_MESSAGEBOX_WARNING;
    box.window = mainSDLWindow;
    box.title = "Unsaved Changes";
    box.message = text.c_str();
    box.numbuttons = 2;
    box.buttons = buttons;
    int pressed = 0;
    if (SDL_ShowMessageBox(&box, &pressed)) return pressed == 1;
    LOG_ERROR("No way to ask about unsaved changes: " << SDL_GetError());
    static bool warned = false;
    if (warned) return true;
    warned = true;
    ui_host().toast(UiToastLevel::Error,
                    message + " Quit again to quit anyway.");
    return false;
  }
#endif
  auto result = pfd::message("Unsaved Changes", text, pfd::choice::yes_no,
                             pfd::icon::warning)
                    .result();
  return result == pfd::button::yes;
}

void showGui();

void showVKeyboard();

void showVJoystick();

void dumpSnapshot();

void loadSnapshot();

void showVKeyboard() {
  imgui_state.show_vkeyboard = !imgui_state.show_vkeyboard;
}

void showVJoystick() {
  imgui_state.show_vjoystick = !imgui_state.show_vjoystick;
}

// F12 / Tools ▸ DevTools: verbose logging and the debugger UI go together.
// Hiding the debugger also closes its windows, showing it reopens them.
void toggle_debug_mode() {
  imgui_state.show_devtools = !imgui_state.show_devtools;
  log_verbose = imgui_state.show_devtools;
  ui_host().set_debugger_visible(imgui_state.show_devtools);
  set_osd_message(imgui_state.show_devtools ? "Debug mode: on"
                                            : "Debug mode: off");
}
}  // namespace

void koncpc_queue_virtual_keys(const std::string& text) {
  // The autocmd \a/\f encoding, typed in step with the firmware's keyboard
  // scans: the local AutoTypeQueue, or a remote core's (input_sink.h).
  input_sink().type_autocmd(text);
}

unsigned int koncpc_fullscreen_toggle_target(
    int pending_request, unsigned int scr_window,
    std::optional<bool> window_is_fullscreen) {
  // CPC.scr_window (1 = windowed) lags the window when the OS drove the
  // transition — macOS's green button — so a toggle starts from the window's
  // real state, not the flag: from the flag, the first click after the green
  // button asked for the state the window was already in and was swallowed
  // (beads-f0sc). A pending request means the user clicked again before the
  // main loop applied the first one; the flip then continues from the state
  // that click asked for, so menu spam cancels out.
  unsigned int current = scr_window;
  if (pending_request == -1 && window_is_fullscreen.has_value()) {
    current = *window_is_fullscreen ? 0u : 1u;
  }
  return current ? 0u : 1u;
}

std::optional<bool> koncpc_main_window_is_fullscreen() {
#ifdef KONCPC_SDL
  if (mainSDLWindow == nullptr) return std::nullopt;
  return (SDL_GetWindowFlags(mainSDLWindow) & SDL_WINDOW_FULLSCREEN) != 0;
#else
  return std::nullopt;
#endif
}

void koncpc_main_window_size(int& w, int& h) {
  w = 0;
  h = 0;
#ifdef KONCPC_SDL
  if (mainSDLWindow != nullptr) SDL_GetWindowSize(mainSDLWindow, &w, &h);
#endif
}

#ifdef KONCPC_SDL
namespace {
// Takes the window and its surfaces down and builds them again.
//
// MUST idle the Z80 thread first. video_shutdown() tears down the surface
// and GPU resources the emulation thread renders into (back_surface is one of
// the ring's buffers), so doing it while that thread runs is a use-after-free:
// the crash lands in z80_thread_main() with EXC_BAD_ACCESS at a small offset,
// on the Z80 thread, while the key was pressed on the main thread. Pausing the
// audio and waiting a little is a hope rather than a guarantee. The lease also
// keeps a concurrent Resume from restarting the machine half way. Same
// contract emulator_reset() needs (see CpcPauseLease).
//
// `before_shutdown` runs with the old window and device still alive,
// `after_init` with the new ones. A machine that does not stop is left as it
// was, and `skipped` says so on the screen.
void reinit_video(const char* skipped, const char* failed,
                  const std::function<void()>& before_shutdown,
                  const std::function<void()>& after_init) {
  CpcPauseLease lease;
  if (!lease.idle()) {
    // Fail closed: video_shutdown() frees buffers the stuck frame writes.
    lease.restore_run_state();
    set_osd_message(skipped, 3000);
    return;
  }
  audio_pause();
  before_shutdown();
  // The save-state thumbnails are textures of the device that goes away here.
  ui_host().release_video_textures();
  video_shutdown();
  if (video_init()) {
    fputs(failed, stderr);
    cleanExit(-1);
  }
  after_init();
#ifdef __APPLE__
  koncpc_setup_macos_menu();
#endif
  audio_resume();
  lease.restore_run_state();
}
}  // namespace

// Toggle windowed/fullscreen.
void koncpc_toggle_fullscreen() {
  reinit_video(
      "Fullscreen toggle skipped: Z80 thread is not responding",
      "video_init() failed. Aborting.\n",
      [] {
        // Read the window before video_shutdown() destroys it.
        CPC.scr_window = koncpc_fullscreen_toggle_target(
            -1, CPC.scr_window, koncpc_main_window_is_fullscreen());
      },
      [] {
        // The IPC mirror was published earlier this frame, before the toggle:
        // an agent polling `config get fullscreen` after its request drained
        // would otherwise read the old state for a frame with nothing marked
        // pending.
        ipc_publish_window_state();
      });
}
#endif

void koncpc_menu_action(int action) {
  // A --connect frontend has no machine for most of these to act on.
  if (koncpc_connect_mode() && !koncpc_connect_menu_action(action)) return;
  switch (action) {
    case KONCPC_GUI: {
      showGui();
      break;
    }

    case KONCPC_VKBD: {
      showVKeyboard();
      break;
    }

    case KONCPC_VJOY: {
      showVJoystick();
      break;
    }

    case KONCPC_DEVTOOLS:
      toggle_debug_mode();
      break;

    case KONCPC_FULLSCRN:
      // Fullscreen transitions destroy/recreate video (and the whole ImGui
      // context) — this handler can run from inside the active ImGui frame
      // (clicked from konCePCja's own in-window menu bar) or from AppKit's
      // nested menu-tracking run loop (native macOS menu bar), so it must
      // defer the same way the Options checkbox does (see fullscreen_request
      // consumption below), not call koncpc_toggle_fullscreen() directly.
      CPC.scr_window = koncpc_fullscreen_toggle_target(
          imgui_state.fullscreen_request, CPC.scr_window,
          koncpc_main_window_is_fullscreen());
      imgui_state.fullscreen_request = CPC.scr_window;
      break;

    case KONCPC_SCRNSHOT:
      // Delay taking the screenshot to ensure the frame is complete.
      g_take_screenshot = true;
      break;

    case KONCPC_DELAY:
      // Hold the rest of the autotype queue for boot_time frames — a reasonable
      // wait for the Plus transition between the F1/F2 nag screen and the
      // command line. Prefer the ~PAUSE n~ autocmd syntax for explicit control.
      LOG_VERBOSE("Take into account KONCPC_DELAY");
      g_autotype_queue.delay(static_cast<int>(CPC.boot_time));
      break;

    case KONCPC_WAITBREAK:
      // Arm a breakpoint; the autotype queue blocks (apply_cmd returns true)
      // until it fires and the Z80 thread calls g_autotype_queue.resume().
      LOG_INFO("Autotype: waiting for next breakpoint before continuing.");
      LOG_VERBOSE("Setting z80.break_point=0 (was " << z80.break_point << ").");
      z80.break_point = 0;
      break;

    case KONCPC_SNAPSHOT:
      dumpSnapshot();
      break;

    case KONCPC_LD_SNAP:
      loadSnapshot();
      break;

    case KONCPC_TAPEPLAY: {
      std::optional<CpcPauseLease> lease;
      if (!t_frame_turn) {
        lease.emplace();
        if (!lease->idle()) {
          lease->restore_run_state();
          break;
        }
      }
      if (!pbTapeImage.empty()) {
        CPC.tape_play_button = CPC.tape_play_button ? 0 : 0x10;
      }
      const bool playing = CPC.tape_play_button != 0;
      host_tape_publish(CPC.tape_motor, playing);
      if (lease) lease->restore_run_state();
      set_osd_message(std::string("Play tape: ") + (playing ? "on" : "off"));
      break;
    }

    case KONCPC_MF2STOP:
      if (CPC.mf2) subcycle_bridge_mf2_stop();
      break;

    case KONCPC_RESET:
      LOG_VERBOSE("User requested emulator reset");
      emulator_reset();
      break;

    case KONCPC_JOY:
      set_joystick_emulation_mode(
          nextJoystickEmulation(CPC.joystick_emulation));
      // A --connect frontend sends keys only, so the mouse would do nothing.
      if (koncpc_connect_mode() &&
          CPC.joystick_emulation == JoystickEmulation::Mouse) {
        set_joystick_emulation_mode(
            nextJoystickEmulation(CPC.joystick_emulation));
      }
#ifdef KONCPC_SDL
      SDL_SetWindowRelativeMouseMode(
          mainSDLWindow, CPC.joystick_emulation == JoystickEmulation::Mouse);
#endif
      set_osd_message(std::string("Joystick emulation: ") +
                      JoystickEmulationToString(CPC.joystick_emulation));
      break;

    case KONCPC_PHAZER:
      CPC.phazer_emulation = CPC.phazer_emulation.Next();
      if (!CPC.phazer_emulation) CPC.phazer_pressed = false;
      mouse_init();
      set_osd_message(std::string("Phazer emulation: ") +
                      CPC.phazer_emulation.ToString());
      break;

    case KONCPC_PASTE:
#ifdef KONCPC_SDL
      set_osd_message("Pasting...");
      {
        std::unique_ptr<char, decltype(&SDL_free)> const clipboard(
            SDL_GetClipboardText(), &SDL_free);
        std::string const content(clipboard ? clipboard.get() : "");
        LOG_VERBOSE("Pasting '" << content << "'");
        koncpc_queue_virtual_keys(content);
        break;
      }
#else
      break;  // no host clipboard without SDL
#endif

    case KONCPC_EXIT:
      // F10 / the menus run here on the main thread and ask; a scripted
      // `-a KONCPC_EXIT` arrives on the Z80 thread and must not.
      cleanExit(0, koncpc_exit_action_asks(std::this_thread::get_id() ==
                                           g_main_thread_id));
      break;

    case KONCPC_FPS:
      CPC.scr_fps = CPC.scr_fps ? 0 : 1;  // toggle fps display on or off
      set_osd_message(std::string("Performances info: ") +
                      (CPC.scr_fps ? "on" : "off"));
      break;

    case KONCPC_SPEED: {
      // koncpc_menu_action() runs on the main thread and the IPC thread, so the
      // debounce timestamp must be atomic to avoid a data race.
      static std::atomic<uint64_t> last_speed_toggle{0};
      uint64_t const now = host_perf_counter();
      if (now - last_speed_toggle.load(std::memory_order_relaxed) >
          host_perf_frequency() / 10) {
        CPC.limit_speed = CPC.limit_speed ? 0 : 1;
        set_osd_message(std::string("Limit speed: ") +
                        (CPC.limit_speed ? "on" : "off"));
        last_speed_toggle.store(now, std::memory_order_relaxed);
      }
      break;
    }

    case KONCPC_TIER: {
      // Cycle the sub-cycle engine's run-tier policy (Shift+F9). Only
      // meaningful while the pin-level engine runs; env-pinned tiers stay
      // pinned (the OSD says which applies).
      if (!subcycle_bridge_active()) {
        set_osd_message("Run tier: board not running");
        break;
      }
      if (subcycle_bridge_tier_env_pinned()) {
        set_osd_message(std::string("Run tier: pinned by env (") +
                        subcycle_bridge_effective_tier_label() + ")");
        break;
      }
      BridgeTierPolicy next = BridgeTierPolicy::Auto;
      const char* label = "Automatic (Performance; Balanced while debugging)";
      switch (subcycle_bridge_tier_policy()) {
        case BridgeTierPolicy::Auto:
          next = BridgeTierPolicy::Fast;
          label = "Performance — instruction-stepped";
          break;
        case BridgeTierPolicy::Fast:
          next = BridgeTierPolicy::Wake;
          label = "Balanced — cycle-stepped, event-driven";
          break;
        default:  // Balanced / Microscope tiers cycle back to Automatic
          next = BridgeTierPolicy::Auto;
          label = "Automatic (Performance; Balanced while debugging)";
          break;
      }
      subcycle_bridge_set_tier_policy(next);
      set_osd_message(std::string("Run tier: ") + label);
      break;
    }

    case KONCPC_DEBUG:
      log_verbose = !log_verbose;
#ifdef DEBUG
      dwDebugFlag = dwDebugFlag ? 0 : 1;
#endif
#ifdef DEBUG_CRTC
      if (dwDebugFlag) {
        for (int n = 0; n < 14; n++) {
          fprintf(pfoDebug, "%02x = %02x\r\n", n, CRTC.registers[n]);
        }
      }
#endif
      set_osd_message(std::string("Debug mode: ") +
                      (log_verbose ? "on" : "off"));
      break;

    case KONCPC_NEXTDISKA: {
      // Only an archive has a next disk. On a plain image this used to reload
      // the same file and call it an archive.
      const std::string ext =
          stringutils::lower(std::filesystem::path(slot_copy(CPC.driveA).file)
                                 .extension()
                                 .string());
      if (ext != ".zip") {
        set_osd_message("Drive A holds no archive");
        break;
      }
      // Advancing past the last disk returns to the first — there is no "past
      // the end" to report. The index afterwards is the disk actually loaded.
      if (cpc_with_machine_held([] { return disc_insert_next(CPC.driveA); }) ==
          0) {
        set_osd_message("Archive disk " +
                        std::to_string(slot_copy(CPC.driveA).zip_index + 1));
      } else {
        set_osd_message("Could not load the next disk in the archive");
      }
      break;
    }
  }
}

namespace {
void showGui() {
  imgui_state.show_menu = true;
  imgui_state.menu_just_opened = true;
  cpc_pause();  // keep CPC.paused and g_emu_paused in sync
}
}  // namespace

// TODO: Dedupe with the version in CapriceDevTools
// TODO: Support watchpoints too
namespace {
void loadBreakpoints() {
  if (args.symFilePath.empty()) return;
  Symfile const symfile(args.symFilePath);
  for (auto breakpoint : symfile.Breakpoints()) {
    if (std::find_if(breakpoints.begin(), breakpoints.end(),
                     [&](const auto& bp) {
                       return bp.address == breakpoint;
                     }) != breakpoints.end())
      continue;
    breakpoints.emplace_back(breakpoint);
  }
  // Populate global symbol table from symfile
  g_symfile.addSymbols(symfile);
}
}  // namespace

kcpc::Status dumpScreenTo(const std::string& path) {
  std::vector<uint8_t> rgb;
  if (koncpc_connect_mode()) {
    // A frontend's frame is the one it shows (the remote core's).
    std::uint64_t seq = 0;
    bool paused = false;
    if (!koncpc_connect_copy_shown(rgb, seq, paused)) {
      return kcpc::Status::kNotPresent;
    }
    return koncpc_save_frame_png(rgb, path);
  }
  // The machine's own frame, copied between two frames (beads-2hoi). Never
  // back_surface or the ring's published buffer: the frame runner blits into
  // the one and takes the other back as its next target beside the caller.
  kcpc::Stamp stamp;
  if (kcpc::Status const copied = kcpc_host_frame_copy(rgb, stamp);
      copied != kcpc::Status::kOk) {
    return copied;
  }
  return koncpc_save_frame_png(rgb, path);
}

kcpc::Status koncpc_save_frame_png(const std::vector<uint8_t>& rgb,
                                   const std::string& path) {
  if (rgb.size() !=
      static_cast<size_t>(subcycle::kFbWidth) * subcycle::kFbHeight * 3) {
    return kcpc::Status::kInternal;
  }
  constexpr int kWidth = subcycle::kFbWidth;
  constexpr int kHeight = subcycle::kFbHeight * 2;
  std::vector<uint8_t> rgba(static_cast<size_t>(kWidth) * kHeight * 4);
  host_blit_rgb24_to_rgba32_nearest(
      rgb.data(), subcycle::kFbWidth, subcycle::kFbWidth * 3, 0,
      subcycle::kFbHeight, rgba.data(), kWidth, kHeight, kWidth * 4);
  std::string error;
  if (save_png_rgba32(rgba.data(), kWidth, kHeight, kWidth * 4, path, error) !=
      0) {
    LOG_ERROR("Could not write screenshot file to " + path + ": " + error);
    return kcpc::Status::kInternal;
  }
  return kcpc::Status::kOk;
}

namespace {

// Build "<dir>/<prefix>_<timestamp><ext>", falling back to the pref path
// when the configured directory cannot be written; empty when neither can
// (the caller says so and writes nothing). Shared by the screenshot and
// machine-snapshot dumpers.
std::string timestamped_dump_path(const std::string& dir, const char* what,
                                  const char* prefix, const char* ext) {
  const std::string target = writable_dir_or(dir, koncpc_pref_dir);
  if (target.empty()) {
    LOG_ERROR("Unable to write to directory " + dir + " or the pref path " +
              "when trying to take a " + what + "; nothing saved.")
    return {};
  }
  if (target != dir) {
    LOG_ERROR("Unable to write to directory " + dir +
              " when trying to take a " + what + ". Saving to " + target +
              " instead.")
  }
  return (std::filesystem::path(target) /
          (std::string(prefix) + "_" + getDateString() + ext))
      .string();
}

}  // namespace

kcpc::Status dumpScreen() {
  const std::string path =
      timestamped_dump_path(CPC.sdump_dir, "screenshot", "screenshot", ".png");
  if (path.empty()) {
    set_osd_message("Screenshot failed: no folder can be written");
    return kcpc::Status::kInternal;
  }
  LOG_INFO("Dumping screen to " + path);
  kcpc::Status const saved = dumpScreenTo(path);
  if (saved != kcpc::Status::kOk) {
    LOG_ERROR("Could not write screenshot file to " + path);
    set_osd_message("Screenshot failed");
  } else {
    set_osd_message("Captured " + path.substr(path.find_last_of('/') + 1));
  }
  return saved;
}

namespace {
void dumpSnapshot() {
  const std::string path = timestamped_dump_path(
      CPC.snap_path, "machine snapshot", "snapshot", ".sna");
  if (path.empty()) {
    set_osd_message("Snapshot save failed: no folder can be written");
    return;
  }
  LOG_INFO("Dumping machine snapshot to " + path);
  if (snapshot_save_alone(path)) {
    LOG_ERROR("Could not write machine snapshot to " + path);
    set_osd_message("Snapshot save failed");
  } else {
    std::filesystem::path const saved(path);
    std::string message = "Snapshotted " + saved.filename().string();
    if (saved.parent_path() != std::filesystem::path(CPC.snap_path)) {
      message += " in " + saved.parent_path().string();
    }
    set_osd_message(message);
    lastSavedSnapshot = path;
    ipc_mru_stage(&t_CPC::mru_snaps, path);
  }
}

// The latest quick snapshot in the folder they go to; empty when there is
// none. The names carry the time, so the last one is the newest.
std::string newest_quick_snapshot() {
  std::string newest;
  std::error_code ec;
  // increment(ec), not a range-for: its ++ throws when the folder cannot be
  // read to the end (a network share or a stick that went away).
  for (std::filesystem::directory_iterator
           it(writable_dir_or(CPC.snap_path, koncpc_pref_dir), ec),
       end;
       !ec && it != end; it.increment(ec)) {
    std::filesystem::path const& file = it->path();
    std::string const name = file.filename().string();
    if (name.rfind("snapshot_", 0) != 0 || file.extension() != ".sna") continue;
    if (newest.empty() ||
        name > std::filesystem::path(newest).filename().string()) {
      newest = file.string();
    }
  }
  return newest;
}

void loadSnapshot() {
  // Nothing saved in this session: the last one of an earlier session.
  std::error_code ec;
  if (!std::filesystem::exists(lastSavedSnapshot, ec)) {
    lastSavedSnapshot = newest_quick_snapshot();
  }
  if (lastSavedSnapshot.empty()) {
    set_osd_message("No quick snapshot to load yet");
    return;
  }
  LOG_INFO("Loading snapshot from " + lastSavedSnapshot);
  if (snapshot_load_alone(lastSavedSnapshot)) {
    LOG_ERROR("Could not load machine snapshot from " + lastSavedSnapshot);
    std::string dirname, filename;
    stringutils::splitPath(lastSavedSnapshot, dirname, filename);
    set_osd_message("Snapshot load failed: " + filename);
  } else {
    std::string dirname, filename;
    stringutils::splitPath(lastSavedSnapshot, dirname, filename);
    set_osd_message("Restored " + filename);
  }
}
}  // namespace

namespace {
// Only the frame runner or an idle machine's sole reader may inspect the
// sector views. The bridge rewrites both flags even on a clean frame.
bool discsAltered() { return driveA.altered || driveB.altered; }

// Take one snapshot for the native dialog and the updater's answer. Release
// the machine before opening a dialog, and never treat a busy drive as clean.
std::optional<unsigned> unsavedMask() {
  CpcPauseLease lease;
  std::optional<unsigned> mask;
  lease.read_alone(
      [&] {
        mask = koncpc_unsaved_mask(driveA.altered, driveB.altered,
                                   subcycle_bridge_ide_altered());
      },
      100);
  lease.restore_run_state();
  if (!mask) {
    LOG_ERROR("Cannot check for unsaved changes while the machine is busy");
    ui_host().toast(UiToastLevel::Error, "Drives busy. Try quitting again.");
  }
  return mask;
}
}  // namespace

bool driveAltered() {
  // The ImGui popup draws every frame. A save while paused must be visible
  // immediately, even though no new frame can publish it.
  if (!g_z80_thread.joinable()) return discsAltered();
  bool altered = false;
  if (cpc_announced_stopped() &&
      cpc_read_while_stopped([&] { altered = discsAltered(); })) {
    return altered;
  }
  return host_status().disc_altered;
}

bool quitLosesWrites() {
  return koncpc_quit_has_unsaved(driveAltered(), subcycle_bridge_ide_altered());
}

namespace {
void finish_recordings() {
  struct Rec {
    const char* name;
    RecordingStopResult result;
  };
  Rec const recs[] = {
      {"WAV", g_wav_recorder.stop_and_report()},
      {"YM", g_ym_recorder.stop_and_report()},
      {"AVI", g_avi_recorder.stop_and_report()},
  };
  for (const Rec& r : recs) {
    if (!r.result.was_recording) continue;
    if (!r.result.error.empty()) {
      LOG_ERROR(r.name << " recording " << r.result.path
                       << " not fully written: " << r.result.error);
    } else {
      LOG_INFO(r.name << " recording " << r.result.path << " finished at exit");
    }
  }
  if (g_session.state() != SessionState::RECORDING) return;
  std::string const& path = g_session.path();
  // Held: a `session stop` on the IPC thread may be ending it as well.
  if (!session_stop()) {
    LOG_ERROR("Session recording " << path << " not finished: machine busy");
  } else if (!g_session.error().empty()) {
    LOG_ERROR("Session recording "
              << path << " not fully written: " << g_session.error());
  } else {
    LOG_INFO("Session recording " << path << " finished at exit");
  }
}

// libcurl wants curl_global_init() once, on one thread, before any other
// call: the update checker's thread and the M4 board's HTTPGET (which would
// otherwise make it implicitly, which is not thread-safe) both use it. So it
// is the first thing koncpc_main() does, before any thread starts, and
// doCleanUp() makes the matching curl_global_cleanup() once the checker is
// stopped and the Z80 thread joined (or is the thread cleaning up). Not at
// exit(): quitNow() ends in _exit(), which runs no atexit handler.
#ifdef HAS_LIBCURL
bool g_fetch_library_ready = false;
#endif

void init_fetch_library() {
#ifdef HAS_LIBCURL
  if (g_fetch_library_ready) return;
  g_fetch_library_ready = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
  if (!g_fetch_library_ready) {
    LOG_ERROR("curl_global_init failed: no update checks or M4 HTTPGET");
  }
#endif
}

void cleanup_fetch_library() {
#ifdef HAS_LIBCURL
  if (!g_fetch_library_ready) return;
  g_fetch_library_ready = false;
  // An M4 download notices its cancellation within a second or so. One that
  // still sits in the resolver keeps the library: the process ends anyway.
  if (!m4net::wait_for_workers(1500)) return;
  curl_global_cleanup();
#endif
}
void doCleanUp(bool write_back_discs, bool save_config) {
#ifdef _WIN32
  timeEndPeriod(1);
#endif
  // A GUI Step Out in flight on its own worker thread (see dbg_step_out())
  // still touches z80/CPC state; wait for it (bounded by its own 5s
  // timeout) before the teardown below starts pausing/joining the Z80
  // thread out from under it.
  ui_host().await_background_work();
  // A --connect frontend's session presents into the video torn down below.
  koncpc_connect_stop();
  // Before the config save below: it copies the last check into CPC.updates.
  updater_stop();
  // The binary server goes first, while the frame runner is still alive: a
  // client request may hold a pause lease that waits for the runner to go
  // idle. stop() tells the clients and joins every server thread.
  kcpc_host_stop();
  // Shutdown ordering — three constraints that together force this dance:
  //
  //  1. Z80 thread reads pbRAM/pbROM/MF2ROM and disk buffers from inside
  //     z80_execute() and z80_OUT_handler.  Freeing those before the thread
  //     stops causes a segfault (KERN_INVALID_ADDRESS in z80_OUT_handler).
  //  2. Z80 thread writes pfoPrinter from the printer-port hook until its
  //     very last instruction.  Closing the file before the thread stops
  //     truncates final printer output (style 11 regression).
  //  3. Setting g_z80_thread_quit alone is not enough: the Z80 may be deep
  //     inside z80_execute() and won't observe the flag until it returns
  //     at the next frame/sound boundary.  On macOS CI this can take long
  //     enough to hit the 15-minute job timeout.
  //
  // Solution: pause-and-wait FIRST, but ONLY if the quit flag isn't already
  // set.  When KONCPC_EXIT is processed inside the Z80 thread, cleanExit()
  // sets g_z80_thread_quit and pushes SDL_EVENT_QUIT before returning; by
  // the time the render thread reaches doCleanUp(), the Z80 has typically
  // already exited its loop.  In that case a lease wait would only time out
  // (it spins until g_z80_idle goes true, which the now-dead Z80 thread will
  // never set).  Skip it and join directly.
  //
  // For the "render thread initiated quit" path (e.g. SDL_QUIT from the
  // window close button or F10 menu), the Z80 is still actively running
  // inside z80_execute() and we DO need pause+going idle before join.
  //
  //  4. A plain WaitImmediately lease is NOT sufficient: the Z80 thread sets
  //     g_z80_idle=false before z80_execute() and only re-enters the
  //     paused/idle branch at the top of its loop.  abort() makes
  //     signal_ready a no-op and releases the render thread's wait so neither
  //     thread can be left spinning on the frame signal during teardown; then
  //     wait() drives the Z80 to its idle paused branch. A pause lease
  //     keeps concurrent Resume from defeating either step.
  if (g_z80_thread.joinable() &&
      std::this_thread::get_id() != g_z80_thread.get_id()) {
    if (!g_z80_thread_quit.load(std::memory_order_relaxed)) {
      {
        CpcPauseLease lease(CpcPauseLeaseMode::PauseOnly);
        g_frame_signal
            .abort();  // make signal_ready a no-op + release render wait
        if (!lease.wait()) {
          // Still join below: freeing the machine under a thread that is
          // mid-frame would crash, so a stuck thread hangs exit instead --
          // now with the reason in the log.
          LOG_ERROR("Shutdown: Z80 thread is not responding; waiting to join");
        }
        g_z80_thread_quit.store(true, std::memory_order_relaxed);
      }
      cpc_resume();
    }
    g_frame_signal.abort();  // belt-and-suspenders during teardown
    g_z80_thread.join();
    // One that quit from inside its turn never said so: a lease taken below
    // would wait for it.
    g_z80_idle.store(true, std::memory_order_seq_cst);
  } else if (g_z80_thread.joinable()) {
    // Self-join from the Z80 thread itself — can't pause-wait, just signal
    // and detach; _exit() in the caller handles the rest.
    g_z80_thread_quit.store(true, std::memory_order_relaxed);
    g_frame_signal.abort();
    g_z80_thread.detach();
  }

  // The frame runner has ended (or is this thread): nothing publishes now.
  // The ring's name goes here on every exit path that cleans up, a signal's
  // included; one that skips cleanup leaves a name the next process with
  // this pid replaces.
  fb_publish_stop();

  // A recording still running is finished like a stop: the WAV's and AVI's
  // sizes and index written, the YM (held until now) saved, the session's
  // last events and their count. Every exit that
  // cleans up comes here, a quit, -E, a first signal or a window close
  // included; quitNow() ends in _exit(), so no destructor would do it
  // (beads-vtww). The frame runner has ended, so nothing captures while
  // they stop. A stop waits for the AVI's writer to drain at most four
  // queued frames; a disc that hangs it hangs the exit, as it would have
  // hung the frame runner before, and a second signal still ends the
  // process at once.
  finish_recordings();

  // The machine is stopped for good: the eject below is only queued and is
  // never applied, so a disc's unsaved writes are written back here or not
  // at all (beads-lgul).
  if (write_back_discs) subcycle_bridge_write_back_discs();
  // A battery asks nobody: also when the user gave up the discs' writes.
  subcycle_bridge_keep_silicon_disc();
  // Saved after the write-back: a zipped disc's writes went to a DSK beside
  // the archive, staged for the Recent list as on an eject (beads-8c1o).
  if (save_config) {
    ipc_mru_apply_staged(false);
    koncpc_autosave_configuration();
  }
  printer_stop();
  // Stop the text servers BEFORE the machine memory is freed: their stop()
  // joins the server threads, so an in-flight lease-holding command (rom
  // load/unload/info, load .bin) finishes first instead of racing the frees
  // below (beads-nzhe review r4). The M4 HTTP server reads memmap_ROM from
  // its own thread (/roms.json), so it joins here too. Idempotent — the tail
  // calls are no-ops.
  g_telnet.stop();
  g_ipc->stop();
  g_m4_http.stop();
  emulator_shutdown();
  dsk_eject(&driveA);
  dsk_eject(&driveB);
  tape_eject();

  symbiface_cleanup();
  m4board_cleanup();
#ifdef KONCPC_SDL
  joysticks_shutdown();
#endif
  // Before audio_shutdown()/SDL_Quit(): the tape line I/O owns SDL audio
  // streams and an audio-device event watch that neither of them knows about.
  tape_line_audio_shutdown();
  audio_shutdown();
#ifdef KONCPC_SDL
  video_clear_topbar();
#endif
  video_shutdown();

#ifdef DEBUG
  if (pfoDebug) {
    fclose(pfoDebug);
  }
#endif

  cleanup_fetch_library();

#ifdef KONCPC_SDL
  SDL_Quit();
#endif
}

// The main thread's teardown: writes back every unsaved write unless the user
// was asked and chose to drop them.
[[noreturn]] void quitNow(int returnCode, bool user_was_asked);
}  // namespace

void cleanExit(int returnCode, bool askIfUnsaved) {
  // Only the main (render) thread is allowed to run SDL_Quit(): it's the
  // thread that owns the video subsystem and lives inside SDL_PumpEvents().
  // Any other thread calling doCleanUp() directly races with the pump loop
  // and can segfault at PC=0 when SDL nulls the video driver's PumpEvents
  // function pointer out from under it.  Macos UI ops (the confirm-quit
  // dialog below) are also main-thread-only.  So we check the thread FIRST,
  // before any UI, and route off-main callers through SDL_EVENT_QUIT:
  //
  //   - Z80 thread  → push SDL_EVENT_QUIT; loop exits via g_z80_thread_quit
  //   - IPC / HTTP / telnet / any other aux thread  → push SDL_EVENT_QUIT
  //   - Main thread → safe to run the confirm dialog + doCleanUp() + _exit()
  //
  // The render thread's SDL_EVENT_QUIT handler calls cleanExit() recursively,
  // at which point we land in the main-thread branch and do the real
  // teardown (including the confirm dialog if askIfUnsaved was set — the
  // returnCode and askIfUnsaved carry through g_quit_mailbox). Headless mode
  // polls no SDL events, so its main loop takes the mailbox directly.
  //
  // `is_not_main` is framed defensively: if g_main_thread_id hasn't been
  // captured yet (early-init path), we *assume* we're on main.  That
  // preserves the pre-fix behaviour during startup and keeps us from
  // infinitely pushing SDL_EVENT_QUIT to ourselves before the main loop
  // has a chance to spin.
  const auto tid = std::this_thread::get_id();
  const bool is_z80_self =
      g_z80_thread.joinable() && tid == g_z80_thread.get_id();
  const bool is_not_main =
      (g_main_thread_id != std::thread::id{}) && (tid != g_main_thread_id);

  if (is_z80_self || is_not_main) {
    g_quit_mailbox.post(returnCode, askIfUnsaved);
    if (is_z80_self) {
      // Z80 self-quit also has to break its own loop.  Aux threads don't
      // need this bit — the main thread handles shutdown orchestration.
      g_z80_thread_quit.store(true, std::memory_order_relaxed);
    }
#ifdef KONCPC_SDL
    SDL_Event qe = {};
    qe.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&qe);
#endif
    return;
  }

  // Main thread (or early-init pre-capture): safe to prompt and tear down.
  // The updater's quit the user has just answered is not asked again
  // (koncpc_update_quit_answer_holds() says when an answer still stands).
  // Used once: any other quit forgets it and asks as usual.
  const auto answer = std::exchange(g_update_quit_answered, std::nullopt);
  if (!koncpc_quit_can_prompt(g_headless, askIfUnsaved, g_no_dialogs)) {
    quitNow(returnCode, false);
  }
  const auto mask = unsavedMask();
  if (!mask) return;
  if (answer) {
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - answer->when);
    if (koncpc_update_quit_answer_holds(askIfUnsaved, answer->unsaved, *mask,
                                        elapsed.count())) {
      LOG_INFO("updater: the quit to install, answered " << elapsed.count()
                                                         << " ms ago");
      quitNow(returnCode, answer->asked);
    }
  }
  const bool asked = *mask != 0;
  if (asked && !userConfirmsQuitWithoutSaving(*mask)) {
    return;
  }
  quitNow(returnCode, asked);
}

void cleanExitQuitAnyway(int returnCode) { quitNow(returnCode, true); }

bool koncpc_confirm_update_quit() {
  // The question a gesture's quit asks (cleanExit(0) on the main thread).
  g_update_quit_answered.reset();
  if (!koncpc_quit_can_prompt(g_headless, true, g_no_dialogs)) return true;
  const auto mask = unsavedMask();
  if (!mask) return false;
  const bool asked = *mask != 0;
  if (asked && !userConfirmsQuitWithoutSaving(*mask)) {
    LOG_INFO("updater: quit to install declined at the unsaved-changes dialog");
    return false;
  }
  LOG_INFO(
      "updater: quit to install agreed ("
      << (asked ? "answered at the unsaved-changes dialog" : "nothing unsaved")
      << ")");
  // The updater quits the app a moment later. If it never does, or the
  // discs change first, the next quit asks again.
  g_update_quit_answered =
      UpdateQuitAnswer{asked, *mask, std::chrono::steady_clock::now()};
  return true;
}

namespace {
[[noreturn]] void quitNow(int returnCode, bool user_was_asked) {
  // Persist settings on a clean exit, so a change survives without an
  // explicit Options▸Save.  Restricted to a successful GUI exit: that is the
  // state worth recording.  printer / scr_window are restored to the
  // captured intent (refreshed by Options▸Save via
  // koncpc_capture_config_intent) so runtime mutations cannot poison the file.
  // A --connect frontend keeps its config as it found it: which keys are its
  // own and which the core's is beads-3sp.5 (decision D-E).
  doCleanUp(koncpc_quit_writes_back_discs(user_was_asked),
            returnCode == 0 && !g_headless && g_config_loaded &&
                !koncpc_connect_mode());
  _exit(returnCode);
}
}  // namespace

#ifdef KONCPC_SDL
namespace {
// Host mouse motion and buttons, to every CPC mouse that is plugged in.
void feed_mouse_devices(float dx, float dy, uint32_t buttons) {
  if (g_amx_mouse.enabled) amx_mouse_update(dx, dy, buttons);
  if (g_symbiface.enabled) symbiface_mouse_update(dx, dy, buttons);
}

void handle_mouse_joystick_button(const SDL_MouseButtonEvent& event,
                                  std::atomic<byte> keyboard_matrix[],
                                  bool pressed) {
  if (CPC.joystick_emulation == JoystickEmulation::Mouse) {
    if (event.button == 1)
      applyKeypress(CPC.InputMapper->CPCscancodeFromCPCkey(CPC_J0_FIRE1),
                    keyboard_matrix, pressed);
    if (event.button == 3)
      applyKeypress(CPC.InputMapper->CPCscancodeFromCPCkey(CPC_J0_FIRE2),
                    keyboard_matrix, pressed);
  }
}
}  // namespace
#endif

// ---- One emulated frame, shared by both loops (beads-cv2.2) ----
//
// The GUI's Z80 thread (z80_thread_main) and the -H main loop used to carry
// two near-identical copies of everything below, and they drifted. Each
// per-frame duty now exists once; the loops keep only what differs (see
// emu_frame.h).
namespace {
// The previous frame's exit condition: frameskip decides only on frame
// boundaries, never mid-frame. Both loops never run at once.
dword g_last_exit_condition = EC_FRAME_COMPLETE;
// Residual "render-wait" metric (from the U1 baseline): time the Z80 thread
// spends in signal_ready() — now just a mutex+notify, so the [fps] log reads
// ~0, confirming the decouple holds (it was 15-45% before the ring). Always 0
// under -H, which has no render thread.
uint64_t g_render_wait_accum = 0;

// FPS counter: publish stats once per second.
void publish_frame_stats() {
  uint64_t const perfNow = host_perf_counter();
  if (perfNow < perfTicksTargetFPS) return;
  dwFPS = dwFrameCount;
  dwFrameCount = 0;
  perfTicksTargetFPS = perfNow + perfFreq;

  // Average time/frame the Z80 thread spent waking the render thread, and
  // its % of wall-clock. It never waits for a frame to be drawn, so both are
  // ~0.
  double const render_wait_ms =
      dwFPS ? static_cast<double>(g_render_wait_accum) * 1000.0 /
                  static_cast<double>(perfFreq) / dwFPS
            : 0.0;
  double const render_wait_pct = static_cast<double>(g_render_wait_accum) *
                                 100.0 / static_cast<double>(perfFreq);
  g_render_wait_accum = 0;

  // Opt-in once-per-second FPS log (run with --fps, or --debug) — a
  // passive, tail-able steady-FPS readout that doesn't perturb the
  // emulation the way an IPC `wait vbl` probe does.
  if (g_log_fps || g_debug) {
    // Split the frame: machine = subcycle_bridge_frame (Z80+devices+blit+
    // debug_sync, the z80Start..z80End region) minus the pacer's sleep;
    // total = whole emu-loop iteration, sleep included. machine≈total
    // localizes the cost inside the machine frame; total>>machine on an
    // unpaced run points at the wrapper (audio/keyboard/signal/timing).
    double const machine_ms =
        frameTimeSamples ? static_cast<double>(z80TimeAccum) * 1000.0 /
                               static_cast<double>(perfFreq) / frameTimeSamples
                         : 0.0;
    double const total_ms =
        frameTimeSamples ? static_cast<double>(frameTimeAccum) * 1000.0 /
                               static_cast<double>(perfFreq) / frameTimeSamples
                         : 0.0;
    printf(
        "[fps] %3u FPS  %3u%% speed  | render-wait %.1f ms/f (%2.0f%%)  "
        "| "
        "machine %.1f ms/f  total %.1f ms/f\n",
        dwFPS, dwFPS * 100u / static_cast<unsigned>(1000.0 / FRAME_PERIOD_MS),
        render_wait_ms, render_wait_pct, machine_ms, total_ms);
    fflush(stdout);
  }

  // The frame runner is the only writer: read, update, publish.
  HostFrameMetrics metrics = host_frame_metrics();
  if (frameTimeSamples > 0) {
    double const ticksToUs = 1000000.0 / static_cast<double>(perfFreq);
    metrics.frame_time_avg_us = static_cast<float>(
        static_cast<double>(frameTimeAccum) / frameTimeSamples * ticksToUs);
    metrics.frame_time_min_us =
        static_cast<float>(static_cast<double>(frameTimeMin) * ticksToUs);
    metrics.frame_time_max_us =
        static_cast<float>(static_cast<double>(frameTimeMax) * ticksToUs);
    metrics.display_time_avg_us =
        static_cast<float>(static_cast<double>(displayTimeAccum.exchange(
                               0, std::memory_order_relaxed)) /
                           frameTimeSamples * ticksToUs);
    metrics.sleep_time_avg_us = static_cast<float>(
        static_cast<double>(sleepTimeAccum) / frameTimeSamples * ticksToUs);
    metrics.z80_time_avg_us = static_cast<float>(
        static_cast<double>(z80TimeAccum) / frameTimeSamples * ticksToUs);
  }
  frameTimeAccum = 0;
  frameTimeMin = UINT64_MAX;
  frameTimeMax = 0;
  sleepTimeAccum = 0;
  z80TimeAccum = 0;
  frameTimeSamples = 0;

  metrics.audio_underruns = audio_underrun_count;
  metrics.audio_near_underruns = audio_near_underrun_count;
  metrics.audio_pushes = audio_push_count;
  if (audio_push_count == 0) {
    metrics.audio_queue_avg_ms = 0;
    metrics.audio_queue_min_ms = 0;
    metrics.audio_push_interval_max_us = 0;
  } else {
    // Convert queue depth from bytes to milliseconds of listening
    double const avg_bytes = audio_queue_sum_bytes / audio_push_count;
    int frame_size = CPC.snd_stereo ? 4 : 2;  // 16-bit stereo=4, mono=2
    if (CPC.snd_bits == 0) frame_size /= 2;   // 8-bit halves it
    int const sample_rate = freq_table[CPC.snd_playback_rate];
    double const bytes_per_ms = sample_rate * frame_size / 1000.0 * audio_ratio;
    metrics.audio_queue_avg_ms = static_cast<float>(avg_bytes / bytes_per_ms);
    metrics.audio_queue_min_ms =
        static_cast<float>(audio_queue_min_bytes / bytes_per_ms);
    metrics.audio_push_interval_max_us = static_cast<float>(
        static_cast<double>(audio_push_interval_max) * 1000000.0 / perfFreq);
  }
  host_frame_metrics_publish(metrics);
  audio_underrun_count = 0;
  audio_near_underrun_count = 0;
  audio_push_count = 0;
  audio_queue_sum_bytes = 0;
  audio_queue_min_bytes = INT_MAX;
  audio_push_interval_max = 0;
}

// Frame runner only: the last frame was not converted for the window.
bool g_frame_unblitted = false;

// Run one whole frame of the pin-level board and return its exit condition.
// Keyboard comes from the published matrix (so autotype/IPC/session all work);
// audio uses the existing SDL push path. `hand_over` (may be null) gets the
// finished picture to whoever shows it.
dword run_machine_frame(bool limit_now, void (*hand_over)()) {
  if (!subcycle_bridge_active()) {
    // The sub-cycle board is the only engine; without it there is no
    // frame to run (start failure is fatal at init).
    host_delay_ms(1);
    return EC_FRAME_COMPLETE;
  }
  subcycle_bridge_sync_probe();  // list edits made while paused reach
                                 // the probe before this frame runs
  uint8_t rows[16];
  for (int i = 0; i < 16; i++)
    rows[i] = keyboard_matrix_live[i].load(std::memory_order_relaxed);
  if (tape_line_in_active())  // mic -> Schmitt -> the deck's line queue
    tape_line_in_pump(*subcycle_bridge_machine());
  // Blit at presentation rate, not emulation rate: the bridge's scaled
  // blit is a second full-frame format conversion (the machine's video
  // device already rendered into its own fb — that cost is inherent,
  // like the legacy renderer's). An uncapped run emits thousands of
  // frames a second while the render side consumes ~60; converting
  // every one of them was measured at ~2 ms/frame — a 6× cap on the
  // Fast tier under §8.3. The same goes for a paced machine above real
  // time, up to 400 frames a second. At real time and below every frame is
  // converted. The window is at most one presentation period stale, and a
  // machine that pauses shows its last frame (show_unblitted_frame()).
  // Screenshots and recordings take the machine's own frame.
  static BlitThrottle blit_throttle;
  const bool every_frame =
      limit_now && subcycle_bridge_speed() <= FramePacer::kRealTimeSpeed;
  // A frame auto frameskip drops is never published, so its blit would be
  // wasted: skipping the conversion is the time frameskip wins back.
  const bool blit_due = !CPC.skip_rendering &&
                        blit_throttle.due(host_perf_counter(),
                                          host_perf_frequency(), every_frame);
  g_frame_unblitted = !blit_due;
  const std::vector<int16_t>& frame_audio =
      subcycle_bridge_frame(rows, blit_due ? back_surface : nullptr, limit_now);
  // The recorders take every frame's samples here, before any of the audio
  // device's gates (sound on, not paused, a device open, its queue not full):
  // a recording is the machine's output, on a headless core too (beads-vtww).
  if (g_wav_recorder.is_recording() && !frame_audio.empty()) {
    g_wav_recorder.write_samples(
        reinterpret_cast<const uint8_t*>(frame_audio.data()),
        static_cast<uint32_t>(frame_audio.size() * sizeof(int16_t)));
  }
  if (g_avi_recorder.is_recording()) {
    g_avi_recorder.capture_audio_samples(frame_audio.data(),
                                         frame_audio.size());
  }
  if (!frame_audio.empty() && CPC.snd_enabled &&
      !g_emu_paused.load(std::memory_order_relaxed)) {
    audio_push_buffer(reinterpret_cast<const byte*>(frame_audio.data()),
                      static_cast<int>(frame_audio.size() * sizeof(int16_t)));
  }
  if (tape_line_out_active())  // wires -> jack (data + motor carrier)
    tape_line_out_pump(*subcycle_bridge_machine());
  // Signal autotype only when the firmware ACTUALLY read the keyboard
  // this frame (machine-side PSG port-A read detection — the engine=1
  // equivalent of the legacy PPI read handler). Treating every
  // completed frame as a scan made autotype type blindly during BOOT,
  // before the firmware listens — eating the leading autocmd
  // characters (`run"hello` arrived as `un3hello` in the e2e dsk test).
  g_engine1_scanned_rows = subcycle_bridge_scanned_key_rows();
  if (g_engine1_scanned_rows != 0) g_keyboard_scanned = true;
  // Picture and sound have left; only now wait out the frame's real time. The
  // stop handling below stays after the wait: a stop it announces must find
  // this thread about to park.
  if (hand_over != nullptr && subcycle_bridge_frame_whole()) hand_over();
  subcycle_bridge_pace();
  // Wave-1 debug shim: mirror bench lists into the probe, publish the
  // machine's registers into the legacy view struct, and surface a
  // latched probe hit as the legacy breakpoint flow (pause, DevTools,
  // IPC "wait bp") — all existing debug UX, pin-level truth.
  return subcycle_bridge_debug_sync() ? EC_BREAKPOINT : EC_FRAME_COMPLETE;
}

// Engine=1: the sub-cycle PPI/PSG read the keyboard directly and bypass
// the legacy PPI I/O handler that calls notify_scanned(). Relay the rows
// the firmware actually scanned this frame so the KeyboardManager's
// BufferedUntilRead mode can release a held key once its row was read
// (matches the legacy per-read notify).
void relay_scanned_rows() {
  if (!subcycle_bridge_active()) return;
  // Captured once at frame run (read-and-clear source) — see
  // g_engine1_scanned_rows; a second take here would always read 0.
  uint16_t const scanned = g_engine1_scanned_rows;
  for (int krow = 0; krow < 16; ++krow)
    if (scanned & (1u << krow))
      // Value-aware: confirm only keys actually present in the snapshot
      // the firmware read this frame (keyboard_matrix_live is stable
      // between this frame's publish and here), so a key set mid-frame
      // stays held.
      g_keyboard_manager.notify_scanned(
          krow, keyboard_matrix_live[krow].load(std::memory_order_relaxed));
}

void record_frame_timing() {
  uint64_t const now = host_perf_counter();
  if (lastFrameStart > 0) {
    uint64_t const elapsed = now - lastFrameStart;
    frameTimeAccum += elapsed;
    frameTimeMin = std::min(elapsed, frameTimeMin);
    frameTimeMax = std::max(elapsed, frameTimeMax);
    frameTimeSamples++;
  }
  lastFrameStart = now;
}

// Session recording: keyboard snapshot per frame. Session playback: replay
// this frame's events.
void session_frame() {
  if (g_session.state() == SessionState::RECORDING) {
    uint8_t rows[16];
    // Record the pending matrix for the next frame, including mouse motion.
    kbd_matrix_read(keyboard_matrix, rows);
    for (int row = kKbdMatrixRows; row < 16; row++)
      rows[row] = keyboard_matrix[row].load(std::memory_order_relaxed);
    g_session.record_keys(rows);
    g_session.record_frame_sync();
  }

  if (g_session.state() == SessionState::PLAYING) {
    SessionEvent evt;
    while (g_session.next_event(evt)) {
      if (evt.type == SessionEventType::KEY_DOWN) {
        int const row = (evt.data >> 8) & 0x0F;
        keyboard_matrix[row].store(static_cast<byte>(evt.data & 0xFF),
                                   std::memory_order_relaxed);
      }
    }
    if (!g_session.advance_frame()) session_give_back_machine();
  }
}

// Auto-type: drain the queue, synchronized with CPC keyboard scans. Only
// inject key changes after the firmware has read the matrix, so keys aren't
// changed mid-scan. Fallback after kAutotypeScanTimeoutFrames for programs
// that don't scan the keyboard (e.g. during loading).
void autotype_frame() {
  if (!g_autotype_queue.is_active()) return;
  bool do_tick = false;
  if (g_keyboard_scanned) {
    g_keyboard_scanned = false;
    g_keyboard_scan_timeout = 0;
    do_tick = true;
  } else if (++g_keyboard_scan_timeout >= kAutotypeScanTimeoutFrames) {
    g_keyboard_scan_timeout = 0;
    do_tick = true;
  }
  if (!do_tick) return;
  // SHIFT and CONTROL held by ~+KEY~ go with every key typed until ~-KEY~:
  // a key pressed on its own would let go of them.
  static CPCScancode held = 0;
  if (!g_autotype_queue.is_active()) held = 0;
  g_autotype_queue.tick(
      [](uint16_t cpc_key, bool pressed) {
        // A break only satisfies a WAITBREAK when it fired AFTER the
        // last typed keystroke (i.e. was caused by what autotype just
        // typed) — clear the latch on every key PRESS so a boot-time
        // break can't pre-satisfy a later WAITBREAK. Releases don't
        // clear: `call 0`'s break can land between RETURN's press and
        // its release tick, and must survive to the WAITBREAK.
        if (pressed) g_waitbreak_latch = false;
        CPCScancode const scancode = CPC.InputMapper->CPCscancodeFromCPCkey(
            static_cast<CPC_KEYS>(cpc_key));
        held = autotype_held_modifiers(held, scancode, pressed);
        applyKeypressDirect(pressed ? scancode | held : scancode,
                            keyboard_matrix, pressed);
      },
      [](uint16_t cmd) -> bool {
        koncpc_menu_action(static_cast<int>(cmd));
        // KONCPC_WAITBREAK blocks the queue until the next breakpoint
        // fires (emu_handle_stop() then calls g_autotype_queue.resume()).
        // A break that already fired while the WAITBREAK was still
        // queued (latched there) satisfies it immediately.
        if (cmd == KONCPC_WAITBREAK && g_waitbreak_latch) {
          g_waitbreak_latch = false;
          return false;
        }
        return cmd == KONCPC_WAITBREAK;
      });
}

// Everything that follows a completed frame, in this order.
void frame_epilogue() {
  // An injected binary waits for the firmware's MC START PROGRAM. A
  // prepared ROM may never build the jumpblock, so allow direct entry
  // after another five seconds of emulated frames.
  constexpr unsigned int kJumpblockGraceFrames = 250;
  dwFrameCountOverall++;
  if (g_injection.load() == InjectionState::Waiting &&
      ++g_injection_frames > CPC.boot_time &&
      (g_injection_frames - CPC.boot_time > kJumpblockGraceFrames ||
       koncpc_firmware_jumpblock_ready())) {
    g_injection.store(InjectionState::Ready);
  }
  dwFrameCount++;

  relay_scanned_rows();
  g_keyboard_manager.update(keyboard_matrix, dwFrameCountOverall);

  record_frame_timing();

  // Exit-after checks (--exit-after N frames or N ms)
  if (g_exit_mode == EXIT_FRAMES && dwFrameCountOverall >= g_exit_target) {
    cleanExit(0, false);
  }
  if (g_exit_mode == EXIT_MS &&
      (host_ticks_ms() - g_exit_start_ticks) >= g_exit_target) {
    cleanExit(0, false);
  }

  ipc_check_vbl_events();

  // M4 Board activity LED countdown (1 per frame at 50fps)
  if (g_m4board.activity_frames > 0) g_m4board.activity_frames--;

  // The page for the plotter preview, when it is open.
  plotter_view_service_frame();
  // And the colours, the ASIC and the chips' registers, for the windows that
  // show them.
  gfx_palette_service_frame();
  asic_view_service_frame();
  chip_view_service_frame();

  // YM register recording: capture PSG state once per VBL
  if (g_ym_recorder.is_recording()) {
    g_ym_recorder.capture_frame(PSG.RegisterAY.Index,
                                subcycle_bridge_take_env_shape_written());
  }

  // AVI video: the machine's own frame, which stays still until the next
  // frame starts, copied for the recorder's thread to encode (beads-vtww).
  // Every frame has one, frameskip or not.
  static_assert(AviRecorder::kDefaultSourceWidth == subcycle::kFbWidth &&
                AviRecorder::kDefaultSourceHeight == subcycle::kFbHeight);
  if (g_avi_recorder.is_recording()) {
    g_avi_recorder.capture_video_frame(subcycle_bridge_framebuffer());
  }

  session_frame();
  autotype_frame();

  g_telnet.drain_input();

  // KCPC: count the frame and run the reads clients queued for this boundary.
  kcpc_service_frame();
  ipc_publish_debug_context();
#ifdef KONCPC_MODERN_UI
  dbg::publish_local_debug_frame();
#endif

  // IPC frame step. This thread published the snapshot this frame began
  // with, so the current serial is that frame's.
  if (g_ipc->frame_step_tick(
          g_kbd_publish_serial.load(std::memory_order_relaxed))) {
    CpcRunCause done;
    done.reason = CpcStopReason::StepDone;
    cpc_pause(done);
    g_ipc->notify_frame_step_done();
  }
}
}  // namespace

bool emu_frame_step_active() { return g_ipc->frame_step_active.load(); }

uint64_t emu_arm_frame_step(int frames) {
  return g_ipc->arm_frame_step(frames);
}

void emu_cancel_frame_step(uint64_t ticket) {
  g_ipc->cancel_frame_step(ticket);
}

EmuFrameResult emu_handle_stop() {
  if (z80.breakpoint_reached || z80.watchpoint_reached) {
    g_trace.dump_if_crash();
    if (g_exit_on_break) {
      cleanExit(1, false);
    }
    imgui_state.show_devtools = true;
    // No cpc_pause() here: engine breakpoints are committed atomically in
    // debug_sync before their hit is published. Re-pausing here would let
    // this older stop overtake a newer IPC `run`.
    z80.step_in = 0;
    return EmuFrameResult::kStopped;
  }
  if (z80.step_in >= 2) {
    // Step In or Step Out finished. cpc_pause(), not a bare CPC.paused write:
    // it settles g_emu_paused, the audio pause and the announced state
    // together.
    CpcRunCause done;
    done.reason = CpcStopReason::StepDone;
    cpc_pause(done);
    z80.step_in = 0;
    return EmuFrameResult::kStopped;
  }
  // An old flavour breakpoint: clear it to let the Z80 move on, and make
  // sure we'll be here to rearm it at the next instruction.
  z80.break_point = Z80_BREAKPOINT_NONE;
  z80.trace = 1;
  // Release an autotype KONCPC_WAITBREAK that was waiting for this
  // break — or latch the break for a WAITBREAK still queued behind the
  // command that caused it (e.g. `call 0` executing before the queue
  // reaches its WAITBREAK).
  g_waitbreak_latch = true;
  g_autotype_queue.resume();
  return EmuFrameResult::kBreakAbsorbed;
}

EmuFrameResult emu_run_frame(void (*hand_over)()) {
  // Publish a consistent snapshot of the pending keyboard state for this
  // frame's firmware scan (see publish_keyboard_snapshot).
  publish_keyboard_snapshot();

  publish_frame_stats();

  // Pacing is forced on while autotype is active so the Z80 stays at the pace
  // of [system] speed: the autotype is paced by the firmware's keyboard scans
  // (with a frame-based timeout fallback), which is only meaningful
  // at a steady speed — an uncapped Z80 would drain the queue during a busy CPU
  // stretch (e.g. while BASIC executes a typed command) and drop the keys it
  // isn't reading. The pacing itself is the bridge's own frame deadline.
  const bool limit_now = CPC.limit_speed || g_autotype_queue.is_active();

  // Auto frameskip keys on the pacer's verdict on the previous frame
  // (beads-af0k): skip this one's render only if that frame ran late.
  static unsigned consecutive_skips = 0;
  CPC.skip_rendering = frameskip_should_skip(
      g_last_exit_condition == EC_FRAME_COMPLETE, limit_now, CPC.frameskip,
      subcycle_bridge_frame_was_late(), consecutive_skips);
  consecutive_skips = CPC.skip_rendering ? consecutive_skips + 1 : 0;

  uint64_t const z80Start = host_perf_counter();
  dword const exit_condition = run_machine_frame(limit_now, hand_over);
  // The pacer sleeps inside the machine frame; book it as sleep, not machine.
  uint64_t const slept = subcycle_bridge_take_sleep_ticks();
  sleepTimeAccum += slept;
  z80TimeAccum += host_perf_counter() - z80Start - slept;
  g_last_exit_condition = exit_condition;

  // Publish the level and decoded bits together, even on a breakpoint.
  if (CPC.tape_motor && CPC.tape_play_button) {
    host_tape_push_wave(bTapeLevel);
  }
  host_tape_publish(CPC.tape_motor, CPC.tape_play_button);

  if (exit_condition == EC_BREAKPOINT) return emu_handle_stop();

  if (z80.break_point == Z80_BREAKPOINT_NONE) {
    LOG_DEBUG("Rearming EC_BREAKPOINT.");
    z80.break_point = 0;  // set break point for next time
  }
  frame_epilogue();
  return EmuFrameResult::kFrameComplete;
}

namespace {
// The frame runner is parked. Time spent in a stop somebody was told about (a
// pause, a breakpoint, the end of a step) is not caught up afterwards: it was
// repaid as a burst of unpaced frames when the stop was shorter than the
// pacer's quarter second (beads-drzi). A pause lease alone is not such a
// stop: the frames it holds up are made up, so a client that writes all the
// time does not slow the machine down.
void emu_note_stop_for_pacing() {
  if (cpc_announced_stopped()) subcycle_bridge_pacing_stopped();
}
}  // namespace

EmuFrameTurn::EmuFrameTurn(bool idle_after, void (*before_idle)())
    : idle_after_(idle_after) {
  // seq_cst on both sides of the handshake: see emu_frame.h.
  g_z80_idle.store(false, std::memory_order_seq_cst);
  if (g_emu_paused.load(std::memory_order_seq_cst)) {
    if (before_idle != nullptr) before_idle();
    g_z80_idle.store(true, std::memory_order_release);
    cpc_runner_parked();  // a stop asked for mid-frame has happened now
    emu_note_stop_for_pacing();
    return;
  }
  entered_ = true;
  t_frame_turn = true;
}

EmuFrameTurn::~EmuFrameTurn() {
  if (!entered_) return;
  t_frame_turn = false;
  if (idle_after_) g_z80_idle.store(true, std::memory_order_release);
}

std::optional<EmuFrameResult> emu_headless_turn() {
  EmuFrameTurn const turn(/*idle_after=*/true);
  if (!turn.entered()) return std::nullopt;
  EmuFrameResult const result = emu_run_frame();
  if (result == EmuFrameResult::kFrameComplete) {
#if defined(__APPLE__) && defined(KONCPC_SDL)
    // Update Dock icon with CPC screen preview (~1fps at 50fps emulation)
    // back_surface is already sized to CPC_RENDER_WIDTH x
    // CPC_VISIBLE_SCR_HEIGHT * scale
    if (back_surface && (dwFrameCountOverall % 50) == 0) {
      koncpc_update_dock_icon_preview(back_surface->pixels, back_surface->w,
                                      back_surface->h, back_surface->pitch, 0,
                                      0, back_surface->w, back_surface->h);
    }
#endif
    if (g_take_screenshot) {
      dumpScreen();
      g_take_screenshot = false;
    }
  }
  return result;
}

// The threaded GUI loop: the Z80 thread, the render thread's frame and the
// native-menu tick. The SDL-free build only runs the headless loop.
#ifdef KONCPC_SDL
// Z80 emulation thread — runs emu_run_frame() and hands each finished frame
// to the render thread. Used only in non-headless (GUI) mode; headless calls
// emu_run_frame() from the main loop.
//
// For each whole frame (emu_hand_frame_to_render, before the pacer's wait):
//   1. Calls video_ring_publish(), if the frame was converted for the window —
//      publishes the frame + advances back_surface
//   2. Calls g_frame_signal.signal_ready() — wakes the render thread (no wait)
// The render thread reads the latest published buffer independently and never
// blocks the Z80.

// The finished frame to the render thread; emu_run_frame() calls it before it
// waits for the frame's deadline.
void emu_hand_frame_to_render() {
  // Drive LED state and FPS text. The sub-cycle FDC Device is the only FDC.
  HostStatusView status;
  status.disc_altered = discsAltered();
  status.capture_drives();
  subcycle_bridge_disk_leds(status.drive_a_led, status.drive_b_led);
  if (CPC.scr_fps) {
    char chStr[15];
    snprintf(chStr, sizeof(chStr), "%3dFPS %3d%%", static_cast<int>(dwFPS),
             static_cast<int>(dwFPS) * 100 /
                 static_cast<int>(1000.0 / FRAME_PERIOD_MS));
    status.fps_text = chStr;
  }
  host_status_publish(status);

  // Finalise the write buffer (ASIC sprites must be drawn before publish)
  // then publish it to the ring and advance back_surface to a free buffer.
  // The Z80 keeps writing the new buffer; the render thread reads the
  // published one.  A frame that was not converted (frameskip, or a run above
  // real time between two blits) is not in the buffer, which still holds an
  // earlier picture: nothing is published, the previous frame stays current and
  // the same write buffer is reused next frame.
  if (!g_frame_unblitted) {
    back_surface = video_ring_publish();
  }

  // Wake the render thread (it reads the latest published buffer) WITHOUT
  // blocking: the triple-buffer ring gives the Z80 a free buffer to write,
  // so it never waits for render.  render-wait now measures ~0 (the
  // coupling this refactor removes).  The render thread reads
  // g_ring_published and drops intermediate frames if it falls behind.
  uint64_t const render_wait_t0 = host_perf_counter();
  g_frame_signal.signal_ready(CPC.skip_rendering);
  g_render_wait_accum += host_perf_counter() - render_wait_t0;
}

namespace {
// A paused window keeps showing the last frame published. If the machine
// stopped on one that was not converted (above real time, or frameskip), show
// it. Runs before the runner reports itself idle: until then the frame is its
// own.
void show_unblitted_frame() {
  if (!g_frame_unblitted) return;
  g_frame_unblitted = false;
  subcycle_bridge_repaint(back_surface);
  back_surface = video_ring_publish();
}

void z80_thread_main() {
  while (!g_z80_thread_quit.load(std::memory_order_relaxed)) {
    if (g_emu_paused.load(std::memory_order_relaxed)) {
      show_unblitted_frame();
      // Mark idle so pause-lease holders know we are safe to
      // inspect.
      g_z80_idle.store(true, std::memory_order_release);
      cpc_runner_parked();  // a stop asked for mid-frame has happened now
      emu_note_stop_for_pacing();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      continue;
    }
    EmuFrameTurn const turn(/*idle_after=*/false, show_unblitted_frame);
    if (!turn.entered()) continue;  // a pause landed; idle again

    EmuFrameResult const result = emu_run_frame(emu_hand_frame_to_render);
    // Half a frame is not shown.
    if (result != EmuFrameResult::kFrameComplete) g_frame_unblitted = false;

    if (result == EmuFrameResult::kStopped) {
      // Mid-frame stop: the render thread may be waiting in
      // try_wait_ready_for() for a frame that will never arrive (we stopped
      // before EC_FRAME_COMPLETE).  Send a skip wake-up so it unblocks, then
      // sees g_emu_paused=true and shows the paused overlay on its next
      // iteration.
      g_frame_signal.signal_ready(true);
    }
  }
}
}  // namespace

// One iteration of the GUI render path (non-headless).  Pulls the latest
// published frame and presents it (or shows the paused overlay), pumping SDL
// events while waiting so the macOS run loop stays alive.  Extracted so it can
// be driven both from the main loop and from a CADisplayLink/run-loop
// tick during native-menu tracking.  Returns true if the caller should skip the
// rest of its loop iteration (the quit path, which must not run the deferred
// video-reinit check).
namespace {
// The window is redrawn at most this often: faster than a 60 Hz display takes
// frames, so a paced session drops nothing.
constexpr uint64_t kMaxPresentsPerSecond = 70;

// When the window was last redrawn, running or paused (0: never).
uint64_t g_last_present = 0;

bool present_due(uint64_t now) {
  return g_last_present == 0 ||
         now - g_last_present >= host_perf_frequency() / kMaxPresentsPerSecond;
}

void present_frame_with_osd() {
  // Copy the latest published frame into the surface the flip reads.
  video_ring_present();
  // OSD text, copied under its lock: any thread may set it. Write onto the
  // presented frame (video_render_surface()), not the Z80's live write
  // buffer.
  std::string osd_text;
  {
    std::scoped_lock const lock(osd_mutex);
    if (host_ticks_ms() < osd_timing) osd_text = osd_message;
  }
  if (!osd_text.empty()) {
    print(
        static_cast<byte*>(video_render_surface()->pixels) + CPC.scr_line_offs,
        osd_text.c_str(), true);
  }
}

bool render_one_frame() {
  if (g_emu_paused.load(std::memory_order_relaxed)) {
    // Paused: ImGui over the last frame the machine finished. Nothing else
    // limits this loop when the display does not wait for vsync.
    uint64_t const now = host_perf_counter();
    if (present_due(now)) {
      g_last_present = now;
      present_frame_with_osd();
      video_display();
      video_display_b();
    }
    video_take_pending_window_screenshot();
    if (g_m4_http.is_running()) g_m4_http.drain_pending();
    if (m4board_take_reset_request()) emulator_reset();
    ipc_drain_input();
    std::this_thread::sleep_for(std::chrono::milliseconds(POLL_INTERVAL_MS));
    return false;
  }
  // Poll for the Z80 frame signal, pumping SDL events between attempts.
  // On macOS+Metal the Cocoa run loop must stay alive for CADisplayLink
  // and drawable-completion callbacks to fire; a bare condvar wait
  // starves it, and the present can then hang for the styles that spend
  // time in phase A before the GPU call (the CPU pixel filters).
  bool skip = false;
  while (!g_frame_signal.try_wait_ready_for(1, skip)) {
    SDL_PumpEvents();  // keep macOS/Metal run loop alive
    // Escape hatch: if the emulator got paused (e.g. focus loss /
    // auto_pause, IPC pause) or a quit was requested while we were
    // waiting, the Z80 thread stops producing frames and this loop
    // would spin forever — SDL_PumpEvents() only enqueues events, so
    // the window-close handler (SDL_PollEvent at the top of the loop)
    // never runs and the app looks frozen.  Bail to the outer loop,
    // which re-reads g_emu_paused and takes the paused-overlay branch
    // that both pumps AND polls events.
    if (g_emu_paused.load(std::memory_order_relaxed) ||
        g_z80_thread_quit.load(std::memory_order_relaxed) ||
        g_signal_quit.load(std::memory_order_relaxed) != 0) {
      return false;
    }
  }
  // Pace the present pipeline to display rate (F8): an uncapped emulation
  // publishes thousands of frames a second, and running the full present
  // (ring copy + texture upload + ImGui + scaled software blits) for each
  // one burns an entire core — on E-cores it starved the emulation thread
  // itself (§8.3 fast-E read 368 while the machine alone benches 656). The
  // ring already keeps only the newest frame; presenting it at ≤70 Hz shows
  // everything a real display could. A blocking-vsync present self-paces
  // below the threshold (60 Hz ≈ 16.7 ms > 1/70 s) and is unaffected.
  const uint64_t present_now = host_perf_counter();
  if (!present_due(present_now)) skip = true;
  if (skip) {
    // Skipped frame: nothing to present this time; just service pending
    // screenshot requests.  (No handshake to release — the ring decoupled
    // the Z80 from render.)
    video_take_pending_window_screenshot();
    if (g_take_screenshot) {
      dumpScreen();
      g_take_screenshot = false;
    }
    return false;
  }
  g_last_present = present_now;
  present_frame_with_osd();
  uint64_t const displayStart = host_perf_counter();
  video_display();  // Phase A: texture upload + ImGui render (~3ms)
  // No audio from here: the Z80 thread runs meanwhile, owns the audio buffer
  // and feeds the queue itself once per frame.
  // Main-thread-only housekeeping
  if (g_m4_http.is_running()) g_m4_http.drain_pending();
  if (m4board_take_reset_request()) emulator_reset();
  ipc_drain_input();
#ifdef __APPLE__
  // Dock preview reads the just-presented frame (render-thread-private
  // after video_ring_present's copy), NOT the Z80's live write buffer.
  dword const frame_count_snap = dwFrameCountOverall;
  SDL_Surface const* preview_surf = video_render_surface();
  if (preview_surf && (frame_count_snap % 50) == 0) {
    koncpc_update_dock_icon_preview(preview_surf->pixels, preview_surf->w,
                                    preview_surf->h, preview_surf->pitch, 0, 0,
                                    preview_surf->w, preview_surf->h);
  }
#endif
  // If quit was requested (e.g. KONCPC_EXIT from the Z80 thread), skip
  // video_display_b(): it can wait on a display that no longer answers.  The
  // Z80 loop has seen the quit flag and will exit; on the next main-loop
  // iteration SDL_EVENT_QUIT will reach the event handler and doCleanUp() joins
  // the (already-exited) Z80 thread.  Signal the caller to skip its tail.
  if (g_z80_thread_quit.load(std::memory_order_relaxed)) {
    return true;
  }
  video_display_b();  // Phase B: 0-60ms, Z80 runs concurrently!
  uint64_t const displayEnd = host_perf_counter();
  displayTimeAccum.fetch_add(displayEnd - displayStart,
                             std::memory_order_relaxed);
  if (audio_stream && CPC.snd_ready) {
    int queued = SDL_GetAudioStreamQueued(audio_stream);
    queued = std::max(queued, 0);
    audio_note_queue_depth(queued);
    if (queued < static_cast<int>(CPC.snd_buffersize) / 2 &&
        audio_push_count > 0) {
      [[maybe_unused]] double const display_ms =
          static_cast<double>(displayEnd - displayStart) * 1000.0 / perfFreq;
      LOG_DEBUG("Audio low queue after display: "
                << queued << "B, display took " << display_ms << "ms");
    }
  }
  video_take_pending_window_screenshot();
  if (g_take_screenshot) {
    dumpScreen();
    g_take_screenshot = false;
  }
  return false;
}
}  // namespace

// Present the latest published frame from a native-menu tracking
// driver (macos_menu.mm CFRunLoopTimer in NSEventTrackingRunLoopMode).  A
// native NSMenu suspends the main loop, but the Z80 keeps producing frames
// (decoupled), so this tick just copies the newest published buffer to the
// screen — NO event pump, NO blocking wait, NO sleep (the tracking run loop
// owns event dispatch). Re-entrancy-guarded: video_display() may spin the run
// loop internally, which could re-fire the timer; the guard turns that into a
// no-op so we never start a second ImGui frame on top of an in-flight one.
void koncpc_render_tracking_tick() {
  if (g_headless) return;
  static bool s_in_tick = false;  // main-thread only
  if (s_in_tick) return;
  s_in_tick = true;
  if (!g_emu_paused.load(std::memory_order_relaxed)) {
    video_ring_present();  // newest published frame → the surface flip reads
  }
  video_display();    // Phase A: upload + ImGui (incl. viewport windows)
  video_display_b();  // Phase B
  s_in_tick = false;
}
#endif  // KONCPC_SDL: threaded GUI loop

namespace {
// The startup manifest (startup_manifest.h), once every server this process
// runs has bound. A --connect frontend runs only the text IPC and has no
// machine of its own: it names the core's port instead.
void emit_startup_manifest(const std::string& config_file) {
  StartupManifest manifest;
#ifdef KONCPC_VERSION_STRING
  manifest.version = KONCPC_VERSION_STRING;
#endif
#ifdef HASH
  manifest.build = HASH;
#endif
  manifest.pid = startup_manifest_self_pid();
  manifest.headless = g_headless;
  constexpr int kPortWaitMs = 2000;
  manifest.ipc_port =
      startup_manifest_await_port([] { return g_ipc->port(); }, kPortWaitMs);
  manifest.config_file = config_file;
  if (koncpc_connect_mode()) {
    manifest.connect_port = koncpc_connect_port();
    manifest.has_machine = false;
    startup_manifest_emit(manifest);
    return;
  }
  manifest.telnet_port =
      startup_manifest_await_port([] { return g_telnet.port(); }, kPortWaitMs);
  // Bound synchronously by kcpc_host_start(); 0 when the server is off.
  manifest.binary_port = kcpc_host_port();
  if (g_m4_http.is_running()) {
    manifest.m4_http_port = startup_manifest_await_port(
        [] { return g_m4_http.port(); }, kPortWaitMs);
    manifest.m4_bind_ip = g_m4_http.bind_ip();
  }
  manifest.model = CPC.model;
  manifest.ram_size_kb = CPC.ram_size;
  manifest.run_tier =
      subcycle_bridge_tier_policy_name(subcycle_bridge_tier_policy());
  manifest.effective_tier = subcycle_bridge_effective_tier_name();
  startup_manifest_emit(manifest);
}
}  // namespace

#ifdef KONCPC_SDL
void koncpc_handle_window_geometry_event(const SDL_Event& event) {
  switch (event.type) {
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED: {
      // The desktop scale changed (Settings → Display → Scale, or the
      // window moved to a display with a different setting).  Rescale the
      // ImGui chrome to match, so it keeps its physical size.
      if (!mainSDLWindow ||
          event.window.windowID != SDL_GetWindowID(mainSDLWindow)) {
        break;
      }
      float const density = SDL_GetWindowPixelDensity(mainSDLWindow);
      float const display_scale = SDL_GetWindowDisplayScale(mainSDLWindow);
      if (!(density > 0.0F) || !(display_scale > 0.0F)) break;
      // SDL_GetWindowDisplayScale is pixel density * content scale, so
      // dividing recovers the content scale — the part expressed in window
      // coordinates.  On macOS the Retina factor sits in the density,
      // making this 1.0 there.
      float const content_scale = display_scale / density;

      // Hold the window at its current size across the resize the new
      // chrome heights would trigger.  At a fixed scr_scale the CPC image
      // stays pixel-exact: compute_scale() crops and centres it.  Fit mode
      // cannot derive a fixed size, so remember chrome+window and grow by
      // the chrome delta after the bars settle instead of holding.
      if (CPC.scr_scale == 0) {
        video_begin_fit_chrome_preserve();
      } else {
        video_hold_window_size(750);
      }
      ui_host().set_display_scale(content_scale);
      LOG_INFO("Display scale changed — content scale now "
               << content_scale << " (display " << display_scale
               << ", pixel density " << density << ")");
      break;
    }
    case SDL_EVENT_WINDOW_MOVED:
      // A move — often an OS window-management nudge rather than the user —
      // may push the main window fully off every display. Rescue it, but
      // with min_visible=1 so an intentional partial drag is never fought
      // (only a truly-lost, zero-overlap window is pulled back). Our own
      // SDL_SetWindowPosition re-fires MOVED once; the next pass sees the
      // window on-screen and no-ops, so this cannot loop.
      if (mainSDLWindow &&
          event.window.windowID == SDL_GetWindowID(mainSDLWindow)) {
        koncpc_rescue_window_onscreen(mainSDLWindow, 1);
      }
      break;
    default:
      break;
  }
}
#endif

void koncpc_quit_on_signal() {
  if (const int sig = g_signal_quit.load(); sig != 0) {
    cleanExit(koncpc_signal_exit_code(sig), false);
  }
}

void koncpc_quit_from_sdl_event() {
  // Posted by an off-main cleanExit(), or nothing: SDL raised the QUIT on its
  // own (the last window closing), which is a gesture.
  if (auto quit = g_quit_mailbox.take()) {
    cleanExit(quit->code, quit->ask_if_unsaved);
  } else {
    cleanExit(0);
  }
}

namespace {
// The start failed and the program is about to end: says why, on stderr and,
// for somebody at a screen, in a native box.
void tell_startup_failure(const std::string& text) {
  fprintf(stderr, "%s\n", text.c_str());
#ifdef KONCPC_SDL
  bool const scripted = g_exit_mode != EXIT_NONE || g_exit_on_break ||
                        koncpc_autocmd_exits(args.autocmd);
  const char* driver = SDL_GetCurrentVideoDriver();
  if (driver == nullptr) driver = SDL_GetHint(SDL_HINT_VIDEO_DRIVER);
  if (koncpc_startup_failure_in_a_box(g_headless, g_no_dialogs, scripted,
                                      driver)) {
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "konCePCja cannot start",
                             text.c_str(), nullptr);
  }
#endif
}

std::string startup_failure_text(int err) {
  if (err != ERR_CPC_ROM_MISSING && err != ERR_NOT_A_CPC_ROM) {
    return "The CPC could not be started (error " + std::to_string(err) + ").";
  }
  std::error_code ec;
  std::filesystem::path const rom = std::filesystem::absolute(
      std::filesystem::path(CPC.rom_path) / chROMFile[CPC.model & 3], ec);
  return std::string(err == ERR_CPC_ROM_MISSING
                         ? "The CPC's system ROM was not found:\n"
                         : "This file is not a CPC system ROM:\n") +
         rom.string() +
         "\n\nIf you opened konCePCja from inside a zip file, unpack all of "
         "it first and start the unpacked copy.\n\nThe ROM folder is rom_path "
         "in " +
         (g_config_file.empty()
              ? "koncepcja.cfg, but no configuration file was found."
              : g_config_file);
}

#ifdef _WIN32
// A windowed program starts without a console, so what --help and errors
// print went nowhere. Started from a terminal, it prints there. Output that
// was redirected to a file or a pipe stays there.
void use_the_terminal_we_started_from() {
  auto const goes_somewhere = [](DWORD which) {
    HANDLE const h = GetStdHandle(which);
    return h != nullptr && h != INVALID_HANDLE_VALUE &&
           GetFileType(h) != FILE_TYPE_UNKNOWN;
  };
  bool const out = goes_somewhere(STD_OUTPUT_HANDLE);
  bool const err = goes_somewhere(STD_ERROR_HANDLE);
  if ((out && err) || !AttachConsole(ATTACH_PARENT_PROCESS)) return;
  FILE* reopened = nullptr;
  if (!out) freopen_s(&reopened, "CONOUT$", "w", stdout);
  if (!err) freopen_s(&reopened, "CONOUT$", "w", stderr);
}
#endif
}  // namespace

namespace {
// The folder the program runs from, for what lies beside it.
void find_program_folder(const char* argv0) {
  try {
    binPath =
        std::filesystem::absolute(std::filesystem::path(argv0).parent_path());
  } catch (const std::filesystem::filesystem_error&) {
    // Fallback in case argv[0] is unresolvable (e.g. found via PATH).
    // binPath is only used for bundles anyway.
    binPath = std::filesystem::absolute(".");
  }
#if defined(_WIN32) && defined(KONCPC_SDL)
  // argv[0] is what was typed: "koncepcja", for one found through PATH.
  if (const char* base = SDL_GetBasePath()) {
    binPath = std::filesystem::path(base).parent_path();
  }
#endif
}

void own_the_termination_signals() {
  // Own the termination signals: SDL would turn them into SDL_EVENT_QUIT,
  // which the main loop cannot tell from a user closing the window and so
  // would answer with the unsaved-disk dialog. A harness's terminate() must
  // never block on a modal.
#ifdef KONCPC_SDL
  SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
#endif
  std::signal(SIGTERM, on_terminate_signal);
  std::signal(SIGINT, on_terminate_signal);
}

#ifdef KONCPC_SDL
void init_sdl() {
#ifdef __APPLE__
  // SDL's "About", "Hide" and "Quit" menu items: outside the .app there is no
  // Info.plist, and SDL would take the executable's name (beads-1w33).
  SDL_SetAppMetadataProperty(SDL_PROP_APP_METADATA_NAME_STRING, "konCePCja");
#endif
  if (g_headless) {
    // SDL3: timer is always available, init core only for headless
    if (!SDL_Init(0)) {
      fprintf(stderr, "SDL_Init(0) failed: %s\n", SDL_GetError());
      _exit(-1);
    }
  } else {
    // No audio for a --connect frontend (decision D4).
    if (!SDL_Init(koncpc_connect_mode() ? SDL_INIT_VIDEO
                                        : (SDL_INIT_VIDEO | SDL_INIT_AUDIO))) {
      tell_startup_failure(std::string("SDL_Init() failed: ") + SDL_GetError());
      _exit(-1);
    }
  }
}
#endif

void find_working_folder() {
#ifndef APP_PATH
  if (getcwd(chAppPath, sizeof(chAppPath) - 1) == nullptr) {
    fprintf(stderr, "getcwd failed: %s\n", strerror(errno));
    cleanExit(-1);
  }
#else
  snprintf(chAppPath, sizeof(chAppPath), "%s", APP_PATH);
#endif
}

// Reads the configuration and opens what it names. Returns the file used.
std::string load_settings(const std::vector<std::string>& slot_list) {
  std::string const config_file = getConfigurationFilename();
  // A cartridge named on the command line needs a Plus: this run is one unless
  // the model was named too. An override is not written to the configuration.
  if (!koncpc_connect_mode() && slot_list_has_cartridge(slot_list)) {
    auto& system = args.cfgOverrides["system"];
    if (const auto model = system.find("model"); model == system.end()) {
      system["model"] = "3";
      LOG_INFO("Starting a 6128 Plus for the cartridge");
    } else if (model->second != "3") {
      fprintf(stderr,
              "The cartridge is not loaded: system.model=%s has no cartridge "
              "port. Use -O system.model=3.\n",
              model->second.c_str());
    }
  }
  loadConfiguration(CPC, config_file);  // retrieve the emulator configuration
  if (!args.cfgFilePath.empty() && config_file != args.cfgFilePath) {
    LOG_WARNING("No configuration at '" << args.cfgFilePath
                                        << "' yet: settings are saved there");
  }
  // The devices open what the config names (a serial output file is opened
  // "wb", an IDE image created if missing, a TCP or tty backend connected):
  // a --connect frontend has no machine for them, and the core started from
  // the same config owns those files.
  if (!koncpc_connect_mode()) {
    apply_device_config(CPC);
    keep_silicon_disc_beside_config();
  }
  g_config_loaded = true;
  koncpc_capture_config_intent();
  if (CPC.printer && !koncpc_connect_mode()) {
    if (!printer_start()) {  // start capturing printer output, if enabled
      CPC.printer = 0;
    }
  }
  return config_file;
}

void start_headless_video() {
  // In headless mode, force the headless video plugin (offscreen surface
  // only)
  static video_plugin hp = video_headless_plugin();
  vid_plugin = &hp;
  back_surface = vid_plugin->init(vid_plugin, 2, false);
  if (!back_surface) {
    fprintf(stderr, "headless video_init() failed. Aborting.\n");
    _exit(-1);
  }
  CPC.scr_bpp = host_surface_bits_per_pixel(back_surface);
  video_set_style();
  if (video_set_palette()) {
    fprintf(stderr, "headless video_set_palette() failed. Aborting.\n");
    _exit(-1);
  }
  CPC.scr_bps = back_surface->pitch;
  CPC.scr_line_offs = CPC.scr_bps * dwYScale;
  // No audio in headless mode: audio_init() is simply never called, so
  // audio_push_buffer() no-ops (audio_stream null, snd_ready false).
  // CPC.snd_enabled is deliberately NOT cleared — it is the user's config
  // intent and saveConfiguration persists it; clearing it here meant one
  // headless run could write sound=off into the user's cfg and permanently
  // silence every later GUI session (the config-poisoning variant of the
  // engine=1 host-state gaps).
}

#ifdef KONCPC_SDL
// The window, the mouse, the sound and the joysticks.
void start_window_and_sound() {
  bool const connect = koncpc_connect_mode();
  if (video_init()) {
    tell_startup_failure(std::string("No window could be opened: ") +
                         SDL_GetError());
    cleanExit(-1);
  }
#ifdef KONCPC_UPDATER
  // One more GUI start for the updater, which asks for consent from the
  // second one on. The -H loop never gets here, and a --connect frontend
  // never saves its config, so neither counts.
  if (!connect && !g_headless) {
    CPC.updates.launches = update::count_launch(CPC.updates.launches);
  }
#endif
#ifdef __APPLE__
  // The native menu is built further down, once the InputMapper exists:
  // built here it had no bindings to read and showed no shortcuts.
  koncpc_disable_app_nap();
  // Set the Dock icon (fixes generic icon when running outside .app bundle).
  // koncepcja-icon.png serves as both the icon and CRT overlay — its screen
  // area is translucent (~alpha 40) so the live CPC screen shows through.
  {
    std::string const icon_path = CPC.resources_path + "/koncepcja-icon.png";
    koncpc_set_dock_icon(icon_path.c_str());
  }
#endif
  topbar_height_px = ui_host().topbar_height();
  video_set_topbar(nullptr, topbar_height_px);
  // video_set_topbar handles the window resize using compute_window_size()

  // Restore the saved window size (width/height only).  This follows
  // video_set_topbar() so compute_window_size() below can fold in a measured
  // topbar; running it earlier compared against the bare emulated screen and
  // let a too-small size through.  The hold covers the resizes still to come
  // as the bottombar settles on a later frame.
  // Same gate as the mid-session reinit path: a degenerate persisted size
  // (the 1536x540 letterbox a pre-fix build wrote) must not be reapplied at
  // launch either, or it comes back on every start until a fullscreen
  // round-trip happens to replace it.
  if (video_persisted_window_size_is_sane(CPC.win_w, CPC.win_h) &&
      mainSDLWindow && CPC.scr_window != 0) {
    int w = static_cast<int>(CPC.win_w);
    int h = static_cast<int>(CPC.win_h);
    // Keep the window big enough to show the whole emulated screen at the
    // current scale.  compute_scale() crops and centres the CPC image when
    // the window is smaller, so a saved size from a smaller scale would
    // otherwise open on the blank middle of the picture.
    int dw = 0;
    int dh = 0;
    if (video_derived_window_size(dw, dh)) {
      w = std::max(w, dw);
      h = std::max(h, dh);
    }
    SDL_SetWindowSize(mainSDLWindow, w, h);
    video_hold_window_size(750);
  }
  // Resolve the first window request as soon as its size is known, even
  // if video_init() fell back to headless. The Z80 can run before the
  // first render thread drain (beads-d2km).
  if (!connect) ipc_publish_window_state();
  mouse_init();

  if (CPC.snd_enabled && !connect && audio_init()) {
    fprintf(stderr, "audio_init() failed. Sound unavailable this session.\n");
    // Do NOT clear CPC.snd_enabled: it is persisted config intent, and
    // zeroing it turned one bad boot into a permanently silenced cfg.
    // audio_push_buffer() already no-ops while snd_ready is false.
  }

  // A --connect frontend reads the joysticks too: what they press goes to
  // the core through the input sink.
  if (joysticks_init()) {
    fprintf(stderr, "joysticks_init() failed. Joysticks won't work.\n");
  }
}
#endif

void start_updater() {
  // The updater: after the window is up (and the launch counted), before
  // any machine runs. Every mode calls it; the gate turns it off for -H,
  // --connect, scripted runs and KONCPC_NO_DIALOGS/KONCPC_NO_UPDATE_CHECK.
  g_bundle_migration.check_sources(
      std::filesystem::path(bundle_resources_dir()).parent_path(),
      bundle_user_data_dir());
  if (g_bundle_migration.pending()) {
    std::string const message =
        "Updates disabled. Resolve this issue and restart. " +
        g_bundle_migration.problem();
    LOG_ERROR(message);
    if (!g_headless) ui_host().toast(UiToastLevel::Error, message);
    return;
  }
  UpdaterLaunch launch;
  launch.headless = g_headless;
  launch.connect_frontend = koncpc_connect_mode();
  launch.exit_after = g_exit_mode != EXIT_NONE;
  launch.exit_on_break = g_exit_on_break;
  launch.autocmd_exits = koncpc_autocmd_exits(args.autocmd);
  launch.no_dialogs_env = std::getenv("KONCPC_NO_DIALOGS");
  launch.no_update_env = std::getenv("KONCPC_NO_UPDATE_CHECK");
  updater_start(updater_gate(launch));
}

#ifdef KONCPC_SDL
// The rest of a --connect frontend's run: it has no machine to build.
[[noreturn]] void run_connect_frontend(const std::string& config_file) {
  if (g_headless) {
    // video_init() fell back to the headless plugin: no window to show
    // the core in.
    fprintf(stderr, "ERROR: --connect needs a window, and none opened.\n");
    cleanExit(-1, false);
  }
  // The keymap resolves the emulator-command keys (F1, F2, ...), and the
  // menus print their shortcuts from it: built from CPC.kbd_layout as
  // emulator_init() builds it for a local machine.
  CPC.InputMapper = new InputMapper(&CPC);
  koncpc_reload_host_keymap();
#ifdef __APPLE__
  koncpc_setup_macos_menu();
#endif
  koncpc_connect_start();
  ipc_release_commands();
  emit_startup_manifest(config_file);
  koncpc_connect_main_loop();
}
#endif

void build_machine() {
  // emulator_init must be called before loading files as they require
  // pbGPBuffer to be initialized. No server runs a command yet
  // (ipc_hold_commands()); the lease is what emulator_init() has in
  // koncpc_rebuild_machine() too. The Z80 thread does not exist and
  // g_z80_idle is true, so it is idle at once, and the emulator_reset() at
  // the end of init nests on the same thread.
  int init_err;
  {
    CpcPauseLease lease;
    if (!lease.idle()) {
      lease.restore_run_state();
      init_err = ERR_Z80_NOT_IDLE;
    } else {
      init_err = emulator_init();
      lease.restore_run_state();
    }
  }
  if (init_err) {
    tell_startup_failure(startup_failure_text(init_err));
    cleanExit(-1);
  }
}

void queue_autocmd() {
  // Fill the autotype queue with the autocmd if provided.  A single
  // scan-synced path drives all keyboard injection:
  // - ~KEY~ syntax (tilde-delimited) is parsed by enqueue() (~ENTER~, ~PAUSE
  //   50~, etc.).
  // - The legacy \a (CPC keys) / \f (emulator commands like
  //   KONCPC_WAITBREAK/KONCPC_EXIT, from replaceKoncpcKeys()) encoding is
  //   parsed by enqueue_legacy().
  if (!args.autocmd.empty()) {
    // Single scan-synced path for all autocmds: a boot-time delay, then the
    // command — either ~KEY~ syntax or the legacy \a/\f encoding.
    g_autotype_queue.enqueue("~PAUSE " + std::to_string(CPC.boot_time) + "~");
    if (args.autocmd.find('~') != std::string::npos) {
      auto err = g_autotype_queue.enqueue(args.autocmd);
      if (!err.empty()) {
        LOG_ERROR("--autocmd parse error: " << err);
      }
    } else {
      g_autotype_queue.enqueue_legacy(args.autocmd);
    }
  }
}

void release_every_key() {
  // Keyboard matrices start RELEASED. Both are std::atomic arrays with static
  // (zero) init — and 0x00 means ALL KEYS PRESSED (CPC matrix: bit clear =
  // pressed). Nothing sets a row to released until its first SDL key event, but
  // the Z80 thread reads keyboard_matrix_live every frame from power-on, so an
  // uninitialised matrix feeds the firmware "all keys held" through boot. That
  // stalls/derails the 6128+ cartridge boot intermittently (beads-gbey) — the
  // freeze the legacy core never hit — depending on when SDL releases each row.
  // Headless is immune (it feeds 0xFF explicitly), which is why the pin-level
  // PlusCartBoot tests always pass while the GUI raced. Publish released first.
  kbd_matrix_release_all(keyboard_matrix);
  for (auto& row : keyboard_matrix_live)
    row.store(0xFF, std::memory_order_relaxed);
}

void start_machine(const std::string& config_file) {
  // Spawn Z80 emulation thread for non-headless mode.
  // The render loop (below) becomes render-only; the Z80 thread signals each
  // completed frame via g_frame_signal so Phase A/B can overlap with the next
  // frame.
  // Bring the pin-level board up before the emulation loop starts —
  // threaded AND headless. There is no other engine: failure to load the
  // system ROM is fatal.
  if (!start_board()) {
    tell_startup_failure(startup_failure_text(ERR_CPC_ROM_MISSING));
    cleanExit(ERR_CPC_ROM_MISSING, false);
  }
  // The frame ring (beads-0ir.2): up before the frame runner publishes into
  // it, and before the manifest, so a harness that read the pid finds it.
  fb_publish_start();
  // Re-seed the IPC `input mouse`/`input gun` gates from the flags the built
  // machine is actually running with, before the Z80 starts and before the
  // main loop's first drain publishes them. loadConfiguration() seeds them
  // too, but it runs after g_ipc->start() and anything between the two that
  // re-reads or rebuilds the machine (a profile, a staged model) would leave
  // the gates describing a machine that is no longer the one running: a
  // client then gets ERR 409 no-mouse-device / no-light-gun on a session
  // launched with the device enabled (beads-0n59, same class as beads-i834).
  ipc_publish_device_gates(g_amx_mouse.enabled || g_symbiface.enabled,
                           static_cast<bool>(CPC.phazer_emulation));

  // The servers that show the machine start only now: until
  // subcycle_bridge_start() has returned there is no lease that would keep
  // their threads off a half-built one.
  if (g_m4board.enabled && !g_m4board.sd_root_path.empty()) {
    g_m4_http.start(CPC.m4_http_port, CPC.m4_bind_ip);
  }
  // KCPC binary frontend server (docs/protocol/kcpc-binary-v1.md).
  kcpc_host_start(CPC.binary_port_enabled);

  // Machine-consumable startup manifest. Emitted here because every server has
  // bound by now, so the ports it reports are the ones actually in use — each
  // server probes forward when its default is taken, so a harness must never
  // assume 6543/6544/8080 — and the machine is built and in the tier its
  // first frame runs, which effective_tier reports (beads-m9dq).
  emit_startup_manifest(config_file);

#ifdef KONCPC_SDL
  if (!g_headless) {
#ifdef KONCPC_MODERN_UI
    dbg::use_threaded_debug_target();
#endif
    g_z80_thread = std::thread(z80_thread_main);
  }
#endif
  ipc_release_commands();
}

void load_bin_when_ready() {
  if (g_injection.load() != InjectionState::Ready) return;
  // load_binary reads the file without holding the machine, then takes its
  // own lease and checks the jumpblock again when choosing the entry path.
  if (load_binary(args.binFile, args.binOffset, true) != BinLoadResult::NotIdle)
    g_injection.store(InjectionState::Off);
}

#ifdef KONCPC_SDL
// ── Drag-and-drop file loading ──
void handle_drop(const std::string& drop_path) {
  std::string const ext = media_extension(drop_path);
  auto drop_fname = std::filesystem::path(drop_path).filename().string();

  // The window manager echoing back a command-line file is not a
  // user action. Everything past this point is, and must produce
  // visible feedback — a drop that changes nothing and says nothing
  // is indistinguishable from a broken emulator.
  if (drop_is_launch_echo(drop_path)) {
    LOG_INFO("Ignoring launch-file echo: " << drop_fname);
    return;
  }

  // Routed by the lists the loaders accept, a ZIP by what is in it.
  if (auto const kind = media_kind_of(drop_path)) {
    MediaOpenResult const opened = media_open(*kind, drop_path);
    ui_host().toast(opened.ok ? UiToastLevel::Success : UiToastLevel::Error,
                    opened.message);
  } else if (ext == ".zip") {
    ui_host().toast(UiToastLevel::Error,
                    "Nothing to load in this ZIP: " + drop_fname);
  } else {
    ui_host().toast(UiToastLevel::Error, "Unknown file type: " + drop_fname);
  }
}

// Host-UI chords (Cmd on macOS, Ctrl elsewhere): the palette, Load
// Disk A..., Save Snapshot... — resolved by host_chord_for() so the
// menus' shortcut labels and this dispatch cannot disagree. This is the
// only dispatcher on every platform: the native macOS menu shows the
// chords as text and registers no key equivalent (see host_chords.h).
// Not on auto-repeat: a held Cmd+O would open a file dialog per repeat.
// True when the key was one of them.
bool handle_host_chord(const SDL_KeyboardEvent& key) {
  bool const ctrl = (key.mod & SDL_KMOD_CTRL) != 0;
  bool const cmd_key = (key.mod & SDL_KMOD_GUI) != 0;
  switch (host_chord_for(key.key, ctrl, cmd_key, kHostChordApple,
                         CPC.host_chords != 0)) {
    case HostChord::CommandPalette:
      ui_host().toggle_command_palette();
      break;
    case HostChord::OpenDisk:
      ui_host().request_file_dialog(FileDialogAction::LoadDiskA);
      break;
    case HostChord::SaveSnapshot:
      ui_host().request_file_dialog(FileDialogAction::SaveSnapshot);
      break;
    case HostChord::None:
      return false;
  }
  return true;
}

// If the UI wants input, skip emulator processing.
// Exception: virtual keyboard events (windowID=0) always reach the
// emulator.
//
// Keyboard policy uses ui_host().any_keyboard_ui_active() rather than
// ImGui's WantCaptureKeyboard — the latter is set by ImGui::NewFrame()
// based on internal focus state that can stay stuck after native file
// dialogs or menu interactions.  any_keyboard_ui_active() checks the
// actual dialog/menu/devtools state and is the single source of truth.
// Mouse policy still routes through wants_capture_mouse(), which mirrors
// ImGui's WantCaptureMouse — that one isn't subject to the same stuck-
// focus pathology.
bool ui_takes_event(const SDL_Event& event) {
  IUiHost const& ui = ui_host();
  bool const is_key_event =
      (event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP);
  bool const is_text_event = (event.type == SDL_EVENT_TEXT_INPUT);
  bool const is_mouse_event_imgui =
      (event.type == SDL_EVENT_MOUSE_MOTION ||
       event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
       event.type == SDL_EVENT_MOUSE_BUTTON_UP ||
       event.type == SDL_EVENT_MOUSE_WHEEL);
  bool const is_virtual_key = is_key_event && event.key.windowID == 0;

  bool const ui_wants_kbd =
      ui.any_keyboard_ui_active() || ui.debugger_takes_key(event);

  if (event.type == SDL_EVENT_MOUSE_MOTION) {
    cpc_aim_light_gun(event.motion.x, event.motion.y, event.motion.windowID);
  }
  bool const is_gun_shot =
      CPC.phazer_emulation &&
      (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
       event.type == SDL_EVENT_MOUSE_BUTTON_UP) &&
      light_gun_takes_button(event.type == SDL_EVENT_MOUSE_BUTTON_DOWN,
                             event.button.button == SDL_BUTTON_RIGHT,
                             imgui_state.docked_picture_hovered,
                             CPC.phazer_pressed);

  return ((is_key_event && !is_virtual_key) && ui_wants_kbd) ||
         (is_text_event && ui_wants_kbd) ||
         (is_mouse_event_imgui && !is_gun_shot && ui.wants_capture_mouse());
}

// One SDL event of a local machine's window.
void handle_local_event(const SDL_Event& event) {
  static HostKeys host_keys;
  // A test window (KONCPC_TEST_WINDOW) ignores whoever sits at the host:
  // their keys and clicks must never reach the CPC mid-test.
  if (koncpc_test_window_drops_event(event.type)) return;
  // Handle main window close before ImGui consumes the event
  if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
    SDL_WindowID const main_id =
        mainSDLWindow ? SDL_GetWindowID(mainSDLWindow) : 0;
    if (event.window.windowID == main_id) {
      cleanExit(0);
      // Reaching here means the user declined the unsaved-disk dialog:
      // cleanExit() returns instead of tearing down. SDL follows the
      // close request of the last window with a QUIT of its own, and the
      // SDL_EVENT_QUIT branch below finds an empty mailbox and reads it
      // as a fresh gesture — so the dialog would come straight back a
      // second time. Drop that trailing QUIT.
      SDL_FlushEvent(SDL_EVENT_QUIT);
    }
  }

  // The Settings stick-to-keys capture takes key events while armed,
  // ahead of the UI (Space/Return would press the focused slot button
  // again, Esc would close Settings) and of the CPC.
  if (event.type == SDL_EVENT_KEY_DOWN &&
      g_joy_key_capture.on_key_down(event.key.scancode, event.key.mod,
                                    event.key.repeat)) {
    return;
  }
  if (event.type == SDL_EVENT_KEY_UP &&
      g_joy_key_capture.on_key_up(event.key.scancode)) {
    return;
  }

  // A key that went down on the CPC comes up there whatever has the
  // keyboard by now: Shift+F1 opens a window while Shift is still down.
  if (event.type == SDL_EVENT_KEY_UP) {
    if (auto const held = host_keys.release(event.key)) {
      applyKeypress(*held, keyboard_matrix, false);
    }
  }

  // Feed event to the UI host (Dear ImGui in modern builds, no-op
  // in headless).  Was a direct ImGui_ImplSDL3_ProcessEvent call —
  // routed through IUiHost in P1.5.1 so the main loop doesn't
  // depend on ImGui at the boundary.
  ui_host().process_event(event);

  if (event.type == SDL_EVENT_DROP_FILE) {
    if (event.drop.data) handle_drop(event.drop.data);
    return;
  }
  if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
      handle_host_chord(event.key)) {
    return;
  }
  if (ui_takes_event(event)) return;

  switch (event.type) {
    case SDL_EVENT_KEY_DOWN: {
      CPCScancode const scancode =
          CPC.InputMapper->CPCscancodeFromKeysym(event.key.key, event.key.mod);
      LOG_VERBOSE(
          "Keyboard: pressed: "
          << SDL_GetKeyName(event.key.key) << " (" << event.key.key
          << ") - scancode: " << SDL_GetScancodeName(event.key.scancode) << " ("
          << event.key.scancode << ") - CPC key: "
          << CPC.InputMapper->CPCkeyToString(CPC.InputMapper->CPCkeyFromKeysym(
                 event.key.key, static_cast<SDL_Keymod>(event.key.mod)))
          << " - CPC scancode: " << scancode);
      if (!(scancode & MOD_EMU_KEY)) {
        // A press the paused CPC drops is not down there.
        if (!cpc_announced_stopped() && host_keys.press(event.key, scancode)) {
          applyKeypress(scancode, keyboard_matrix, true);
        }
      } else if (!event.key.repeat) {
        // Emulator commands: fire on initial KEY_DOWN (not repeat, not
        // KEY_UP). One physical press = one command, no debounce needed.
        if (scancode == KONCPC_FULLSCRN) {
          // Between two ImGui frames, so no need to defer it.
          koncpc_toggle_fullscreen();
        } else {
          koncpc_menu_action(static_cast<int>(scancode));
        }
      }
    } break;

    // ── Gamepads and joysticks: hotplug, buttons, axes ──────────────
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

    case SDL_EVENT_MOUSE_MOTION: {
      {
        SDL_WindowID const main_wid =
            mainSDLWindow ? SDL_GetWindowID(mainSDLWindow) : 0;
        bool const on_main = (event.motion.windowID == main_wid);
        bool const over_topbar =
            on_main && event.motion.y < ui_host().topbar_height();
        static bool topbar_cursor_visible = false;
        if (over_topbar && !topbar_cursor_visible) {
          set_cursor_visibility(true);
          topbar_cursor_visible = true;
        } else if (!over_topbar && topbar_cursor_visible &&
                   !CPC.phazer_emulation) {
          set_cursor_visibility(false);
          topbar_cursor_visible = false;
        }
      }
      feed_mouse_devices(event.motion.xrel, event.motion.yrel,
                         SDL_GetMouseState(nullptr, nullptr));
      if (CPC.joystick_emulation == JoystickEmulation::Mouse &&
          !cpc_announced_stopped())
        kbd_mouse_motion(event.motion);
    } break;

    case SDL_EVENT_MOUSE_BUTTON_DOWN: {
      // Topbar clicks (Menu button, drive LEDs, etc.) are handled by
      // ImGui's imgui_render_topbar(). No legacy showGui() handler needed
      // here.
      if (CPC.phazer_emulation) {
        // Trojan Light Phazer uses Joystick Fire for the trigger button:
        // https://www.cpcwiki.eu/index.php/Trojan_Light_Phazer
        if (CPC.phazer_emulation == PhazerType::TrojanLightPhazer) {
          auto scancode = CPC.InputMapper->CPCscancodeFromCPCkey(CPC_J0_FIRE1);
          applyKeypress(scancode, keyboard_matrix, true);
        }
        CPC.phazer_pressed = true;
      }
      feed_mouse_devices(0, 0, SDL_GetMouseState(nullptr, nullptr));
      handle_mouse_joystick_button(event.button, keyboard_matrix, true);
    } break;

    case SDL_EVENT_MOUSE_BUTTON_UP: {
      if (CPC.phazer_emulation) {
        if (CPC.phazer_emulation == PhazerType::TrojanLightPhazer) {
          auto scancode = CPC.InputMapper->CPCscancodeFromCPCkey(CPC_J0_FIRE1);
          applyKeypress(scancode, keyboard_matrix, false);
        }
        CPC.phazer_pressed = false;
      }
      feed_mouse_devices(0, 0, SDL_GetMouseState(nullptr, nullptr));
      handle_mouse_joystick_button(event.button, keyboard_matrix, false);
    } break;

    // TODO: What if we were paused because of other reason than losing
    // focus and then only lost focus
    //       the right thing to do here is to restore focus but keep
    //       paused... implementing this require keeping track of pause
    //       source, which will be a pain.
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
    case SDL_EVENT_WINDOW_MOVED:
      koncpc_handle_window_geometry_event(event);
      break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
      cpc_auto_pause(CpcAutoPauseSignal::Returned);
      // In docked mode, refocus CPC Screen so keyboard routes to emulator
      // Only on app focus gain — not mouse enter, which fires during
      // normal UI interaction and would steal focus from popups/menus.
      if (CPC.workspace_layout == t_CPC::WorkspaceLayoutMode::Docked) {
        imgui_state.request_cpc_screen_focus = true;
      }
      break;
    case SDL_EVENT_WINDOW_MOUSE_ENTER:
      cpc_auto_pause(CpcAutoPauseSignal::Returned);
      break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
    case SDL_EVENT_WINDOW_MINIMIZED:
      cpc_auto_pause(CpcAutoPauseSignal::Left);
      break;

    case SDL_EVENT_QUIT:
      koncpc_quit_from_sdl_event();
  }
}
#endif

// ---- Headless: the main thread runs the emulation itself ----
void run_headless_turn() {
  // Main-thread-only housekeeping, done by render_one_frame() in GUI
  // mode. It runs while paused too, or an HTTP resume would never land.
  if (g_m4_http.is_running()) g_m4_http.drain_pending();
  if (m4board_take_reset_request()) emulator_reset();
  ipc_drain_input();
  if (!emu_headless_turn()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(POLL_INTERVAL_MS));
  }
}

#ifdef KONCPC_SDL
// Fullscreen transitions destroy/recreate video resources, so an Options
// checkbox cannot perform one from inside the active ImGui frame.
void service_fullscreen_request() {
  if (imgui_state.fullscreen_request == -1) return;
  int const requested = imgui_state.fullscreen_request;
  imgui_state.fullscreen_request = -1;
  int actual = CPC.scr_window;
  if (mainSDLWindow) {
    actual =
        (SDL_GetWindowFlags(mainSDLWindow) & SDL_WINDOW_FULLSCREEN) ? 0 : 1;
  }
  CPC.scr_window = actual;
  if (actual != requested) koncpc_toggle_fullscreen();
}

// Deferred video plugin switch (triggered by Options combo).
void service_video_switch() {
  if (!imgui_state.video_reinit_pending) return;
  imgui_state.video_reinit_pending = false;
  // Preserve window geometry so bars don't shrink the image
  int saved_w = 0, saved_h = 0, saved_x = 0, saved_y = 0;
  if (mainSDLWindow) {
    SDL_GetWindowSize(mainSDLWindow, &saved_w, &saved_h);
    SDL_GetWindowPosition(mainSDLWindow, &saved_x, &saved_y);
  }
  reinit_video(
      "Video switch skipped: Z80 thread is not responding",
      "video_init() failed after plugin change. Aborting.\n",
      [] { host_delay_ms(20); },
      [&] {
        // Only restore window geometry if the output size didn't change
        // (i.e. only the plugin changed, not scale/fullscreen)
        bool const size_changed =
            (CPC.scr_scale != imgui_state.old_cpc_settings.scr_scale) ||
            (CPC.scr_window != imgui_state.old_cpc_settings.scr_window);
        if (saved_w > 0 && mainSDLWindow && !size_changed) {
          SDL_SetWindowSize(mainSDLWindow, saved_w, saved_h);
          SDL_SetWindowPosition(mainSDLWindow, saved_x, saved_y);
        }
      });
}
#endif

// Handle IPC "repaint" — re-render frame from RAM without Z80 advancement
// Checked every loop (paused or unpaused)
void service_repaint() {
  if (!g_repaint_pending.load()) return;
  std::string shot_path;
  {
    std::scoped_lock const lock(g_repaint_mutex);
    shot_path = g_repaint_screenshot_path;
    g_repaint_screenshot_path.clear();
  }

  // The runner owns both the bridge presenter and the ring's write slot.
  // Take them only while idle, and keep file I/O and UI callbacks outside
  // the lease. Headless runs have one surface, owned by this same loop.
  std::string error;
  HostSurface* shot = nullptr;
  CpcPauseLease lease;
  if (!lease.idle()) {
    error = "z80-not-idle";
  } else if (!back_surface) {
    error = "no video surface";
  } else {
    subcycle_bridge_repaint(back_surface);
    shot = back_surface;
#ifdef KONCPC_SDL
    if (!g_headless) {
      back_surface = video_ring_publish();
      video_ring_present();
      shot = video_render_surface();
      // A failed ring allocation leaves a single, shared surface.
      if (!shot_path.empty() && shot == back_surface) {
        shot = SDL_DuplicateSurface(shot);
        if (!shot) error = SDL_GetError();
      }
    }
#endif
  }
  lease.restore_run_state();

  if (shot && !shot_path.empty()) {
    std::string reason;
    if (!host_surface_save_png(shot, shot_path, reason)) {
      error = "PNG write failed for " + shot_path + ": " + reason;
    }
  }
#ifdef KONCPC_SDL
  if (!g_headless && shot && shot != video_render_surface()) {
    SDL_DestroySurface(shot);
  }
#endif
  if (error.empty()) {
    video_display();
    video_display_b();
  }
  std::scoped_lock const lock(g_repaint_mutex);
  g_repaint_error = std::move(error);
  g_repaint_pending.store(false);
  g_repaint_done.store(true);
}

}  // namespace

int koncpc_main(int argc, char** argv) {
#ifdef _WIN32
  use_the_terminal_we_started_from();
#endif
  init_fetch_library();
#ifdef KONCPC_MODERN_UI
  // Install the ImGui UI host before anything can call ui_host().  This
  // call is also what keeps imgui_ui_host.obj in the link — see the
  // comment on install_imgui_ui_host() in imgui_ui_host.h.
  install_imgui_ui_host();
#endif

  // Remember the main thread — cleanExit() uses this to route IPC/HTTP/
  // telnet-initiated quits through SDL_EVENT_QUIT instead of letting an
  // auxiliary thread call SDL_Quit() while the main thread is mid-
  // SDL_PumpEvents (which crashes when the video subsystem is torn down
  // out from under it).
  g_main_thread_id = std::this_thread::get_id();

#ifdef _WIN32
  // Set Windows timer resolution to 1ms for accurate SDL_Delay() in the speed
  // limiter. Without this, SDL_Delay(1) actually sleeps ~15.6ms (default 64Hz
  // timer).
  struct Win32TimerGuard {
    Win32TimerGuard() { timeBeginPeriod(1); }
    ~Win32TimerGuard() { timeEndPeriod(1); }
  } win32TimerGuard;
#endif
  std::vector<std::string> slot_list;

  find_program_folder(argv[0]);
  parseArguments(argc, argv, slot_list, args);
  // Before getConfigurationFilename(), which may move the working directory
  // (to Contents/MacOS for a macOS bundle): `koncepcja game.dsk` run from a
  // terminal must still find game.dsk where it was typed.
  {
    std::error_code ec;
    const std::filesystem::path launch_dir = std::filesystem::current_path(ec);
    if (!ec) koncpc_absolutize_launch_paths(slot_list, args, launch_dir);
  }
  if (std::string const conflict = koncpc_connect_conflict(args, slot_list);
      !conflict.empty()) {
    fprintf(stderr, "ERROR: %s\n", conflict.c_str());
    return 1;
  }
  // --connect builds no machine: past the window, koncpc_connect_main_loop()
  // takes over from the local machine's setup and loop (beads-3sp.3).
  koncpc_connect_set_port(args.connectPort);
  bool const connect = koncpc_connect_mode();
  g_headless = koncpc_runs_headless(args);
  g_no_dialogs =
      koncpc_dialogs_suppressed_by_env(std::getenv("KONCPC_NO_DIALOGS"));
#ifdef KONCPC_SDL
  koncpc_test_window_init_from_env();  // before SDL_Init: sets a hint
#endif
  g_debug = args.debug;
  g_log_fps = args.fps;
  g_exit_on_break = args.exitOnBreak;

  // Checked when the command line was parsed.
  if (ExitAfter limit; koncpc_parse_exit_after(args.exitAfter, limit)) {
    g_exit_mode = limit.frames ? EXIT_FRAMES : EXIT_MS;
    g_exit_target = limit.count;
  }

  own_the_termination_signals();
#ifdef KONCPC_SDL
  init_sdl();
#endif

  // The text port can accept window requests before video_init() starts.
  if (!g_headless && !connect) ipc_expect_window();
  // The port answers `ping` from here on; the rest waits for
  // ipc_release_commands(), so nothing below runs beside a command.
  ipc_hold_commands();
  g_ipc->start();

  // Telnet console — CPC text mirror on IPC+1. A frontend has no CPC text.
  if (!connect) g_telnet.start();

  find_working_folder();
  std::string const config_file = load_settings(slot_list);
  if (g_headless) {
    start_headless_video();
  }
#ifdef KONCPC_SDL
  else {
    start_window_and_sound();
  }
#endif
  start_updater();

#ifdef DEBUG
  pfoDebug = fopen("./debug.txt", "wt");
#endif

#ifdef KONCPC_SDL
  if (connect) run_connect_frontend(config_file);
#endif

  // Extract files to be loaded from the command line args
  fillSlots(slot_list, CPC);
  // macOS re-delivers every launch file as a DROP_FILE once the window
  // exists, after fillSlots() has already mounted it. Register each one to be
  // swallowed exactly once, shortly after start — see drop_is_launch_echo().
  register_launch_files(slot_list);

  // Must be done before emulator_init()
  CPC.InputMapper = new InputMapper(&CPC);

  build_machine();

#if defined(__APPLE__) && defined(KONCPC_SDL)
  // After emulator_init(): the menu prints each action's shortcut from the
  // live InputMapper bindings, which do not exist before it (beads-bqx).
  if (!g_headless) koncpc_setup_macos_menu();
#endif

  // Really load the various drives, if needed
  loadSlots();

  queue_autocmd();

  update_cpc_speed();
  update_timings();
  if (!g_headless) audio_resume();

  loadBreakpoints();

  g_exit_start_ticks = host_ticks_ms();

  release_every_key();
  if (!args.binFile.empty()) g_injection.store(InjectionState::Waiting);
  start_machine(config_file);

  while (true) {
    koncpc_quit_on_signal();
    updater_poll();  // the checker's findings into CPC.updates
    if (g_headless) {
      if (auto quit = g_quit_mailbox.take()) {
        cleanExit(quit->code, quit->ask_if_unsaved);
      }
    }
    load_bin_when_ready();
#ifdef KONCPC_SDL
    SDL_Event event;
    while (!g_headless && SDL_PollEvent(&event)) handle_local_event(event);
    // ---- Non-headless: Z80 thread (z80_thread_main) handles emulation ----
    // The render thread waits for the frame signal, then draws (phases A and
    // B, video_host.h) while the Z80 thread runs the next frame.
    if (!g_headless) {
      // One render iteration (extracted so the menu-tracking driver can
      // call it too).  Returns true on the quit path → skip the rest of the
      // loop body (the deferred video-reinit check below).
      if (render_one_frame()) continue;
    }
#endif

    if (g_headless) run_headless_turn();
#ifdef KONCPC_SDL
    service_fullscreen_request();
    service_video_switch();
#endif
    service_repaint();
  }

  kcpc_host_stop();
  g_m4_http.stop();
  g_telnet.stop();
  g_ipc->stop();
  return 0;
}
