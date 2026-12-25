#include "m4board.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <string>
#include <system_error>

#include "disk_file_editor.h"
#include "hw/m4.h"
#include "hw_views.h"
#include "koncepcja.h"
#include "log.h"
#include "m4board_http.h"
#include "z80_view.h"

// Upper-ROM bank table owned by the memory subsystem (kon_cpc_ja.cpp).
// Declared once at file scope so every M4 command handler can index it.
extern byte* memmap_ROM[];
extern t_CPC CPC;
extern dword dwMF2Flags;
#ifdef _WIN32
/* clang-format off */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
/* clang-format on */
#ifdef _MSC_VER
#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "ws2_32.lib")
#endif
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#ifdef HAS_LIBCURL
#include <curl/curl.h>
#endif

// Forward declarations from slotshandler.cpp
int dsk_load(const std::string& filename, t_drive* drive);
void dsk_eject(t_drive* drive);

M4Board g_m4board;

// M4 command codes (from m4cmds.i)
static constexpr uint16_t C_OPEN = 0x4301;
static constexpr uint16_t C_READ = 0x4302;
static constexpr uint16_t C_WRITE = 0x4303;
static constexpr uint16_t C_CLOSE = 0x4304;
static constexpr uint16_t C_SEEK = 0x4305;
static constexpr uint16_t C_READDIR = 0x4306;
static constexpr uint16_t C_CD = 0x4308;
static constexpr uint16_t C_ERASEFILE = 0x430E;
static constexpr uint16_t C_RENAME = 0x430F;
static constexpr uint16_t C_MAKEDIR = 0x4310;
static constexpr uint16_t C_FSIZE = 0x4311;
static constexpr uint16_t C_EOF = 0x4307;
static constexpr uint16_t C_FREE = 0x4309;
static constexpr uint16_t C_FTELL = 0x430A;
static constexpr uint16_t C_GETPATH = 0x4313;
static constexpr uint16_t C_HTTPGET = 0x4320;
static constexpr uint16_t C_DIRSETARGS = 0x4325;
static constexpr uint16_t C_VERSION = 0x4326;
static constexpr uint16_t C_READSECTOR = 0x430B;
static constexpr uint16_t C_READ2 = 0x4312;
static constexpr uint16_t C_FSTAT = 0x4316;
static constexpr uint16_t C_WRITE2 = 0x431B;
static constexpr uint16_t C_WRITESECTOR = 0x430C;
static constexpr uint16_t C_FORMATTRACK = 0x430D;
static constexpr uint16_t C_SDREAD = 0x4314;
static constexpr uint16_t C_SDWRITE = 0x4315;
static constexpr uint16_t C_SETNETWORK = 0x4321;
static constexpr uint16_t C_M4OFF = 0x4322;
static constexpr uint16_t C_NETSTAT = 0x4323;
static constexpr uint16_t C_TIME = 0x4324;
static constexpr uint16_t C_HTTPGETMEM = 0x4328;
static constexpr uint16_t C_ROMSUPDATE = 0x432B;
static constexpr uint16_t C_NETSOCKET = 0x4331;
static constexpr uint16_t C_NETCONNECT = 0x4332;
static constexpr uint16_t C_NETCLOSE = 0x4333;
static constexpr uint16_t C_NETSEND = 0x4334;
static constexpr uint16_t C_NETRECV = 0x4335;
static constexpr uint16_t C_NETHOSTIP = 0x4336;
static constexpr uint16_t C_NMI = 0x431D;
static constexpr uint16_t C_UPGRADE = 0x4327;
static constexpr uint16_t C_COPYBUF = 0x4329;
static constexpr uint16_t C_COPYFILE = 0x432A;
static constexpr uint16_t C_NETRSSI = 0x4337;
static constexpr uint16_t C_NETBIND = 0x4338;
static constexpr uint16_t C_NETLISTEN = 0x4339;
static constexpr uint16_t C_NETACCEPT = 0x433A;
static constexpr uint16_t C_GETNETWORK = 0x433B;
static constexpr uint16_t C_WIFIPOW = 0x433C;
static constexpr uint16_t C_ROMLOW = 0x433D;
static constexpr uint16_t C_ROMCP = 0x43FC;
static constexpr uint16_t C_ROMWRITE = 0x43FD;
static constexpr uint16_t C_CONFIG = 0x43FE;

// The Device serves the whole answer, so it must be as large as our buffer.
static_assert(M4Board::RESPONSE_SIZE == M4_RESPONSE_SIZE);

// Response status codes
static constexpr uint8_t M4_OK = 0x00;
static constexpr uint8_t M4_ERROR = 0xFF;

#ifdef _WIN32
// One-time Winsock initialisation for socket-based commands.
static bool ensure_winsock_init() {
  static bool ok = false;
  static bool tried = false;
  if (tried) return ok;
  tried = true;
  WSADATA wsa;
  int err = WSAStartup(MAKEWORD(2, 2), &wsa);
  if (err != 0) {
    LOG_ERROR("M4: WSAStartup failed with error " << err);
    return false;
  }
  ok = true;
  return true;
}
#endif

// ── Path Safety ─────────────────────────────────

namespace {
std::string upper(std::string s) {
  for (auto& c : s)
    c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
  return s;
}

// "" for a name the host cannot give in our code page (Windows only): that one
// file has no name on the card.
std::string host_name(const std::filesystem::path& path) {
  try {
    return path.filename().string();
  } catch (const std::system_error&) {
    return "";
  }
}

// Whether `path` is `root` or below it (compared by component).
bool is_inside(const std::filesystem::path& path,
               const std::filesystem::path& root) {
  auto const rel =
      path.lexically_normal().lexically_relative(root.lexically_normal());
  return !rel.empty() && *rel.begin() != "..";
}

// The card is FAT, where case does not matter, but the host's file system may
// tell names apart by it: spell every component below `root` as the disc does.
std::filesystem::path match_case(const std::filesystem::path& path,
                                 const std::filesystem::path& root) {
  std::filesystem::path out = root;
  for (const auto& part :
       path.lexically_normal().lexically_relative(root.lexically_normal())) {
    if (part.empty() || part == ".") continue;
    std::error_code ec;
    std::filesystem::path found = out / part;
    if (!std::filesystem::exists(found, ec)) {
      std::string const wanted = upper(part.string());
      for (std::filesystem::directory_iterator it(out, ec), end;
           !ec && it != end; it.increment(ec)) {
        if (upper(host_name(it->path())) == wanted) {
          found = it->path();
          break;
        }
      }
    }
    out = std::move(found);
  }
  return out;
}

std::string resolve_path(const std::string& rel_path) {
  // Build full path from SD root + current dir + relative path
  std::string const base = g_m4board.sd_root_path;
  if (base.empty()) return "";

  std::string full;
  if (!rel_path.empty() && rel_path[0] == '/') {
    full = base + rel_path;
  } else {
    full = base + g_m4board.current_dir;
    if (full.back() != '/') full += '/';
    full += rel_path;
  }

  // Resolve and verify it's within sd_root_path (component-aware check)
  try {
    auto const root = std::filesystem::weakly_canonical(base);
    auto canonical = std::filesystem::weakly_canonical(full);
    if (is_inside(canonical, root)) {
      // Again after the case is settled: the name found can be a link.
      canonical =
          std::filesystem::weakly_canonical(match_case(canonical, root));
      if (is_inside(canonical, root)) return canonical.string();
    }
    LOG_ERROR("M4: path traversal blocked: " << full);
    return "";
  } catch (const std::system_error& e) {  // on Windows also: name not UTF-8
    LOG_ERROR("M4: " << e.what());
    return "";
  }
}
}  // namespace

namespace {
std::string extract_string(const std::vector<uint8_t>& buf, size_t offset) {
  std::string s;
  for (size_t i = offset; i < buf.size() && buf[i] != 0; i++) {
    s += static_cast<char>(buf[i]);
  }
  return s;
}
}  // namespace

namespace {
// Case-insensitive match of `name` against a pattern with * and ?.
bool wildcard_match(const std::string& pattern, const std::string& name) {
  std::string const p = upper(pattern);
  std::string const n = upper(name);
  size_t pi = 0;
  size_t ni = 0;
  size_t star = std::string::npos;  // last * seen, and where it matched up to
  size_t star_n = 0;
  while (ni < n.size()) {
    if (pi < p.size() && p[pi] == '*') {
      star = pi++;
      star_n = ni;
    } else if (pi < p.size() && (p[pi] == '?' || p[pi] == n[ni])) {
      pi++;
      ni++;
    } else if (star != std::string::npos) {
      pi = star + 1;
      ni = ++star_n;
    } else {
      return false;
    }
  }
  while (pi < p.size() && p[pi] == '*') pi++;
  return pi == p.size();
}

// "games/*.dsk" as the folder "games/" and the pattern "*.dsk".
void split_pattern(const std::string& arg, std::string& folder,
                   std::string& pattern) {
  size_t const slash = arg.rfind('/');
  size_t const leaf = slash == std::string::npos ? 0 : slash + 1;
  folder = arg.substr(0, leaf);
  pattern = arg.substr(leaf);
}

bool has_wildcard(const std::string& s) {
  return s.find_first_of("*?") != std::string::npos;
}
}  // namespace

// ── Response Helpers ────────────────────────────
// Real M4 firmware response format: [status, len_lo, len_hi, data...]
// The ROM reads command-specific data from rom_response+3 (offset 3).
// For simple success: response[3] = 0. For errors: response[3] = 0xFF.

namespace {
void respond_ok() {
  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  g_m4board.response[3] = 0;  // command-level success
  g_m4board.response_len = 4;
}
}  // namespace

namespace {
void respond_error(const char* msg = nullptr) {
  g_m4board.response[0] = M4_ERROR;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  g_m4board.response[3] = 0xFF;  // command-level error marker
  if (msg) {
    size_t len = strlen(msg);
    size_t const max = static_cast<size_t>(M4Board::RESPONSE_SIZE - 5);
    len = std::min(len, max);
    memcpy(g_m4board.response + 4, msg, len);
    g_m4board.response[4 + len] = 0;
    g_m4board.response_len = static_cast<int>(5 + len);
  } else {
    g_m4board.response_len = 4;
  }
}
}  // namespace

// Error response with FatFs error code at response[4].
// The M4 ROM's fopen translates via ff_error_map[code] → CPC error.
//   0 = FR_OK, 4 = FR_NO_FILE, 5 = FR_NO_PATH, 8 = FR_EXIST, 255 = raw
namespace {
void respond_error_code(uint8_t code) {
  g_m4board.response[0] = M4_ERROR;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  g_m4board.response[3] = 0xFF;
  g_m4board.response[4] = code;
  g_m4board.response_len = 5;
}
}  // namespace

// ── Container Helpers ───────────────────────────

namespace {
void container_exit() {
  if (g_m4board.container_drive) {
    dsk_eject(g_m4board.container_drive);
    delete g_m4board.container_drive;
    g_m4board.container_drive = nullptr;
  }
  g_m4board.current_dir = g_m4board.container_parent_dir;
  g_m4board.container_parent_dir.clear();
  g_m4board.container_host_path.clear();
  g_m4board.container_type = M4Board::ContainerType::NONE;
}
}  // namespace

namespace {
bool container_enter_dsk(const std::string& host_path,
                         const std::string& parent_dir) {
  auto* drive = new t_drive{};
  int const rc = dsk_load(host_path, drive);
  if (rc != 0) {
    delete drive;
    return false;
  }
  g_m4board.container_drive = drive;
  g_m4board.container_type = M4Board::ContainerType::DSK;
  g_m4board.container_host_path = host_path;
  g_m4board.container_parent_dir = parent_dir;
  // current_dir shows the container filename as a virtual directory
  auto fname = std::filesystem::path(host_path).filename().string();
  g_m4board.current_dir = parent_dir + fname + "/";
  return true;
}
}  // namespace

namespace {
bool in_container() {
  return g_m4board.container_type != M4Board::ContainerType::NONE;
}
}  // namespace

// ── Command Handlers ────────────────────────────

namespace {
void cmd_version() {
  const char* ver = "M4 konCePCja v1.0";
  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  size_t const len = strlen(ver);
  memcpy(g_m4board.response + 3, ver, len);
  g_m4board.response[3 + len] = 0;
  g_m4board.response_len = static_cast<int>(4 + len);
}
}  // namespace

namespace {
void cmd_cd() {
  std::string const path = extract_string(g_m4board.cmd_buf, 3);

  // cd "/" — go to root, exit any container
  if (path == "/") {
    if (in_container()) container_exit();
    g_m4board.current_dir = "/";
    respond_ok();
    return;
  }

  // cd ".." from inside a container — exit the container
  if ((path == ".." || path == "../") && in_container()) {
    container_exit();
    respond_ok();
    return;
  }

  // Can't navigate further inside a container (no subdirectories in DSK)
  if (in_container()) {
    respond_error("Not a directory");
    return;
  }

  std::string const resolved = resolve_path(path);
  if (resolved.empty()) {
    respond_error("Invalid path");
    return;
  }

  try {
    if (std::filesystem::is_directory(resolved)) {
      auto root_canonical =
          std::filesystem::weakly_canonical(g_m4board.sd_root_path);
      auto rel =
          std::filesystem::path(resolved).lexically_normal().lexically_relative(
              root_canonical.lexically_normal());
      std::string rel_str;
      if (rel == ".") {
        rel_str = "/";
      } else {
        rel_str = "/" + rel.generic_string();
        if (rel_str.back() != '/') rel_str += '/';
      }
      g_m4board.current_dir = rel_str;
      respond_ok();
    } else {
      // Check if it's a DSK file — enter as container
      //
      // clang-tidy FP — variable is mutated
      // (out-param/compound-assign/loop/reference)
      // NOLINTNEXTLINE(misc-const-correctness,performance-unnecessary-copy-initialization)
      std::string lower = path;
      for (auto& c : lower)
        c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
      if (lower.size() >= 4 && lower.substr(lower.size() - 4) == ".dsk") {
        if (container_enter_dsk(resolved, g_m4board.current_dir)) {
          respond_ok();
        } else {
          respond_error("Cannot open DSK");
        }
      } else {
        respond_error("Not a directory");
      }
    }
  } catch (const std::system_error& e) {  // on Windows also: name not UTF-8
    LOG_ERROR("M4: " << e.what());
    respond_error(e.what());
  }
}
}  // namespace

