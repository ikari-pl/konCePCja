// konCePCja — shared host-shell header: emulator configuration (t_CPC),
// legacy chip-view structs the bridge mirrors Device peeks into, SNA
// snapshot layout, and the host loop's public entry points.

#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <mutex>
#ifdef _MSC_VER
#include "compat/msvc_compat.h"
#endif
#include <optional>
#include <string>
#include <vector>

#include "phazer_type.h"
#include "serial_config.h"
#include "types.h"
#include "update_core.h"
#include "video_fallback.h"

class InputMapper;

// Version is injected by the build system from the top-level VERSION
// file (CMake: target_compile_definitions; makefile: KONCPC_VERSION).
// The fallback below is only hit by IDE/static-analysis passes that
// don't go through the build flags. Kept as a macro: call sites rely on
// string-literal concatenation ("konCePCja " VERSION_STRING).
#ifdef KONCPC_VERSION_STRING
#define VERSION_STRING KONCPC_VERSION_STRING
#else
#define VERSION_STRING "v0.0.0-unknown"
#endif

#ifndef _MAX_PATH
#ifdef _POSIX_PATH_MAX
#define _MAX_PATH _POSIX_PATH_MAX
#else
#define _MAX_PATH 256
#endif
#endif

inline constexpr double CPC_BASE_FREQUENCY_MHZ = 4.0;
inline constexpr double FRAME_PERIOD_MS = 20.0;
// Z80 cycles per 50 Hz frame.
inline constexpr int CYCLE_COUNT_INIT =
    static_cast<int>(CPC_BASE_FREQUENCY_MHZ * FRAME_PERIOD_MS * 1000);

inline constexpr int CPC_SCR_WIDTH = 1024;  // max width
inline constexpr int CPC_SCR_HEIGHT = 312;  // max height
// display width for window sizing: (4+40+4) * 8
inline constexpr int CPC_VISIBLE_SCR_WIDTH = 384;
// native render width: (4+40+4) * 16 (Mode 2 pixel-accurate)
inline constexpr int CPC_RENDER_WIDTH = 768;
inline constexpr int CPC_VISIBLE_SCR_HEIGHT = 270;

// Emulation speed range
inline constexpr int MIN_SPEED_SETTING = 1;
inline constexpr int MAX_SPEED_SETTING = 32;
inline constexpr int DEF_SPEED_SETTING = 4;

inline constexpr int ICN_DISK_WIDTH = 14;
inline constexpr int ICN_DISK_HEIGHT = 16;
inline constexpr int ICN_TAPE_WIDTH = 18;
inline constexpr int ICN_TAPE_HEIGHT = 13;

inline constexpr int VOC_THRESHOLD = 128;

// Multiface 2 flags
inline constexpr int MF2_ACTIVE = 1;
inline constexpr int MF2_RUNNING = 2;
inline constexpr int MF2_INVISIBLE = 4;

// TODO: Tune threshold based on different joysticks or make it configurable ?
inline constexpr int JOYSTICK_AXIS_THRESHOLD = 16384;

inline constexpr int MAX_ROM_SLOTS = 32;

inline constexpr int DEFAULT_VIDEO_PLUGIN = 0;

#ifdef _MSC_VER
// MSVC: use #pragma pack around the struct instead of a per-field attribute.
// Wrap struct definitions with PACK_BEGIN / PACK_END.
#define ATTR_PACKED
#define PACK_BEGIN __pragma(pack(push, 1))
#define PACK_END __pragma(pack(pop))
#elif defined(_WIN32)
// MinGW: As opposed to ms_struct, needs to be explicit on Windows
#define ATTR_PACKED __attribute__((packed, gcc_struct))
#define PACK_BEGIN
#define PACK_END
#else
#define ATTR_PACKED __attribute__((packed))
#define PACK_BEGIN
#define PACK_END
#endif

struct t_SNA_header {
  char id[8];
  char unused1[8];
  unsigned char version;
  unsigned char AF[2];
  unsigned char BC[2];
  unsigned char DE[2];
  unsigned char HL[2];
  unsigned char R;
  unsigned char I;
  unsigned char IFF0;
  unsigned char IFF1;
  unsigned char IX[2];
  unsigned char IY[2];
  unsigned char SP[2];
  unsigned char PC[2];
  unsigned char IM;
  unsigned char AFx[2];
  unsigned char BCx[2];
  unsigned char DEx[2];
  unsigned char HLx[2];
  unsigned char ga_pen;
  unsigned char ga_ink_values[17];
  unsigned char ga_ROM_config;
  unsigned char ga_RAM_config;
  unsigned char crtc_reg_select;
  unsigned char crtc_registers[18];
  unsigned char upper_ROM;
  unsigned char ppi_A;
  unsigned char ppi_B;
  unsigned char ppi_C;
  unsigned char ppi_control;
  unsigned char psg_reg_select;
  unsigned char psg_registers[16];
  unsigned char ram_size[2];
  // version 2 info follows
  unsigned char cpc_model;
  unsigned char last_interrupt;
  unsigned char scr_modes[6];
  // version 3 info follows
  unsigned char drvA_DOSfilename[13];
  unsigned char drvB_DOSfilename[13];
  unsigned char cart_DOSfilename[13];
  unsigned char fdc_motor;
  unsigned char drvA_current_track;
  unsigned char drvB_current_track;
  unsigned char drvC_current_track;
  unsigned char drvD_current_track;
  unsigned char printer_data;
  unsigned char frame_scanline[2];
  unsigned char crtc_type;
  unsigned char crtc_addr[2];
  unsigned char crtc_scanline[2];
  unsigned char crtc_char_count[2];
  unsigned char crtc_line_count;
  unsigned char crtc_raster_count;
  unsigned char crtc_vt_adjust_count;
  unsigned char crtc_hsw_count;
  unsigned char crtc_vsw_count;
  unsigned char crtc_flags[2];
  unsigned char ga_int_delay;
  unsigned char ga_sl_count;
  unsigned char z80_int_pending;
  unsigned char unused2[75];
};

enum class DRIVE : std::uint8_t {
  DSK_A,
  DSK_B,
  TAPE,
  CARTRIDGE,
  SNAPSHOT,
};

struct t_slot {
  DRIVE drive;
  std::string file;
  unsigned int zip_index;
};

enum class JoystickEmulation : std::uint8_t {
  None = 0,
  // Host keys drive the CPC joystick (arrows + Z/X).
  Keyboard = 1,
  // Host mouse drives the CJoy (AMX-style); see CPCscancodeFromMouse.
  Mouse = 2,
  // A physical stick presses CPC keyboard keys instead of joystick bits,
  // for games that never read the joystick port.
  JoystickToKeys = 3,
  Last = 4,
};

enum class KeyboardSupportMode : std::uint8_t {
  Direct = 0,
  BufferedUntilRead = 1,
  Min2Frames = 2,
  Last = 3,
};

JoystickEmulation nextJoystickEmulation(JoystickEmulation current);
std::string JoystickEmulationToString(JoystickEmulation value);

// Press/release one control (one vjoy::VJOY_* bit) of controller `slot`
// (0 or 1). Every SDL gamepad/joystick event ends here; the joystick
// emulation mode decides what the control presses (kon_cpc_ja.cpp).
void controller_apply_bit(int slot, unsigned bit, bool pressed);

