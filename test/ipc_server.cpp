#include <gtest/gtest.h>

#ifndef _WIN32
#include <sys/stat.h>
#endif

#include <png.h>
#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <new>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "asm_source.h"
#include "autotype.h"
#include "config_profile.h"
#include "cpc_key_tables.h"
#include "devtools_ui.h"
#include "emu_frame.h"
#include "errors.h"
#include "file_size_limit.h"
#include "fileutils.h"
#include "gfx_finder.h"
#include "host_state.h"
#include "host_surface.h"
#include "hw/tape.h"
#include "imgui_state.h"
#include "imgui_ui_host.h"
#include "ipc_commands.h"
#include "ipc_mru.h"
#include "ipc_test_client.h"
#include "iui_host.h"
#include "kcpc/kcpc_host.h"
#include "keyboard.h"
#include "koncepcja.h"
#include "koncepcja_ipc_server.h"
#include "m4board.h"
#include "net_socket.h"
#include "pokes.h"
#include "serial_interface.h"
#include "session_recording.h"
#include "silicon_disc.h"
#include "slotshandler.h"
#include "startup_manifest.h"
#include "stuck_z80_thread.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"
#include "symfile.h"
#include "test_bridge_rom.h"
#include "video_host.h"
#include "z80_view.h"

extern t_z80regs z80;
extern t_CPC CPC;
extern t_GateArray GateArray;
extern t_CRTC CRTC;
extern HostSurface* back_surface;
extern byte* membank_read[4];
extern byte* membank_write[4];
extern byte* pbRAM;
extern std::atomic<size_t> g_host_ram_bytes;
extern video_plugin* vid_plugin;
extern SDL_Window* mainSDLWindow;

namespace {

constexpr size_t kBankSize = 16 * 1024;

// Debug-surface commands now return "OK [context]\n" instead of bare "OK\n".
// This helper checks that a response starts with "OK " or is exactly "OK\n".
// Bind the command's result to a variable so it is evaluated ONCE — evaluating
// the argument inline would re-run the command when the reply is a bare "OK\n"
// (the `.substr(0,3) == "OK "` branch fails, so `||` re-evaluates), which
// double-dispatches non-idempotent commands (e.g. 'input type' enqueues twice).
#define EXPECT_OK(resp)                                               \
  do {                                                                \
    const std::string ok_resp_ = (resp);                              \
    EXPECT_TRUE(ok_resp_.substr(0, 3) == "OK " || ok_resp_ == "OK\n") \
        << "Expected OK response, got: " << ok_resp_;                 \
  } while (0)

// Forward-declare the server so send_command can query its actual port
static KoncepcjaIpcServer* g_test_server = nullptr;

std::string send_command(const std::string& command) {
  // Always the test server's own port, never a literal: a koncepcja the
  // developer happens to be running would answer too, so the test would
  // misbehave instead of failing.
  if (g_test_server == nullptr) {
    ADD_FAILURE() << "send_command called with no test server running";
    return "";
  }
  return ipc_send_command(*g_test_server, command);
}

class IpcServerTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    net::startup();
    CPC.snd_enabled = 0;
    g_test_server = &server;
    server.start();
    // Wait for the listener to publish the port it actually bound, rather
    // than assuming a fixed delay is enough.  With a koncepcja instance
    // already holding 6543/6544 the server scans further up the range, so
    // the bind takes longer than it does on an idle machine.
    int port = 0;
    for (int i = 0; i < 200 && port <= 0; i++) {
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
      port = server.port();
    }
    ASSERT_GT(port, 0) << "test IPC server never bound a port";
  }

  static void TearDownTestSuite() {
    server.stop();
    g_test_server = nullptr;
    net::cleanup();
  }

  void SetUp() override {
    z80 = t_z80regs();
    z80_clear_breakpoints();
    z80_clear_watchpoints();
    g_symfile.clear();
    // imgui_state is a process-wide global; a suite that leaves the Settings
    // dialog flagged open turns ipc_mru_apply_staged() into a no-op for every
    // test after it — that is how the coverage job's suite order broke the
    // Recent-list tests. Start from the state these tests actually assume.
    imgui_state.show_options = false;
    for (int i = 0; i < 4; i++) {
      std::memset(memory[i], 0, kBankSize);
      membank_read[i] = memory[i];
      membank_write[i] = memory[i];
    }
    // The GUI build's UI host, as koncpc_main() installs it: these tests pin
    // the GUI behaviour.  A test of a UI-less run overrides it again.
    gui_override_.emplace(&gui_host_);
  }

  void TearDown() override { gui_override_.reset(); }

  static KoncepcjaIpcServer server;
  static byte memory[4][kBankSize];
  ImGuiUiHost gui_host_;
  std::optional<UiHostOverride> gui_override_;
};

KoncepcjaIpcServer IpcServerTest::server;
byte IpcServerTest::memory[4][kBankSize];

// `wait vbl <n>` without a timeout used to share every wait's 5000ms default
// and, at 20ms per blank, timed out before any n > 250 could complete.
TEST(IpcWaitVbl, DefaultTimeoutCoversTheRequestedCount) {
  using std::chrono::milliseconds;
  EXPECT_EQ(milliseconds(5000), ipc_wait_vbl_default_timeout(0));
  EXPECT_EQ(milliseconds(5000 + (250 * 20)), ipc_wait_vbl_default_timeout(250));
  EXPECT_EQ(milliseconds(5000 + (500 * 20)), ipc_wait_vbl_default_timeout(500));
  EXPECT_GT(ipc_wait_vbl_default_timeout(500), milliseconds(500 * 20))
      << "the deadline must lie past the wait's own nominal length";
  // A machine held below real time needs longer (beads-kxrj).
  subcycle_bridge_set_speed(1);
  EXPECT_EQ(milliseconds(5000 + (500 * 80)), ipc_wait_vbl_default_timeout(500));
  subcycle_bridge_set_speed(8);
  EXPECT_EQ(milliseconds(5000 + (500 * 20)), ipc_wait_vbl_default_timeout(500));
  subcycle_bridge_set_speed(4);
  EXPECT_EQ(milliseconds(5000), ipc_wait_vbl_default_timeout(-3))
      << "a nonsense count keeps the plain default";
}

std::string send_before_window_publication(const std::string& command);

// The main window over IPC: an agent can read the live geometry back
// (`config get window`), and enter or leave fullscreen (`config set
// fullscreen`) through the same deferred request the View menu posts — a
// transition tears down video and ImGui, so only the main loop applies it.
TEST_F(IpcServerTest, ConfigWindowAndFullscreenNeedAMainWindow) {
  SDL_Window* const saved = mainSDLWindow;
  mainSDLWindow = nullptr;
  // Falling back to headless releases the waiting client immediately.
  EXPECT_EQ("ERR 503 no-window\n",
            send_before_window_publication("config get fullscreen"));

  auto resp = send_command("config get window");
  EXPECT_EQ(0u, resp.find("ERR 503 no-window")) << resp;
  resp = send_command("config get fullscreen");
  EXPECT_EQ(0u, resp.find("ERR 503 no-window")) << resp;
  resp = send_command("config set fullscreen 1");
  EXPECT_EQ(0u, resp.find("ERR 503 no-window")) << resp;
  resp = send_command("config set fullscreen 2");
  EXPECT_EQ(0u, resp.find("ERR 400")) << resp;
  mainSDLWindow = saved;
}

TEST_F(IpcServerTest, ConfigWindowReportsAndFullscreenStagesForTheDrain) {
  if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
    GTEST_SKIP() << "no SDL video: " << SDL_GetError();
  }
  SDL_Window* const window =
      SDL_CreateWindow("ipc-window-test", 800, 600, SDL_WINDOW_HIDDEN);
  if (!window) {
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    GTEST_SKIP() << "no window (headless): " << SDL_GetError();
  }
  SDL_Window* const saved_window = mainSDLWindow;
  unsigned int const saved_scale = CPC.scr_scale;
  unsigned int const saved_scr_window = CPC.scr_window;
  int const saved_request = imgui_state.fullscreen_request;
  mainSDLWindow = window;
  CPC.scr_scale = 2;
  CPC.scr_window = 1;
  imgui_state.fullscreen_request = -1;

  auto resp = send_before_window_publication("config get window");
  EXPECT_EQ("OK w=800 h=600 scale=2 fullscreen=0\n", resp);
  resp = send_command("config get fullscreen");
  EXPECT_EQ("OK 0\n", resp);

  // A geometry change shows up on the next drain, not before.
  SDL_SetWindowSize(window, 1024, 768);
  SDL_SyncWindow(window);
  resp = send_command("config get window");
  EXPECT_EQ("OK w=800 h=600 scale=2 fullscreen=0\n", resp)
      << "the mirror is what the last drain published";
  ipc_drain_input();
  resp = send_command("config get window");
  EXPECT_EQ("OK w=1024 h=768 scale=2 fullscreen=0\n", resp);

  // Stage fullscreen: nothing happens until the drain, which posts the same
  // deferred request the View menu does (scr_window 0 = fullscreen).
  resp = send_before_window_publication("config set fullscreen 1");
  EXPECT_EQ("OK (applied on next frame)\n", resp);
  EXPECT_EQ(-1, imgui_state.fullscreen_request);
  resp = send_command("config get fullscreen");
  EXPECT_EQ("OK 0 pending=1\n", resp);
  ipc_drain_input();
  EXPECT_EQ(0, imgui_state.fullscreen_request)
      << "the drain must post a request for scr_window=0 (fullscreen)";
  EXPECT_EQ(0u, CPC.scr_window);
  resp = send_command("config get fullscreen");
  EXPECT_EQ(std::string::npos, resp.find("pending=")) << resp;

  imgui_state.fullscreen_request = -1;
  resp = send_command("config set fullscreen 0");
  EXPECT_EQ("OK (applied on next frame)\n", resp);
  ipc_drain_input();
  EXPECT_EQ(1, imgui_state.fullscreen_request);
  EXPECT_EQ(1u, CPC.scr_window);

  // A request the UI posted this frame goes first: the staged IPC value
  // stays pending until the next drain instead of overwriting it.
  imgui_state.fullscreen_request = 0;  // the menu asked for fullscreen
  resp = send_command("config set fullscreen 0");
  EXPECT_EQ("OK (applied on next frame)\n", resp);
  ipc_drain_input();
  EXPECT_EQ(0, imgui_state.fullscreen_request) << "the click must survive";
  resp = send_command("config get fullscreen");
  EXPECT_NE(std::string::npos, resp.find("pending=0")) << resp;
  imgui_state.fullscreen_request = -1;  // the main loop consumed the click
  ipc_drain_input();
  EXPECT_EQ(1, imgui_state.fullscreen_request) << "now the IPC request";

  // Settings open: Cancel restores old_cpc_settings and re-posts its
  // scr_window, so an applied IPC switch must be folded into the snapshot.
  imgui_state.fullscreen_request = -1;
  imgui_state.show_options = true;
  imgui_state.old_cpc_settings.scr_window = 1;
  resp = send_command("config set fullscreen 1");
  EXPECT_EQ("OK (applied on next frame)\n", resp);
  ipc_drain_input();
  EXPECT_EQ(0u, imgui_state.old_cpc_settings.scr_window)
      << "Settings > Cancel would silently leave fullscreen again";
  imgui_state.show_options = false;

  // The toggle re-publishes right after the transition, so a client never
  // reads a frame of stale state with nothing pending.
  SDL_SetWindowSize(window, 640, 480);
  SDL_SyncWindow(window);
  ipc_publish_window_state();
  resp = send_command("config get window");
  EXPECT_EQ("OK w=640 h=480 scale=2 fullscreen=0\n", resp);

  imgui_state.fullscreen_request = saved_request;
  CPC.scr_window = saved_scr_window;
  CPC.scr_scale = saved_scale;
  mainSDLWindow = saved_window;
  SDL_DestroyWindow(window);
  SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

TEST_F(IpcServerTest, ConfigFileReportsWhatWasPublished) {
  ipc_publish_config_file("");
  auto resp = send_command("config get file");
  EXPECT_EQ("ERR 503 not-ready\n", resp);
  ipc_publish_config_file("/somewhere/koncepcja.cfg");
  resp = send_command("config get file");
  EXPECT_EQ("OK /somewhere/koncepcja.cfg\n", resp);
}

// Settings ▸ Input's host-layout combo has an agent-side twin: list the
// shipped maps, stage a switch, and the main-thread drain applies it live.
TEST_F(IpcServerTest, ConfigKbdLayoutListsStagesAndAppliesOnDrain) {
  CPC.resources_path = "resources";
  InputMapper* const previous = CPC.InputMapper;
  CPC.InputMapper = new InputMapper(&CPC);
  CPC.kbd_layout = "keymap_us.map";
  CPC.keyboard = 0;

  // The IPC thread answers from what the main thread last published, never
  // from CPC.kbd_layout itself.  Nothing published yet (the server starts
  // before the config is read): not ready, not a stale or torn read.
  ipc_publish_host_keymap("", "");
  auto resp = send_command("config get kbd_layout");
  EXPECT_EQ(0u, resp.find("ERR 503 not-ready")) << resp;
  resp = send_command("config get kbd_layouts");
  EXPECT_EQ(0u, resp.find("ERR 503 not-ready")) << resp;
  resp = send_command("config set kbd_layout keymap_uk_linux.map");
  EXPECT_EQ(0u, resp.find("ERR 503 not-ready")) << resp;

  koncpc_reload_host_keymap();  // loads the map and publishes it
  resp = send_command("config get kbd_layout");
  EXPECT_EQ(0u, resp.find("OK keymap_us.map")) << resp;

  resp = send_command("config get kbd_layouts");
  EXPECT_EQ(0u, resp.find("OK\n")) << resp;  // multi-line, like `disk ls`
  EXPECT_NE(resp.find("keymap_us.map"), std::string::npos) << resp;
  EXPECT_NE(resp.find("keymap_uk_linux.map"), std::string::npos) << resp;

  resp = send_command("config set kbd_layout keymap_nonexistent.map");
  EXPECT_EQ(0u, resp.find("ERR 400")) << resp;
  EXPECT_EQ("keymap_us.map", CPC.kbd_layout);

  resp = send_command("config set kbd_layout keymap_uk_linux.map");
  EXPECT_OK(resp);
  resp = send_command("config get kbd_layout");
  EXPECT_EQ(0u, resp.find("OK keymap_us.map pending=keymap_uk_linux.map"))
      << resp;
  EXPECT_EQ("keymap_us.map", CPC.kbd_layout)
      << "the switch must wait for the main-thread drain";

  // The Settings dialog is open: its Cancel restores the snapshot taken when
  // it opened.  The switch must join that snapshot or Cancel undoes it.
  imgui_state.show_options = true;
  imgui_state.old_cpc_settings.kbd_layout = "keymap_us.map";
  ipc_drain_input();  // what the main loop does once per frame
  EXPECT_EQ("keymap_uk_linux.map", CPC.kbd_layout);
  EXPECT_EQ("keymap_uk_linux.map", imgui_state.old_cpc_settings.kbd_layout)
      << "Settings > Cancel would silently revert the applied switch";
  resp = send_command("config get kbd_layout");
  EXPECT_EQ(0u, resp.find("OK keymap_uk_linux.map")) << resp;
  EXPECT_EQ(std::string::npos, resp.find("pending=")) << resp;
  // Shift+3 is the pound sign on a UK host keyboard; the US map gives '#'.
  EXPECT_EQ(0x30 | MOD_CPC_SHIFT,
            CPC.InputMapper->CPCscancodeFromKeysym(SDLK_3, SDL_KMOD_RSHIFT));

  // Dialog closed: the snapshot is nobody's business.
  imgui_state.show_options = false;
  imgui_state.old_cpc_settings.kbd_layout = "untouched";
  resp = send_command("config set kbd_layout keymap_us.map");
  EXPECT_OK(resp);
  ipc_drain_input();
  EXPECT_EQ("keymap_us.map", CPC.kbd_layout);
  EXPECT_EQ("untouched", imgui_state.old_cpc_settings.kbd_layout);

  delete CPC.InputMapper;
  CPC.InputMapper = previous;
}

TEST_F(IpcServerTest, RegSetUpdatesRegisters) {
  auto resp = send_command("reg set A 0x42");
  EXPECT_OK(resp);
  EXPECT_EQ(z80.AF.b.h, 0x42);

  resp = send_command("reg set PC 0x1234");
  EXPECT_OK(resp);
  EXPECT_EQ(z80.PC.w.l, 0x1234);
}

// HALT is where the CPU is in an instruction, not a register: nothing carries
// an edit of it to the machine, so `reg set HALT` used to answer OK and change
// nothing (beads-gpx7). It is refused, and the view is left alone.
TEST_F(IpcServerTest, RegSetHaltIsRefused) {
  for (byte const held : {byte{0}, byte{1}}) {
    z80.HALT = held;
    for (const char* cmd : {"reg set HALT 1", "reg set halt 0"}) {
      auto resp = send_command(cmd);
      EXPECT_EQ(resp, "ERR 400 reg-read-only\n") << cmd;
      EXPECT_EQ(z80.HALT, held) << cmd;
    }
  }
  z80.HALT = 0;
}

TEST_F(IpcServerTest, RegGetReturnsValues) {
  z80.AF.b.h = 0x77;
  z80.PC.w.l = 0x3456;

  auto resp = send_command("reg get A");
  EXPECT_EQ(resp, "OK 77\n");

  resp = send_command("reg get PC");
  EXPECT_EQ(resp, "OK 3456\n");
}

TEST_F(IpcServerTest, HelpRegistryMatchesImplementedCommands) {
  auto help = send_command("help");
  EXPECT_OK(help);
  EXPECT_NE(help.find("tier [get|status]"), std::string::npos) << help;

  EXPECT_OK(send_command("help reg"));
  EXPECT_OK(send_command("help serial"));
  EXPECT_OK(send_command("help telnet"));
}

// A command `help` lists and nothing answers.
TEST_F(IpcServerTest, EveryRegisteredCommandHasAHandler) {
  auto const& registry = ipc_commands::registry();
  EXPECT_GE(registry.size(), 50U);
  for (auto const& [name, command] : registry) {
    EXPECT_EQ(name, command.name);
    EXPECT_TRUE(command.handler) << name;
    EXPECT_FALSE(command.usage.empty()) << name;
  }
  // `commands` and `help` read the same table.
  std::string names = "OK\n";
  for (auto const& [name, command] : registry) names += name + "\n";
  EXPECT_EQ(send_command("commands"), names);
}

TEST_F(IpcServerTest, RegisteredStatusCommandsHaveProtocolResponses) {
  auto const tier = send_command("tier");
  EXPECT_EQ(tier, "ERR 503 no-board\n");

  auto const telnet = send_command("telnet status");
  EXPECT_OK(telnet);
  EXPECT_NE(telnet.find("port="), std::string::npos);
  EXPECT_NE(telnet.find("client="), std::string::npos);
}

TEST_F(IpcServerTest, DevtoolsOnOffUsesRequestedState) {
  imgui_state.show_devtools = true;
  EXPECT_OK(send_command("devtools off"));
  EXPECT_FALSE(imgui_state.show_devtools);

  EXPECT_OK(send_command("devtools on"));
  EXPECT_TRUE(imgui_state.show_devtools);
}

// Bare `devtools` opens and never closes (beads-oz0): an agent that sends it
// twice must not end up with the window shut. Only F12 toggles.
TEST_F(IpcServerTest, BareDevtoolsIsAnIdempotentOpen) {
  imgui_state.show_devtools = false;
  EXPECT_OK(send_command("devtools"));
  EXPECT_TRUE(imgui_state.show_devtools);
  EXPECT_OK(send_command("devtools"));
  EXPECT_TRUE(imgui_state.show_devtools) << "a second bare devtools closed it";
  imgui_state.show_devtools = false;
}

// beads-cv2.4: the IPC server reaches DevTools only through the UI host, so a
// build without DevTools links and still answers.  This host records what the
// server tells the debugger.
class RecordingUiHost final : public IUiHost {
 public:
  void process_event(const SDL_Event& /*ev*/) override {}
  bool wants_capture_keyboard() const override { return false; }
  bool wants_capture_mouse() const override { return false; }
  bool any_keyboard_ui_active() const override { return false; }
  void toast(UiToastLevel /*level*/, const std::string& /*msg*/) override {}
  int topbar_height() const override { return 0; }

  bool has_debugger_ui() const override { return true; }
  void debugger_memory_changed() override { ++memory_changed; }
  void debugger_symbols_changed() override { ++symbols_changed; }

  std::atomic<int> memory_changed{0};
  std::atomic<int> symbols_changed{0};
};

// The disassembly cache is DevTools' own; mem write/fill used to clear it by
// calling g_devtools_ui directly, which a UI-less build cannot link.
TEST_F(IpcServerTest, MemWritesAndSymbolEditsReachTheDebuggerThroughTheHost) {
  RecordingUiHost rec;
  UiHostOverride const use(&rec);

  EXPECT_OK(send_command("mem write 0x4000 C9"));
  EXPECT_EQ(1, rec.memory_changed.load());
  EXPECT_OK(send_command("mem fill 0x4000 4 00"));
  EXPECT_EQ(2, rec.memory_changed.load());

  EXPECT_OK(send_command("sym add 0x4000 screen"));
  EXPECT_OK(send_command("sym del screen"));
  EXPECT_EQ(2, rec.symbols_changed.load());
  EXPECT_EQ(2, rec.memory_changed.load()) << "a symbol edit is not a write";
}

// No debugger UI (the null host of a UI-less build): 'devtools' says so instead
// of answering OK for windows nobody will ever see.
TEST_F(IpcServerTest, DevtoolsWithoutADebuggerUiAnswersNoUi) {
  UiHostOverride const none(nullptr);
  for (const char* cmd : {"devtools", "devtools on", "devtools off",
                          "devtools show registers", "devtools hide bogus"}) {
    EXPECT_EQ("ERR 503 no-ui\n", send_command(cmd)) << cmd;
  }
}

// The GUI host keeps the old answers: a known window opens and closes, an
// unknown one is a 404.
TEST_F(IpcServerTest, DevtoolsShowAndHideReachTheWindowThroughTheHost) {
  EXPECT_OK(send_command("devtools show registers"));
  EXPECT_TRUE(g_devtools_ui.is_window_open("registers"));
  EXPECT_OK(send_command("devtools hide registers"));
  EXPECT_FALSE(g_devtools_ui.is_window_open("registers"));
  EXPECT_EQ("ERR 404 unknown window\n",
            send_command("devtools show no_such_window"));
}

// The assembler source is host data, not the DevTools editor's: every 'asm'
// command works with no DevTools installed.
TEST_F(IpcServerTest, AsmCommandsWorkWithoutDevTools) {
  UiHostOverride const none(nullptr);

  EXPECT_EQ("OK\n", send_command("asm text ld a,1"));
  EXPECT_EQ("OK ld a,1\n", send_command("asm source"));
  EXPECT_EQ("ld a,1", g_asm_source.text());

  auto const path =
      std::filesystem::temp_directory_path() / "koncepcja-ipc-asm-test.asm";
  {
    std::ofstream f(path);
    f << "org &4000\nstart: ld a,&42\nret\n";
  }
  EXPECT_EQ("OK\n", send_command("asm load " + path.string()));
  std::error_code ec;
  std::filesystem::remove(path, ec);

  auto resp = send_command("asm errors");
  EXPECT_EQ("OK no-errors\n", resp);
  resp = send_command("asm symbols");
  EXPECT_NE(std::string::npos, resp.find("START=4000")) << resp;
  resp = send_command("asm assemble");
  EXPECT_EQ(0u, resp.find("OK bytes=3 start=4000")) << resp;
  EXPECT_EQ(0x3E, memory[1][0]);
  EXPECT_EQ(0x42, memory[1][1]);
  EXPECT_EQ(0xC9, memory[1][2]);
  g_asm_source.set("");
}

