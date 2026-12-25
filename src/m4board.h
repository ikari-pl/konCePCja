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
  std::atomic<bool> network_enabled{true};  // |WIFI,0 / |WIFI,1 toggle
  SharedString sd_root_path;                // host directory = virtual SD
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

  // File handles (up to 4 concurrent)
  std::atomic<FILE*> open_files[4] = {};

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
  static constexpr int MAX_SOCKETS = 4;
#ifdef _WIN32
  using socket_t = uintptr_t;  // SOCKET is UINT_PTR on Windows
  static constexpr socket_t INVALID_SOCK = ~static_cast<socket_t>(0);
#else
  using socket_t = int;
  static constexpr socket_t INVALID_SOCK = -1;
#endif
  socket_t sockets[MAX_SOCKETS] = {INVALID_SOCK, INVALID_SOCK, INVALID_SOCK,
                                   INVALID_SOCK};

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
  NotADirectory,  // neither a directory nor, if allowed, a disc image
  BadImage,       // a disc image that does not load
  InImage,        // inside a disc image only "/" and ".." lead anywhere
  HostError,      // the host file system failed; `error` says how
};

// Changes the board's directory, as |CD does. `enter_images`: a .dsk counts as
// a directory. Call it from the frame runner, or with the machine held still
// (cpc_with_machine_held()): the board's commands use the same state.
M4CdResult m4board_change_dir(const std::string& path, bool enter_images,
                              std::string& error);

void m4board_reset();
void m4board_cleanup();
void m4board_data_out(byte val);
void m4board_execute();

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
