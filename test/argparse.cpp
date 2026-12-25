#include "argparse.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "keyboard.h"
#include "koncepcja.h"

TEST(ArgParseTest, parseArgsNoArg) {
  const char* argv[] = {"./koncepcja"};
  CapriceArgs args;
  std::vector<std::string> slot_list;

  parseArguments(1, const_cast<char**>(argv), slot_list, args);

  ASSERT_EQ(0, slot_list.size());
}

TEST(ArgParseTest, parseArgsOneArg) {
  const char* argv[] = {"./koncepcja", "./foo.dsk"};
  CapriceArgs args;
  std::vector<std::string> slot_list;

  parseArguments(2, const_cast<char**>(argv), slot_list, args);

  ASSERT_EQ(1, slot_list.size());
  ASSERT_EQ("./foo.dsk", slot_list.at(0));
}

TEST(ArgParseTest, parseArgsSeveralArgs) {
  const char* argv[] = {"./koncepcja", "./foo.dsk", "bar.zip", "0", "__"};
  CapriceArgs args;
  std::vector<std::string> slot_list;

  parseArguments(5, const_cast<char**>(argv), slot_list, args);

  ASSERT_EQ(4, slot_list.size());
  for (int i = 1; i < 5; i++) ASSERT_EQ(argv[i], slot_list.at(i - 1));
}

TEST(argParseTest, cfgFileArgsSwitch) {
  const char* argv[] = {"./koncepcja",
                        "--cfg_file=/home/koncepcja/koncepcja.cfg"};
  CapriceArgs args;
  std::vector<std::string> slot_list;

  parseArguments(2, const_cast<char**>(argv), slot_list, args);
  ASSERT_EQ("/home/koncepcja/koncepcja.cfg", args.cfgFilePath);
}

TEST(argParseTest, cfgOverrideValid) {
  const char* argv[] = {"./koncepcja", "--override=system.model=3",
                        "--override=control.kbd_layout=keymap_us.map",
                        "--override=no.value="};
  CapriceArgs args;
  std::vector<std::string> slot_list;

  parseArguments(4, const_cast<char**>(argv), slot_list, args);
  ASSERT_EQ("3", args.cfgOverrides["system"]["model"]);
  ASSERT_EQ("keymap_us.map", args.cfgOverrides["control"]["kbd_layout"]);
  ASSERT_EQ("", args.cfgOverrides["no"]["value"]);
}

TEST(argParseTest, cfgOverrideInvalid) {
  const char* argv[] = {"./koncepcja",
                        "--override=no.value",
                        "--override=nosection=3",
                        "--override=emptyitem.=3",
                        "--override=.emptysection=3",
                        "--override==nokey"};
  CapriceArgs args;
  std::vector<std::string> slot_list;

  parseArguments(6, const_cast<char**>(argv), slot_list, args);
  ASSERT_TRUE(args.cfgOverrides.empty());
}

// -a KONCPC_EXIT makes a launch scripted (the updater stays off); the
// keyword anywhere in the autocmd counts, other keywords do not.
TEST(argParseTest, autocmdExitsFindsKoncpcExit) {
  EXPECT_FALSE(koncpc_autocmd_exits(""));
  EXPECT_FALSE(koncpc_autocmd_exits(replaceKoncpcKeys("run\"game\n")));
  EXPECT_FALSE(koncpc_autocmd_exits(replaceKoncpcKeys("KONCPC_WAITBREAK")));
  EXPECT_FALSE(koncpc_autocmd_exits("KONCPC_EXIT"));  // not expanded
  EXPECT_TRUE(koncpc_autocmd_exits(replaceKoncpcKeys("KONCPC_EXIT")));
  EXPECT_TRUE(koncpc_autocmd_exits(
      replaceKoncpcKeys("print 1\nKONCPC_WAITBREAK\nKONCPC_EXIT\n")));
}

TEST(argParseTest, replaceKoncpcKeysNoKeyword) {
  std::string command = "print \"Hello, world !\"";

  ASSERT_EQ(command, replaceKoncpcKeys(command));
}

