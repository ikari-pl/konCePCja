/* konCePCja - Amstrad CPC Emulator
   M4 Board — Embedded HTTP server

   Serves a web interface compatible with the real M4 Board's HTTP API.
   The real M4 uses lwIP httpd with SSI; we serve a modern single-page
   app with JSON endpoints that matches the API shape expected by cpcxfer
   and the M4 Board Android app.

   Key API endpoints (matching real M4):
   - GET /sd/m4/dir.txt     — directory listing (line-per-entry)
   - GET /config.cgi?ls=X   — change directory + redirect
   - GET /config.cgi?cd=X   — CD on CPC
   - GET /config.cgi?run2=X — remote run file
   - GET /config.cgi?rm=X   — delete file
   - GET /sd/<path>          — download file from SD
   - POST /                  — upload file (multipart/form-data)
   - POST /upload.html       — upload file (form action target)
   - GET /status             — JSON status (extension)
   - POST /reset             — reset CPC (extension)
*/

#include "m4board_http.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <sstream>
#include <string>
#include <system_error>

#include "autotype.h"
#include "kcpc/kcpc_host.h"
#include "koncepcja.h"
#include "log.h"
#include "m4board.h"
#include "m4board_web_assets.h"
#include "rom_identify.h"
#include "subcycle/machine.h"
#include "z80_view.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

extern t_CPC CPC;

namespace {
// The /preview.bmp picture: the machine's frame, each row shown twice.
constexpr int kPreviewWidth = subcycle::kFbWidth;
constexpr int kPreviewHeight = subcycle::kFbHeight * 2;
}  // namespace
extern byte* memmap_ROM[256];

// Largest request body: room for any disc, cartridge, ROM pack or flux image.
static constexpr uint64_t MAX_BODY = 64ULL * 1024 * 1024;
static constexpr size_t MAX_HEADERS = 64 * 1024;

M4HttpServer g_m4_http;

// ── Minimal SHA-1 (RFC 3174) ─────────────────────────────
// Only used for WebSocket handshake (one hash per connection).

namespace {
void sha1(const uint8_t* msg, size_t len, uint8_t out[20]) {
  uint32_t h0 = 0x67452301, h1 = 0xEFCDAB89, h2 = 0x98BADCFE, h3 = 0x10325476,
           h4 = 0xC3D2E1F0;
  size_t const padded_len = (((len + 8) / 64) + 1) * 64;
  std::vector<uint8_t> buf(padded_len, 0);
  memcpy(buf.data(), msg, len);
  buf[len] = 0x80;
  uint64_t const bits = static_cast<uint64_t>(len) * 8;
  for (int i = 0; i < 8; i++)
    buf[padded_len - 1 - i] = static_cast<uint8_t>(bits >> (i * 8));

  auto rotl = [](uint32_t v, int n) -> uint32_t {
    return (v << n) | (v >> (32 - n));
  };

  for (size_t chunk = 0; chunk < padded_len; chunk += 64) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++)
      w[i] = (static_cast<uint32_t>(buf[chunk + (i * 4)]) << 24) |
             (static_cast<uint32_t>(buf[chunk + (i * 4) + 1]) << 16) |
             (static_cast<uint32_t>(buf[chunk + (i * 4) + 2]) << 8) |
             static_cast<uint32_t>(buf[chunk + (i * 4) + 3]);
    for (int i = 16; i < 80; i++)
      w[i] = rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);

    uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
    for (int i = 0; i < 80; i++) {
      uint32_t f, k;
      if (i < 20) {
        f = (b & c) | (~b & d);
        k = 0x5A827999;
      } else if (i < 40) {
        f = b ^ c ^ d;
        k = 0x6ED9EBA1;
      } else if (i < 60) {
        f = (b & c) | (b & d) | (c & d);
        k = 0x8F1BBCDC;
      } else {
        f = b ^ c ^ d;
        k = 0xCA62C1D6;
      }
      uint32_t const tmp = rotl(a, 5) + f + e + k + w[i];
      e = d;
      d = c;
      c = rotl(b, 30);
      b = a;
      a = tmp;
    }
    h0 += a;
    h1 += b;
    h2 += c;
    h3 += d;
    h4 += e;
  }
  for (int i = 0; i < 4; i++) {
    out[i] = static_cast<uint8_t>(h0 >> (24 - (i * 8)));
    out[4 + i] = static_cast<uint8_t>(h1 >> (24 - (i * 8)));
    out[8 + i] = static_cast<uint8_t>(h2 >> (24 - (i * 8)));
    out[12 + i] = static_cast<uint8_t>(h3 >> (24 - (i * 8)));
    out[16 + i] = static_cast<uint8_t>(h4 >> (24 - (i * 8)));
  }
}
}  // namespace

namespace {
std::string base64_encode(const uint8_t* data, size_t len) {
  static const char* t =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string r;
  for (size_t i = 0; i < len; i += 3) {
    uint32_t n = static_cast<uint32_t>(data[i]) << 16;
    if (i + 1 < len) n |= static_cast<uint32_t>(data[i + 1]) << 8;
    if (i + 2 < len) n |= static_cast<uint32_t>(data[i + 2]);
    r += t[(n >> 18) & 63];
    r += t[(n >> 12) & 63];
    r += (i + 1 < len) ? t[(n >> 6) & 63] : '=';
    r += (i + 2 < len) ? t[n & 63] : '=';
  }
  return r;
}
}  // namespace

// Build WebSocket accept key from client's Sec-WebSocket-Key
namespace {
std::string ws_accept_key(const std::string& client_key) {
  std::string concat = client_key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
  uint8_t hash[20];
  sha1(reinterpret_cast<const uint8_t*>(concat.data()), concat.size(), hash);
  return base64_encode(hash, 20);
}
}  // namespace

// ws_send_binary is defined after sock_t (see below)

// ── Platform socket helpers ──────────────────────────────

#ifdef _WIN32
using sock_t = SOCKET;
static constexpr sock_t BAD_SOCK = INVALID_SOCKET;
static void close_sock(sock_t s) { closesocket(s); }
static int sock_send(sock_t s, const void* buf, int len) {
  const char* p = static_cast<const char*>(buf);
  int remaining = len;
  while (remaining > 0) {
    int n = ::send(s, p, remaining, 0);
    if (n <= 0) return n;
    p += n;
    remaining -= n;
  }
  return len;
}
namespace {
int sock_recv(sock_t s, void* buf, int len) {
  return ::recv(s, static_cast<char*>(buf), len, 0);
}
}  // namespace
#else
using sock_t = int;
namespace {
void close_sock(sock_t s) { ::close(s); }
}  // namespace
namespace {
int sock_send(sock_t s, const void* buf, int len) {
  const char* p = static_cast<const char*>(buf);
  int remaining = len;
  while (remaining > 0) {
#ifdef __APPLE__
    // macOS doesn't support MSG_NOSIGNAL; SO_NOSIGPIPE is set per-socket
    // instead.
    int const n =
        static_cast<int>(::send(s, p, static_cast<size_t>(remaining), 0));
#else
    int const n = static_cast<int>(
        ::send(s, p, static_cast<size_t>(remaining), MSG_NOSIGNAL));
#endif
    if (n <= 0) return n;
    p += n;
    remaining -= n;
  }
  return len;
}
}  // namespace
namespace {
int sock_recv(sock_t s, void* buf, int len) {
  return static_cast<int>(::read(s, buf, static_cast<size_t>(len)));
}
}  // namespace
#endif