// Populate the directory entry cache (called by C_DIRSETARGS or on first
// C_READDIR). `arg` is |DIR's: a folder, a pattern, both ("games/*.dsk") or
// nothing for all of the current directory.
namespace {
void dir_populate(const std::string& arg) {
  g_m4board.dir_entries.clear();
  g_m4board.dir_index = 0;
  g_m4board.dir_ready = true;

  std::string folder;
  std::string pattern;
  split_pattern(arg, folder, pattern);

  // Inside a DSK container — list CP/M directory entries
  if (in_container() && g_m4board.container_drive) {
    // clang-tidy FP — variable is mutated
    // (out-param/compound-assign/loop/reference)
    // NOLINTNEXTLINE(misc-const-correctness)
    std::string err;
    auto files = disk_list_files(g_m4board.container_drive, err);
    if (!err.empty()) {
      LOG_ERROR("M4: container dir_populate: " << err);
      return;
    }
    for (const auto& f : files) {
      if (pattern.empty() || wildcard_match(pattern, f.display_name))
        g_m4board.dir_entries.push_back({f.display_name, false, f.size_bytes});
    }
    return;
  }

  std::string resolved = resolve_path(folder);
  std::error_code ec;
  if (!pattern.empty() && !has_wildcard(pattern)) {
    std::string const whole = resolve_path(arg);
    if (!whole.empty() && std::filesystem::is_directory(whole, ec)) {
      resolved = whole;
      pattern.clear();
    }
  }
  if (resolved.empty()) return;

  try {
    for (auto& entry : std::filesystem::directory_iterator(resolved)) {
      std::string const name = host_name(entry.path());
      if (name.empty() || name[0] == '.') continue;  // skip dotfiles
      if (!pattern.empty() && !wildcard_match(pattern, name)) continue;
      bool const is_dir = entry.is_directory(ec);
      uint32_t fsize = 0;
      if (!is_dir) {
        auto const bytes = entry.file_size(ec);
        if (!ec) fsize = static_cast<uint32_t>(bytes);
      }
      g_m4board.dir_entries.push_back({name, is_dir, fsize});
    }
  } catch (const std::filesystem::filesystem_error& e) {
    LOG_ERROR("M4: " << e.what());
  }
}
}  // namespace

// Convert a filename to AMSDOS 8.3 format: "FILENAME.EXT"
// Returns 12 characters (8 + '.' + 3), space-padded, uppercase
namespace {
void format_amsdos_83(const std::string& name, bool is_dir, char out[12]) {
  // Split on last '.' to separate name and extension
  std::string base, ext;
  size_t const dot = name.rfind('.');
  if (dot != std::string::npos && dot > 0 && !is_dir) {
    base = name.substr(0, dot);
    ext = name.substr(dot + 1);
  } else {
    base = name;
  }

  // Truncate and pad filename to 8 chars
  for (int i = 0; i < 8; i++) {
    if (i < static_cast<int>(base.size()))
      out[i] = static_cast<char>(toupper(static_cast<unsigned char>(base[i])));
    else
      out[i] = ' ';
  }
  out[8] = '.';
  // Truncate and pad extension to 3 chars
  for (int i = 0; i < 3; i++) {
    if (i < static_cast<int>(ext.size()))
      out[9 + i] =
          static_cast<char>(toupper(static_cast<unsigned char>(ext[i])));
    else
      out[9 + i] = ' ';
  }
}
}  // namespace

// The 5 character size of a listing: " 123B", " 100K", "  15M", "   2G" or
// "<DIR>".
namespace {
std::string size_text(const M4Board::DirEntry& entry) {
  if (entry.is_dir) return "<DIR>";
  constexpr uint32_t kKilo = 1024;
  constexpr uint32_t kMega = kKilo * 1024;
  constexpr uint32_t kGiga = kMega * 1024;
  uint32_t unit = 1;
  char letter = 'B';
  if (entry.size >= kGiga) {
    unit = kGiga;
    letter = 'G';
  } else if (entry.size >= kMega) {
    unit = kMega;
    letter = 'M';
  } else if (entry.size >= kKilo) {
    unit = kKilo;
    letter = 'K';
  }
  char text[16];
  snprintf(text, sizeof(text), "%4u%c",
           (entry.size / unit) + (entry.size % unit != 0 ? 1 : 0), letter);
  return text;
}
}  // namespace

namespace {
void cmd_readdir() {
  // If no entries cached yet (e.g. C_DIRSETARGS wasn't called), populate now
  if (!g_m4board.dir_ready) dir_populate("");

  // Check if directory listing is exhausted
  if (g_m4board.dir_index >= g_m4board.dir_entries.size()) {
    // Status 2 = end of directory
    g_m4board.response[0] = 2;
    g_m4board.response[1] = 0;
    g_m4board.response[2] = 0;
    g_m4board.response_len = 3;
    return;
  }

  auto& entry = g_m4board.dir_entries[g_m4board.dir_index++];

  // Check if LS mode (long filenames) — cmd_buf has extra data byte
  bool const ls_mode = (g_m4board.cmd_buf.size() > 3);

  g_m4board.response[0] = 1;  // status: entry present
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;

  if (ls_mode) {
    // LS format: rom_response[3+] = null-terminated string, then for a file a
    // second one, its size. Directories prefixed with '>'
    // The extra byte is the longest name to answer with (0 = no limit).
    int pos = 3;
    if (entry.is_dir) {
      g_m4board.response[pos++] = '>';
    }
    int max_name = M4Board::RESPONSE_SIZE - pos - 8;  // room for the size
    if (g_m4board.cmd_buf[3] != 0)
      max_name = std::min<int>(max_name, g_m4board.cmd_buf[3]);
    int const len = std::min(static_cast<int>(entry.name.size()), max_name);
    memcpy(g_m4board.response + pos, entry.name.c_str(), len);
    pos += len;
    g_m4board.response[pos++] = 0;
    if (!entry.is_dir) {
      std::string const size = size_text(entry);
      memcpy(g_m4board.response + pos, size.c_str(), size.size() + 1);
      pos += static_cast<int>(size.size()) + 1;
    }
    g_m4board.response_len = pos;
  } else {
    // CAT format: rom_response[3+] = AMSDOS 8.3 directory entry (20 bytes)
    // Bytes 0-7:   FILENAME (8 chars, space-padded, uppercase)
    // Byte 8:      '.'
    // Bytes 9-11:  EXT (3 chars, attributes in bit 7)
    // Bytes 12-16: ASCII size (5 chars, e.g. " 123K" or "<DIR>")
    // Byte 17:     null terminator
    // Bytes 18-19: binary file size in KB (16-bit LE)
    int pos = 3;
    char name83[12];
    format_amsdos_83(entry.name, entry.is_dir, name83);
    memcpy(g_m4board.response + pos, name83, 12);  // FILENAME.EXT
    pos += 12;

    memcpy(g_m4board.response + pos, size_text(entry).c_str(), 5);
    pos += 5;
    g_m4board.response[pos++] = 0;  // null terminator

    // Binary file size in KB (16-bit LE)
    uint16_t const kb = static_cast<uint16_t>(
        std::min(entry.size / 1024, static_cast<uint32_t>(0xFFFF)));
    g_m4board.response[pos++] = kb & 0xFF;
    g_m4board.response[pos++] = (kb >> 8) & 0xFF;

    g_m4board.response_len = pos;
  }
}
}  // namespace

// The names to try for `filename`: itself and, without an extension, the ones
// the CPC convention adds (RUN"TEST finds TEST.BAS or TEST.BIN).
namespace {
std::vector<std::string> cpc_candidates(const std::string& filename) {
  std::vector<std::string> names = {filename};
  size_t const slash = filename.rfind('/');
  if (filename.find('.', slash == std::string::npos ? 0 : slash) ==
      std::string::npos) {
    for (const char* ext : {".BAS", ".BIN", "."})
      names.push_back(filename + ext);
  }
  return names;
}

// The host path of the existing file `filename` means, or "".
std::string find_cpc_file(const std::string& filename) {
  for (const auto& name : cpc_candidates(filename)) {
    std::string path = resolve_path(name);
    std::error_code ec;
    if (!path.empty() && std::filesystem::exists(path, ec) &&
        !std::filesystem::is_directory(path, ec))
      return path;
  }
  return "";
}
}  // namespace

// Cross-platform temporary file creation.
// On POSIX, tmpfile() works reliably. On Windows it often fails due to
// permissions (tries to create in the root of C:\).
namespace {
FILE* portable_tmpfile() {
#ifdef _WIN32
  char tmppath[MAX_PATH];
  char tmpname[MAX_PATH];
  if (GetTempPathA(MAX_PATH, tmppath) == 0) return nullptr;
  if (GetTempFileNameA(tmppath, "m4b", 0, tmpname) == 0) return nullptr;
  // GetTempFileNameA creates the file; reopen in w+b mode.
  // FILE_FLAG_DELETE_ON_CLOSE would be ideal but fopen doesn't support it
  // on all CRTs. We accept the leak of tiny temp files — they're in %TEMP%
  // which the OS cleans periodically.
  return fopen(tmpname, "w+b");
#else
  return tmpfile();
#endif
}
}  // namespace

// Open a file from inside a DSK container: extract to a temp file, return
// FILE*.
namespace {
FILE* container_open_file(const std::string& filename) {
  if (!g_m4board.container_drive) return nullptr;

  std::string err;
  auto data = disk_read_file(g_m4board.container_drive, filename, err);
  if (!err.empty()) {
    // Case-insensitive retry with CPC extensions
    // Get file list and match case-insensitively
    auto files = disk_list_files(g_m4board.container_drive, err);
    if (files.empty()) return nullptr;
    err.clear();  // listing succeeded — clear for disk_read_file below
    for (const auto& cand : cpc_candidates(filename)) {
      for (const auto& f : files) {
        if (upper(f.display_name) == upper(cand)) {
          data = disk_read_file(g_m4board.container_drive, f.display_name, err);
          if (err.empty()) goto found;
        }
      }
    }
    return nullptr;
  }
found:
  // Write extracted data to a temp file
  FILE* fp = portable_tmpfile();
  if (!fp) return nullptr;
  if (!data.empty()) {
    fwrite(data.data(), 1, data.size(), fp);
    fflush(fp);
    rewind(fp);
  }
  return fp;
}
}  // namespace

// C_OPEN's mode byte: FatFs access flags, and the M4's own top bit.
namespace {
constexpr uint8_t kFaWrite = 0x02;
constexpr uint8_t kFaCreateNew = 0x04;
constexpr uint8_t kFaCreateAlways = 0x08;
constexpr uint8_t kFaOpenAlways = 0x10;
constexpr uint8_t kFaOpenAppend = 0x30;
constexpr uint8_t kFaRealMode = 0x80;
constexpr uint8_t kFaCreate = kFaCreateNew | kFaCreateAlways | kFaOpenAlways;

// The descriptor for a new file. Without kFaRealMode there are two, as in
// AMSDOS: 1 to read, 2 to write, and an open takes the place of the last one.
// Real mode has ten more; -1 when they are all in use.
int take_handle(uint8_t mode) {
  if (mode & kFaRealMode) {
    for (int i = M4Board::FIRST_REAL_FILE; i < M4Board::MAX_FILES; i++)
      if (!g_m4board.open_files[i]) return i;
    return -1;
  }
  int const handle = (mode & kFaWrite) ? 2 : 1;
  if (g_m4board.open_files[handle]) {
    fclose(g_m4board.open_files[handle]);
    g_m4board.open_files[handle] = nullptr;
  }
  return handle;
}

// Open `name` on the card. nullptr with the FatFs error in `error`.
FILE* open_card_file(const std::string& name, uint8_t mode, uint8_t& error) {
  std::string path = resolve_path(name);
  if (path.empty()) {
    error = 6;  // FR_INVALID_NAME
    return nullptr;
  }
  std::error_code ec;
  if ((mode & kFaCreate) == 0) {
    // Real mode takes the name as it is; the CPC's own LOAD and RUN may leave
    // the extension out.
    if ((mode & kFaRealMode) == 0) path = find_cpc_file(name);
    if (path.empty() || !std::filesystem::exists(path, ec)) {
      error = 4;  // FR_NO_FILE
      return nullptr;
    }
  }
  bool const exists = std::filesystem::exists(path, ec);
  if (exists && std::filesystem::is_directory(path, ec)) {
    error = (mode & kFaCreate) ? 7 : 4;  // FR_DENIED, FR_NO_FILE
    return nullptr;
  }
  if (exists && (mode & kFaCreateNew)) {
    error = 8;  // FR_EXIST
    return nullptr;
  }
  if (!exists && !std::filesystem::is_directory(
                     std::filesystem::path(path).parent_path(), ec)) {
    error = 5;  // FR_NO_PATH
    return nullptr;
  }
  const char* how = (mode & kFaWrite) ? "r+b" : "rb";
  if (!exists || (mode & kFaCreateAlways)) how = "w+b";
  FILE* fp = fopen(path.c_str(), how);
  if (!fp) {
    error = 7;  // FR_DENIED
    return nullptr;
  }
  if ((mode & kFaOpenAppend) == kFaOpenAppend) fseek(fp, 0, SEEK_END);
  return fp;
}

void cmd_open() {
  // cmd_buf layout: [size, 0x01, 0x43, mode, filename...]
  // Read (RUN/LOAD): mode = FA_READ (0x01)
  // Write (SAVE): mode = FA_WRITE|FA_CREATE_ALWAYS (0x0A)
  uint8_t const mode =
      (g_m4board.cmd_buf.size() > 3) ? g_m4board.cmd_buf[3] : 0x01;
  std::string raw_name = extract_string(g_m4board.cmd_buf, 4);
  if (raw_name.empty()) {
    raw_name = extract_string(g_m4board.cmd_buf, 3);
  }
  // The ROM's |SNA sends the three bytes behind BASIC's string too. They start
  // with a small number, and FatFs ends a name at a control character.
  raw_name.erase(std::find_if(raw_name.begin(), raw_name.end(),
                              [](unsigned char c) { return c < ' '; }),
                 raw_name.end());
  LOG_DEBUG("M4: C_OPEN name='" << raw_name << "' mode=0x" << std::hex
                                << (int)mode << std::dec);

  if (in_container() && (mode & (kFaWrite | kFaCreate))) {
    respond_error_code(7);  // FR_DENIED — containers are read-only
    return;
  }
  int const handle = take_handle(mode);
  if (handle < 0) {
    respond_error_code(18);  // FR_TOO_MANY_OPEN_FILES
    return;
  }
  uint8_t error = 4;  // FR_NO_FILE
  FILE* fp = in_container() ? container_open_file(raw_name)
                            : open_card_file(raw_name, mode, error);
  if (!fp) {
    respond_error_code(error);
    return;
  }
  g_m4board.open_files[handle] = fp;

  g_m4board.last_filename = raw_name;
  LOG_DEBUG("M4: C_OPEN → OK, handle=" << handle);
  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  g_m4board.response[3] = static_cast<uint8_t>(handle);
  g_m4board.response[4] = 0;  // FR_OK
  g_m4board.response_len = 5;
}
}  // namespace