// Release every CPC key the controllers hold, as the current mode and
// bindings pressed them, and forget them. Call it before anything changes
// what a control presses (the mode, a binding).
void controller_release_all();

// The one way to change the joystick emulation mode (F7, the Settings combo,
// Revert): releases what the old mode pressed, sets the mode and rebuilds the
// host key map, which depends on it.
void set_joystick_emulation_mode(JoystickEmulation mode);
// CPC.joysticks changed while running: opens the pads or lets them go. False
// when SDL's joystick support would not start. Main thread.
bool koncpc_apply_joysticks_setting();

// Config keys for the six CPC keys a stick presses in
// JoystickEmulation::JoystickToKeys, in the order up, down, left, right,
// fire1, fire2. One list, so the loader and the writer cannot drift.
inline constexpr const char* kJoyToKeySlots[6] = {
    "joy_to_keys_up",    "joy_to_keys_down",  "joy_to_keys_left",
    "joy_to_keys_right", "joy_to_keys_fire1", "joy_to_keys_fire2",
};
// Their defaults: cursor keys, Space and Return.
inline constexpr const char* kJoyToKeyDefaults[6] = {
    "CPC_CUR_UP",    "CPC_CUR_DOWN", "CPC_CUR_LEFT",
    "CPC_CUR_RIGHT", "CPC_SPACE",    "CPC_RETURN",
};

// Expansion-device settings from the config file. loadConfiguration() fills
// this and saveConfiguration() writes it back; neither touches the device
// globals (g_silicon_disc, g_amdrum, ...), which is what lets a test load a
// config without switching devices on or off for every test after it.
// apply_device_config() pushes it into the globals at startup and
// capture_device_config() pulls the live state back before a save.
struct t_DeviceConfig {
  bool silicon_disc = false;  // [system] silicon_disc
  bool smartwatch = false;    // [system] smartwatch
  bool picogx = false;        // [system] picogx - PicoGX cart save channel
  int picogx_busy_ms = 100;   // [system] picogx_busy_ms
  bool amdrum = false;        // [sound] amdrum
  bool disk_sounds = false;   // [sound] disk_sounds
  bool tape_sounds = false;   // [sound] tape_sounds
  bool amx_mouse = false;     // [input] amx_mouse
  bool symbiface = false;     // [peripheral] symbiface
  // [peripheral] ide_master / ide_slave: attached only when symbiface is on.
  std::string ide_master;
  std::string ide_slave;
  SerialConfig serial;  // [peripheral] serial_*
};

class t_CPC {
 public:
  t_CPC();

  unsigned int model;
  // The CRTC fitted: 0..3, or -1 for the one the model came with.
  int crtc_type = -1;
  unsigned int jumpers = 0x1e;  // PPI port B: Amstrad, 50 Hz
  unsigned int ram_size;
  unsigned int speed;
  unsigned int limit_speed;
  unsigned int frameskip = 0;
  bool skip_rendering = false;
  bool paused = false;
  unsigned int auto_pause;
  unsigned int boot_time;
  unsigned int keyboard_line;
  unsigned int tape_motor;
  unsigned int tape_play_button;
  unsigned int printer;
  unsigned int printer_port;
  unsigned int mf2;
  unsigned int keyboard;
  KeyboardSupportMode keyboard_support_mode = KeyboardSupportMode::Direct;
  JoystickEmulation joystick_emulation;
  // CPC keys a physical stick presses in JoystickEmulation::JoystickToKeys,
  // as CPC_KEYS values: {up, down, left, right, fire1, fire2}. Filled by
  // loadConfiguration() from system.joy_to_keys_* (defaults: cursor + space).
  int joy_to_keys[6] = {0, 0, 0, 0, 0, 0};
  unsigned int joysticks;
  unsigned int joystick_menu_button;
  unsigned int joystick_vkeyboard_button;
  PhazerType phazer_emulation;
  bool phazer_pressed;
  unsigned int phazer_x;
  unsigned int phazer_y;
  int cycle_count;
  std::string resources_path;

  unsigned int scr_style;
  // Set while scr_style stands in for a style that did not start. Here, so
  // that Cancel in Settings puts it back together with scr_style.
  koncpc::VideoStyleFallback style_fallback;
  unsigned int scr_scale;
  unsigned int scr_oglfilter;
  unsigned int scr_oglscanlines;
  unsigned int scr_scanlines;
  unsigned int scr_led;
  unsigned int scr_fps;
  unsigned int scr_tube;
  unsigned int scr_intensity;
  unsigned int scr_remanency;
  unsigned int scr_window;
  // Last window size in window coordinates; 0 = derive from scr_scale.
  unsigned int win_w;
  unsigned int win_h;
  unsigned int scr_vsync;  // video.vsync: 1=VSYNC present (default), 0=MAILBOX/
                           // IMMEDIATE on the MAIN window only (viewport
                           // windows always stay VSYNC). Safe escape hatch for
                           // the remote-desktop present stall; emulation pacing
                           // is unaffected (decoupled from render).
  unsigned int scr_bpp;    // bits per pixel of the SDL back_surface
  unsigned int scr_preserve_aspect_ratio;
  unsigned int
      scr_crt_aspect;  // 1 = force 4:3 CRT monitor aspect ratio (default)
  dword dwYScale;  // Y scale (i.e. number of lines in SDL back_surface per CPC
                   // line)
  unsigned int scr_bps;        // bytes per line in the SDL back_surface
  unsigned int scr_line_offs;  // bytes per CPC line in the SDL back_surface
                               // (2*scr_bps if doubling Y)
  unsigned int scr_green_mode;
  unsigned int scr_green_blue_percent;
  bool scr_is_ogl;

  int devtools_scale;
  unsigned int devtools_max_stack_size;

  enum class WorkspaceLayoutMode : std::uint8_t { Classic = 0, Docked = 1 };
  enum class ScreenScale : std::uint8_t { Fit = 0, X1 = 1, X2 = 2, X3 = 3 };

  WorkspaceLayoutMode workspace_layout;
  ScreenScale cpc_screen_scale;

  unsigned int snd_enabled;
  bool snd_ready;
  unsigned int snd_playback_rate;
  unsigned int snd_bits;
  unsigned int snd_stereo;
  unsigned int snd_volume;
  unsigned int snd_pp_device;
  unsigned int snd_buffersize;
  union {
    struct {
      unsigned int low;
      unsigned int high;
    };
    int64_t both;
  } snd_cycle_count_init;

  std::string kbd_layout;
  // [input] host_chords: 1 = Cmd/Ctrl+K/O/S drive the host UI (default); 0 on
  // Linux/Windows returns Ctrl+K/O/S to the CPC. See host_chords.h.
  unsigned int host_chords;

  t_DeviceConfig devices;

  unsigned int max_tracksize;

  std::string dsk_path;
  std::string tape_path;
  std::string snap_path;  // Path where machine state snapshots will be
                          // loaded/saved by default.
  std::string cart_path;

  t_slot driveA;
  t_slot driveB;
  t_slot tape;
  t_slot snapshot;
  t_slot cartridge;