namespace {

std::string lowercase(std::string s) {
  for (auto& c : s)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// The value of header `name` (lower case) in the header lines of `raw`, or ""
// when it is absent. Blanks around the value go, cpcxfer's extra CR included.
std::string header_value(const std::string& raw, const std::string& name) {
  size_t const end = raw.find("\r\n\r\n");
  size_t pos = raw.find("\r\n");
  while (pos != std::string::npos && pos < end) {
    size_t const start = pos + 2;
    pos = raw.find("\r\n", start);
    std::string const line = raw.substr(start, pos - start);
    size_t const colon = line.find(':');
    if (colon == std::string::npos || lowercase(line.substr(0, colon)) != name)
      continue;
    size_t const first = line.find_first_not_of(" \t\r", colon + 1);
    if (first == std::string::npos) return "";
    return line.substr(first, line.find_last_not_of(" \t\r") - first + 1);
  }
  return "";
}

// Reads one request into `raw`: its headers and exactly the body they
// announce. Returns 0, or the HTTP status that refuses it. `raw` is empty when
// the client sent nothing.
int receive_request(sock_t client, std::string& raw,
                    const std::atomic<bool>& running) {
  char buf[16384];
  size_t total = 0;  // headers and body; 0 until the headers are complete
  while (total == 0 || raw.size() < total) {
    int const n = running.load() ? sock_recv(client, buf, sizeof(buf)) : 0;
    if (n <= 0) return 400;  // closed or stalled before the end
    raw.append(buf, static_cast<size_t>(n));
    if (total != 0) continue;

    size_t const headers_end = raw.find("\r\n\r\n");
    if (headers_end == std::string::npos) {
      if (raw.size() > MAX_HEADERS) return 431;
      continue;
    }
    uint64_t body = 0;
    std::string const length = header_value(raw, "content-length");
    if (length.find_first_not_of("0123456789") != std::string::npos) return 400;
    for (char const c : length) {
      body = (body * 10) + static_cast<uint64_t>(c - '0');
      if (body > MAX_BODY) return 413;
    }
    total = headers_end + 4 + static_cast<size_t>(body);
  }
  raw.resize(total);
  return 0;
}

// Reads what a refused client is still sending, for a few seconds at most:
// closing a socket with unread input resets the connection, which can destroy
// the reply before the client reads it.
void drain_refused(sock_t client, const std::atomic<bool>& running) {
  ::shutdown(client, 1);  // SHUT_WR, SD_SEND on Windows
#ifdef _WIN32
  DWORD const quiet = 500;
#else
  timeval const quiet{0, 500000};
#endif
  setsockopt(client, SOL_SOCKET, SO_RCVTIMEO,
             reinterpret_cast<const char*>(&quiet), sizeof(quiet));
  auto const deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  char buf[16384];
  while (running.load() && std::chrono::steady_clock::now() < deadline &&
         sock_recv(client, buf, sizeof(buf)) > 0) {
  }
}

// Whether `host` (a Host header) can only mean this server. A web site can
// point a name of its own at this machine, but not an IP address, a name
// without a dot, or one from the reserved local domains.
bool is_local_host(const std::string& host) {
  if (!host.empty() && host.front() == '[') return true;  // IPv6 address
  std::string const name = lowercase(host.substr(0, host.find(':')));
  if (name.find('.') == std::string::npos) return true;
  if (name.find_first_not_of("0123456789.") == std::string::npos) return true;
  for (const char* domain :
       {".localhost", ".local", ".lan", ".internal", ".home.arpa"}) {
    std::string const suffix = domain;
    if (name.size() > suffix.size() &&
        name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0)
      return true;
  }
  return false;
}

// Whether `url` (an Origin or Referer header) is on the server the request
// was sent to: the server's own page has the origin "http://<Host>".
bool on_host(const std::string& url, const std::string& host) {
  size_t const scheme = url.find("://");
  if (scheme == std::string::npos) return false;
  size_t const at = scheme + 3;
  return lowercase(url.substr(at, url.find('/', at) - at)) == lowercase(host);
}

// Browsers name themselves "Mozilla/...", and so does PowerShell, whose
// Invoke-WebRequest and `curl` are tools and not a web page's.
bool is_browser(const std::string& user_agent) {
  return user_agent.rfind("Mozilla/", 0) == 0 &&
         user_agent.find("PowerShell/") == std::string::npos;
}

bool is_page_path(const std::string& path) {
  return path == "/" || path == "/index.html" || path == "/index.shtml" ||
         path == "/files.shtml" || path == "/roms.shtml" ||
         path == "/control.shtml" || path == "/settings.shtml" ||
         path == "/upload.html";
}

}  // namespace

// Send a WebSocket binary frame (opcode 0x02)
namespace {
bool ws_send_binary(sock_t fd, const void* data, size_t len) {
  uint8_t header[10];
  int hlen = 0;
  header[0] = 0x82;  // FIN + opcode binary
  if (len < 126) {
    header[1] = static_cast<uint8_t>(len);
    hlen = 2;
  } else if (len < 65536) {
    header[1] = 126;
    header[2] = static_cast<uint8_t>((len >> 8) & 0xFF);
    header[3] = static_cast<uint8_t>(len & 0xFF);
    hlen = 4;
  } else {
    header[1] = 127;
    for (int i = 0; i < 8; i++)
      header[2 + i] = static_cast<uint8_t>((len >> ((7 - i) * 8)) & 0xFF);
    hlen = 10;
  }
  if (sock_send(fd, header, hlen) < 0) return false;
  if (len > 0 && sock_send(fd, data, static_cast<int>(len)) < 0) return false;
  return true;
}
}  // namespace

// ── JSON string escaping ─────────────────────────────────

namespace {
std::string json_escape(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char const c : s) {
    switch (c) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (c < 0x20) {
          char buf[8];
          snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out += static_cast<char>(c);
        }
        break;
    }
  }
  return out;
}
}  // namespace

// ── URL decoding ─────────────────────────────────────────

std::string M4HttpServer::url_decode(const std::string& str) {
  std::string result;
  result.reserve(str.size());
  for (size_t i = 0; i < str.size(); i++) {
    if (str[i] == '%' && i + 2 < str.size()) {
      int hi = 0, lo = 0;
      char const c1 = str[i + 1];
      char const c2 = str[i + 2];
      if (c1 >= '0' && c1 <= '9') {
        hi = c1 - '0';
      } else if (c1 >= 'a' && c1 <= 'f') {
        hi = c1 - 'a' + 10;
      } else if (c1 >= 'A' && c1 <= 'F') {
        hi = c1 - 'A' + 10;
      } else {
        result += str[i];
        continue;
      }
      if (c2 >= '0' && c2 <= '9') {
        lo = c2 - '0';
      } else if (c2 >= 'a' && c2 <= 'f') {
        lo = c2 - 'a' + 10;
      } else if (c2 >= 'A' && c2 <= 'F') {
        lo = c2 - 'A' + 10;
      } else {
        result += str[i];
        continue;
      }
      result += static_cast<char>((hi << 4) | lo);
      i += 2;
    } else if (str[i] == '+') {
      result += ' ';
    } else {
      result += str[i];
    }
  }
  return result;
}

std::string M4HttpServer::get_query_param(const std::string& query,
                                          const std::string& key) {
  size_t pos = 0;
  while (pos < query.size()) {
    size_t const eq = query.find('=', pos);
    size_t amp = query.find('&', pos);
    if (amp == std::string::npos) amp = query.size();
    if (eq != std::string::npos && eq < amp) {
      std::string const k = query.substr(pos, eq - pos);
      std::string const v = query.substr(eq + 1, amp - eq - 1);
      if (k == key) return url_decode(v);
    } else {
      // key with no value (e.g., ?ls)
      std::string const k = query.substr(pos, amp - pos);
      if (k == key) return "";
    }
    pos = amp + 1;
  }
  return "";
}

// Check whether a query string contains a specific key (exact match, not
// substring).
namespace {
bool has_query_key(const std::string& query, const std::string& key) {
  size_t pos = 0;
  while (pos < query.size()) {
    size_t const eq = query.find('=', pos);
    size_t amp = query.find('&', pos);
    if (amp == std::string::npos) amp = query.size();
    if (eq != std::string::npos && eq < amp) {
      if (query.substr(pos, eq - pos) == key) return true;
    } else {
      if (query.substr(pos, amp - pos) == key) return true;
    }
    pos = amp + 1;
  }
  return false;
}
}  // namespace

std::string M4HttpServer::mime_type_for(const std::string& path) {
  auto ext_pos = path.rfind('.');
  if (ext_pos == std::string::npos) return "application/octet-stream";
  std::string ext = path.substr(ext_pos);
  // Lowercase the extension
  for (auto& c : ext)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

  if (ext == ".html" || ext == ".htm" || ext == ".shtml")
    return "text/html; charset=utf-8";
  if (ext == ".css") return "text/css; charset=utf-8";
  if (ext == ".js") return "application/javascript; charset=utf-8";
  if (ext == ".json") return "application/json; charset=utf-8";
  if (ext == ".png") return "image/png";
  if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
  if (ext == ".gif") return "image/gif";
  if (ext == ".ico") return "image/x-icon";
  if (ext == ".svg") return "image/svg+xml";
  if (ext == ".txt") return "text/plain; charset=utf-8";
  if (ext == ".bin" || ext == ".rom") return "application/octet-stream";
  if (ext == ".dsk") return "application/octet-stream";
  if (ext == ".sna") return "application/octet-stream";
  if (ext == ".cdt") return "application/octet-stream";
  if (ext == ".cpr") return "application/octet-stream";
  if (ext == ".bas") return "text/plain; charset=utf-8";
  return "application/octet-stream";
}

// ── HTTP request parsing ─────────────────────────────────