TEST(argParseTest, replaceKoncpcKeysKeywords) {
  // expected
  //   Which is: "print \"Hello, world !\"\f\b\f\0"
  // replaceKoncpcKeys(command)
  //   Which is: "print \"Hello, world !\"\f\t\f\0"
  std::string command = "print \"Hello, world !\"KONCPC_SCRNSHOTKONCPC_EXIT";
  std::string expected = "print \"Hello, world !\"\f\x9\f";
  expected += '\0';

  ASSERT_EQ(expected, replaceKoncpcKeys(command));
}

TEST(argParseTest, replaceKoncpcKeysRepeatedKeywords) {
  std::string command =
      "print \"Hello\"KONCPC_SCRNSHOT ; print \",\" ; KONCPC_SCRNSHOT ; print "
      "\"world !\" ; KONCPC_SCRNSHOT";
  std::string expected =
      "print \"Hello\"\f\x9 ; print \",\" ; \f\x9 ; print \"world !\" ; \f\x9";

  ASSERT_EQ(expected, replaceKoncpcKeys(command));
}

// ---------------------------------------------------------------------------
// AGENTS.md drift guard (beads-5bcr). AGENTS.md (CLAUDE.md is a link to it) is
// the contract agents read first, and its copy of the option list once drifted
// to 9 of 15 flags -- without --headless, while telling agents to use an SDL
// environment-variable workaround instead. These read the file itself.
// ---------------------------------------------------------------------------

namespace {

std::string agents_source_dir() {
#ifdef KONCPC_SOURCE_DIR
  return KONCPC_SOURCE_DIR;
#else
  return ".";
#endif
}

// The whole file with CR LF folded to LF: a Windows checkout
// (core.autocrlf) hands the same doc over with CR LF line ends, and every
// search below is written against LF.
std::string read_source_file(const std::string& relative) {
  std::ifstream f(agents_source_dir() + "/" + relative, std::ios::binary);
  std::ostringstream ss;
  ss << f.rdbuf();
  std::string text = ss.str();
  text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
  return text;
}

std::string read_doc(const std::string& name) {
  std::string const text = read_source_file(name);
  // A checkout without symlink support stores a link as a file holding its
  // target's name: follow it.
  if (!text.empty() && text.size() < 64 && text.find('\n') == std::string::npos)
    return read_doc(text);
  return text;
}

// The lines of the fenced block's "Options:" list, up to its blank line.
std::vector<std::string> options_block(const std::string& doc) {
  std::vector<std::string> lines;
  std::istringstream in(doc);
  std::string line;
  bool inside = false;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (!inside) {
      inside = line == "Options:";
      continue;
    }
    if (line.empty()) break;
    lines.push_back(line);
  }
  return lines;
}

// Every "-X" and "--long" token at the start of each option line.
void option_tokens(const std::vector<std::string>& lines,
                   std::set<char>& shorts, std::set<std::string>& longs) {
  for (const std::string& line : lines) {
    size_t i = line.find_first_not_of(' ');
    if (i == std::string::npos || line[i] != '-') continue;
    std::string const spec = line.substr(i, line.find(' ', i) - i);
    size_t at = 0;
    while (at < spec.size()) {
      if (spec.compare(at, 2, "--") == 0) {
        size_t end = spec.find_first_of("=/", at + 2);
        if (end == std::string::npos) end = spec.size();
        longs.insert(spec.substr(at + 2, end - at - 2));
        at = end;
      } else if (spec[at] == '-' && at + 1 < spec.size()) {
        shorts.insert(spec[at + 1]);
        at += 2;
      } else {
        ++at;
      }
    }
  }
}

}  // namespace