  std::string printer_file;
  std::string sdump_dir;

  std::string rom_path;
  std::string rom_file[MAX_ROM_SLOTS];
  std::string rom_mf2;

  std::string current_snap_path;  // Last used snapshot path in the file dialog.
  std::string
      current_cart_path;         // Last used cartridge path in the file dialog.
  std::string current_dsk_path;  // Last used disk path in the file dialog.
  std::string current_tape_path;  // Last used tape path in the file dialog.

  // Recent files (MRU) — persisted in config [file] section
  static constexpr int MRU_MAX = 10;
  std::vector<std::string> mru_disks;
  std::vector<std::string> mru_tapes;
  std::vector<std::string> mru_snaps;
  std::vector<std::string> mru_carts;

  // [ipc] binary_port_enabled: whether the KCPC binary server (port 6545,
  // docs/protocol/kcpc-binary-v1.md) is started. Read once at startup.
  bool binary_port_enabled = true;

  // [updates]: the updater's state (docs/plans/2026-12-23-001-feat-auto-
  // update-design.md); see update::Settings.
  using UpdateSettings = update::Settings;
  UpdateSettings updates;

  // M4 Board HTTP server config
  int m4_http_port = 8080;
  std::string m4_bind_ip = "127.0.0.1";

  class InputMapper* InputMapper;
};

// The board's audio is always interleaved s16 stereo at 44.1 kHz
// (subcycle::kAudioHz), so the [sound] format fields are fixed at that: the
// SDL stream and the WAV/AVI headers read them. Every path that sets them
// from a file (the config, a profile) ends here.
inline void cpc_force_board_audio_format(t_CPC& cpc) {
  cpc.snd_playback_rate = 2;  // 44100
  cpc.snd_bits = 1;           // 16-bit
  cpc.snd_stereo = 1;
}

struct t_CRTC {
  unsigned int requested_addr;
  unsigned int next_addr;
  unsigned int addr;
  unsigned int next_address;
  unsigned int scr_base;
  unsigned int char_count;
  unsigned int line_count;
  unsigned int raster_count;
  unsigned int hsw;
  unsigned int hsw_count;
  unsigned int vsw;
  unsigned int vsw_count;
  unsigned int flag_hadhsync;
  unsigned int flag_inmonhsync;
  unsigned int flag_invsync;
  unsigned int flag_invta;
  unsigned int flag_newscan;
  unsigned int flag_reschar;
  unsigned int flag_resframe;
  unsigned int flag_resnext;
  unsigned int flag_resscan;
  unsigned int flag_resvsync;
  unsigned int flag_startvta;
  unsigned int last_hend;
  unsigned int reg5;
  unsigned int r7match;
  unsigned int r9match;
  unsigned int hstart;
  unsigned int hend;
  void (*CharInstMR)();
  void (*CharInstSL)();
  unsigned char reg_select;
  unsigned char registers[18];
  unsigned char crtc_type;  // 0=HD6845S, 1=UM6845R, 2=MC6845, 3=AMS40489
  // 6128+ split screen support
  unsigned int split_addr;
  unsigned char split_sl;
  unsigned int sl_count;
  unsigned char interrupt_sl;
};

struct t_FDC {
  int timeout;
  int motor;
  int led;
  int flags;
  int phase;
  int byte_count;
  int buffer_count;
  int cmd_length;
  int res_length;
  int cmd_direction;
  void (*cmd_handler)();
  unsigned char* buffer_ptr;
  unsigned char* buffer_endptr;
  unsigned char command[12];
  unsigned char result[8];
};

struct t_GateArray {
  unsigned int hs_count;
  unsigned char ROM_config;
  unsigned char lower_ROM_bank;
  bool registerPageOn;
  unsigned char RAM_bank;
  unsigned char RAM_config;
  unsigned char RAM_ext;  // extended bank bits from port address (Yarek 4MB)
  unsigned char upper_ROM;
  unsigned int requested_scr_mode;
  unsigned int scr_mode;
  unsigned char pen;
  unsigned char ink_values[17];
  unsigned int palette[34];
  unsigned int dark_palette[34];
  unsigned char sl_count;
  unsigned char int_delay;
};

struct t_PPI {
  unsigned char control;
  unsigned char portA;
  unsigned char portB;
  unsigned char portC;
};

struct t_PSG {
  union {
    struct {
      unsigned int low;
      unsigned int high;
    };
    int64_t both;
  } cycle_count;
  unsigned int buffer_full;
  unsigned char control;
  unsigned char reg_select;
  union {
    unsigned char Index[16];
    struct {
      unsigned char TonALo, TonAHi;
      unsigned char TonBLo, TonBHi;
      unsigned char TonCLo, TonCHi;
      unsigned char Noise;
      unsigned char Mixer;
      unsigned char AmplitudeA, AmplitudeB, AmplitudeC;
      unsigned char EnvelopeLo, EnvelopeHi;
      unsigned char EnvType;
      unsigned char PortA;
      unsigned char PortB;
    };
    PACK_BEGIN struct {
      unsigned short TonA;
      unsigned short TonB;
      unsigned short TonC;
      unsigned char _noise, _mixer, _ampa, _ampb, _ampc;
      unsigned short Envelope;
      unsigned char _envtype, _porta, portb;
    } ATTR_PACKED PACK_END;
  } RegisterAY;
  int AmplitudeEnv;
  bool FirstPeriod;
  void (*Synthesizer)();
};

// Audio oscilloscope capture — per-channel levels sampled by the PSG mixer
struct PsgScopeCapture {
  static constexpr int SIZE = 512;
  struct Sample {
    int16_t chan_a, chan_b, chan_c;
    int8_t envelope;  // 0-31
  };
  Sample buf[SIZE] = {};
  int head = 0;

  void push(int a, int b, int c, int env) {
    buf[head] = {static_cast<int16_t>(a), static_cast<int16_t>(b),
                 static_cast<int16_t>(c), static_cast<int8_t>(env)};
    head = (head + 1) % SIZE;
  }
};
extern PsgScopeCapture g_psg_scope;

struct t_VDU {
  int scanline;
  unsigned int flag_drawing;
  unsigned int frame_completed;
};

using t_MemBankConfig = std::array<std::array<byte*, 4>, 8>;

// Frame-ready notification from the Z80 emulation thread to the render (main)
// thread.  Since the triple-buffer ring decoupled the two (the Z80 never waits
// on render), this is now a pure one-way wake-up: the Z80 calls signal_ready()
// after publishing a frame; the render thread waits on it (with a timeout so it
// can keep pumping the macOS run loop) and then reads the latest published
// buffer.  There is no back-pressure — the old consumed/wait_consumed handshake
// was removed with the decouple.
struct FrameSignal {
  std::mutex mtx;
  std::condition_variable cv;
  bool ready{false};
  bool skip_render{
      false};  // set by Z80 before signal_ready; render reads after wait_ready
  bool aborted{false};  // set by doCleanUp to permanently release both threads