namespace {
void cmd_close() {
  if (g_m4board.cmd_buf.size() < 4) {
    respond_error();
    return;
  }
  int const handle = g_m4board.cmd_buf[3];
  if (handle >= 0 && handle < M4Board::MAX_FILES &&
      g_m4board.open_files[handle]) {
    fclose(g_m4board.open_files[handle]);
    g_m4board.open_files[handle] = nullptr;
  }
  respond_ok();
}
}  // namespace

// C_READ: Used by fread() in M4 ROM for bulk data loading (_cas_in_direct,
// etc.) Protocol: cmd[3]=fd, cmd[4-5]=count (16-bit LE) Response:
// response[3]=status (0=OK, non-zero=error), response[4+]=data bytes ROM copies
// data from rom_response+4 with LDIR, bc=requested chunk size.
namespace {
void cmd_read() {
  if (g_m4board.cmd_buf.size() < 6) {
    respond_error();
    return;
  }
  int const handle = g_m4board.cmd_buf[3];
  uint16_t count = g_m4board.cmd_buf[4] | (g_m4board.cmd_buf[5] << 8);

  if (handle < 0 || handle >= M4Board::MAX_FILES ||
      !g_m4board.open_files[handle]) {
    respond_error("Bad handle");
    return;
  }

  int const max_read = M4Board::RESPONSE_SIZE - 4;
  if (count > max_read) count = static_cast<uint16_t>(max_read);

  size_t const nread =
      fread(g_m4board.response + 4, 1, count, g_m4board.open_files[handle]);

  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  g_m4board.response[3] = 0;  // status: 0 = OK
  g_m4board.response_len = static_cast<int>(4 + nread);
}
}  // namespace

// C_READ2: Used by _cas_in_char() for byte-by-byte BASIC file reading.
// Same as C_READ but without AMSDOS header checking.
// Protocol: cmd[3]=fd, cmd[4-5]=count (sent as 0x0800 = 2048 bytes)
// Response: response[3]=status (0=OK, 0x14=EOF), response[4-5]=bytes_read
// (16-bit LE),
//           response[8+]=data bytes.
// ROM copies data from rom_response+8 with LDIR, bc=response[4-5].
namespace {
void cmd_read2() {
  if (g_m4board.cmd_buf.size() < 6) {
    respond_error();
    return;
  }
  int const handle = g_m4board.cmd_buf[3];
  uint16_t count = g_m4board.cmd_buf[4] | (g_m4board.cmd_buf[5] << 8);

  if (handle < 0 || handle >= M4Board::MAX_FILES ||
      !g_m4board.open_files[handle]) {
    respond_error("Bad handle");
    return;
  }

  int const max_read = M4Board::RESPONSE_SIZE - 8;
  if (count > max_read) count = static_cast<uint16_t>(max_read);

  size_t const nread =
      fread(g_m4board.response + 8, 1, count, g_m4board.open_files[handle]);
  bool const at_eof = feof(g_m4board.open_files[handle]);

  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  g_m4board.response[3] = at_eof ? 0x14 : 0;  // 0x14 = EOF indicator
  g_m4board.response[4] = nread & 0xFF;
  g_m4board.response[5] = (nread >> 8) & 0xFF;
  g_m4board.response[6] = 0;
  g_m4board.response[7] = 0;
  g_m4board.response_len = static_cast<int>(8 + nread);
}
}  // namespace

// C_READSECTOR: BIOS-level disc sector read redirected through M4 virtual FS.
// Protocol: cmd[3]=track, cmd[4]=sector, cmd[5]=drive
// Response: response[3]=status (0=OK), response[4+]=512 bytes sector data.
// On the real M4, this reads from .dsk images. For our virtual FS (loose
// files), we map track/sector to a linear file offset via AMSDOS convention:
// offset = (track * 9 + (sector - 0xC1)) * 512
// AMSDOS sectors are numbered &C1-&C9 (9 sectors per track).
namespace {
void cmd_readsector() {
  if (g_m4board.cmd_buf.size() < 6) {
    respond_error();
    return;
  }
  uint8_t const track = g_m4board.cmd_buf[3];
  uint8_t const sector = g_m4board.cmd_buf[4];
  // cmd_buf[5] = drive (unused for virtual FS)

  // Inside a DSK container — read directly from the parsed t_drive
  if (in_container() && g_m4board.container_drive) {
    t_drive* drv = g_m4board.container_drive;
    if (track >= drv->tracks) {
      g_m4board.response[0] = M4_OK;
      g_m4board.response[3] = 1;  // error
      memset(g_m4board.response + 4, 0xE5, 512);
      g_m4board.response_len = 4 + 512;
      return;
    }
    t_track& trk = drv->track[track][0];
    // Find sector by ID
    memset(g_m4board.response + 4, 0xE5, 512);
    for (unsigned int s = 0; s < trk.sectors; s++) {
      if (trk.sector[s].CHRN[2] == sector) {
        // The image says how much it holds of the sector; it can be less.
        memcpy(g_m4board.response + 4, trk.sector[s].getDataForRead(),
               std::min({512u, trk.sector[s].getSize(),
                         trk.sector[s].getTotalSize()}));
        break;
      }
    }
    g_m4board.response[0] = M4_OK;
    g_m4board.response[1] = 0;
    g_m4board.response[2] = 0;
    g_m4board.response[3] = 0;
    g_m4board.response_len = 4 + 512;
    return;
  }

  // We need an open file to read from. Use handle 1 (the read handle).
  FILE* f = g_m4board.open_files[1];
  if (!f) {
    // No file open — return error
    g_m4board.response[0] = M4_OK;
    g_m4board.response[1] = 0;
    g_m4board.response[2] = 0;
    g_m4board.response[3] = 1;  // error status
    memset(g_m4board.response + 4, 0xE5, 512);
    g_m4board.response_len = 4 + 512;
    return;
  }

  // AMSDOS sectors &C1-&C9 → linear sector 0-8
  int const linear_sector = (sector >= 0xC1) ? (sector - 0xC1) : sector;
  long const offset = ((track * 9) + linear_sector) * 512L;

  fseek(f, offset, SEEK_SET);
  size_t const nread = fread(g_m4board.response + 4, 1, 512, f);
  // Pad remainder with 0xE5 (empty disc filler)
  if (nread < 512) memset(g_m4board.response + 4 + nread, 0xE5, 512 - nread);

  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  g_m4board.response[3] = 0;  // status: OK
  g_m4board.response_len = 4 + 512;
}
}  // namespace

namespace {
void put_le32(uint8_t* to, uint32_t v) {
  for (int i = 0; i < 4; i++) to[i] = static_cast<uint8_t>(v >> (8 * i));
}

void put_le16(uint8_t* to, uint16_t v) {
  to[0] = static_cast<uint8_t>(v & 0xFF);
  to[1] = static_cast<uint8_t>(v >> 8);
}

uint16_t get_le16(size_t at) {  // from the command
  return static_cast<uint16_t>(g_m4board.cmd_buf[at] |
                               (g_m4board.cmd_buf[at + 1] << 8));
}

// Protocol: [size, cmd_lo, cmd_hi, fd]. Response: [3..6] = size in bytes.
void cmd_fsize() {
  int const handle = g_m4board.cmd_buf.size() > 3 ? g_m4board.cmd_buf[3] : -1;
  if (handle < 0 || handle >= M4Board::MAX_FILES ||
      !g_m4board.open_files[handle]) {
    respond_error("Bad handle");
    return;
  }
  FILE* f = g_m4board.open_files[handle];
  long const at = ftell(f);
  long size = -1;
  if (at >= 0 && fseek(f, 0, SEEK_END) == 0) {
    size = ftell(f);
    if (fseek(f, at, SEEK_SET) != 0) size = -1;
  }
  if (size < 0) {
    respond_error("Size failed");
    return;
  }
  respond_ok();
  put_le32(g_m4board.response + 3, static_cast<uint32_t>(size));
  g_m4board.response_len = 7;
}
}  // namespace

namespace {
void cmd_erasefile() {
  if (in_container()) {
    respond_error("Read-only container");
    return;
  }
  std::string const path = extract_string(g_m4board.cmd_buf, 3);
  std::string folder;
  std::string pattern;
  split_pattern(path, folder, pattern);
  bool const many = has_wildcard(pattern);
  std::string const resolved = resolve_path(many ? folder : path);
  if (resolved.empty()) {
    respond_error("Invalid path");
    return;
  }

  try {
    // Gather first: the folder must not change under its own listing.
    std::vector<std::filesystem::path> victims;
    if (many) {
      for (const auto& entry : std::filesystem::directory_iterator(resolved)) {
        std::string const name = host_name(entry.path());
        if (!name.empty() && name[0] != '.' && wildcard_match(pattern, name))
          victims.push_back(entry.path());
      }
    } else {
      victims.emplace_back(resolved);
    }
    // One that cannot go (a folder with files in it) does not save the others.
    bool removed = false;
    std::error_code first_error;
    for (const auto& victim : victims) {
      std::error_code ec;
      if (std::filesystem::remove(victim, ec)) removed = true;
      if (ec && !first_error) first_error = ec;
    }
    if (first_error) {
      LOG_ERROR("M4: erase " << path << ": " << first_error.message());
      respond_error(first_error.message().c_str());
    } else if (removed) {
      respond_ok();
    } else {
      respond_error("File not found");
    }
  } catch (const std::system_error& e) {  // on Windows also: name not UTF-8
    LOG_ERROR("M4: " << e.what());
    respond_error(e.what());
  }
}
}  // namespace

namespace {
void cmd_makedir() {
  if (in_container()) {
    respond_error("Read-only container");
    return;
  }
  std::string const path = extract_string(g_m4board.cmd_buf, 3);
  std::string const resolved = resolve_path(path);
  if (resolved.empty()) {
    respond_error("Invalid path");
    return;
  }

  try {
    std::filesystem::create_directories(resolved);
    respond_ok();
  } catch (const std::filesystem::filesystem_error& e) {
    LOG_ERROR("M4: " << e.what());
    respond_error(e.what());
  }
}
}  // namespace

namespace {
void cmd_write() {
  if (in_container()) {
    respond_error("Read-only container");
    return;
  }
  // Protocol: [size, cmd_lo, cmd_hi, fd, data...]
  // cmd_buf[3] = fd, cmd_buf[4..] = data to write
  if (g_m4board.cmd_buf.size() < 5) {
    LOG_DEBUG("M4: C_WRITE too short, buf_size=" << g_m4board.cmd_buf.size());
    respond_error();
    return;
  }
  int const handle = g_m4board.cmd_buf[3];
  if (handle < 0 || handle >= M4Board::MAX_FILES ||
      !g_m4board.open_files[handle]) {
    LOG_DEBUG("M4: C_WRITE bad handle=" << handle);
    respond_error("Bad handle");
    return;
  }

  size_t const data_len = g_m4board.cmd_buf.size() - 4;
  LOG_DEBUG("M4: C_WRITE fd=" << handle << " data_len=" << data_len
                              << " buf_size=" << g_m4board.cmd_buf.size());
  // C wants a seek between a read and a write of the same file.
  fseek(g_m4board.open_files[handle], 0, SEEK_CUR);
  size_t const written = fwrite(g_m4board.cmd_buf.data() + 4, 1, data_len,
                                g_m4board.open_files[handle]);
  fflush(g_m4board.open_files[handle]);

  if (written == data_len) {
    respond_ok();
  } else {
    respond_error("Write failed");
  }
}
}  // namespace

namespace {
void cmd_seek() {
  // Protocol: [size, cmd_lo, cmd_hi, fd, offset(4 bytes LE)]
  // cmd_buf[3] = fd, cmd_buf[4..7] = offset
  if (g_m4board.cmd_buf.size() < 8) {
    respond_error();
    return;
  }
  int const handle = g_m4board.cmd_buf[3];
  if (handle < 0 || handle >= M4Board::MAX_FILES ||
      !g_m4board.open_files[handle]) {
    respond_error("Bad handle");
    return;
  }

  uint32_t const offset = static_cast<uint32_t>(g_m4board.cmd_buf[4]) |
                          (static_cast<uint32_t>(g_m4board.cmd_buf[5]) << 8) |
                          (static_cast<uint32_t>(g_m4board.cmd_buf[6]) << 16) |
                          (static_cast<uint32_t>(g_m4board.cmd_buf[7]) << 24);

  if (fseek(g_m4board.open_files[handle], static_cast<long>(offset),
            SEEK_SET) == 0) {
    respond_ok();
  } else {
    respond_error("Seek failed");
  }
}
}  // namespace

namespace {
void cmd_rename() {
  if (in_container()) {
    respond_error("Read-only container");
    return;
  }
  // Protocol: [size, cmd_lo, cmd_hi, "oldname\0newname\0"]
  // |REN takes "new","old", and the ROM (rename_file) puts the last BASIC
  // argument first in the packet.
  std::string const oldname = extract_string(g_m4board.cmd_buf, 3);
  // Find the second string after the first null terminator
  size_t const new_offset = 3 + oldname.size() + 1;
  if (new_offset >= g_m4board.cmd_buf.size()) {
    respond_error("Missing new name");
    return;
  }
  std::string const newname = extract_string(g_m4board.cmd_buf, new_offset);

  std::string const resolved_old = resolve_path(oldname);
  std::string const resolved_new = resolve_path(newname);
  if (resolved_old.empty() || resolved_new.empty()) {
    respond_error("Invalid path");
    return;
  }

  try {
    // rename() replaces an existing file; the board's FatFs refuses
    // (FR_EXIST). The same file under another case is not a conflict.
    if (std::filesystem::exists(resolved_old) &&
        std::filesystem::exists(resolved_new) &&
        !std::filesystem::equivalent(resolved_old, resolved_new)) {
      respond_error("File exists");
      return;
    }
    // The new name as typed: when it exists it is the same file, and the
    // rename is there to change its case.
    std::filesystem::path target(resolved_new);
    std::filesystem::path const typed =
        std::filesystem::path(newname).filename();
    if (upper(target.filename().string()) == upper(typed.string()))
      target.replace_filename(typed);
    std::filesystem::rename(resolved_old, target);
    respond_ok();
  } catch (const std::exception& e) {
    respond_error(e.what());
  }
}
}  // namespace

// ── HTTP GET ────────────────────────────────────

#ifdef HAS_LIBCURL

namespace {
size_t curl_write_file(void* ptr, size_t size, size_t nmemb, void* userdata) {
  FILE* fp = static_cast<FILE*>(userdata);
  return fwrite(ptr, size, nmemb, fp);
}
}  // namespace

