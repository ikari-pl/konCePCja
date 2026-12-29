// Tests for the terminal-to-CPC key mapping (src/telnet_keys_testable.h).

#include <gtest/gtest.h>

#include <string>
#include <string_view>

#include "telnet_keys_testable.h"

namespace {

using telnet_keys::to_autotype;

TEST(TelnetKeys, NegotiationCannotTypeKeysAtAnyReadBoundary) {
  // WILL/DO SUPPRESS-GO-AHEAD and NAWS (80x24), with real input on
  // either side. Without filtering, the CPC sees two ESCs and a P.
  constexpr char bytes[] =
      "A\xff\xfb\x03\xff\xfd\x03\xff\xfa\x1f\x00P\x00\x18\xff\xf0"
      "Z";
  const std::string_view wire(bytes, sizeof(bytes) - 1);
  for (size_t split = 0; split <= wire.size(); ++split) {
    telnet_keys::InputFilter input;
    std::string keys = input.filter(wire.substr(0, split));
    keys += input.filter(wire.substr(split));
    EXPECT_EQ("AZ", to_autotype(keys)) << split;
  }
}

TEST(TelnetKeys, SubnegotiationAndOptionsCanSpanManyReads) {
  telnet_keys::InputFilter input;
  for (const char c : std::string_view("\xff\xfc\x08\xff\xfe\x03\xff\xf1\xff"
                                       "\xfa\x18\xff\xff\xf0LINUX\xff\xf0")) {
    EXPECT_TRUE(input.filter(std::string_view(&c, 1)).empty());
  }
  EXPECT_EQ("~ESC~", to_autotype(input.filter("\x03")));
  EXPECT_EQ("PRINT 1\n", to_autotype(input.filter("PRINT 1\r\n")));
}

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
