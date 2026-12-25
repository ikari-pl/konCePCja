// Tests for the loopback socket shim (src/net_socket.h).

#include "net_socket.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <thread>

#ifndef _WIN32
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

#ifndef _WIN32
// A connection the client resets before the server accepts it. On macOS the
// accepted socket then refuses setsockopt(SO_NOSIGPIPE) with EINVAL, so the
// reply the server sent on it raised SIGPIPE and killed the core: the text
// IPC, whose backlog of 1 makes the kernel reset connections under a second
// client, lost the emulator that way (beads-um90).
TEST(NetSocket, AConnectionResetBeforeItIsAcceptedRaisesNoSigpipe) {
  ASSERT_TRUE(net::startup());
  net::Socket listener = net::kInvalidSocket;
  int port = 0;
  for (int p = 47613; p < 47713 && listener == net::kInvalidSocket; ++p) {
    listener = net::listen_loopback(p, 4);
    port = p;
  }
  ASSERT_NE(listener, net::kInvalidSocket) << "no free port to listen on";

  int const client = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  ASSERT_GE(client, 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = htons(static_cast<std::uint16_t>(port));
  ASSERT_EQ(
      0, ::connect(client, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)));
  std::uint8_t const request[] = {'p', 'i', 'n', 'g', '\n'};
  ASSERT_EQ(static_cast<ssize_t>(sizeof(request)),
            ::send(client, request, sizeof(request), 0));
  // Close with a reset (linger 0), before the server has accepted.
  linger const abort{1, 0};
  ASSERT_EQ(0,
            ::setsockopt(client, SOL_SOCKET, SO_LINGER, &abort, sizeof(abort)));
  ::close(client);
  std::this_thread::sleep_for(std::chrono::milliseconds(50));

  ASSERT_TRUE(net::wait_readable(listener, 1000));
  net::Socket const accepted = net::accept_client(listener);
  if (accepted != net::kInvalidSocket) {
    // The reply to a peer that is gone fails; it does not end the process.
    std::uint8_t const reply[] = {'O', 'K', '\n'};
    net::IoResult r{};
    for (int i = 0; i < 3; ++i) r = net::send_some(accepted, reply, 3);
    EXPECT_EQ(net::IoStatus::kError, r.status);
    net::close_socket(accepted);
  }
  net::close_socket(listener);
  net::cleanup();
}
#endif

// inet_pton() leaves 0.0.0.0, every interface, for what it cannot read.
TEST(NetSocketTest, ListensOnNothingButAnAddress) {
  ASSERT_TRUE(net::startup());
  for (const char* address : {"", "localhost", "127.0.0.", "example.com"}) {
    EXPECT_FALSE(net::is_ipv4(address)) << address;
    net::ListenResult const r = net::listen_ipv4(address, 0, 1);
    EXPECT_EQ(net::ListenStatus::kBadAddress, r.status) << address;
    EXPECT_EQ(net::kInvalidSocket, r.socket) << address;
  }
  net::ListenResult const r = net::listen_ipv4("127.0.0.1", 0, 1);
  EXPECT_EQ(net::ListenStatus::kOk, r.status);
  EXPECT_GT(r.port, 0);
  EXPECT_EQ(net::ListenStatus::kFailed,
            net::listen_ipv4("127.0.0.1", r.port, 1).status);
  net::close_socket(r.socket);
  net::cleanup();
}

}  // namespace