namespace {
void cmd_httpget() {
  if (!g_m4board.network_enabled) {
    respond_error("WiFi disabled");
    return;
  }
  // Protocol: [size, cmd_lo, cmd_hi, "url:port/file"]
  // URL format: [@ prefix]host[:port]/path[>outfile]
  std::string const raw_url = extract_string(g_m4board.cmd_buf, 3);
  if (raw_url.empty()) {
    respond_error("No URL given");
    return;
  }

  // Strip leading @ (silent mode — doesn't affect emulation)
  std::string url = raw_url;
  if (!url.empty() && url[0] == '@') url = url.substr(1);

  // Strip http:// prefix if present (as real firmware does)
  if (url.substr(0, 7) == "http://") url = url.substr(7);

  // Check for >filename redirect suffix
  std::string out_filename;
  auto redir = url.rfind('>');
  if (redir != std::string::npos) {
    out_filename = url.substr(redir + 1);
    url = url.substr(0, redir);
  }

  // If no redirect filename, extract from URL path
  if (out_filename.empty()) {
    auto last_slash = url.rfind('/');
    if (last_slash != std::string::npos) {
      out_filename = url.substr(last_slash + 1);
    }
  }

  if (out_filename.empty()) {
    respond_error("No filename in URL");
    return;
  }

  // Build the full HTTP URL
  std::string const full_url = "http://" + url;

  // Resolve output path within the virtual SD
  std::string const dest = resolve_path(out_filename);
  if (dest.empty()) {
    respond_error("Invalid output path");
    return;
  }

  // Perform the HTTP GET download
  FILE* fp = fopen(dest.c_str(), "wb");
  if (!fp) {
    respond_error("Cannot create file");
    return;
  }

  CURL* curl = curl_easy_init();
  if (!curl) {
    fclose(fp);
    std::filesystem::remove(dest);
    respond_error("HTTP init failed");
    return;
  }

  curl_easy_setopt(curl, CURLOPT_URL, full_url.c_str());
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_file);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, fp);
  curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
  curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
  curl_easy_setopt(curl, CURLOPT_USERAGENT, "M4Board/2.0");
  curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);

  CURLcode const res = curl_easy_perform(curl);
  long http_code = 0;
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
  curl_easy_cleanup(curl);
  fclose(fp);

  if (res != CURLE_OK) {
    std::filesystem::remove(dest);
    respond_error(curl_easy_strerror(res));
    LOG_ERROR("M4 HTTPGET: " << curl_easy_strerror(res) << " (URL: " << full_url
                             << ")");
    return;
  }

  // Success response: message at offset 3
  std::string ok_msg = "Downloaded " + out_filename + "\r\n";
  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  size_t const max_ok = static_cast<size_t>(M4Board::RESPONSE_SIZE - 4);
  if (ok_msg.size() > max_ok) ok_msg.resize(max_ok);
  memcpy(g_m4board.response + 3, ok_msg.c_str(), ok_msg.size() + 1);
  g_m4board.response_len = static_cast<int>(4 + ok_msg.size());
  LOG_INFO("M4 HTTPGET: downloaded " << full_url << " -> " << dest);
}
}  // namespace

#else  // !HAS_LIBCURL

namespace {
void cmd_httpget() {
  respond_error("HTTP not available (no libcurl)");
  LOG_ERROR("M4 HTTPGET: libcurl not available at build time");
}
}  // namespace

#endif  // HAS_LIBCURL

// ── HTTP GET to memory ──────────────────────────

#ifdef HAS_LIBCURL

namespace {
struct MemBuf {
  std::vector<uint8_t> data;
  size_t max_size;
};
}  // namespace

namespace {
size_t curl_write_mem(void* ptr, size_t size, size_t nmemb, void* userdata) {
  auto* buf = static_cast<MemBuf*>(userdata);
  size_t const total = size * nmemb;
  size_t const remain = buf->max_size - buf->data.size();
  size_t const to_copy = std::min(total, remain);
  if (to_copy > 0) {
    auto* bytes = static_cast<uint8_t*>(ptr);
    buf->data.insert(buf->data.end(), bytes, bytes + to_copy);
  }
  // Return bytes actually stored; 0 when full stops the transfer.
  return to_copy;
}
}  // namespace

namespace {
void cmd_httpgetmem() {
  if (!g_m4board.network_enabled) {
    respond_error("WiFi disabled");
    return;
  }
  // Protocol: [size, cmd_lo, cmd_hi, size_hi, size_lo, url\0]
  // Downloads to CPC memory instead of SD card
  if (g_m4board.cmd_buf.size() < 6) {
    respond_error("Bad args");
    return;
  }
  uint16_t const max_dl = (static_cast<uint16_t>(g_m4board.cmd_buf[3]) << 8) |
                          static_cast<uint16_t>(g_m4board.cmd_buf[4]);
  std::string const raw_url = extract_string(g_m4board.cmd_buf, 5);
  if (raw_url.empty()) {
    respond_error("No URL given");
    return;
  }

  std::string url = raw_url;
  if (!url.empty() && url[0] == '@') url = url.substr(1);
  if (url.substr(0, 7) == "http://") url = url.substr(7);
  std::string const full_url = "http://" + url;

  // Cap download to response buffer space (offset 5 onward)
  size_t const max_size =
      std::min(static_cast<size_t>(max_dl),
               static_cast<size_t>(M4Board::RESPONSE_SIZE - 5));

  MemBuf membuf;
  membuf.max_size = max_size;

  CURL* curl = curl_easy_init();
  if (!curl) {
    respond_error("HTTP init failed");
    return;
  }

  curl_easy_setopt(curl, CURLOPT_URL, full_url.c_str());
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_mem);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &membuf);
  curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
  curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
  curl_easy_setopt(curl, CURLOPT_USERAGENT, "M4Board/2.0");
  curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);

  CURLcode const res = curl_easy_perform(curl);
  curl_easy_cleanup(curl);

  // CURLE_WRITE_ERROR is expected when the buffer fills up (truncation).
  if (res != CURLE_OK && (res != CURLE_WRITE_ERROR || membuf.data.empty())) {
    respond_error(curl_easy_strerror(res));
    return;
  }

  // Response: [status=0] [0] [0] [dl_size_hi] [dl_size_lo] [data...]
  uint16_t const dl_size = static_cast<uint16_t>(membuf.data.size());
  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  g_m4board.response[3] = static_cast<uint8_t>(dl_size >> 8);
  g_m4board.response[4] = static_cast<uint8_t>(dl_size & 0xFF);
  if (!membuf.data.empty())
    memcpy(g_m4board.response + 5, membuf.data.data(), membuf.data.size());
  g_m4board.response_len = static_cast<int>(5 + membuf.data.size());
  LOG_INFO("M4 HTTPGETMEM: downloaded " << dl_size << " bytes from "
                                        << full_url);
}
}  // namespace

#else  // !HAS_LIBCURL

namespace {
void cmd_httpgetmem() { respond_error("HTTP not available (no libcurl)"); }
}  // namespace

#endif  // HAS_LIBCURL

// ── Write Sector ────────────────────────────────

namespace {
void cmd_writesector() {
  if (in_container()) {
    respond_error("Read-only container");
    return;
  }
  // Protocol: [size, cmd_lo, cmd_hi, track, sector, drive, 512 bytes]
  if (g_m4board.cmd_buf.size() < 6 + 512) {
    respond_error();
    return;
  }
  uint8_t const track = g_m4board.cmd_buf[3];
  uint8_t const sector = g_m4board.cmd_buf[4];
  // cmd_buf[5] = drive (unused for virtual FS)

  FILE* f = g_m4board.open_files[2];  // write handle
  if (!f) {
    respond_error("No file open for write");
    return;
  }

  int const linear_sector = (sector >= 0xC1) ? (sector - 0xC1) : sector;
  long const offset = ((track * 9) + linear_sector) * 512L;

  fseek(f, offset, SEEK_SET);
  size_t const written = fwrite(g_m4board.cmd_buf.data() + 6, 1, 512, f);
  fflush(f);

  if (written == 512) {
    respond_ok();
  } else {
    respond_error("Write sector failed");
  }
}
}  // namespace

namespace {
void cmd_formattrack() {
  // Not implemented even on real M4 hardware
  respond_error("Format not supported");
}
}  // namespace

// ── Raw SD Card Access ──────────────────────────
// The real M4 provides raw block-level access to the SD card.
// We map LBA sectors to a flat file ("sdcard.img") in the SD root, if present.

namespace {
void cmd_sdread() {
  // Protocol: [size, cmd_lo, cmd_hi, lba0, lba1, lba2, lba3, num_sectors]
  if (g_m4board.cmd_buf.size() < 8) {
    respond_error();
    return;
  }
  uint32_t const lba = static_cast<uint32_t>(g_m4board.cmd_buf[3]) |
                       (static_cast<uint32_t>(g_m4board.cmd_buf[4]) << 8) |
                       (static_cast<uint32_t>(g_m4board.cmd_buf[5]) << 16) |
                       (static_cast<uint32_t>(g_m4board.cmd_buf[6]) << 24);
  uint8_t const num = g_m4board.cmd_buf[7];

  // Raw SD not supported in emulation — return error
  (void)lba;
  (void)num;
  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  g_m4board.response[3] = 1;  // error flag
  g_m4board.response_len = 4;
  LOG_DEBUG("M4: C_SDREAD lba=" << lba << " n=" << (int)num
                                << " (not supported)");
}
}  // namespace

namespace {
void cmd_sdwrite() {
  // Protocol: [size, cmd_lo, cmd_hi, lba0, lba1, lba2, lba3, num_sectors,
  // data...] Raw SD not supported in emulation
  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  g_m4board.response[3] = 1;  // error flag
  g_m4board.response_len = 4;
  LOG_DEBUG("M4: C_SDWRITE (not supported)");
}
}  // namespace

// ── Network & Socket Operations ─────────────────
// The real M4 has an ESP8266 WiFi module. In emulation we return
// "not connected" / "no network" responses that match the firmware's
// expected response format, so the ROM handles it gracefully.

// ── Host Network Info ────────────────────────────
// Query the host computer's network state so |NETSTAT shows real info.

namespace {
std::string get_host_ip() {
#ifdef _WIN32
  ensure_winsock_init();
  char hostname[256];
  if (gethostname(hostname, sizeof(hostname)) != 0) return "";
  struct hostent* host = gethostbyname(hostname);
  if (!host || !host->h_addr_list[0]) return "";
  return inet_ntoa(*reinterpret_cast<struct in_addr*>(host->h_addr_list[0]));
#else
  struct ifaddrs* ifap = nullptr;
  if (getifaddrs(&ifap) != 0) return "";

  // Score interfaces to prefer real hardware over VPN/VM bridges.
  // Higher score = more likely to be the "real" connection.
  auto score_interface = [](const char* name, const char* ip) -> int {
    std::string const n(name);
    std::string const addr(ip);
    // Skip loopback
    if (n == "lo" || n == "lo0" || addr == "127.0.0.1") return -1;
    // Skip known virtual/tunnel interfaces
    if (n.substr(0, 4) == "utun") return 0;    // VPN tunnels (macOS)
    if (n.substr(0, 3) == "tun") return 0;     // VPN tunnels (Linux)
    if (n.substr(0, 3) == "tap") return 0;     // VM tap interfaces
    if (n.substr(0, 6) == "bridge") return 0;  // VM bridges (macOS)
    if (n.substr(0, 6) == "vmenet") return 0;  // VM virtual ethernet (macOS)
    if (n.substr(0, 5) == "veth") return 0;    // Docker veth pairs
    if (n.substr(0, 6) == "docker") return 0;  // Docker bridge
    if (n.substr(0, 2) == "br") return 0;      // Linux bridges
    if (n.substr(0, 4) == "virbr") return 0;   // libvirt bridges
    if (n.substr(0, 3) == "llw") return 0;  // Low-latency WLAN (macOS internal)
    if (n.substr(0, 4) == "awdl") return 0;  // Apple Wireless Direct Link
    if (n.substr(0, 2) == "ap") return 0;    // Apple access point
    if (n.substr(0, 4) == "anpi")
      return 0;  // Apple Network Performance Interface
    // 169.254.x.x = link-local (no real connectivity)
    if (addr.substr(0, 8) == "169.254.") return 0;
    // Real interfaces: en*, eth*, wlan* — prefer these
    if (n.substr(0, 2) == "en" || n.substr(0, 3) == "eth" ||
        n.substr(0, 4) == "wlan")
      return 2;
    // Anything else is unknown — give it a middling score
    return 1;
  };

  std::string result;
  int best_score = -1;
  for (struct ifaddrs const* ifa = ifap; ifa; ifa = ifa->ifa_next) {
    if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
    auto* sa = reinterpret_cast<struct sockaddr_in*>(ifa->ifa_addr);
    char buf[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &sa->sin_addr, buf, sizeof(buf));
    int const s = score_interface(ifa->ifa_name, buf);
    if (s > best_score) {
      best_score = s;
      result = buf;
    }
  }
  freeifaddrs(ifap);
  return result;
#endif
}
}  // namespace

namespace {
std::string get_host_ssid_uncached();
}  // namespace

namespace {
std::string get_host_ssid() {
  // Cache the SSID for 30 seconds to avoid shelling out on every |NETSTAT call.
  static std::string cached_ssid;
  static std::chrono::steady_clock::time_point cached_at{};
  auto now = std::chrono::steady_clock::now();
  if (std::chrono::duration_cast<std::chrono::seconds>(now - cached_at)
              .count() < 30 &&
      !cached_ssid.empty()) {
    return cached_ssid;
  }
  cached_ssid = get_host_ssid_uncached();
  cached_at = now;
  return cached_ssid;
}
}  // namespace

