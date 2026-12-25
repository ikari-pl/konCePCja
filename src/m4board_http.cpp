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
#include <list>
#include <sstream>
#include <string>
#include <system_error>

#include "autotype.h"
#include "kcpc/kcpc_host.h"
#include "koncepcja.h"
#include "log.h"
#include "m4board.h"
#include "m4board_web_assets.h"
#include "net_socket.h"
#include "rom_identify.h"
#include "subcycle/machine.h"
#include "z80_view.h"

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

namespace {
using Clock = std::chrono::steady_clock;
// How long a wait on a socket lasts before its thread looks at the stop flag.
constexpr int kStopCheckMs = 100;
// A client that says nothing for this long is dropped: a browser opens spare
// connections and simply opens another when it needs one.
constexpr auto kReadIdle = std::chrono::seconds(5);
// All of the request's headers, however slowly they come.
constexpr auto kHeaderLimit = std::chrono::seconds(15);
// A client that takes nothing for this long. Long, because a download paused
// in a browser looks like this, and it holds up nobody but itself.
constexpr auto kSendStall = std::chrono::minutes(2);
constexpr int kListenBacklog = 16;
constexpr size_t kMaxClients = 16;
constexpr int kMaxPreviews = 4;  // each keeps its client slot until it closes
}  // namespace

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

// ── Client sockets ───────────────────────────────────────
// They are non-blocking and waited on in slices, so no client can keep its
// thread from seeing that the server stops.

