// Tests for the check that keeps a web browser off the line-based ports
// (src/http_guard.h).

#include "http_guard.h"

#include <gtest/gtest.h>

#include <string>
#include <string_view>

namespace {

using namespace std::string_view_literals;

TEST(HttpGuard, ARequestLineIsRecognised) {
  EXPECT_TRUE(http_guard::is_request_line("GET / HTTP/1.1"));
  EXPECT_TRUE(http_guard::is_request_line("POST / HTTP/1.1\r"));
  EXPECT_TRUE(http_guard::is_request_line("POST /;ping;%20 HTTP/1.1"));
  EXPECT_TRUE(http_guard::is_request_line("OPTIONS * HTTP/1.1"));
  EXPECT_TRUE(http_guard::is_request_line("PRI * HTTP/2.0"));
  EXPECT_TRUE(http_guard::is_request_line("ping / HTTP/1.1"));
  // The start of a line too long to have arrived whole.
  EXPECT_TRUE(http_guard::is_request_line("POST /" + std::string(9000, 'a')));
}

TEST(HttpGuard, CommandsAndBasicAreNot) {
  for (std::string_view const line :
       {""sv, "ping"sv, "GET"sv, "GET "sv, "load /tmp/game.dsk"sv,
        "snapshot save /tmp/a b.sna"sv, "m4 http start"sv,
        "autotype print \"GET / HTTP/1.1\"~RETURN~"sv, "DELETE 10-20"sv,
        "10 PRINT \"HELLO\""sv, "run\"disc"sv, "mem read 0 16"sv}) {
    EXPECT_FALSE(http_guard::is_request_line(line)) << line;
    EXPECT_FALSE(http_guard::is_foreign_to_ipc(line)) << line;
  }
}

TEST(HttpGuard, BrowserHeadersAndBinaryDataAreForeignToIpc) {
  EXPECT_TRUE(http_guard::is_foreign_to_ipc("Host: 127.0.0.1:6543"));
  EXPECT_TRUE(http_guard::is_foreign_to_ipc("host:localhost"));
  EXPECT_TRUE(http_guard::is_foreign_to_ipc("ORIGIN: null"));
  EXPECT_TRUE(http_guard::is_foreign_to_ipc("\x16\x03\x01\x00\xa5\x01"sv));
  EXPECT_FALSE(http_guard::is_foreign_to_ipc("hostname"));
}

TEST(HttpGuard, ABinaryHandshakeIsToldFromATelnetClient) {
  EXPECT_TRUE(http_guard::is_binary_handshake("\x16\x03\x01\x02\x0a\x01\0"sv));
  EXPECT_TRUE(http_guard::is_binary_handshake("\0\x01\0\x08!\x12\xa4\x42"sv));
  EXPECT_TRUE(http_guard::is_binary_handshake("\r\0a\0"sv));
  // Return in character mode, "WILL BINARY, DO BINARY", plain text.
  EXPECT_FALSE(http_guard::is_binary_handshake("\r\0"sv));
  EXPECT_FALSE(http_guard::is_binary_handshake("\xff\xfb\0\xff\xfd\0"sv));
  EXPECT_FALSE(http_guard::is_binary_handshake("cat\r\n"sv));
  EXPECT_FALSE(http_guard::is_binary_handshake(""sv));
}

}  // namespace