TEST(AgentsDocDrift, OptionListMatchesTheParserExactly) {
  std::set<char> table_shorts;
  std::set<std::string> table_longs;
  for (const CliOption& o : cli_options()) {
    table_shorts.insert(o.short_name);
    table_longs.insert(std::string(o.long_name));
  }
  for (const char* name : {"AGENTS.md", "CLAUDE.md"}) {
    std::string const doc = read_doc(name);
    ASSERT_FALSE(doc.empty()) << "could not read " << name;
    auto const block = options_block(doc);
    ASSERT_FALSE(block.empty()) << name << " has no Options: block";
    std::set<char> shorts;
    std::set<std::string> longs;
    option_tokens(block, shorts, longs);
    EXPECT_EQ(table_shorts, shorts)
        << name << ": short flags differ from src/argparse.cpp";
    EXPECT_EQ(table_longs, longs)
        << name << ": long options differ from src/argparse.cpp";
  }
}

// The [sound] keys in the config example must be ones loadConfiguration()
// reads. The doc once listed the C++ member names (snd_enabled, ...), which a
// user could copy into a config file and have silently do nothing.
TEST(AgentsDocDrift, DocumentedSoundKeysAreKeysTheConfigLoaderReads) {
  std::string const doc = read_doc("AGENTS.md");
  ASSERT_FALSE(doc.empty()) << "could not read AGENTS.md";
  // Find the section by whole line: its header is a line of its own.
  std::istringstream in(doc);
  std::string line;
  bool found = false;
  while (!found && std::getline(in, line)) found = line == "[sound]";
  ASSERT_TRUE(found) << "AGENTS.md has no [sound] example";
  std::set<std::string> documented;
  while (std::getline(in, line) && !line.empty() && line[0] != '[' &&
         line[0] != '`') {
    if (line[0] == ' ' || line[0] == '#') continue;
    size_t const eq = line.find('=');
    if (eq != std::string::npos) documented.insert(line.substr(0, eq));
  }
  ASSERT_FALSE(documented.empty());

  std::string const code = read_source_file("src/kon_cpc_ja.cpp");
  ASSERT_FALSE(code.empty());
  for (const std::string& key : documented) {
    EXPECT_NE(std::string::npos, code.find("(\"sound\", \"" + key + "\""))
        << "[sound] " << key
        << " is documented in AGENTS.md but loadConfiguration never reads it";
  }
}

// --connect <port> (beads-3sp.3): a frontend of the core on that port.
TEST(ArgParseConnect, TakesThePortInEitherSpelling) {
  for (const char* spelling : {"--connect=6547", "-C6547"}) {
    const char* argv[] = {"./koncepcja", spelling};
    CapriceArgs args;
    std::vector<std::string> slot_list;
    parseArguments(2, const_cast<char**>(argv), slot_list, args);
    EXPECT_EQ(args.connectPort, 6547) << spelling;
    EXPECT_TRUE(slot_list.empty()) << spelling;
    EXPECT_EQ(koncpc_connect_conflict(args, slot_list), "") << spelling;
  }
  const char* argv[] = {"./koncepcja", "--connect", "6600", "-c", "x.cfg"};
  CapriceArgs args;
  std::vector<std::string> slot_list;
  parseArguments(5, const_cast<char**>(argv), slot_list, args);
  EXPECT_EQ(args.connectPort, 6600);
  EXPECT_EQ(args.cfgFilePath, "x.cfg");
  EXPECT_EQ(koncpc_connect_conflict(args, slot_list), "");
}

TEST(ArgParseConnect, NotGivenIsAMachineOfItsOwn) {
  const char* argv[] = {"./koncepcja", "-H", "game.dsk"};
  CapriceArgs args;
  std::vector<std::string> slot_list;
  parseArguments(3, const_cast<char**>(argv), slot_list, args);
  EXPECT_EQ(args.connectPort, 0);
  EXPECT_EQ(koncpc_connect_conflict(args, slot_list), "");
}

TEST(ArgParseConnect, APortIsADecimalNumberFromOneTo65535) {
  int port = 7;
  for (const char* bad :
       {"", "0", "65536", "x", "65 47", "-1", "+5", " 5", "5x", "0x10"}) {
    EXPECT_FALSE(koncpc_parse_port(bad, port)) << "'" << bad << "'";
  }
  EXPECT_EQ(port, 7) << "a refused port leaves the value";
  ASSERT_TRUE(koncpc_parse_port("1", port));
  EXPECT_EQ(port, 1);
  ASSERT_TRUE(koncpc_parse_port("65535", port));
  EXPECT_EQ(port, 65535);
}