bool M4HttpServer::parse_request(const std::string& raw, HttpRequest& req) {
  // Find end of request line
  size_t const line_end = raw.find("\r\n");
  if (line_end == std::string::npos) return false;

  std::string const request_line = raw.substr(0, line_end);

  // Parse: METHOD /path HTTP/1.x
  size_t const sp1 = request_line.find(' ');
  size_t const sp2 = request_line.rfind(' ');
  if (sp1 == std::string::npos || sp1 == sp2) return false;

  req.method = request_line.substr(0, sp1);
  std::string const full_path = request_line.substr(sp1 + 1, sp2 - sp1 - 1);

  // Split path and query string
  size_t const qpos = full_path.find('?');
  if (qpos != std::string::npos) {
    req.path = full_path.substr(0, qpos);
    req.query_string = full_path.substr(qpos + 1);
  } else {
    req.path = full_path;
  }

  // Parse headers
  size_t const headers_end = raw.find("\r\n\r\n", line_end);
  if (headers_end == std::string::npos) return false;

  req.host = header_value(raw, "host");
  req.origin = header_value(raw, "origin");
  req.referer = header_value(raw, "referer");
  req.user_agent = header_value(raw, "user-agent");
  req.sec_fetch_site = lowercase(header_value(raw, "sec-fetch-site"));
  req.sec_fetch_mode = lowercase(header_value(raw, "sec-fetch-mode"));
  req.sec_fetch_dest = lowercase(header_value(raw, "sec-fetch-dest"));

  std::string const headers_block =
      raw.substr(line_end, headers_end - line_end);
  // Parse Content-Type and the WebSocket headers
  std::istringstream hstream(headers_block);
  std::string hline;
  while (std::getline(hstream, hline)) {
    if (!hline.empty() && hline.back() == '\r') hline.pop_back();
    // Case-insensitive header matching
    //
    // clang-tidy FP — variable is mutated
    // (out-param/compound-assign/loop/reference)
    // NOLINTNEXTLINE(misc-const-correctness)
    std::string lower_line = hline;
    for (auto& c : lower_line)
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower_line.substr(0, 14) == "content-type: ") {
      req.content_type = hline.substr(14);
      // Extract multipart boundary
      size_t const bp = lower_line.find("boundary=");
      if (bp != std::string::npos) {
        req.boundary = req.content_type.substr(bp - 14 + 9);
        // Remove quotes if present
        if (!req.boundary.empty() && req.boundary.front() == '"') {
          req.boundary = req.boundary.substr(1);
          auto qp = req.boundary.find('"');
          if (qp != std::string::npos)
            req.boundary = req.boundary.substr(0, qp);
        }
        // Trim trailing parameters (e.g. "; charset=utf-8")
        auto semi = req.boundary.find(';');
        if (semi != std::string::npos)
          req.boundary = req.boundary.substr(0, semi);
      }
    }
    // Detect WebSocket upgrade
    if (lower_line == "upgrade: websocket") {
      req.is_websocket_upgrade = true;
    }
    if (lower_line.substr(0, 20) == "sec-websocket-key: ") {
      req.websocket_key = hline.substr(20);
      // Trim trailing whitespace
      while (!req.websocket_key.empty() && req.websocket_key.back() <= ' ')
        req.websocket_key.pop_back();
    }
  }

  // Body starts after \r\n\r\n
  size_t const body_start = headers_end + 4;
  if (body_start < raw.size()) {
    req.body = raw.substr(body_start);
  }

  return true;
}

// Whether a page of another web site made this request. Browsers say so
// themselves; cpcxfer, the Android app, curl and PowerShell send none of the
// headers that make a request look like a browser's.
bool M4HttpServer::from_another_site(const HttpRequest& req) {
  if (!req.host.empty() && !is_local_host(req.host)) return true;
  if (!req.origin.empty() && !on_host(req.origin, req.host)) return true;
  // Browsers send Sec-Fetch-Site only to addresses they trust, such as
  // localhost, and Origin not with every request. What is left then is the
  // page a browser names as the one it comes from.
  if (req.sec_fetch_site.empty() && req.origin.empty() &&
      is_browser(req.user_agent))
    return (req.method != "GET" || !is_page_path(req.path)) &&
           !on_host(req.referer, req.host);
  if (req.sec_fetch_site.empty() || req.sec_fetch_site == "same-origin" ||
      req.sec_fetch_site == "none")
    return false;
  // Following a link to the web page is harmless: loading it changes nothing.
  return req.method != "GET" || !is_page_path(req.path) ||
         req.sec_fetch_mode != "navigate" || req.sec_fetch_dest != "document";
}

bool M4HttpServer::admit_request(int receive_status, const std::string& raw,
                                 HttpRequest& req, HttpResponse& refusal) {
  refusal.content_type = "text/plain";
  if (receive_status == 0 && !parse_request(raw, req)) receive_status = 400;
  switch (receive_status) {
    case 0:
      break;
    case 413:
      refusal.status = 413;
      refusal.status_text = "Payload Too Large";
      refusal.body = "The request is larger than " +
                     std::to_string(MAX_BODY / (1024 * 1024)) + " MB\n";
      return false;
    case 431:
      refusal.status = 431;
      refusal.status_text = "Request Header Fields Too Large";
      refusal.body = "Request headers too large\n";
      return false;
    default:
      refusal.status = 400;
      refusal.status_text = "Bad Request";
      refusal.body = "Incomplete or malformed request\n";
      return false;
  }
  if (from_another_site(req)) {
    LOG_INFO("M4 HTTP: refused a request from another web site (host \""
             << req.host << "\", origin \"" << req.origin << "\")");
    refusal.status = 403;
    refusal.status_text = "Forbidden";
    refusal.body =
        "Request from another web site refused. To open this server under a "
        "host name it does not know, use its IP address. To open a file or a "
        "command, start from the page at /.\n";
    return false;
  }
  return true;
}

// ── M4-compatible directory listing ──────────────────────
// Format: first line is current directory, then name,type,size per line
// type: 0=directory, 1=file

std::string M4HttpServer::build_dir_txt(const std::string& web_path) {
  if (g_m4board.sd_root_path.empty()) return "/\n";

  // Determine which directory to list
  std::string dir_path = web_path;
  if (dir_path.empty()) dir_path = g_m4board.current_dir;

  try {
    auto root = std::filesystem::weakly_canonical(g_m4board.sd_root_path);
    std::filesystem::path full_path;
    if (dir_path.front() == '/') {
      full_path = root / dir_path.substr(1);
    } else {
      full_path = root / g_m4board.current_dir.substr(1) / dir_path;
    }
    auto canonical = std::filesystem::weakly_canonical(full_path);

    // Traversal check
    auto rel = canonical.lexically_normal().lexically_relative(
        root.lexically_normal());
    if (!rel.empty() && *rel.begin() == "..") return "/\n";

    // Build relative dir string for output
    std::string rel_dir;
    if (rel == ".") {
      rel_dir = "/";
    } else {
      rel_dir = "/" + rel.generic_string();
      if (rel_dir.back() != '/') rel_dir += '/';
    }

    std::string result = rel_dir + "\n";

    if (!std::filesystem::is_directory(canonical)) return rel_dir + "\n";

    for (const auto& entry : std::filesystem::directory_iterator(canonical)) {
      std::string name = entry.path().filename().string();
      if (name.empty() || name[0] == '.') continue;

      if (entry.is_directory()) {
        result += name + ",0,0\n";
      } else {
        uintmax_t size = 0;
        try {
          size = entry.file_size();
        } catch (const std::filesystem::filesystem_error&) {
        }
        result += name + ",1," + std::to_string(size) + "\n";
      }
    }

    return result;
  } catch (const std::filesystem::filesystem_error& e) {
    LOG_ERROR("M4 HTTP: " << e.what());
    return "/\n";
  }
}

// ── Route handlers ───────────────────────────────────────

M4HttpServer::HttpResponse M4HttpServer::handle_index(
    const HttpRequest& /*unused*/) {
  HttpResponse resp;
  resp.body.assign(reinterpret_cast<const char*>(m4_web_index_html),
                   m4_web_index_html_len);
  resp.content_type = "text/html; charset=utf-8";
  return resp;
}

M4HttpServer::HttpResponse M4HttpServer::handle_files_api(
    const HttpRequest& req) {
  HttpResponse resp;
  std::string path = get_query_param(req.query_string, "path");
  if (path.empty()) path = g_m4board.current_dir;

  resp.body = build_dir_txt(path);
  resp.content_type = "text/plain; charset=utf-8";
  return resp;
}