namespace {
// Reads what has arrived, waiting until `deadline` for something to. 0 when
// the client closed, failed or stayed silent, or the server is stopping.
size_t sock_recv(net::Socket s, char* buf, size_t size,
                 Clock::time_point deadline, const std::atomic<bool>& running) {
  while (running.load() && Clock::now() < deadline) {
    if (!net::wait_readable(s, kStopCheckMs)) continue;
    net::IoResult const r =
        net::recv_some(s, reinterpret_cast<std::uint8_t*>(buf), size);
    if (r.status == net::IoStatus::kOk) return r.bytes;
    if (r.status != net::IoStatus::kWouldBlock) return 0;
  }
  return 0;
}

// Sends all of `data`. False when the client is gone or stopped reading, or
// the server is stopping.
bool sock_send(net::Socket s, const char* data, size_t size,
               const std::atomic<bool>& running) {
  auto deadline = Clock::now() + kSendStall;
  while (size > 0) {
    if (!running.load() || Clock::now() >= deadline) return false;
    net::IoResult const r =
        net::send_some(s, reinterpret_cast<const std::uint8_t*>(data), size);
    if (r.status == net::IoStatus::kOk) {
      data += r.bytes;
      size -= r.bytes;
      deadline = Clock::now() + kSendStall;
    } else if (r.status == net::IoStatus::kWouldBlock) {
      net::wait_writable(s, kStopCheckMs);
    } else {
      return false;
    }
  }
  return true;
}
}  // namespace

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
int receive_request(net::Socket client, std::string& raw,
                    const std::atomic<bool>& running) {
  char buf[16384];
  size_t total = 0;  // headers and body; 0 until the headers are complete
  auto const headers_due = Clock::now() + kHeaderLimit;
  while (total == 0 || raw.size() < total) {
    auto deadline = Clock::now() + kReadIdle;
    if (total == 0) deadline = std::min(deadline, headers_due);
    size_t const n = sock_recv(client, buf, sizeof(buf), deadline, running);
    if (n == 0) return 400;  // closed or stalled before the end
    raw.append(buf, n);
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
void drain_refused(net::Socket client, const std::atomic<bool>& running) {
  net::shutdown_send(client);
  auto const end = Clock::now() + std::chrono::seconds(5);
  char buf[16384];
  while (sock_recv(client, buf, sizeof(buf),
                   std::min(end, Clock::now() + std::chrono::milliseconds(500)),
                   running) > 0) {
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

// ── WebSocket frames (RFC 6455) ──────────────────────────

namespace {
constexpr uint8_t kWsBinary = 0x2;
constexpr uint8_t kWsClose = 0x8;
constexpr uint8_t kWsPing = 0x9;
constexpr uint8_t kWsPong = 0xA;

bool ws_send(net::Socket fd, uint8_t opcode, const std::string& data,
             const std::atomic<bool>& running) {
  size_t const len = data.size();
  char header[10];
  size_t hlen = 0;
  header[0] = static_cast<char>(0x80 | opcode);  // FIN: the only frame
  if (len < 126) {
    header[1] = static_cast<char>(len);
    hlen = 2;
  } else if (len < 65536) {
    header[1] = 126;
    header[2] = static_cast<char>((len >> 8) & 0xFF);
    header[3] = static_cast<char>(len & 0xFF);
    hlen = 4;
  } else {
    header[1] = 127;
    for (int i = 0; i < 8; i++)
      header[2 + i] = static_cast<char>(
          (static_cast<uint64_t>(len) >> ((7 - i) * 8)) & 0xFF);
    hlen = 10;
  }
  return sock_send(fd, header, hlen, running) &&
         sock_send(fd, data.data(), len, running);
}

// Answers the frames a preview client sent, `in` being what has arrived of
// them. False when the connection is over.
bool ws_answer(net::Socket fd, std::string& in,
               const std::atomic<bool>& running) {
  while (in.size() >= 2) {
    uint8_t const opcode = static_cast<uint8_t>(in[0]) & 0x0F;
    bool const masked = (static_cast<uint8_t>(in[1]) & 0x80) != 0;
    size_t const len = static_cast<uint8_t>(in[1]) & 0x7F;
    // The page sends nothing. What a browser adds of its own, close and ping,
    // is at most this long.
    if (len > 125) return false;
    size_t const start = masked ? 6 : 2;
    if (in.size() < start + len) return true;
    std::string payload = in.substr(start, len);
    for (size_t i = 0; masked && i < len; i++)
      payload[i] = static_cast<char>(payload[i] ^ in[2 + (i % 4)]);
    in.erase(0, start + len);
    if (opcode == kWsClose) {
      ws_send(fd, kWsClose, payload.substr(0, 2), running);
      return false;
    }
    if (opcode == kWsPing && !ws_send(fd, kWsPong, payload, running))
      return false;
  }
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

std::string M4HttpServer::url_decode(const std::string& str, bool form) {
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
    } else if (form && str[i] == '+') {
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

  req.is_websocket_upgrade =
      lowercase(header_value(raw, "upgrade")) == "websocket";
  req.websocket_key = header_value(raw, "sec-websocket-key");

  req.content_type = header_value(raw, "content-type");
  size_t const bp = lowercase(req.content_type).find("boundary=");
  if (bp != std::string::npos) {
    req.boundary = req.content_type.substr(bp + 9);
    // Remove quotes if present
    if (!req.boundary.empty() && req.boundary.front() == '"') {
      req.boundary = req.boundary.substr(1);
      auto qp = req.boundary.find('"');
      if (qp != std::string::npos) req.boundary = req.boundary.substr(0, qp);
    }
    // Trim trailing parameters (e.g. "; charset=utf-8")
    auto semi = req.boundary.find(';');
    if (semi != std::string::npos) req.boundary = req.boundary.substr(0, semi);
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
  // A browser names the origin with every WebSocket, and may call one from
  // our own page cross-site because ws: is not http:.
  if (req.is_websocket_upgrade && !req.origin.empty()) return false;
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

  try {
    auto const target = m4_sd_resolve(web_path, g_m4board.current_dir);
    if (!target) return "/\n";
    auto const& canonical = target->host;
    std::string const rel_dir = target->sd_dir();

    std::string result = rel_dir + "\n";

    if (!std::filesystem::is_directory(canonical)) return rel_dir + "\n";

    for (const auto& entry : std::filesystem::directory_iterator(canonical)) {
      std::string const name = m4_host_name(entry.path());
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
  } catch (const std::system_error& e) {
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
  std::string const path = get_query_param(req.query_string, "path");

  resp.body = build_dir_txt(path);  // "" is the current directory
  resp.content_type = "text/plain; charset=utf-8";
  return resp;
}

M4HttpServer::HttpResponse M4HttpServer::handle_download(
    const HttpRequest& req) {
  HttpResponse resp;
  std::string const path = get_query_param(req.query_string, "path");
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
    auto const target = m4_sd_resolve(path);
    if (!target) {
      resp.status = 403;
      resp.status_text = "Forbidden";
      resp.body = "Path traversal blocked";
      return resp;
    }
    auto const& full = target->host;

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
  std::scoped_lock const one_change(change_mutex_);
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
    auto const target = m4_sd_resolve(filename);
    if (!target || target->sd == "/") {  // the card itself is no file
      resp.status = 403;
      resp.status_text = "Forbidden";
      resp.body = "Path traversal blocked";
      return resp;
    }

    auto const& dest = target->host;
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
  std::scoped_lock const one_change(change_mutex_);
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
  // NOLINTNEXTLINE(misc-const-correctness): assigned on the next line
  std::string cd_path = get_query_param(req.query_string, "cd");
  if (cd_path.empty()) cd_path = get_query_param(req.query_string, "cd2");
  if (!cd_path.empty()) {
    // As |CD does it, between two frames: the CPC's own M4 commands use the
    // directory and the disc image it may be in.
    M4CdResult result = M4CdResult::HostError;
    std::string error = "The CPC is busy, try again";
    cpc_with_machine_held([&] {
      error.clear();
      result = m4board_change_dir(cd_path, error);
      return 0;
    });
    if (result != M4CdResult::Ok) {
      resp.status = 404;
      resp.status_text = "Not Found";
      resp.content_type = "text/plain";
      switch (result) {
        case M4CdResult::NoSdPath:
          resp.status = 503;
          resp.status_text = "Service Unavailable";
          resp.body = "No SD path configured";
          break;
        case M4CdResult::Outside:
          resp.status = 403;
          resp.status_text = "Forbidden";
          resp.body = "Path traversal blocked";
          break;
        case M4CdResult::BadImage:
          resp.body = "Cannot open that disc image";
          break;
        case M4CdResult::InImage:
          resp.status = 409;
          resp.status_text = "Conflict";
          resp.body = "The CPC is inside a disc image; change to / or .. first";
          break;
        case M4CdResult::HostError:
          resp.status = 503;
          resp.status_text = "Service Unavailable";
          resp.body = error;
          break;
        default:
          resp.body = "Not a directory";
          break;
      }
      return resp;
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
  std::string const rm_path = get_query_param(req.query_string, "rm");
  if (!rm_path.empty()) {
    if (g_m4board.sd_root_path.empty()) {
      resp.status = 503;
      resp.status_text = "Service Unavailable";
      resp.body = "No SD path configured";
      return resp;
    }
    try {
      auto const target = m4_sd_resolve(rm_path);
      if (!target) {
        resp.status = 403;
        resp.status_text = "Forbidden";
        resp.body = "Path traversal blocked";
        return resp;
      }
      if (std::filesystem::remove(target->host)) {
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
  std::string const mkdir_name = get_query_param(req.query_string, "mkdir");
  if (!mkdir_name.empty()) {
    if (g_m4board.sd_root_path.empty()) {
      resp.status = 503;
      resp.status_text = "Service Unavailable";
      resp.body = "No SD path configured";
      return resp;
    }
    try {
      auto const target = m4_sd_resolve(mkdir_name);
      if (!target) {
        resp.status = 403;
        resp.status_text = "Forbidden";
        resp.body = "Path traversal blocked";
        return resp;
      }
      std::filesystem::create_directories(target->host);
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
       << R"(  "bind_ip": ")" << json_escape(bind_ip()) << "\",\n"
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
  std::string const rel_path =
      url_decode(req.path.substr(4), /*form=*/false);  // skip "/sd/"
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
    auto const target = m4_sd_resolve("/" + rel_path);
    if (!target) {
      resp.status = 403;
      resp.status_text = "Forbidden";
      resp.body = "Path traversal blocked";
      return resp;
    }
    auto const& full = target->host;

    if (!std::filesystem::exists(full)) {
      resp.status = 404;
      resp.status_text = "Not Found";
      resp.body = "File not found";
      return resp;
    }

    if (std::filesystem::is_directory(full)) {
      // Return directory listing for this path
      resp.body = build_dir_txt(target->sd_dir());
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
                                    bool user_override, bool active) {
  std::scoped_lock const lock(port_mutex_);
  for (auto& m : port_mappings_) {
    if (m.cpc_port == cpc_port) {
      m.host_port = host_port;
      m.user_override = user_override;
      if (active) m.active = true;
      return;
    }
  }
  port_mappings_.push_back({cpc_port, host_port, user_override, active, ""});
}

void M4HttpServer::set_host_port_inactive(uint16_t host_port) {
  std::scoped_lock const lock(port_mutex_);
  for (auto& m : port_mappings_) {
    if (m.host_port == host_port && m.active) {
      m.active = false;
      LOG_DEBUG("M4: port mapping CPC " << m.cpc_port << " -> host "
                                        << m.host_port << " now inactive");
      break;
    }
  }
}

void M4HttpServer::set_all_ports_inactive() {
  std::scoped_lock const lock(port_mutex_);
  for (auto& m : port_mappings_) m.active = false;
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
  snapshot_paused.store(cpc_announced_stopped());

  if (pending_reset.exchange(false)) {
    emulator_reset();
    LOG_INFO("M4 HTTP: reset executed");
  }
  if (pending_pause_toggle.exchange(false)) {
    // Not CPC.paused, which any lease sets for as long as it is held.
    bool const paused = cpc_announced_stopped();
    if (paused)
      cpc_run();  // not dropped under another actor's lease (beads-jlbg)
    else
      cpc_pause();
    LOG_INFO("M4 HTTP: " << (paused ? "resumed" : "paused"));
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

bool M4HttpServer::start(int port, const std::string& bind_ip) {
  std::scoped_lock const lock(lifecycle_mutex_);
  if (running.load()) return true;
  if (!net::startup()) {
    LOG_ERROR("M4 HTTP: no network sockets on this system");
    return false;
  }

  std::string address = bind_ip;
  if (address.empty() || lowercase(address) == "localhost")
    address = "127.0.0.1";
  int const first = std::max(port, 0);
  int const last = first == 0 ? 0 : std::min(first + 9, 65535);
  net::ListenResult listener;
  for (int p = first; p <= last; p++) {
    listener = net::listen_ipv4(address, p, kListenBacklog);
    // An address that cannot be used must not become "every interface", nor
    // leave the board without its page.
    // Loopback aliases such as 127.0.0.2: macOS has them all, Linux after
    // "sudo ip addr add 127.0.0.2/8 dev lo", Windows needs an administrator.
    if (listener.status == net::ListenStatus::kBadAddress ||
        listener.status == net::ListenStatus::kNotAssignable) {
      LOG_ERROR("M4 HTTP: \"" << address
                              << "\" is not an IPv4 address of this machine."
                              << " Falling back to 127.0.0.1");
      address = "127.0.0.1";
      listener = net::listen_ipv4(address, p, kListenBacklog);
    }
    if (listener.status == net::ListenStatus::kOk) break;
  }
  bind_ip_ = address;
  if (listener.status != net::ListenStatus::kOk) {
    LOG_ERROR("M4 HTTP: could not bind to ports " << first << "-" << last
                                                  << " on " << address);
    net::cleanup();
    return false;
  }

  actual_port.store(listener.port);
  running.store(true);
  LOG_INFO("M4 HTTP server: listening on " << address << ":" << listener.port);
  try {
    server_thread =
        std::thread([this, socket = listener.socket] { run(socket); });
  } catch (const std::system_error& e) {  // no thread to be had
    LOG_ERROR("M4 HTTP: " << e.what());
    running.store(false);
    actual_port.store(0);
    net::close_socket(listener.socket);
    net::cleanup();
    return false;
  }
  return true;
}

void M4HttpServer::stop() {
  std::scoped_lock const lock(lifecycle_mutex_);
  if (!server_thread.joinable()) return;
  running.store(false);
  server_thread.join();
  actual_port.store(0);
  net::cleanup();
}

// ── Server threads ───────────────────────────────────────

// Accepts clients and gives each a thread of its own, so one that is slow,
// silent or watching the preview keeps nobody else waiting.
void M4HttpServer::run(net::Socket listener) {
  struct Client {
    std::thread thread;
    std::atomic<bool> done{false};
  };
  std::list<Client> clients;
  while (running.load()) {
    for (auto it = clients.begin(); it != clients.end();) {
      if (it->done.load()) {
        it->thread.join();
        it = clients.erase(it);
      } else {
        ++it;
      }
    }
    if (clients.size() >= kMaxClients) {  // the next ones wait in the backlog
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      continue;
    }
    if (!net::wait_readable(listener, kStopCheckMs)) continue;
    net::Socket const socket = net::accept_client(listener);
    if (socket == net::kInvalidSocket) continue;
    Client& client = clients.emplace_back();
    try {
      client.thread = std::thread([this, socket, &client] {
        serve(socket);
        net::close_socket(socket);
        client.done.store(true);
      });
    } catch (const std::system_error& e) {
      LOG_ERROR("M4 HTTP: no thread for a client: " << e.what());
      net::close_socket(socket);
      clients.pop_back();
    }
  }
  for (Client& client : clients) client.thread.join();
  net::close_socket(listener);
}

// One request and its reply; the caller closes the socket.
void M4HttpServer::serve(net::Socket client) {
  std::string raw;
  int const received = receive_request(client, raw, running);
  if (raw.empty()) return;  // a port probe or a spare connection
  HttpRequest req;
  HttpResponse resp;
  if (!admit_request(received, raw, req, resp)) {
    std::string const text = format_response(resp);
    sock_send(client, text.data(), text.size(), running);
    drain_refused(client, running);
    return;
  }
  if (req.is_websocket_upgrade && req.path == "/ws/preview" &&
      !req.websocket_key.empty()) {
    if (++preview_clients_ <= kMaxPreviews) {
      serve_preview(client, req);
      --preview_clients_;
      return;
    }
    --preview_clients_;
    resp.status = 503;
    resp.status_text = "Service Unavailable";
    resp.body = "Too many open previews";
  } else {
    try {
      resp = handle_request(req);
    } catch (const std::system_error&) {
      // std::filesystem refuses a name that is not UTF-8.
      resp.status = 400;
      resp.status_text = "Bad Request";
      resp.body = "Invalid file name";
    }
  }

  FILE* file = nullptr;
  if (resp.send_file && !resp.head_request) {
    file = fopen(resp.file_path.c_str(), "rb");
    if (!file) {
      resp = HttpResponse{};
      resp.status = 500;
      resp.status_text = "Internal Server Error";
      resp.content_type = "text/plain";
      resp.body = "Cannot read the file";
    }
  }
  std::string const text = format_response(resp);
  bool sent = sock_send(client, text.data(), text.size(), running);
  if (!file) return;
  char buf[16384];
  while (sent) {
    size_t const n = fread(buf, 1, sizeof(buf), file);
    if (n == 0) break;
    sent = sock_send(client, buf, n, running);
  }
  fclose(file);
}

// Pushes the machine's frame about five times a second until the client
// closes or the server stops.
void M4HttpServer::serve_preview(net::Socket client, const HttpRequest& req) {
  std::string const handshake =
      "HTTP/1.1 101 Switching Protocols\r\n"
      "Upgrade: websocket\r\n"
      "Connection: Upgrade\r\n"
      "Sec-WebSocket-Accept: " +
      ws_accept_key(req.websocket_key) + "\r\n\r\n";
  if (!sock_send(client, handshake.data(), handshake.size(), running)) return;
  LOG_INFO("M4 HTTP: WebSocket preview client connected");
  std::string in;
  bool open = true;
  while (open && running.load()) {
    HttpResponse const frame = handle_preview(req);
    if (frame.status == 200 && !ws_send(client, kWsBinary, frame.body, running))
      break;
    auto const next = Clock::now() + std::chrono::milliseconds(200);
    while (open && running.load() && Clock::now() < next) {
      if (!net::wait_readable(client, kStopCheckMs)) continue;
      std::uint8_t buf[512];
      net::IoResult const r = net::recv_some(client, buf, sizeof(buf));
      if (r.status == net::IoStatus::kWouldBlock) continue;
      open = r.status == net::IoStatus::kOk;
      if (!open) break;
      in.append(reinterpret_cast<const char*>(buf), r.bytes);
      open = ws_answer(client, in, running);
    }
  }
  LOG_INFO("M4 HTTP: WebSocket preview client disconnected");
}