namespace {
std::string get_host_ssid_uncached() {
#ifdef __APPLE__
  // Discover the Wi-Fi interface name (not always en0 — can be en1, en2, etc.)
  std::string wifi_if;
  FILE* lp = popen("networksetup -listallhardwareports 2>/dev/null", "r");
  if (lp) {
    char lbuf[256];
    bool next_is_device = false;
    while (fgets(lbuf, sizeof(lbuf), lp)) {
      std::string const line(lbuf);
      if (line.find("Wi-Fi") != std::string::npos) {
        next_is_device = true;
      } else if (next_is_device && line.find("Device:") != std::string::npos) {
        auto dpos = line.find("Device:");
        wifi_if = line.substr(dpos + 7);
        while (!wifi_if.empty() &&
               (wifi_if.front() == ' ' || wifi_if.front() == '\t'))
          wifi_if.erase(wifi_if.begin());
        while (!wifi_if.empty() &&
               (wifi_if.back() == '\n' || wifi_if.back() == '\r' ||
                wifi_if.back() == ' '))
          wifi_if.pop_back();
        break;
      }
    }
    pclose(lp);
  }
  if (wifi_if.empty()) return "";

  // Sanitize interface name to prevent command injection
  for (char const c : wifi_if) {
    if (!isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-' &&
        c != '.')
      return "";
  }

  std::string const cmd =
      "networksetup -getairportnetwork " + wifi_if + " 2>/dev/null";
  FILE* pipe = popen(cmd.c_str(), "r");
  if (!pipe) return "";
  char buf[256];
  std::string output;
  while (fgets(buf, sizeof(buf), pipe)) output += buf;
  int const status = pclose(pipe);
  // Non-zero exit = error (e.g. "Error obtaining wireless information.")
  if (status != 0) return "";
  // Output: "Current Wi-Fi Network: MyNetwork\n"
  auto pos = output.find("Network: ");
  if (pos == std::string::npos) return "";
  std::string ssid = output.substr(pos + 9);
  while (!ssid.empty() &&
         (ssid.back() == '\n' || ssid.back() == '\r' || ssid.back() == ' '))
    ssid.pop_back();
  return ssid;
#elif defined(_WIN32)
  // Windows: parse "netsh wlan show interfaces"
  FILE* pipe = _popen("netsh wlan show interfaces 2>nul", "r");
  if (!pipe) return "";
  char buf[512];
  std::string ssid;
  while (fgets(buf, sizeof(buf), pipe)) {
    std::string line(buf);
    // Look for "    SSID                   : MyNetwork"
    auto pos = line.find("SSID");
    if (pos == std::string::npos) continue;
    // Skip "BSSID" lines
    if (pos > 0 && line[pos - 1] == 'B') continue;
    auto colon = line.find(':', pos);
    if (colon == std::string::npos) continue;
    ssid = line.substr(colon + 1);
    // Trim whitespace
    size_t start = ssid.find_first_not_of(" \t\r\n");
    size_t end = ssid.find_last_not_of(" \t\r\n");
    if (start != std::string::npos && end != std::string::npos)
      ssid = ssid.substr(start, end - start + 1);
    else
      ssid.clear();
    break;
  }
  _pclose(pipe);
  return ssid;
#elif defined(__linux__)
  FILE* pipe = popen("iwgetid -r 2>/dev/null", "r");
  if (!pipe) return "";
  char buf[256];
  std::string ssid;
  if (fgets(buf, sizeof(buf), pipe)) ssid = buf;
  pclose(pipe);
  while (!ssid.empty() && (ssid.back() == '\n' || ssid.back() == '\r'))
    ssid.pop_back();
  return ssid;
#else
  return "";
#endif
}
}  // namespace

namespace {
void cmd_setnetwork() {
  // Protocol: [size, cmd_lo, cmd_hi, setup_string\0]
  // The real M4 configures WiFi SSID/password here.
  // In emulation we use the host's network, so just acknowledge.
  respond_ok();
  LOG_DEBUG("M4: C_SETNETWORK (using host network)");
}
}  // namespace

namespace {
void cmd_netstat() {
  // Response: [status_string] [status_byte]
  // Status byte: 0=disconnected, 1=connecting, 2=wrong_password,
  //              3=no_ap, 4=connect_fail, 5=connected
  // Report the host computer's actual network state.
  // If network is disabled (|WIFI,0), report disconnected.
  if (!g_m4board.network_enabled) {
    g_m4board.response[0] = M4_OK;
    g_m4board.response[1] = 0;
    g_m4board.response[2] = 0;
    const char* msg = "WiFi disabled\r\n";
    size_t const len = strlen(msg);
    memcpy(g_m4board.response + 3, msg, len);
    g_m4board.response[3 + len] = 0;      // null terminator
    g_m4board.response[3 + len + 1] = 0;  // status: disconnected
    g_m4board.response_len = static_cast<int>(5 + len);
    return;
  }
  std::string const ip = get_host_ip();
  std::string const ssid = get_host_ssid();

  std::string msg;
  uint8_t status_byte;
  if (!ip.empty()) {
    msg = "IP: " + ip;
    if (!ssid.empty()) msg += " (" + ssid + ")";
    msg += "\r\n";
    status_byte = 5;  // connected
  } else {
    msg = "No network\r\n";
    status_byte = 0;  // disconnected
  }

  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  // Layout: [3: string...] [3+len: \0] [3+len+1: status_byte]
  // The ROM prints from offset 3 until \0, then reads the status byte after it.
  size_t const max_len =
      static_cast<size_t>(M4Board::RESPONSE_SIZE - 6);  // room for \0 + status
  if (msg.size() > max_len) msg.resize(max_len);
  memcpy(g_m4board.response + 3, msg.c_str(), msg.size());
  g_m4board.response[3 + msg.size()] = 0;                // null terminator
  g_m4board.response[3 + msg.size() + 1] = status_byte;  // status after null
  g_m4board.response_len = static_cast<int>(5 + msg.size());
}
}  // namespace

namespace {
void cmd_time() {
  // Response: "hh:mm:ss yyyy-mm-dd" at offset 3
  time_t const now = time(nullptr);
  struct tm const* t = localtime(&now);
  char buf[64];
  snprintf(buf, sizeof(buf), "%02d:%02d:%02d %04d-%02d-%02d", t->tm_hour,
           t->tm_min, t->tm_sec, t->tm_year + 1900, t->tm_mon + 1, t->tm_mday);
  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  size_t const len = strlen(buf);
  memcpy(g_m4board.response + 3, buf, len + 1);
  g_m4board.response_len = static_cast<int>(4 + len);
}
}  // namespace

namespace {
void cmd_m4off() {
  // Disable M4 ROM and trigger a reset.
  // On real hardware this disables the M4 until next power cycle.
  g_m4board.enabled = false;
  respond_ok();
  LOG_INFO("M4: C_M4OFF — M4 Board disabled");
}
}  // namespace

// ── Cross-platform socket helpers ────────────────

namespace {
void sock_close(M4Board::socket_t s) {
#ifdef _WIN32
  closesocket(s);
#else
  close(s);
#endif
}
}  // namespace

namespace {
void sock_set_nonblocking(M4Board::socket_t s) {
#ifdef _WIN32
  u_long mode = 1;
  ioctlsocket(s, FIONBIO, &mode);
#else
  int const flags = fcntl(s, F_GETFL, 0);
  if (flags >= 0) fcntl(s, F_SETFL, flags | O_NONBLOCK);
#endif
}
}  // namespace

// A send() to a peer that went away must fail with EPIPE, not kill the
// emulator with SIGPIPE: a flag per send, or an option per socket on macOS.
// False when macOS refuses the option (the peer already reset the connection);
// such a socket must not be used.
#if defined(_WIN32) || defined(__APPLE__)
static constexpr int kSendFlags = 0;
#else
static constexpr int kSendFlags = MSG_NOSIGNAL;
#endif

namespace {
bool sock_no_sigpipe(M4Board::socket_t s) {
#ifdef __APPLE__
  int one = 1;
  return setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)) == 0;
#else
  (void)s;
  return true;
#endif
}
}  // namespace

namespace {
void m4_close_all_sockets() {
  // socket_t is int on POSIX but UINT_PTR-wide on Windows — never int&.
  for (auto& socket : g_m4board.sockets) {
    if (socket != M4Board::INVALID_SOCK) {
      sock_close(socket);
      socket = M4Board::INVALID_SOCK;
    }
  }
  // Mark all port mappings as inactive
  for (auto& m : g_m4_http.port_mappings()) {
    m.active = false;
  }
}
}  // namespace

namespace {
void cmd_netsocket() {
  if (!g_m4board.network_enabled) {
    respond_error();
    return;
  }
#ifdef _WIN32
  ensure_winsock_init();
#endif
  // Protocol: [size, cmd_lo, cmd_hi, domain, type, protocol]
  // Response: [socket_num or 0xFF=error]
  // Find a free slot
  int slot = -1;
  for (int i = 0; i < M4Board::MAX_SOCKETS; i++) {
    if (g_m4board.sockets[i] == M4Board::INVALID_SOCK) {
      slot = i;
      break;
    }
  }
  if (slot < 0) {
    g_m4board.response[0] = M4_OK;
    g_m4board.response[1] = 0;
    g_m4board.response[2] = 0;
    g_m4board.response[3] = 0xFF;  // no free slot
    g_m4board.response_len = 4;
    return;
  }

  // Create a TCP socket (CPC software always wants AF_INET + SOCK_STREAM)
  M4Board::socket_t s = socket(AF_INET, SOCK_STREAM, 0);
  if (s != M4Board::INVALID_SOCK && !sock_no_sigpipe(s)) {
    sock_close(s);
    s = M4Board::INVALID_SOCK;
  }
  if (s == M4Board::INVALID_SOCK) {
    g_m4board.response[0] = M4_OK;
    g_m4board.response[1] = 0;
    g_m4board.response[2] = 0;
    g_m4board.response[3] = 0xFF;
    g_m4board.response_len = 4;
    return;
  }

  g_m4board.sockets[slot] = s;
  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  g_m4board.response[3] = static_cast<uint8_t>(slot);
  g_m4board.response_len = 4;
  LOG_DEBUG("M4: C_NETSOCKET created slot " << slot);
}
}  // namespace

namespace {
void cmd_netconnect() {
  if (!g_m4board.network_enabled) {
    respond_error();
    return;
  }
  // Protocol: [size, cmd_lo, cmd_hi, socket, ip0, ip1, ip2, ip3, port_hi,
  // port_lo]
  if (g_m4board.cmd_buf.size() < 10) {
    respond_error();
    return;
  }
  int const slot = g_m4board.cmd_buf[3];
  if (slot < 0 || slot >= M4Board::MAX_SOCKETS ||
      g_m4board.sockets[slot] == M4Board::INVALID_SOCK) {
    g_m4board.response[0] = M4_OK;
    g_m4board.response[1] = 0;
    g_m4board.response[2] = 0;
    g_m4board.response[3] = 0xFF;
    g_m4board.response_len = 4;
    return;
  }

  struct sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  uint32_t const ip = (static_cast<uint32_t>(g_m4board.cmd_buf[4]) << 24) |
                      (static_cast<uint32_t>(g_m4board.cmd_buf[5]) << 16) |
                      (static_cast<uint32_t>(g_m4board.cmd_buf[6]) << 8) |
                      static_cast<uint32_t>(g_m4board.cmd_buf[7]);
  addr.sin_addr.s_addr = htonl(ip);
  uint16_t const port = (static_cast<uint16_t>(g_m4board.cmd_buf[8]) << 8) |
                        static_cast<uint16_t>(g_m4board.cmd_buf[9]);
  addr.sin_port = htons(port);

  // Set non-blocking before connect to avoid freezing the emulation thread
  // on unreachable hosts (OS-level TCP timeout can be minutes).
  sock_set_nonblocking(g_m4board.sockets[slot]);

  int const result =
      connect(g_m4board.sockets[slot],
              reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr));

  bool ok = (result == 0);
  if (!ok) {
#ifdef _WIN32
    int err = WSAGetLastError();
    ok = (err == WSAEINPROGRESS || err == WSAEWOULDBLOCK);
#else
    ok = (errno == EINPROGRESS);
#endif
  }

  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  if (ok) {
    g_m4board.response[3] = 0;  // OK (connected or in progress)
    LOG_INFO("M4: C_NETCONNECT slot "
             << slot << " -> " << (int)g_m4board.cmd_buf[4] << "."
             << (int)g_m4board.cmd_buf[5] << "." << (int)g_m4board.cmd_buf[6]
             << "." << (int)g_m4board.cmd_buf[7] << ":" << port
             << (result == 0 ? " (connected)" : " (in progress)"));
  } else {
    g_m4board.response[3] = 0xFF;  // error
    LOG_ERROR("M4: C_NETCONNECT failed for slot " << slot);
  }
  g_m4board.response_len = 4;
}
}  // namespace

namespace {
void cmd_netclose() {
  // Protocol: [size, cmd_lo, cmd_hi, socket]
  if (g_m4board.cmd_buf.size() < 4) {
    respond_ok();
    return;
  }
  int const slot = g_m4board.cmd_buf[3];
  if (slot >= 0 && slot < M4Board::MAX_SOCKETS &&
      g_m4board.sockets[slot] != M4Board::INVALID_SOCK) {
    // Check if this socket was bound to a port — mark mapping as inactive
    struct sockaddr_in local_addr = {};
#ifdef _WIN32
    int addr_len = sizeof(local_addr);
#else
    socklen_t addr_len = sizeof(local_addr);
#endif
    if (getsockname(g_m4board.sockets[slot],
                    reinterpret_cast<struct sockaddr*>(&local_addr),
                    &addr_len) == 0) {
      uint16_t const bound_port = ntohs(local_addr.sin_port);
      if (bound_port > 0) {
        for (auto& m : g_m4_http.port_mappings()) {
          if (m.host_port == bound_port && m.active) {
            m.active = false;
            LOG_DEBUG("M4: port mapping CPC " << m.cpc_port << " -> host "
                                              << m.host_port
                                              << " now inactive");
            break;
          }
        }
      }
    }
    sock_close(g_m4board.sockets[slot]);
    g_m4board.sockets[slot] = M4Board::INVALID_SOCK;
    LOG_DEBUG("M4: C_NETCLOSE slot " << slot);
  }
  respond_ok();
}
}  // namespace

namespace {
void cmd_netsend() {
  if (!g_m4board.network_enabled) {
    respond_error();
    return;
  }
  // Protocol: [size, cmd_lo, cmd_hi, socket, size_lo, size_hi, data...]
  if (g_m4board.cmd_buf.size() < 6) {
    respond_error();
    return;
  }
  int const slot = g_m4board.cmd_buf[3];
  uint16_t const data_size = static_cast<uint16_t>(g_m4board.cmd_buf[4]) |
                             (static_cast<uint16_t>(g_m4board.cmd_buf[5]) << 8);

  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;

  if (slot < 0 || slot >= M4Board::MAX_SOCKETS ||
      g_m4board.sockets[slot] == M4Board::INVALID_SOCK) {
    g_m4board.response[3] = 0xFF;
    g_m4board.response_len = 4;
    return;
  }

  size_t const avail = g_m4board.cmd_buf.size() - 6;
  size_t const to_send = std::min(static_cast<size_t>(data_size), avail);
  if (to_send > 0) {
    int const sent =
        send(g_m4board.sockets[slot],
             reinterpret_cast<const char*>(g_m4board.cmd_buf.data() + 6),
             static_cast<int>(to_send), kSendFlags);
    g_m4board.response[3] = (sent > 0) ? 0 : 0xFF;
  } else {
    g_m4board.response[3] = 0;
  }
  g_m4board.response_len = 4;
}
}  // namespace