// --- The connection itself (beads-o3j0) ---
//
// What the server promises a client, pinned for its move onto net_socket:
// one connection carries any number of lines, ';' chains commands on a line,
// `disconnect` ends the connection, an idle or busy client does not keep
// another from being served, a reply of any size arrives whole, the port probe
// moves past a port somebody else holds, and stop() does not wait for an idle
// client.

// Send the request on the real socket while video setup is still in flight.
// The ping confirms the server is serving this connection.
std::string send_before_window_publication(const std::string& command) {
  IpcTestClient client(g_test_server->port());
  ipc_expect_window();
  EXPECT_TRUE(client.send("ping; " + command + "\n"));
  EXPECT_EQ("OK pong\n", client.read_lines(1, 5000));
  EXPECT_EQ("", client.read_lines(1, 100));
  ipc_publish_window_state();
  return client.read_lines(1, 2000);
}

TEST_F(IpcServerTest, WindowStartupWaitIsBounded) {
  IpcTestClient client(server.port());
  ASSERT_TRUE(client.connected());
  ipc_expect_window();
  EXPECT_TRUE(client.send("config set fullscreen 2\n"));
  EXPECT_EQ("ERR 400 fullscreen must be 0 or 1\n", client.read_lines(1, 2000));
  auto const start = std::chrono::steady_clock::now();
  EXPECT_TRUE(client.send("config get window\n"));
  EXPECT_EQ("ERR 503 no-window\n", client.read_lines(1, 5000));
  EXPECT_GE(std::chrono::steady_clock::now() - start, std::chrono::seconds(3));
  ipc_publish_window_state();
}

TEST_F(IpcServerTest, OneConnectionCarriesLinesAndChainsUntilDisconnect) {
  IpcTestClient client(server.port());
  ASSERT_TRUE(client.connected());
  // A chained line, a CRLF line and a line split across two sends.
  ASSERT_TRUE(client.send("ping; ping\r\npi"));
  ASSERT_TRUE(client.send("ng\n"));
  EXPECT_EQ("OK pong\nOK pong\nOK pong\n", client.read_lines(3, 5000));
  // `disconnect` ends the connection; what follows it is never run.
  ASSERT_TRUE(client.send("ping; disconnect; ping\nping\n"));
  bool closed = false;
  EXPECT_EQ("OK pong\n", client.read_lines(3, 5000, &closed));
  EXPECT_TRUE(closed) << "the server must close the connection on disconnect";
}

TEST_F(IpcServerTest, ATrailingCommandWithoutNewlineRunsWhenTheClientCloses) {
  // `echo -n ping | nc`: the line never ends, the client just stops sending.
  IpcTestClient client(server.port());
  ASSERT_TRUE(client.connected());
  ASSERT_TRUE(client.send("ping;ping"));
  client.finish_sending();
  bool closed = false;
  EXPECT_EQ("OK pong\nOK pong\n", client.read_lines(3, 5000, &closed));
  EXPECT_TRUE(closed);
}

TEST_F(IpcServerTest, AnIdleClientDoesNotKeepAnotherFromBeingServed) {
  IpcTestClient first(server.port());
  ASSERT_TRUE(first.connected());
  ASSERT_TRUE(first.send("ping\nversi"));
  ASSERT_EQ("OK pong\n", first.read_lines(1, 5000));
  IpcTestClient second(server.port());
  ASSERT_TRUE(second.connected());
  ASSERT_TRUE(second.send("ping\n"));
  EXPECT_EQ("OK pong\n", second.read_lines(1, 5000));
  // The first connection is still open, with its half line kept.
  ASSERT_TRUE(first.send("on\n"));
  EXPECT_EQ(0u, first.read_lines(1, 5000).rfind("OK koncepcja-", 0));
}

TEST_F(IpcServerTest, ALongQueueHoldsAnotherClientUpByOneLineOnly) {
  IpcTestClient busy(server.port());
  ASSERT_TRUE(busy.connected());
  std::string many;
  for (int i = 0; i < 100; i++) many += "wait vbl 1 20\n";
  ASSERT_TRUE(busy.send(many));
  IpcTestClient second(server.port());
  ASSERT_TRUE(second.connected());
  ASSERT_TRUE(second.send("ping\n"));
  EXPECT_EQ("OK pong\n", second.read_lines(1, 1500));
  // The server runs what a client sent even when it has gone: let it finish,
  // or the waits run into the tests that follow.
  std::string const rest = busy.read_lines(100, 60000);
  EXPECT_EQ(100, std::count(rest.begin(), rest.end(), '\n'));
}

TEST_F(IpcServerTest, AReplyLargerThanTheSocketBuffersArrivesWhole) {
  IpcTestClient client(server.port());
  ASSERT_TRUE(client.connected());
  // 2 MB of hex: more than any platform's loopback buffers hold (macOS
  // swallows a 64 KiB read's 128 KB whole). Addresses wrap at 64 KiB.
  ASSERT_TRUE(client.send("mem read 0 1048576\n"));
  // Read nothing for a while: the server's send buffer fills and the reply
  // has to be sent in pieces as the reader drains it.
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  std::string const reply = client.read_lines(1, 10000);
  ASSERT_EQ(std::string("OK ").size() + (1048576 * 2) + 1, reply.size());
  EXPECT_EQ(0u, reply.find("OK 0000"));
  EXPECT_EQ('\n', reply.back());
  ASSERT_TRUE(client.send("ping\n"));
  EXPECT_EQ("OK pong\n", client.read_lines(1, 5000))
      << "the connection must still be usable after a large reply";
}

TEST_F(IpcServerTest, AnOverlongLineIsRefusedOnceAndItsTailIsNotRun) {
  IpcTestClient client(server.port());
  ASSERT_TRUE(client.connected());
  // Past the 4 MiB line cap with no newline: refused once. What follows, up
  // to the newline, is still that line and must not run as a command ("ping"
  // here would answer OK pong).
  ASSERT_TRUE(client.send(std::string((4 * 1024 * 1024) + 16, 'x')));
  ASSERT_TRUE(client.send("ping\n"));
  EXPECT_EQ("ERR 400 line-too-long\n", client.read_lines(1, 10000));
  ASSERT_TRUE(client.send("version\n"));
  std::string const next = client.read_lines(1, 5000);
  EXPECT_EQ(0u, next.rfind("OK koncepcja-", 0))
      << "the tail of the refused line was run: " << next;
}

// A web page can make the browser send a request here, with a body the page
// chose. Nothing of it may run: not from the path, a header or the body.
TEST_F(IpcServerTest, AnHttpRequestIsRefusedAndNothingInItRuns) {
  for (std::string const opening :
       {"POST / HTTP/1.1\r\nHost: 127.0.0.1\r\nAccept: a;ping\r\n",
        "POST /;ping; HTTP/1.1\r\nHost: 127.0.0.1\r\n",
        "Origin: https://a.example\r\n", "\n\nHost: 127.0.0.1\r\n"}) {
    IpcTestClient client(server.port());
    ASSERT_TRUE(client.connected());
    ASSERT_TRUE(client.send(opening + "\r\nping\nping"));
    client.finish_sending();
    bool closed = false;
    std::string const reply = client.read_lines(50, 5000, &closed);
    EXPECT_TRUE(closed) << opening;
    EXPECT_EQ(std::string::npos, reply.find("OK pong")) << reply;
  }
}

TEST_F(IpcServerTest, AnHttpRequestLinePastTheLineCapIsRefusedToo) {
  IpcTestClient client(server.port());
  ASSERT_TRUE(client.connected());
  // The server hangs up part of the way through, so the send may fail.
  (void)client.send("GET /" + std::string((4 * 1024 * 1024) + 16, 'x'));
  (void)client.send(" HTTP/1.1\r\nping\n");
  bool closed = false;
  std::string const reply = client.read_lines(50, 10000, &closed);
  EXPECT_TRUE(closed);
  EXPECT_EQ(std::string::npos, reply.find("OK pong")) << reply;
}

TEST_F(IpcServerTest, CommandsWaitForTheStart) {
  struct Release {
    ~Release() { ipc_release_commands(); }
  } const release;
  ipc_hold_commands(std::chrono::milliseconds(200));
  EXPECT_OK(send_command("ping"));
  EXPECT_OK(send_command("version"));
  EXPECT_OK(send_command("help"));
  EXPECT_EQ("ERR 409 machine-not-ready\n", send_command("mem write 0x4000 55"));
  EXPECT_EQ(0, memory[1][0]) << "a refused command must not have run";

  ipc_hold_commands(std::chrono::seconds(30));
  std::atomic<bool> answered{false};
  std::string reply;
  std::thread client([&] {
    reply = send_command("mem write 0x4000 55");
    answered = true;
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  EXPECT_FALSE(answered.load());
  EXPECT_EQ(0, memory[1][0]);
  ipc_release_commands();
  client.join();
  EXPECT_OK(reply);
  EXPECT_EQ(0x55, memory[1][0]);
}

TEST_F(IpcServerTest, PreInitCommandsNeverCrashOnANullMachine) {
  // beads-nzhe: the IPC server binds before emulator_init() builds the
  // machine. With no machine up, machine-touching commands must fail closed
  // instead of dereferencing null pbRAM/membank_* (the 2026-12-11 SIGSEGVs).
  // The fixture plants non-null bank tables, so null them to reproduce the
  // real pre-init state, and give ram_size a value so `load .bin` walks past
  // its offset check into the null-pbRAM branch; restore both after.
  byte* saved_read[4];
  byte* saved_write[4];
  for (int i = 0; i < 4; i++) {
    saved_read[i] = membank_read[i];
    saved_write[i] = membank_write[i];
    membank_read[i] = nullptr;
    membank_write[i] = nullptr;
  }
  int const saved_ram_size = CPC.ram_size;
  CPC.ram_size = 128;
  struct Restore {
    ~Restore() {
      for (int i = 0; i < 4; i++) {
        membank_read[i] = saved_read[i];
        membank_write[i] = saved_write[i];
      }
      CPC.ram_size = saved_ram_size;
    }
    byte** saved_read;
    byte** saved_write;
    int saved_ram_size;
  } restore{&saved_read[0], &saved_write[0], saved_ram_size};
  // reset first waits up to 1 s for the boot to build the machine, then
  // refuses; gfx is refused outright:
  auto const reset_sent = std::chrono::steady_clock::now();
  std::string const reset_resp = send_command("reset");
  auto const reset_waited =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - reset_sent);
  EXPECT_TRUE(reset_resp.rfind("ERR 409 machine-not-ready", 0) == 0)
      << reset_resp;
  EXPECT_GE(reset_waited.count(), 900) << "reset must wait for the boot";
  EXPECT_LT(reset_waited.count(), 4000) << "reset must give up after ~1 s";
  std::string const gfx_resp = send_command("gfx view");
  EXPECT_TRUE(gfx_resp.rfind("ERR 409 machine-not-ready", 0) == 0) << gfx_resp;
  // An export path is checked before anything else, machine or not:
  std::string const gfx_escape = send_command("gfx view 0 1 1 0 ../x.bmp");
  EXPECT_TRUE(gfx_escape.rfind("ERR 403 path-traversal-blocked", 0) == 0)
      << gfx_escape;
  // Memory access through null bank tables reads as open bus and drops
  // writes - no crash. Assert the open-bus bytes, not just OK, and cover
  // the raw-bank path (--bank=7 clamps to ram_size, pbRAM is null here):
  std::string const mem_resp = send_command("mem read 0 8");
  EXPECT_TRUE(mem_resp.find("FFFFFFFFFFFFFFFF") != std::string::npos)
      << mem_resp;
  EXPECT_OK(send_command("mem write 0 00"));
  std::string const bank_resp = send_command("mem read 0 4 --bank=7");
  EXPECT_TRUE(bank_resp.find("FFFFFFFF") != std::string::npos) << bank_resp;
  // The --bank clamp with a NON-null pbRAM, bounded by what was allocated:
  // bank 7 (phys 0x1C000) is inside a 128K buffer and reads it; bank 8
  // (0x20000) is past it and clamps to FF. A staged `config set ram_size`
  // larger than the buffer must not widen the bound (it only changes
  // CPC.ram_size until a rebuild).
  {
    static byte fake_ram[128 * 1024];
    struct RamRestore {
      byte* ram = pbRAM;
      size_t bytes = g_host_ram_bytes.load();
      unsigned int ram_size = CPC.ram_size;
      ~RamRestore() {
        pbRAM = ram;
        g_host_ram_bytes.store(bytes);
        CPC.ram_size = ram_size;
      }
    } const ram_restore;
    g_host_ram_bytes.store(sizeof(fake_ram));
    pbRAM = fake_ram;
    std::string const in_bank = send_command("mem read 0 4 --bank=7");
    EXPECT_TRUE(in_bank.find("00000000") != std::string::npos) << in_bank;
    std::string const out_bank = send_command("mem read 0 4 --bank=8");
    EXPECT_TRUE(out_bank.find("FFFFFFFF") != std::string::npos) << out_bank;
    CPC.ram_size = 4160;  // staged, not allocated
    std::string const staged = send_command("mem read 0 4 --bank=200");
    EXPECT_TRUE(staged.find("FFFFFFFF") != std::string::npos) << staged;
  }
  // Absurd lengths are refused, not streamed (0x400000 is the cap):
  std::string const big = send_command("mem read 0 0x400001");
  EXPECT_TRUE(big.rfind("ERR 400", 0) == 0) << big;
  std::string const big_disasm = send_command("disasm 0 0x10001");
  EXPECT_TRUE(big_disasm.rfind("ERR 400", 0) == 0) << big_disasm;
  std::string const big_fill = send_command("mem fill 0 0x10001 00");
  EXPECT_TRUE(big_fill.rfind("ERR 400", 0) == 0) << big_fill;
  std::string const big_compare = send_command("mem compare 0 0 0x10001");
  EXPECT_TRUE(big_compare.rfind("ERR 400", 0) == 0) << big_compare;
  // A readable .bin is refused (no pbRAM to memcpy into) rather than crashing:
  auto const dir =
      std::filesystem::temp_directory_path() / "koncepcja-ipc-preinit";
  std::filesystem::create_directories(dir);
  auto const bin = dir / "x.bin";
  {
    FILE* f = fopen(bin.string().c_str(), "wb");
    ASSERT_NE(nullptr, f);
    ASSERT_EQ(4, fwrite("\xC3\x00\x40\x00", 1, 4, f));
    ASSERT_EQ(0, fclose(f));
  }
  std::string const load_resp = send_command("load " + bin.string());
  EXPECT_TRUE(load_resp.rfind("ERR 500 load-bin", 0) == 0) << load_resp;
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  // Machine-free commands answer as always:
  EXPECT_OK(send_command("ping"));
  EXPECT_OK(send_command("version"));
}

class IpcServerLifecycle : public testing::Test {
 protected:
  void SetUp() override { ASSERT_TRUE(net::startup()); }
  void TearDown() override { net::cleanup(); }

  static int wait_for_port(const KoncepcjaIpcServer& s) {
    for (int i = 0; i < 200 && s.port() <= 0; i++) {
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return s.port();
  }
};

TEST_F(IpcServerLifecycle, WithTheWholeRangeTakenTheSystemPicksThePort) {
  std::vector<net::Socket> held;
  for (int p = 6543; p <= 6552; p++) {
    net::Socket const s = net::listen_loopback(p, 1);
    if (s != net::kInvalidSocket) held.push_back(s);
  }
  KoncepcjaIpcServer server;
  server.start();
  int const port = wait_for_port(server);
  EXPECT_GT(port, 0) << "the server never bound a port";
  EXPECT_TRUE(port < 6543 || port > 6552) << port;
  if (port > 0) {
    IpcTestClient client(port);
    ASSERT_TRUE(client.connected());
    ASSERT_TRUE(client.send("ping\n"));
    EXPECT_EQ("OK pong\n", client.read_lines(1, 5000));
  }
  server.stop();
  for (net::Socket const s : held) net::close_socket(s);
}

TEST_F(IpcServerLifecycle, TheProbeMovesPastAPortSomebodyElseHolds) {
  // Hold the lowest free port of the server's range (6543..6552), so the
  // server has to probe past it.
  net::Socket held = net::kInvalidSocket;
  int held_port = 0;
  for (int p = 6543; p < 6552 && held == net::kInvalidSocket; p++) {
    held = net::listen_loopback(p, 1);
    if (held != net::kInvalidSocket) held_port = p;
  }
  if (held == net::kInvalidSocket) {
    GTEST_SKIP() << "6543..6551 are all taken on this machine";
  }
  KoncepcjaIpcServer server;
  server.start();
  int const port = wait_for_port(server);
  EXPECT_GT(port, 0) << "the server never bound a port";
  EXPECT_NE(held_port, port);
  // Above the range when other programs hold the rest of it.
  EXPECT_GE(port, 6543);
  if (port > 0) {
    IpcTestClient client(port);
    ASSERT_TRUE(client.connected());
    ASSERT_TRUE(client.send("ping\n"));
    EXPECT_EQ("OK pong\n", client.read_lines(1, 5000));
  }
  server.stop();
  net::close_socket(held);
}

TEST_F(IpcServerLifecycle, StopInterruptsWindowStartup) {
  KoncepcjaIpcServer server;
  ipc_expect_window();
  server.start();
  int const port = wait_for_port(server);
  ASSERT_GT(port, 0);
  IpcTestClient client(port);
  ASSERT_TRUE(client.connected());
  ASSERT_TRUE(client.send("ping; config get window\n"));
  ASSERT_EQ("OK pong\n", client.read_lines(1, 5000));
  EXPECT_EQ("", client.read_lines(1, 100));
  auto const start = std::chrono::steady_clock::now();
  server.stop();
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(2));
}

TEST_F(IpcServerLifecycle, StoppingTheServerEndsTheWaitForTheStart) {
  struct Release {
    ~Release() { ipc_release_commands(); }
  } const release;
  ipc_hold_commands(std::chrono::seconds(30));
  KoncepcjaIpcServer server;
  server.start();
  int const port = wait_for_port(server);
  ASSERT_GT(port, 0);
  IpcTestClient client(port);
  ASSERT_TRUE(client.connected());
  ASSERT_TRUE(client.send("ping; regs\n"));
  // The pong says the server has the line, so `regs` is what it does next.
  ASSERT_EQ("OK pong\n", client.read_lines(1, 5000));
  EXPECT_EQ("", client.read_lines(1, 100));
  auto const asked = std::chrono::steady_clock::now();
  server.stop();
  EXPECT_LT(std::chrono::steady_clock::now() - asked, std::chrono::seconds(5));
  EXPECT_EQ("ERR 503 shutting-down\n", client.read_lines(1, 5000));
}

TEST_F(IpcServerLifecycle, AStoppedServerHasNoPortUntilItListensAgain) {
  KoncepcjaIpcServer server;
  EXPECT_EQ(0, server.port());
  for (int round = 0; round < 2; round++) {
    server.start();
    int const port = wait_for_port(server);
    ASSERT_GT(port, 0);
    {
      IpcTestClient client(port);
      ASSERT_TRUE(client.connected()) << "a published port must be listening";
      ASSERT_TRUE(client.send("ping\n"));
      EXPECT_EQ("OK pong\n", client.read_lines(1, 5000));
    }
    server.stop();
    EXPECT_EQ(0, server.port());
  }
}

TEST_F(IpcServerLifecycle, StopDoesNotWaitOutAnIdleClient) {
  KoncepcjaIpcServer server;
  server.start();
  int const port = wait_for_port(server);
  ASSERT_GT(port, 0);
  IpcTestClient client(port);
  ASSERT_TRUE(client.connected());
  ASSERT_TRUE(client.send("ping\n"));
  ASSERT_EQ("OK pong\n", client.read_lines(1, 5000));  // being served
  // The client now says nothing. The server used to wait for its next line
  // for up to 60 s without looking at its stop flag, so quitting the
  // emulator with a debugger attached hung that long.
  auto const t0 = std::chrono::steady_clock::now();
  server.stop();
  auto const took_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - t0)
                           .count();
  EXPECT_LT(took_ms, 2000) << "stop() took " << took_ms
                           << " ms with an idle client connected";
}

// A key tap's hold is counted in frames that BEGAN with the pressed matrix
// (beads-cjej). The frame already running when the tap arms started with the
// old snapshot, so it must not count: counting it released a hold=2 tap after
// one scannable frame, or none when the release raced the publish.
TEST(IpcFrameStep, TapHoldCountsOnlyFramesPublishedAfterThePress) {
  KoncepcjaIpcServer s;
  constexpr uint64_t kPressSerial = 41;  // the serial read after the press
  s.arm_frame_step(2, kPressSerial);

  // The in-flight frame (and any stale re-tick of it) ends: not counted.
  EXPECT_FALSE(s.frame_step_tick(40));
  EXPECT_FALSE(s.frame_step_tick(kPressSerial));
  EXPECT_TRUE(s.frame_step_active.load());

  // Two frames that began with the key live finish the hold, not one.
  EXPECT_FALSE(s.frame_step_tick(kPressSerial + 1));
  EXPECT_TRUE(s.frame_step_tick(kPressSerial + 2));
}

TEST(IpcFrameStep, PlainFrameStepCountsEveryFrame) {
  KoncepcjaIpcServer s;
  // A tap leaves a high serial behind; `step frame` must not inherit it.
  s.arm_frame_step(1, 1000);
  s.notify_frame_step_done();
  s.arm_frame_step(3);
  EXPECT_FALSE(s.frame_step_tick(1));
  EXPECT_FALSE(s.frame_step_tick(2));
  EXPECT_TRUE(s.frame_step_tick(3));
}

TEST(IpcFrameStep, IdleStepNeverFires) {
  KoncepcjaIpcServer s;
  EXPECT_FALSE(s.frame_step_tick(1));
  EXPECT_FALSE(s.frame_step_tick(99));
}

// R52 in the crtc dump is the Gate Array's HSYNC line counter, the reference a
// raster effect is timed against.  It reported CRTC.reg5 instead -- a value
// the same line already prints as R5 -- so the field read plausibly while
// describing a different register.  Give the two sources distinct values so
// the wrong one cannot pass.
TEST_F(IpcServerTest, RegsCrtcReportsGateArrayR52NotCrtcReg5) {
  GateArray.sl_count = 0x2A;
  CRTC.registers[5] = 0x13;
  CRTC.reg5 = 0x13;

  auto const resp = send_command("regs crtc");
  ASSERT_NE(resp.find("R52="), std::string::npos) << resp;
  EXPECT_NE(resp.find("R52=2A"), std::string::npos)
      << "R52 must report GateArray.sl_count; got: " << resp;
  EXPECT_EQ(resp.find("R52=13"), std::string::npos)
      << "R52 is reporting CRTC register 5: " << resp;
  // R5 keeps reporting the CRTC register, so the two stay distinguishable.
  EXPECT_NE(resp.find("R5=13"), std::string::npos) << resp;
}

TEST_F(IpcServerTest, BreakpointListAddDelClear) {
  auto resp = send_command("bp clear");
  EXPECT_OK(resp);

  resp = send_command("bp add 0x1234");
  EXPECT_OK(resp);

  resp = send_command("bp add 0x4000");
  EXPECT_OK(resp);

  resp = send_command("bp list");
  EXPECT_EQ(resp, "OK count=2 1234 4000\n");

  resp = send_command("bp del 0x1234");
  EXPECT_OK(resp);

  resp = send_command("bp list");
  EXPECT_EQ(resp, "OK count=1 4000\n");

  resp = send_command("bp clear");
  EXPECT_OK(resp);

  resp = send_command("bp list");
  EXPECT_EQ(resp, "OK count=0\n");
}

TEST_F(IpcServerTest, WaitPcReturnsImmediatelyWhenMatched) {
  z80.PC.w.l = 0x2000;
  auto resp = send_command("wait pc 0x2000 50");
  EXPECT_OK(resp);
}

TEST_F(IpcServerTest, WaitMemHonorsMask) {
  z80_write_mem(0x1000, 0xA5);
  auto resp = send_command("wait mem 0x1000 0xA0 mask=0xF0 50");
  EXPECT_OK(resp);
}

