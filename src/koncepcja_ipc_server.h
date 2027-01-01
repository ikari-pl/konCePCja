#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

// Event trigger types
enum class EventTrigger : std::uint8_t { PC, MEM_WRITE, VBL };

struct IpcEvent {
  int id;
  EventTrigger trigger;
  uint16_t address;     // PC or memory address (for PC/MEM_WRITE triggers)
  uint8_t value;        // expected value (for MEM_WRITE, 0 = any)
  bool match_value;     // whether to check value on MEM_WRITE
  int vbl_interval;     // fire every N VBLs (for VBL trigger)
  int vbl_counter;      // countdown for VBL
  bool one_shot;        // remove after first fire
  std::string command;  // IPC command to execute when triggered
};

// konCePCja IPC Server
class KoncepcjaIpcServer {
 public:
  ~KoncepcjaIpcServer();
  void start();
  void stop();
  int port() const { return actual_port.load(); }
  // False once stop() has been called; long-running commands (the `wait`
  // family) give up on it so stop()'s join does not wait out their deadline.
  bool is_running() const { return running.load(); }

  void notify_breakpoint_hit(uint16_t pc, bool watchpoint,
                             uint64_t arming_generation);
  bool consume_breakpoint_hit(uint16_t& pc, bool& watchpoint);
  // Non-consuming peek. A caller that resumes the machine on the caller's
  // behalf (see `input key`'s tap) must not resume THROUGH a breakpoint that
  // fired while it held the CPU; the hit itself still belongs to `wait bp`.
  // Generation-aware so it agrees with consume_breakpoint_hit(): a latched hit
  // from a PREVIOUS arming is one the consumer would drop, so it must not
  // suppress the tap's resume and strand the machine paused.
  // Defined in the .cpp: it consults z80_breakpoint_generation(), and pulling
  // z80_view.h into this header just for that would widen the include graph.
  bool breakpoint_hit_pending() const;

  // Frame stepping: set by IPC "step frame N", decremented by main loop each
  // frame
  std::atomic<int> frame_step_remaining{0};
  // Set true when frame stepping is active; main loop pauses when count reaches
  // 0
  std::atomic<bool> frame_step_active{false};
  // Only frames that began with a keyboard snapshot newer than this serial
  // (g_kbd_publish_serial) count toward the step. 0 counts every frame; a key
  // tap arms it with the serial read after its press, so the hold is measured
  // in frames the firmware could actually scan the key in (beads-cjej).
  std::atomic<uint64_t> frame_step_after_serial{0};

  // Arm a frame step of n counted frames (see frame_step_after_serial).
  // There is one counter, and the step armed on it owns it until it ends:
  // returns that step's ticket, or 0 when another step is running (a second
  // starter replaced the count, so the first step ended with the second,
  // beads-y3tm).
  uint64_t arm_frame_step(int n, uint64_t after_serial = 0);
  // Whether the step with this ticket is still running.
  bool frame_step_running(uint64_t ticket) const;
  // Disarms the step with this ticket without pausing anything; a step armed
  // since by somebody else is left alone. Callable under the pause mutex.
  void cancel_frame_step(uint64_t ticket);
  // Called by the emulation loop at each completed frame with the serial of
  // the keyboard snapshot that frame began with. Returns true when this frame
  // finished the step; the caller then pauses and calls
  // notify_frame_step_done().
  bool frame_step_tick(uint64_t frame_kbd_serial);

  // Signal that frame stepping has completed (called from main loop)
  void notify_frame_step_done();
  // Block until the step with this ticket has ended
  void wait_frame_step_done(uint64_t ticket);

