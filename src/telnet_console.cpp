/* konCePCja - Amstrad CPC Emulator
   Telnet Console — mirrors CPC text output and injects keyboard input
   over a persistent TCP connection on port 6544 (IPC+1).

   Output: Hooks TXT_OUTPUT (&BB5A) via the Z80 execution loop.
           Characters are pushed to a lock-free SPSC ring buffer
           and flushed to the TCP client by the server thread.

           LIMITATION -- this mirrors firmware OUTPUT only. The line
           editor's echo of characters the USER types does NOT route
           through &BB5A (verified: a breakpoint there never fires while
           typing, while BASIC's "Ready" does hit it; &BB5D/TXT_WR_CHAR
           does not fire either -- the editor uses an internal path). So
           whatever you inject with `autotype` never appears on this
           stream. Never use this console as an oracle for INPUT: a test
           that types and then searches the mirror for what it typed
           finds nothing, no matter how well typing works. That is
           exactly what made beads-qgxr look like a keyboard defect for
           three sessions. Assert on firmware output, or read back the
           screen (`screenshot`) / the key-state map at B635.

   Input:  Received bytes are buffered and fed to AutoTypeQueue
           each frame by the main loop, converting ANSI escape
           sequences to CPC special keys.
*/

#include "telnet_console.h"

#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

#include "autotype.h"
#include "http_guard.h"
#include "log.h"
#include "net_socket.h"
#include "telnet_keys_testable.h"
#include "z80_view.h"

TelnetConsole g_telnet;

// ── Z80 hook callback ──────────────────────────────────

namespace {
void txt_output_hook(uint8_t ch) { g_telnet.on_txt_output(ch); }
}  // namespace

// ── Ring buffer (SPSC) ─────────────────────────────────

void TelnetConsole::on_txt_output(uint8_t ch) {
  int const head = output_head.load(std::memory_order_relaxed);
  int const next = (head + 1) % OUTPUT_BUF_SIZE;
  // If buffer full, drop character (server not draining fast enough)
  if (next == output_tail.load(std::memory_order_acquire)) return;
  output_buf[head] = ch;
  output_head.store(next, std::memory_order_release);
}

void TelnetConsole::clear_output() {
  // Called from emulator_reset, which holds a pause lease: the Z80 producer
  // is idle and cannot be mid-write. The server thread may be mid-flush,
  // though, so the reset must take output_mutex — otherwise it can store
  // tail=0 between the consumer's tail load and tail store, and the
  // consumer's advanced tail then points past a zeroed head, sending stale
  // pre-reset bytes to the next client.
  std::scoped_lock const lock(output_mutex);
  output_tail.store(0, std::memory_order_release);
  output_head.store(0, std::memory_order_release);
}

// ── Input drain (called from main loop each frame) ─────

void TelnetConsole::drain_input() {
  std::string buf;
  {
    std::scoped_lock const lock(input_mutex);
    if (pending_input.empty()) return;
    buf.swap(pending_input);
  }

  std::string const autotype_text = telnet_keys::to_autotype(buf);
  if (!autotype_text.empty()) {
    g_autotype_queue.enqueue(autotype_text);
  }
}

// ── Lifecycle ──────────────────────────────────────────

TelnetConsole::~TelnetConsole() { stop(); }

void TelnetConsole::start(int base_port) {
  if (running.load()) return;
  base_port_ = base_port;
  running.store(true);
  output_head.store(0);
  output_tail.store(0);
  z80_set_txt_output_hook(&txt_output_hook, 0xBB5A);
  z80_set_bdos_output_hook(
      &txt_output_hook);  // CP/M: BDOS C_WRITE (C=2, char in E)
  server_thread = std::thread(&TelnetConsole::run, this);
}

void TelnetConsole::stop() {
  running.store(false);
  z80_set_txt_output_hook(nullptr, 0);
  z80_set_bdos_output_hook(nullptr);
  if (server_thread.joinable()) server_thread.join();
}

// ── Server thread ──────────────────────────────────────

namespace {
// How long one pass of the server loop waits for the client, or for one to
// connect: also how often buffered output is flushed.
constexpr int kPollMs = 50;
constexpr int kListenBacklog = 4;
constexpr int kPortAttempts = 10;
// How long a connection that says nothing waits before it takes the console
// from the client that has it. A web request sends its first line at once.
constexpr std::chrono::milliseconds kTakeoverGrace{300};

bool is_web_request(std::string_view first_bytes) {
  return http_guard::is_request_line(
             first_bytes.substr(0, first_bytes.find('\n'))) ||
         http_guard::is_binary_handshake(first_bytes);
}
constexpr std::string_view kBanner = "konCePCja CPC Telnet Console\r\n---\r\n";
}  // namespace

