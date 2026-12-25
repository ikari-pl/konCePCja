/* konCePCja - Amstrad CPC Emulator
   M4 Board - Virtual filesystem expansion

   Command/response protocol via I/O ports:
   - OUT &FE00: accumulate command bytes
   - OUT &FC00: execute accumulated command
   - Response written to ROM overlay at &E800

   Virtual SD card is backed by a host directory.
*/

#pragma once

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "types.h"

struct t_drive;

// A string the machine, the UI and the IPC and HTTP threads share. Readers get
// a copy, so none of them holds a reference into a value another one replaces.
class SharedString {
 public:
  SharedString() = default;
  explicit SharedString(std::string value) : value_(std::move(value)) {}
  SharedString(const SharedString&) = delete;
  SharedString& operator=(const SharedString&) = delete;
  SharedString& operator=(std::string value) {
    std::scoped_lock const lock(mutex_);
    value_.swap(value);
    return *this;
  }
  std::string get() const {
    std::scoped_lock const lock(mutex_);
    return value_;
  }
  // NOLINTNEXTLINE(google-explicit-constructor): it stands in for a string
  operator std::string() const { return get(); }
  bool empty() const {
    std::scoped_lock const lock(mutex_);
    return value_.empty();
  }
  void clear() { *this = std::string(); }

 private:
  mutable std::mutex mutex_;
  std::string value_;
};

struct M4Board {
  bool enabled = false;  // the I/O dispatcher reads it through a pointer
  // |M4ROMOFF: the ROM stays out until the machine is built again. Not a
  // setting, unlike `enabled`.
  bool rom_off = false;
  std::atomic<bool> network_enabled{true};  // |WIFI,0 / |WIFI,1 toggle
  // Let CPC programs reach servers on this computer (127.0.0.1). Off: such
  // servers, our own IPC included, let in anyone who can.
  bool allow_loopback = false;
  SharedString sd_root_path;  // host directory = virtual SD
  // Always starts and ends with '/'.
  SharedString current_dir{"/"};

  // Command state machine
  std::vector<uint8_t> cmd_buf;  // accumulates OUT bytes
  bool cmd_pending = false;

  // Response buffer (written to ROM overlay at &E800)
  // The size of the M4 Device's window (M4_RESPONSE_SIZE in hw/m4.h). It must
  // hold the 0x800 bytes the ROM asks for at a time, plus C_READ2's 8 in front.
  static constexpr int RESPONSE_SIZE = 0xA00;
  uint8_t response[RESPONSE_SIZE] = {};
  int response_len = 0;

  // Open files by descriptor: 1 reads and 2 writes, as in AMSDOS; the ten from
  // FIRST_REAL_FILE are C_OPEN's "real mode". 0 is never given out.
  static constexpr int FIRST_REAL_FILE = 3;
  static constexpr int MAX_FILES = 13;
  std::atomic<FILE*> open_files[MAX_FILES] = {};

  // ROM slot and auto-load tracking
  int rom_slot = 6;
  bool rom_auto_loaded = false;  // true if we loaded the ROM (vs. user)

  // Config buffer — mirrors ROM data area at offset 0x3400
  // Populated by C_CONFIG commands from the M4 ROM init code
  static constexpr int CONFIG_SIZE = 128;
  uint8_t config_buf[CONFIG_SIZE] = {};

  // Directory listing state — the ROM calls C_READDIR once per entry
  struct DirEntry {
    std::string name;  // original filename
    bool is_dir;
    uint32_t size;  // file size in bytes
  };
  std::vector<DirEntry> dir_entries;
  size_t dir_index = 0;
  bool dir_ready = false;  // dir_entries is a listing, even when it is empty

  // ── Container browsing (cd into DSK/CPR files) ──
  // The real M4 firmware lets users |cd,"game.dsk" to browse a DSK image
  // as a virtual directory. Files inside can be listed and loaded.
  enum class ContainerType : std::uint8_t { NONE, DSK };
  ContainerType container_type = ContainerType::NONE;
  std::string container_host_path;  // host path of the opened container file
  std::string
      container_parent_dir;  // current_dir before entering the container
  t_drive* container_drive = nullptr;  // parsed DSK image (heap-allocated)