  // How wait_frame_step_until() ended.
  enum class FrameStepWait : std::uint8_t {
    Done,        // the counted frames ran; the main loop paused the machine
    Breakpoint,  // a breakpoint/watchpoint stopped the machine first
    Timeout,     // the deadline passed first
    Aborted,     // should_abort() said to give up (server shutting down)
  };
  // Like wait_frame_step_done(), but bounded by `deadline` and outliving a
  // plain pause: frames only count while the machine runs, so a pause someone
  // else lifts again (the -i injection's) just delays the count. Anything but
  // Done disarms the step, so a late tick cannot pause a later run.
  FrameStepWait wait_frame_step_until(
      uint64_t ticket, std::chrono::steady_clock::time_point deadline,
      const std::function<bool()>& should_abort);

  // Event system — called from hot paths, must be fast. A matching event's
  // command runs on the calling thread after the event lock is dropped, so it
  // may edit the event list itself (`event off <own id>`).
  void check_pc_events(uint16_t pc);
  void check_mem_write_events(uint16_t addr, uint8_t val);
  void check_vbl_events();
  // The distinct addresses armed by pc= (PC) or mem= (MEM_WRITE) events, up
  // to `max`, for the board's bus probe. Returns 0 without locking while no
  // event of that trigger exists.
  int event_addresses(EventTrigger trigger, uint16_t* out, int max) const;

  // Event management
  int add_event(const IpcEvent& ev);
  bool remove_event(int id);
  std::vector<IpcEvent> list_events() const;

 private:
  void run();
  // handle_command() for a client's line, once the start is over
  // (ipc_hold_commands()).
  std::string dispatch(const std::string& line) const;
  void execute_event_command(const std::string& cmd) const;

  std::atomic<bool> running{false};
  std::atomic<int> actual_port{0};
  std::thread server_thread;

  std::atomic<bool> breakpoint_hit{false};
  // Arming generation the latched hit fired under; see
  // z80_breakpoint_generation(). A hit from an older generation is dropped
  // rather than reported as if the currently-armed breakpoint had fired.
  std::atomic<uint64_t> breakpoint_hit_generation{0};
  // Run the latched hit stopped (cpc_resume_epoch() at the stop). Once the
  // machine has been run again the stop is over, and so is the hit: `wait bp`
  // answered OK with it on a running machine (beads-1ew8).
  std::atomic<uint64_t> breakpoint_hit_epoch{0};
  // The latched hit, if any, is of the breakpoints armed now and of the stop
  // the machine has not been run out of.
  bool latched_hit_is_current() const;
  std::atomic<uint16_t> breakpoint_pc{0};
  std::atomic<bool> breakpoint_watchpoint{false};

  // Condition variable for frame-step completion (replaces busy-wait)
  std::mutex frame_step_mutex;
  std::condition_variable frame_step_cv;
  // Taking and giving back the counter (arm_frame_step(), cancel_frame_step())
  // is done under this, so a check of the owner and the change it allows are
  // one step. Taken last: nothing else is locked while it is held.
  mutable std::mutex frame_step_owner_mutex;
  // The ticket of the step armed last; tickets start at 1.
  std::atomic<uint64_t> frame_step_ticket{0};

  // Events — guarded by mutex for add/remove, but checks use atomic flag for
  // fast path
  mutable std::mutex events_mutex;
  std::vector<IpcEvent> events;
  int next_event_id{1};
  std::atomic<bool> has_pc_events{false};
  std::atomic<bool> has_mem_events{false};
  std::atomic<bool> has_vbl_events{false};
  void update_event_flags();
};

// Free functions for calling from z80.cpp / main loop (use g_ipc_instance
// internally)
void ipc_check_pc_events(uint16_t pc);
void ipc_check_mem_write_events(uint16_t addr, uint8_t val);
void ipc_check_vbl_events();

// Publish a coherent reply trailer at board creation and each frame boundary.
// Called only by the owner of the machine.
void ipc_publish_debug_context();
// What subcycle_bridge_sync_probe() arms on the bus probe so pc= / mem= events
// fire (beads-uj1c). Each returns 0 at the cost of one atomic load while no
// such event is armed.
int ipc_event_pc_addresses(uint16_t* out, int max);
int ipc_event_mem_addresses(uint16_t* out, int max);