namespace {
void cmd_netrecv() {
  if (!g_m4board.network_enabled) {
    respond_error();
    return;
  }
  // Protocol: [size, cmd_lo, cmd_hi, socket, size_lo, size_hi]
  // Response: [0] [actual_lo] [actual_hi] [data...]
  if (g_m4board.cmd_buf.size() < 6) {
    respond_error();
    return;
  }
  int const slot = g_m4board.cmd_buf[3];
  uint16_t const max_recv = static_cast<uint16_t>(g_m4board.cmd_buf[4]) |
                            (static_cast<uint16_t>(g_m4board.cmd_buf[5]) << 8);

  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;

  if (slot < 0 || slot >= M4Board::MAX_SOCKETS ||
      g_m4board.sockets[slot] == M4Board::INVALID_SOCK) {
    g_m4board.response[3] = 0xFF;  // error
    g_m4board.response[4] = 0;
    g_m4board.response[5] = 0;
    g_m4board.response_len = 6;
    return;
  }

  // Cap to available response buffer space (offset 6 onward)
  size_t const buf_space = static_cast<size_t>(M4Board::RESPONSE_SIZE - 6);
  size_t const to_recv = std::min(static_cast<size_t>(max_recv), buf_space);

  // Non-blocking recv — returns immediately if no data available
  int const received = recv(g_m4board.sockets[slot],
                            reinterpret_cast<char*>(g_m4board.response + 6),
                            static_cast<int>(to_recv), 0);

  if (received > 0) {
    g_m4board.response[3] = 0;  // OK
    g_m4board.response[4] = static_cast<uint8_t>(received & 0xFF);
    g_m4board.response[5] = static_cast<uint8_t>((received >> 8) & 0xFF);
    g_m4board.response_len = (6 + received);
  } else {
    // EAGAIN/EWOULDBLOCK = no data yet (not an error), or connection closed
    g_m4board.response[3] = 0;  // OK (just no data)
    g_m4board.response[4] = 0;
    g_m4board.response[5] = 0;
    g_m4board.response_len = 6;
  }
}
}  // namespace

namespace {
void cmd_nethostip() {
  if (!g_m4board.network_enabled) {
    respond_error();
    return;
  }
#ifdef _WIN32
  ensure_winsock_init();
#endif
  // Protocol: [size, cmd_lo, cmd_hi, hostname\0]
  // On real hardware: response[3]=1 means "lookup in progress", then the result
  // comes later. In emulation we can resolve synchronously and return the IP
  // directly: response[3]=0 (done), response[4-7]=IP bytes.
  std::string const hostname = extract_string(g_m4board.cmd_buf, 3);
  if (hostname.empty()) {
    g_m4board.response[0] = M4_OK;
    g_m4board.response[1] = 0;
    g_m4board.response[2] = 0;
    g_m4board.response[3] = 0xFF;  // error
    g_m4board.response_len = 4;
    return;
  }

  struct addrinfo hints = {}, *result = nullptr;
  hints.ai_family = AF_INET;
  int const err = getaddrinfo(hostname.c_str(), nullptr, &hints, &result);
  if (err != 0 || !result) {
    // Lookup failed — return "in progress" (will never resolve, as on offline
    // M4)
    g_m4board.response[0] = M4_OK;
    g_m4board.response[1] = 0;
    g_m4board.response[2] = 0;
    g_m4board.response[3] = 1;  // lookup in progress (= failed)
    g_m4board.response_len = 4;
    if (result) freeaddrinfo(result);
    return;
  }

  auto* addr = reinterpret_cast<struct sockaddr_in*>(result->ai_addr);
  uint32_t const ip = ntohl(addr->sin_addr.s_addr);
  freeaddrinfo(result);

  // Return resolved IP: [0=done] [ip0] [ip1] [ip2] [ip3]
  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  g_m4board.response[3] = 0;  // done (resolved)
  g_m4board.response[4] = static_cast<uint8_t>((ip >> 24) & 0xFF);
  g_m4board.response[5] = static_cast<uint8_t>((ip >> 16) & 0xFF);
  g_m4board.response[6] = static_cast<uint8_t>((ip >> 8) & 0xFF);
  g_m4board.response[7] = static_cast<uint8_t>(ip & 0xFF);
  g_m4board.response_len = 8;
  LOG_DEBUG("M4: C_NETHOSTIP resolved "
            << hostname << " -> " << (int)g_m4board.response[4] << "."
            << (int)g_m4board.response[5] << "." << (int)g_m4board.response[6]
            << "." << (int)g_m4board.response[7]);
}
}  // namespace

// ── Server sockets (bind/listen/accept) with port forwarding ──

namespace {
void cmd_netrssi() {
  // RSSI = WiFi signal strength. No real WiFi in emulation — return max signal.
  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  g_m4board.response[3] = 0;  // 0 = max signal (31 = fail)
  g_m4board.response_len = 4;
}
}  // namespace

namespace {
void cmd_netbind() {
  if (!g_m4board.network_enabled) {
    respond_error();
    return;
  }
#ifdef _WIN32
  ensure_winsock_init();
#endif
  // Protocol: [size, cmd_lo, cmd_hi, socket, ip0, ip1, ip2, ip3, port_hi,
  // port_lo]
  if (g_m4board.cmd_buf.size() < 10) {
    respond_error();
    return;
  }

  int const slot = g_m4board.cmd_buf[3];
  if (slot < 0 || slot >= M4Board::MAX_SOCKETS ||
      g_m4board.sockets[slot] == M4Board::INVALID_SOCK) {
    g_m4board.response[0] = M4_OK;
    g_m4board.response[1] = 0;
    g_m4board.response[2] = 0;
    g_m4board.response[3] = 0xFF;
    g_m4board.response_len = 4;
    return;
  }

  uint16_t const cpc_port = (static_cast<uint16_t>(g_m4board.cmd_buf[8]) << 8) |
                            static_cast<uint16_t>(g_m4board.cmd_buf[9]);

  // Port forwarding: resolve the CPC port to a host port.
  // The table may have a user override (e.g. CPC 80 → host 8080).
  // If no mapping exists, try the CPC port directly; if occupied, scan upward.
  uint16_t const host_port = g_m4_http.resolve_host_port(cpc_port);

  int opt = 1;
  setsockopt(g_m4board.sockets[slot], SOL_SOCKET, SO_REUSEADDR,
             reinterpret_cast<const char*>(&opt), sizeof(opt));

  struct sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  // Bind to the configured M4 bind IP (same as HTTP server)
  // CPC IP bytes are ignored — we always bind to the emulator's configured IP
  inet_pton(AF_INET, g_m4_http.bind_ip().c_str(), &addr.sin_addr);

  // Try the resolved port first; if occupied, scan up to +9
  int bound_port = 0;
  for (int p = host_port; p < host_port + 10; p++) {
    addr.sin_port = htons(static_cast<uint16_t>(p));
    if (bind(g_m4board.sockets[slot], reinterpret_cast<struct sockaddr*>(&addr),
             sizeof(addr)) == 0) {
      bound_port = p;
      break;
    }
  }

  if (bound_port == 0) {
    LOG_ERROR("M4: C_NETBIND failed — no port available near "
              << host_port << " (CPC requested " << cpc_port << ")");
    g_m4board.response[0] = M4_OK;
    g_m4board.response[1] = 0;
    g_m4board.response[2] = 0;
    g_m4board.response[3] = 0xFF;
    g_m4board.response_len = 4;
    return;
  }

  // Record in the port forwarding table (auto-assigned if not a user override)
  bool const was_user = (g_m4_http.resolve_host_port(cpc_port) != cpc_port);
  g_m4_http.set_port_mapping(cpc_port, static_cast<uint16_t>(bound_port),
                             was_user);
  // Mark active
  for (auto& m : g_m4_http.port_mappings()) {
    if (m.cpc_port == cpc_port) {
      m.active = true;
      break;
    }
  }

  LOG_INFO("M4: C_NETBIND slot "
           << slot << " CPC port " << cpc_port << " -> host port " << bound_port
           << (was_user ? " (user override)" : " (auto)"));

  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  g_m4board.response[3] = 0;  // success
  g_m4board.response_len = 4;
}
}  // namespace

namespace {
void cmd_netlisten() {
  if (!g_m4board.network_enabled) {
    respond_error();
    return;
  }
  // Protocol: [size, cmd_lo, cmd_hi, socket]
  if (g_m4board.cmd_buf.size() < 4) {
    respond_error();
    return;
  }

  int const slot = g_m4board.cmd_buf[3];
  if (slot < 0 || slot >= M4Board::MAX_SOCKETS ||
      g_m4board.sockets[slot] == M4Board::INVALID_SOCK) {
    g_m4board.response[0] = M4_OK;
    g_m4board.response[1] = 0;
    g_m4board.response[2] = 0;
    g_m4board.response[3] = 0xFF;
    g_m4board.response_len = 4;
    return;
  }

  int const result = listen(g_m4board.sockets[slot], 1);
  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  g_m4board.response[3] = (result == 0) ? 0 : 0xFF;
  g_m4board.response_len = 4;
  if (result == 0) {
    LOG_INFO("M4: C_NETLISTEN slot " << slot << " listening");
  } else {
    LOG_ERROR("M4: C_NETLISTEN failed for slot " << slot);
  }
}
}  // namespace

namespace {
void cmd_netaccept() {
  if (!g_m4board.network_enabled) {
    respond_error();
    return;
  }
  // Protocol: [size, cmd_lo, cmd_hi, socket]
  // The real M4 firmware uses non-blocking accept — returns immediately.
  // If no connection pending, response[3] = 4 (waiting/accept in progress).
  // If a client connected, it replaces the listening socket with the accepted
  // one and returns response[3] = 0 (success).
  if (g_m4board.cmd_buf.size() < 4) {
    respond_error();
    return;
  }

  int const slot = g_m4board.cmd_buf[3];
  if (slot < 0 || slot >= M4Board::MAX_SOCKETS ||
      g_m4board.sockets[slot] == M4Board::INVALID_SOCK) {
    g_m4board.response[0] = M4_OK;
    g_m4board.response[1] = 0;
    g_m4board.response[2] = 0;
    g_m4board.response[3] = 0xFF;
    g_m4board.response_len = 4;
    return;
  }

  // Set non-blocking so accept() returns immediately if no client waiting
  sock_set_nonblocking(g_m4board.sockets[slot]);

  struct sockaddr_in peer = {};
#ifdef _WIN32
  int plen = sizeof(peer);
#else
  socklen_t plen = sizeof(peer);
#endif
  M4Board::socket_t client =
      accept(g_m4board.sockets[slot], reinterpret_cast<struct sockaddr*>(&peer),
             &plen);
  if (client != M4Board::INVALID_SOCK && !sock_no_sigpipe(client)) {
    sock_close(client);  // already gone: keep waiting for another
    client = M4Board::INVALID_SOCK;
  }

  if (client == M4Board::INVALID_SOCK) {
    // No client waiting — return "accept in progress"
    g_m4board.response[0] = M4_OK;
    g_m4board.response[1] = 0;
    g_m4board.response[2] = 0;
    g_m4board.response[3] = 4;  // status: waiting for incoming
    g_m4board.response_len = 4;
    return;
  }

  // Got a client! Replace the listening socket with the connected one.
  // (The real M4 firmware does this — the CPC doesn't have enough slots
  // for separate listen + connected sockets.)
  sock_close(g_m4board.sockets[slot]);
  g_m4board.sockets[slot] = client;
  sock_set_nonblocking(client);

  uint32_t const peer_ip = ntohl(peer.sin_addr.s_addr);
  LOG_INFO("M4: C_NETACCEPT slot "
           << slot << " accepted from " << ((peer_ip >> 24) & 0xFF) << "."
           << ((peer_ip >> 16) & 0xFF) << "." << ((peer_ip >> 8) & 0xFF) << "."
           << (peer_ip & 0xFF) << ":" << ntohs(peer.sin_port));

  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  g_m4board.response[3] = 0;  // success
  g_m4board.response_len = 4;
}
}  // namespace

// ── NMI / Debug ─────────────────────────────────

namespace {
void cmd_nmi() {
  // Trigger NMI (Non-Maskable Interrupt) — on real hardware this opens the
  // Hack Menu / Multiface-like debugger. We call z80_mf2stop() which issues
  // RST 0x0066 (the Z80 NMI vector) and sets the MF2 flags (it does NOT
  // page in the Multiface ROM itself — that happens when the NMI handler runs).
  if (CPC.mf2 && !(dwMF2Flags & MF2_ACTIVE)) {
    z80_mf2stop();
    LOG_INFO("M4: C_NMI triggered Multiface stop");
  } else {
    LOG_INFO("M4: C_NMI — Multiface not loaded or already active");
  }
  respond_ok();
}
}  // namespace

// ── WiFi power ──────────────────────────────────

namespace {
void cmd_wifipow() {
  // Protocol: [size, cmd_lo, cmd_hi, power]
  // power: 0 = OFF, 1 = ON
  if (g_m4board.cmd_buf.size() < 4) {
    respond_ok();
    return;
  }
  bool const on = (g_m4board.cmd_buf[3] != 0);
  g_m4board.network_enabled = on;
  LOG_INFO("M4: C_WIFIPOW " << (on ? "ON" : "OFF"));
  respond_ok();
}
}  // namespace

// ── Firmware upgrade ────────────────────────────

namespace {
void cmd_upgrade() {
  // No-op in emulation — there's no real firmware to upgrade.
  LOG_DEBUG("M4: C_UPGRADE (no-op in emulation)");
  respond_ok();
}
}  // namespace

// ── Internal buffer copy (from HTTPGETMEM result) ──

namespace {
void cmd_copybuf() {
  // Protocol: [size, cmd_lo, cmd_hi, offset_hi, offset_lo, size_hi, size_lo]
  // Copies from the internal buffer (last C_HTTPGETMEM response data at offset
  // 5+) into the response buffer. This lets CPC software read large HTTP
  // downloads in chunks.
  if (g_m4board.cmd_buf.size() < 7) {
    respond_error();
    return;
  }
  uint16_t const offset = (static_cast<uint16_t>(g_m4board.cmd_buf[3]) << 8) |
                          static_cast<uint16_t>(g_m4board.cmd_buf[4]);
  uint16_t const size = (static_cast<uint16_t>(g_m4board.cmd_buf[5]) << 8) |
                        static_cast<uint16_t>(g_m4board.cmd_buf[6]);

  // The "internal buffer" in our implementation IS the response buffer
  // (HTTPGETMEM writes data at response[5]). The CPC reads it via COPYBUF
  // with an offset into that data region.
  // Clamp the copy to what the response buffer holds.
  int const data_start = 5 + static_cast<int>(offset);
  int available = g_m4board.response_len - data_start;
  available = std::max(available, 0);
  int copy_size = std::min(static_cast<int>(size), available);
  copy_size = std::min(copy_size, M4Board::RESPONSE_SIZE - 4);

  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  // Data copied in-place (it's already in the response buffer at offset
  // 5+offset) Move it to response[3]+ for the CPC to read
  if (copy_size > 0 && data_start < g_m4board.response_len) {
    memmove(g_m4board.response + 3, g_m4board.response + data_start,
            static_cast<size_t>(copy_size));
  }
  g_m4board.response_len = 3 + copy_size;
  LOG_DEBUG("M4: C_COPYBUF offset=" << offset << " size=" << size
                                    << " copied=" << copy_size);
}
}  // namespace

