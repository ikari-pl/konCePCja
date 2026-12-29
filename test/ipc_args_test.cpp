// Tests for how the text IPC splits a line (src/ipc_args_testable.h).

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "ipc_args_testable.h"

namespace {

using ipc_args::command_end;
using ipc_args::parse_hex_bytes;
using ipc_args::parse_sector_id;
using ipc_args::split_words;
using Words = std::vector<std::string>;
using Bytes = std::vector<int>;

TEST(IpcArgs, BlanksSeparateWords) {
  EXPECT_EQ((Words{"bp", "add", "0x4000"}), split_words("bp  add\t0x4000 "));
  EXPECT_EQ(Words{}, split_words("  "));
}

TEST(IpcArgs, AQuotedPathIsOneWord) {
  EXPECT_EQ((Words{"load", "My Games/a b.dsk"}),
            split_words("load \"My Games/a b.dsk\""));
  EXPECT_EQ((Words{"load", ""}), split_words("load \"\""));
}

TEST(IpcArgs, OtherQuotesAreCharacters) {
  EXPECT_EQ((Words{"autotype", "run\"game"}),
            split_words("autotype run\"game"));
  EXPECT_EQ((Words{"asm", "ld", "a,\"x"}), split_words("asm ld a,\"x"));
  EXPECT_EQ((Words{"\"open", "word"}), split_words("\"open word"));
}

TEST(IpcArgs, ASemicolonEndsACommandUnlessQuoted) {
  std::string const plain = "pause;run";
  EXPECT_EQ(5U, command_end(plain, 0, false));
  EXPECT_EQ(plain.size(), command_end(plain, 6, false));
  std::string const quoted = "load \"a;b.dsk\";run";
  EXPECT_EQ(quoted.find(";run"), command_end(quoted, 0, false));
  // `autotype` types its line: the quote there is text.
  std::string const typed = "autotype \"a;run";
  EXPECT_EQ(typed.find(';'), command_end(typed, 0, true));
}

TEST(IpcArgs, HexBytesAreTwoDigitsEach) {
  EXPECT_EQ((Bytes{0xC3, 0x00, 0x40}), parse_hex_bytes({"C30040"}, 0));
  EXPECT_EQ((Bytes{0xC3, 0x00, 0x40}), parse_hex_bytes({"x", "C3", "0040"}, 1));
  for (char const* word : {"0xC3", "$C3", "&c3", "#C3"}) {
    EXPECT_EQ(Bytes{0xC3}, parse_hex_bytes({word}, 0)) << word;
  }
}

TEST(IpcArgs, AMistypedHexByteIsRefused) {
  for (char const* word : {"C", "C30", "4G", "0x", "ZZ", "??", ""}) {
    EXPECT_FALSE(parse_hex_bytes({word}, 0).has_value()) << word;
  }
}

TEST(IpcArgs, ASectorIdIsOneOrTwoHexDigits) {
  for (char const* word : {"1", "01", "0x1", "0X01", "$1", "&1", "#1"}) {
    EXPECT_EQ(1, parse_sector_id(word).value_or(0)) << word;
  }
  EXPECT_EQ(0xC1, parse_sector_id("0xC1").value_or(0));
  for (char const* word : {"", "0x", "&", "G", "0xG", "0C1", "C1C2", "$$1"}) {
    EXPECT_FALSE(parse_sector_id(word).has_value()) << word;
  }
}

TEST(IpcArgs, AWildcardIsAnyByte) {
  EXPECT_EQ((Bytes{0xCD, -1, 0xBB}), parse_hex_bytes({"CD??", "BB"}, 0, true));
  EXPECT_FALSE(parse_hex_bytes({"C?"}, 0, true).has_value());
}

// `bp add`, `wp add` and `iobp add`, in the core and in `remote dbg`.
TEST(IpcArgs, TheClausesOfAnAddComeInEitherOrder) {
  auto const split = [](const std::string& line, bool has_pass) {
    return ipc_args::split_add_clauses(ipc_args::split_words(line), 0,
                                       has_pass);
  };
  for (char const* line : {"rw If a = 1 PASS 3 4", "rw pass 3 4 if a = 1"}) {
    ipc_args::AddClauses const c = split(line, true);
    EXPECT_TRUE(c.has_if);
    EXPECT_EQ("a = 1", c.condition) << line;
    EXPECT_EQ("3", c.pass.value_or("")) << line;
    EXPECT_EQ((std::vector<std::string>{"rw", "4"}), c.words) << line;
  }
  EXPECT_TRUE(split("if", true).has_if);
  EXPECT_FALSE(split("rw pass", true).pass.has_value());
  // Without a pass clause the expression is the rest of the line.
  ipc_args::AddClauses const io = split("in pass 1 if a pass 2 if b", false);
  EXPECT_EQ("a pass 2 if b", io.condition);
  EXPECT_FALSE(io.pass.has_value());
  EXPECT_EQ((std::vector<std::string>{"in", "pass", "1"}), io.words);
}

}  // namespace