// Flush staged IPC input (mouse deltas/buttons) into the emulated devices.
// MUST be called once per frame on the main thread — the IPC server thread only
// accumulates; this applies. Cheap no-op when nothing is pending.
void ipc_drain_input();

// Publish whether a mouse (AMX/Symbiface) and a light gun are fitted, for the
// `input mouse`/`input gun` gates on the IPC thread. ipc_drain_input() does it
// every frame; loadConfiguration() does it too, so the gates are right before
// the first drain -- in GUI mode the Z80 thread (and a client talking to it)
// can run before the main loop's first frame (beads-i834).
void ipc_publish_device_gates(bool mouse_fitted, bool gun_fitted);
// The published state, as the gates read it.
bool ipc_mouse_gate_open();
bool ipc_gun_gate_open();

// Stages a relative mouse movement and, when `buttons` is given, the button
// mask (SDL's bits: left 1, middle 2, right 4) for ipc_drain_input() to hand
// to the AMX and Symbiface mice at the next frame. Callable from any thread:
// it is the one way a server thread moves the mouse (the text IPC's
// `input mouse`, KCPC's MOUSE). False, and nothing staged, when no mouse is
// fitted.
bool ipc_stage_mouse(int dx, int dy, std::optional<uint32_t> buttons);

// Stages, for ipc_drain_input() to apply at the next frame, the light gun's
// aim when `frame_aim` is given, in pixels of the machine's frame (the units
// of CPC.phazer_x/y, which the text IPC's `input gun move` reaches by mapping
// window pixels, or headless the screenshot's), and its trigger when `pulled`
// is given. Callable from any thread: it is how KCPC's GUN aims. False, and
// nothing staged, when no gun is enabled.
struct IpcGunAim {
  int32_t x = 0;
  int32_t y = 0;
};
bool ipc_stage_gun(std::optional<IpcGunAim> frame_aim,
                   std::optional<bool> pulled);

// Main thread: publish the host keymap in use and the directory its *.map
// files live in, for `config get|set kbd_layout(s)` to answer from without
// touching CPC.kbd_layout / CPC.resources_path off-thread. Called every time
// the InputMapper is (re)loaded; until the first call those commands answer
// `ERR 503 not-ready`.
void ipc_publish_host_keymap(const std::string& layout,
                             const std::string& resources_path);

// Main thread: publish the configuration file this session loaded, for
// `config get file`.
void ipc_publish_config_file(const std::string& path);

// How long a command waits for the start to finish before it is refused.
constexpr std::chrono::milliseconds kIpcStartPatience{10000};
// Main thread, before the text server starts: the port opens before the
// configuration is loaded and the machine built, and nothing a command reads
// may be read beside that. From here on a command waits, up to `patience`,
// for ipc_release_commands(); then it is refused with ERR 409
// machine-not-ready. `ping`, `version`, `help` and `commands` read neither
// and answer at once.
void ipc_hold_commands(std::chrono::milliseconds patience = kIpcStartPatience);
// Main thread, once the machine is built, or the --connect session started.
void ipc_release_commands();

// Main thread, before starting the text server on a local GUI launch only.
// Window requests can wait up to 3 s for the first publication.
void ipc_expect_window();

// Main thread: publish the main window's live geometry and fullscreen state
// after video setup (including fallback to headless), on each input drain
// and right after a fullscreen transition.
void ipc_publish_window_state();

// The rule every path a client names must pass (`load`, `snapshot save`, the
// binary server's media and snapshot requests): not empty, and no `..` left
// once it is normalised.
bool ipc_is_safe_path(const std::string& path);

// The configuration keys of `config get|set|apply`, in one place: the text
// IPC formats what these return, and the KCPC binary server
// (CONFIG_GET/SET/APPLY) carries the same keys and values as strings.
enum class IpcConfigStatus : uint8_t {
  Ok,
  UnknownKey,
  NotReady,  // the main thread has not published what the key reads yet
  NoWindow,  // the key needs a window and this run has none
  BadValue,  // `note` says why
  NotIdle,   // set only: the machine could not be held still for the change
};