  // Z80 thread: a new frame has been published; wake the render thread.  A
  // no-op once aborted (during shutdown).
  void signal_ready(bool skip = false) {
    // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
    // mutated (out-param/compound-assign/loop/reference)
    std::scoped_lock lock(mtx);
    if (aborted) return;
    skip_render = skip;
    ready = true;
    cv.notify_one();
  }
  // Render thread: block until Z80 signals a frame is ready; returns
  // skip_render.
  bool wait_ready() {
    // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
    // mutated (out-param/compound-assign/loop/reference)
    std::unique_lock<std::mutex> lock(mtx);
    cv.wait(lock, [this] { return ready || aborted; });
    ready = false;
    return skip_render;
  }
  // Render thread: timed wait — returns true (and consumes the signal) if ready
  // within timeout_ms, false if not.  Used by the render loop to interleave
  // event pumping with waiting, keeping the macOS/Metal Cocoa run loop alive
  // between Z80 frames.
  bool try_wait_ready_for(int timeout_ms, bool& skip_out) {
    // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
    // mutated (out-param/compound-assign/loop/reference)
    std::unique_lock<std::mutex> lock(mtx);
    if (cv.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                    [this] { return ready || aborted; })) {
      if (aborted) return false;
      ready = false;
      skip_out = skip_render;
      return true;
    }
    return false;
  }
  // Shutdown: permanently release the render thread from any current/future
  // wait.  After this call, signal_ready is a no-op and wait_* return
  // immediately.  Used by doCleanUp before joining the Z80 thread.
  void abort() {
    std::scoped_lock const lock(mtx);
    aborted = true;
    cv.notify_all();
  }
};

// Emulation/render thread synchronization — see kon_cpc_ja.cpp
extern std::atomic<bool> g_emu_paused;  // true while Z80 thread is halted
extern std::atomic<bool>
    g_z80_idle;  // true when Z80 thread is NOT inside z80_execute()
extern FrameSignal g_frame_signal;  // back_surface handoff between threads

// kon_cpc_ja.cpp
void set_osd_message(const std::string& message,
                     uint32_t for_milliseconds = 1000);
void koncpc_queue_virtual_keys(const std::string& text);
void ga_init_banking(t_MemBankConfig& membank_config, unsigned char RAM_bank);
void ga_memory_manager();
void memory_set_read_bank(int slot, byte* ptr);
void memory_set_write_bank(int slot, byte* ptr);
bool driveAltered();
// What the quit dialog asks about: driveAltered(), or a Symbiface II IDE
// image with unsaved writes (beads-nfz8). The other prompts use driveAltered().
bool quitLosesWrites();

// True once koncpc_main() has read the configuration file into CPC.  Guards
// every write-back of the real config, so a process that never loaded it --
// the unit-test binary, or a shutdown before startup finished -- leaves the
// user file untouched.
bool koncpc_config_loaded();

// Snapshot CPC.printer / CPC.scr_window as the user's deliberate intent.
// Call after Options▸Save (and any other path that intentionally persists
// those fields).  cleanExit / MRU write-backs restore this snapshot so a
// failed printer_start() or a live fullscreen toggle cannot poison the file.
void koncpc_capture_config_intent();

// Write the real config with printer/scr_window restored to the captured
// intent.  Live CPC values are preserved across the call.  No-op (false)
// when the config was never loaded.
bool koncpc_save_configuration_preserving_intent();

class CpcStopCoordinationGuard {
 public:
  CpcStopCoordinationGuard();
  ~CpcStopCoordinationGuard();
  CpcStopCoordinationGuard(const CpcStopCoordinationGuard&) = delete;
  CpcStopCoordinationGuard& operator=(const CpcStopCoordinationGuard&) = delete;

  uint64_t resume_epoch() const { return resume_epoch_; }
  uint64_t breakpoint_generation() const { return breakpoint_generation_; }

 private:
  uint64_t resume_epoch_ = 0;
  uint64_t breakpoint_generation_ = 0;
};

// How long a pause lease (and cpc_wait_until_idle() by default) waits for the
// Z80 thread to leave z80_execute(). A frame is at most tens of ms even on the
// Faithful tier, so reaching this means the thread is stuck; waiting longer
// would only hang the IPC server or the UI along with it.
constexpr int kCpcIdleTimeoutMs = 5000;
// Once a wait has timed out, later waits give up after this instead, until
// the thread is seen idle again: a stuck thread must not cost the UI another
// full kCpcIdleTimeoutMs freeze on every click. Still several frames long, so
// a thread that was only slow recovers on the next attempt.
constexpr int kCpcIdleRetryMs = 250;
// The bound in force (kCpcIdleTimeoutMs unless a test lowers it, so a
// fail-closed test proves the cap without waiting out the production value).
int cpc_idle_timeout_ms();
void cpc_set_idle_timeout_ms(int timeout_ms);

// RAII ownership of a destructive pause critical section.
//
// Acquires a pause lease, pauses the machine, and (by default) waits until the
// Z80 thread is idle. While any lease is held, cpc_resume() is deferred:
// it neither clears CPC.paused nor advances the resume epoch. Leases overlap
// and are counted.
//
// Hold one whenever the caller touches shared machine/video state (reset,
// rebuild, snapshot, fullscreen, video reinit, stepped Z80 state), and check
// idle() before doing so.
//
// A holder says how it lets go, with exactly one of three calls (beads-mk1w):
//
//   restore_run_state()  the operation borrowed the machine: put back what
//                        was there (reg set, snapshot, disk, video reinit).
//   release_stopped()    the operation is a stop somebody asked for: a step,
//                        a machine that failed to build.
//   release_running()    the operation promises a running machine: reset,
//                        the start of a frame step.
//
// Never by hand (`release(); if (!was_paused) cpc_resume();`). That resumes
// over a breakpoint that fired in the frame the lease waited out, leaves an
// instant in which the machine is paused with no lease held (a real stop, to
// cpc_stopped()), and does nothing at all while another lease is held. A
// lease that just goes out of scope drops its count and nothing else: the
// machine stays as it is and nobody is told why, which is right only for a
// process on its way out.

// Why the machine stopped, as it is announced. The numbers are the `reason` of
// EVT_STOPPED in docs/protocol/kcpc-binary-v1.md.
enum class CpcStopReason : uint8_t {
  Paused = 1,        // somebody paused: a client, the text IPC, the GUI
  Breakpoint = 2,    // execution reached a breakpoint
  Watchpoint = 3,    // a watched memory range was read or written
  IoBreakpoint = 4,  // a port comparator matched
  StepDone = 5,      // a step finished where it was meant to
  StepTimeout = 6,   // a walk hit its deadline
  StepStalled = 7,   // a walk could make no progress
};

// Who asked for a stop or a run, and why: what the announcement of the run
// state (below) says about it. Every pause, resume and lease exit takes one;
// the default is "somebody, no KCPC request".
struct CpcRunCause {
  CpcStopReason reason = CpcStopReason::Paused;  // stops only
  uint32_t client = 0;   // KCPC client_id whose request this is, or 0
  uint32_t request = 0;  // that request's id, or 0
  // The request is a step. On a run: a step starts, and the next stop ends
  // it, whatever causes that stop. On a stop: a step ends here, which is
  // announced even when the machine was stopped before it (a single step of
  // a paused machine changes no run state, and still moved the registers).
  bool step = false;
  bool has_pc = false;  // stops: `pc` is where the machine stopped
  word pc = 0;
  // Stops at a breakpoint, a watchpoint or an I/O breakpoint: what was hit.
  // `addr` is the breakpoint's address, the watched address or the port;
  // `access` is 1 for a read (or IN) and 2 for a write (or OUT), 0 for an
  // execution breakpoint; `value` is the data bus at a watch or I/O hit and
  // `old_value` the byte a watched write replaced.
  word addr = 0;
  uint8_t access = 0;
  byte value = 0;
  byte old_value = 0;
};

