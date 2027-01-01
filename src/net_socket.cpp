#include "net_socket.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#endif

#include <algorithm>
#include <cstring>

namespace net {

namespace {

#ifdef _WIN32
using NativeSocket = SOCKET;
constexpr int kSendFlags = 0;

NativeSocket native(Socket s) { return static_cast<NativeSocket>(s); }
Socket wrap(NativeSocket s) {
  return s == INVALID_SOCKET ? kInvalidSocket : static_cast<Socket>(s);
}
bool would_block() {
  int const e = WSAGetLastError();
  return e == WSAEWOULDBLOCK || e == WSAEINTR;
}
bool connect_pending() { return WSAGetLastError() == WSAEWOULDBLOCK; }
bool address_not_assignable() { return WSAGetLastError() == WSAEADDRNOTAVAIL; }
bool set_nonblocking(NativeSocket s) {
  u_long on = 1;
  return ioctlsocket(s, FIONBIO, &on) == 0;
}
bool no_sigpipe(NativeSocket /*s*/) { return true; }
void close_native(NativeSocket s) { closesocket(s); }

// SO_REUSEADDR means something else on Windows: it lets a second socket bind
// a port that is already being listened on, so two cores would share a port
// and the probe for the next free one would never move on. SO_EXCLUSIVEADDRUSE
// is the option that gives the POSIX behaviour.
void set_listen_options(NativeSocket s) {
  BOOL on = TRUE;
  setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
             reinterpret_cast<const char*>(&on), sizeof(on));
}

// 1 ready, 0 timeout. An error counts as ready: the following recv/send
// reports it.
bool wait_for(NativeSocket s, bool for_write, int timeout_ms) {
  fd_set set;
  fd_set failed;
  FD_ZERO(&set);
  FD_ZERO(&failed);
  FD_SET(s, &set);
  FD_SET(s, &failed);
  timeval tv{};
  tv.tv_sec = timeout_ms / 1000;
  tv.tv_usec = (timeout_ms % 1000) * 1000;
  int const r = select(0, for_write ? nullptr : &set,
                       for_write ? &set : nullptr, &failed, &tv);
  return r != 0;
}

bool wait_for_any(const std::vector<Socket>& sockets, int timeout_ms) {
  fd_set set;
  FD_ZERO(&set);
  for (Socket const s : sockets) FD_SET(native(s), &set);
  timeval tv{};
  tv.tv_sec = timeout_ms / 1000;
  tv.tv_usec = (timeout_ms % 1000) * 1000;
  return select(0, &set, nullptr, nullptr, &tv) != 0;
}
#else
using NativeSocket = int;
#ifdef __APPLE__
constexpr int kSendFlags = 0;  // no MSG_NOSIGNAL; SO_NOSIGPIPE per socket
#else
constexpr int kSendFlags = MSG_NOSIGNAL;
#endif

NativeSocket native(Socket s) { return static_cast<NativeSocket>(s); }
Socket wrap(NativeSocket s) {
  return s < 0 ? kInvalidSocket : static_cast<Socket>(s);
}
bool would_block() {
  return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}
bool connect_pending() { return errno == EINPROGRESS || errno == EINTR; }
bool address_not_assignable() { return errno == EADDRNOTAVAIL; }
bool set_nonblocking(NativeSocket s) {
  int const flags = fcntl(s, F_GETFL, 0);
  return flags >= 0 && fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
}
// A send() to a peer that went away must fail with EPIPE, not kill the
// emulator with SIGPIPE. False when the option could not be set: macOS
// refuses it (EINVAL) on a connection the peer already reset, and a send on
// that socket would then raise SIGPIPE (beads-um90).
bool no_sigpipe(NativeSocket s) {
#ifdef __APPLE__
  int one = 1;
  return setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)) == 0;
#else
  (void)s;
  return true;
#endif
}
void close_native(NativeSocket s) { ::close(s); }

// Lets a restarted core bind its port again while old connections linger in
// TIME_WAIT. On POSIX it does not let two sockets listen on one port.
void set_listen_options(NativeSocket s) {
  int one = 1;
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
}

