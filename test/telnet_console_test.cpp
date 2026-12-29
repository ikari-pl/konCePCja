// Tests for the telnet console's connection (src/telnet_console.h), each on a
// console of its own rather than the process-wide g_telnet.

#include "telnet_console.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <thread>

#include "autotype.h"
#include "net_socket.h"

#ifndef _WIN32
#include <sys/socket.h>
#endif

namespace {

constexpr std::string_view kBanner = "konCePCja CPC Telnet Console\r\n---\r\n";

void sleep_ms(int ms) {
  std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

class TelnetConsoleTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(net::startup());
    g_autotype_queue.clear();
    console_.start(47813);
    for (int i = 0; i < 500 && console_.port() == 0; ++i) sleep_ms(10);
    ASSERT_NE(0, console_.port());
  }
  void TearDown() override {
    console_.stop();
    g_autotype_queue.clear();
    net::cleanup();
  }

  net::Socket connect() const {
    return net::connect_loopback(console_.port(), 2000);
  }

  static void send(net::Socket s, std::string_view text) {
    net::IoResult const r = net::send_some(
        s, reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
    ASSERT_EQ(net::IoStatus::kOk, r.status);
    ASSERT_EQ(text.size(), r.bytes);
  }

  // Reads until `size` bytes have arrived, the console closes the connection
  // or 5 s pass.
  static std::string read(net::Socket s, std::size_t size,
                          bool* closed = nullptr) {
    std::string out;
    auto const deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (out.size() < size && std::chrono::steady_clock::now() < deadline) {
      if (!net::wait_readable(s, 50)) continue;
      std::uint8_t buf[1024];
      net::IoResult const r = net::recv_some(s, buf, sizeof(buf));
      if (r.status == net::IoStatus::kOk) {
        out.append(reinterpret_cast<const char*>(buf), r.bytes);
      } else if (r.status != net::IoStatus::kWouldBlock) {
        if (closed) *closed = true;
        break;
      }
    }
    return out;
  }

  // Waits until the console has typed something, or 5 s pass.
  bool typed() {
    for (int i = 0; i < 500; ++i) {
      console_.drain_input();
      if (g_autotype_queue.remaining() > 0) return true;
      sleep_ms(10);
    }
    return false;
  }

  TelnetConsole console_;
};

TEST_F(TelnetConsoleTest, ShowsWhatTheCpcPrintsAndTypesWhatItReceives) {
  net::Socket const s = connect();
  ASSERT_NE(net::kInvalidSocket, s);
  EXPECT_EQ(kBanner, read(s, kBanner.size()));
  EXPECT_TRUE(console_.has_client());
  for (char const c : std::string_view("Ready\r\x01!")) {
    console_.on_txt_output(static_cast<std::uint8_t>(c));
  }
  EXPECT_EQ("Ready\r\n!", read(s, 8));
  send(s, "hi\n");
  EXPECT_TRUE(typed());
  EXPECT_EQ(3U, g_autotype_queue.remaining());
  net::close_socket(s);
}

TEST_F(TelnetConsoleTest, ANewClientReplacesTheOldOne) {
  net::Socket const first = connect();
  ASSERT_NE(net::kInvalidSocket, first);
  ASSERT_EQ(kBanner, read(first, kBanner.size()));
  net::Socket const second = connect();
  ASSERT_NE(net::kInvalidSocket, second);
  EXPECT_EQ(kBanner, read(second, kBanner.size()));
  bool closed = false;
  EXPECT_EQ("", read(first, 1, &closed));
  EXPECT_TRUE(closed);
  net::close_socket(first);
  net::close_socket(second);
}

// A web page can open a connection here too. Its request is refused, and the
// person at the terminal must not lose the session to it.
TEST_F(TelnetConsoleTest, ARefusedWebRequestLeavesTheClientConnected) {
  net::Socket const user = connect();
  ASSERT_NE(net::kInvalidSocket, user);
  ASSERT_EQ(kBanner, read(user, kBanner.size()));
  net::Socket const page = connect();
  ASSERT_NE(net::kInvalidSocket, page);
  send(page, "GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
  bool closed = false;
  EXPECT_EQ("", read(page, 1, &closed));
  EXPECT_TRUE(closed);
  console_.on_txt_output('A');
  EXPECT_EQ("A", read(user, 1));
  send(user, "x");
  EXPECT_TRUE(typed());
  net::close_socket(page);
  net::close_socket(user);
}

// What the new client typed first is not lost in the change.
TEST_F(TelnetConsoleTest, ANewClientsFirstKeysAreTyped) {
  net::Socket const first = connect();
  ASSERT_NE(net::kInvalidSocket, first);
  ASSERT_EQ(kBanner, read(first, kBanner.size()));
  net::Socket const second = connect();
  ASSERT_NE(net::kInvalidSocket, second);
  send(second, "cat\r");
  EXPECT_EQ(kBanner, read(second, kBanner.size()));
  EXPECT_TRUE(typed());
  EXPECT_EQ(4U, g_autotype_queue.remaining());
  net::close_socket(first);
  net::close_socket(second);
}

TEST_F(TelnetConsoleTest, AnHttpRequestIsClosedAndNotTyped) {
  net::Socket const s = connect();
  ASSERT_NE(net::kInvalidSocket, s);
  send(s,
       "POST / HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: text/plain\r\n"
       "Content-Length: 7\r\n\r\ncls\ncat");
  bool closed = false;
  (void)read(s, 1000, &closed);
  EXPECT_TRUE(closed);
  console_.drain_input();
  EXPECT_EQ(0U, g_autotype_queue.remaining());
  net::close_socket(s);
}

// A page's https request opens with a TLS handshake, which carries the host
// name the page chose.
TEST_F(TelnetConsoleTest, ATlsHandshakeIsClosedAndNotTyped) {
  net::Socket const s = connect();
  ASSERT_NE(net::kInvalidSocket, s);
  send(s, std::string_view("\x16\x03\x01\x00\x10\x01\x00\x00\x0c\x03\x03"
                           "name.test",
                           20));
  bool closed = false;
  (void)read(s, 1000, &closed);
  EXPECT_TRUE(closed);
  console_.drain_input();
  EXPECT_EQ(0U, g_autotype_queue.remaining());
  net::close_socket(s);
}

// A telnet client that sends each key by itself ends a line with CR NUL.
TEST_F(TelnetConsoleTest, ReturnFromATelnetClientIsTyped) {
  net::Socket const s = connect();
  ASSERT_NE(net::kInvalidSocket, s);
  send(s, std::string_view("\r\0", 2));
  EXPECT_TRUE(typed());
  EXPECT_EQ(1U, g_autotype_queue.remaining());
  net::close_socket(s);
}

#ifndef _WIN32
// A peer that resets its connection makes the console's next write fail. The
// process must outlive that: a plain write() raised SIGPIPE.
TEST_F(TelnetConsoleTest, AClientThatResetsItsConnectionIsOnlyDropped) {
  for (int i = 0; i < 100; ++i) {
    net::Socket const s = connect();
    if (s == net::kInvalidSocket) continue;
    // Half of them are reset while text is being written to them.
    if (i % 2 != 0) {
      (void)read(s, kBanner.size());
      for (int n = 0; n < 200; ++n) console_.on_txt_output('x');
    }
    linger const abort{1, 0};
    ASSERT_EQ(0, ::setsockopt(static_cast<int>(s), SOL_SOCKET, SO_LINGER,
                              &abort, sizeof(abort)));
    net::close_socket(s);
  }
  net::Socket const s = connect();
  ASSERT_NE(net::kInvalidSocket, s);
  EXPECT_EQ(kBanner, read(s, kBanner.size()));
  net::close_socket(s);
}
#endif

}  // namespace
