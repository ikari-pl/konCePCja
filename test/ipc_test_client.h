// ipc_test_client.h: a client of the text IPC server under test.
#pragma once

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <thread>

#include "koncepcja_ipc_server.h"
#include "net_socket.h"

// The port the server has bound, or 0 if it has not within 10 s. port() is 0
// until the listener thread is up, so this waits for that signal rather than
// trusting a fixed delay: a slow Windows runner has taken more than 200 ms to
// bind (beads-00tl).
inline int ipc_listening_port(const KoncepcjaIpcServer& server) {
  for (int i = 0; i < 400; i++) {
    if (int const port = server.port(); port > 0) return port;
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
  return 0;
}

// One connection, for tests that send in pieces or keep it open.
class IpcTestClient {
 public:
  explicit IpcTestClient(int port) : s_(net::connect_loopback(port, 2000)) {}
  ~IpcTestClient() { net::close_socket(s_); }
  IpcTestClient(const IpcTestClient&) = delete;
  IpcTestClient& operator=(const IpcTestClient&) = delete;

  bool connected() const { return s_ != net::kInvalidSocket; }

  bool send(const std::string& text) {
    auto const* p = reinterpret_cast<const std::uint8_t*>(text.data());
    std::size_t left = text.size();
    auto const deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (left > 0 && std::chrono::steady_clock::now() < deadline) {
      net::IoResult const r = net::send_some(s_, p, left);
      if (r.status == net::IoStatus::kOk) {
        p += r.bytes;
        left -= r.bytes;
      } else if (r.status == net::IoStatus::kWouldBlock) {
        net::wait_writable(s_, 50);
      } else {
        return false;
      }
    }
    return left == 0;
  }

  void finish_sending() { net::shutdown_send(s_); }

  // Reads until `lines` newlines have arrived, the peer closes, or the
  // deadline passes. `closed` says whether the peer closed.
  std::string read_lines(int lines, int timeout_ms, bool* closed = nullptr) {
    std::string out;
    if (closed) *closed = false;
    auto const deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    while (std::count(out.begin(), out.end(), '\n') < lines &&
           std::chrono::steady_clock::now() < deadline) {
      if (!net::wait_readable(s_, 50)) continue;
      std::uint8_t buf[4096];
      net::IoResult const r = net::recv_some(s_, buf, sizeof(buf));
      if (r.status == net::IoStatus::kOk) {
        out.append(reinterpret_cast<const char*>(buf), r.bytes);
      } else if (r.status != net::IoStatus::kWouldBlock) {
        if (closed) *closed = true;
        break;
      }
    }
    return out;
  }

 private:
  net::Socket s_;
};

// Sends one command on a connection of its own and returns the whole reply:
// after our end of the stream the server closes its side.
inline std::string ipc_send_command(const KoncepcjaIpcServer& server,
                                    const std::string& command) {
  int const port = ipc_listening_port(server);
  EXPECT_GT(port, 0) << "test IPC server never bound a port";
  if (port <= 0) return "";
  // A new socket for every attempt: on macOS a socket whose connect was
  // refused never connects again, so a retry just after a server restart
  // could not succeed.
  for (int attempt = 0; attempt < 100; ++attempt) {
    if (attempt > 0) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    IpcTestClient client(port);
    if (!client.connected()) continue;
    EXPECT_TRUE(client.send(command + "\n"));
    client.finish_sending();
    bool closed = false;
    std::string reply =
        client.read_lines(std::numeric_limits<int>::max(), 120000, &closed);
    EXPECT_TRUE(closed) << "no end to the reply to: " << command;
    return reply;
  }
  ADD_FAILURE() << "cannot connect to the test IPC server";
  return "";
}