TEST(ArgParseTest, ExitAfterTakesACountAndAKnownUnitOnly) {
  ExitAfter limit{false, 7};
  for (const char* bad : {"", "abc", "s", "ms", "f", "5m", "5 s", "-1f", "+5",
                          "0x10", "5ss", "4294967296f", "4294968s"}) {
    EXPECT_FALSE(koncpc_parse_exit_after(bad, limit)) << "'" << bad << "'";
  }
  EXPECT_FALSE(limit.frames) << "a refused length leaves the value";
  EXPECT_EQ(limit.count, 7u);

  ASSERT_TRUE(koncpc_parse_exit_after("100f", limit));
  EXPECT_TRUE(limit.frames);
  EXPECT_EQ(limit.count, 100u);
  ASSERT_TRUE(koncpc_parse_exit_after("5s", limit));
  EXPECT_FALSE(limit.frames);
  EXPECT_EQ(limit.count, 5000u);
  ASSERT_TRUE(koncpc_parse_exit_after("12", limit));
  EXPECT_TRUE(limit.frames);
  ASSERT_TRUE(koncpc_parse_exit_after("3000ms", limit));
  EXPECT_FALSE(limit.frames);
  EXPECT_EQ(limit.count, 3000u);
}

// A frontend builds no machine: everything that acts on one is refused, by
// name, rather than dropped.
TEST(ArgParseConnect, WhatActsOnAMachineIsRefused) {
  struct Case {
    std::vector<const char*> argv;
    const char* names;
  };
  std::vector<Case> const cases = {
      {{"--connect=6547", "-H"}, "-H"},
      {{"--connect=6547", "game.dsk"}, "game.dsk"},
      {{"--connect=6547", "-a", "run\"x"}, "-a/--autocmd"},
      {{"--connect=6547", "-i", "x.bin"}, "-i/--inject"},
      {{"--connect=6547", "-s", "x.sym"}, "-s/--sym_file"},
      {{"--connect=6547", "-B"}, "-B/--exit-on-break"},
      {{"--connect=6547", "-E", "100f"}, "-E/--exit-after"},
  };
  for (const Case& c : cases) {
    std::vector<const char*> argv = {"./koncepcja"};
    argv.insert(argv.end(), c.argv.begin(), c.argv.end());
    CapriceArgs args;
    std::vector<std::string> slot_list;
    parseArguments(static_cast<int>(argv.size()),
                   const_cast<char**>(argv.data()), slot_list, args);
    std::string const why = koncpc_connect_conflict(args, slot_list);
    EXPECT_NE(why.find(c.names), std::string::npos)
        << c.names << ": '" << why << "'";
  }
}

// Overrides are the frontend's own config: allowed.
TEST(ArgParseConnect, ConfigOverridesAreTheFrontendsOwn) {
  const char* argv[] = {"./koncepcja", "--connect=6547", "-O",
                        "video.scr_scale=3"};
  CapriceArgs args;
  std::vector<std::string> slot_list;
  parseArguments(4, const_cast<char**>(argv), slot_list, args);
  EXPECT_EQ(koncpc_connect_conflict(args, slot_list), "");
}

// --connect made the bare prefix `--c` ambiguous (it meant --cfg_file).
// Pinned: `--c` is refused, the longer prefixes still resolve.
TEST(ArgParseConnect, TheBarePrefixDashDashCIsAmbiguous) {
  EXPECT_EQ(cli_find_long("c"), nullptr);
  const CliOption* cf = cli_find_long("cf");
  ASSERT_NE(cf, nullptr);
  EXPECT_EQ(cf->short_name, 'c');
  const CliOption* co = cli_find_long("co");
  ASSERT_NE(co, nullptr);
  EXPECT_EQ(co->short_name, 'C');
  ASSERT_NE(cli_find_long("cfg_file"), nullptr);
  ASSERT_NE(cli_find_long("connect"), nullptr);
}