// The host settings the keys `model`, `crtc_type`, `crtc_info`, `ram_size`,
// `silicon_disc`, `m4board`, `m4_rom_slot` and `m4_sd_path` read. They are
// plain fields a machine rebuild and `config set` rewrite, so a reader on
// another thread takes them in one copy while nothing changes them: the text
// IPC as it always has, the binary server through its machine gate. Fixed
// size and no allocation, so the copy may run on the frame runner.
struct IpcConfigMachine {
  unsigned int model = 0;
  int crtc_type = 0;
  unsigned int ram_size = 0;   // in KB, staged by `config set` until a rebuild
  unsigned int ram_built = 0;  // what the machine has; 0 with none built
  bool silicon_disc = false;
  bool m4board = false;
  int m4_rom_slot = 0;
  unsigned int stereo_width = 0;
  unsigned int channel_b = 0;
  // Cut at the size of the array; no terminator.
  std::array<char, 1024> m4_sd_path{};
  size_t m4_sd_path_len = 0;
};
IpcConfigMachine ipc_config_machine();

struct IpcConfigValue {
  std::string value;
  // A different value is staged and waits for `config apply` (model) or for
  // the main loop's next frame (kbd_layout, fullscreen).
  bool has_pending = false;
  std::string pending;
};
// `kbd_layouts` answers with one file name per line.
IpcConfigStatus ipc_config_get(const std::string& key,
                               const IpcConfigMachine& machine,
                               IpcConfigValue& out);

enum class IpcConfigEffect : uint8_t {
  Now = 0,        // applied
  NextFrame = 1,  // the main loop applies it on its next frame
  Staged = 2,     // waits for a rebuild (`config apply`)
};
// Who holds the machine still while a key that changes it is set.
enum class IpcConfigHold : uint8_t {
  Lease,   // ipc_config_set() takes a pause lease, alone, for the change
  Caller,  // the caller already holds one, alone (KCPC's CONFIG_SET)
};
// Sets `key`. On Ok `note` is what the text IPC adds to its OK ("apply
// required", "applied on next frame", or nothing); on
// BadValue it is the reason. `crtc_type` and `silicon_disc` change the
// machine, so nothing may be clocking it and no other lease holder may be
// changing or rebuilding it: with IpcConfigHold::Lease that is made sure of
// here, and NotIdle is answered when it cannot be.
IpcConfigStatus ipc_config_set(const std::string& key, const std::string& value,
                               IpcConfigEffect& effect, std::string& note,
                               IpcConfigHold hold);

enum class IpcRebuildResult : uint8_t {
  Ok,
  NotDrained,    // the main loop did not take the request in 10 s
  StillRunning,  // the rebuild started and had not finished 30 s later
  NotIdle,       // refused: the frame runner did not go idle
  Failed,        // `code` is emulator_init()'s
  ShuttingDown,  // refused: the core is quitting
};
// `config apply`: hands the rebuild to the main thread, which commits the
// staged model, and waits for it. Never rebuilds on the calling thread.
IpcRebuildResult ipc_config_apply(int& code);

// The main thread's drains (ipc_drain_input()) have ended for good, or run
// again. Once ended, `config apply` and `config save` are refused at once, so
// that the main thread can join a server thread that was waiting for one.
void ipc_main_thread_work_ended();
void ipc_main_thread_work_begins();

// Why the symbol file at `path` must not be opened: something that is no file
// (opening a pipe waits for its writer) or a file far too big to be one.
// Null when it may, a missing file included.
const char* ipc_symbol_file_refusal(const std::string& path);

// The deadline `wait vbl <n>` gets when the caller gives none: the wait's own
// nominal length (20ms per blank) plus the 5s every `wait` allows, so a long
// but legitimate count no longer times out at 5s regardless of n.
std::chrono::milliseconds ipc_wait_vbl_default_timeout(int count);
