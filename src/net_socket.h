#pragma once

// A thin shim over BSD sockets and Winsock for local TCP servers.
//
// This is the one place with `#ifdef _WIN32` around sockets for the code that
// uses it (the KCPC binary server, the text IPC, the M4 web server and
// downloads; decision D5: std::thread and sockets, no SDL). It carries no
// policy: no threads, no framing, no logging.
//
// Client sockets are non-blocking. Every call that could wait takes a timeout
// instead, so a thread using this shim can always notice a stop flag: there is
// no blocking recv() or send() that only the peer can end. resolve_ipv4() and
// open_socket() are the exceptions, and say so.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct sockaddr;

namespace net {

// Wide enough for a POSIX fd and for a Winsock SOCKET (a UINT_PTR).
using Socket = std::intptr_t;
inline constexpr Socket kInvalidSocket = -1;

// Process-wide socket setup (WSAStartup on Windows, nothing elsewhere). Calls
// nest: each successful startup() needs one cleanup().
bool startup();
void cleanup();

// A listening socket bound to 127.0.0.1:port, or kInvalidSocket when the port
// is taken or anything else fails. Never binds another address. The socket is
// non-blocking, so accept_client() cannot hang on a connection that was reset
// between wait_readable() and accept().
Socket listen_loopback(int port, int backlog);

enum class ListenStatus : std::uint8_t {
  kOk,
  kBadAddress,     // not an IPv4 address in dotted form; nothing was bound
  kNotAssignable,  // this machine has no such address
  kFailed,         // the port is taken or not allowed, or anything else
};

struct ListenResult {
  ListenStatus status = ListenStatus::kFailed;
  Socket socket = kInvalidSocket;
  int port = 0;  // the port bound, also when 0 was asked for
};

// The same on an IPv4 address the user chose. Port 0 lets the system pick.
ListenResult listen_ipv4(const std::string& address, int port, int backlog);

// The first free port of 127.0.0.1:base_port .. base_port + count - 1. When
// all of them are taken, one the system picks: a client learns the port from
// the log or the startup manifest, so any port serves better than none.
ListenResult listen_loopback_from(int base_port, int count, int backlog);

// Whether `address` is an IPv4 address in dotted form, as listen_ipv4() needs.
bool is_ipv4(const std::string& address);

// Looks up the IPv4 address of `host` (host byte order). Waits for the
// system's resolver, which has no timeout to set: never call it from a thread
// that must notice a stop flag.
bool resolve_ipv4(const std::string& host, std::uint32_t& ip);

// The IPv4 address (host byte order) in a socket address, also when it is
// written as IPv6 (::a.b.c.d or ::ffff:a.b.c.d, so :: is 0.0.0.0 and ::1 is
// 0.0.0.1). False for any other address.
bool ipv4_in(const sockaddr* address, std::uint32_t& ip);

// A plain blocking socket, for a library that does its own I/O on it.
Socket open_socket(int family, int type, int protocol);

// The next pending connection as a non-blocking socket that will not raise
// SIGPIPE, or kInvalidSocket when none is pending.
Socket accept_client(Socket listener);

// A non-blocking client socket connected to 127.0.0.1:port, or
// kInvalidSocket. Waits up to timeout_ms for the connection to complete.
// An optional cancellation flag interrupts a pending TCP connection.
Socket connect_loopback(int port, int timeout_ms,
                        const std::atomic<bool>* cancel = nullptr);

// True when the socket has something to read or accept, or has been closed or
// failed (so the next recv_some() reports it); false on timeout.
bool wait_readable(Socket s, int timeout_ms);
// The same for several sockets at once: true when any of them is. At most 63
// sockets, which is what select() takes on Windows.
bool wait_any_readable(const std::vector<Socket>& sockets, int timeout_ms);
// True when the socket can take more bytes or has failed; false on timeout.
bool wait_writable(Socket s, int timeout_ms);

enum class IoStatus : std::uint8_t {
  kOk,          // `bytes` > 0 were transferred
  kWouldBlock,  // nothing transferred; wait and call again
  kClosed,      // the peer closed its side (recv only)
  kError,       // the connection is unusable
};

struct IoResult {
  IoStatus status = IoStatus::kError;
  std::size_t bytes = 0;
};

IoResult recv_some(Socket s, std::uint8_t* buf, std::size_t size);
IoResult send_some(Socket s, const std::uint8_t* buf, std::size_t size);

// Sends FIN: the peer reads end-of-stream once it has read everything already
// sent, while this side can still read. Closing a socket that has unread
// input makes the stack send a reset instead, which can destroy data the peer
// has not read yet; half-closing first and reading until the peer closes is
// how a last message is delivered reliably.
void shutdown_send(Socket s);

void close_socket(Socket s);

}  // namespace net