std::string TelnetConsole::take_output() {
  std::string out;
  std::scoped_lock const lock(output_mutex);
  int tail = output_tail.load(std::memory_order_relaxed);
  int const head = output_head.load(std::memory_order_acquire);
  while (tail != head) {
    uint8_t const ch = output_buf[tail];
    tail = (tail + 1) % OUTPUT_BUF_SIZE;
    // Convert CPC carriage return to telnet CR+LF
    if (ch == 0x0d) {
      out += "\r\n";
    } else if (ch == 0x0a || ch == 0x07 || (ch >= 0x20 && ch < 0x7f)) {
      out += static_cast<char>(ch);
    }
    // Other control chars: skip
  }
  output_tail.store(tail, std::memory_order_release);
  return out;
}

void TelnetConsole::run() {
  if (!net::startup()) return;

  net::ListenResult const listening =
      net::listen_loopback_from(base_port_, kPortAttempts, kListenBacklog);
  if (listening.status != net::ListenStatus::kOk) {
    LOG_ERROR("Telnet: could not bind to any port");
    net::cleanup();
    return;
  }
  net::Socket const listener = listening.socket;

  actual_port.store(listening.port);
  LOG_INFO("Telnet console: listening on port " << listening.port);

  net::Socket client = net::kInvalidSocket;
  std::string unsent;       // taken from the ring, not yet on the socket
  bool first_read = false;  // nothing has been read from this client yet
  auto const drop_client = [&] {
    net::close_socket(client);
    client = net::kInvalidSocket;
    client_connected.store(false);
  };

  telnet_keys::InputFilter input;
  auto const attach = [&](net::Socket accepted) {
    input = {};
    net::close_socket(client);
    client = accepted;
    client_connected.store(true);
    unsent = kBanner;
    first_read = true;
  };
  auto const type = [&](const std::string& keys) {
    if (keys.empty()) return;
    first_read = false;
    LOG_VERBOSE("Telnet input: " << keys.size() << " bytes after negotiation")
    std::scoped_lock const lock(input_mutex);
    static constexpr size_t MAX_PENDING_INPUT = 4096;
    size_t const space = (pending_input.size() < MAX_PENDING_INPUT)
                             ? MAX_PENDING_INPUT - pending_input.size()
                             : 0;
    pending_input.append(keys, 0, space);
  };
  // A new connection replaces the client, but only once it is known not to be
  // a web request: a refused one must not cost the user the session. The
  // next one waits in the backlog meanwhile.
  net::Socket newcomer = net::kInvalidSocket;
  std::chrono::steady_clock::time_point takeover;

  while (running.load()) {
    bool const have_client = client != net::kInvalidSocket;

    if (newcomer == net::kInvalidSocket &&
        net::wait_readable(listener, have_client ? 0 : kPollMs)) {
      net::Socket const accepted = net::accept_client(listener);
      if (accepted != net::kInvalidSocket) {
        if (have_client) {
          newcomer = accepted;
          takeover = std::chrono::steady_clock::now() + kTakeoverGrace;
        } else {
          attach(accepted);
        }
      }
    }
    if (newcomer != net::kInvalidSocket) {
      if (net::wait_readable(newcomer, 0)) {
        std::uint8_t buf[4096];
        net::IoResult const r = net::recv_some(newcomer, buf, sizeof(buf));
        std::string_view const text(reinterpret_cast<const char*>(buf),
                                    r.bytes);
        telnet_keys::InputFilter next;
        const auto keys = next.filter(text);
        if (r.status == net::IoStatus::kOk && !is_web_request(keys)) {
          attach(newcomer);
          input = next;
          type(keys);
          newcomer = net::kInvalidSocket;
        } else if (r.status != net::IoStatus::kWouldBlock) {
          net::close_socket(newcomer);
          newcomer = net::kInvalidSocket;
        }
      } else if (!have_client || std::chrono::steady_clock::now() >= takeover) {
        attach(newcomer);
        newcomer = net::kInvalidSocket;
      }
    }
    if (client == net::kInvalidSocket) continue;

    // Read input from client. One just accepted is not waited for, so that
    // its banner goes out at once.
    if (net::wait_readable(client, have_client ? kPollMs : 0)) {
      std::uint8_t buf[4096];
      net::IoResult const r = net::recv_some(client, buf, sizeof(buf));
      if (r.status == net::IoStatus::kOk) {
        std::string_view const text(reinterpret_cast<const char*>(buf),
                                    r.bytes);
        // Window-size subnegotiation contains NULs. Check the first
        // actual payload, even when negotiation took several reads.
        const auto keys = input.filter(text);
        if (first_read && is_web_request(keys)) {
          drop_client();
          continue;
        }
        type(keys);
      } else if (r.status != net::IoStatus::kWouldBlock) {
        drop_client();
        continue;
      }
    }

    // Flush output to the client. While it does not read, the text stays in
    // the ring, which drops what no longer fits.
    if (unsent.empty()) unsent = take_output();
    if (!unsent.empty()) {
      net::IoResult const r = net::send_some(
          client, reinterpret_cast<const std::uint8_t*>(unsent.data()),
          unsent.size());
      if (r.status == net::IoStatus::kOk) {
        unsent.erase(0, r.bytes);
      } else if (r.status != net::IoStatus::kWouldBlock) {
        drop_client();
      }
    }
  }

  drop_client();
  net::close_socket(newcomer);
  net::close_socket(listener);
  net::cleanup();
}