// Stands in for the emulation loop the unit binary does not have: while the
// machine runs it finishes a frame every millisecond, ticking the frame step
// exactly as kon_cpc_ja.cpp does (pause, then notify).
class FakeFrameLoop {
 public:
  explicit FakeFrameLoop(KoncepcjaIpcServer& s)
      : thread_([this, &s] {
          uint64_t serial = 0;
          while (!quit_.load()) {
            if (!g_emu_paused.load()) {
              frames_.fetch_add(1);
              if (s.frame_step_tick(++serial)) {
                cpc_pause();
                s.notify_frame_step_done();
              }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
          }
        }) {}
  ~FakeFrameLoop() {
    quit_.store(true);
    thread_.join();
  }
  FakeFrameLoop(const FakeFrameLoop&) = delete;
  FakeFrameLoop& operator=(const FakeFrameLoop&) = delete;
  int frames() const { return frames_.load(); }

 private:
  std::atomic<bool> quit_{false};
  std::atomic<int> frames_{0};
  std::thread thread_;
};

// `wait vbl N` waits for N frames of emulation, then pauses. It used to sleep
// N x 20ms of wall time instead, running however many frames the host fit in
// (3-5x the count on an unpaced machine) (beads-71pg).
TEST_F(IpcServerTest, WaitVblRunsExactlyNFrames) {
  cpc_pause();
  FakeFrameLoop loop(server);
  auto resp = send_command("wait vbl 25 5000");
  EXPECT_OK(resp);
  EXPECT_TRUE(CPC.paused) << "wait vbl ends paused";
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  EXPECT_EQ(25, loop.frames()) << "wait vbl 25 must run 25 frames";
  EXPECT_FALSE(server.frame_step_active.load());
}

// No frames, no blanks: the deadline still answers ERR 408, the machine ends
// paused, and the abandoned count cannot pause a later run.
TEST_F(IpcServerTest, WaitVblWithoutFramesTimesOutPaused) {
  cpc_pause();
  auto const t0 = std::chrono::steady_clock::now();
  // Ample wall time for two blanks (the old sleep answered OK after 40ms);
  // none of it is emulated, so none of it counts.
  auto resp = send_command("wait vbl 2 400");
  EXPECT_EQ(0u, resp.rfind("ERR 408 timeout", 0)) << resp;
  EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(3));
  EXPECT_TRUE(CPC.paused);
  EXPECT_FALSE(server.frame_step_active.load());
}

// There is one frame-step counter, and a step armed by one actor (KCPC's
// STEP frames, another connection's `step frame`) owns it until it ends. A
// second starter is refused instead of replacing the count: the first step
// then ended when the second did (beads-y3tm).
TEST(IpcFrameStep, ASecondArmIsRefusedWhileAStepRuns) {
  KoncepcjaIpcServer s;
  uint64_t const first = s.arm_frame_step(5);
  ASSERT_NE(0u, first);
  EXPECT_EQ(0u, s.arm_frame_step(1)) << "the counter is taken";
  EXPECT_EQ(5, s.frame_step_remaining.load());
  EXPECT_TRUE(s.frame_step_running(first));
  s.notify_frame_step_done();
  EXPECT_FALSE(s.frame_step_running(first));
  uint64_t const second = s.arm_frame_step(1);
  EXPECT_NE(0u, second);
  EXPECT_NE(first, second);
  // Cancelling an ended step does not touch the one that runs now.
  s.cancel_frame_step(first);
  EXPECT_TRUE(s.frame_step_running(second));
  s.cancel_frame_step(second);
  EXPECT_FALSE(s.frame_step_active.load());
}

TEST_F(IpcServerTest, StepFrameAndWaitVblAreRefusedWhileAnotherStepRuns) {
  cpc_pause();
  FakeFrameLoop loop(server);
  uint64_t const owner = server.arm_frame_step(1000);  // another actor's
  ASSERT_NE(0u, owner);
  auto resp = send_command("step frame 2");
  EXPECT_EQ(0u, resp.rfind("ERR 409 frame-step-busy", 0)) << resp;
  resp = send_command("wait vbl 2 500");
  EXPECT_EQ(0u, resp.rfind("ERR 409 frame-step-busy", 0)) << resp;
  // The owner's step is untouched: same count, still armed, nothing ran.
  EXPECT_TRUE(server.frame_step_running(owner));
  EXPECT_EQ(1000, server.frame_step_remaining.load());
  EXPECT_TRUE(CPC.paused);
  EXPECT_EQ(0, loop.frames());
  server.cancel_frame_step(owner);
}

TEST_F(IpcServerTest, WaitVblRejectsANonPositiveCount) {
  EXPECT_EQ(0u, send_command("wait vbl 0").rfind("ERR 400", 0));
  EXPECT_EQ(0u, send_command("wait vbl -2 100").rfind("ERR 400", 0));
}

namespace {
// Commits an execution breakpoint's stop the way the bridge does for a probe
// hit: announced as a breakpoint at `pc`, and handed to the hit hook.
bool commit_exec_stop(uint64_t epoch, uint64_t generation, word pc) {
  CpcRunCause hit;
  hit.reason = CpcStopReason::Breakpoint;
  hit.has_pc = true;
  hit.pc = pc;
  hit.addr = pc;
  return cpc_commit_breakpoint_stop(epoch, generation, hit, pc,
                                    /*watchpoint=*/false);
}
}  // namespace

// A hit can already be latched while a temporary lease still holds the
// machine. The frame wait must not return the hit until the stop settles.
TEST_F(IpcServerTest, FrameWaitReportsOnlyAnAnnouncedBreakpoint) {
  using Wait = KoncepcjaIpcServer::FrameStepWait;
  auto poll = [&] {
    auto const ticket = server.arm_frame_step(1);
    EXPECT_NE(ticket, 0u);
    return server.wait_frame_step_until(ticket,
                                        std::chrono::steady_clock::now(), {});
  };
  cpc_run();
  CpcPauseLease lease(CpcPauseLeaseMode::PauseOnly);
  EXPECT_TRUE(commit_exec_stop(cpc_resume_epoch(), z80_breakpoint_generation(),
                               0x0038));
  EXPECT_TRUE(server.breakpoint_hit_pending());
  EXPECT_FALSE(cpc_announced_stopped());
  EXPECT_EQ(poll(), Wait::Timeout);
  lease.restore_run_state();
  EXPECT_TRUE(cpc_announced_stopped());
  EXPECT_EQ(poll(), Wait::Breakpoint);
  uint16_t pc = 0;
  bool watch = false;
  EXPECT_TRUE(server.consume_breakpoint_hit(pc, watch));
  cpc_resume();
}

TEST_F(IpcServerTest, StaleBreakpointStopCannotOvertakeResume) {
  uint16_t hit_pc = 0;
  bool watch = false;
  server.consume_breakpoint_hit(hit_pc, watch);  // discard any earlier hit

  cpc_resume();
  uint64_t const stale_epoch = cpc_resume_epoch();
  // A genuine pause->run transition is what invalidates a staged stop --
  // cpc_resume() is a no-op (does not bump the epoch) when the machine is
  // already running, so a real intervening pause is needed here to make
  // this "the user's later Run", not a redundant no-op resume.
  cpc_pause();
  cpc_resume();

  uint64_t const generation = z80_breakpoint_generation();
  EXPECT_FALSE(commit_exec_stop(stale_epoch, generation, 0x1234));
  EXPECT_FALSE(CPC.paused);
  EXPECT_FALSE(server.consume_breakpoint_hit(hit_pc, watch));

  uint64_t const current_epoch = cpc_resume_epoch();
  EXPECT_TRUE(commit_exec_stop(current_epoch, generation, 0x5678));
  EXPECT_TRUE(CPC.paused);
  EXPECT_TRUE(server.consume_breakpoint_hit(hit_pc, watch));
  EXPECT_EQ(hit_pc, 0x5678);
  EXPECT_FALSE(watch);
}

TEST_F(IpcServerTest, RedundantResumeCannotDiscardAPendingStop) {
  // The bug this guards: a resume issued while the machine is ALREADY
  // running used to still bump the epoch, so a client (or another thread)
  // sending an idempotent `run` in the narrow window between a real
  // breakpoint being classified and debug_sync committing it would
  // silently discard that hit -- the machine never actually paused, and
  // the caller who armed the breakpoint got no report at all. cpc_resume()
  // must be a true no-op when CPC.paused is already false.
  uint16_t hit_pc = 0;
  bool watch = false;
  server.consume_breakpoint_hit(hit_pc, watch);

  cpc_pause();
  uint64_t const epoch = cpc_resume();  // real transition: paused -> running
  uint64_t const generation = z80_breakpoint_generation();

  // A second, redundant `run` arrives while the machine is already running
  // (e.g. a client that isn't tracking pause state, or two racing callers).
  uint64_t const redundant_epoch = cpc_resume();
  EXPECT_EQ(redundant_epoch, epoch)
      << "a resume on an already-running machine must not advance the epoch";

  // The hit staged against the FIRST (and only real) epoch must still commit.
  EXPECT_TRUE(commit_exec_stop(epoch, generation, 0x1234));
  EXPECT_TRUE(CPC.paused);
  EXPECT_TRUE(server.consume_breakpoint_hit(hit_pc, watch));
  EXPECT_EQ(hit_pc, 0x1234);
}

TEST_F(IpcServerTest, ARunDropsTheHitOfTheStopItLeaves) {
  // beads-1ew8: a breakpoint stopped the machine and nobody collected the
  // hit; somebody then ran the machine. The latch survived the run, so the
  // next `wait bp` answered OK for a stop that was over, on a machine that
  // was running (`bp add; run; wait bp; bp del` then left it running).
  uint16_t hit_pc = 0;
  bool watch = false;
  server.consume_breakpoint_hit(hit_pc, watch);

  cpc_pause();
  uint64_t const epoch = cpc_resume();
  uint64_t const generation = z80_breakpoint_generation();
  ASSERT_TRUE(commit_exec_stop(epoch, generation, 0x0038));
  ASSERT_TRUE(CPC.paused);
  EXPECT_TRUE(server.breakpoint_hit_pending());

  cpc_resume();  // the run that leaves that stop behind
  ASSERT_FALSE(CPC.paused);
  EXPECT_FALSE(server.breakpoint_hit_pending());
  EXPECT_EQ(0u, send_command("wait bp 50").rfind("ERR 408", 0));
  EXPECT_FALSE(CPC.paused);
  EXPECT_FALSE(server.consume_breakpoint_hit(hit_pc, watch));

  // A stop under the new run is reported as before.
  ASSERT_TRUE(commit_exec_stop(cpc_resume_epoch(), generation, 0x5678));
  EXPECT_EQ("OK PC=5678 WATCH=0\n", send_command("wait bp 50"));
  cpc_resume();
}

TEST_F(IpcServerTest, WaitBpSaysWhichKindOfNonExecHitStopped) {
  // beads-llnn: an I/O breakpoint stop was answered as a watchpoint
  // (WATCH=1 WP_ADDR=<port>). Each kind of hit has its own detail.
  uint16_t hit_pc = 0;
  bool watch = false;
  server.consume_breakpoint_hit(hit_pc, watch);
  auto commit_hit = [](byte io, word addr, byte value, byte old_value) {
    z80.watchpoint_reached = 1;
    z80.watchpoint_io = io;
    z80.watchpoint_addr = addr;
    z80.watchpoint_value = value;
    z80.watchpoint_old = old_value;
    CpcRunCause hit;
    hit.reason = io ? CpcStopReason::IoBreakpoint : CpcStopReason::Watchpoint;
    hit.addr = addr;
    hit.access = io ? io : 2;
    return cpc_commit_breakpoint_stop(cpc_resume(), z80_breakpoint_generation(),
                                      hit, 0xB950, /*watchpoint=*/true);
  };

  ASSERT_TRUE(commit_hit(2, 0x7F89, 0x89, 0));
  EXPECT_EQ("OK PC=B950 WATCH=0 IO=1 PORT=7F89 DIR=OUT VAL=89\n",
            send_command("wait bp 50"));
  ASSERT_TRUE(commit_hit(1, 0xF500, 0xFF, 0));
  EXPECT_EQ("OK PC=B950 WATCH=0 IO=1 PORT=F500 DIR=IN\n",
            send_command("wait bp 50"));
  ASSERT_TRUE(commit_hit(0, 0x4000, 0x12, 0x34));
  EXPECT_EQ("OK PC=B950 WATCH=1 WP_ADDR=4000 WP_VAL=12 WP_OLD=34\n",
            send_command("wait bp 50"));
  z80.watchpoint_reached = 0;
  z80.watchpoint_io = 0;
  cpc_resume();
}

TEST_F(IpcServerTest, ALeaseRestoreKeepsAnUncollectedHit) {
  // The other side of beads-1ew8: a pause lease that borrows the stopped
  // machine (another actor's `mem read`) and puts it back is not a run, and
  // must not cost `wait bp` the hit.
  uint16_t hit_pc = 0;
  bool watch = false;
  server.consume_breakpoint_hit(hit_pc, watch);

  cpc_pause();
  uint64_t const epoch = cpc_resume();
  ASSERT_TRUE(commit_exec_stop(epoch, z80_breakpoint_generation(), 0x0038));
  {
    CpcPauseLease lease;
    lease.restore_run_state();
  }
  ASSERT_TRUE(CPC.paused);
  EXPECT_TRUE(server.breakpoint_hit_pending());
  EXPECT_TRUE(server.consume_breakpoint_hit(hit_pc, watch));
  EXPECT_EQ(hit_pc, 0x0038);
  cpc_resume();
}

TEST_F(IpcServerTest, BreakpointMutationInvalidatesClassifiedStop) {
  uint16_t hit_pc = 0;
  bool watch = false;
  server.consume_breakpoint_hit(hit_pc, watch);

  uint64_t const epoch = cpc_resume();
  uint64_t const old_generation = z80_breakpoint_generation();
  z80_add_breakpoint(0x1234);

  EXPECT_FALSE(commit_exec_stop(epoch, old_generation, 0x1234));
  EXPECT_FALSE(CPC.paused);
  EXPECT_FALSE(server.consume_breakpoint_hit(hit_pc, watch));
  z80_clear_breakpoints();
}

TEST_F(IpcServerTest, ResumeCannotInterleaveWithExecutionEpochStamp) {
  // Establish a known paused state so the background thread's cpc_resume()
  // below is a real pause->run transition and therefore does bump the
  // epoch -- cpc_resume() is a no-op on an already-running machine.
  cpc_pause();
  std::atomic<bool> resume_started{false};
  std::atomic<bool> resume_finished{false};
  std::thread resume_thread;
  uint64_t stamped_epoch = 0;
  uint64_t stamped_generation = 0;

  {
    CpcStopCoordinationGuard const coordination;
    stamped_epoch = coordination.resume_epoch();
    stamped_generation = coordination.breakpoint_generation();
    resume_thread = std::thread([&]() {
      resume_started.store(true, std::memory_order_release);
      cpc_resume();
      resume_finished.store(true, std::memory_order_release);
    });
    while (!resume_started.load(std::memory_order_acquire))
      std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    EXPECT_FALSE(resume_finished.load(std::memory_order_acquire));
  }

  resume_thread.join();
  EXPECT_TRUE(resume_finished.load(std::memory_order_acquire));
  EXPECT_FALSE(commit_exec_stop(stamped_epoch, stamped_generation, 0x1234));
}

TEST_F(IpcServerTest, BreakpointMutationCannotRaceStopCommit) {
  z80_clear_breakpoints();
  std::atomic<bool> mutation_started{false};
  std::atomic<bool> mutation_finished{false};
  std::thread mutation_thread;
  uint64_t const old_generation = z80_breakpoint_generation();

  {
    CpcStopCoordinationGuard const coordination;
    mutation_thread = std::thread([&]() {
      mutation_started.store(true, std::memory_order_release);
      z80_add_breakpoint(0x1234);
      mutation_finished.store(true, std::memory_order_release);
    });
    while (!mutation_started.load(std::memory_order_acquire))
      std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    EXPECT_FALSE(mutation_finished.load(std::memory_order_acquire));
    EXPECT_EQ(coordination.breakpoint_generation(), old_generation);
  }

  mutation_thread.join();
  EXPECT_TRUE(mutation_finished.load(std::memory_order_acquire));
  EXPECT_GT(z80_breakpoint_generation(), old_generation);
  z80_clear_breakpoints();
}

TEST_F(IpcServerTest, PauseLeaseBlocksConcurrentResume) {
  // Destructive callers hold CpcPauseLease across their critical section.
  // A concurrent IPC/UI Run must not clear pause or bump the resume epoch
  // while that lease is alive — otherwise going idle waits can hang and
  // teardown can race a restarted Z80 thread.
  cpc_resume();
  uint64_t const epoch_before = cpc_resume_epoch();

  std::atomic<bool> resume_started{false};
  std::atomic<bool> resume_finished{false};
  std::thread resume_thread;
  {
    CpcPauseLease lease;
    EXPECT_TRUE(CPC.paused);
    EXPECT_FALSE(lease.was_paused());

    resume_thread = std::thread([&]() {
      resume_started.store(true, std::memory_order_release);
      uint64_t const epoch = cpc_resume();
      EXPECT_EQ(epoch, epoch_before);
      resume_finished.store(true, std::memory_order_release);
    });
    while (!resume_started.load(std::memory_order_acquire))
      std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    // Resume returns promptly (deferred no-op) but must not unpause.
    EXPECT_TRUE(resume_finished.load(std::memory_order_acquire));
    EXPECT_TRUE(CPC.paused);
    EXPECT_EQ(cpc_resume_epoch(), epoch_before);
  }

  resume_thread.join();
  EXPECT_TRUE(CPC.paused);
  EXPECT_EQ(cpc_resume_epoch(), epoch_before);

  uint64_t const epoch_after = cpc_resume();
  EXPECT_FALSE(CPC.paused);
  EXPECT_EQ(epoch_after, epoch_before + 1);
}

TEST_F(IpcServerTest, PauseLeaseProtectsQuiescenceWaitFromConcurrentResume) {
  // Simulate a non-idle Z80 thread while a lease waits. Concurrent
  // Resume must not clear pause — otherwise the wait would never observe
  // the paused branch and could spin forever.
  cpc_resume();
  g_z80_idle.store(false, std::memory_order_release);

  std::atomic<bool> lease_held{false};
  std::atomic<bool> allow_wait{false};
  std::atomic<bool> waiter_done{false};
  std::thread waiter([&]() {
    CpcPauseLease lease(CpcPauseLeaseMode::PauseOnly);
    lease_held.store(true, std::memory_order_release);
    while (!allow_wait.load(std::memory_order_acquire))
      std::this_thread::yield();
    lease.wait();
    waiter_done.store(true, std::memory_order_release);
  });

  while (!lease_held.load(std::memory_order_acquire)) std::this_thread::yield();
  EXPECT_TRUE(CPC.paused);

  uint64_t const epoch = cpc_resume_epoch();
  EXPECT_EQ(cpc_resume(), epoch);  // deferred while lease is held
  EXPECT_TRUE(CPC.paused);

  allow_wait.store(true, std::memory_order_release);
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  EXPECT_FALSE(waiter_done.load(std::memory_order_acquire));

  g_z80_idle.store(true, std::memory_order_release);
  waiter.join();
  EXPECT_TRUE(waiter_done.load(std::memory_order_acquire));
  EXPECT_TRUE(CPC.paused);
  EXPECT_EQ(cpc_resume_epoch(), epoch);
}

TEST_F(IpcServerTest, NestedPauseLeasesKeepResumeDeferred) {
  cpc_resume();
  uint64_t const epoch = cpc_resume_epoch();
  {
    CpcPauseLease outer;
    {
      CpcPauseLease inner;
      // The run state from before the outer lease, not "paused" because the
      // outer lease paused it (beads-3o1.1; test/pause_lease_chain_test.cpp).
      EXPECT_FALSE(inner.was_paused());
      EXPECT_EQ(cpc_resume(), epoch);
      EXPECT_TRUE(CPC.paused);
    }
    // Outer lease still held — Resume remains deferred.
    EXPECT_EQ(cpc_resume(), epoch);
    EXPECT_TRUE(CPC.paused);
  }
  EXPECT_EQ(cpc_resume(), epoch + 1);
  EXPECT_FALSE(CPC.paused);
}

TEST_F(IpcServerTest, ResumeAppliedReportsLeaseDeferral) {
  cpc_resume();
  {
    CpcPauseLease lease;
    EXPECT_FALSE(cpc_resume_applied());
    EXPECT_TRUE(CPC.paused);
    lease.restore_run_state();
  }
  EXPECT_FALSE(CPC.paused);
  EXPECT_TRUE(cpc_resume_applied());
}

// beads-csl7.5: the quiescence wait is bounded. A Z80 thread that never
// leaves its frame (g_z80_idle stuck false) used to hang the lease holder --
// the IPC thread or the UI -- forever. Now the wait gives up, the lease reports
// not-idle, and the holder must leave the machine alone.
//
// The production bound is kCpcIdleTimeoutMs (5 s); these tests lower it so
// they prove the cap without waiting it out, and put everything back after.
namespace {
using koncpc_test::StuckZ80Thread;

long long ms_since(std::chrono::steady_clock::time_point t) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now() - t)
      .count();
}
}  // namespace

TEST_F(IpcServerTest, PauseLeaseWaitGivesUpOnAStuckZ80Thread) {
  cpc_resume();
  {
    StuckZ80Thread const stuck(100);
    auto const started = std::chrono::steady_clock::now();
    CpcPauseLease lease;
    EXPECT_LT(ms_since(started), 1000);
    EXPECT_TRUE(lease.active());
    EXPECT_FALSE(lease.idle());
    EXPECT_FALSE(lease.wait()) << "still stuck";
    EXPECT_TRUE(CPC.paused) << "the lease must still hold the pause";
    lease.restore_run_state();
    EXPECT_FALSE(CPC.paused) << "the caller's run state was not restored";
  }
  CpcPauseLease lease;
  EXPECT_TRUE(lease.idle());
  lease.restore_run_state();
}

// After one timeout the next holder must not pay the full bound again (a
// frozen UI on every click); once the thread is seen idle, the full bound is
// back for the next stall.
TEST_F(IpcServerTest, PauseLeaseFailsFastWhileTheZ80ThreadIsKnownStuck) {
  cpc_resume();
  StuckZ80Thread const stuck(600);

  auto t = std::chrono::steady_clock::now();
  {
    CpcPauseLease const first;
  }
  EXPECT_GE(ms_since(t), 550) << "the first stall waits the full bound";

  t = std::chrono::steady_clock::now();
  {
    CpcPauseLease const second;
  }
  EXPECT_LT(ms_since(t), 450)
      << "a known-stuck thread still cost the full bound";

  g_z80_idle.store(true, std::memory_order_release);
  {
    CpcPauseLease const recovered;
    EXPECT_TRUE(recovered.idle());
  }
  g_z80_idle.store(false, std::memory_order_release);
  t = std::chrono::steady_clock::now();
  {
    CpcPauseLease const third;
  }
  EXPECT_GE(ms_since(t), 550) << "recovery did not re-arm the full bound";
  // Hand the next test an idle runner, not the simulated stuck one: this
  // suite has no per-test TearDown, and --gtest_shuffle can run anything next.
  g_z80_idle.store(true, std::memory_order_release);
  cpc_resume();
}