enum class CpcRunEventKind : uint8_t { Stopped, Resumed, Reset };

struct CpcRunEvent {
  CpcRunEventKind kind = CpcRunEventKind::Stopped;
  CpcStopReason reason = CpcStopReason::Paused;  // Stopped only
  uint32_t cause_client = 0;
  uint32_t cause_request = 0;
  // Stopped: the KCPC client whose step this stop ends, or 0.
  uint32_t step_client = 0;
  word pc = 0;  // Stopped: the program counter at the stop
  // Stopped at a breakpoint, watchpoint or I/O breakpoint: as in CpcRunCause.
  word addr = 0;
  uint8_t access = 0;
  byte value = 0;
  byte old_value = 0;
};

// The run state is announced, not sampled. Three things settle it, all under
// the pause mutex: cpc_pause(), a resume that is applied, and the last pause
// lease letting go. At each of them the state that now holds is compared with
// the one last announced and the observer is called only when they differ.
// A lease that pauses a running machine and runs it again is therefore never
// announced: while any lease is held the state is not settled.
//
// A stop is announced once it has happened, not when it was asked for: a
// pause from another thread leaves the frame in flight to finish, and the
// announcement waits until the frame runner is parked, so that its `pc` and
// the frame count are the ones a read that follows it sees.
//
// The observer runs under the pause mutex, on whichever thread settled the
// state (the frame runner included). It must not block, allocate, or call
// anything that pauses, resumes or takes a lease. One observer; nullptr for
// none.
using CpcRunStateObserver = void (*)(const CpcRunEvent&);
void cpc_set_run_state_observer(CpcRunStateObserver observer);
// The state last announced, and whether a step is in progress. Lock-free:
// safe on paths a running machine hits per request.
bool cpc_announced_stopped();
bool cpc_step_active();
// The frame runner calls this whenever it finds the machine paused and has
// parked: a stop that was asked for while a frame ran is announced here.
void cpc_runner_parked();
// Tells the observer the CPC was reset. emulator_reset() calls it.
void cpc_announce_reset(const CpcRunCause& cause);

// A walk: a step that runs and stops the machine as often as it needs to on
// its way (step over a call, step out of a routine, run to an address). It
// is one step to everybody else. While a walk is open:
//
//   - the stops it passes through are not announced. cpc_announced_stopped()
//     still follows them, so the walk itself can wait for one without taking
//     the pause mutex: that is the lock-free "stopped, not merely leased"
//     signal (beads-pja3). g_emu_paused is not it: a pause lease sets that
//     for the length of somebody's memory write, and a walk that took it for
//     a stop ended half way with the machine still running;
//   - the first time it runs a stopped machine is announced as a resume that
//     names the step;
//   - when the last walk closes, the step ends with one stop, announced with
//     the verdict the walk gave last: it finished, timed out, stalled, or was
//     stopped by something else (a breakpoint, somebody's pause), which is
//     then announced as what it was.
//
// Walks nest (the step-out walk runs to an address for every call it skips)
// and only the outermost one announces. `step` names the request, for the
// events; a walk that opens while a step is already in progress joins it.
// Somebody's pause during a walk (cpc_pause(), a lease let go with
// release_stopped()) also sets cpc_walk_interrupted(), which every walk
// polls: the machine may be stopped already at that moment, and then there
// is no stop to wait for.
void cpc_walk_begin(const CpcRunCause& step = {});
void cpc_walk_end();
// How the step ended, unless something says otherwise later: the latest
// verdict stands. `outcome.reason` is StepDone, StepTimeout or StepStalled,
// or Breakpoint with `pc` and `addr` for a breakpoint the walk met while it
// was single-stepping (the probe is blind there, so nobody else noted it).
void cpc_walk_verdict(const CpcRunCause& outcome);
void cpc_walk_verdict(CpcStopReason reason);
// The step ended because something else stopped the machine. The stop is
// announced as what it was: the breakpoint that was hit, the pause. This is
// also what a walk that gave no verdict ends with.
void cpc_walk_stopped_by_other();
// One walk, for the length of a scope.
class CpcWalk {
 public:
  explicit CpcWalk(const CpcRunCause& step = {}) { cpc_walk_begin(step); }
  ~CpcWalk() { cpc_walk_end(); }
  CpcWalk(const CpcWalk&) = delete;
  CpcWalk& operator=(const CpcWalk&) = delete;
};
// Whether somebody asked for a stop since the outermost walk opened.
// Lock-free.
bool cpc_walk_interrupted();
// Ends the walk in progress, if there is one, as a pause would, without
// pausing anything: for a core that is shutting down.
void cpc_walk_interrupt();
// Runs the machine for a walk and gives the resume epoch the run belongs to.
// Not while a pause lease is held (the walk tries again shortly: a lease is
// one operation long), and not once the walk has been interrupted.
enum class CpcWalkRun : uint8_t { Running, LeaseHeld, Interrupted };
CpcWalkRun cpc_walk_run(uint64_t& epoch);

enum class CpcPauseLeaseMode {
  WaitImmediately,  // pause + wait for g_z80_idle (default)
  PauseOnly,        // pause under lease; caller must call wait() after any
                    // setup that must precede going idle (e.g. frame abort)
};

class CpcPauseLease {
 public:
  explicit CpcPauseLease(
      CpcPauseLeaseMode mode = CpcPauseLeaseMode::WaitImmediately,
      int idle_timeout_ms = -1);  // -1: cpc_idle_timeout_ms()
  ~CpcPauseLease();
  CpcPauseLease(const CpcPauseLease&) = delete;
  CpcPauseLease& operator=(const CpcPauseLease&) = delete;
  CpcPauseLease(CpcPauseLease&& other) noexcept;
  CpcPauseLease& operator=(CpcPauseLease&&) = delete;