M4HttpServer::HttpResponse M4HttpServer::handle_download(
    const HttpRequest& req) {
  HttpResponse resp;
  std::string path = get_query_param(req.query_string, "path");
  if (path.empty()) {
    resp.status = 400;
    resp.status_text = "Bad Request";
    resp.body = "Missing path parameter";
    return resp;
  }

  if (g_m4board.sd_root_path.empty()) {
    resp.status = 503;
    resp.status_text = "Service Unavailable";
    resp.body = "No SD path configured";
    return resp;
  }

  try {
    auto root = std::filesystem::weakly_canonical(g_m4board.sd_root_path);
    auto full = std::filesystem::weakly_canonical(
        root / path.substr(path[0] == '/' ? 1 : 0));
    auto rel =
        full.lexically_normal().lexically_relative(root.lexically_normal());
    if (!rel.empty() && *rel.begin() == "..") {
      resp.status = 403;
      resp.status_text = "Forbidden";
      resp.body = "Path traversal blocked";
      return resp;
    }

    if (!std::filesystem::exists(full) || std::filesystem::is_directory(full)) {
      resp.status = 404;
      resp.status_text = "Not Found";
      resp.body = "File not found";
      return resp;
    }

    resp.send_file = true;
    resp.file_path = full.string();
    resp.content_type = mime_type_for(full.string());
  } catch (const std::filesystem::filesystem_error& e) {
    resp.status = 500;
    resp.status_text = "Internal Server Error";
    resp.body = e.what();
  }
  return resp;
}

M4HttpServer::HttpResponse M4HttpServer::handle_upload(const HttpRequest& req) {
  HttpResponse resp;

  if (g_m4board.sd_root_path.empty()) {
    resp.status = 503;
    resp.status_text = "Service Unavailable";
    resp.body = "No SD path configured";
    return resp;
  }

  if (req.boundary.empty() || req.body.empty()) {
    resp.status = 400;
    resp.status_text = "Bad Request";
    resp.body = "Expected multipart/form-data with boundary";
    return resp;
  }

  // Parse multipart body — extract filename and content
  std::string const delim = "--" + req.boundary;
  size_t part_start = req.body.find(delim);
  if (part_start == std::string::npos) {
    resp.status = 400;
    resp.status_text = "Bad Request";
    resp.body = "No multipart boundary found in body";
    return resp;
  }
  part_start += delim.size() + 2;  // skip \r\n after boundary

  // Find Content-Disposition header for filename
  size_t disp_start = req.body.find("filename=\"", part_start);
  if (disp_start == std::string::npos) {
    resp.status = 400;
    resp.status_text = "Bad Request";
    resp.body = "No filename in upload";
    return resp;
  }
  disp_start += 10;  // skip 'filename="'
  size_t const disp_end = req.body.find('"', disp_start);
  if (disp_end == std::string::npos) {
    resp.status = 400;
    resp.status_text = "Bad Request";
    resp.body = "Malformed filename in upload";
    return resp;
  }
  std::string filename = req.body.substr(disp_start, disp_end - disp_start);

  // The real M4 uses the filename as a full path (e.g., "/games/test.bas")
  // Sanitize: strip leading slashes from the filename for safety
  while (!filename.empty() && filename[0] == '/') filename = filename.substr(1);
  if (filename.empty()) {
    resp.status = 400;
    resp.status_text = "Bad Request";
    resp.body = "Empty filename";
    return resp;
  }

  // Block path traversal
  if (filename.find("..") != std::string::npos) {
    resp.status = 403;
    resp.status_text = "Forbidden";
    resp.body = "Path traversal blocked";
    return resp;
  }

  // Find body content: after \r\n\r\n in this part
  size_t content_start = req.body.find("\r\n\r\n", part_start);
  if (content_start == std::string::npos) {
    resp.status = 400;
    resp.status_text = "Bad Request";
    resp.body = "Malformed multipart body";
    return resp;
  }
  content_start += 4;

  // Find end boundary
  std::string const end_delim = "\r\n" + delim;
  size_t const content_end = req.body.find(end_delim, content_start);
  if (content_end == std::string::npos) {
    resp.status = 400;
    resp.status_text = "Bad Request";
    resp.body = "Upload has no closing boundary";
    return resp;
  }
  size_t const file_size = content_end - content_start;

  // Write to SD directory
  try {
    auto root = std::filesystem::weakly_canonical(g_m4board.sd_root_path);
    auto dest = root / filename;
    auto dest_canonical = std::filesystem::weakly_canonical(dest.parent_path());
    auto rel = dest_canonical.lexically_normal().lexically_relative(
        root.lexically_normal());
    if (!rel.empty() && *rel.begin() == "..") {
      resp.status = 403;
      resp.status_text = "Forbidden";
      resp.body = "Path traversal blocked";
      return resp;
    }

    // Create parent directories if needed
    std::filesystem::create_directories(dest.parent_path());

    // Write beside the target and move the finished file over it, so an upload
    // that fails leaves the old file as it was. Listings skip dotfiles.
    auto const part =
        dest.parent_path() / ("." + dest.filename().string() + ".upload");
    FILE* f = fopen(part.string().c_str(), "wb");
    if (!f) {
      resp.status = 500;
      resp.status_text = "Internal Server Error";
      resp.body = "Cannot create file";
      return resp;
    }
    size_t const written =
        fwrite(req.body.data() + content_start, 1, file_size, f);
    bool const closed = fclose(f) == 0;  // may be where a full disk shows
    std::error_code ec;
    if (written != file_size || !closed) {
      LOG_ERROR("M4 HTTP: could not write all of "
                << filename << " (" << written << "/" << file_size << ")");
      std::filesystem::remove(part, ec);
      resp.status = 500;
      resp.status_text = "Internal Server Error";
      resp.body = "Could not write the file (disk full?)";
      return resp;
    }
    std::filesystem::rename(part, dest, ec);
    if (ec) {
      LOG_ERROR("M4 HTTP: could not store " << filename << ": "
                                            << ec.message());
      resp.status = 500;
      resp.status_text = "Internal Server Error";
      resp.body = "Could not store the file: " + ec.message();
      std::filesystem::remove(part, ec);
      return resp;
    }

    LOG_INFO("M4 HTTP: uploaded " << filename << " (" << file_size
                                  << " bytes)");

    resp.body =
        "OK " + filename + " (" + std::to_string(file_size) + " bytes)\n";
    resp.content_type = "text/plain";
  } catch (const std::filesystem::filesystem_error& e) {
    resp.status = 500;
    resp.status_text = "Internal Server Error";
    resp.body = e.what();
  }
  return resp;
}

// Strip quotes and control characters from a filename to prevent command
// injection when building autotype commands.
namespace {
std::string sanitize_run_filename(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char const c : s) {
    if (c == '"' || c == '\'' || c < 0x20 || c == 0x7f) continue;
    out += static_cast<char>(c);
  }
  return out;
}
}  // namespace