// Every IPC command that takes a pause lease answers the same way when the
// thread is stuck: ERR 409 z80-not-idle (the code `step` always used), no
// change, and the machine handed back running.
TEST_F(IpcServerTest, LeaseTakingCommandsFailClosedOnAStuckZ80Thread) {
  // A missing board makes reset wait up to a second for a rebuild before
  // it even asks for a lease. Only the frame runner should be stuck here.
  TestBridgeRom const rom({0xF3, 0x18, 0xFE});  // DI : JR $
  ASSERT_TRUE(rom.started());
  std::filesystem::path const bin = "test/.ipc_stuck_z80.bin";
  {
    std::ofstream(bin, std::ios::binary) << std::string(16, '\x5A');
  }
  std::filesystem::path const sna = "test/.ipc_stuck_z80.sna";
  std::filesystem::remove(sna);

  const char* const commands[] = {
      "reset",
      "snapshot save test/.ipc_stuck_z80.sna",
      "snapshot load test/.ipc_stuck_z80.sna",
      "load test/.ipc_stuck_z80.sna",
      "load test/.ipc_stuck_z80.bin",
      "disk format A data",
      "disk status A",
      "disk save A test/.ipc_stuck_z80.dsk dsk",
      "disk eject A",
      "disk ls A",
      "profile load no-such-profile",
      "step",
      "cart status",
      "rom list",
      "rom info 7",
      "rom unload 7",
  };
  size_t const saved_host_ram = g_host_ram_bytes.load();
  // So `load x.bin` gets as far as the lease.
  g_host_ram_bytes.store(128 * size_t{1024});
  z80_write_mem(0x6000, 0x00);
  for (const char* cmd : commands) {
    SCOPED_TRACE(cmd);
    cpc_resume();
    StuckZ80Thread const stuck(50);
    auto const started = std::chrono::steady_clock::now();
    std::string const resp = send_command(cmd);
    EXPECT_EQ(0u, resp.rfind("ERR 409 z80-not-idle", 0)) << resp;
    EXPECT_LT(ms_since(started), 1500);
    EXPECT_FALSE(CPC.paused) << "the machine was left paused";
  }
  EXPECT_FALSE(std::filesystem::exists(sna)) << "snapshot written anyway";
  EXPECT_EQ(0x00, z80_read_mem(0x6000)) << ".bin copied under a stuck frame";
  g_host_ram_bytes.store(saved_host_ram);
  std::filesystem::remove(bin);
  std::filesystem::remove("test/.ipc_stuck_z80.dsk");
}