  // ── TCP socket bridging (v1.0.9+ protocol) ──
  // The real M4 firmware exposes raw TCP sockets via the ESP8266.
  // We bridge these to host sockets so CPC software (IRC clients, etc.)
  // can make real TCP connections through the emulator.
  // The CPC numbers them 1-4; 0 stays unused, its record is C_NETHOSTIP's.
  static constexpr int MAX_SOCKETS = 5;
#ifdef _WIN32
  using socket_t = uintptr_t;  // SOCKET is UINT_PTR on Windows
  static constexpr socket_t INVALID_SOCK = ~static_cast<socket_t>(0);
#else
  using socket_t = int;
  static constexpr socket_t INVALID_SOCK = -1;
#endif
  socket_t sockets[MAX_SOCKETS] = {INVALID_SOCK, INVALID_SOCK, INVALID_SOCK,
                                   INVALID_SOCK, INVALID_SOCK};
  // What the CPC reads about each at &FE00, 16 bytes a record.
  struct SocketInfo {
    uint8_t status = 0;
    uint8_t last_cmd = 0;
    uint16_t received = 0;  // bytes C_NETRECV would find
    uint32_t ip = 0;        // the peer, or the lookup's result; first octet on
    uint16_t port = 0;      // top
    bool connected = false;
    bool listening = false;
    // What the host's socket had no room for yet, of a C_NETSEND that was
    // answered OK. The status says "sending" until it is gone.
    std::vector<uint8_t> unsent;
  };
  SocketInfo sock_info[MAX_SOCKETS];
  static constexpr int SOCKINFO_SIZE = 16 * MAX_SOCKETS;

  // C_HTTPGETMEM's buffer: it outlives the command, C_COPYBUF reads it.
  static constexpr size_t DOWNLOAD_SIZE = 0x4000;
  std::vector<uint8_t> download;

  // Activity tracking for UI display
  int activity_frames = 0;  // countdown timer for LED (frames at 50fps)
  enum class LastOp : std::uint8_t {
    NONE,
    READ,
    WRITE,
    DIR,
    CMD
  } last_op = LastOp::NONE;
  std::string last_filename;      // last opened file (for display)
  std::atomic<int> cmd_count{0};  // total commands processed
};

extern M4Board g_m4board;

// The file name as the card shows it, or "" for one the host cannot give in
// our code page (Windows only): that one file has no name on the card.
std::string m4_host_name(const std::filesystem::path& path);

// A place on the virtual SD card.
struct M4SdPath {
  std::filesystem::path host;  // canonical host path
  std::string sd;              // from the card's root: "/" or "/games/demo.bin"
  std::string sd_dir() const { return sd == "/" ? sd : sd + "/"; }
};

// The check that keeps the CPC, the web server and the IPC inside the SD
// folder: every path one of them is given goes through here. `path` counts
// from the card's root when it starts with '/', from `dir` otherwise. Nothing
// when there is no SD folder, or when the path leaves it: through "..", a
// symbolic link, or a drive or network share of its own. The last two are
// refused before the host file system is asked about them. Throws
// std::system_error where the file system does (a name that is not UTF-8 on
// Windows, too many links).
std::optional<M4SdPath> m4_sd_resolve(const std::string& path,
                                      const std::string& dir = "/");

enum class M4CdResult : std::uint8_t {
  Ok,
  NoSdPath,
  Outside,        // the path leaves the SD folder
  NotADirectory,  // neither a directory nor a disc image
  BadImage,       // a disc image that does not load
  InImage,        // inside a disc image only "/" and ".." lead anywhere
  HostError,      // the host file system failed; `error` says how
};

// Changes the board's directory: the one implementation behind the CPC's |CD,
// IPC `m4 cd` and the web interface. "/" and ".." leave a disc image, the name
// of a .dsk enters it. Call it from the frame runner, or with the machine held
// still (cpc_with_machine_held()): the board's commands use the same state.
M4CdResult m4board_change_dir(const std::string& path, std::string& error);

void m4board_reset();
void m4board_cleanup();
void m4board_data_out(byte val);
void m4board_execute();

// A download outlives m4board_execute(): m4board_busy() is then true and
// response_len 0, until m4board_poll() returns true, once, with the answer in
// `response`. m4board_reset() and m4board_cleanup() drop it.
bool m4board_busy();
bool m4board_poll();

// Look at every socket and the name lookup, and write their records as the CPC
// reads them at &FE00. Never waits.
void m4board_socket_info(uint8_t out[M4Board::SOCKINFO_SIZE]);

// True once after |M4ROMOFF: the main thread then resets the CPC.
bool m4board_take_reset_request();

// Write response into upper ROM overlay memory at given base
void m4board_write_response(byte* rom_base);

// Auto-load M4 ROM into the configured slot (called by emulator_init)
// rom_map: the memmap_ROM[] array, rom_path: CPC.rom_path, resources_path:
// CPC.resources_path
// Resolve the M4 board ROM, or "" when it is not present. THE single source of
// where that ROM lives: the host loader and the sub-cycle bridge both call
// this. They used to keep separate lists, and the bridge's list named a file
// this project does not ship ("m4.rom"), so the M4 Device was never fitted
// while the ROMs dialog happily showed the board as present.
std::string m4board_find_rom(const std::string& rom_path,
                             const std::string& resources_path);

void m4board_load_rom(byte** rom_map, const std::string& rom_path,
                      const std::string& resources_path);

// Unload M4 ROM if we auto-loaded it (called by emulator_shutdown)
void m4board_unload_rom(byte** rom_map);

// I/O dispatch registration
void m4board_register_io();