// poll(), not select(): select() is undefined for descriptors >= FD_SETSIZE
// and the GUI process holds plenty.
bool wait_for(NativeSocket s, bool for_write, int timeout_ms) {
  pollfd p{};
  p.fd = s;
  p.events = for_write ? POLLOUT : POLLIN;
  int const r = ::poll(&p, 1, timeout_ms);
  if (r < 0) return errno != EINTR;
  return r > 0;
}

bool wait_for_any(const std::vector<Socket>& sockets, int timeout_ms) {
  std::vector<pollfd> polled;
  polled.reserve(sockets.size());
  for (Socket const s : sockets) polled.push_back({native(s), POLLIN, 0});
  int const r =
      ::poll(polled.data(), static_cast<nfds_t>(polled.size()), timeout_ms);
  if (r < 0) return errno != EINTR;
  return r > 0;
}
#endif

void no_delay(NativeSocket s) {
  // Frames are small and answered one for one; do not let Nagle hold a reply
  // back waiting for an ACK.
  int one = 1;
  setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one),
             sizeof(one));
}

sockaddr_in loopback(int port) {
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = htons(static_cast<std::uint16_t>(port));
  return addr;
}

}  // namespace

bool startup() {
#ifdef _WIN32
  WSADATA wsa;
  return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
#else
  return true;
#endif
}

void cleanup() {
#ifdef _WIN32
  WSACleanup();
#endif
}

bool is_ipv4(const std::string& address) {
  in_addr parsed{};
  return inet_pton(AF_INET, address.c_str(), &parsed) == 1;
}

bool resolve_ipv4(const std::string& host, std::uint32_t& ip) {
  addrinfo hints{};
  hints.ai_family = AF_INET;
  addrinfo* found = nullptr;
  if (getaddrinfo(host.c_str(), nullptr, &hints, &found) != 0 ||
      found == nullptr)
    return false;
  bool const ok = ipv4_in(found->ai_addr, ip);
  freeaddrinfo(found);
  return ok;
}

bool ipv4_in(const sockaddr* address, std::uint32_t& ip) {
  if (address->sa_family == AF_INET) {
    sockaddr_in in{};
    std::memcpy(&in, address, sizeof(in));
    ip = ntohl(in.sin_addr.s_addr);
    return true;
  }
  if (address->sa_family != AF_INET6) return false;
  sockaddr_in6 in{};
  std::memcpy(&in, address, sizeof(in));
  std::uint8_t b[16];
  std::memcpy(b, &in.sin6_addr, sizeof(b));
  bool const zeros =
      std::all_of(b, b + 10, [](std::uint8_t v) { return v == 0; });
  bool const mapped =
      (b[10] == 0 && b[11] == 0) || (b[10] == 0xFF && b[11] == 0xFF);
  if (!zeros || !mapped) return false;
  std::uint32_t net_order = 0;
  std::memcpy(&net_order, b + 12, sizeof(net_order));
  ip = ntohl(net_order);
  return true;
}

Socket open_socket(int family, int type, int protocol) {
  return wrap(::socket(family, type, protocol));
}