M4HttpServer::HttpResponse M4HttpServer::handle_config_cgi(
    const HttpRequest& req) {
  HttpResponse resp;

  // config.cgi handles multiple actions via query params (matching real M4)
  // Specific handlers are checked before the catch-all "ls" to avoid
  // substring matches (e.g. ?mkdir=/pulsar matching "ls").
  //
  // ?cd=<path>   — change CPC working directory
  // ?cd2=<path>  — alias for cd (used by some tools)
  // ?run2=<path> — remote run file on CPC
  // ?run=<cmd>   — run a BASIC command
  // ?rm=<path>   — delete file
  // ?mkdir=<name> — create directory
  // ?cres        — CPC reset
  // ?mres        — M4 reset
  // ?chlt        — CPC pause/halt toggle
  // ?cnmi        — trigger NMI / hack menu
  // ?ls=<path>   — list directory (catch-all, checked last)

  // cd: change the CPC's M4 working directory
  std::string cd_path = get_query_param(req.query_string, "cd");
  if (cd_path.empty()) cd_path = get_query_param(req.query_string, "cd2");
  if (!cd_path.empty()) {
    // The CPC reads the board's directory while it runs, so the main thread
    // changes it (drain_pending), and refuses one that is not there.
    {
      std::scoped_lock const lock(pending_cd_mutex_);
      pending_cd_ = cd_path;
    }

    // Redirect back to files page
    resp.status = 302;
    resp.status_text = "Found";
    resp.body = "Redirecting...";
    resp.content_type = "text/html";
    // The redirect is done via Location header (handled in format_response)
    return resp;
  }

  // run2: remote execute file on CPC
  std::string const run_path = get_query_param(req.query_string, "run2");
  if (!run_path.empty()) {
    // Extract filename from path for RUN command, stripping dangerous chars
    auto fname = sanitize_run_filename(
        std::filesystem::path(run_path).filename().string());
    if (!fname.empty()) {
      // First, ensure we're on the SD
      std::string cmd = "|sd\n";
      // Navigate to the directory containing the file
      auto dir = std::filesystem::path(run_path).parent_path().generic_string();
      if (!dir.empty() && dir != "/" && dir != ".") {
        cmd += "|cd,\"" + sanitize_run_filename(dir) + "\"\n";
      }
      cmd += "run\"" + fname + "\"\n";
      g_autotype_queue.enqueue(cmd);
      LOG_INFO("M4 HTTP: remote run " << run_path);
    }
    resp.body = "OK running " + run_path;
    resp.content_type = "text/plain";
    return resp;
  }

  // rm: delete file
  std::string rm_path = get_query_param(req.query_string, "rm");
  if (!rm_path.empty()) {
    if (g_m4board.sd_root_path.empty()) {
      resp.status = 503;
      resp.status_text = "Service Unavailable";
      resp.body = "No SD path configured";
      return resp;
    }
    try {
      auto root = std::filesystem::weakly_canonical(g_m4board.sd_root_path);
      auto full = std::filesystem::weakly_canonical(
          root / rm_path.substr(rm_path[0] == '/' ? 1 : 0));
      auto rel =
          full.lexically_normal().lexically_relative(root.lexically_normal());
      if (!rel.empty() && *rel.begin() == "..") {
        resp.status = 403;
        resp.status_text = "Forbidden";
        resp.body = "Path traversal blocked";
        return resp;
      }
      if (std::filesystem::remove(full)) {
        LOG_INFO("M4 HTTP: deleted " << rm_path);
        resp.body = "OK deleted " + rm_path;
      } else {
        resp.status = 404;
        resp.status_text = "Not Found";
        resp.body = "File not found";
      }
    } catch (const std::filesystem::filesystem_error& e) {
      resp.status = 500;
      resp.status_text = "Internal Server Error";
      resp.body = e.what();
    }
    resp.content_type = "text/plain";
    return resp;
  }

  // mkdir
  std::string mkdir_name = get_query_param(req.query_string, "mkdir");
  if (!mkdir_name.empty()) {
    if (g_m4board.sd_root_path.empty()) {
      resp.status = 503;
      resp.status_text = "Service Unavailable";
      resp.body = "No SD path configured";
      return resp;
    }
    try {
      auto root = std::filesystem::weakly_canonical(g_m4board.sd_root_path);
      auto full = root / mkdir_name.substr(mkdir_name[0] == '/' ? 1 : 0);
      auto parent = std::filesystem::weakly_canonical(full.parent_path());
      auto rel =
          parent.lexically_normal().lexically_relative(root.lexically_normal());
      if (!rel.empty() && *rel.begin() == "..") {
        resp.status = 403;
        resp.status_text = "Forbidden";
        resp.body = "Path traversal blocked";
        return resp;
      }
      std::filesystem::create_directories(full);
      resp.body = "OK created " + mkdir_name;
    } catch (const std::filesystem::filesystem_error& e) {
      resp.status = 500;
      resp.status_text = "Internal Server Error";
      resp.body = e.what();
    }
    resp.content_type = "text/plain";
    return resp;
  }

  // CPC control commands (matching real M4 control.shtml forms)
  // Use has_query_key() for exact key match to avoid substring collisions.
  // ?cres — CPC reset
  if (has_query_key(req.query_string, "cres")) {
    pending_reset.store(true);
    resp.body = "OK CPC reset queued";
    resp.content_type = "text/plain";
    return resp;
  }
  // ?mres — M4 reset (reset M4 board state)
  if (has_query_key(req.query_string, "mres")) {
    pending_reset.store(true);  // resets the whole CPC including M4
    resp.body = "OK M4 reset queued";
    resp.content_type = "text/plain";
    return resp;
  }
  // ?chlt — CPC pause/halt toggle
  if (has_query_key(req.query_string, "chlt")) {
    pending_pause_toggle.store(true);
    resp.body = "OK pause toggle queued";
    resp.content_type = "text/plain";
    return resp;
  }
  // ?cnmi — trigger NMI / hack menu (deferred to main thread)
  if (has_query_key(req.query_string, "cnmi")) {
    pending_nmi.store(true);
    if (CPC.mf2) {
      resp.body = "NMI triggered (Multiface II)";
    } else {
      resp.body = "NMI triggered (no Multiface — raw Z80 NMI to 0x0066)";
    }
    resp.content_type = "text/plain";
    return resp;
  }

  // ?run=<cmd> — run a BASIC command (different from run2 which is a file path)
  std::string const run_cmd = get_query_param(req.query_string, "run");
  if (!run_cmd.empty()) {
    g_autotype_queue.enqueue(run_cmd + "\n");
    LOG_INFO("M4 HTTP: remote command: " << run_cmd);
    resp.body = "OK running command";
    resp.content_type = "text/plain";
    return resp;
  }

  // ls: list directory — catch-all, checked last to avoid substring matches
  // (e.g. ?mkdir=/pulsar previously matched "ls" via .find())
  if (has_query_key(req.query_string, "ls")) {
    std::string const ls_path = get_query_param(req.query_string, "ls");
    resp.body = build_dir_txt(ls_path.empty() ? "/" : ls_path);
    resp.content_type = "text/plain; charset=utf-8";
    return resp;
  }

  resp.status = 400;
  resp.status_text = "Bad Request";
  resp.body = "Unknown config.cgi action";
  resp.content_type = "text/plain";
  return resp;
}

M4HttpServer::HttpResponse M4HttpServer::handle_status(
    const HttpRequest& /*unused*/) {
  HttpResponse resp;
  int open_files = 0;
  for (auto& open_file : g_m4board.open_files) {
    if (open_file) open_files++;
  }

  std::ostringstream json;
  json << "{\n"
       << "  \"enabled\": " << (g_m4board.enabled ? "true" : "false") << ",\n"
       << R"(  "sd_path": ")" << json_escape(g_m4board.sd_root_path) << "\",\n"
       << R"(  "current_dir": ")" << json_escape(g_m4board.current_dir)
       << "\",\n"
       << "  \"open_files\": " << open_files << ",\n"
       << "  \"cmd_count\": " << g_m4board.cmd_count << ",\n"
       << "  \"network\": " << (g_m4board.network_enabled ? "true" : "false")
       << ",\n"
       << "  \"paused\": " << (snapshot_paused.load() ? "true" : "false")
       << ",\n"
       << "  \"http_port\": " << actual_port.load() << ",\n"
       << R"(  "bind_ip": ")" << json_escape(bind_ip_) << "\",\n"
       << "  \"screen_w\": " << kPreviewWidth << ",\n"
       << "  \"screen_h\": " << kPreviewHeight << ",\n"
       << "  \"version\": \"koncepcja-m4\"\n"
       << "}\n";

  resp.body = json.str();
  resp.content_type = "application/json; charset=utf-8";
  return resp;
}

M4HttpServer::HttpResponse M4HttpServer::handle_sd_file(
    const HttpRequest& req) {
  // /sd/<path> — serve file directly from SD card directory
  HttpResponse resp;

  if (g_m4board.sd_root_path.empty()) {
    resp.status = 503;
    resp.status_text = "Service Unavailable";
    resp.body = "No SD path configured";
    return resp;
  }

  // Strip /sd/ prefix
  std::string const rel_path = req.path.substr(4);  // skip "/sd/"
  if (rel_path.empty()) {
    // /sd/ alone — return directory listing
    resp.body = build_dir_txt("/");
    resp.content_type = "text/plain; charset=utf-8";
    return resp;
  }

  // Special case: /sd/m4/dir.txt — the AJAX directory listing endpoint
  if (rel_path == "m4/dir.txt") {
    resp.body = build_dir_txt(g_m4board.current_dir);
    resp.content_type = "text/plain; charset=utf-8";
    return resp;
  }

  try {
    auto root = std::filesystem::weakly_canonical(g_m4board.sd_root_path);
    auto full = std::filesystem::weakly_canonical(root / rel_path);
    auto rel =
        full.lexically_normal().lexically_relative(root.lexically_normal());
    if (!rel.empty() && *rel.begin() == "..") {
      resp.status = 403;
      resp.status_text = "Forbidden";
      resp.body = "Path traversal blocked";
      return resp;
    }

    if (!std::filesystem::exists(full)) {
      resp.status = 404;
      resp.status_text = "Not Found";
      resp.body = "File not found";
      return resp;
    }

    if (std::filesystem::is_directory(full)) {
      // Return directory listing for this path
      auto dir_rel = "/" + rel.generic_string();
      if (dir_rel.back() != '/') dir_rel += '/';
      resp.body = build_dir_txt(dir_rel);
      resp.content_type = "text/plain; charset=utf-8";
      return resp;
    }

    resp.send_file = true;
    resp.file_path = full.string();
    resp.content_type = mime_type_for(full.string());
  } catch (const std::filesystem::filesystem_error& e) {
    resp.status = 500;
    resp.status_text = "Internal Server Error";
    resp.body = e.what();
  }
  return resp;
}

M4HttpServer::HttpResponse M4HttpServer::handle_static(const HttpRequest& req) {
  HttpResponse resp;

  // Serve embedded assets by path
  if (req.path == "/stylesheet.css") {
    resp.body.assign(reinterpret_cast<const char*>(m4_web_stylesheet_css),
                     m4_web_stylesheet_css_len);
    resp.content_type = "text/css; charset=utf-8";
    return resp;
  }

  resp.status = 404;
  resp.status_text = "Not Found";
  resp.body = "Not found";
  return resp;
}

