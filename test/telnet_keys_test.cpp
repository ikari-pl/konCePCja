// Tests for the terminal-to-CPC key mapping (src/telnet_keys_testable.h).

#include <gtest/gtest.h>

#include <string_view>

#include "telnet_keys_testable.h"

namespace {

using telnet_keys::to_autotype;

TEST(TelnetKeys, CursorKeysAreNamed) {
  EXPECT_EQ("~UP~", to_autotype("\x1b[A"));
  EXPECT_EQ("~DOWN~", to_autotype("\x1b[B"));
  EXPECT_EQ("~RIGHT~", to_autotype("\x1b[C"));
  EXPECT_EQ("~LEFT~", to_autotype("\x1b[D"));
}

TEST(TelnetKeys, ControlKeysAreNamed) {
  EXPECT_EQ("~ESC~", to_autotype("\x1b"));
  EXPECT_EQ("~ESC~", to_autotype("\x03"));
  EXPECT_EQ("~DEL~", to_autotype("\x7f"));
  EXPECT_EQ("~DEL~", to_autotype("\x08"));
  EXPECT_EQ("~TAB~", to_autotype("\t"));
}

TEST(TelnetKeys, EveryLineEndIsOneReturn) {
  EXPECT_EQ("\n", to_autotype("\r"));
  EXPECT_EQ("\n", to_autotype("\n"));
  EXPECT_EQ("\n", to_autotype("\r\n"));
  EXPECT_EQ("\n", to_autotype(std::string_view("\r\0", 2)));
  EXPECT_EQ("\n\n", to_autotype("\r\r"));
}

TEST(TelnetKeys, PrintableTextPassesAndTheRestIsDropped) {
  EXPECT_EQ("PRINT \"a\"\n", to_autotype("PRINT \"a\"\r\n"));
  EXPECT_EQ("ab", to_autotype("a\x01\xff"
                              "b"));
  EXPECT_EQ("", to_autotype(""));
}

}  // namespace