  // Whether the machine was paused before this lease, or, when other leases
  // were already held, before the first of them: never "paused" merely
  // because another holder's lease had paused it. For reporting (a KCPC read
  // stamps its reply with it). Not for deciding whether to resume: that is
  // restore_run_state()'s job, and it knows about stops that came later.
  bool was_paused() const { return was_paused_; }
  bool active() const { return active_; }
  // True once the Z80 thread is known idle. False after a wait that timed
  // out: the machine is paused (the lease still holds it) but a frame may be
  // running, so the holder must NOT touch machine state. Fail closed: call
  // restore_run_state() and report the failure (IPC: ERR 409 z80-not-idle).
  //
  // Idle also means alone among the holders that may change the machine
  // (beads-nhfy): a holder on another thread that went idle first keeps it
  // until it lets go, and this one waits for that within the same bound. A
  // thread that already holds the machine does not wait for itself, nor does
  // the frame runner inside its own turn.
  bool idle() const { return idle_; }
  // Wait (bounded) for g_z80_idle, then for any holder on another thread to
  // let go; returns idle(). Idempotent once idle.
  bool wait();
  // For a holder that waits for another thread which takes a lease of its
  // own (IPC `profile load` waits for the main thread's rebuild): lets that
  // thread have the machine while wait_for_it() runs, keeping it paused, and
  // takes it back afterwards. False when it could not be taken back within
  // the bound: idle() is then false and the holder must not touch the
  // machine.
  bool lend(const std::function<void()>& wait_for_it);
  // Drop the lease and put the run state back: run the machine if it was
  // running before the first of the leases now held and nobody has stopped
  // it since. With other leases still held the machine stays theirs, and the
  // last one to let go does this.
  void restore_run_state();
  // Drop the lease and leave the machine stopped, as a stop somebody asked
  // for: other holders will not run it again when they let go.
  void release_stopped(const CpcRunCause& cause = {});
  // Drop the lease and run the machine, whatever state it was found in. With
  // other leases still held it runs when the last of them lets go (unless
  // somebody stops it first).
  void release_running(const CpcRunCause& cause = {});
  // Runs read() while this is the only lease held, and keeps it the only one
  // until read() returns: a new lease waits for the pause mutex this holds.
  // For a holder that only copies out of the machine and must not do so
  // while another holder is changing it (a KCPC read that fell back to a
  // lease, against a machine rebuild reallocating the RAM it is copying).
  // Waits up to timeout_ms for the other holders to let go; false when they
  // did not, or the lease is not idle, and read() was then not called.
  // read() must only copy: every pause, resume and lease waits for it.
  bool read_alone(const std::function<void()>& read, int timeout_ms);
  // The same for a holder that changes the machine and must not do so while
  // another holder is changing or rebuilding it (a KCPC write, against a
  // rebuild reallocating the RAM it writes to). change() has to be short and
  // must not pause, resume or take a lease: all of those wait for it.
  bool change_alone(const std::function<void()>& change, int timeout_ms) {
    return read_alone(change, timeout_ms);
  }

 private:
  void acquire(CpcPauseLeaseMode mode);
  void release();  // drop the count only; what the destructor does
  bool claim_machine(int timeout_ms);
  void let_go_of_machine_locked();
  bool was_paused_ = false;
  bool active_ = false;
  bool idle_ = false;
  bool owns_ = false;  // counted in the machine's holder (claim_machine())
  uint64_t hold_id_ = 0;
  int idle_timeout_ms_ = -1;
};

// Puts the keyboard table and character set of `keyboard` (CPC.keyboard) into
// a system ROM image of that model. False, and the image untouched, when it
// has no such table where that firmware keeps it.
bool rom_patch_keyboard(byte* rom, size_t rom_size, unsigned int model,
                        unsigned int keyboard);

// Runs work() with the machine held still under a pause lease, puts the run
// state back (also when work() throws) and returns what it returned;
// ERR_Z80_NOT_IDLE, with work() not called, when the machine could not be had.
// A caller that already holds a lease on this thread may use it too, as may the
// frame runner between frames. Not for code that runs under the pause mutex
// (CpcPauseLease::change_alone()): taking a lease there would deadlock.
int cpc_with_machine_held(const std::function<int()>& work);

// Announced as a reset to the run-state observer, with `cause`.
void emulator_reset(const CpcRunCause& cause = {});
// True when the machine is paused and no CpcPauseLease is held: somebody
// stopped it and nobody is about to put the run state back. A lease pauses
// the machine for the length of one operation; code that waits for emulated
// time to pass (a frame step) must not take that for the machine having been
// stopped under it, and asks this instead of reading CPC.paused.
bool cpc_stopped();
// True when the board is running: after subcycle_bridge_start() at boot (not
// merely once emulator_init() has allocated memory: the slots are loaded and
// the board started after init, outside its lease), or in unit tests when a
// bridge machine is up without init. The text IPC server listens before init
// but runs no command that needs the machine before it is up
// (ipc_hold_commands()). While this is false (a machine that failed to
// rebuild) the commands that would dereference null machine state are refused
// with ERR 409 machine-not-ready (reset; gfx view/paint), and the memory
// views fall back to open-bus reads / dropped writes instead of touching null
// banks (beads-nzhe). emulator_reset() itself fails closed on the init flag
// too.
bool cpc_machine_ready();
// Bytes allocated behind pbRAM (0 while it is null): the bound for any index
// into the host RAM buffer. CPC.ram_size is only the staged setting. Lock-free
// readers load this BEFORE pbRAM (it is published first and cleared last).
size_t cpc_host_ram_bytes();
// Queue a buffer for deferred release: freed at the next machine build (top of
// release_previous_machine) or at shutdown, never at the replace site —
// lock-free IPC readers may still hold the old pointer (beads-nzhe).
void cpc_defer_free(byte* ptr);
// Calls read() if the machine is stopped right now -- paused, no pause lease
// held, the frame runner idle -- and keeps it stopped until read() returns: a
// resume, a pause lease and the frame runner all wait for the pause mutex this
// holds. False when the machine is not in that state; read() was then not
// called and nothing waited.
//
// This is how a tool reads a stopped machine without becoming a reason for a
// Run to be refused. A CpcPauseLease would do for the read itself, but
// cpc_resume() does nothing while any lease is held, so a client polling a
// paused machine through leases swallows the user's Run now and then. read()
// must only copy: every pause and resume in the process waits for it.
bool cpc_read_while_stopped(const std::function<void()>& read);