// ── Live preview (BMP of the machine's frame) ────────────
// The machine's canonical frame (RGB24, kFbWidth x kFbHeight), copied on the
// HTTP thread through the KCPC gate when a client asks for it, each row shown
// twice so the picture keeps its shape (beads-0ir.1). Never back_surface: the
// frame runner writes that, and swaps it in the GUI, beside this thread.

namespace {

// A 24-bit BMP (rows bottom-up, BGR) of an RGB24 frame `w` x `h`, each source
// row written twice: w x 2h.
std::vector<uint8_t> preview_bmp(const uint8_t* rgb, int w, int h) {
  int const out_h = h * 2;
  int const row_size = (((w * 3) + 3) / 4) * 4;
  int const pixel_data_size = row_size * out_h;
  int const file_size = 14 + 40 + pixel_data_size;

  std::vector<uint8_t> bmp(static_cast<size_t>(file_size));
  uint8_t* p = bmp.data();

  auto write32 = [](uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>(v & 0xFF);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    dst[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
    dst[3] = static_cast<uint8_t>((v >> 24) & 0xFF);
  };

  p[0] = 'B';
  p[1] = 'M';
  write32(p + 2, static_cast<uint32_t>(file_size));
  write32(p + 6, 0);
  write32(p + 10, 14 + 40);
  write32(p + 14, 40);
  write32(p + 18, static_cast<uint32_t>(w));
  write32(p + 22, static_cast<uint32_t>(out_h));
  p[26] = 1;
  p[27] = 0;
  p[28] = 24;
  p[29] = 0;
  write32(p + 30, 0);
  write32(p + 34, static_cast<uint32_t>(pixel_data_size));
  write32(p + 38, 2835);
  write32(p + 42, 2835);
  write32(p + 46, 0);
  write32(p + 50, 0);

  for (int y = 0; y < out_h; y++) {
    const uint8_t* row = rgb + (static_cast<size_t>(y / 2) * w * 3);
    uint8_t* dst_row = p + 54 + (static_cast<size_t>(out_h - 1 - y) * row_size);
    for (int x = 0; x < w; x++) {
      dst_row[(x * 3) + 0] = row[(x * 3) + 2];  // B
      dst_row[(x * 3) + 1] = row[(x * 3) + 1];  // G
      dst_row[(x * 3) + 2] = row[(x * 3) + 0];  // R
    }
  }
  return bmp;
}

}  // namespace

M4HttpServer::HttpResponse M4HttpServer::handle_preview(
    const HttpRequest& /*unused*/) {
  HttpResponse resp;

  std::vector<uint8_t> rgb;
  kcpc::Stamp stamp;
  if (kcpc_host_frame_copy(rgb, stamp) != kcpc::Status::kOk) {
    resp.status = 503;
    resp.status_text = "Service Unavailable";
    resp.body = "No machine frame";
    return resp;
  }

  std::vector<uint8_t> const bmp =
      preview_bmp(rgb.data(), subcycle::kFbWidth, subcycle::kFbHeight);
  resp.body.assign(reinterpret_cast<const char*>(bmp.data()), bmp.size());
  resp.content_type = "image/bmp";
  return resp;
}

// ── ROM slot API ─────────────────────────────────────────

M4HttpServer::HttpResponse M4HttpServer::handle_roms_api(
    const HttpRequest& /*unused*/) {
  HttpResponse resp;

  std::ostringstream json;
  json << "[\n";
  for (int i = 0; i < MAX_ROM_SLOTS; i++) {
    if (i > 0) json << ",\n";
    byte const* rom_ptr =
        memmap_ROM[i];  // snapshot pointer (may be freed by main thread)
    bool const loaded = (rom_ptr != nullptr);
    std::string id;
    if (loaded) id = rom_identify(rom_ptr);
    json << "  {\"slot\": " << i
         << ", \"loaded\": " << (loaded ? "true" : "false") << R"(, "file": ")"
         << json_escape(CPC.rom_file[i]) << "\""
         << R"(, "name": ")" << json_escape(id) << "\""
         << "}";
  }
  json << "\n]\n";

  resp.body = json.str();
  resp.content_type = "application/json; charset=utf-8";
  return resp;
}

// ── Request routing ──────────────────────────────────────

M4HttpServer::HttpResponse M4HttpServer::handle_request(
    const HttpRequest& req) {
  LOG_DEBUG("M4 HTTP: " << req.method << " " << req.path
                        << (req.query_string.empty() ? "" : "?")
                        << req.query_string);

  // POST / or POST /upload.html — file upload
  if (req.method == "POST" && (req.path == "/" || req.path == "/upload.html")) {
    return handle_upload(req);
  }

  // POST /reset — reset CPC (deferred to main thread)
  if (req.method == "POST" && req.path == "/reset") {
    pending_reset.store(true);
    HttpResponse resp;
    resp.body = "OK reset queued\n";
    resp.content_type = "text/plain";
    return resp;
  }

  // POST /pause — toggle pause (deferred to main thread)
  if (req.method == "POST" && req.path == "/pause") {
    pending_pause_toggle.store(true);
    HttpResponse resp;
    resp.body = "OK pause toggle queued\n";
    resp.content_type = "text/plain";
    return resp;
  }

  // GET and HEAD routes — HEAD uses the same handlers but suppresses the body.
  if (req.method == "GET" || req.method == "HEAD") {
    HttpResponse resp;
    // All HTML pages served from the same SPA — JS handles navigation
    if (is_page_path(req.path)) {
      resp = handle_index(req);
    } else if (req.path == "/files") {
      resp = handle_files_api(req);
    } else if (req.path == "/download") {
      resp = handle_download(req);
    } else if (req.path == "/config.cgi") {
      resp = handle_config_cgi(req);
    } else if (req.path == "/status") {
      resp = handle_status(req);
    } else if (req.path == "/preview.bmp") {
      resp = handle_preview(req);
    } else if (req.path == "/roms.json") {
      resp = handle_roms_api(req);
    } else if (req.path.size() >= 4 && req.path.substr(0, 4) == "/sd/") {
      // /sd/* — serve files from SD card
      resp = handle_sd_file(req);
    } else {
      // Static assets (CSS, JS, images)
      resp = handle_static(req);
    }

    // HEAD — suppress response body but keep Content-Length accurate
    if (req.method == "HEAD") {
      resp.head_request = true;
    }
    return resp;
  }

  HttpResponse resp;
  resp.status = 405;
  resp.status_text = "Method Not Allowed";
  resp.body = "Method not allowed";
  resp.content_type = "text/plain";
  return resp;
}

// ── Response formatting ──────────────────────────────────

std::string M4HttpServer::format_response(const HttpResponse& resp) {
  std::ostringstream out;
  out << "HTTP/1.1 " << resp.status << " " << resp.status_text << "\r\n";
  out << "Server: koncepcja-m4\r\n";
  out << "Connection: close\r\n";

  if (resp.status == 302) {
    // For redirects, we need Location header — redirect to /
    out << "Location: /\r\n";
  }

  if (!resp.send_file) {
    out << "Content-Type: " << resp.content_type << "\r\n";
    if (!resp.content_encoding.empty()) {
      out << "Content-Encoding: " << resp.content_encoding << "\r\n";
    }
    out << "Content-Length: " << resp.body.size() << "\r\n";
    out << "\r\n";
    if (!resp.head_request) {
      out << resp.body;
    }
  } else {
    out << "Content-Type: " << resp.content_type << "\r\n";
    // File size for Content-Length
    try {
      auto size = std::filesystem::file_size(resp.file_path);
      out << "Content-Length: " << size << "\r\n";
    } catch (const std::filesystem::filesystem_error&) {
    }
    out << "\r\n";
    // Body will be sent by the caller reading the file (suppressed for HEAD)
  }
  return out.str();
}

// ── Port forwarding ──────────────────────────────────────

void M4HttpServer::set_port_mapping(uint16_t cpc_port, uint16_t host_port,
                                    bool user_override) {
  std::scoped_lock const lock(port_mutex_);
  for (auto& m : port_mappings_) {
    if (m.cpc_port == cpc_port) {
      m.host_port = host_port;
      m.user_override = user_override;
      return;
    }
  }
  port_mappings_.push_back({cpc_port, host_port, user_override, false, ""});
}

void M4HttpServer::remove_port_mapping(uint16_t cpc_port) {
  std::scoped_lock const lock(port_mutex_);
  port_mappings_.erase(
      std::remove_if(port_mappings_.begin(), port_mappings_.end(),
                     [cpc_port](const M4PortMapping& m) {
                       return m.cpc_port == cpc_port;
                     }),
      port_mappings_.end());
}