// A session starts from a snapshot of the machine, and the frame runner feeds
// it after every frame: each of the three commands needs the machine held.
TEST_F(IpcServerTest, SessionCommandsFailClosedOnAStuckZ80Thread) {
  std::filesystem::path const dir =
      std::filesystem::temp_directory_path() /
      ("koncepcja-ipc-session-" + std::to_string(startup_manifest_self_pid()));
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  std::string const ksr = (dir / "run.ksr").string();
  // The user's own file beside the recording: neither command touches it.
  std::string const sna = ksr + ".sna";
  std::ofstream(sna) << "mine";
  TestBridgeRom const rom({0xF3, 0x18, 0xFE});  // DI : JR $
  ASSERT_TRUE(rom.started());
  ASSERT_EQ(SessionState::IDLE, g_session.state());
  auto const refused_while_stuck = [](const std::string& cmd) {
    SCOPED_TRACE(cmd);
    StuckZ80Thread const stuck(50);
    std::string const resp = send_command(cmd);
    EXPECT_EQ(0u, resp.rfind("ERR 409 z80-not-idle", 0)) << resp;
    EXPECT_FALSE(CPC.paused) << "the machine was left paused";
  };
  cpc_resume();

  refused_while_stuck("session record " + ksr);
  EXPECT_FALSE(std::filesystem::exists(ksr)) << "saved beside a running frame";
  EXPECT_EQ(SessionState::IDLE, g_session.state());

  EXPECT_EQ("OK recording to " + ksr + "\n",
            send_command("session record " + ksr));
  EXPECT_EQ("ERR 400 session-already-active\n",
            send_command("session record " + ksr));
  g_session.record_frame_sync();
  refused_while_stuck("session stop");
  EXPECT_EQ(SessionState::RECORDING, g_session.state());
  EXPECT_EQ("OK stopped recording (frames=1 events=1)\n",
            send_command("session stop"));
  EXPECT_EQ("ERR 400 no-active-session\n", send_command("session stop"));

  refused_while_stuck("session play " + ksr);
  EXPECT_EQ(SessionState::IDLE, g_session.state());
  EXPECT_EQ("OK playing from " + ksr + " frames=1\n",
            send_command("session play " + ksr));
  EXPECT_EQ("OK stopped playback\n", send_command("session stop"));

  std::string const missing = (dir / "none" / "run.ksr").string();
  EXPECT_EQ("ERR 500 record-start-failed\n",
            send_command("session record " + missing));
  EXPECT_EQ("ERR 500 playback-start-failed\n",
            send_command("session play " + missing));
  EXPECT_EQ("ERR 403 path-traversal-blocked\n",
            send_command("session record ../run.ksr"));
  EXPECT_EQ("ERR 403 path-traversal-blocked\n",
            send_command("session play ../run.ksr"));
  EXPECT_FALSE(CPC.paused);
  std::string kept;
  std::ifstream(sna) >> kept;
  EXPECT_EQ("mine", kept);

  if (ScopedFileSizeLimit::supported()) {
    ASSERT_EQ("OK recording to " + ksr + "\n",
              send_command("session record " + ksr));
    std::string resp;
    {
      ScopedFileSizeLimit const limit(1024);  // the disc is full from here on
      ASSERT_TRUE(limit.active());
      g_session.record_frame_sync();
      resp = send_command("session stop");
    }
    EXPECT_EQ(0u, resp.rfind("ERR 500 write-failed ", 0)) << resp;
    EXPECT_EQ(SessionState::IDLE, g_session.state());
  }
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

// gfx looks at and paints the RAM the CPU has banked in, as `mem read
// --view=ram` and `mem write` do: with RAM configuration 4 that is another
// page at &4000 than the base one.
TEST_F(IpcServerTest, GfxShowsAndPaintsTheRamTheCpuHasBankedIn) {
  // LD BC,&7FC4 : OUT (C),C : DI : JR $
  TestBridgeRom const rom({0x01, 0xC4, 0x7F, 0xED, 0x49, 0xF3, 0x18, 0xFE});
  ASSERT_TRUE(rom.started());
  for (int i = 0; i < 3; i++)
    ASSERT_EQ(EmuFrameResult::kFrameComplete, emu_run_frame());
  EXPECT_OK(send_command("mem write 0x4000 8000"));
  EXPECT_EQ(0u, send_command("gfx paint 0x4000 2 1 0 1 0 15").rfind("OK", 0));
  EXPECT_EQ("OK D500\n", send_command("mem read 0x4000 2 --view=ram"));
  EXPECT_EQ("OK D500\n", send_command("mem read 0x4000 2 --bank=4"));
  EXPECT_EQ("OK 0000\n", send_command("mem read 0x4000 2 --bank=1"));
  EXPECT_EQ("OK 4x1 mode=0\n", send_command("gfx view 0x4000 2 1 0"));

  std::string const bmp =
      (std::filesystem::temp_directory_path() /
       ("koncepcja-gfx-" + std::to_string(startup_manifest_self_pid()) +
        ".bmp"))
          .string();
  unsigned int const saved_intensity = CPC.scr_intensity;
  CPC.scr_intensity = 10;
  GateArray.ink_values[0] = 20;   // black
  GateArray.ink_values[1] = 12;   // bright red
  GateArray.ink_values[15] = 11;  // white
  EXPECT_OK(send_command("gfx view 0x4000 2 1 0 " + bmp));
  std::string file;
  ASSERT_TRUE(file_read_all(bmp, file));
  std::filesystem::remove(bmp);
  ASSERT_EQ(54u + 16u, file.size());
  uint32_t palette[16];
  gfx_get_palette_rgba(gfx_read_plus_palette(), palette, 16);
  CPC.scr_intensity = saved_intensity;
  auto const pixel = [&file](int x) { return file.substr(54 + (x * 4), 3); };
  auto const ink = [&palette](int pen) {
    uint32_t const c = palette[pen];
    return std::string{static_cast<char>(c >> 16), static_cast<char>(c >> 8),
                       static_cast<char>(c)};
  };
  EXPECT_NE(ink(0), ink(1));
  EXPECT_EQ(ink(1), pixel(0));
  EXPECT_EQ(ink(15), pixel(1));
  EXPECT_EQ(ink(0), pixel(2));

  EXPECT_EQ("ERR 400 paint failed (out of bounds?)\n",
            send_command("gfx paint 0x4000 2 1 0 4 0 15"));
  EXPECT_EQ("ERR 400 width must be 1-256 bytes\n",
            send_command("gfx paint 0x4000 100000 1 0 0 0 15"));

  // The palette is the machine's too: not read beside a running frame.
  EXPECT_EQ(0u, send_command("gfx palette").rfind("OK", 0));
  cpc_resume();
  StuckZ80Thread const stuck(50);
  EXPECT_EQ(0u, send_command("gfx palette").rfind("ERR 409 z80-not-idle", 0));
  EXPECT_FALSE(CPC.paused) << "the machine was left paused";
}

// A staged RAM size waits for a rebuild; until then replies show the RAM the
// machine has.
TEST_F(IpcServerTest, AStagedRamSizeIsNotReportedAsTheMachines) {
  unsigned int const saved_ram_size = CPC.ram_size;
  size_t const saved_host_ram = g_host_ram_bytes.load();
  g_host_ram_bytes.store(128 * size_t{1024});
  // No frame runner in this fixture. Publish the installed RAM as a real
  // machine does on startup, regardless of earlier tests or pause state.
  ipc_publish_debug_context();
  EXPECT_EQ("OK (apply required)\n", send_command("config set ram_size 4160"));
  std::string const resp = send_command("mem write 0x4000 00");
  EXPECT_NE(std::string::npos, resp.find("/128K|")) << resp;
  g_host_ram_bytes.store(saved_host_ram);
  CPC.ram_size = saved_ram_size;
  ipc_publish_debug_context();
}

// The configuration keys that change the machine (the CRTC type, the Silicon
// Disc's banking) take a pause lease too, and fail closed like the commands
// above; the others touch no machine and are answered as before
// (beads-7h32).
TEST_F(IpcServerTest, ConfigSetOfAMachineKeyFailsClosedOnAStuckZ80Thread) {
  unsigned char const saved_crtc = CRTC.crtc_type;
  bool const saved_sdisc = g_silicon_disc.enabled;
  CRTC.crtc_type = 0;
  g_silicon_disc.enabled = false;
  for (const char* cmd :
       {"config set crtc_type 1", "config set silicon_disc 1"}) {
    SCOPED_TRACE(cmd);
    cpc_resume();
    StuckZ80Thread const stuck(50);
    std::string const resp = send_command(cmd);
    EXPECT_EQ(0u, resp.rfind("ERR 409 z80-not-idle", 0)) << resp;
    EXPECT_FALSE(CPC.paused) << "the machine was left paused";
  }
  EXPECT_EQ(0, CRTC.crtc_type) << "CRTC type changed under a stuck frame";
  EXPECT_FALSE(g_silicon_disc.enabled) << "banking changed under a stuck frame";
  {
    cpc_resume();
    StuckZ80Thread const stuck(50);
    EXPECT_EQ("OK (apply required)\n", send_command("config set m4board 0"));
  }
  CRTC.crtc_type = saved_crtc;
  g_silicon_disc.enabled = saved_sdisc;
}

// Nor beside another lease holder, who may be rebuilding the machine.
TEST_F(IpcServerTest, ConfigSetOfAMachineKeyWaitsToBeTheOnlyLeaseHolder) {
  unsigned char const saved_crtc = CRTC.crtc_type;
  CRTC.crtc_type = 0;
  cpc_resume();
  {
    CpcPauseLease other;
    ASSERT_TRUE(other.idle());
    std::string const resp = send_command("config set crtc_type 2");
    EXPECT_EQ(0u, resp.rfind("ERR 409 z80-not-idle", 0)) << resp;
    EXPECT_EQ(0, CRTC.crtc_type) << "CRTC type changed beside another holder";
    other.restore_run_state();
  }
  EXPECT_FALSE(CPC.paused);
  EXPECT_EQ("OK\n", send_command("config set crtc_type 2"));
  EXPECT_EQ(2, CRTC.crtc_type);
  EXPECT_FALSE(CPC.paused) << "the lease was not given back";
  CRTC.crtc_type = saved_crtc;
}

// A rebuild refused for the same reason tears nothing down and says why, so
// callers (Options, config apply) can tell it from a ROM failure.
TEST_F(IpcServerTest, RebuildRefusesOnAStuckZ80Thread) {
  cpc_resume();
  StuckZ80Thread const stuck(100);
  EXPECT_EQ(ERR_Z80_NOT_IDLE, koncpc_rebuild_machine());
  EXPECT_FALSE(CPC.paused);
}

// The helper itself must not leak a paused machine into the next test: its
// clear-lease used to release() (which never resumes) instead of restoring
// the run state, so every test after one of these inherited CPC.paused=true
// under --gtest_shuffle.
TEST_F(IpcServerTest, TheStuckThreadHelperHandsTheMachineBackRunning) {
  cpc_resume();
  ASSERT_FALSE(CPC.paused);
  {
    StuckZ80Thread const stuck(50);
    CpcPauseLease lease;
    EXPECT_FALSE(lease.idle());
    lease.restore_run_state();
  }
  EXPECT_FALSE(CPC.paused) << "the helper left the machine paused";
}

TEST_F(IpcServerTest, LoadBinReportsAnUnreadableFile) {
  std::string const resp = send_command("load test/.no_such_file.bin");
  EXPECT_EQ("ERR 500 load-bin\n", resp);
}

TEST_F(IpcServerTest, RunReportsPauseLeaseHeld) {
  cpc_resume();
  CpcPauseLease lease;
  auto const resp = send_command("run");
  EXPECT_EQ(resp, "ERR 409 pause-lease-held\n");
  EXPECT_TRUE(CPC.paused);
  lease.restore_run_state();
  EXPECT_FALSE(CPC.paused);
  EXPECT_OK(send_command("run"));
}

// --- Lease holders that used to release and resume by hand (beads-mk1w) ---
//
// Every command below takes a CpcPauseLease. Each used to end with
// `lease.release(); if (!was_paused) cpc_resume();`, or simply let the lease
// go out of scope, which is only right while nobody else acts on the machine.
// These tests add the second actor: a frame that ends in a real stop while
// the command's lease waits it out, or another holder's lease overlapping it.

namespace {
// What the frame runner looks like to a lease when the frame it has to wait
// out ends in a real stop: a breakpoint, or the last frame of a frame step.
// Busy until a lease pauses the machine, then it stops the machine the way
// the runner does (cpc_pause(), as emu_handle_stop() and the frame-step
// epilogue do) and goes idle.
class FrameThatEndsInAStop {
 public:
  FrameThatEndsInAStop() {
    g_z80_idle.store(false, std::memory_order_seq_cst);
    thread_ = std::thread([] {
      while (!g_emu_paused.load(std::memory_order_seq_cst))
        std::this_thread::yield();
      cpc_pause();
      g_z80_idle.store(true, std::memory_order_seq_cst);
    });
  }
  ~FrameThatEndsInAStop() {
    thread_.join();
    g_z80_idle.store(true, std::memory_order_seq_cst);
  }
  FrameThatEndsInAStop(const FrameThatEndsInAStop&) = delete;
  FrameThatEndsInAStop& operator=(const FrameThatEndsInAStop&) = delete;

 private:
  std::thread thread_;
};
}  // namespace

// Class 1, "put back what you found": reg set, snapshot, load, the disk
// commands, the DevTools pokes. A breakpoint that fires in the frame the
// command waited out stopped the machine for real; the command resumed over
// it and the stop was lost.
TEST_F(IpcServerTest, ARestoringCommandDoesNotResumeOverAStopItWaitedOut) {
  cpc_resume();
  ASSERT_FALSE(CPC.paused);
  {
    FrameThatEndsInAStop const frame;
    EXPECT_OK(send_command("reg set A 0x42"));
  }
  EXPECT_TRUE(cpc_stopped())
      << "reg set resumed over the stop that ended the frame it waited for";
  cpc_resume();
}

// The same class, single actor: nothing changes for it.
TEST_F(IpcServerTest, ARestoringCommandLeavesTheRunStateItFound) {
  cpc_resume();
  EXPECT_OK(send_command("reg set A 0x42"));
  EXPECT_FALSE(CPC.paused) << "running before, running after";
  cpc_pause();
  EXPECT_OK(send_command("reg set A 0x43"));
  EXPECT_TRUE(cpc_stopped()) << "stopped before, stopped after";
  cpc_resume();
}

// Class 1 again, the other half of the bug: between release() and
// cpc_resume() the machine was paused with no lease held, which is what a
// real stop looks like. Anything asking cpc_stopped() at that instant (a
// frame step waiting for its frames) took it for one. A running machine must
// never be seen stopped while commands merely borrow it.
TEST_F(IpcServerTest, ARestoringCommandNeverLooksLikeAStop) {
  cpc_resume();
  std::atomic<bool> quit{false};
  std::atomic<int> seen_stopped{0};
  std::thread observer([&] {
    while (!quit.load(std::memory_order_relaxed)) {
      if (cpc_stopped()) seen_stopped.fetch_add(1, std::memory_order_relaxed);
    }
  });
  for (int i = 0; i < 300; ++i) EXPECT_OK(send_command("reg set A 0x42"));
  quit.store(true);
  observer.join();
  EXPECT_EQ(0, seen_stopped.load())
      << "a running machine looked stopped between a command's release and "
         "its resume";
  EXPECT_FALSE(CPC.paused);
}

// Class 2, "leave it stopped": the step commands. A step is a stop somebody
// asked for, so another holder that found the machine running must not run
// it again when it lets go.
TEST_F(IpcServerTest, AStepStaysStoppedWhenAnotherHolderLetsGo) {
  cpc_resume();
  ASSERT_FALSE(CPC.paused);
  // A holder that has paused the machine without taking it (a window
  // screenshot waiting for the render). One that had taken it would keep the
  // step out until it let go (beads-nhfy).
  CpcPauseLease other(CpcPauseLeaseMode::PauseOnly);
  EXPECT_OK(send_command("step"));
  other.restore_run_state();
  EXPECT_TRUE(cpc_stopped())
      << "the other holder resumed a machine the debugger had just stepped";
  cpc_resume();
}

// Class 3, "run it": step frame (and reset without --no-resume) promise a
// running machine. cpc_resume() does nothing while another lease is held, so
// with one overlapping the step never ran: the other holder put back
// "paused", the wait took that for a stop and answered OK after 0 frames.
TEST_F(IpcServerTest, AFrameStepRunsItsFramesAcrossAnotherHoldersLease) {
  cpc_pause();
  FakeFrameLoop loop(server);
  std::atomic<bool> held{false};
  std::thread other([&] {
    CpcPauseLease lease;
    held.store(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    lease.restore_run_state();
  });
  while (!held.load()) std::this_thread::yield();
  EXPECT_OK(send_command("step frame 5"));
  other.join();
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  EXPECT_EQ(5, loop.frames()) << "step frame 5 must run 5 frames";
  EXPECT_TRUE(cpc_stopped()) << "and end stopped";
  cpc_resume();
}

// `screenshot window` holds the machine while the main loop renders a frame.
// It used to pause and resume by hand (`if (!was_paused) cpc_resume();`):
// announced to everybody as a stop and a resume, and the resume was dropped
// when another actor's lease overlapped it (beads-jlbg).
namespace {
std::atomic<int> g_screenshot_run_events{0};
void count_run_event(const CpcRunEvent&) { ++g_screenshot_run_events; }

// Plays the render thread: serves the first request that comes, with no
// window surface to save from.
class WindowRequestServer {
 public:
  WindowRequestServer()
      : thread_([this] {
          std::uint64_t const before = video_window_screenshots_taken();
          while (!stop_ && video_window_screenshots_taken() == before) {
            video_serve_window_screenshot();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
          }
        }) {}
  ~WindowRequestServer() {
    stop_ = true;
    thread_.join();
  }

 private:
  std::atomic<bool> stop_{false};
  std::thread thread_;  // last: it reads the flag above
};
}  // namespace

TEST_F(IpcServerTest, AWindowScreenshotIsNotAnnouncedAsAStop) {
  cpc_resume();
  ASSERT_FALSE(cpc_announced_stopped());
  g_screenshot_run_events = 0;
  cpc_set_run_state_observer(&count_run_event);
  {
    // Nothing was written, and the reply says so rather than OK.
    WindowRequestServer const render_thread;
    EXPECT_EQ("ERR 500 write-failed\n",
              send_command("screenshot window x.png"));
  }
  cpc_set_run_state_observer(nullptr);
  EXPECT_EQ(0, g_screenshot_run_events.load())
      << "borrowing the machine for a frame is not a stop";
  EXPECT_FALSE(CPC.paused);
}

TEST_F(IpcServerTest, AWindowScreenshotResumesUnderAnothersLease) {
  cpc_resume();
  ASSERT_FALSE(CPC.paused);
  // The second actor: takes a lease as soon as the screenshot has the machine
  // paused, and is still holding it when the screenshot lets go.
  std::atomic<bool> give_up{false};
  std::thread other([&give_up] {
    while (!g_emu_paused.load(std::memory_order_seq_cst)) {
      if (give_up.load()) return;
      std::this_thread::yield();
    }
    CpcPauseLease lease;
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    lease.restore_run_state();
  });
  {
    WindowRequestServer const render_thread;
    send_command("screenshot window x.png");
  }
  give_up = true;
  other.join();
  EXPECT_FALSE(CPC.paused) << "running before the screenshot, stopped after";
  cpc_resume();
}

TEST_F(IpcServerTest, DiskNewCanCreateFluxBacking) {
  auto const path =
      std::filesystem::temp_directory_path() / "koncepcja-ipc-flux.scp";
  std::filesystem::remove(path);

  auto const response =
      send_command("disk new " + path.string() + " data flux");
  EXPECT_OK(response);

  std::ifstream file(path, std::ios::binary);
  char signature[3] = {};
  file.read(signature, sizeof(signature));
  EXPECT_EQ(std::string(signature, sizeof(signature)), "SCP");
  file.close();
  std::filesystem::remove(path);
}

// `disk put` takes an optional type after the optional CPC name, and guesses
// it from the host file without one (beads-otjf).
TEST_F(IpcServerTest, DiskPutTypeArgumentAndAutoDetect) {
  EXPECT_OK(send_command("disk format A data"));
  auto const dir = std::filesystem::temp_directory_path();
  auto const tok = dir / "koncepcja-ipc-put-tok.bas";
  auto const bin = dir / "koncepcja-ipc-put.bin";
  {
    std::ofstream(tok, std::ios::binary)
        .write("\x0A\x00\x0A\x00\xBF\x20\x22\x48\x22\x00", 10);
    std::ofstream(bin, std::ios::binary).write("\xC9", 1);
  }
  // Auto: a tokenised .bas gets a BASIC header, anything else BINARY.
  EXPECT_OK(send_command("disk put A " + tok.string()));
  EXPECT_EQ(send_command("disk info A KONCEPCJ.BAS").rfind("OK type=basic", 0),
            0u);
  EXPECT_OK(send_command("disk put A " + bin.string() + " CODE.BIN"));
  EXPECT_EQ(send_command("disk info A CODE.BIN").rfind("OK type=binary", 0),
            0u);
  // A lone type word is the type, not a CPC name; the name is derived.
  EXPECT_OK(send_command("disk put A " + bin.string() + " basic"));
  EXPECT_EQ(send_command("disk info A KONCEPCJ.BIN").rfind("OK type=basic", 0),
            0u);
  // Name and type together; ascii writes no header at all.
  EXPECT_OK(send_command("disk put A " + tok.string() + " RAW.TXT ascii"));
  EXPECT_EQ(send_command("disk info A RAW.TXT"),
            "ERR no valid AMSDOS header\n");
  // Two extra words where the last is not a type is a usage error.
  EXPECT_EQ(send_command("disk put A " + bin.string() + " X.BIN Y.BIN")
                .rfind("ERR 400 usage: disk put", 0),
            0u);
  std::filesystem::remove(tok);
  std::filesystem::remove(bin);
}

// A successful IPC `load` lands on the Recent list like a File-menu or
// drag-drop load (beads-00jf). The IPC thread only stages it -- the menu reads
// CPC.mru_* every frame -- and the main thread's drain applies it; a failed
// load stages nothing.
TEST_F(IpcServerTest, LoadPushesTheRecentList) {
  auto const dsk =
      std::filesystem::temp_directory_path() / "koncepcja-ipc-mru.dsk";
  std::filesystem::remove(dsk);
  EXPECT_OK(send_command("disk format A data"));
  EXPECT_OK(send_command("disk save A " + dsk.string() + " dsk"));
  ipc_mru_apply_staged(false);  // start from an empty queue

  std::vector<std::string> const saved_disks = CPC.mru_disks;
  CPC.mru_disks.clear();
  EXPECT_OK(send_command("load " + dsk.string()));
  EXPECT_TRUE(CPC.mru_disks.empty())
      << "the IPC thread must not touch the list the menu is reading";
  ipc_mru_apply_staged(false);
  ASSERT_FALSE(CPC.mru_disks.empty());
  EXPECT_EQ(dsk.string(), CPC.mru_disks.front());

  CPC.mru_disks.clear();
  EXPECT_NE("OK",
            send_command("load " + dsk.string() + ".missing.dsk").substr(0, 2));
  ipc_mru_apply_staged(false);
  EXPECT_TRUE(CPC.mru_disks.empty()) << "a failed load went on the list";

  CPC.mru_disks = saved_disks;
  EXPECT_OK(send_command("disk eject A"));
  std::filesystem::remove(dsk);
}

// imgui_state is a process-wide global these tests READ through production
// code: ipc_mru_apply_staged() applies nothing while show_options is set. Any
// suite that leaves a dialog flag behind would otherwise turn every apply here
// into a silent no-op, which is what the coverage job's suite order exposed.
// Own the precondition rather than inheriting whatever ran before.
class IpcMruTest : public ::testing::Test {
 protected:
  void SetUp() override {
    saved_options_ = imgui_state.show_options;
    imgui_state.show_options = false;
    ipc_mru_apply_staged(false);  // start from an empty stage queue
    saved_disks_ = CPC.mru_disks;
    saved_tapes_ = CPC.mru_tapes;
    saved_snaps_ = CPC.mru_snaps;
  }
  void TearDown() override {
    imgui_state.show_options = saved_options_;
    CPC.mru_disks = saved_disks_;
    CPC.mru_tapes = saved_tapes_;
    CPC.mru_snaps = saved_snaps_;
  }

 private:
  bool saved_options_ = false;
  std::vector<std::string> saved_disks_;
  std::vector<std::string> saved_tapes_;
  std::vector<std::string> saved_snaps_;
};

// While Settings is open, CPC holds the dialog's uncommitted edits: a save
// would persist them, and Cancel (CPC = old_cpc_settings) would drop the new
// entry. Staged entries wait for the dialog to close (review of PR #63).
TEST_F(IpcMruTest, EntriesWaitWhileTheOptionsDialogIsOpen) {
  std::vector<std::string> const saved = CPC.mru_snaps;
  CPC.mru_snaps.clear();
  ipc_mru_stage(&t_CPC::mru_snaps, "/x/game.sna");
  imgui_state.show_options = true;
  ipc_mru_apply_staged(true);
  EXPECT_TRUE(CPC.mru_snaps.empty()) << "applied under an open dialog";
  imgui_state.show_options = false;
  ipc_mru_apply_staged(false);
  ASSERT_EQ(1u, CPC.mru_snaps.size());
  EXPECT_EQ(ipc_mru_canonical_path("/x/game.sna"), CPC.mru_snaps.front());
  CPC.mru_snaps = saved;
}

// A cwd-relative `load game.dsk` used to persist the literal string. Every
// other producer of these lists (the file dialog, drag-drop) supplies an
// absolute path, so the menu's consumers assume one and a relative entry
// opened nothing the next time the emulator started elsewhere (beads-qm5z).
TEST_F(IpcMruTest, StagedPathsAreAbsolute) {
  std::vector<std::string> const saved = CPC.mru_disks;
  CPC.mru_disks.clear();
  ipc_mru_stage(&t_CPC::mru_disks, "game.dsk");
  ipc_mru_apply_staged(false);
  ASSERT_EQ(1u, CPC.mru_disks.size());
  std::filesystem::path const entry(CPC.mru_disks.front());
  EXPECT_TRUE(entry.is_absolute()) << CPC.mru_disks.front();
  EXPECT_EQ("game.dsk", entry.filename().string());

  // An absolute path is normalised, not rewritten.
  CPC.mru_disks.clear();
  auto const dotted =
      std::filesystem::temp_directory_path() / "x" / ".." / "a.dsk";
  ipc_mru_stage(&t_CPC::mru_disks, dotted.string());
  ipc_mru_apply_staged(false);
  ASSERT_EQ(1u, CPC.mru_disks.size());
  EXPECT_EQ((std::filesystem::temp_directory_path() / "a.dsk").string(),
            CPC.mru_disks.front());
  CPC.mru_disks = saved;
}

TEST_F(IpcMruTest, EachEntryLandsOnItsOwnList) {
  std::vector<std::string> const disks = CPC.mru_disks;
  std::vector<std::string> const tapes = CPC.mru_tapes;
  CPC.mru_disks.clear();
  CPC.mru_tapes.clear();
  ipc_mru_stage(&t_CPC::mru_tapes, "t.cdt");
  ipc_mru_stage(&t_CPC::mru_disks, "d.dsk");
  ipc_mru_apply_staged(false);
  EXPECT_EQ(std::vector<std::string>{ipc_mru_canonical_path("t.cdt")},
            CPC.mru_tapes);
  EXPECT_EQ(std::vector<std::string>{ipc_mru_canonical_path("d.dsk")},
            CPC.mru_disks);
  CPC.mru_disks = disks;
  CPC.mru_tapes = tapes;
}

// A directory opens as a stream on POSIX and reads as empty: `disk put` used
// to write it to the disc as an empty file and answer OK.
TEST_F(IpcServerTest, DiskPutOfADirectoryIsAnError) {
  EXPECT_OK(send_command("disk format A data"));
  auto const dir = std::filesystem::temp_directory_path();
  EXPECT_EQ(send_command("disk put A " + dir.string() + " DIR.BIN")
                .rfind("ERR cannot open", 0),
            0u);
  EXPECT_EQ(send_command("disk info A DIR.BIN").rfind("ERR", 0), 0u)
      << "nothing may have been written";
}

TEST_F(IpcServerTest, TapeLineInNeedsRealTime) {
  TestBridgeRom const rom({0xF3, 0x18, 0xFE});  // DI : JR $
  ASSERT_TRUE(rom.started());
  const std::vector<uint8_t> no_keys(16, 0xFF);
  subcycle_bridge_frame(no_keys.data(), nullptr, /*limit=*/true);
  for (unsigned const speed : {2U, 8U}) {
    subcycle_bridge_set_speed(speed);
    EXPECT_EQ("ERR 409 speed-not-real-time\n", send_command("tape linein on"));
    EXPECT_OK(send_command("tape linein off"));
  }
  subcycle_bridge_set_speed(4);
  // Real time gets as far as the device, and the tests have none.
  if (SDL_WasInit(SDL_INIT_AUDIO) == 0) {
    auto* const machine = subcycle_bridge_machine();
    machine->tape_line_in(true);  // switching away from an existing input
    EXPECT_EQ("ERR 503 no-recording-device\n", send_command("tape linein on"));
    TapeRegs deck{};
    tape_peek(machine->tape(), &deck);
    EXPECT_EQ(0, deck.line_mode);
  }
}

TEST_F(IpcServerTest, DiskEjectSaysThatNoFileTookTheDisc) {
  namespace fs = std::filesystem;
  TestBridgeRom const rom({0xF3, 0x18, 0xFE});  // DI : JR $
  ASSERT_TRUE(rom.started());
  const fs::path dir =
      fs::temp_directory_path() /
      ("koncpc_ipc_eject_" + std::to_string(startup_manifest_self_pid()));
  fs::create_directories(dir / "discs");
  const fs::path disc = dir / "discs" / "a.dsk";
  const fs::path blocker = dir / "blocker";  // a file where a folder would be
  std::ofstream(blocker) << "x";
  const t_slot saved_slot = CPC.driveA;
  const std::string saved_dump = CPC.sdump_dir;
  CPC.driveA = t_slot{};
  CPC.driveA.drive = DRIVE::DSK_A;
  CPC.sdump_dir = (blocker / "rescue").string();
  subcycle_bridge_set_picogx_pref_dir_for_test((blocker / "pref").string());

  EXPECT_OK(send_command("disk new " + disc.string() + " data sector"));
  EXPECT_EQ(0, disc_insert(CPC.driveA, disc.string()));
  subcycle_bridge_apply_pending_media();
  EXPECT_OK(send_command("disk put A " + blocker.string() + " X.BIN"));
  fs::rename(dir / "discs", dir / "gone");
  EXPECT_EQ("OK unsaved=1\n", send_command("disk eject A"));

  // Its own file takes the disc now, so nothing is left for the next test.
  fs::rename(dir / "gone", dir / "discs");
  subcycle_bridge_write_back_discs();
  subcycle_bridge_set_picogx_pref_dir_for_test({});
  CPC.sdump_dir = saved_dump;
  CPC.driveA = saved_slot;
  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_F(IpcServerTest, DiskStatusSaveEjectAndCaps) {
  EXPECT_OK(send_command("disk eject A"));
  auto status = send_command("disk status A");
  EXPECT_EQ(status,
            "OK present=0 backing=empty can_dsk=0 can_scp=0 can_hfe=0\n");

  EXPECT_OK(send_command("disk format A data"));
  status = send_command("disk status A");
  EXPECT_EQ(status,
            "OK present=1 backing=sector can_dsk=1 can_scp=0 can_hfe=0\n");

  auto const saved =
      std::filesystem::temp_directory_path() / "koncepcja-ipc-save.dsk";
  std::filesystem::remove(saved);
  EXPECT_OK(send_command("disk save A " + saved.string() + " dsk"));
  std::ifstream file(saved, std::ios::binary);
  char magic[8] = {};
  file.read(magic, sizeof(magic));
  const std::string header(magic, static_cast<std::size_t>(file.gcount()));
  EXPECT_TRUE(header.rfind("MV - CPC", 0) == 0 ||
              header.rfind("EXTENDED", 0) == 0)
      << header;
  file.close();
  std::filesystem::remove(saved);

  EXPECT_EQ(send_command("disk save B /tmp/koncepcja-ipc-b.scp scp"),
            "ERR 409 save-format-unavailable\n");
  EXPECT_EQ(send_command("disk save A ../koncepcja-ipc-escape.dsk"),
            "ERR 403 path-traversal-blocked\n");

  // Genuine I/O failure (nonexistent directory) must still carry the
  // "ERR <code> <slug>" convention, not a bare "ERR <raw message>".
  auto const write_fail =
      send_command("disk save A /nonexistent-dir-koncepcja/x.dsk");
  EXPECT_TRUE(write_fail.rfind("ERR 500 ", 0) == 0) << write_fail;

  EXPECT_OK(send_command("disk eject A"));
  EXPECT_EQ(send_command("disk save A " + saved.string() + " dsk"),
            "ERR 404 empty-drive\n");

  auto const help = send_command("help disk");
  EXPECT_OK(help);
  EXPECT_NE(help.find("status"), std::string::npos) << help;
  EXPECT_NE(help.find("save"), std::string::npos) << help;
  EXPECT_NE(help.find("eject"), std::string::npos) << help;

  EXPECT_OK(send_command("disk eject A"));
  auto ls = send_command("disk ls A");
  EXPECT_TRUE(ls.rfind("ERR", 0) == 0) << ls;
  EXPECT_EQ(send_command("disk status A"),
            "OK present=0 backing=empty can_dsk=0 can_scp=0 can_hfe=0\n");
}

TEST_F(IpcServerTest, WatchpointAddListDelClear) {
  auto resp = send_command("wp clear");
  EXPECT_OK(resp);

  resp = send_command("wp add 0x4000 256 w");
  EXPECT_OK(resp);

  resp = send_command("wp add 0xC000 1 rw");
  EXPECT_OK(resp);

  resp = send_command("wp list");
  EXPECT_TRUE(resp.find("count=2") != std::string::npos);
  EXPECT_TRUE(resp.find("4000+256/w") != std::string::npos);
  EXPECT_TRUE(resp.find("C000+1/rw") != std::string::npos);

  resp = send_command("wp del 0");
  EXPECT_OK(resp);

  resp = send_command("wp list");
  EXPECT_TRUE(resp.find("count=1") != std::string::npos);

  resp = send_command("wp clear");
  EXPECT_OK(resp);

  resp = send_command("wp list");
  EXPECT_TRUE(resp.find("count=0") != std::string::npos);
}

TEST_F(IpcServerTest, WatchpointConditional) {
  auto resp = send_command("wp add 0x4000 1 w if value > 128");
  EXPECT_OK(resp);

  resp = send_command("wp list");
  EXPECT_TRUE(resp.find("if value > 128") != std::string::npos);

  send_command("wp clear");
}

TEST_F(IpcServerTest, SymbolAddLookupDel) {
  auto resp = send_command("sym add 0x0038 interrupt_handler");
  EXPECT_OK(resp);

  resp = send_command("sym lookup 0x0038");
  EXPECT_EQ(resp, "OK interrupt_handler\n");

  resp = send_command("sym lookup interrupt_handler");
  EXPECT_EQ(resp, "OK 0038\n");

  resp = send_command("sym list");
  EXPECT_TRUE(resp.find("count=1") != std::string::npos);
  EXPECT_TRUE(resp.find("0038 interrupt_handler") != std::string::npos);

  resp = send_command("sym del interrupt_handler");
  EXPECT_OK(resp);

  resp = send_command("sym lookup interrupt_handler");
  EXPECT_EQ(resp, "ERR 404 not-found\n");
}

TEST_F(IpcServerTest, DisasmWithSymbols) {
  // Add a symbol, then disassemble with --symbols
  send_command("sym add 0x0000 entry_point");
  auto resp = send_command("disasm 0x0000 1 --symbols");
  EXPECT_TRUE(resp.find("OK") != std::string::npos);
  EXPECT_TRUE(resp.find("entry_point") != std::string::npos);
}

// The operand and the data line, as `disasm export` writes them.
TEST_F(IpcServerTest, DisasmNamesOperandsAndShowsDataAreas) {
  EXPECT_OK(send_command("mem write 0x9000 CD3490010203"));
  EXPECT_OK(send_command("sym add 0x9034 target"));
  EXPECT_OK(send_command("data mark 0x9003 0x9005 bytes"));
  EXPECT_EQ(send_command("disasm 0x9000 2 --symbols"),
            "OK\n9000:   cd3490 call target\n9003:          db $01,$02,$03\n");
  std::string const source =
      send_command("disasm export 0x9000 0x9005 --symbols");
  EXPECT_NE(source.find("  call target  ; 9000: CD 34 90\n  db $01,$02,$03  ;"),
            std::string::npos)
      << source;
  send_command("data clear 0x9003");
  send_command("sym del target");
}

// The frame runner would hold up what these wait for.
TEST_F(IpcServerTest, AnEventTakesNoCommandThatWaitsForTheMachine) {
  for (const char* command :
       {"step", "wait vbl 1", "repaint", "input key A", "input chord CTRL+A",
        "frames dump f 1", "screenshot window x.png", "config save",
        "config apply", "profile load x", "trace 5"}) {
    EXPECT_EQ(send_command(std::string("event on vbl=1 ") + command),
              "ERR 409 not-from-event\n")
        << command;
  }
  for (const char* command :
       {"input keydown A", "screenshot x.png", "config get model",
        "profile list", "trace on", "no-such-command"}) {
    std::string const reply =
        send_command(std::string("event on vbl=1 ") + command);
    ASSERT_EQ(0u, reply.rfind("OK id=", 0)) << command << ": " << reply;
    EXPECT_OK(send_command("event off " + reply.substr(6)));
  }
}

// A change that fails, for want of memory say, leaves a running machine
// running.
TEST_F(IpcServerTest, AChangeThatThrowsPutsTheRunStateBack) {
  TestBridgeRom const rom({0xF3, 0x18, 0xFE});  // DI : JR $
  ASSERT_TRUE(rom.started());
  bool const saved_paused = CPC.paused;
  bool const saved_emu_paused = g_emu_paused.load();
  auto const fail = [] { throw std::bad_alloc(); };

  CPC.paused = false;
  g_emu_paused.store(false);
  EXPECT_THROW(kcpc_host_write_machine(1, fail), std::bad_alloc);
  EXPECT_FALSE(CPC.paused);
  EXPECT_FALSE(g_emu_paused.load());

  CPC.paused = false;
  g_emu_paused.store(false);
  EXPECT_THROW(ipc_commands::config_change_machine(IpcConfigHold::Lease, fail),
               std::bad_alloc);
  EXPECT_FALSE(CPC.paused);
  EXPECT_FALSE(g_emu_paused.load());

  // Any holder: most handlers have a lease and nothing else.
  EXPECT_THROW(
      {
        CpcPauseLease const lease;
        fail();
      },
      std::bad_alloc);
  EXPECT_FALSE(CPC.paused);
  EXPECT_FALSE(g_emu_paused.load());

  CPC.paused = saved_paused;
  g_emu_paused.store(saved_emu_paused);
}

TEST_F(IpcServerTest, SettingsCancelKeepsTheMixAClientSet) {
  bool const saved_open = imgui_state.show_options;
  t_CPC const saved_old = imgui_state.old_cpc_settings;
  unsigned int const saved_width = CPC.snd_stereo_width;
  unsigned int const saved_centre = CPC.snd_channel_b;
  auto const cancelled = [] {
    ipc_drain_input();  // what the main loop does once per frame
    const t_CPC& old = imgui_state.old_cpc_settings;
    return std::make_pair(old.snd_stereo_width, old.snd_channel_b);
  };

  ipc_drain_input();
  imgui_state.show_options = true;
  imgui_state.old_cpc_settings.snd_stereo_width = 100;
  imgui_state.old_cpc_settings.snd_channel_b = 90;
  EXPECT_OK(send_command("config set stereo_width 30"));
  EXPECT_EQ(std::make_pair(30u, 90u), cancelled());
  EXPECT_OK(send_command("config set channel_b 60"));
  EXPECT_EQ(std::make_pair(30u, 60u), cancelled());

  imgui_state.show_options = saved_open;
  imgui_state.old_cpc_settings = saved_old;
  CPC.snd_stereo_width = saved_width;
  CPC.snd_channel_b = saved_centre;
}

// `profile load` against what is staged, built and open in Settings.
class IpcProfileLoadTest : public IpcServerTest {
 protected:
  void SetUp() override {
    IpcServerTest::SetUp();
    ipc_drain_input();
    dir_ = std::filesystem::temp_directory_path() / "koncepcja-ipc-profile";
    std::filesystem::create_directories(dir_);
    g_profile_manager.set_profile_dir(dir_.string());
    CPC.model = 2;
    CPC.ram_size = 128;
    CPC.speed = 4;
    CPC.snd_volume = 80;
    cpc_note_machine_build({CPC.model, CPC.ram_size, CPC.keyboard, false});
    ConfigProfile profile;
    profile.speed = 8;
    profile.snd_volume = 20;
    write("same", profile);
    profile.ram_size = 512;
    write("big", profile);
    // No main loop: a rebuild that is asked for is refused at once.
    ipc_main_thread_work_ended();
  }
  void TearDown() override {
    ipc_main_thread_work_begins();
    send_command("config set model " + std::to_string(saved_cpc_.model));
    CPC = saved_cpc_;
    subcycle_bridge_set_speed(DEF_SPEED_SETTING);
    imgui_state = saved_state_;
    cpc_note_machine_build(saved_build_);
    g_profile_manager.set_profile_dir("");
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
    IpcServerTest::TearDown();
  }
  void write(const std::string& name, const ConfigProfile& profile) {
    ASSERT_EQ("", ConfigProfileManager::write_profile(
                      (dir_ / (name + ".kpf")).string(), profile));
  }

  static constexpr const char* kRebuildAsked = "ERR 503 shutting-down\n";
  std::filesystem::path dir_;
  t_CPC saved_cpc_ = CPC;
  ImGuiUIState saved_state_ = imgui_state;
  MachineBuild saved_build_ = cpc_machine_build();
};

TEST_F(IpcProfileLoadTest, RebuildsForARamSizeOrModelAlreadyStaged) {
  EXPECT_OK(send_command("profile load same"));
  EXPECT_OK(send_command("config set ram_size 512"));
  EXPECT_EQ(kRebuildAsked, send_command("profile load big"));

  CPC.ram_size = 128;
  CPC.model = 3;  // an edit in Settings, not applied
  EXPECT_EQ(kRebuildAsked, send_command("profile load 6128plus"));

  // The profile names the model, so an older staged one is off.
  CPC.model = 2;
  EXPECT_OK(send_command("config set model 0"));
  EXPECT_OK(send_command("profile load same"));
  EXPECT_EQ("OK 2\n", send_command("config get model"));
}

TEST_F(IpcProfileLoadTest, WhatTheProfileDoesNotNameStaysStaged) {
  std::ofstream(dir_ / "fast.kpf") << "speed = 8\n";
  std::ofstream(dir_ / "ram.kpf") << "ram_size = 256\n";
  EXPECT_OK(send_command("config set ram_size 512"));
  EXPECT_OK(send_command("config set model 0"));
  EXPECT_OK(send_command("profile load fast"));
  EXPECT_EQ(8u, CPC.speed);
  EXPECT_EQ(8u, subcycle_bridge_speed()) << "the pacer was not told";
  EXPECT_EQ(512u, CPC.ram_size);
  EXPECT_EQ("OK 2 pending=0\n", send_command("config get model"));

  EXPECT_EQ(kRebuildAsked, send_command("profile load ram"));
  EXPECT_EQ(512u, CPC.ram_size);
  EXPECT_EQ("OK 2 pending=0\n", send_command("config get model"));

  // The last rebuild failed: any profile builds a machine.
  cpc_note_machine_build({CPC.model, 0, CPC.keyboard, false});
  EXPECT_EQ(kRebuildAsked, send_command("profile load fast"));
}

TEST_F(IpcProfileLoadTest, AFailedRebuildLeavesNothingOfTheProfile) {
  EXPECT_OK(send_command("profile load same"));
  CPC.speed = 5;
  EXPECT_OK(send_command("config set model 0"));
  EXPECT_EQ(kRebuildAsked, send_command("profile load big"));
  EXPECT_EQ(128u, CPC.ram_size);
  EXPECT_EQ(5u, CPC.speed);
  EXPECT_EQ(5u, subcycle_bridge_speed());
  EXPECT_EQ("OK same\n", send_command("profile current"));
  EXPECT_EQ("OK 2 pending=0\n", send_command("config get model"));
}

TEST_F(IpcProfileLoadTest, SettingsCancelKeepsTheProfile) {
  imgui_state.show_options = true;
  imgui_state.old_cpc_settings = CPC;
  imgui_state.old_cpc_settings.printer = 1;
  EXPECT_OK(send_command("profile load same"));
  ipc_drain_input();
  t_CPC const& old = imgui_state.old_cpc_settings;
  EXPECT_EQ(8u, old.speed);
  EXPECT_EQ(20u, old.snd_volume);
  EXPECT_EQ(1u, old.printer) << "not the profile's";
  CPC.speed = 6;  // an edit in Settings, which this profile does not name
  EXPECT_OK(send_command("profile load cpc6128"));
  ipc_drain_input();
  EXPECT_EQ(8u, old.speed);

  // The later of two changes in one frame is the one that stays.
  EXPECT_OK(send_command("config set ram_size 512"));
  EXPECT_OK(send_command("config set ram_size 128"));
  EXPECT_OK(send_command("config set ram_size 256"));
  CPC.ram_size = 128;
  EXPECT_OK(send_command("profile load same"));
  ipc_drain_input();
  EXPECT_EQ(128u, old.ram_size);
}

// The file may be gone, or hold the dialog's edits, before the main thread
// hears of the load.
TEST_F(IpcProfileLoadTest, SettingsCancelKeepsTheProfileAsItWasLoaded) {
  imgui_state.show_options = true;
  imgui_state.old_cpc_settings = CPC;
  t_CPC const& old = imgui_state.old_cpc_settings;
  EXPECT_OK(send_command("profile load same"));
  EXPECT_OK(send_command("profile delete same"));
  ipc_drain_input();
  EXPECT_EQ(8u, old.speed);
  EXPECT_EQ(20u, old.snd_volume);

  ConfigProfile again;
  again.speed = 6;
  write("again", again);
  EXPECT_OK(send_command("profile load again"));
  CPC.speed = 7;  // an edit in Settings
  EXPECT_OK(send_command("profile save again"));
  ipc_drain_input();
  EXPECT_EQ(6u, old.speed);
}

TEST_F(IpcServerTest, SettingsCancelKeepsTheMachineAClientChose) {
  ImGuiUIState const saved = imgui_state;
  unsigned char const saved_crtc = CRTC.crtc_type;
  bool const saved_m4 = g_m4board.enabled;
  unsigned int const saved_ram = CPC.ram_size;

  ipc_drain_input();
  imgui_state.show_options = true;
  imgui_state.options_old_crtc_type = 0;
  imgui_state.options_old_m4_enabled = false;
  imgui_state.old_cpc_settings.ram_size = 128;
  EXPECT_OK(send_command("config set crtc_type 2"));
  EXPECT_OK(send_command("config set m4board 1"));
  EXPECT_OK(send_command("config set ram_size 256"));
  ipc_drain_input();
  EXPECT_EQ(2, imgui_state.options_old_crtc_type);
  EXPECT_TRUE(imgui_state.options_old_m4_enabled);
  EXPECT_EQ(256u, imgui_state.old_cpc_settings.ram_size);

  imgui_state = saved;
  CRTC.crtc_type = saved_crtc;
  g_m4board.enabled = saved_m4;
  CPC.ram_size = saved_ram;
}

TEST_F(IpcServerTest, NoHostPathLeadsOutOfTheWorkingFolder) {
  // Not disc names on their own: the path is looked at before the drive.
  for (const char* const command :
       {"screenshot ../x.png", "screenshot a/../../x.png",
        "screenshot window ../x.png", "record wav start ../x.wav",
        "record ym start ../x.ym", "record avi start ../x.avi",
        "record avi start ../x.avi 50", "trace dump ../x.txt",
        "trace on_crash ../x.txt", "disk get A X.BIN ../x.bin",
        "disk put A ../x.bin", "poke load ../x.pok", "poke load \"../a b.pok\"",
        "config set m4_sd_path ../sd", "asm load ../x.asm",
        "disasm export 0 0x10 ../x.asm", "sdisc load ../x.bin"}) {
    EXPECT_EQ("ERR 403 path-traversal-blocked\n", send_command(command))
        << command;
  }
  // An absolute path is as good as ever, and so is a ".." that stays inside.
  auto const dir = std::filesystem::temp_directory_path();
  std::string const shot = (dir / "koncepcja-ipc-path-test.txt").string();
  EXPECT_OK(send_command("trace dump " + shot));
  EXPECT_TRUE(std::filesystem::remove(shot));
  EXPECT_NE("ERR 403 path-traversal-blocked\n",
            send_command("disk put A no/such/../x.bin"));
  EXPECT_EQ("ERR 404 file-not-found\n",
            send_command("asm load no/../no-such-file.asm"));
  EXPECT_EQ("ERR 500 load-failed\n",
            send_command("sdisc load no/../no-such-file.bin"));
  std::string const inside = (dir / "no" / ".." / "koncepcja-ipc.asm").string();
  EXPECT_NE("ERR 403 path-traversal-blocked\n",
            send_command("disasm export 0 0x10 " + inside));
  std::error_code ec;
  std::filesystem::remove(dir / "koncepcja-ipc.asm", ec);

  bool const had_disc = g_silicon_disc.enabled;
  EXPECT_OK(send_command("config set silicon_disc 1"));
  EXPECT_EQ("ERR 403 path-traversal-blocked\n",
            send_command("sdisc save ../x.bin"));
  EXPECT_OK(send_command(std::string("config set silicon_disc ") +
                         (had_disc ? "1" : "0")));
}

// The binary server sets the same keys through this function.
TEST_F(IpcServerTest, TheM4FolderIsCheckedWhoeverSetsIt) {
  std::string const saved = g_m4board.sd_root_path;
  g_m4board.sd_root_path = "sd";
  IpcConfigEffect effect = IpcConfigEffect::Now;
  std::string note;
  EXPECT_EQ(IpcConfigStatus::BadValue,
            ipc_config_set("m4_sd_path", "../sd", effect, note,
                           IpcConfigHold::Lease));
  EXPECT_FALSE(note.empty());
  EXPECT_EQ("sd", g_m4board.sd_root_path.get());
  EXPECT_EQ(IpcConfigStatus::Ok, ipc_config_set("m4_sd_path", "", effect, note,
                                                IpcConfigHold::Lease));
  EXPECT_EQ("", g_m4board.sd_root_path.get());
  g_m4board.sd_root_path = saved;
}

TEST_F(IpcServerTest, MemFindHex) {
  // Write a known pattern at 0x1000
  send_command("mem write 0x1000 DEADBEEF");
  auto resp = send_command("mem find hex 0x0000 0xFFFF DEADBEEF");
  EXPECT_TRUE(resp.find("OK") != std::string::npos);
  EXPECT_TRUE(resp.find("1000") != std::string::npos);
}

TEST_F(IpcServerTest, MemFindText) {
  // Write ASCII text at 0x2000
  send_command("mem write 0x2000 48454C4C4F");  // "HELLO"
  auto resp = send_command("mem find text 0x0000 0xFFFF HELLO");
  EXPECT_TRUE(resp.find("OK") != std::string::npos);
  EXPECT_TRUE(resp.find("2000") != std::string::npos);
}

TEST_F(IpcServerTest, StackCommand) {
  z80.SP.w.l = 0xBFFA;
  // Write some values on the stack
  z80_write_mem(0xBFFA, 0x34);
  z80_write_mem(0xBFFB, 0x12);
  auto resp = send_command("stack 4");
  EXPECT_TRUE(resp.find("OK") != std::string::npos);
  EXPECT_TRUE(resp.find("depth=4") != std::string::npos);
  EXPECT_TRUE(resp.find("1234") != std::string::npos);
}

TEST_F(IpcServerTest, StepOverDoesNotDescendIntoCall) {
  // This is a basic check that the command is accepted
  // (full behavioral test requires a running emulator)
  z80.PC.w.l = 0x0000;
  // Write NOP (0x00) at address 0
  z80_write_mem(0x0000, 0x00);
  auto resp = send_command("step over");
  EXPECT_OK(resp);
}

TEST_F(IpcServerTest, StepToWithoutMachineReportsNoProgressPromptly) {
  // Was "OK or ERR 408" -- the command's whole output space, so it could not
  // fail. With no machine attached nothing can ever reach the target, so the
  // shared run-until helper must say so at once rather than burning its 5s
  // deadline. It reports 409 no-progress, the same as every other step
  // command: "nothing can run" is one condition and gets one code, rather
  // than 409 from the paths that route through z80_step_out_finish and 408
  // from the paths that do not.
  z80.PC.w.l = 0x0000;
  z80_write_mem(0x0000, 0x00);

  auto const started = std::chrono::steady_clock::now();
  auto resp = send_command("step to 0x0001");
  auto const elapsed = std::chrono::steady_clock::now() - started;

  EXPECT_NE(resp.find("ERR 409 no-progress"), std::string::npos)
      << "got: " << resp;
  EXPECT_LT(
      std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count(),
      1000);
}

TEST_F(IpcServerTest, StepOverCallWithoutMachineReportsNoProgressPromptly) {
  // The CALL path goes through z80_run_until_ephemeral, the RST path through
  // z80_step_out_finish. Only the latter used to have a no-machine bail, so
  // this case returned ERR 408 while the docs promised 409 -- the two halves
  // of one command disagreeing about what "nothing can run" means.
  z80.PC.w.l = 0x0000;
  z80_write_mem(0x0000, 0xCD);  // call nn
  z80_write_mem(0x0001, 0x00);
  z80_write_mem(0x0002, 0xC0);

  auto resp = send_command("step over");
  EXPECT_NE(resp.find("ERR 409 no-progress"), std::string::npos)
      << "got: " << resp;
}

TEST_F(IpcServerTest, StepOverRstWithoutMachineReportsNoProgressPromptly) {
  // `step over` on an RST steps into the vector and finishes that frame, so it
  // goes through the same walk as `step out` and must inherit its no-machine
  // bail rather than hanging for the deadline.
  z80.PC.w.l = 0x0000;
  z80_write_mem(0x0000, 0xFF);  // rst 38h

  auto const started = std::chrono::steady_clock::now();
  auto resp = send_command("step over");
  auto const elapsed = std::chrono::steady_clock::now() - started;

  EXPECT_NE(resp.find("ERR 409 no-progress"), std::string::npos)
      << "got: " << resp;
  EXPECT_LT(
      std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count(),
      1000);
}

TEST_F(IpcServerTest, WatchpointRange) {
  send_command("wp clear");

  // Add a range watchpoint covering 16 bytes
  auto resp = send_command("wp add 0x4000 16 rw");
  EXPECT_OK(resp);

  resp = send_command("wp list");
  EXPECT_TRUE(resp.find("count=1") != std::string::npos);
  EXPECT_TRUE(resp.find("4000+16/rw") != std::string::npos);

  send_command("wp clear");
}

TEST_F(IpcServerTest, StepOutWithoutMachineReportsNoProgressPromptly) {
  // No test leaves a subcycle_bridge_start() machine running, so
  // z80_step_instruction() is a no-op and SP can never move. The walk used to
  // discover that by hot-spinning to its 5s deadline -- on every suite run.
  // It must now say so immediately, and say the *right* thing: 409, not a 408
  // that blames a clock it never really raced.
  z80.PC.w.l = 0x0000;
  z80_write_mem(0x0000, 0xC9);  // RET

  auto const started = std::chrono::steady_clock::now();
  auto resp = send_command("step out");
  auto const elapsed = std::chrono::steady_clock::now() - started;

  EXPECT_NE(resp.find("ERR 409 no-progress"), std::string::npos)
      << "got: " << resp;
  // Generous versus the 5s spin this replaced, tight enough to fail if the
  // no-machine bail is ever lost.
  EXPECT_LT(
      std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count(),
      1000);
}

// beads-2myi: `serial send` feeds the card the board clocks, through the
// host-side queue the bridge pumps into its RX FIFO -- not a DART model the
// CPU never addresses. With no card on the host wire there is nowhere for
// the bytes to go, and the command says so instead of claiming it sent them.
TEST_F(IpcServerTest, SerialSendQueuesForTheCardOnlyWhenItIsOnTheHostWire) {
  SerialConfig const saved = g_serial_interface.get_config();
  SerialConfig off = saved;
  off.enabled = false;
  g_serial_interface.set_config(off);
  g_serial_interface.apply_config();

  auto resp = send_command("serial send 0x41");
  EXPECT_NE(resp.find("ERR 409"), std::string::npos) << resp;
  EXPECT_EQ(0u, g_serial_interface.rx_pending());

  SerialConfig on = off;
  on.enabled = true;
  on.backend_type = SerialBackendType::Null;
  g_serial_interface.set_config(on);
  g_serial_interface.apply_config();

  EXPECT_EQ(send_command("serial send 0x41"), "OK sent byte 0x41\n");
  EXPECT_EQ(send_command("serial send_string BCD"), "OK sent 3 bytes\n");
  EXPECT_EQ(4u, g_serial_interface.rx_pending());
  resp = send_command("serial status");
  EXPECT_NE(resp.find(" rx_pending=4 "), std::string::npos) << resp;
  EXPECT_NE(resp.find(" rx_fifo=0 "), std::string::npos)
      << "no board built: nothing has reached a FIFO\n"
      << resp;
  EXPECT_NE(send_command("serial send 256").find("ERR 400"), std::string::npos);
  EXPECT_NE(send_command("serial send zz").find("ERR 400"), std::string::npos);

  on.backend_type = SerialBackendType::Plotter;  // the plotter owns the wire
  g_serial_interface.set_config(on);
  resp = send_command("serial send 0x41");
  EXPECT_NE(resp.find("ERR 409"), std::string::npos) << resp;

  g_serial_interface.set_config(off);
  g_serial_interface.apply_config();  // also drops the queued bytes
  EXPECT_EQ(0u, g_serial_interface.rx_pending());
  g_serial_interface.set_config(saved);
  g_serial_interface.apply_config();
}

TEST_F(IpcServerTest, SymbolLoad) {
  // Create a minimal .sym file in the platform temp directory
  auto sympath = std::filesystem::temp_directory_path() / "koncepcja_test.sym";
  std::string symfile = sympath.string();
  {
    std::ofstream ofs(symfile);
    ofs << "; test symbols\n"
        << "al $0038 .interrupt_handler\n"
        << "al $0000 .reset_vector\n"
        << "al $FC00 .screen_base\n";
  }

  auto resp = send_command("sym load " + symfile);
  EXPECT_TRUE(resp.find("OK loaded=3") != std::string::npos);

  // Verify loaded symbols are queryable
  resp = send_command("sym lookup 0x0038");
  EXPECT_EQ(resp, "OK interrupt_handler\n");

  resp = send_command("sym lookup screen_base");
  EXPECT_EQ(resp, "OK FC00\n");

  std::filesystem::remove(sympath);
}

TEST_F(IpcServerTest, MemFindWildcard) {
  // Write a pattern at a known address: DE ?? BE EF
  z80_write_mem(0x3000, 0xDE);
  z80_write_mem(0x3001, 0x42);  // any value
  z80_write_mem(0x3002, 0xBE);
  z80_write_mem(0x3003, 0xEF);

  auto resp = send_command("mem find hex 0x2F00 0x3100 DE??BEEF");
  EXPECT_TRUE(resp.find("OK") != std::string::npos);
  EXPECT_TRUE(resp.find("3000") != std::string::npos);
}

// Bank 0 READ aims at a ROM overlay while WRITE stays on RAM — the asymmetry
// that makes --view=ram distinguishable from the default CPU view. Mirrors
// DevToolsRenderTest::CpuViewAndRamViewDivergeUnderARomOverlay (&1AF1).
TEST_F(IpcServerTest, MemRamViewIgnoresRomOverlay) {
  static byte rom[kBankSize];
  std::memset(rom, 0, sizeof(rom));
  constexpr word kAddr = 0x1AF1;
  constexpr byte kRomByte = 0x3E;
  constexpr byte kRamByte = 0x03;
  rom[kAddr] = kRomByte;
  memory[0][kAddr] = kRamByte;
  membank_read[0] = rom;

  auto resp = send_command("mem read 0x1AF1 1");
  EXPECT_EQ(resp, "OK 3E\n") << resp;

  resp = send_command("mem read 0x1AF1 1 --view=ram");
  EXPECT_EQ(resp, "OK 03\n") << resp;

  resp = send_command("mem read 0x1AF1 1 --view=write");
  EXPECT_EQ(resp, "OK 03\n") << resp;

  resp = send_command("mem read 0x1AF1 1 --view=bogus");
  EXPECT_EQ(resp, "ERR 400 bad-view (read|ram)\n") << resp;

  // Reference byte at 0x4000 matches RAM under the overlay.
  memory[1][0x0000] = kRamByte;  // 0x4000
  resp = send_command("mem compare 0x1AF1 0x4000 1");
  EXPECT_TRUE(resp.find("OK diffs=1") != std::string::npos) << resp;

  resp = send_command("mem compare 0x1AF1 0x4000 1 --view=ram");
  EXPECT_TRUE(resp.find("OK diffs=0") != std::string::npos) << resp;

  resp = send_command("mem compare 0x1AF1 0x4000 1 --view=bogus");
  EXPECT_EQ(resp, "ERR 400 bad-view (read|ram)\n") << resp;

  // CPU view cannot find the RAM byte under ROM; RAM view can.
  resp = send_command("mem find hex 0x1AF0 0x1AF2 03");
  EXPECT_EQ(resp, "OK\n") << resp;

  resp = send_command("mem find hex 0x1AF0 0x1AF2 03 --view=ram");
  EXPECT_TRUE(resp.find("1AF1") != std::string::npos) << resp;

  resp = send_command("search hex 03 --view=ram");
  EXPECT_TRUE(resp.find("1AF1") != std::string::npos) << resp;

  resp = send_command("search hex 03 --view=bogus");
  EXPECT_EQ(resp, "ERR 400 bad-view (read|ram)\n") << resp;
}

// ─────────────────────────────────────────────────
// Error message quality tests
// ─────────────────────────────────────────────────

TEST_F(IpcServerTest, UnknownCommandReturns404WithSuggestion) {
  auto resp = send_command("totype hello");
  EXPECT_TRUE(resp.find("ERR 404") != std::string::npos) << resp;
  EXPECT_TRUE(resp.find("autotype") != std::string::npos)
      << resp;  // "Did you mean..."
}

TEST_F(IpcServerTest, UnknownCommandReturns404NoSuggestionForGarbage) {
  auto resp = send_command("xyzzyplugh");
  EXPECT_TRUE(resp.find("ERR 404") != std::string::npos) << resp;
  EXPECT_TRUE(resp.find("not recognized") != std::string::npos) << resp;
}

TEST_F(IpcServerTest, BareHexAddressAccepted) {
  // "C000" should be parsed as hex, not rejected
  auto resp = send_command("bp add C000");
  EXPECT_OK(resp);
  auto list = send_command("bp list");
  EXPECT_TRUE(list.find("C000") != std::string::npos) << list;
}

TEST_F(IpcServerTest, BpWithNoArgsReturnsUsage) {
  auto resp = send_command("bp");
  EXPECT_TRUE(resp.find("ERR 400") != std::string::npos) << resp;
  EXPECT_TRUE(resp.find("usage:") != std::string::npos) << resp;
}

TEST_F(IpcServerTest, BpAddWithNoAddrReturnsUsage) {
  auto resp = send_command("bp add");
  EXPECT_TRUE(resp.find("ERR 400") != std::string::npos) << resp;
  EXPECT_TRUE(resp.find("usage:") != std::string::npos) << resp;
}

TEST_F(IpcServerTest, WpWithNoArgsReturnsUsage) {
  auto resp = send_command("wp");
  EXPECT_TRUE(resp.find("ERR 400") != std::string::npos) << resp;
  EXPECT_TRUE(resp.find("usage:") != std::string::npos) << resp;
}

TEST_F(IpcServerTest, MemWithNoArgsReturnsUsage) {
  auto resp = send_command("mem");
  EXPECT_TRUE(resp.find("ERR 400") != std::string::npos) << resp;
  EXPECT_TRUE(resp.find("usage:") != std::string::npos) << resp;
}

TEST_F(IpcServerTest, BadNumberIncludesValueInError) {
  auto resp = send_command("reg set A notanumber");
  EXPECT_TRUE(resp.find("ERR 400") != std::string::npos) << resp;
  EXPECT_TRUE(resp.find("notanumber") != std::string::npos) << resp;
}

// ─────────────────────────────────────────────────
// Key modifiers (IPC Phase 3, beads-nz0n): the chord parser in cpc_key_tables.h
// tokenizes "CTRL+SHIFT+ESC" and maps modifiers to scancode high-byte flags.
// (The atomic tap itself runs only in the live emulator — the frame-stepped
// hold blocks here, so the contract is covered by ipc_harness instead.)
// ─────────────────────────────────────────────────

TEST_F(IpcServerTest, ChordParsingHelpers) {
  EXPECT_EQ(cpc_chord_tokens("CTRL+SHIFT+ESC"),
            (std::vector<std::string>{"CTRL", "SHIFT", "ESC"}));
  EXPECT_EQ(cpc_chord_tokens("ESC"), (std::vector<std::string>{"ESC"}));
  EXPECT_EQ(cpc_chord_tokens("SHIFT+A"),
            (std::vector<std::string>{"SHIFT", "A"}));

  // Modifier mapping is case-insensitive; non-modifiers map to 0.
  EXPECT_EQ(cpc_modifier_flag("CTRL"), MOD_CPC_CTRL);
  EXPECT_EQ(cpc_modifier_flag("control"), MOD_CPC_CTRL);
  EXPECT_EQ(cpc_modifier_flag("SHIFT"), MOD_CPC_SHIFT);
  EXPECT_EQ(cpc_modifier_flag("lshift"), MOD_CPC_SHIFT);
  EXPECT_EQ(cpc_modifier_flag("RSHIFT"), MOD_CPC_SHIFT);
  EXPECT_EQ(cpc_modifier_flag("ESC"), 0);
  EXPECT_EQ(cpc_modifier_flag("FOO"), 0);
}

// ─────────────────────────────────────────────────
// Type unification (IPC Phase 4, beads-c8fn): 'input type' routes through
// g_autotype_queue, so a WinAPE ~KEY~ token parses to ONE key action — not
// the literal characters of its name (the old per-char path).
// ─────────────────────────────────────────────────

TEST_F(IpcServerTest, TypeRoutesThroughAutotypeQueue) {
  // ~RETURN~ must become ONE RETURN-key action, not the letters R,E,T,U,R,N.
  g_autotype_queue.clear();
  EXPECT_OK(send_command("input type \"~RETURN~\""));
  auto acts = g_autotype_queue.actions();
  ASSERT_EQ(acts.size(), 1u) << "a ~RETURN~ token must parse to one key action";
  EXPECT_EQ(acts[0].type, AutoTypeAction::CHAR_PRESS_RELEASE);
  EXPECT_EQ(acts[0].cpc_key, static_cast<uint16_t>(CPC_RETURN))
      << "~RETURN~ parses to the RETURN key, not its literal characters";

  // Plain text still types one action per mappable character.
  g_autotype_queue.clear();
  EXPECT_OK(send_command("input type \"hi\""));
  auto acts2 = g_autotype_queue.actions();
  EXPECT_EQ(acts2.size(), 2u) << "plain text types one action per character";

  // Surrounding SINGLE quotes are stripped too: `input type '~RETURN~'` must
  // parse to the same one key action.
  g_autotype_queue.clear();
  EXPECT_OK(send_command("input type '~RETURN~'"));
  auto acts3 = g_autotype_queue.actions();
  ASSERT_EQ(acts3.size(), 1u) << "surrounding single quotes must be stripped";
  EXPECT_EQ(acts3[0].cpc_key, static_cast<uint16_t>(CPC_RETURN));
  g_autotype_queue.clear();
}

// A literal ';' in 'input type'/'autotype' text is swallowed by the IPC
// server's ';'-command-chaining line splitter (split_semicolons(), called
// on every raw line before dispatch) -- the tail after the ';' is parsed
// as a separate, usually-unrecognized command instead of ever reaching
// AutoTypeQueue (beads-x7hu). ~SEMICOLON~ sidesteps this entirely: no
// literal ';' byte reaches the wire, so the chain-splitter never sees it.
TEST_F(IpcServerTest, SemicolonTokenTypesTheKeyWithoutTriggeringChainSplit) {
  g_autotype_queue.clear();
  EXPECT_OK(send_command("input type a~SEMICOLON~b"));
  auto acts = g_autotype_queue.actions();
  ASSERT_EQ(acts.size(), 3u)
      << "~SEMICOLON~ must parse to one key action between 'a' and 'b', "
         "not be swallowed by chain-splitting";
  EXPECT_EQ(acts[1].cpc_key, static_cast<uint16_t>(CPC_SEMICOLON));

  // Case-insensitive, matching every other named ~KEY~ token.
  g_autotype_queue.clear();
  EXPECT_OK(send_command("autotype ~semicolon~"));
  auto acts2 = g_autotype_queue.actions();
  ASSERT_EQ(acts2.size(), 1u);
  EXPECT_EQ(acts2[0].cpc_key, static_cast<uint16_t>(CPC_SEMICOLON));
  g_autotype_queue.clear();
}

// The IPC server's ';'-command-chaining line splitter (split_semicolons)
// used to trim trailing spaces/tabs from EVERY segment, including a line
// with no ';' at all. 'input type'/'autotype' consume the rest of the line
// verbatim as their text argument, so a trailing space in that argument was
// silently eaten before ever reaching AutoTypeQueue::enqueue() -- 100%
// deterministically, not a race (beads-u00m).
TEST_F(IpcServerTest, TypeAndAutotypePreserveATrailingSpace) {
  g_autotype_queue.clear();
  EXPECT_OK(send_command("input type hello "));
  auto acts = g_autotype_queue.actions();
  ASSERT_EQ(acts.size(), 6u)
      << "trailing space in 'input type' text must not be trimmed";
  EXPECT_EQ(acts[5].cpc_key, static_cast<uint16_t>(CPC_SPACE));

  g_autotype_queue.clear();
  EXPECT_OK(send_command("autotype hello "));
  auto acts2 = g_autotype_queue.actions();
  ASSERT_EQ(acts2.size(), 6u)
      << "trailing space in 'autotype' text must not be trimmed";
  EXPECT_EQ(acts2[5].cpc_key, static_cast<uint16_t>(CPC_SPACE));
  g_autotype_queue.clear();
}

// ─────────────────────────────────────────────────
// Light-gun (IPC Phase 2, beads-vrsr): the staged 'input gun' commands are
// flushed by ipc_drain_input() into CPC.phazer_* exactly as the SDL path does.
// ─────────────────────────────────────────────────

TEST_F(IpcServerTest, GunDrainAppliesAimAndTrigger) {
  // Stub the video plugin so the drain's window->frame mapping is known: the
  // 768x272 frame is drawn 384x136 points large from (10, 20).
  static video_plugin stub{};
  stub.x_offset = 10;
  stub.y_offset = 20;
  stub.width = 384;
  stub.height = 136;
  video_plugin* const saved = vid_plugin;
  vid_plugin = &stub;

  CPC.phazer_emulation = PhazerType::AmstradMagnumPhaser;
  CPC.phazer_x = 0;
  CPC.phazer_y = 0;
  CPC.phazer_pressed = false;

  // Publish the device gate (the no-gun 409 would otherwise fire), then stage.
  ipc_drain_input();
  EXPECT_OK(send_command("input gun move 30 40"));
  EXPECT_OK(send_command("input gun trigger down"));
  ipc_drain_input();

  EXPECT_EQ(CPC.phazer_x, static_cast<unsigned int>((30 - 10) * 2));
  EXPECT_EQ(CPC.phazer_y, static_cast<unsigned int>((40 - 20) * 2));
  EXPECT_TRUE(CPC.phazer_pressed);

  EXPECT_OK(send_command("input gun trigger up"));
  ipc_drain_input();
  EXPECT_FALSE(CPC.phazer_pressed);

  vid_plugin = saved;
  CPC.phazer_emulation = PhazerType::None;
}

// ─────────────────────────────────────────────────
// Status-bracket environment hint (beads-7hqp): the bracket decodes the
// CP/M-vs-BASIC discriminator (screen mode + RAM bank) into a readable 'env'
// field, so a reader doesn't have to remember the encoding (a bare 'reg get
// PC' carries no such context). Heuristic only — ambiguous combinations must
// report '?', not a guess.
// ─────────────────────────────────────────────────

TEST_F(IpcServerTest, StatusBracketInfersEnvironment) {
  const unsigned int saved_mode = GateArray.scr_mode;
  const unsigned char saved_ram = GateArray.RAM_config;

  // CP/M Plus boots 80-col (mode 2) on RAM bank 1.
  GateArray.scr_mode = 2;
  GateArray.RAM_config = 1;
  auto resp = send_command("pause");
  EXPECT_NE(resp.find("env:CP/M"), std::string::npos) << resp;

  // BASIC/AMSDOS sits in mode 1 on bank 0.
  GateArray.scr_mode = 1;
  GateArray.RAM_config = 0;
  resp = send_command("pause");
  EXPECT_NE(resp.find("env:BASIC"), std::string::npos) << resp;

  // A mixed state (mode 2 but bank 0) is unknown — reported, not guessed.
  GateArray.scr_mode = 2;
  GateArray.RAM_config = 0;
  resp = send_command("pause");
  EXPECT_NE(resp.find("env:?"), std::string::npos) << resp;

  GateArray.scr_mode = saved_mode;
  GateArray.RAM_config = saved_ram;
}

TEST_F(IpcServerTest, PlotterStatusIncludesPageOverflow) {
  const auto reply = send_command("plotter status");
  EXPECT_NE(reply.find("segments=0 page_overflow=0"), std::string::npos)
      << reply;
}

// ─────────────────────────────────────────────────
// Null-InputMapper guard (beads-p95s): the IPC server accepts connections
// before koncpc_main constructs CPC.InputMapper, so key/joy injection arriving
// in that window must return 503 — not dereference a null InputMapper (the
// SIGSEGV-at-0x48 this guard prevents). IpcServerTest runs with no InputMapper,
// which is exactly that window.
// ─────────────────────────────────────────────────

TEST_F(IpcServerTest, KeyJoyInjectionRequiresInputMapper) {
  InputMapper* const saved = CPC.InputMapper;
  CPC.InputMapper = nullptr;  // the early-boot window

  // Every key/joy sub-command resolves names through CPC.InputMapper; with it
  // null they must be rejected, not crash.
  for (const char* cmd :
       {"input key RETURN", "input keydown A", "input keyup A",
        "input chord SHIFT+A", "input joy 0 U", "input joy 1 F1"}) {
    EXPECT_EQ(send_command(cmd), "ERR 503 emulator-not-ready\n") << cmd;
  }

  // The guard is scoped to key/joy injection: 'type' only queues text (OK)
  // and 'state' has its own InputMapper guard (503) — neither over-blocked.
  EXPECT_OK(send_command("input type \"hi\""));
  g_autotype_queue.clear();
  EXPECT_EQ(send_command("input state"), "ERR 503 emulator-not-ready\n");

  CPC.InputMapper = saved;
}

}  // namespace

// beads-uj1c: pc= / mem= events armed and never fired, because nothing called
// their checks. The bridge now arms their addresses on the bus probe from
// ipc_event_*_addresses() and calls the checks on a hit; this pins the IPC
// half of that contract.
TEST_F(IpcServerTest, PcAndMemEventsFeedTheProbeAndRunTheirCommand) {
  auto id_of = [](const std::string& resp) {
    return std::stoi(resp.substr(resp.find("id=") + 3));
  };
  uint16_t addrs[8] = {};
  ASSERT_EQ(ipc_event_pc_addresses(addrs, 8), 0) << "a stale event leaked in";
  ASSERT_EQ(ipc_event_mem_addresses(addrs, 8), 0);

  const int pc_a = id_of(send_command("event on pc=0x6002 mem write 0x100 AA"));
  const int pc_b = id_of(send_command("event once pc=0x6002 ping"));
  const int mem = id_of(send_command("event on mem=0x5000:0x42 ping"));

  // One probe comparator per distinct address.
  ASSERT_EQ(ipc_event_pc_addresses(addrs, 8), 1);
  EXPECT_EQ(addrs[0], 0x6002);
  ASSERT_EQ(ipc_event_mem_addresses(addrs, 8), 1);
  EXPECT_EQ(addrs[0], 0x5000);

  ipc_check_pc_events(0x6002);
  EXPECT_EQ(z80_read_mem(0x100), 0xAA);
  EXPECT_EQ(send_command("event off " + std::to_string(pc_b)),
            "ERR 404 event-not-found\n")
      << "a one-shot outlived its fire";

  // A command that removes its own event: the event lock must be free while
  // the command runs, or this call never returns.
  const int self = pc_b + 2;  // ids are sequential; `mem` took pc_b + 1
  ASSERT_EQ(mem, pc_b + 1);
  ASSERT_EQ(id_of(send_command("event on pc=0x7000 event off " +
                               std::to_string(self))),
            self);
  ipc_check_pc_events(0x7000);
  EXPECT_EQ(send_command("event off " + std::to_string(self)),
            "ERR 404 event-not-found\n");

  EXPECT_EQ(send_command("event off " + std::to_string(pc_a)), "OK\n");
  EXPECT_EQ(send_command("event off " + std::to_string(mem)), "OK\n");
  EXPECT_EQ(ipc_event_pc_addresses(addrs, 8), 0);
  EXPECT_EQ(ipc_event_mem_addresses(addrs, 8), 0);
}

// 'tape seek' range-checks against the host-owned block table (beads-cv2.4),
// so it works on a board with no DevTools installed.  The board must run:
// without one the command is a 409 before it looks at the table.
class IpcServerBoardTest : public IpcServerTest {
 protected:
  void SetUp() override {
    IpcServerTest::SetUp();
    dir_ = std::filesystem::temp_directory_path() / "koncepcja-ipc-tape-seek";
    std::filesystem::create_directories(dir_);
    std::vector<char> const rom(0x8000, 0);
    FILE* f = fopen((dir_ / "cpc6128.rom").string().c_str(), "wb");
    ASSERT_NE(nullptr, f);
    ASSERT_EQ(rom.size(), fwrite(rom.data(), 1, rom.size(), f));
    ASSERT_EQ(0, fclose(f));
    saved_rom_path_ = CPC.rom_path;
    saved_model_ = CPC.model;
    saved_ram_ = CPC.ram_size;
    CPC.rom_path = dir_.string();
    CPC.model = 2;  // chROMFile[2] == "cpc6128.rom"
    CPC.ram_size = 128;
    started_ = subcycle_bridge_start();
    ASSERT_TRUE(started_);
    saved_tape_ = g_host_tape;
  }

  void TearDown() override {
    g_host_tape = saved_tape_;
    if (started_) subcycle_bridge_stop();
    CPC.rom_path = saved_rom_path_;
    CPC.model = saved_model_;
    CPC.ram_size = saved_ram_;
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
    IpcServerTest::TearDown();
  }

  std::filesystem::path dir_;
  std::string saved_rom_path_;
  unsigned int saved_model_ = 0;
  unsigned int saved_ram_ = 0;
  bool started_ = false;
  HostTapeView saved_tape_;
};

TEST_F(IpcServerBoardTest, TapeSeekWorksWithoutDevTools) {
  UiHostOverride const none(nullptr);
  g_host_tape.block_offsets.clear();
  EXPECT_EQ("ERR 409 no-tape\n", send_command("tape seek 0"));

  g_host_tape.block_offsets = {0, 1, 2};
  EXPECT_OK(send_command("tape seek 2"));
  EXPECT_EQ("ERR 400 block-out-of-range\n", send_command("tape seek 3"));
  EXPECT_EQ("ERR 400 block-out-of-range\n", send_command("tape seek -1"));
}

// An ejected tape has no blocks left to seek to.
TEST_F(IpcServerBoardTest, TapeEjectEmptiesTheBlockTable) {
  g_host_tape.block_offsets = {0};
  EXPECT_OK(send_command("tape seek 0"));
  EXPECT_OK(send_command("tape eject"));
  EXPECT_EQ("ERR 409 no-tape\n", send_command("tape seek 0"));
}

// beads-0ir.1: `hash frame` and `hash vram` hash the machine's own frame
// (RGB24, 768x272), copied through the KCPC gate, not the scaled host surface
// the frame runner blits into. The test binary has no back_surface at all, so
// the old `hash vram` answered ERR 503 no-surface here.
class IpcCanonicalFrameTest : public IpcServerTest {
 protected:
  void SetUp() override {
    IpcServerTest::SetUp();
    saved_paused_ = CPC.paused;
    saved_emu_paused_ = g_emu_paused.load();
    bridge_.emplace(rom());
    ASSERT_TRUE(bridge_->started());
    // The first frame after reset is a short warm-up; after it every frame
    // of this ROM is the same picture.
    for (int i = 0; i < 3; ++i)
      ASSERT_EQ(EmuFrameResult::kFrameComplete, emu_run_frame());
  }

  void TearDown() override {
    bridge_.reset();
    CPC.paused = saved_paused_;
    g_emu_paused.store(saved_emu_paused_);
    IpcServerTest::TearDown();
  }

  virtual std::vector<unsigned char> rom() const {
    return test_rom_red_border();
  }

  // Stopped the way cpc_pause() leaves it, without announcing anything.
  static void stop_machine() {
    CPC.paused = true;
    g_emu_paused.store(true);
  }

  // The CRC32 of the machine's frame as it stands, as `hash` prints it. Only
  // while no frame runs.
  static std::string machine_frame_crc() {
    const uint8_t* fb = subcycle_bridge_framebuffer();
    if (fb == nullptr) return "no-frame";
    uLong crc = crc32(0L, nullptr, 0);
    crc = crc32(crc, fb, static_cast<uInt>(kFrameBytes));
    char buf[16];
    snprintf(buf, sizeof(buf), "%08lX", crc);
    return buf;
  }

  // Waits until somebody has let the machine run (a frame step armed), so
  // the calling thread, standing in for the frame runner, can turn a frame.
  static bool wait_until_running() {
    auto const deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (g_emu_paused.load()) {
      if (std::chrono::steady_clock::now() >= deadline) return false;
      std::this_thread::yield();
    }
    return true;
  }

  // Turns the one frame of a frame step and ends the step the way the frame
  // loop does. Stood in for: in this binary the loop counts frame steps on a
  // server of its own, not on the one under test.
  static bool finish_frame_step() {
    if (!emu_headless_turn().has_value()) return false;
    if (!server.frame_step_tick(UINT64_MAX)) return false;
    stop_machine();
    server.notify_frame_step_done();
    return true;
  }

  // The crc32= field of a `hash frame` reply.
  static std::string reply_crc(const std::string& reply) {
    if (reply.rfind("OK crc32=", 0) != 0) return "bad-reply";
    return reply.substr(9, 8);
  }

  static constexpr size_t kFrameBytes =
      static_cast<size_t>(subcycle::kFbWidth) * subcycle::kFbHeight * 3;

  std::optional<TestBridgeRom> bridge_;
  bool saved_paused_ = false;
  bool saved_emu_paused_ = false;
};

TEST_F(IpcCanonicalFrameTest, HashFrameIsTheMachineFrame) {
  stop_machine();
  const uint8_t* fb = subcycle_bridge_framebuffer();
  ASSERT_NE(nullptr, fb);
  // Row 0, column 0 is border: the ROM painted it bright red, so the frame
  // being hashed is a real picture, not an empty buffer.
  EXPECT_GT(fb[0], 0xC0);
  EXPECT_LT(fb[1], 0x40);
  EXPECT_LT(fb[2], 0x40);

  std::string const crc = machine_frame_crc();
  std::string const reply = send_command("hash frame");
  EXPECT_EQ(0u, reply.rfind("OK crc32=" + crc + " frame=", 0)) << reply;
  EXPECT_NE(std::string::npos,
            reply.find(" paused=1 width=768 height=272 stride=2304 "
                       "format=rgb24\n"))
      << reply;
  // The old name answers the same hash, in its old one-field reply.
  EXPECT_EQ("OK crc32=" + crc + "\n", send_command("hash vram"));
}

// On a running machine the copy is taken by the frame runner between two
// frames: the reply says the machine was running, and it is the picture the
// machine shows once it stops.
TEST_F(IpcCanonicalFrameTest, HashFrameOfARunningMachineIsTakenBetweenFrames) {
  CPC.paused = false;
  g_emu_paused.store(false);
  std::atomic<bool> stop{false};
  std::atomic<unsigned> turns{0};
  std::thread runner([&] {
    while (!stop.load()) {
      if (emu_headless_turn())
        turns.fetch_add(1);
      else
        std::this_thread::yield();
    }
  });
  auto const deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (turns.load() < 3 && std::chrono::steady_clock::now() < deadline)
    std::this_thread::yield();
  std::string const reply = send_command("hash frame");
  unsigned const turns_before_stop = turns.load();
  stop.store(true);
  runner.join();
  ASSERT_GE(turns_before_stop, 3u) << "the runner turned no frames";

  EXPECT_EQ(0u, reply.rfind("OK crc32=" + machine_frame_crc() + " frame=", 0))
      << reply;
  EXPECT_NE(std::string::npos, reply.find(" paused=0 ")) << reply;
}

// A frame the GIF recording cannot copy is a failure, not a short recording:
// the machine goes away between frame 1 and frame 2 of 3, and the reply says
// so and how far the recording got, with no GIF written.
TEST_F(IpcCanonicalFrameTest, GifDumpThatLosesTheMachineSaysHowFarItGot) {
  stop_machine();
  std::filesystem::path const gif =
      std::filesystem::temp_directory_path() / "koncepcja-test-lost.gif";
  std::error_code ec;
  std::filesystem::remove(gif, ec);
  std::string reply;
  std::thread client(
      [&] { reply = send_command("frames dump " + gif.string() + " 3"); });
  // This thread is the frame runner: it turns frame 1 of the recording...
  bool const first_armed = wait_until_running();
  bool const first_ran = first_armed && finish_frame_step();
  // ...and before frame 2 runs, the machine is taken down and stopped.
  bool const second_armed = first_ran && wait_until_running();
  bridge_->stop();
  stop_machine();
  client.join();
  ASSERT_TRUE(first_armed && first_ran && second_armed) << reply;

  EXPECT_EQ("ERR 503 no-machine frames=1 of 3\n", reply);
  EXPECT_FALSE(std::filesystem::exists(gif));
  std::filesystem::remove(gif, ec);
}

TEST_F(IpcCanonicalFrameTest, GifDumpWithoutAMachineIsRefused) {
  stop_machine();
  bridge_->stop();
  EXPECT_EQ("ERR 503 no-machine\n",
            send_command("frames dump " +
                         (std::filesystem::temp_directory_path() /
                          "koncepcja-test-none.gif")
                             .string() +
                         " 1"));
}

// A `hash frame` that an IPC event runs is run by the frame runner inside its
// frame turn. It copies the frame there and then: through the gate it would
// wait for a boundary only this thread can reach, and stall the frame for the
// gate's fallback (250 ms) every time.
TEST_F(IpcCanonicalFrameTest, HashFrameInAnEventDoesNotStallTheFrame) {
  std::string const once = send_command("event once vbl=1 hash frame");
  std::string const every = send_command("event on vbl=1 hash frame");
  ASSERT_EQ(0u, once.rfind("OK id=", 0)) << once;
  ASSERT_EQ(0u, every.rfind("OK id=", 0)) << every;
  CPC.paused = false;
  g_emu_paused.store(false);
  constexpr int kTurns = 4;
  int turned = 0;
  auto const start = std::chrono::steady_clock::now();
  for (int i = 0; i < kTurns; ++i)
    if (emu_headless_turn().has_value()) ++turned;
  auto const took = std::chrono::steady_clock::now() - start;
  stop_machine();
  // The one-shot fired, so the events did run on these frames.
  EXPECT_EQ("ERR 404 event-not-found\n",
            send_command("event off " + once.substr(6)));
  EXPECT_EQ("OK\n", send_command("event off " + every.substr(6)));
  EXPECT_EQ(kTurns, turned);
  EXPECT_LT(took, std::chrono::milliseconds(800))
      << "a frame waited for its own boundary";
}

// beads-0ir.1: a copy of a running machine's frame is one whole frame, never
// rows of two. This ROM flips the border every frame, so a copy taken while
// the runner writes the next frame matches none of the frames it shows.
class IpcFlashingFrameTest : public IpcCanonicalFrameTest {
 protected:
  std::vector<unsigned char> rom() const override {
    return test_rom_flashing_border();
  }
};

TEST_F(IpcFlashingFrameTest, EveryCopyOfARunningMachineIsOneWholeFrame) {
  // The frames this machine shows, turned one by one on this thread.
  std::set<std::string> whole;
  std::string previous;
  for (int i = 0; i < 8; ++i) {
    ASSERT_EQ(EmuFrameResult::kFrameComplete, emu_run_frame());
    std::string const crc = machine_frame_crc();
    EXPECT_NE(previous, crc) << "frame " << i << " is the one before it";
    whole.insert(crc);
    previous = crc;
  }
  ASSERT_GE(whole.size(), 2u);

  CPC.paused = false;
  g_emu_paused.store(false);
  std::atomic<bool> stop{false};
  std::atomic<unsigned> turns{0};
  std::thread runner([&] {
    while (!stop.load()) {
      if (emu_headless_turn())
        turns.fetch_add(1);
      else
        std::this_thread::yield();
    }
  });
  std::vector<std::string> replies;
  for (int i = 0; i < 40; ++i) replies.push_back(send_command("hash frame"));
  stop.store(true);
  runner.join();
  // Read after the join: a frame answers its copy before it counts as turned.
  unsigned const turned = turns.load();
  ASSERT_GE(turned, 40u) << "the runner did not run beside the copies";

  std::set<std::string> seen;
  for (const std::string& reply : replies) {
    EXPECT_EQ(1u, whole.count(reply_crc(reply))) << "a torn copy: " << reply;
    EXPECT_NE(std::string::npos, reply.find(" paused=0 ")) << reply;
    seen.insert(reply_crc(reply));
  }
  // The copies caught the machine on both pictures: the frames really did
  // change under them.
  EXPECT_GE(seen.size(), 2u);
}

TEST_F(IpcServerTest, HashFrameWithoutAMachineIsRefused) {
  ASSERT_EQ(nullptr, subcycle_bridge_framebuffer());
  bool const saved_paused = CPC.paused;
  bool const saved_emu_paused = g_emu_paused.load();
  CPC.paused = true;
  g_emu_paused.store(true);
  EXPECT_EQ("ERR 503 no-machine\n", send_command("hash frame"));
  EXPECT_EQ("ERR 503 no-machine\n", send_command("hash vram"));
  CPC.paused = saved_paused;
  g_emu_paused.store(saved_emu_paused);
}

// beads-2hoi: `screenshot <path>` and the PNG series of `frames dump` save the
// machine's own frame, each row shown twice (768x544), copied through the
// KCPC gate like `hash frame`. Not the host surface: the frame runner blits
// into that beside the IPC thread (-H) or takes the published ring buffer
// back as its next target (GUI), so a running machine gave torn pictures.
namespace {

// The RGB24 frame a 768x544 screenshot shows, or empty when `path` is not
// such a PNG or an odd row is not the row above it.
std::vector<uint8_t> screenshot_frame(const std::filesystem::path& path) {
  png_image image{};
  image.version = PNG_IMAGE_VERSION;
  if (png_image_begin_read_from_file(&image, path.string().c_str()) == 0)
    return {};
  image.format = PNG_FORMAT_RGB;
  std::vector<uint8_t> rgb(PNG_IMAGE_SIZE(image));
  bool const read =
      png_image_finish_read(&image, nullptr, rgb.data(), 0, nullptr) != 0;
  if (!read || image.width != static_cast<png_uint_32>(subcycle::kFbWidth) ||
      image.height != static_cast<png_uint_32>(subcycle::kFbHeight * 2))
    return {};
  size_t const row = static_cast<size_t>(subcycle::kFbWidth) * 3;
  std::vector<uint8_t> frame(row * subcycle::kFbHeight);
  for (int y = 0; y < subcycle::kFbHeight; ++y) {
    const uint8_t* even = rgb.data() + (static_cast<size_t>(y) * 2 * row);
    if (!std::equal(even, even + row, even + row)) return {};
    std::copy(even, even + row, frame.data() + (static_cast<size_t>(y) * row));
  }
  return frame;
}

std::string frame_crc(const std::vector<uint8_t>& frame) {
  if (frame.empty()) return "not-a-screenshot";
  uLong crc = crc32(0L, nullptr, 0);
  crc = crc32(crc, frame.data(), static_cast<uInt>(frame.size()));
  char buf[16];
  snprintf(buf, sizeof(buf), "%08lX", crc);
  return buf;
}

std::filesystem::path shot_path(const char* name) {
  return std::filesystem::temp_directory_path() / name;
}

}  // namespace

TEST_F(IpcCanonicalFrameTest, ScreenshotIsTheMachineFrameRowsDoubled) {
  stop_machine();
  std::filesystem::path const png = shot_path("koncepcja-test-shot.png");
  std::error_code ec;
  std::filesystem::remove(png, ec);
  EXPECT_EQ("OK\n", send_command("screenshot " + png.string()));
  EXPECT_EQ(machine_frame_crc(), frame_crc(screenshot_frame(png)));
  std::filesystem::remove(png, ec);
}

TEST_F(IpcServerTest, ScreenshotWithoutAMachineIsRefused) {
  ASSERT_EQ(nullptr, subcycle_bridge_framebuffer());
  bool const saved_paused = CPC.paused;
  bool const saved_emu_paused = g_emu_paused.load();
  CPC.paused = true;
  g_emu_paused.store(true);
  std::filesystem::path const png = shot_path("koncepcja-test-none.png");
  EXPECT_EQ("ERR 503 no-machine\n", send_command("screenshot " + png.string()));
  EXPECT_FALSE(std::filesystem::exists(png));
  CPC.paused = saved_paused;
  g_emu_paused.store(saved_emu_paused);
}

// Each PNG of the series is the frame its step stopped on: this ROM flips the
// border every frame, so a picture of any other frame does not match.
TEST_F(IpcFlashingFrameTest, FramesDumpPngSeriesIsEachStepsFrame) {
  stop_machine();
  std::filesystem::path const dir =
      std::filesystem::temp_directory_path() / "koncepcja-test-series";
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::filesystem::create_directories(dir);
  std::string reply;
  std::thread client([&] {
    reply = send_command("frames dump " + (dir / "f_%d.png").string() + " 3");
  });
  // This thread is the frame runner: it turns each step's frame, and notes
  // the picture the machine stopped on.
  std::vector<std::string> stopped_on;
  for (int i = 0; i < 3; ++i) {
    if (!wait_until_running() || !finish_frame_step()) break;
    stopped_on.push_back(machine_frame_crc());
  }
  client.join();
  ASSERT_EQ(3u, stopped_on.size()) << reply;
  EXPECT_EQ("OK saved=3\n", reply);
  EXPECT_NE(stopped_on[0], stopped_on[1]);
  for (int i = 0; i < 3; ++i) {
    EXPECT_EQ(
        stopped_on[i],
        frame_crc(screenshot_frame(dir / ("f_" + std::to_string(i) + ".png"))))
        << "frame " << i;
  }
  std::filesystem::remove_all(dir, ec);
}

// A frame the series cannot copy fails the dump, as for the GIF: the machine
// goes away between frame 1 and frame 2 of 3.
TEST_F(IpcCanonicalFrameTest, FramesDumpPngThatLosesTheMachineSaysHowFarItGot) {
  stop_machine();
  std::filesystem::path const base = shot_path("koncepcja-test-lost");
  std::error_code ec;
  std::string reply;
  std::thread client(
      [&] { reply = send_command("frames dump " + base.string() + " 3"); });
  bool const first_armed = wait_until_running();
  bool const first_ran = first_armed && finish_frame_step();
  bool const second_armed = first_ran && wait_until_running();
  bridge_->stop();
  stop_machine();
  client.join();
  ASSERT_TRUE(first_armed && first_ran && second_armed) << reply;
  EXPECT_EQ("ERR 503 no-machine frames=1 of 3\n", reply);
  std::filesystem::remove(base.string() + "_0000.png", ec);
}

// A copy of a running machine's frame is one whole frame, never rows of two.
TEST_F(IpcFlashingFrameTest, ScreenshotOfARunningMachineIsOneWholeFrame) {
  std::set<std::string> whole;
  for (int i = 0; i < 4; ++i) {
    ASSERT_EQ(EmuFrameResult::kFrameComplete, emu_run_frame());
    whole.insert(machine_frame_crc());
  }
  ASSERT_GE(whole.size(), 2u);

  CPC.paused = false;
  g_emu_paused.store(false);
  std::atomic<bool> stop{false};
  std::atomic<unsigned> turns{0};
  std::thread runner([&] {
    while (!stop.load()) {
      if (emu_headless_turn())
        turns.fetch_add(1);
      else
        std::this_thread::yield();
    }
  });
  std::filesystem::path const png = shot_path("koncepcja-test-running.png");
  std::vector<std::string> shots;
  for (int i = 0; i < 12; ++i) {
    std::string const reply = send_command("screenshot " + png.string());
    shots.push_back(reply == "OK\n" ? frame_crc(screenshot_frame(png)) : reply);
  }
  stop.store(true);
  runner.join();
  // Read after the join: a frame answers its copy before it counts as turned.
  unsigned const turned = turns.load();
  ASSERT_GE(turned, 12u) << "the runner did not run beside the screenshots";
  // Which of the frames each one caught is up to timing: a steady two
  // frames per PNG catches the same one every time, so only wholeness is
  // asserted. That the frames change under the copies is shown above.
  for (const std::string& shot : shots)
    EXPECT_EQ(1u, whole.count(shot)) << "a torn screenshot: " << shot;
  std::error_code ec;
  std::filesystem::remove(png, ec);
}

// The text IPC's `disasm` output, byte for byte: the decoder grew a reader
// form for --connect (beads-3sp.6), and a normal instance's text is pinned.
TEST_F(IpcServerTest, DisasmTextIsUnchanged) {
  send_command("mem write 0x9000 CD05403E42DDCB7F061805");
  EXPECT_EQ(send_command("disasm 0x9000 4"),
            "OK\n"
            "9000:   cd0540 call $4005\n"
            "9003:     3e42 ld a,$42\n"
            "9005: ddcb7f06 rlc (ix+$7f)\n"
            "9009:     1805 jr $05  ; $9010\n");
}

// What `disasm export` writes assembles back in the same machine.
TEST_F(IpcServerTest, DisasmExportAssemblesBack) {
  send_command("mem write 0x9000 10FEDD7EFB18F9C9");
  std::string const reply = send_command("disasm export 0x9000 0x9007");
  ASSERT_EQ(0u, reply.find("OK\n")) << reply;
  EXPECT_NE(std::string::npos, reply.find("  djnz $9000 ")) << reply;
  EXPECT_NE(std::string::npos, reply.find("  jr $9000 ")) << reply;
  g_asm_source.set(reply.substr(3));
  send_command("mem fill 0x9000 8 00");
  EXPECT_EQ(0u, send_command("asm assemble").find("OK bytes=8 start=9000"));
  EXPECT_EQ(0u, send_command("mem read 0x9000 8").find("OK 10FEDD7EFB18F9C9"));
  g_asm_source.set("");
}

namespace {
std::string load_poke(const std::string& value_line) {
  auto const path =
      std::filesystem::temp_directory_path() / "koncepcja-ipc-poke-test.pok";
  {
    std::ofstream f(path);
    f << "NGame\nMLives\n" << value_line << "\n";
  }
  std::string const error = g_poke_manager.load(path.string());
  std::error_code ec;
  std::filesystem::remove(path, ec);
  return error;
}
}  // namespace

// The byte a poke saves is the one it replaces, not the ROM's over it.
TEST_F(IpcServerTest, PokeUnapplyPutsTheRamByteBackUnderARom) {
  ASSERT_EQ("", load_poke("Y 256 1 0"));
  std::vector<byte> rom(0x4000, 0x2F);
  byte* const saved = membank_read[0];
  membank_read[0] = rom.data();
  memory[0][0x100] = 0x55;
  EXPECT_EQ(0u, send_command("poke apply 0 0").find("OK applied 1"));
  EXPECT_EQ(0x01, memory[0][0x100]);
  EXPECT_EQ(0u, send_command("poke unapply 0 0").find("OK restored 1"));
  EXPECT_EQ(0x55, memory[0][0x100]);
  membank_read[0] = saved;
  g_poke_manager.clear();
}

TEST_F(IpcServerTest, PokeThatAsksForAValue) {
  ASSERT_EQ("", load_poke("Y 8 16384 256 0"));
  memory[1][0] = 0x55;
  EXPECT_NE(std::string::npos,
            send_command("poke list").find("[value-required]"));
  EXPECT_EQ(0u, send_command("poke apply 0 0").find("ERR 400 value-required"));
  EXPECT_NE(std::string::npos,
            send_command("poke apply 0 all").find("1 skipped"));
  EXPECT_EQ(0u, send_command("poke apply 0 0 256").find("ERR 400 value"));
  EXPECT_EQ(0u, send_command("poke apply 0 0 x").find("ERR 400 value"));
  EXPECT_EQ(0x55, memory[1][0]);
  EXPECT_EQ("OK applied 1 values\n", send_command("poke apply 0 0 9"));
  EXPECT_EQ(0x09, memory[1][0]);

  ASSERT_EQ("", load_poke("Y 16384 1 0"));
  EXPECT_EQ("ERR 400 this poke takes no value\n",
            send_command("poke apply 0 0 9"));
  g_poke_manager.clear();
}

// On Windows std::filesystem throws on a path that is not UTF-8; left alone,
// that would end the server thread and the emulator with it. Elsewhere the
// directory that is not there gives the error.
TEST_F(IpcServerTest, APathThatIsNotUtf8IsAnErrorReply) {
  std::string const path = "koncpc-no-such-dir/\xA3";
  std::string const saved_root = g_m4board.sd_root_path;
  std::string const saved_dir = g_m4board.current_dir;
  g_m4board.sd_root_path = path;
  g_m4board.current_dir = "/";
  bool const was_paused = CPC.paused;
  for (std::string const& command :
       {"disasm export 0x4000 0x4010 " + path, "sdisc load " + path,
        "plotter export " + path + ".svg", "disk put A " + path + ".bin",
        "load " + path + ".dsk", "m4 cd " + path, std::string("m4 ls")}) {
    EXPECT_EQ("ERR ", send_command(command).substr(0, 4)) << command;
    EXPECT_OK(send_command("ping"));
    EXPECT_EQ(was_paused, CPC.paused) << command;
  }
  g_m4board.sd_root_path = saved_root;
  g_m4board.current_dir = saved_dir;
}

namespace {
bool refused(const std::string& reply, const std::string& how) {
  return reply.rfind("ERR " + how, 0) == 0;
}

// A directory of its own, with a blank in its name, gone afterwards.
class SpacedDir {
 public:
  SpacedDir()
      : path_(std::filesystem::temp_directory_path() / "koncepcja ipc test") {
    std::filesystem::remove_all(path_);
    std::filesystem::create_directories(path_);
  }
  ~SpacedDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }
  std::string file(const std::string& name) const {
    return (path_ / name).string();
  }

 private:
  std::filesystem::path path_;
};
}  // namespace

TEST_F(IpcServerTest, AMistypedNumberIsRefusedWhateverItsPrefix) {
  for (char const* word : {"$BB5Q", "&80zz", "#4 000x", "0x40g0", "$"}) {
    std::string const command = std::string("bp add ") + word;
    EXPECT_TRUE(refused(send_command(command), "400")) << command;
  }
  EXPECT_EQ("OK count=0\n", send_command("bp list"));
  EXPECT_OK(send_command("bp add $BB5A"));
  EXPECT_NE(std::string::npos, send_command("bp list").find("BB5A"));
}

TEST_F(IpcServerTest, HexBytesAreCheckedBeforeAnythingIsWritten) {
  EXPECT_OK(send_command("mem write 0x4000 0xC3"));
  EXPECT_OK(send_command("mem fill 0x4001 2 0xFF"));
  EXPECT_EQ("OK C3FFFF\n", send_command("mem read 0x4000 3"));
  for (char const* command :
       {"mem write 0x4000 4G", "mem write 0x4000 11 2", "mem fill 0x4000 4 F",
        "mem find hex 0 0xFFFF C3 ZZ", "search hex C3 ZZ"}) {
    EXPECT_TRUE(refused(send_command(command), "400 bad-hex")) << command;
  }
  EXPECT_EQ("OK C3FFFF\n", send_command("mem read 0x4000 3"));
  // Every byte given counts, however they are spaced.
  EXPECT_EQ("OK 4000\n", send_command("mem find hex 0x4000 0x4010 C3 FFFF"));
  EXPECT_EQ("OK\n", send_command("mem find hex 0x4000 0x4010 C3 00"));
}

TEST_F(IpcServerTest, APassCountNeedsNoCondition) {
  EXPECT_OK(send_command("bp add 0x4000 pass 100"));
  EXPECT_NE(std::string::npos, send_command("bp list").find("pass 100"));
  EXPECT_OK(send_command("wp add 0x4000 1 rw pass 5"));
  EXPECT_NE(std::string::npos, send_command("wp list").find("pass 5"));
  for (char const* command :
       {"bp add 0x4100 pass", "bp add 0x4100 pass -1", "bp add 0x4100 if",
        "bp add 0x4100 when a=1", "wp add 0x4100 1 rw pass x"}) {
    EXPECT_TRUE(refused(send_command(command), "400")) << command;
  }
  EXPECT_NE(std::string::npos, send_command("bp list").find("count=1"));
  EXPECT_NE(std::string::npos, send_command("wp list").find("count=1"));
}

// `bp add` and `wp add` read their clauses by the same rules.
TEST_F(IpcServerTest, BreakpointAndWatchpointClausesFollowTheSameRules) {
  for (std::string const cmd : {"bp", "wp"}) {
    std::string const add = cmd + " add 0x4200 ";
    EXPECT_OK(send_command(add + "IF a = 1 PASS 3"));
    EXPECT_OK(send_command(add + "pass 4 if b = 2"));
    std::string const list = send_command(cmd + " list");
    EXPECT_NE(std::string::npos, list.find("count=2")) << list;
    EXPECT_NE(std::string::npos, list.find("[if a = 1][pass 3]")) << list;
    EXPECT_NE(std::string::npos, list.find("[if b = 2][pass 4]")) << list;
    EXPECT_EQ("ERR 400 bad-expr: empty condition\n", send_command(add + "if"));
    EXPECT_EQ("ERR 400 pass must be 0 or more\n",
              send_command(add + "pass -1"));
    EXPECT_EQ("ERR 400 unknown-word 'when'\n", send_command(add + "when a=1"));
    EXPECT_TRUE(refused(send_command(add + "if ("), "400 bad-expr"));
    EXPECT_EQ(list, send_command(cmd + " list"));
    EXPECT_OK(send_command(cmd + " clear"));
  }
}

// `iobp add` has no pass clause: "pass" is no word of its own, and inside a
// condition it is part of the expression.
TEST_F(IpcServerTest, PortBreakpointClausesHaveNoPassCount) {
  std::string const add = "iobp add BC00 ";
  EXPECT_OK(send_command(add + "FF00 OUT IF a = 1"));
  std::string const list = send_command("iobp list");
  EXPECT_NE(std::string::npos, list.find("BC00/FF00/out[if a = 1]")) << list;
  EXPECT_EQ("ERR 400 bad-expr: empty condition\n", send_command(add + "if"));
  EXPECT_EQ("ERR 400 unknown-word 'pass'\n", send_command(add + "pass 3"));
  EXPECT_TRUE(refused(send_command(add + "if a = 1 pass 3"), "400 bad-expr"));
  EXPECT_EQ(list, send_command("iobp list"));
  EXPECT_OK(send_command("iobp clear"));
}

TEST_F(IpcServerTest, WatchpointAndPortArgumentsAreNotGuessed) {
  for (char const* command :
       {"wp add 0x4000 0", "wp add 0x4000 65536", "wp add 0x4000 1z",
        "iobp add ZZXX", "iobp add BC00 0x10000",
        "iobp add BC00 FF00 sideways"}) {
    EXPECT_TRUE(refused(send_command(command), "400")) << command;
  }
  EXPECT_EQ("OK count=0\n", send_command("wp list"));
  EXPECT_OK(send_command("iobp add BC00 FF00"));
  EXPECT_NE(std::string::npos, send_command("iobp list").find("BC00/FF00"));
  EXPECT_OK(send_command("iobp clear"));
}

TEST_F(IpcServerTest, WaitPcNeedsAnAddress) {
  EXPECT_TRUE(refused(send_command("wait pc"), "400 usage"));
}

TEST_F(IpcServerTest, ATraceBufferSizeHasLimits) {
  for (char const* count : {"-1", "0", "16777217"}) {
    EXPECT_TRUE(refused(send_command(std::string("trace on ") + count), "400"))
        << count;
  }
  EXPECT_OK(send_command("trace on 100"));
  EXPECT_OK(send_command("trace off"));
}

TEST_F(IpcServerTest, AnEventThatWouldWaitForItsOwnFrameIsRefused) {
  for (char const* what :
       {"step 1", "step frame 1", "wait vbl 1", "input key A",
        "input chord SHIFT+A", "config save", "config apply"}) {
    EXPECT_TRUE(refused(send_command(std::string("event once vbl=1 ") + what),
                        "409 not-from-event"))
        << what;
  }
  EXPECT_TRUE(refused(send_command("event on vbl=0 ping"), "400"));
  EXPECT_EQ("OK count=0\n", send_command("event list"));
}

TEST_F(IpcServerTest, DiskNewDoesNotReplaceAFileUnasked) {
  SpacedDir const dir;
  std::string const disc = "\"" + dir.file("a.dsk") + "\"";
  EXPECT_OK(send_command("disk new " + disc));
  {
    std::ofstream(dir.file("a.dsk")) << "mine";
  }
  EXPECT_TRUE(refused(send_command("disk new " + disc), "409 file-exists"));
  EXPECT_EQ(4U, std::filesystem::file_size(dir.file("a.dsk")));
  EXPECT_OK(send_command("disk new " + disc + " data sector --force"));
  EXPECT_LT(100000U, std::filesystem::file_size(dir.file("a.dsk")));
}

TEST_F(IpcServerTest, ABadSectorArgumentLeavesTheMachineRunning) {
  cpc_resume();
  for (char const* command :
       {"disk sector read A zz 0 C1", "disk sector read A 0 0 XY",
        "disk sector write A 0 0 C1 1", "disk sector info A 0 q"}) {
    EXPECT_TRUE(refused(send_command(command), "400")) << command;
    EXPECT_FALSE(CPC.paused) << command;
  }
}

TEST_F(IpcServerTest, APathWithSpacesIsQuotedOrRefused) {
  SpacedDir const dir;
  std::string const path = dir.file("out file.asm");
  EXPECT_TRUE(refused(send_command("disasm export 0x4000 0x4010 " + path),
                      "400 too-many-words"));
  EXPECT_FALSE(std::filesystem::exists(path));
  EXPECT_OK(send_command("disasm export 0x4000 0x4010 \"" + path + "\""));
  EXPECT_TRUE(std::filesystem::exists(path));

  std::string const session = dir.file("my game.ksr");
  std::string const cut = session.substr(0, session.find(' '));
  for (const char* verb : {"record ", "play "}) {
    EXPECT_TRUE(refused(send_command(std::string("session ") + verb + session),
                        "400 too-many-words"));
  }
  EXPECT_FALSE(std::filesystem::exists(cut + ".sna"));
}

TEST_F(IpcServerTest, TheM4FolderMayBeQuotedOrNot) {
  std::string const before = g_m4board.sd_root_path;
  for (const char* typed : {"/x/My Games/sd", "\"/x/My Games/sd\""}) {
    EXPECT_OK(send_command(std::string("config set m4_sd_path ") + typed));
    EXPECT_EQ("/x/My Games/sd", g_m4board.sd_root_path.get()) << typed;
  }
  g_m4board.sd_root_path = before;
}

TEST_F(IpcServerTest, AssemblingAddsItsLabelsToTheSymbolsNotItsConstants) {
  SpacedDir const dir;
  std::ofstream(dir.file("names.asm"))
      << "Count equ 5\n org &4000\nMainLoop: ld a,Count\n ret\n";
  EXPECT_OK(send_command("asm load \"" + dir.file("names.asm") + "\""));
  EXPECT_OK(send_command("asm assemble"));
  EXPECT_EQ(0u, send_command("sym lookup 0x4000").find("OK MainLoop"));
  EXPECT_EQ(0u, send_command("sym lookup MAINLOOP").find("OK 4000"));
  std::string const list = send_command("sym list");
  EXPECT_EQ(0u, list.find("OK count=1\n")) << list;
  EXPECT_OK(send_command("sym del MAINLOOP"));
  EXPECT_EQ(0u, send_command("sym list").find("OK count=0\n"));
  g_asm_source.set("");
}

TEST_F(IpcServerTest, AnAsmSearchMayHoldSeveralWildcards) {
  EXPECT_OK(send_command("mem write 0x4000 3A3412"));  // ld a,($1234)
  std::string const both = send_command("mem find asm 0x4000 0x4000 ld *(*)");
  EXPECT_EQ("OK 4000\n", both);
  EXPECT_EQ("OK 4000\n", send_command("mem find asm 0x4000 0x4000 ld a,*"));
  EXPECT_EQ("OK\n", send_command("mem find asm 0x4000 0x4000 ld *,hl"));
}

TEST_F(IpcServerTest, ASymbolFileMustBeAFile) {
  SpacedDir const dir;
  std::string const folder = dir.file("folder.sym");
  std::filesystem::create_directories(folder);
  EXPECT_TRUE(
      refused(send_command("sym load \"" + folder + "\""), "400 not-a-file"));
}

#ifndef _WIN32
// Opening a pipe waits for the other end, which never comes here.
TEST_F(IpcServerTest, ANamedPipeIsNeitherReadNorWritten) {
  SpacedDir const dir;
  std::string const pipe = dir.file("pipe");
  ASSERT_EQ(0, mkfifo(pipe.c_str(), 0600));
  EXPECT_TRUE(
      refused(send_command("sym load \"" + pipe + "\""), "400 not-a-file"));
  EXPECT_TRUE(refused(send_command("snapshot save \"" + pipe + "\""),
                      "500 snapshot-save"));
  kcpc::Stamp stamp;
  std::string message;
  EXPECT_EQ(kcpc::Status::kBadPayload,
            kcpc_host_snapshot_save(pipe, stamp, message));
  EXPECT_EQ("the path is not a file", message);
}
#endif

TEST_F(IpcServerTest, AGifDelayOutsideTheFormatIsRefused) {
  for (std::string const delay : {"0", "-1", "65536"}) {
    std::string const reply = send_command("frames dump x.gif 1 " + delay);
    EXPECT_TRUE(refused(reply, "400 delay")) << delay << ": " << reply;
  }
}

TEST_F(IpcServerTest, ALongNameDoesNotCutAReplyShort) {
  std::string const label(200, 'x');
  SpacedDir const dir;
  {
    std::ofstream(dir.file("long.asm")) << " org &4000\n" << label << " nop\n";
  }
  EXPECT_OK(send_command("asm load \"" + dir.file("long.asm") + "\""));
  EXPECT_OK(send_command("asm assemble"));
  std::string const reply = send_command("asm symbols");
  EXPECT_NE(std::string::npos, reply.find("=4000")) << reply;
}

TEST_F(IpcServerTest, ARomShorterThan16KIsFittedAndALongerOneRefused) {
  SpacedDir const dir;
  auto const write_rom = [&](const std::string& name, std::size_t size) {
    std::string image(size, '\0');
    image[0] = 1;
    image[1] = 7;
    std::ofstream(dir.file(name), std::ios::binary) << image;
    return "\"" + dir.file(name) + "\"";
  };
  std::string const short_rom = write_rom("small.rom", 8192);
  std::string const big = write_rom("big.rom", 16385);
  EXPECT_TRUE(refused(send_command("rom load 13 " + big), "400 rom-too-big"));
  EXPECT_OK(send_command("rom load 13 " + short_rom));
  std::string const info = send_command("rom info 13");
  EXPECT_NE(std::string::npos, info.find("path=" + dir.file("small.rom")))
      << info;
  EXPECT_OK(send_command("rom unload 13"));
}