// True on the frame runner while it is inside a frame turn (EmuFrameTurn):
// the IPC events it runs, at a watched write or in the frame epilogue. Such a
// caller already has the machine; waiting for a frame boundary would be
// waiting for itself.
bool cpc_in_frame_turn();
void cpc_pause(const CpcRunCause& cause = {});
uint64_t cpc_resume();
// Like cpc_resume(), but reports whether a pause lease deferred the call.
// False means the machine is still paused because a CpcPauseLease is held.
bool cpc_resume_applied(const CpcRunCause& cause = {});
// Runs the machine, and is never dropped. cpc_resume() does nothing while a
// pause lease is held, which is right for a caller that only undoes its own
// pause and wrong for one that was asked to run the machine: its request
// vanished whenever another actor happened to hold a lease (beads-pja3).
// Here the run is recorded for the lease chain instead, and the machine runs
// when the last holder lets go, unless somebody stops it first. True when
// the machine is running on return, false when a lease deferred it.
bool cpc_run(const CpcRunCause& cause = {});
// system.auto_pause: what the main window tells the machine. Left: the
// window lost focus or the pointer, or was minimised. Returned: it got focus
// or the pointer back. No-op while CPC.auto_pause is 0. Main thread only.
enum class CpcAutoPauseSignal : uint8_t { Left, Returned };
void cpc_auto_pause(CpcAutoPauseSignal signal);
// The resume epoch: a number that changes whenever somebody runs a stopped
// machine. A pause lease that pauses a running machine and puts it back does
// not change it (the run it interrupted goes on), so the holder of an epoch
// can tell "my run is still the run" across other actors' leases. Lock-free.
uint64_t cpc_resume_epoch();
bool cpc_pause_if_epoch(uint64_t expected_epoch);
// Spin until the Z80 thread has left z80_execute(). cpc_pause_if_epoch() only
// flags the pause under the pause mutex — that mutex serialises pause/resume
// transitions, NOT execution — so a caller that then touches Z80 state from
// another thread must wait here first. No-op in headless mode.
//
// Returns false if `timeout_ms` elapsed first. Always bounded: a Z80 thread
// that never goes idle must not take the IPC server or the UI down with it.
// -1 (the default) means cpc_idle_timeout_ms().
bool cpc_wait_until_idle(int timeout_ms = -1);
// Wait until a stop asked for has happened: cpc_announced_stopped(). A pause
// only stops the machine between frames, so in the threaded loop the frame
// in flight runs on after the request, and a reply sent then calls a running
// machine stopped (beads-wrkg, beads-veb0). The stop is announced when the
// frame runner parks. Bounded by cpc_idle_timeout_ms(), since a pause lease
// another actor holds delays the announcement until it lets go, and ended at
// once when `should_abort` says so (a server shutting down). False if it
// ended before the stop was announced.
bool cpc_wait_announced_stopped(const std::function<bool()>& should_abort = {});
// Atomically commits a staged engine breakpoint only if no later resume has
// invalidated it. Publishes the hit after the paused state is visible.
//
// `hit` says what is announced (reason, and the address, access and values
// of the hit); `hook_pc` and `watchpoint` are what the breakpoint hit hook is
// given, as before.
bool cpc_commit_breakpoint_stop(uint64_t hit_epoch, uint64_t arming_generation,
                                const CpcRunCause& hit, word hook_pc,
                                bool watchpoint);
namespace kcpc {
enum class Status : std::uint16_t;
}  // namespace kcpc
enum class BinLoadResult : std::uint8_t {
  Ok,
  FileError,  // missing, unreadable, empty or too big
  NotIdle,    // the Z80 thread would not stop; nothing was written
};
// Copy a raw binary into RAM at `offset` and launch it through MC START
// PROGRAM.
BinLoadResult bin_load(const std::string& filename, const size_t offset);
// Save the machine's canonical frame to `path` as a PNG, each row shown twice
// (768x544 RGBA), copied through the KCPC gate like `hash frame`
// (kcpc_host_frame_copy()), so it is one whole frame from any thread and the
// same picture in every build (beads-2hoi). kOk when saved, kInternal when the
// file could not be written, else why the copy was refused (kNotPresent with
// no machine, kBusy, kShuttingDown).
kcpc::Status dumpScreenTo(const std::string& path);
void dumpScreen();
// Save an RGB24 frame (768x272, packed) to `path` the way dumpScreenTo()
// does. kOk, or kInternal when the file could not be written.
kcpc::Status koncpc_save_frame_png(const std::vector<uint8_t>& rgb24,
                                   const std::string& path);
int emulator_init();

// Rebuild the emulated machine safely, and report whether it worked.
//
// emulator_init() frees and re-attaches memory the board holds raw pointers to
// — the cartridge image and the expansion-ROM images — and wipes the I/O
// dispatch table. Doing that while the Z80 thread is inside a frame is a
// use-after-free. cpc_pause() alone only raises a flag; the thread can still be
// mid-frame until it observes it, so the WAIT is the part that matters. This is
// the same contract emulator_reset() and koncpc_toggle_fullscreen() follow.
//
// Restores whatever run state the caller was in. Returns emulator_init()'s
// code; non-zero means the machine is NOT usable and is left paused.
int koncpc_rebuild_machine();

// Put another cartridge in the port of the built machine. THE way to load a
// cartridge after boot: the menus, drag and drop and the text IPC all come
// here. Loading frees the image the board reads through a raw pointer, so it
// is done with the machine held, the board is pointed at the new image, and
// the machine is reset to boot it. A file that is refused changes nothing:
// the cartridge that was in the port stays, as does CPC.cartridge.file.
// Returns 0, the loader's ERR_* code, or ERR_Z80_NOT_IDLE. Restores the
// caller's run state.
int cpc_cartridge_insert(const std::string& path);
// The load and the re-attach alone, without the reset, for a caller that
// holds the machine itself (a pause lease that is idle).
int cpc_cartridge_swap(const std::string& path);
// Called after every rebuild that worked, on the thread that rebuilt, while
// that thread still holds its pause lease: nothing clocks the new machine
// yet, so the hook may read it. `was_paused` is the run state the rebuild is
// about to put back. It must not pause, resume or take a lease. One hook;
// nullptr removes it.
using CpcMachineRebuiltHook = void (*)(bool was_paused);
void cpc_set_machine_rebuilt_hook(CpcMachineRebuiltHook hook);
int video_set_palette();
// How the frame is put on the window now: scanlines, monitor colour and
// intensity, as the settings say.
struct PresentParams;
PresentParams koncpc_present_params();
void video_update_palette_entry(int index, uint8_t r, uint8_t g, uint8_t b);
void init_joystick_emulation();
// Re-read CPC.kbd_layout into the live host→CPC key map (Settings ▸ Input).
void koncpc_reload_host_keymap();
// The scr_window value (1 = windowed, 0 = fullscreen) a Fullscreen toggle
// asks for: the flip starts from the window's real state when one is known
// and no request is pending, else from scr_window. See kon_cpc_ja.cpp.
unsigned int koncpc_fullscreen_toggle_target(
    int pending_request, unsigned int scr_window,
    std::optional<bool> window_is_fullscreen);
// Whether the main window is fullscreen right now; nullopt without a window.
std::optional<bool> koncpc_main_window_is_fullscreen();
// The main window's size in window coordinates; 0x0 without a window.
void koncpc_main_window_size(int& w, int& h);
// Registers that hand a RAM program at `entry` to the firmware's MC START
// PROGRAM (&BD16) — the launch RUN" performs. Used by -i/--inject.
class t_z80regs;
void koncpc_firmware_launch_regs(t_z80regs& regs, word entry);
// True when the byte at &BD16 is a firmware jumpblock entry (RST 1 or JP):
// MC START PROGRAM is there to be called.
bool koncpc_firmware_jumpblock_present(byte opcode_at_bd16);
// The three bytes at &BD16 `now` and as the power-on fill left them: the
// jumpblock is built when it has an entry opcode there that the fill did not
// put there.
bool koncpc_firmware_jumpblock_built(const byte* now, const byte* at_power_on);
bool koncpc_firmware_jumpblock_ready();
// The -i launch: through the firmware when its jumpblock is present, else a
// direct entry (a prepared ROM without firmware).
void koncpc_inject_launch_regs(t_z80regs& regs, word entry,
                               byte opcode_at_bd16);