uint16_t M4HttpServer::resolve_host_port(uint16_t cpc_port) {
  std::scoped_lock const lock(port_mutex_);
  for (const auto& m : port_mappings_) {
    if (m.cpc_port == cpc_port) return m.host_port;
  }
  return cpc_port;  // default: same port
}

// ── Lifecycle ────────────────────────────────────────────

// ── Deferred action drain (called from main loop) ────────

extern dword dwMF2Flags;

void M4HttpServer::drain_pending() {
  // Update status snapshots for thread-safe reads from HTTP handlers
  snapshot_paused.store(CPC.paused);

  std::string cd_path;
  {
    std::scoped_lock const lock(pending_cd_mutex_);
    cd_path.swap(pending_cd_);
  }
  if (!cd_path.empty()) {
    CpcPauseLease lease;
    bool const changed =
        lease.idle() && m4board_change_dir(cd_path) == M4CdResult::Ok;
    lease.restore_run_state();
    LOG_INFO("M4 HTTP: cd '" << cd_path << "' "
                             << (changed ? "done" : "refused"));
  }

  if (pending_reset.exchange(false)) {
    emulator_reset();
    LOG_INFO("M4 HTTP: reset executed");
  }
  if (pending_pause_toggle.exchange(false)) {
    if (CPC.paused)
      cpc_run();  // not dropped under another actor's lease (beads-jlbg)
    else
      cpc_pause();
    LOG_INFO("M4 HTTP: " << (CPC.paused ? "paused" : "resumed"));
  }
  if (pending_nmi.exchange(false)) {
    if (CPC.mf2 && !(dwMF2Flags & MF2_ACTIVE)) {
      z80_mf2stop();
      LOG_INFO("M4 HTTP: NMI triggered — Multiface II stop");
    } else if (CPC.mf2) {
      // Multiface is loaded but already active — skip
      LOG_INFO("M4 HTTP: NMI ignored — Multiface II already active");
    } else {
      // No Multiface loaded; don't call z80_mf2stop() as it would set
      // MF2 flags on a non-existent Multiface.
      LOG_INFO("M4 HTTP: NMI ignored — no Multiface II loaded");
    }
  }
}

M4HttpServer::~M4HttpServer() { stop(); }

void M4HttpServer::start(int port, const std::string& bind_ip) {
  if (running.load()) return;
  configured_port_ = port;
  bind_ip_ = bind_ip;
  actual_port.store(0);
  running.store(true);
  server_thread = std::thread(&M4HttpServer::run, this);
}

void M4HttpServer::stop() {
  running.store(false);
  if (server_thread.joinable()) server_thread.join();
  actual_port.store(0);
}

// ── Server thread ────────────────────────────────────────

#ifdef _WIN32

void M4HttpServer::run() {
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    running.store(false);
    actual_port.store(0);
    return;
  }

  // Validate bind IP — on Windows, loopback aliases need admin.
  // Probe with an ephemeral port; fall back to 127.0.0.1 on WSAEADDRNOTAVAIL.
  if (bind_ip_ != "127.0.0.1" && bind_ip_ != "0.0.0.0") {
    SOCKET probe = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (probe != INVALID_SOCKET) {
      sockaddr_in probe_addr{};
      probe_addr.sin_family = AF_INET;
      probe_addr.sin_port = 0;
      inet_pton(AF_INET, bind_ip_.c_str(), &probe_addr.sin_addr);
      if (bind(probe, reinterpret_cast<sockaddr*>(&probe_addr),
               sizeof(probe_addr)) == SOCKET_ERROR &&
          WSAGetLastError() == WSAEADDRNOTAVAIL) {
        LOG_ERROR(
            "M4 HTTP: "
            << bind_ip_
            << " not assignable (Windows needs admin for loopback aliases)."
            << " Falling back to 127.0.0.1");
        bind_ip_ = "127.0.0.1";
      }
      closesocket(probe);
    }
  }

  sock_t server_fd = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (server_fd == BAD_SOCK) {
    WSACleanup();
    running.store(false);
    actual_port.store(0);
    return;
  }

  // SO_EXCLUSIVEADDRUSE, not SO_REUSEADDR, for the reason given in
  // koncepcja_ipc_server.cpp: on Windows SO_REUSEADDR lets a second process
  // bind a port that is already being listened on, so the scan below never
  // moved on and two emulators shared one HTTP port (beads-3o1.1).
  int opt = 1;
  setsockopt(server_fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
             reinterpret_cast<const char*>(&opt), sizeof(opt));

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  inet_pton(AF_INET, bind_ip_.c_str(), &addr.sin_addr);

  int bound_port = 0;
  if (configured_port_ <= 0) {
    addr.sin_port = 0;
    if (bind(server_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) !=
        SOCKET_ERROR) {
      sockaddr_in sin{};
      int sinlen = sizeof(sin);
      if (getsockname(server_fd, reinterpret_cast<sockaddr*>(&sin), &sinlen) !=
          SOCKET_ERROR)
        bound_port = static_cast<int>(ntohs(sin.sin_port));
    }
    if (bound_port == 0) {
      LOG_ERROR("M4 HTTP: could not bind to an ephemeral port (port<=0)");
      closesocket(server_fd);
      WSACleanup();
      running.store(false);
      actual_port.store(0);
      return;
    }
  } else {
    for (int p = configured_port_; p < configured_port_ + 10; p++) {
      addr.sin_port = htons(static_cast<uint16_t>(p));
      if (bind(server_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) !=
          SOCKET_ERROR) {
        bound_port = p;
        break;
      }
    }
    if (bound_port == 0) {
      LOG_ERROR("M4 HTTP: could not bind to ports " << configured_port_ << "-"
                                                    << (configured_port_ + 9));
      closesocket(server_fd);
      WSACleanup();
      running.store(false);
      actual_port.store(0);
      return;
    }
  }

  if (listen(server_fd, 4) == SOCKET_ERROR) {
    closesocket(server_fd);
    WSACleanup();
    running.store(false);
    actual_port.store(0);
    return;
  }

  actual_port.store(bound_port);
  LOG_INFO("M4 HTTP server: listening on " << bind_ip_ << ":" << bound_port);

  while (running.load()) {
    fd_set readfds;
    FD_ZERO(&readfds);
    FD_SET(server_fd, &readfds);
    timeval tv{0, 200000};  // 200ms

    int ready = select(0, &readfds, nullptr, nullptr, &tv);
    if (ready <= 0) continue;

    sockaddr_in peer{};
    int plen = sizeof(peer);
    sock_t client =
        accept(server_fd, reinterpret_cast<sockaddr*>(&peer), &plen);
    if (client == BAD_SOCK) continue;

    // Set a short timeout for reading
    DWORD timeout = 5000;
    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO,
               reinterpret_cast<const char*>(&timeout), sizeof(timeout));

    std::string raw;
    int const received = receive_request(client, raw, running);
    HttpRequest req;
    HttpResponse refusal;
    if (admit_request(received, raw, req, refusal)) {
      // WebSocket upgrade for live preview
      if (req.is_websocket_upgrade && req.path == "/ws/preview" &&
          !req.websocket_key.empty()) {
        std::string accept = ws_accept_key(req.websocket_key);
        std::string handshake =
            "HTTP/1.1 101 Switching Protocols\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            "Sec-WebSocket-Accept: " +
            accept + "\r\n\r\n";
        sock_send(client, handshake.data(), static_cast<int>(handshake.size()));
        LOG_INFO("M4 HTTP: WebSocket preview client connected");
        while (running.load()) {
          HttpResponse frame = handle_preview(req);
          if (frame.status == 200 && !frame.body.empty()) {
            if (!ws_send_binary(client, frame.body.data(), frame.body.size()))
              break;
          }
          std::this_thread::sleep_for(std::chrono::milliseconds(200));
          u_long avail = 0;
          ioctlsocket(client, FIONREAD, &avail);
          if (avail >= 2) {
            char ws_peek[2];
            int pn =
                ::recv(client, ws_peek, 2, MSG_PEEK);  // peek without consuming
            if (pn <= 0) break;
            uint8_t opcode = static_cast<uint8_t>(ws_peek[0]) & 0x0F;
            if (opcode == 0x8) break;  // close frame
            // Consume the peeked bytes for non-close frames (ping/pong)
            ::recv(client, ws_peek, 2, 0);
          }
        }
        LOG_INFO("M4 HTTP: WebSocket preview client disconnected");
        close_sock(client);
        continue;
      }

      HttpResponse resp;
      try {
        resp = handle_request(req);
      } catch (const std::system_error&) {
        // std::filesystem refuses a name that is not UTF-8.
        resp.status = 400;
        resp.status_text = "Bad Request";
        resp.body = "Invalid file name";
      }
      std::string response_str = format_response(resp);

      sock_send(client, response_str.data(),
                static_cast<int>(response_str.size()));

      // If file download, stream the file (suppressed for HEAD)
      if (resp.send_file && !resp.head_request) {
        FILE* f = fopen(resp.file_path.c_str(), "rb");
        if (f) {
          char fbuf[8192];
          size_t nr;
          while ((nr = fread(fbuf, 1, sizeof(fbuf), f)) > 0) {
            sock_send(client, fbuf, static_cast<int>(nr));
          }
          fclose(f);
        }
      }
    } else if (!raw.empty()) {  // empty: a port probe or a spare connection
      std::string const text = format_response(refusal);
      sock_send(client, text.data(), static_cast<int>(text.size()));
      drain_refused(client, running);
    }

    close_sock(client);
  }

  closesocket(server_fd);
  WSACleanup();
}