// ── File copy on SD card ────────────────────────

namespace {
void cmd_copyfile() {
  // Protocol: [size, cmd_lo, cmd_hi, destfile\0srcfile\0]
  // |COPYF takes "src","dest", and the ROM (copy_file) puts the last BASIC
  // argument first in the packet.
  // Returns response[3] = 0 (OK) or error string
  if (g_m4board.sd_root_path.empty()) {
    respond_error("No SD path");
    return;
  }

  // Extract two null-terminated strings
  std::string const dst = extract_string(g_m4board.cmd_buf, 3);
  size_t const dst_end = 3 + dst.size() + 1;  // past the null terminator
  std::string src;
  if (dst_end < g_m4board.cmd_buf.size()) {
    src = extract_string(g_m4board.cmd_buf, dst_end);
  }
  if (src.empty() || dst.empty()) {
    respond_error("Missing src or dest filename");
    return;
  }

  std::string const src_full = resolve_path(src);
  std::string const dst_full = resolve_path(dst);
  if (src_full.empty() || dst_full.empty()) {
    respond_error("Invalid path");
    return;
  }

  try {
    if (!std::filesystem::exists(src_full)) {
      respond_error("Source not found");
      return;
    }

    std::filesystem::copy_file(
        src_full, dst_full, std::filesystem::copy_options::overwrite_existing);

    LOG_INFO("M4: C_COPYFILE " << src << " -> " << dst);
    g_m4board.response[0] = M4_OK;
    g_m4board.response[1] = 0;
    g_m4board.response[2] = 0;
    g_m4board.response[3] = 0;  // success
    g_m4board.response_len = 4;
  } catch (const std::system_error& e) {  // on Windows also: name not UTF-8
    respond_error(e.what());
  }
}
}  // namespace

// ── Get network configuration ───────────────────

namespace {
void cmd_getnetwork() {
  // Returns the network config structure (140 bytes):
  //   char name[16], ssid[32], password[64], ip[4], nm[4], gw[4],
  //   dns1[4], dns2[4], dhcp[4], timezone[4]
  // We fill in sensible emulator-side values.
  memset(g_m4board.response + 3, 0, 140);

  // Device name
  const char* name = "koncepcja-m4";
  strncpy(reinterpret_cast<char*>(g_m4board.response + 3), name, 15);

  // SSID
  const char* ssid = "emulated";
  strncpy(reinterpret_cast<char*>(g_m4board.response + 3 + 16), ssid, 31);

  // IP: 127.0.0.1 (loopback)
  g_m4board.response[3 + 112] = 127;
  g_m4board.response[3 + 113] = 0;
  g_m4board.response[3 + 114] = 0;
  g_m4board.response[3 + 115] = 1;

  // Netmask: 255.0.0.0
  g_m4board.response[3 + 116] = 255;

  // DHCP: 1 (enabled)
  g_m4board.response[3 + 132] = 1;

  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  g_m4board.response_len = 3 + 140;
  LOG_DEBUG("M4: C_GETNETWORK returned config struct");
}
}  // namespace

// ── ROM commands ────────────────────────────────

namespace {
void cmd_romlow() {
  // Protocol: [size, cmd_lo, cmd_hi, mode]
  // mode: 0 = system lower ROM, 1 = lower ROM from ROM board, 2 = hack menu
  // In emulation, we don't have separate lower ROM sources — just log it.
  int const mode = (g_m4board.cmd_buf.size() >= 4) ? g_m4board.cmd_buf[3] : 0;
  LOG_INFO("M4: C_ROMLOW mode=" << mode << " (no-op in emulation)");
  respond_ok();
}
}  // namespace

namespace {
void cmd_romcp() {
  // Protocol: [size, cmd_lo, cmd_hi, dest_hi, dest_lo, src_bank, src_hi,
  // src_lo,
  //            dest_bank, size_hi, size_lo]
  // Copies data within the M4 ROM RAM. In emulation, the ROM is managed by
  // the emulator directly, but we can honour copies within our ROM buffer.
  if (g_m4board.cmd_buf.size() < 11) {
    respond_error();
    return;
  }

  uint16_t const dest_off = (static_cast<uint16_t>(g_m4board.cmd_buf[3]) << 8) |
                            static_cast<uint16_t>(g_m4board.cmd_buf[4]);
  // src_bank = cmd_buf[5] (0 = M4 ROM)
  uint16_t const src_off = (static_cast<uint16_t>(g_m4board.cmd_buf[6]) << 8) |
                           static_cast<uint16_t>(g_m4board.cmd_buf[7]);
  // dest_bank = cmd_buf[8]
  uint16_t const size = (static_cast<uint16_t>(g_m4board.cmd_buf[9]) << 8) |
                        static_cast<uint16_t>(g_m4board.cmd_buf[10]);

  // We only support bank 0 (M4 ROM) — ROM is 16KB
  byte* rom = memmap_ROM[g_m4board.rom_slot];
  if (!rom) {
    LOG_DEBUG("M4: C_ROMCP — no ROM loaded in slot " << g_m4board.rom_slot);
    respond_error();
    return;
  }

  // Clamp to 16KB ROM size
  if (src_off + size > 0x4000 || dest_off + size > 0x4000) {
    LOG_ERROR("M4: C_ROMCP out of bounds (src=0x"
              << std::hex << src_off << " dst=0x" << dest_off
              << " size=" << std::dec << size << ")");
    respond_error();
    return;
  }

  memmove(rom + dest_off, rom + src_off, size);
  LOG_DEBUG("M4: C_ROMCP 0x" << std::hex << src_off << " -> 0x" << dest_off
                             << " size=" << std::dec << size);
  respond_ok();
}
}  // namespace

// ── ROM Management ──────────────────────────────

namespace {
void cmd_romsupdate() {
  // On real hardware, applies ROM configuration changes from the config buffer.
  // In emulation, ROM slots are managed by the emulator directly.
  respond_ok();
  LOG_DEBUG("M4: C_ROMSUPDATE (no-op in emulation)");
}
}  // namespace

// ── Remaining handlers ──────────────────────────

namespace {
// `t` as FatFs gives it: date in the high word, time in the low one.
uint32_t fat_time(std::filesystem::file_time_type t) {
  using Clock = std::filesystem::file_time_type::clock;
  // C++17 has no conversion between the two clocks: go by the distance to now.
  auto const when =
      std::chrono::system_clock::now() +
      std::chrono::duration_cast<std::chrono::system_clock::duration>(
          t - Clock::now());
  time_t const secs = std::chrono::system_clock::to_time_t(when);
  struct tm const* tm = localtime(&secs);
  if (!tm || tm->tm_year < 80) return 0;  // FAT starts in 1980
  uint32_t const date = static_cast<uint32_t>(
      ((tm->tm_year - 80) << 9) | ((tm->tm_mon + 1) << 5) | tm->tm_mday);
  uint32_t const time = static_cast<uint32_t>(
      (tm->tm_hour << 11) | (tm->tm_min << 5) | (tm->tm_sec / 2));
  return (date << 16) | time;
}

// Protocol: [size, cmd_lo, cmd_hi, "path"]
// Response: [3]=0, [4..7]=size, [8..9]=FAT date, [10..11]=FAT time,
//   [12]=attributes, [13..25]=8.3 name, [26..]=name; or [3]!=0, [4..]=message.
void cmd_fstat() {
  std::string const path = extract_string(g_m4board.cmd_buf, 3);
  M4Board::DirEntry entry{};
  uint32_t when = 0;
  uint8_t attributes = 0;
  std::error_code ec;

  if (in_container()) {
    std::string err;
    auto const files = disk_list_files(g_m4board.container_drive, err);
    auto const it = std::find_if(
        files.begin(), files.end(),
        [&](const auto& f) { return upper(f.display_name) == upper(path); });
    if (it == files.end()) {
      respond_error("File not found");
      return;
    }
    entry = {it->display_name, false, it->size_bytes};
    attributes = 0x01;  // read only
  } else {
    std::string const resolved = resolve_path(path);
    if (resolved.empty() || !std::filesystem::exists(resolved, ec)) {
      respond_error("File not found");
      return;
    }
    entry.name = host_name(std::filesystem::path(resolved));
    entry.is_dir = std::filesystem::is_directory(resolved, ec);
    if (entry.is_dir) {
      attributes = 0x10;
    } else {
      attributes = 0x20;  // archive
      auto const bytes = std::filesystem::file_size(resolved, ec);
      if (!ec) entry.size = static_cast<uint32_t>(bytes);
      auto const perms = std::filesystem::status(resolved, ec).permissions();
      if (!ec && (perms & std::filesystem::perms::owner_write) ==
                     std::filesystem::perms::none)
        attributes |= 0x01;
    }
    auto const written = std::filesystem::last_write_time(resolved, ec);
    if (!ec) when = fat_time(written);
  }

  respond_ok();
  uint8_t* const out = g_m4board.response;
  put_le32(out + 4, entry.size);
  put_le16(out + 8, static_cast<uint16_t>(when >> 16));
  put_le16(out + 10, static_cast<uint16_t>(when & 0xFFFF));
  out[12] = attributes;
  char padded[12];
  format_amsdos_83(entry.name, entry.is_dir, padded);
  std::string shorter(padded, 12);
  shorter.erase(std::remove(shorter.begin(), shorter.end(), ' '),
                shorter.end());
  if (shorter.back() == '.') shorter.pop_back();
  memcpy(out + 13, shorter.c_str(), shorter.size() + 1);
  // The field is 256 bytes in FatFs, the terminator included.
  size_t const len = std::min<size_t>(entry.name.size(), 255);
  memcpy(out + 26, entry.name.data(), len);
  out[26 + len] = 0;
  g_m4board.response_len = static_cast<int>(26 + len + 1);
}
}  // namespace

namespace {
void cmd_write2() {
  if (in_container()) {
    respond_error("Read-only container");
    return;
  }
  // C_WRITE2 is the buffered write counterpart to C_READ2.
  // The M4 ROM uses this for _cas_out_char buffered writes.
  // Same protocol as C_WRITE.
  cmd_write();
}
}  // namespace

// ── New command handlers ────────────────────────

namespace {
void cmd_config() {
  // Protocol: [size, 0xFE, 0x43, config_offset, data...]
  // The M4 ROM init sends C_CONFIG to populate its runtime data area
  // (jump vectors, ROM slot number, AMSDOS version, etc.) at ROM offset
  // 0x3400+.
  if (g_m4board.cmd_buf.size() < 4) {
    respond_error();
    return;
  }
  uint8_t const config_offset = g_m4board.cmd_buf[3];
  if (config_offset >= M4Board::CONFIG_SIZE) {
    respond_error();
    return;
  }
  size_t const data_len = g_m4board.cmd_buf.size() - 4;

  // Store in local config buffer
  size_t const max_len = std::min(
      data_len, static_cast<size_t>(M4Board::CONFIG_SIZE - config_offset));
  if (max_len > 0) {
    memcpy(g_m4board.config_buf + config_offset, &g_m4board.cmd_buf[4],
           max_len);
  }

  // Write to ROM data area at offset 0x3400 + config_offset
  // This populates jump_vec, rom_num, amsdos_ver, etc. that set_SDdrive reads

  byte* rom = memmap_ROM[g_m4board.rom_slot];
  if (rom && config_offset + max_len <= 0xC00) {  // stay within 16K ROM bounds
    memcpy(rom + 0x3400 + config_offset, &g_m4board.cmd_buf[4], max_len);
  }

  respond_ok();
  LOG_DEBUG("M4: C_CONFIG offset=" << (int)config_offset << " len=" << max_len
                                   << " slot=" << g_m4board.rom_slot);
}
}  // namespace

namespace {
void cmd_romwrite() {
  // C_ROMWRITE stores keyboard layout data — not needed for emulation
  respond_ok();
}
}  // namespace

namespace {
void cmd_eof() {
  // Protocol: [size, cmd_lo, cmd_hi, fd]
  if (g_m4board.cmd_buf.size() < 4) {
    respond_error();
    return;
  }
  int const handle = g_m4board.cmd_buf[3];
  if (handle < 0 || handle >= M4Board::MAX_FILES ||
      !g_m4board.open_files[handle]) {
    respond_error("Bad handle");
    return;
  }
  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  // Not feof(): that waits for a read past the end, and a seek clears it.
  FILE* f = g_m4board.open_files[handle];
  int const next = fgetc(f);
  if (next != EOF) ungetc(next, f);
  g_m4board.response[3] = next == EOF ? 1 : 0;
  g_m4board.response_len = 4;
}
}  // namespace

namespace {
void cmd_ftell() {
  // Protocol: [size, cmd_lo, cmd_hi, fd]
  if (g_m4board.cmd_buf.size() < 4) {
    respond_error();
    return;
  }
  int const handle = g_m4board.cmd_buf[3];
  if (handle < 0 || handle >= M4Board::MAX_FILES ||
      !g_m4board.open_files[handle]) {
    respond_error("Bad handle");
    return;
  }
  long const pos = ftell(g_m4board.open_files[handle]);
  if (pos < 0) {
    respond_error("ftell failed");
    return;
  }
  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  g_m4board.response[3] = static_cast<uint8_t>(pos & 0xFF);
  g_m4board.response[4] = static_cast<uint8_t>((pos >> 8) & 0xFF);
  g_m4board.response[5] = static_cast<uint8_t>((pos >> 16) & 0xFF);
  g_m4board.response[6] = static_cast<uint8_t>((pos >> 24) & 0xFF);
  g_m4board.response_len = 7;
}
}  // namespace

namespace {
void cmd_getpath() {
  // Return current working directory within virtual SD
  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;
  const std::string& dir = g_m4board.current_dir;
  size_t const max_len = static_cast<size_t>(M4Board::RESPONSE_SIZE - 4);
  size_t const len = std::min(dir.size(), max_len);
  memcpy(g_m4board.response + 3, dir.c_str(), len);
  g_m4board.response[3 + len] = 0;
  g_m4board.response_len = static_cast<int>(4 + len);
}
}  // namespace