// The configuration file this session loaded ("" before loadConfiguration).
const std::string& koncpc_config_file();
void update_cpc_speed();
int printer_start();
void printer_stop();
// CPC.printer changed while running: opens or closes the capture file with
// the machine held. False when it could not; CPC.printer is then put back to
// what is really in effect.
bool koncpc_apply_printer_setting();
// The Symbiface II was switched on while running: opens the disc images the
// config names and fits them. False when one could not be used; `failed` then
// names it.
bool koncpc_mount_ide_images(std::string& failed);
int audio_init();
void audio_shutdown();
void audio_pause();
void audio_resume();
void audio_enable();        // runtime "Enable Sound": lazily opens the stream
void audio_apply_volume();  // push CPC.snd_volume to the AY stream's gain
void mouse_init();
int video_init();
void video_shutdown();
void cleanExit(int returnCode, bool askIfUnsaved = true);
// The main loop's share of quitting, for a loop of its own (--connect): a
// SIGTERM/SIGINT ends the process without a dialog; an SDL_EVENT_QUIT carries
// the exit code an off-main cleanExit() posted, or is a gesture.
void koncpc_quit_on_signal();
void koncpc_quit_from_sdl_event();
#ifdef KONCPC_SDL
// The window's display scale changed, or it moved (off every display, say).
union SDL_Event;
void koncpc_handle_window_geometry_event(const SDL_Event& event);
// A gamepad or raw joystick event (hotplug, button, axis): what it presses
// goes through controller_apply_bit() and the input sink.
void koncpc_handle_controller_event(const SDL_Event& event);
#endif
// Main thread only: the user answered a quit dialog of the UI's own with
// "Quit anyway", so the unsaved disc and IDE writes are dropped.
void cleanExitQuitAnyway(int returnCode);
// Main thread only: an update asks to quit and relaunch (Sparkle on macOS).
// Asks the gesture's question first, as cleanExit() would, and returns
// whether the quit may go ahead. On true, the updater's quit that follows
// within a few seconds, with nothing more left unsaved, is taken as answered
// and not asked again (koncpc_update_quit_answer_holds()); on false nothing
// changes.
bool koncpc_confirm_update_quit();

extern bool g_headless;

// The printer capture file ([printer] config; opened/closed by the host in
// kon_cpc_ja.cpp). The engine=1 bridge drains the printer Device's
// strobe-clocked bytes into it each frame.
extern FILE* pfoPrinter;

// Is an autotype KONCPC_WAITBREAK in flight (queued or currently blocking)?
// The engine=1 bridge mirrors the legacy break-at-0 into the probe for
// exactly this window (see subcycle_bridge_sync_probe).
bool autotype_waitbreak_in_flight();

// Return the path to the best (i.e: most specific) configuration file.
// Priority order is:
//  - koncepcja.cfg in the same directory as koncepcja binary
//  - $XDG_CONFIG_HOME/koncepcja.cfg
//  - $HOME/.config/koncepcja.cfg
//  - $HOME/.koncepcja.cfg
//  - /etc/koncepcja.cfg
std::string getConfigurationFilename(bool forWrite = false);
// The file a save of `path` writes: the one named with -c, when there is one
// (made from `path` when it does not exist yet). On macOS, a config read from
// the running app bundle (Contents/Resources) is written to the profile config
// instead (config_location.h): the first such call copies the bundle file
// there, and from then on koncpc_config_file() names the profile file.
// Elsewhere, and when the copy fails, `path` itself. Main thread.
std::string koncpc_config_write_path(const std::string& path);
// The file a save of `path` will write, as koncpc_config_write_path() decides
// it, without copying anything or changing koncpc_config_file(). Any thread
// (it reads only binPath, the command line and the environment).
std::string koncpc_config_save_target(const std::string& path);
// The config file the sidecars (imgui.ini, layouts/) sit next to: the one
// getConfigurationFilename() finds, or on macOS the profile config when that
// one is in the app bundle (its directory is created). Empty without a
// config.
std::string koncpc_config_sidecar_file();
// On macOS, run from an app bundle: moves the user's files that 6.10.0 left
// inside it (save states, screenshots, the printer file, imgui.ini, layouts/)
// out to where this build reads them (config_location.h,
// bundle_user_file_moves()). Copies, then deletes; never replaces a file;
// logs each move. A no-op anywhere else and on every later launch.
void koncpc_move_user_files_out_of_bundle();
// SDL_GetPrefPath("konCePCja", "konCePCja") (created; ends in '/'), the
// fallback for user exports; empty when SDL has none or is not linked.
std::string koncpc_pref_dir();
// Load a 16K expansion ROM into `slot` and fit it in the CPC. `rom_file` is a
// bare name resolved against CPC.rom_path, or a full path. Replaces whatever
// occupied the slot. Returns 0 on success, an ERR_* code on a bad image; a
// missing file or a non-CPC ROM clears the slot and still returns 0.
int load_expansion_rom_slot(int slot, const std::string& rom_file);

// Its two halves, for a caller that reports what went wrong itself (IPC `rom
// load`). read_expansion_rom() gives a 16K image, zero-filled past the end of
// a shorter file and without its AMSDOS header, or null and why.
// fit_expansion_rom() puts such an image into `slot` in place of what was
// there; the machine must not be running.
enum class RomImageError : std::uint8_t {
  None,
  Missing,
  TooShort,  // under 128 bytes, after the AMSDOS header if there is one
  TooBig,    // more than 16K
  NotARom,
  ReadError,
};
std::unique_ptr<byte[]> read_expansion_rom(const std::string& path,
                                           RomImageError& why);
void fit_expansion_rom(int slot, std::unique_ptr<byte[]> image);
// Takes the ROM out of `slot` and clears its name in CPC.rom_file. The caller
// holds the machine.
void unload_expansion_rom(int slot);

// Fill CPC from the config file. Expansion-device settings land in
// CPC.devices only; apply_device_config() makes them live.
void loadConfiguration(t_CPC& CPC, const std::string& configFilename);
// Write CPC (including CPC.devices) back to the file, as is: the serializer.
// Runtime saves go through koncpc_save_live_configuration().
// `intent`, when set, is written instead of the live printer and scr_window,
// which hold what the session runs with rather than what the user asked for.
struct ConfigIntent {
  unsigned int printer;
  unsigned int scr_window;
};
bool saveConfiguration(t_CPC& CPC, const std::string& configFilename,
                       const ConfigIntent* intent = nullptr);
// CPC.devices -> the device globals (enables, Silicon Disc init, IDE images,
// serial backend). Startup runs it once after loadConfiguration().
void apply_device_config(const t_CPC& CPC);
// The device globals -> CPC.devices, so a save persists runtime toggles.
void capture_device_config(t_CPC& CPC);
// The save every runtime path uses: capture_device_config(CPC), then
// saveConfiguration(CPC, koncpc_config_write_path(path)). `serial_override`,
// when set, is written instead of the live serial config (Options "save without
// restart").
bool koncpc_save_live_configuration(
    const std::string& path, const SerialConfig* serial_override = nullptr,
    const ConfigIntent* intent = nullptr);

void set_cursor_visibility(bool show);

// Main thread: aims the light gun at a point of the window that shows the
// picture, in either layout. A coordinate left out stays as it is, and a point
// of another window (window_id; 0: the right one) is ignored.
void cpc_aim_light_gun(std::optional<float> x, std::optional<float> y,
                       uint32_t window_id = 0);

int koncpc_main(int argc, char** argv);

// fdc.c

// psg.c

double* video_get_green_palette(int mode);
double* video_get_rgb_color(int color);