// A relative path on the command line names a file in the launch directory,
// even after the working directory moves (getConfigurationFilename() moves
// it to Contents/MacOS for a macOS bundle's config).
TEST(LaunchPaths, RelativeSlotPathSurvivesACwdChange) {
  namespace fs = std::filesystem;
  const fs::path root = fs::temp_directory_path() / "koncpc_launch_paths";
  fs::remove_all(root);
  const fs::path launch = root / "launch";
  const fs::path elsewhere = root / "elsewhere";
  fs::create_directories(launch / "games");
  fs::create_directories(elsewhere);
  std::ofstream(launch / "games" / "game.dsk") << "x";

  std::vector<std::string> slots = {"games/game.dsk"};
  CapriceArgs args;
  args.binFile = "loader.bin";
  args.symFilePath = "game.sym";
  args.cfgFilePath = "my.cfg";
  koncpc_absolutize_launch_paths(slots, args, launch);

  const fs::path before = fs::current_path();
  fs::current_path(elsewhere);
  const bool found = fs::exists(slots[0]);
  fs::current_path(before);
  fs::remove_all(root);

  EXPECT_TRUE(found) << slots[0];
  EXPECT_EQ(fs::path(slots[0]), launch / "games" / "game.dsk");
  EXPECT_EQ(fs::path(args.binFile), launch / "loader.bin");
  EXPECT_EQ(fs::path(args.symFilePath), launch / "game.sym");
  EXPECT_EQ(fs::path(args.cfgFilePath), launch / "my.cfg");
}

TEST(LaunchPaths, EmptyAbsoluteAndQuotedPaths) {
  namespace fs = std::filesystem;
  const fs::path base = fs::temp_directory_path() / "base";
  const std::string absolute = (fs::temp_directory_path() / "a.dsk").string();
  EXPECT_EQ("", koncpc_launch_path("", base));
  EXPECT_EQ(absolute, koncpc_launch_path(absolute, base));
  EXPECT_EQ("\"" + (base / "my game.dsk").string() + "\"",
            koncpc_launch_path("\"my game.dsk\"", base));
  EXPECT_EQ("\"" + absolute + "\"",
            koncpc_launch_path("\"" + absolute + "\"", base));
  EXPECT_EQ("\"\"", koncpc_launch_path("\"\"", base));
  EXPECT_EQ((base / "../x.cdt").string(), koncpc_launch_path("../x.cdt", base));

  std::vector<std::string> slots;
  CapriceArgs args;  // no -i, no -s: they stay empty
  koncpc_absolutize_launch_paths(slots, args, base);
  EXPECT_TRUE(args.binFile.empty());
  EXPECT_TRUE(args.symFilePath.empty());
}

TEST(LaunchPaths, PathOverridesAreMadeAbsolute) {
  namespace fs = std::filesystem;
  const fs::path base = fs::temp_directory_path() / "base";
  std::vector<std::string> slots;
  CapriceArgs args;
  args.cfgOverrides["file"]["snap_path"] = "snaps";
  args.cfgOverrides["file"]["sdump_dir"] = "~/shots";
  args.cfgOverrides["peripheral"]["ide_master"] = "hd.img";
  args.cfgOverrides["peripheral"]["serial_input_file"] = "";
  args.cfgOverrides["system"]["model"] = "2";
  args.cfgOverrides["rom"]["slot07"] = "amsdos.rom";  // a name in rom_path
  koncpc_absolutize_launch_paths(slots, args, base);
  EXPECT_EQ(fs::path(args.cfgOverrides["file"]["snap_path"]), base / "snaps");
  EXPECT_EQ("~/shots", args.cfgOverrides["file"]["sdump_dir"]);
  EXPECT_EQ(fs::path(args.cfgOverrides["peripheral"]["ide_master"]),
            base / "hd.img");
  EXPECT_EQ("", args.cfgOverrides["peripheral"]["serial_input_file"]);
  EXPECT_EQ("2", args.cfgOverrides["system"]["model"]);
  EXPECT_EQ("amsdos.rom", args.cfgOverrides["rom"]["slot07"]);
}
