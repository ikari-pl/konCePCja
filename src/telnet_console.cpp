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

#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

#include "autotype.h"
#include "http_guard.h"
#include "log.h"
#include "net_socket.h"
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

  // Convert ANSI escape sequences to autotype ~KEY~ syntax.
  // Everything else passes through as literal characters.
  std::string autotype_text;
  for (size_t i = 0; i < buf.size(); i++) {
    uint8_t const ch = static_cast<uint8_t>(buf[i]);

    // ANSI escape: \x1b[ followed by a letter
    if (ch == 0x1b && i + 2 < buf.size() && buf[i + 1] == '[') {
      char const code = buf[i + 2];
      i += 2;
      switch (code) {
        case 'A':
          autotype_text += "~UP~";
          continue;
        case 'B':
          autotype_text += "~DOWN~";
          continue;
        case 'C':
          autotype_text += "~RIGHT~";
          continue;
        case 'D':
          autotype_text += "~LEFT~";
          continue;
        default:
          break;  // unknown — fall through
      }
    }

    // Bare ESC (no [ follows, or end of buffer)
    if (ch == 0x1b) {
      autotype_text += "~ESC~";
      continue;
    }

    // DEL / Backspace
    if (ch == 0x7f || ch == 0x08) {
      autotype_text += "~DEL~";
      continue;
    }

    // Tab
    if (ch == 0x09) {
      autotype_text += "~TAB~";
      continue;
    }

    // Ctrl+C → ESC (common telnet interrupt)
    if (ch == 0x03) {
      autotype_text += "~ESC~";
      continue;
    }

    // CR or LF → newline (autotype maps \n to RETURN)
    if (ch == 0x0d) {
      autotype_text += '\n';
      // Skip a following LF (CR+LF pair)
      if (i + 1 < buf.size() && buf[i + 1] == 0x0a) i++;
      continue;
    }
    if (ch == 0x0a) {
      autotype_text += '\n';
      continue;
    }

    // Printable ASCII — pass through directly
    if (ch >= 0x20 && ch < 0x7f) {
      autotype_text += static_cast<char>(ch);
      continue;
    }

    // Everything else: skip
  }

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

  net::Socket listener = net::kInvalidSocket;
  int bound_port = 0;
  for (int p = base_port_; p < base_port_ + 10; p++) {
    listener = net::listen_loopback(p, kListenBacklog);
    if (listener != net::kInvalidSocket) {
      bound_port = p;
      break;
    }
  }
  if (bound_port == 0) {
    LOG_ERROR("Telnet: could not bind to any port in range "
              << base_port_ << "-" << (base_port_ + 9));
    net::cleanup();
    return;
  }

  actual_port.store(bound_port);
  LOG_INFO("Telnet console: listening on port " << bound_port);

  net::Socket client = net::kInvalidSocket;
  std::string unsent;       // taken from the ring, not yet on the socket
  bool first_read = false;  // nothing has been read from this client yet
  auto const drop_client = [&] {
    net::close_socket(client);
    client = net::kInvalidSocket;
    client_connected.store(false);
  };

  while (running.load()) {
    bool const have_client = client != net::kInvalidSocket;

    // Accept new connection (replaces existing)
    if (net::wait_readable(listener, have_client ? 0 : kPollMs)) {
      net::Socket const accepted = net::accept_client(listener);
      if (accepted != net::kInvalidSocket) {
        net::close_socket(client);
        client = accepted;
        client_connected.store(true);
        unsent = kBanner;
        first_read = true;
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
        if (first_read &&
            (http_guard::is_request_line(text.substr(0, text.find('\n'))) ||
             http_guard::is_binary_handshake(text))) {
          drop_client();
          continue;
        }
        first_read = false;
        std::scoped_lock const lock(input_mutex);
        static constexpr size_t MAX_PENDING_INPUT = 4096;
        size_t const space = (pending_input.size() < MAX_PENDING_INPUT)
                                 ? MAX_PENDING_INPUT - pending_input.size()
                                 : 0;
        pending_input.append(text.substr(0, space));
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
  net::close_socket(listener);
  net::cleanup();
}