namespace {
void cmd_dirsetargs() {
  // C_DIRSETARGS is sent before C_READDIR to start a new listing.
  // Populate the directory cache now so C_READDIR can iterate one-at-a-time.
  dir_populate(extract_string(g_m4board.cmd_buf, 3));
  respond_ok();
}
}  // namespace

namespace {
void cmd_free() {
  // Return free disk space as a string at rom_response[3+]
  g_m4board.response[0] = M4_OK;
  g_m4board.response[1] = 0;
  g_m4board.response[2] = 0;

  std::string const resolved = resolve_path("/");
  uint64_t free_kb = 0;
  if (!resolved.empty()) {
    try {
      auto si = std::filesystem::space(resolved);
      free_kb = si.available / 1024;
    } catch (const std::filesystem::filesystem_error&) {
    }
  }

  char buf[32];
  if (free_kb >= 1048576)
    snprintf(buf, sizeof(buf), "%lluG free",
             static_cast<unsigned long long>(free_kb / 1048576));
  else if (free_kb >= 1024)
    snprintf(buf, sizeof(buf), "%lluM free",
             static_cast<unsigned long long>(free_kb / 1024));
  else
    snprintf(buf, sizeof(buf), "%lluK free",
             static_cast<unsigned long long>(free_kb));

  size_t const len = strlen(buf);
  memcpy(g_m4board.response + 3, buf, len + 1);
  g_m4board.response_len = static_cast<int>(4 + len);
}
}  // namespace

// ── Public API ──────────────────────────────────

void m4board_reset() {
  if (in_container()) container_exit();
  g_m4board.cmd_buf.clear();
  g_m4board.cmd_pending = false;
  g_m4board.current_dir = "/";
  memset(g_m4board.response, 0, M4Board::RESPONSE_SIZE);
  g_m4board.response_len = 0;
  memset(g_m4board.config_buf, 0, M4Board::CONFIG_SIZE);
  g_m4board.dir_entries.clear();
  g_m4board.dir_index = 0;
  g_m4board.dir_ready = false;
  g_m4board.activity_frames = 0;
  g_m4board.last_op = M4Board::LastOp::NONE;
  g_m4board.last_filename.clear();
  g_m4board.cmd_count = 0;
  g_m4board.network_enabled = true;  // |WIFI,0 resets on power cycle
  m4_close_all_sockets();
}

void m4board_cleanup() {
  if (in_container()) container_exit();
  for (auto& open_file : g_m4board.open_files) {
    if (open_file) {
      fclose(open_file);
      open_file = nullptr;
    }
  }
  m4_close_all_sockets();
}

void m4board_data_out(byte val) { g_m4board.cmd_buf.push_back(val); }

void m4board_execute() {
  // Protocol: [size_prefix, cmd_lo, cmd_hi, data...]
  // The M4 ROM sends a size byte at position 0, then the 16-bit command at 1-2.
  // Direct I/O sends 0x00 as the size prefix.
  if (g_m4board.cmd_buf.size() < 3) {
    g_m4board.cmd_buf.clear();
    return;
  }

  uint16_t const cmd =
      g_m4board.cmd_buf[1] | (static_cast<uint16_t>(g_m4board.cmd_buf[2]) << 8);

  LOG_DEBUG("M4: exec cmd=0x" << std::hex << cmd << std::dec);

  memset(g_m4board.response, 0, M4Board::RESPONSE_SIZE);
  g_m4board.response_len = 0;

  // Activity tracking
  g_m4board.cmd_count++;
  g_m4board.activity_frames = 30;  // ~0.6s at 50fps
  g_m4board.last_op = M4Board::LastOp::CMD;

  switch (cmd) {
    case C_VERSION:
      cmd_version();
      break;
    case C_CD:
      cmd_cd();
      break;
    case C_READDIR:
      cmd_readdir();
      g_m4board.last_op = M4Board::LastOp::DIR;
      break;
    case C_OPEN:
      cmd_open();
      break;
    case C_CLOSE:
      cmd_close();
      break;
    case C_READ:
      cmd_read();
      g_m4board.last_op = M4Board::LastOp::READ;
      break;
    case C_READ2:
      cmd_read2();
      g_m4board.last_op = M4Board::LastOp::READ;
      break;
    case C_READSECTOR:
      cmd_readsector();
      g_m4board.last_op = M4Board::LastOp::READ;
      break;
    case C_WRITESECTOR:
      cmd_writesector();
      g_m4board.last_op = M4Board::LastOp::WRITE;
      break;
    case C_FORMATTRACK:
      cmd_formattrack();
      break;
    case C_WRITE:
      cmd_write();
      g_m4board.last_op = M4Board::LastOp::WRITE;
      break;
    case C_WRITE2:
      cmd_write2();
      g_m4board.last_op = M4Board::LastOp::WRITE;
      break;
    case C_SEEK:
      cmd_seek();
      break;
    case C_EOF:
      cmd_eof();
      break;
    case C_FREE:
      cmd_free();
      break;
    case C_FSIZE:
      cmd_fsize();
      break;
    case C_FSTAT:
      cmd_fstat();
      break;
    case C_FTELL:
      cmd_ftell();
      break;
    case C_ERASEFILE:
      cmd_erasefile();
      break;
    case C_RENAME:
      cmd_rename();
      break;
    case C_MAKEDIR:
      cmd_makedir();
      break;
    case C_GETPATH:
      cmd_getpath();
      break;
    case C_HTTPGET:
      cmd_httpget();
      break;
    case C_HTTPGETMEM:
      cmd_httpgetmem();
      break;
    case C_DIRSETARGS:
      cmd_dirsetargs();
      g_m4board.last_op = M4Board::LastOp::DIR;
      break;
    case C_SDREAD:
      cmd_sdread();
      g_m4board.last_op = M4Board::LastOp::READ;
      break;
    case C_SDWRITE:
      cmd_sdwrite();
      g_m4board.last_op = M4Board::LastOp::WRITE;
      break;
    case C_SETNETWORK:
      cmd_setnetwork();
      break;
    case C_M4OFF:
      cmd_m4off();
      break;
    case C_NETSTAT:
      cmd_netstat();
      break;
    case C_TIME:
      cmd_time();
      break;
    case C_NETSOCKET:
      cmd_netsocket();
      break;
    case C_NETCONNECT:
      cmd_netconnect();
      break;
    case C_NETCLOSE:
      cmd_netclose();
      break;
    case C_NETSEND:
      cmd_netsend();
      break;
    case C_NETRECV:
      cmd_netrecv();
      break;
    case C_NETHOSTIP:
      cmd_nethostip();
      break;
    case C_NETRSSI:
      cmd_netrssi();
      break;
    case C_NETBIND:
      cmd_netbind();
      break;
    case C_NETLISTEN:
      cmd_netlisten();
      break;
    case C_NETACCEPT:
      cmd_netaccept();
      break;
    case C_GETNETWORK:
      cmd_getnetwork();
      break;
    case C_WIFIPOW:
      cmd_wifipow();
      break;
    case C_NMI:
      cmd_nmi();
      break;
    case C_UPGRADE:
      cmd_upgrade();
      break;
    case C_COPYBUF:
      cmd_copybuf();
      break;
    case C_COPYFILE:
      cmd_copyfile();
      g_m4board.last_op = M4Board::LastOp::WRITE;
      break;
    case C_ROMLOW:
      cmd_romlow();
      break;
    case C_ROMCP:
      cmd_romcp();
      break;
    case C_ROMSUPDATE:
      cmd_romsupdate();
      break;
    case C_CONFIG:
      cmd_config();
      break;
    case C_ROMWRITE:
      cmd_romwrite();
      break;
    default:
      LOG_DEBUG("M4: unknown command 0x" << std::hex << cmd);
      respond_error();
      break;
  }

  g_m4board.cmd_buf.clear();
}

void m4board_write_response(byte* rom_base) {
  if (!rom_base || g_m4board.response_len == 0) return;
  // Write response at offset &2800 within the ROM (maps to &E800 in CPC address
  // space) The M4 ROM link table at &FF02 points to &E800 = ROM base + &2800
  int const offset = 0x2800;
  int const len = std::min(g_m4board.response_len, M4Board::RESPONSE_SIZE);
  memcpy(rom_base + offset, g_m4board.response, len);
}

std::string m4board_find_rom(const std::string& rom_path,
                             const std::string& resources_path) {
  // rom_path first (where the other CPC ROMs live), then the bundled
  // resources/roms. M4ROM.BIN is the name real M4 dumps ship under.
  for (const char* name : {"m4board.rom", "M4ROM.BIN"}) {
    std::string candidate = rom_path + "/" + name;
    if (std::filesystem::exists(candidate)) return candidate;
    candidate = resources_path + "/roms/" + name;
    if (std::filesystem::exists(candidate)) return candidate;
  }
  return "";
}

void m4board_load_rom(byte** rom_map, const std::string& rom_path,
                      const std::string& resources_path) {
  if (!g_m4board.enabled) return;

  int const slot = g_m4board.rom_slot;
  if (slot < 0 || slot >= 256) return;

  // Override any existing ROM in this slot (like real hardware on the expansion
  // bus)
  if (rom_map[slot] != nullptr) {
    LOG_INFO("M4: overriding ROM in slot " << slot
                                           << " (expansion bus priority)");
    delete[] rom_map[slot];
    rom_map[slot] = nullptr;
  }

  const std::string found_path = m4board_find_rom(rom_path, resources_path);

  if (found_path.empty()) {
    LOG_ERROR("M4: ROM file not found (searched for m4board.rom / M4ROM.BIN in "
              << rom_path << ")");
    return;
  }

  FILE* fp = fopen(found_path.c_str(), "rb");
  if (!fp) {
    LOG_ERROR("M4: cannot open ROM file: " << found_path);
    return;
  }

  byte* rom_data = new byte[16384];
  memset(rom_data, 0xFF, 16384);
  size_t const read = fread(rom_data, 1, 16384, fp);
  fclose(fp);

  if (read < 128 || !(rom_data[0] <= 0x02)) {
    LOG_ERROR("M4: invalid ROM file: " << found_path);
    delete[] rom_data;
    return;
  }

  // On real hardware, the M4 firmware (ESP8266) pre-fills runtime data in the
  // ROM image before the CPC boots. The ROM's init sends C_CONFIG commands to
  // populate the data area at offset 0x3400+ (jump vectors, ROM slot number,
  // AMSDOS version). Then set_SDdrive (offset 0x798) patches the CAS firmware
  // jumpblock (&BC77+) so CAT/LOAD/SAVE go through the M4. This works now
  // because cmd_config() fills the ROM data area — no need to disable
  // set_SDdrive.

  // Patch the init return (offset 0x268: AND A / SCF / RET) to jump to a boot
  // message routine. We use offset 0x3800 (CPC &F800) — NOT the response area
  // at 0x2800 (&E800), because the ROM's own init code writes 0xFF there.
  rom_data[0x0268] = 0xC3;  // JP &F800
  rom_data[0x0269] = 0x00;
  rom_data[0x026A] = 0xF8;

  // Boot message: two-stage approach because code in upper ROM space (&C000+)
  // becomes inaccessible when TXT OUTPUT pages out the ROM to write screen
  // memory. Stage 1 (ROM &F800): saves DE, copies stage 2 + string to RAM
  // &8000, jumps there. Stage 2 (RAM &8000): prints string via CALL &BB5A,
  // restores DE, SCF/RET. DE must be preserved — the firmware uses it to track
  // free memory after ROM init.
  static const uint8_t stage1[] = {
      0xD5,              // PUSH DE (save firmware memory pointer)
      0x21, 0x0F, 0xF8,  // LD HL, &F80F  (stage2 source in ROM)
      0x11, 0x00, 0x80,  // LD DE, &8000   (dest in RAM)
      0x01, 0x27, 0x00,  // LD BC, 39      (stage2 + string size)
      0xED, 0xB0,        // LDIR
      0xC3, 0x00, 0x80,  // JP &8000
  };
  // Stage 2: print boot message from RAM, restore DE, signal success.
  static const uint8_t stage2[] = {
      0x21, 0x12, 0x80,  // LD HL, &8012  (string in RAM at &8000+18)
      0x7E,              // loop: LD A, (HL)
      0xB7,              // OR A
      0x28, 0x08,        // JR Z, +8 → done
      0xE5,              // PUSH HL
      0xCD, 0x5A, 0xBB,  // CALL &BB5A (TXT OUTPUT)
      0xE1,              // POP HL
      0x23,              // INC HL
      0x18, 0xF4,        // JR loop
      0xD1,              // done: POP DE (restore firmware memory pointer)
      0x37,              // SCF (ROM init success)
      0xC9,              // RET
  };
  static const char boot_msg[] = "\r\nEmulated M4 v2.0\r\n";

  memcpy(rom_data + 0x3800, stage1, sizeof(stage1));  // 15 bytes
  memcpy(rom_data + 0x380F, stage2, sizeof(stage2));  // 18 bytes
  memcpy(rom_data + 0x380F + sizeof(stage2), boot_msg,
         sizeof(boot_msg));  // 21 bytes

  rom_map[slot] = rom_data;
  g_m4board.rom_auto_loaded = true;
  LOG_INFO("M4: auto-loaded ROM from " << found_path << " into slot " << slot);
}

void m4board_unload_rom(byte** rom_map) {
  if (!g_m4board.rom_auto_loaded) return;

  int const slot = g_m4board.rom_slot;
  if (slot >= 0 && slot < 256 && rom_map[slot] != nullptr) {
    delete[] rom_map[slot];
    rom_map[slot] = nullptr;
    LOG_INFO("M4: unloaded ROM from slot " << slot);
  }
  g_m4board.rom_auto_loaded = false;
}

// ── I/O dispatch registration ──────────────────

#include "io_dispatch.h"

namespace {
bool m4board_out_handler_fe(reg_pair port, byte val) {
  if (port.b.l != 0x00) return false;
  m4board_data_out(val);
  return true;
}
}  // namespace

namespace {
bool m4board_out_handler_fc(reg_pair /*port*/, byte /*val*/) {
  m4board_execute();
  // Write response into M4 ROM overlay

  if (memmap_ROM[g_m4board.rom_slot]) {
    m4board_write_response(memmap_ROM[g_m4board.rom_slot]);
  }
  return true;
}
}  // namespace

void m4board_register_io() {
  io_register_out(0xFE, m4board_out_handler_fe, &g_m4board.enabled,
                  "M4 Board Data");
  io_register_out(0xFC, m4board_out_handler_fc, &g_m4board.enabled,
                  "M4 Board Kick");
}