#else  // POSIX

void M4HttpServer::run() {
  // Validate bind IP before creating the server socket.
  // Platform behaviour for loopback aliases (e.g. 127.0.0.2):
  //   macOS  — any 127.x.x.x works without root (lo0 accepts the full /8)
  //   Linux  — only 127.0.0.1 exists by default; others need root:
  //            "ip addr add 127.0.0.2/8 dev lo"
  //   Windows — loopback aliases need admin
  // If the address isn't assignable, fall back to 127.0.0.1 with a warning.
  if (bind_ip_ != "127.0.0.1" && bind_ip_ != "0.0.0.0") {
    int const probe = ::socket(AF_INET, SOCK_STREAM, 0);
    if (probe >= 0) {
      sockaddr_in probe_addr{};
      probe_addr.sin_family = AF_INET;
      probe_addr.sin_port = 0;  // ephemeral port — we just want to test the IP
      inet_pton(AF_INET, bind_ip_.c_str(), &probe_addr.sin_addr);
      if (bind(probe, reinterpret_cast<sockaddr*>(&probe_addr),
               sizeof(probe_addr)) != 0 &&
          errno == EADDRNOTAVAIL) {
        LOG_ERROR("M4 HTTP: " << bind_ip_ << " not assignable on this system"
                              << " (Linux needs: sudo ip addr add " << bind_ip_
                              << "/8 dev lo)."
                              << " Falling back to 127.0.0.1");
        bind_ip_ = "127.0.0.1";
      }
      ::close(probe);
    }
  }

  sock_t const server_fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (server_fd < 0) {
    running.store(false);
    actual_port.store(0);
    return;
  }

  int opt = 1;
  setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  inet_pton(AF_INET, bind_ip_.c_str(), &addr.sin_addr);

  int bound_port = 0;
  if (configured_port_ <= 0) {
    addr.sin_port = 0;
    if (bind(server_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) ==
        0) {
      sockaddr_in sin{};
      socklen_t sinlen = sizeof(sin);
      if (getsockname(server_fd, reinterpret_cast<sockaddr*>(&sin), &sinlen) ==
          0)
        bound_port = static_cast<int>(ntohs(sin.sin_port));
    }
    if (bound_port == 0) {
      LOG_ERROR("M4 HTTP: could not bind to an ephemeral port (port<=0)");
      ::close(server_fd);
      running.store(false);
      actual_port.store(0);
      return;
    }
  } else {
    for (int p = configured_port_; p < configured_port_ + 10; p++) {
      addr.sin_port = htons(static_cast<uint16_t>(p));
      if (bind(server_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) ==
          0) {
        bound_port = p;
        break;
      }
    }
    if (bound_port == 0) {
      LOG_ERROR("M4 HTTP: could not bind to ports " << configured_port_ << "-"
                                                    << (configured_port_ + 9));
      ::close(server_fd);
      running.store(false);
      actual_port.store(0);
      return;
    }
  }

  if (listen(server_fd, 4) < 0) {
    ::close(server_fd);
    running.store(false);
    actual_port.store(0);
    return;
  }

  actual_port.store(bound_port);
  LOG_INFO("M4 HTTP server: listening on " << bind_ip_ << ":" << bound_port);

  while (running.load()) {
    fd_set readfds;
    FD_ZERO(&readfds);
    FD_SET(server_fd, &readfds);
    timeval tv{0, 200000};  // 200ms

    int const ready = select(server_fd + 1, &readfds, nullptr, nullptr, &tv);
    if (ready <= 0) continue;

    sockaddr_in peer{};
    socklen_t plen = sizeof(peer);
    sock_t const client =
        accept(server_fd, reinterpret_cast<sockaddr*>(&peer), &plen);
    if (client < 0) continue;
#ifdef __APPLE__
    // macOS refuses the option on a connection the peer already reset; a send
    // on that one would raise SIGPIPE and end the emulator.
    int const nosigpipe = 1;
    if (setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &nosigpipe,
                   sizeof(nosigpipe)) != 0) {
      close_sock(client);
      continue;
    }
#endif

    // Set a read timeout
    timeval recv_tv{5, 0};  // 5 seconds
    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &recv_tv, sizeof(recv_tv));

    std::string raw;
    int const received = receive_request(client, raw, running);
    HttpRequest req;
    HttpResponse refusal;
    if (admit_request(received, raw, req, refusal)) {
      // WebSocket upgrade for live preview
      if (req.is_websocket_upgrade && req.path == "/ws/preview" &&
          !req.websocket_key.empty()) {
        // Send 101 Switching Protocols
        std::string const accept = ws_accept_key(req.websocket_key);
        std::string handshake =
            "HTTP/1.1 101 Switching Protocols\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            "Sec-WebSocket-Accept: " +
            accept + "\r\n\r\n";
        sock_send(client, handshake.data(), static_cast<int>(handshake.size()));

        LOG_INFO("M4 HTTP: WebSocket preview client connected");

        // Push BMP frames at ~5fps until client disconnects or server stops
        while (running.load()) {
          HttpResponse frame = handle_preview(req);
          if (frame.status == 200 && !frame.body.empty()) {
            if (!ws_send_binary(client, frame.body.data(), frame.body.size()))
              break;  // client disconnected
          }
          // ~5fps: sleep 200ms between frames
          std::this_thread::sleep_for(std::chrono::milliseconds(200));

          // Check for incoming WebSocket frames (non-blocking).
          // Only break on close frame (opcode 0x8) or connection reset.
          // Ping frames (0x9) are ignored — browser rarely sends them
          // but a compliant client might.
          char peek_buf[2];
// guard retained for cross-platform clarity.
// NOLINTNEXTLINE(readability-redundant-preprocessor)
#ifdef _WIN32
          u_long avail = 0;
          ioctlsocket(client, FIONREAD, &avail);
          if (avail >= 2) {
            int pn = ::recv(client, peek_buf, 2,
                            MSG_PEEK);  // peek without consuming
            if (pn <= 0) break;
            uint8_t opcode = static_cast<uint8_t>(peek_buf[0]) & 0x0F;
            if (opcode == 0x8) break;  // close frame
            // Consume non-close frames (ping/pong)
            ::recv(client, peek_buf, 2, 0);
          }
#else
          // Non-blocking peek using MSG_PEEK | MSG_DONTWAIT — doesn't consume
          // data
          ssize_t const pn = ::recv(client, peek_buf, sizeof(peek_buf),
                                    MSG_PEEK | MSG_DONTWAIT);
          if (pn == 0) break;  // client closed connection
          if (pn >= 2) {
            uint8_t const opcode = static_cast<uint8_t>(peek_buf[0]) & 0x0F;
            if (opcode == 0x8) break;  // close frame
            // Consume the peeked bytes for non-close frames
            ::recv(client, peek_buf, sizeof(peek_buf), MSG_DONTWAIT);
          } else if (pn == 1) {
            // Partial frame header — likely close, break to be safe
            break;
          }
          // pn < 0 with EAGAIN is normal (no data available)
#endif
        }
        LOG_INFO("M4 HTTP: WebSocket preview client disconnected");
        close_sock(client);
        continue;
      }

      HttpResponse const resp = handle_request(req);
      std::string response_str = format_response(resp);

      sock_send(client, response_str.data(),
                static_cast<int>(response_str.size()));

      // Stream file body (suppressed for HEAD)
      if (resp.send_file && !resp.head_request) {
        FILE* f = fopen(resp.file_path.c_str(), "rb");
        if (f) {
          char fbuf[8192];
          size_t nr;
          while ((nr = fread(fbuf, 1, sizeof(fbuf), f)) > 0) {
            sock_send(client, fbuf, static_cast<int>(nr));
          }
          fclose(f);
        }
      }
    } else if (!raw.empty()) {  // empty: a port probe or a spare connection
      std::string const text = format_response(refusal);
      sock_send(client, text.data(), static_cast<int>(text.size()));
      drain_refused(client, running);
    }

    close_sock(client);
  }

  ::close(server_fd);
}

#endif  // _WIN32