ListenResult listen_ipv4(const std::string& address, int port, int backlog) {
  ListenResult result;
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  // A string that is no address leaves sin_addr at 0.0.0.0, which would
  // listen on every interface.
  if (inet_pton(AF_INET, address.c_str(), &addr.sin_addr) != 1) {
    result.status = ListenStatus::kBadAddress;
    return result;
  }
  if (port < 0 || port > 65535) return result;
  addr.sin_port = htons(static_cast<std::uint16_t>(port));
  NativeSocket const s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (wrap(s) == kInvalidSocket) return result;
  set_listen_options(s);
  if (::bind(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
    if (address_not_assignable()) result.status = ListenStatus::kNotAssignable;
    close_native(s);
    return result;
  }
#ifdef _WIN32
  int len = sizeof(addr);
#else
  socklen_t len = sizeof(addr);
#endif
  if (::listen(s, backlog) != 0 || !set_nonblocking(s) ||
      getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
    close_native(s);
    return result;
  }
  result.status = ListenStatus::kOk;
  result.socket = wrap(s);
  result.port = ntohs(addr.sin_port);
  return result;
}

Socket listen_loopback(int port, int backlog) {
  if (port <= 0) return kInvalidSocket;
  return listen_ipv4("127.0.0.1", port, backlog).socket;
}

ListenResult listen_loopback_from(int base_port, int count, int backlog) {
  for (int p = base_port; p < base_port + count; p++) {
    if (p <= 0) continue;
    ListenResult const r = listen_ipv4("127.0.0.1", p, backlog);
    if (r.status == ListenStatus::kOk) return r;
  }
  return listen_ipv4("127.0.0.1", 0, backlog);
}

Socket accept_client(Socket listener) {
  NativeSocket const s = ::accept(native(listener), nullptr, nullptr);
  if (wrap(s) == kInvalidSocket) return kInvalidSocket;
  // A connection that cannot be kept from raising SIGPIPE is one the peer
  // has already reset: drop it.
  if (!set_nonblocking(s) || !no_sigpipe(s)) {
    close_native(s);
    return kInvalidSocket;
  }
  no_delay(s);
  return wrap(s);
}

Socket connect_loopback(int port, int timeout_ms,
                        const std::atomic<bool>* cancel) {
  if (port <= 0 || port > 65535) return kInvalidSocket;
  NativeSocket const s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (wrap(s) == kInvalidSocket) return kInvalidSocket;
  if (!set_nonblocking(s) || !no_sigpipe(s)) {
    close_native(s);
    return kInvalidSocket;
  }
  no_delay(s);
  sockaddr_in const addr = loopback(port);
  if (::connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) !=
      0) {
    bool connected = false;
    bool ready = false;
    if (connect_pending()) {
      // A full accept queue can delay even a loopback connection.
      do {
        if (cancel && cancel->load()) break;
        const int slice = cancel ? std::min(timeout_ms, 50) : timeout_ms;
        ready = wait_for(s, true, slice);
        timeout_ms -= slice;
      } while (!ready && timeout_ms > 0);
    }
    if (ready) {
      int err = 0;
#ifdef _WIN32
      int len = sizeof(err);
#else
      socklen_t len = sizeof(err);
#endif
      connected = getsockopt(s, SOL_SOCKET, SO_ERROR,
                             reinterpret_cast<char*>(&err), &len) == 0 &&
                  err == 0;
    }
    if (!connected) {
      close_native(s);
      return kInvalidSocket;
    }
  }
  return wrap(s);
}

bool wait_readable(Socket s, int timeout_ms) {
  return wait_for(native(s), false, timeout_ms);
}

bool wait_any_readable(const std::vector<Socket>& sockets, int timeout_ms) {
  return wait_for_any(sockets, timeout_ms);
}

bool wait_writable(Socket s, int timeout_ms) {
  return wait_for(native(s), true, timeout_ms);
}

IoResult recv_some(Socket s, std::uint8_t* buf, std::size_t size) {
#ifdef _WIN32
  int const n = ::recv(native(s), reinterpret_cast<char*>(buf),
                       static_cast<int>(size), 0);
#else
  ssize_t const n = ::recv(native(s), buf, size, 0);
#endif
  if (n > 0) return {IoStatus::kOk, static_cast<std::size_t>(n)};
  if (n == 0) return {IoStatus::kClosed, 0};
  return {would_block() ? IoStatus::kWouldBlock : IoStatus::kError, 0};
}

IoResult send_some(Socket s, const std::uint8_t* buf, std::size_t size) {
#ifdef _WIN32
  int const n = ::send(native(s), reinterpret_cast<const char*>(buf),
                       static_cast<int>(size), kSendFlags);
#else
  ssize_t const n = ::send(native(s), buf, size, kSendFlags);
#endif
  if (n > 0) return {IoStatus::kOk, static_cast<std::size_t>(n)};
  return {would_block() ? IoStatus::kWouldBlock : IoStatus::kError, 0};
}

void shutdown_send(Socket s) {
#ifdef _WIN32
  ::shutdown(native(s), SD_SEND);
#else
  ::shutdown(native(s), SHUT_WR);
#endif
}

void close_socket(Socket s) {
  if (s != kInvalidSocket) close_native(native(s));
}

}  // namespace net
