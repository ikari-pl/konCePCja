#include "configuration.h"

#include <gtest/gtest.h>
#include <stdlib.h>

#include "amdrum.h"
#include "amx_mouse.h"
#include "argparse.h"
#include "config_location.h"
#include "drive_sounds.h"
#include "file_size_limit.h"
#include "imgui_state.h"
#include "ipc_mru.h"
#include "keyboard.h"
#include "koncepcja.h"
#include "koncepcja_ipc_server.h"
#include "m4board.h"
#include "m4board_http.h"
#include "serial_interface.h"
#include "silicon_disc.h"
#include "slotshandler.h"
#include "smartwatch.h"
#include "symbiface.h"
#ifdef _WIN32
#include <process.h>
#endif
#ifndef _MSC_VER
#include <unistd.h>
#endif
#include <errno.h>

#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <streambuf>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// TODO(cpitrat): Cleaner way to handle this
extern char chAppPath[_MAX_PATH + 1];
extern std::filesystem::path binPath;
// TODO(cpitrat): Make this a list or vector in t_CPC
extern t_disk_format disk_format[8];

// The process-wide config state the save paths read.
extern t_CPC CPC;
extern bool g_config_loaded;
extern SerialConfig g_cfg_intent_serial;
extern CapriceArgs args;  // the command line; only -c is set here

class ConfigurationTest : public testing::Test {
 public:
  void TearDown() {
    for (auto f : tmpFilenames_) {
      ASSERT_EQ(0, unlink(f.c_str()));
    }
  }

  const std::string getTmpFilename(unsigned int idx) {
    while (tmpFilenames_.size() <= idx) {
      std::string fn;
      createTmpFile(fn);
      tmpFilenames_.push_back(fn);
    }
    return tmpFilenames_[idx];
  }

 protected:
  std::vector<std::string> tmpFilenames_;
  config::Config configuration_;

 private:
  void createTmpFile(std::string& filename) {
#ifdef _MSC_VER
    char tmpFilename[L_tmpnam_s];
    tmpnam_s(tmpFilename, sizeof(tmpFilename));
    FILE* f = fopen(tmpFilename, "w");
    ASSERT_NE(f, nullptr);
    fclose(f);
#else
    // Not the source tree: it need not be writable for who runs the tests.
    std::string tmpFilename =
        (std::filesystem::temp_directory_path() / "koncepcja_tmp_XXXXXX")
            .string();
    int fd = mkstemp(tmpFilename.data());
    ASSERT_GE(fd, 0);
    close(fd);
#endif
    filename = tmpFilename;
  }
};

// "Integrated" tests (on a real file)
TEST_F(ConfigurationTest, parseFileAndSaveBack) {
  std::ofstream configFile(getTmpFilename(0));
  configFile << "# A comment in top\n"
             << "[system] # A comment at the end of the line\n"
             << "model=42\n"
             << "# This is an unused param:\n"
             << "unused=1\n"
             << "# Here is an empty line:\n"
             << "\n"
             << "resources_path=./resources\n"
             << "\n"
             << "[video]\n"
             << "resources_path=./toto\n"
             << "model = 8\n"
             << "[input]\n"
             << "resources_path=./directory with spaces\n"
             << "[sound]\n"
             << "enabled=1";
  configFile.close();

  configuration_.parseFile(getTmpFilename(0));

  ASSERT_EQ(42, configuration_.getIntValue("system", "model", 0));
  ASSERT_EQ(8, configuration_.getIntValue("video", "model", 0));
  ASSERT_EQ(10, configuration_.getIntValue("sound", "model", 10));
  ASSERT_EQ("./resources",
            configuration_.getStringValue("system", "resources_path", "none"));
  ASSERT_EQ("./toto",
            configuration_.getStringValue("video", "resources_path", "none"));
  ASSERT_EQ("./directory with spaces",
            configuration_.getStringValue("input", "resources_path", "none"));
  ASSERT_EQ("./default", configuration_.getStringValue(
                             "sound", "resources_path", "./default"));

  configuration_.saveToFile(getTmpFilename(1));
  config::Config otherConfig;
  otherConfig.parseFile(getTmpFilename(1));

  ASSERT_EQ(42, otherConfig.getIntValue("system", "model", 0));
  ASSERT_EQ(8, otherConfig.getIntValue("video", "model", 0));
  ASSERT_EQ(10, otherConfig.getIntValue("sound", "model", 10));
  ASSERT_EQ("./resources",
            otherConfig.getStringValue("system", "resources_path", "none"));
  ASSERT_EQ("./toto",
            otherConfig.getStringValue("video", "resources_path", "none"));
  ASSERT_EQ("./directory with spaces",
            otherConfig.getStringValue("input", "resources_path", "none"));
  ASSERT_EQ("./default",
            otherConfig.getStringValue("sound", "resources_path", "./default"));
}

TEST_F(ConfigurationTest, parseFileDoesntExist) {
  configuration_.parseFile("/a/non/existing/file");
}

namespace {
std::string readFile(const std::string& path) {
  std::ifstream ifs(path);
  std::stringstream buffer;
  buffer << ifs.rdbuf();
  return buffer.str();
}
}  // namespace

// Saving is an edit of the parsed text, not a regeneration of it. Before this,
// toStream dumped the key/value map and every comment in koncepcja.cfg — a
// self-documenting template — was deleted the first time anything saved.
TEST_F(ConfigurationTest, saveToFileKeepsCommentsAndLayout) {
  std::string const initialConfig =
      "# A comment in top\n"
      "[system] # A comment at the end of the line\n"
      "model=42\n";
  configuration_.parseString(initialConfig);

  configuration_.saveToFile(getTmpFilename(0));

  ASSERT_EQ(initialConfig, readFile(getTmpFilename(0)));
}

// Honest note on coverage: this test does NOT discriminate the key-loss bug.
// The old writer dumped config_, which already held every parsed key, so it
// passed before the fix too — the keys were lost one level up, in
// saveConfiguration, which never read the file it overwrote (see
// saveConfigurationEditsTheFileInsteadOfReplacingIt, which does discriminate).
// Kept as a forward guard: rewriting lines in place must not drop a key.
TEST_F(ConfigurationTest, saveToFileKeepsParsedKeysItNeverSets) {
  configuration_.parseString(
      "[system]\n"
      "model=42\n"
      "a_key_from_a_newer_build=hello\n");

  configuration_.setIntValue("system", "model", 2);
  configuration_.saveToFile(getTmpFilename(0));

  config::Config reloaded;
  reloaded.parseFile(getTmpFilename(0));
  ASSERT_EQ(2, reloaded.getIntValue("system", "model", 0));
  ASSERT_EQ("hello", reloaded.getStringValue(
                         "system", "a_key_from_a_newer_build", "GONE"));
}

TEST_F(ConfigurationTest,
       saveToFileRewritesValueInPlaceKeepingSpacingAndComment) {
  configuration_.parseString(
      "[system]\n"
      "model = 42  # the machine\n"
      "speed=4\n");

  configuration_.setIntValue("system", "model", 3);
  configuration_.saveToFile(getTmpFilename(0));

  ASSERT_EQ(
      "[system]\n"
      "model = 3  # the machine\n"
      "speed=4\n",
      readFile(getTmpFilename(0)));
}

// New keys join their section (after its last non-blank line, so trailing
// blank lines stay trailing); a section the file never had goes at the end.
TEST_F(ConfigurationTest, saveToFileAppendsNewKeysToTheirSection) {
  configuration_.parseString(
      "[system]\n"
      "model=2\n"
      "\n"
      "[video]\n"
      "scr_scale=1\n");

  configuration_.setIntValue("system", "speed", 4);
  configuration_.setIntValue("sound", "volume", 80);
  configuration_.saveToFile(getTmpFilename(0));

  ASSERT_EQ(
      "[system]\n"
      "model=2\n"
      "speed=4\n"
      "\n"
      "[video]\n"
      "scr_scale=1\n"
      "[sound]\n"
      "volume=80\n",
      readFile(getTmpFilename(0)));
}

// A file that repeats a key must not re-parse to the stale duplicate: every
// occurrence carries the new value.
TEST_F(ConfigurationTest, saveToFileRewritesEveryOccurrenceOfARepeatedKey) {
  configuration_.parseString(
      "[system]\n"
      "model=1\n"
      "model=2\n");

  configuration_.setIntValue("system", "model", 3);
  configuration_.saveToFile(getTmpFilename(0));

  ASSERT_EQ(
      "[system]\n"
      "model=3\n"
      "model=3\n",
      readFile(getTmpFilename(0)));

  config::Config reloaded;
  reloaded.parseFile(getTmpFilename(0));
  ASSERT_EQ(3, reloaded.getIntValue("system", "model", 0));
}

// Re-saving must converge: the emulator writes this file on every file open.
TEST_F(ConfigurationTest, saveToFileIsIdempotent) {
  configuration_.parseString(
      "# top\n"
      "[system]\n"
      "model = 2 # a comment\n"
      "\n"
      "[video]\n"
      "scr_scale=1\n");
  configuration_.setIntValue("sound", "volume", 80);
  configuration_.saveToFile(getTmpFilename(0));
  std::string const once = readFile(getTmpFilename(0));

  config::Config again;
  again.parseFile(getTmpFilename(0));
  again.saveToFile(getTmpFilename(1));

  ASSERT_EQ(once, readFile(getTmpFilename(1)));
}

// A Config that never parsed anything (a config file that does not exist yet)
// still generates a complete file from scratch.
TEST_F(ConfigurationTest, saveToFileGeneratesFromScratchWhenNothingWasParsed) {
  configuration_.setIntValue("system", "model", 2);
  configuration_.setIntValue("sound", "volume", 80);

  configuration_.saveToFile(getTmpFilename(0));

  ASSERT_EQ(
      "[sound]\n"
      "volume=80\n"
      "[system]\n"
      "model=2\n",
      readFile(getTmpFilename(0)));
}

// Paths hold anything: a value must come back as it went in, and leave the
// other lines alone.
TEST_F(ConfigurationTest, EveryValueSurvivesASaveAndALoad) {
  const std::string values[] = {"/m/Games #1/a.dsk",
                                "/m/G#1/x.dsk",
                                "a=b=c",
                                "# hash",
                                "#hash",
                                "=equals",
                                " blank around ",
                                "tab\there",
                                "\"quoted\"",
                                "say \"hi\" #2",
                                "plain",
                                "\"",
                                "ends with #"};
  int n = 0;
  for (const std::string& value : values)
    configuration_.setStringValue("file", "k" + std::to_string(n++), value);
  // Twice: written from scratch, then over the lines of the file.
  for (unsigned int round = 0; round < 2; ++round) {
    ASSERT_TRUE(configuration_.saveToFile(getTmpFilename(round)));
    configuration_ = config::Config();
    configuration_.parseFile(getTmpFilename(round));
    n = 0;
    for (const std::string& value : values) {
      const std::string key = "k" + std::to_string(n++);
      EXPECT_EQ(value, configuration_.getStringValue("file", key, "GONE"));
      configuration_.setStringValue("file", key, value);
    }
  }
}

TEST_F(ConfigurationTest, AValueWithAHashFirstSurvivesABlankBeforeIt) {
  configuration_.parseString("[file]\nkey = old # note\n");
  configuration_.setStringValue("file", "key", "#work/a.dsk");
  configuration_.saveToFile(getTmpFilename(0));
  EXPECT_EQ("[file]\nkey = \"#work/a.dsk\" # note\n",
            readFile(getTmpFilename(0)));
  config::Config reloaded;
  reloaded.parseFile(getTmpFilename(0));
  EXPECT_EQ("#work/a.dsk", reloaded.getStringValue("file", "key", "GONE"));
}

TEST_F(ConfigurationTest, AnotherValueInALineWithAHashKeepsNothingOfTheOld) {
  configuration_.parseString("[file]\nmru=/m/G#1/x.dsk # last\nnone= # note\n");
  EXPECT_EQ("/m/G#1/x.dsk", configuration_.getStringValue("file", "mru", ""));
  EXPECT_EQ("-", configuration_.getStringValue("file", "none", "-"));
  configuration_.setStringValue("file", "mru", "/m/b.dsk");
  configuration_.setStringValue("file", "none", "1");
  configuration_.saveToFile(getTmpFilename(0));
  EXPECT_EQ("[file]\nmru=/m/b.dsk # last\nnone= 1 # note\n",
            readFile(getTmpFilename(0)));
}

TEST_F(ConfigurationTest, AFailedSaveLeavesTheFileAsItWas) {
  if (!ScopedFileSizeLimit::supported()) GTEST_SKIP() << "no file size limit";
  const std::string text = "[system]\nmodel=2\n";
  std::ofstream(getTmpFilename(0)) << text;
  configuration_.parseString(text);
  configuration_.setStringValue("file", "long", std::string(5000, 'x'));
  {
    const ScopedFileSizeLimit full(1024);
    ASSERT_TRUE(full.active());
    EXPECT_FALSE(configuration_.saveToFile(getTmpFilename(0)));
  }
  EXPECT_EQ(text, readFile(getTmpFilename(0)));
}

#ifndef _MSC_VER
// POSIX-only: chmod with S_IRUSR/S_IRGRP/S_IROTH not available on MSVC
TEST_F(ConfigurationTest, saveToNonWritableFile) {
  // Make a non-writable config file
  auto configFileName = getTmpFilename(0);
  ASSERT_EQ(0, chmod(configFileName.c_str(), S_IRUSR | S_IRGRP | S_IROTH));
  if (access(configFileName.c_str(), W_OK) == 0) {
    GTEST_SKIP() << "root may write any file, whatever its mode";
  }
  std::string initalConfig = "[system]\nmodel=42\n";
  configuration_.parseString(initalConfig);

  EXPECT_FALSE(configuration_.saveToFile(getTmpFilename(0)));

  // This works when the file is writable
  ASSERT_EQ(
      0, chmod(configFileName.c_str(), S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH));
  EXPECT_TRUE(configuration_.saveToFile(getTmpFilename(0)));
}
#endif

// TODO(cpitrat): test about every value in conf ?
TEST_F(ConfigurationTest, loadConfigurationWithValidContent) {
  std::ofstream configFile(getTmpFilename(0));
  configFile << "[system]\n"
             << "model=1\n"
             << "jumpers=30\n"
             << "ram_size=128\n"
             << "speed=32\n"
             << "printer=1\n"
             << "resources_path=./resources\n"
             << "[file]\n"
             << "fmt02=Test disk "
                "format,40,1,9,2,82,229,193,198,194,199,195,200,196,201,197\n";
  configFile.close();

  t_CPC CPC[2];
  loadConfiguration(CPC[0], getTmpFilename(0));
  saveConfiguration(CPC[0], getTmpFilename(1));
  loadConfiguration(CPC[1], getTmpFilename(1));

  for (int i = 0; i < 2; ++i) {
    ASSERT_EQ(1, CPC[i].model) << "with i = " << i;
    ASSERT_EQ(30, CPC[i].jumpers) << "with i = " << i;
    ASSERT_EQ(128, CPC[i].ram_size) << "with i = " << i;
    ASSERT_EQ(32, CPC[i].speed) << "with i = " << i;
    ASSERT_EQ(1, CPC[i].limit_speed) << "with i = " << i;
    ASSERT_EQ(1, CPC[i].printer) << "with i = " << i;
    ASSERT_EQ("./resources", std::string(CPC[i].resources_path))
        << "with i = " << i;
    // TODO(cpitrat): move disk_format array in t_CPC
    ASSERT_EQ("Test disk format", disk_format[2].label);
    ASSERT_EQ(40, disk_format[0].tracks);
    ASSERT_EQ(1, disk_format[0].sides);
    ASSERT_EQ(9, disk_format[0].sectors);
    ASSERT_EQ(2, disk_format[0].sector_size);
    ASSERT_EQ(82, disk_format[0].gap3_length);
    ASSERT_EQ(229, disk_format[0].filler_byte);
    ASSERT_EQ(193, disk_format[0].sector_ids[0][0]);
    ASSERT_EQ(198, disk_format[0].sector_ids[0][1]);
    ASSERT_EQ(194, disk_format[0].sector_ids[0][2]);
    ASSERT_EQ(199, disk_format[0].sector_ids[0][3]);
    ASSERT_EQ(195, disk_format[0].sector_ids[0][4]);
    ASSERT_EQ(200, disk_format[0].sector_ids[0][5]);
    ASSERT_EQ(196, disk_format[0].sector_ids[0][6]);
    ASSERT_EQ(201, disk_format[0].sector_ids[0][7]);
    ASSERT_EQ(197, disk_format[0].sector_ids[0][8]);
  }
}

TEST_F(ConfigurationTest, ASecondFileLeavesNothingOfTheFirstBehind) {
  t_CPC cpc;
  std::ofstream(getTmpFilename(0))
      << "[file]\n"
         "fmt02=First,40,1,9,2,82,229,193,198,194,199,195,200,196,201,197\n"
         "fmt03=Second,40,1,9,2,82,229,193,198,194,199,195,200,196,201,197\n"
         "mru_disk_00=/games/one.dsk\n";
  std::ofstream(getTmpFilename(1)) << "[file]\n";
  loadConfiguration(cpc, getTmpFilename(0));
  ASSERT_EQ("Second", disk_format[3].label);
  ASSERT_EQ(1u, cpc.mru_disks.size());

  loadConfiguration(cpc, getTmpFilename(1));
  for (int i = 2; i < 8; ++i) EXPECT_EQ("", disk_format[i].label) << i;
  EXPECT_TRUE(cpc.mru_disks.empty());
  EXPECT_EQ("178K Data Format", disk_format[0].label);
}

// TODO(cpitrat): test about every value in conf ?
TEST_F(ConfigurationTest, loadConfigurationWithInvalidValues) {
  std::ofstream configFile(getTmpFilename(0));
  configFile
      << "[system]\n"
      << "model=4\n"       // model should be <= 3 - default to 2
      << "jumpers=255\n"   // jumpers is & with 0x1e == 30
      << "ram_size=704\n"  // 704 is not a valid RAM size, defaults to 128
      << "speed=64\n"      // max speed is 32 - will default to 4
      << "printer=2\n"     // printer should be 0 or 1 - it's & with 1
      << "resources_path=\n";
  configFile.close();
  ASSERT_NE(nullptr, getcwd(chAppPath, sizeof(chAppPath) - 1))
      << "getcwd error: " << strerror(errno);

  t_CPC CPC;
  loadConfiguration(CPC, getTmpFilename(0));

  ASSERT_EQ(2, CPC.model);
  ASSERT_EQ(30, CPC.jumpers);
  ASSERT_EQ(128, CPC.ram_size);
  ASSERT_EQ(4, CPC.speed);
  ASSERT_EQ(1, CPC.limit_speed);
  ASSERT_EQ(0, CPC.printer);
  ASSERT_EQ(std::string(chAppPath) + "/resources",
            std::string(CPC.resources_path));
}

// A joy_to_keys_* name that is an emulator command (KONCPC_*) and not a CPC
// key is refused like an unknown name: the slot gets its default
// (beads-z0zb).
TEST_F(ConfigurationTest, joyToKeysRefusesEmulatorCommands) {
  std::ofstream configFile(getTmpFilename(0));
  configFile << "[system]\n"
             << "joy_to_keys_up=KONCPC_EXIT\n"
             << "joy_to_keys_down=CPC_Q\n"
             << "joy_to_keys_fire1=CPC_NO_SUCH_KEY\n";
  configFile.close();

  t_CPC CPC;
  loadConfiguration(CPC, getTmpFilename(0));

  EXPECT_EQ(InputMapper::CPCkeyFromName(kJoyToKeyDefaults[0]),
            CPC.joy_to_keys[0]);
  EXPECT_EQ(CPC_Q, CPC.joy_to_keys[1]);
  EXPECT_EQ(InputMapper::CPCkeyFromName(kJoyToKeyDefaults[4]),
            CPC.joy_to_keys[4]);
}

// Settings and the board index their ROM tables with it.
TEST_F(ConfigurationTest, AnM4RomSlotThatIsNoneIsTheDefault) {
  const int saved = g_m4board.rom_slot;
  const std::pair<int, int> slots[] = {
      {-1, 6}, {0, 0}, {31, 31}, {32, 6}, {64, 6}};
  for (const auto& [stored, read] : slots) {
    std::ofstream(getTmpFilename(0))
        << "[peripheral]\nm4_rom_slot=" << stored << "\n";
    t_CPC CPC;
    loadConfiguration(CPC, getTmpFilename(0));
    EXPECT_EQ(read, g_m4board.rom_slot) << stored;
  }
  g_m4board.rom_slot = saved;
}

// Every key loadConfiguration reads, saveConfiguration must write back. Five
// did not — vsync, run_tier, lightgun, silicon_disc and one more were
// read at boot and then deleted by the next save, so setting any of them
// silently reverted to the default. The MRU list auto-saves on every file
// open, so "the next save" was one disk load away.
TEST_F(ConfigurationTest, saveConfigurationPreservesEverySettingItReads) {
  std::ofstream configFile(getTmpFilename(0));
  configFile << "# a hand-written note\n"
             << "[system]\n"
             << "model=2\n"
             << "crtc_type=0\n"
             << "run_tier=2\n"
             << "silicon_disc=1\n"
             << "a_key_from_a_newer_build=keep me\n"
             << "[video]\n"
             << "vsync=0\n"
             << "[sound]\n"
             << "stereo_width=40\n"
             << "channel_b=60\n"
             << "[input]\n"
             << "lightgun=2\n";
  configFile.close();

  t_CPC CPC[2];
  loadConfiguration(CPC[0], getTmpFilename(0));
  saveConfiguration(CPC[0], getTmpFilename(1));

  config::Config saved;
  saved.parseFile(getTmpFilename(1));
  EXPECT_EQ(0, saved.getIntValue("video", "vsync", 1)) << "vsync was dropped";
  EXPECT_EQ(0, saved.getIntValue("system", "crtc_type", -1))
      << "crtc_type was dropped";
  EXPECT_EQ(2, saved.getIntValue("system", "run_tier", 0))
      << "run_tier was dropped";
  EXPECT_EQ(2, saved.getIntValue("input", "lightgun", 0))
      << "lightgun was dropped";
  EXPECT_EQ(1, saved.getIntValue("system", "silicon_disc", 0))
      << "silicon_disc was dropped";
  EXPECT_EQ(40, saved.getIntValue("sound", "stereo_width", 100));
  EXPECT_EQ(60, saved.getIntValue("sound", "channel_b", 100));

  // And the settings survive the full boot-edit-boot loop.
  loadConfiguration(CPC[1], getTmpFilename(1));
  EXPECT_EQ(0, CPC[1].scr_vsync);
  EXPECT_EQ(PhazerType::TrojanLightPhazer,
            static_cast<PhazerType::Value>(CPC[1].phazer_emulation));
}

// Every key a save writes, each off its default, and the file it makes, byte
// for byte. A key that is only read, only written, or written in another form
// changes this text. A new setting gets a line here.
TEST_F(ConfigurationTest, EverySettingComesBackByteForByte) {
  std::string const settings = R"([control]
kbd_layout=keymap_fr.map
[file]
cart_path=/t/cart/
dsk_path=/t/dsk/
fmt02=Two,40,1,9,2,82,229,193,198,194,199,195,200,196,201,197
fmt03=
fmt04=
fmt05=
fmt06=
fmt07=
mru_cart_00=/t/cart0
mru_cart_01=
mru_cart_02=
mru_cart_03=
mru_cart_04=
mru_cart_05=
mru_cart_06=
mru_cart_07=
mru_cart_08=
mru_cart_09=
mru_disk_00=/t/disk0
mru_disk_01=/t/disk1
mru_disk_02=/t/disk2
mru_disk_03=/t/disk3
mru_disk_04=/t/disk4
mru_disk_05=/t/disk5
mru_disk_06=/t/disk6
mru_disk_07=/t/disk7
mru_disk_08=/t/disk8
mru_disk_09=/t/disk9
mru_snap_00=/t/snap0
mru_snap_01=/t/snap1
mru_snap_02=/t/snap2
mru_snap_03=
mru_snap_04=
mru_snap_05=
mru_snap_06=
mru_snap_07=
mru_snap_08=
mru_snap_09=
mru_tape_00=/t/tape0
mru_tape_01=/t/tape1
mru_tape_02=
mru_tape_03=
mru_tape_04=
mru_tape_05=
mru_tape_06=
mru_tape_07=
mru_tape_08=
mru_tape_09=
printer_file=/t/printer.txt
sdump_dir=/t/shots
snap_path=/t/snap/
tape_path=/t/tape/
[input]
amx_mouse=1
host_chords=0
lightgun=2
[ipc]
binary_port_enabled=0
[peripheral]
ide_master=/t/master.img
ide_slave=/t/slave.img
m4_allow_loopback=1
m4_bind_ip=127.0.0.2
m4_http_port=8181
m4_port_map_0=80:8181:1
m4_port_map_1=21:2121:1
m4_port_map_10=
m4_port_map_11=
m4_port_map_12=
m4_port_map_13=
m4_port_map_14=
m4_port_map_15=
m4_port_map_2=
m4_port_map_3=
m4_port_map_4=
m4_port_map_5=
m4_port_map_6=
m4_port_map_7=
m4_port_map_8=
m4_port_map_9=
m4_rom_slot=9
m4_sd_path=/t/sd
m4board=1
serial_backend=2
serial_baud=19200
serial_device=/dev/t
serial_enabled=1
serial_input_file=/t/in
serial_output_file=/t/out
serial_tcp_host=10.0.0.1
serial_tcp_port=2323
symbiface=1
[rom]
rom_mf2=mf2.rom
rom_path=/t/rom/
slot00=rom0.rom
slot01=rom1.rom
slot02=rom2.rom
slot03=rom3.rom
slot04=rom4.rom
slot05=rom5.rom
slot06=rom6.rom
slot07=rom7.rom
slot08=rom8.rom
slot09=rom9.rom
slot10=rom10.rom
slot11=rom11.rom
slot12=rom12.rom
slot13=rom13.rom
slot14=rom14.rom
slot15=rom15.rom
slot16=rom16.rom
slot17=rom17.rom
slot18=rom18.rom
slot19=rom19.rom
slot20=rom20.rom
slot21=rom21.rom
slot22=rom22.rom
slot23=rom23.rom
slot24=rom24.rom
slot25=rom25.rom
slot26=rom26.rom
slot27=rom27.rom
slot28=rom28.rom
slot29=rom29.rom
slot30=rom30.rom
slot31=rom31.rom
[sound]
amdrum=1
bits=1
channel_b=70
disk_sounds=1
drivesnd_params=v2,41,0.7000,0.9000,43.6000,0.4000,0.6700,0.1220,0.2430,1778.0,69.00,208.00,33.00,0.1110,8000.0,2.0000,1.0000,0.7000,2100.0,63
enabled=0
playback_rate=2
pp_device=1
stereo=1
stereo_width=40
tape_data_volume=55
tape_sounds=1
volume=33
[system]
auto_pause=0
boot_time=42
crtc_type=1
frameskip=1
joy_to_keys_down=CPC_z
joy_to_keys_fire1=CPC_x
joy_to_keys_fire2=CPC_c
joy_to_keys_left=CPC_v
joy_to_keys_right=CPC_b
joy_to_keys_up=CPC_n
joystick_emulation=2
joystick_menu_button=3
joystick_vkeyboard_button=4
joysticks=0
jumpers=20
keyboard=1
keyboard_support_mode=0
limit_speed=0
mf2=1
model=1
picogx=1
picogx_busy_ms=250
printer=1
ram_size=576
resources_path=/t/resources
run_tier=2
silicon_disc=1
smartwatch=1
speed=8
[ui]
cpc_screen_scale=2
workspace_layout=1
[updates]
check=1
last_check=5000000000
launches=7
skipped=9.9.9
[video]
scr_crt_aspect=0
scr_fps=1
scr_green_blue_percent=25
scr_green_mode=1
scr_intensity=12
scr_oglscanlines=55
scr_preserve_aspect_ratio=0
scr_scale=3
scr_scanlines=1
scr_style=5
scr_tube=1
scr_window=0
text_size=150
vsync=0
win_h=700
win_w=1000
)";
  // What a file without the key leaves alone.
  std::string const sounds_before = drive_sounds_params_to_string();
  auto const maps_before = g_m4_http.get_port_mappings_snapshot();
  for (auto const& m : maps_before) g_m4_http.remove_port_mapping(m.cpc_port);
  auto const text_of = [](const std::string& path) {
    std::ifstream in(path);
    return std::string(std::istreambuf_iterator<char>(in), {});
  };
  std::ofstream(getTmpFilename(0)) << settings;
  auto cpc = std::make_unique<t_CPC>();
  loadConfiguration(*cpc, getTmpFilename(0));
  // Into an empty file: a save keeps what it finds, so the text above would
  // hide a key that is no longer written.
  ASSERT_TRUE(saveConfiguration(*cpc, getTmpFilename(1)));
  EXPECT_EQ(settings, text_of(getTmpFilename(1)));

  // The defaults, which also puts the globals back.
  drive_sounds_params_from_string(sounds_before);
  for (auto const& m : g_m4_http.get_port_mappings_snapshot())
    g_m4_http.remove_port_mapping(m.cpc_port);
  auto fresh = std::make_unique<t_CPC>();
  loadConfiguration(*fresh, getTmpFilename(2));
  ASSERT_TRUE(saveConfiguration(*fresh, getTmpFilename(2)));
  config::Config off, defaults;
  off.parseString(settings);
  defaults.parseFile(getTmpFilename(2));
  // The board has one audio format; the file always holds it.
  std::set<std::string> const fixed = {"playback_rate", "bits", "stereo"};
  config::ConfigMap const default_values = defaults.parsedValues();
  for (auto const& [section, keys] : off.parsedValues()) {
    for (auto const& [key, value] : keys) {
      if (fixed.count(key) != 0) continue;
      auto const at = default_values.find(section);
      if (at == default_values.end() || at->second.count(key) == 0) continue;
      EXPECT_NE(value, at->second.at(key)) << section << "." << key;
    }
  }
  for (auto const& m : maps_before)
    g_m4_http.set_port_mapping(m.cpc_port, m.host_port, m.user_override);
}

// The IPC `input gun` gate used to be published only by the main loop's
// per-frame drain. In GUI mode the Z80 thread starts before that first drain,
// so a client could reach a running machine launched with -O
// input.lightgun=1 and still get ERR 409 no-light-gun (beads-i834). Loading
// the configuration now opens the gate itself, no drain involved.
TEST_F(ConfigurationTest, loadConfigurationPublishesTheIpcDeviceGates) {
  {
    std::ofstream configFile(getTmpFilename(0));
    configFile << "[input]\n"
               << "lightgun=1\n"
               << "amx_mouse=1\n";
  }
  {
    std::ofstream configFile(getTmpFilename(1));
    configFile << "[input]\n"
               << "lightgun=0\n"
               << "amx_mouse=0\n";
  }
  ipc_publish_device_gates(false, false);
  t_CPC CPC;
  loadConfiguration(CPC, getTmpFilename(0));
  EXPECT_TRUE(ipc_gun_gate_open());
  EXPECT_TRUE(ipc_mouse_gate_open());

  loadConfiguration(CPC, getTmpFilename(1));
  EXPECT_FALSE(ipc_gun_gate_open());
  EXPECT_FALSE(ipc_mouse_gate_open());
}

// The mouse gate has two sources, not one: the AMX mouse above and the
// Symbiface II's PS/2 mouse. A session launched with only the Symbiface
// enabled must be able to drive `input mouse` from its first command
// (beads-0n59) — the gun-gate test covered only the AMX half.
TEST_F(ConfigurationTest, loadConfigurationOpensTheMouseGateForTheSymbiface) {
  {
    std::ofstream configFile(getTmpFilename(0));
    configFile << "[input]\n"
               << "amx_mouse=0\n"
               << "[peripheral]\n"
               << "symbiface=1\n";
  }
  {
    std::ofstream configFile(getTmpFilename(1));
    configFile << "[input]\n"
               << "amx_mouse=0\n"
               << "[peripheral]\n"
               << "symbiface=0\n";
  }
  ipc_publish_device_gates(false, false);
  t_CPC CPC;
  loadConfiguration(CPC, getTmpFilename(0));
  EXPECT_TRUE(ipc_mouse_gate_open())
      << "the Symbiface PS/2 mouse must open the gate on its own";
  EXPECT_FALSE(ipc_gun_gate_open()) << "no gun was configured";

  loadConfiguration(CPC, getTmpFilename(1));
  EXPECT_FALSE(ipc_mouse_gate_open());
}

namespace {
// Snapshot of the device globals the config drives, restorable in one call.
struct DeviceGlobals {
  bool silicon_disc = g_silicon_disc.enabled;
  bool amdrum = g_amdrum.enabled;
  bool disk_sounds = g_drive_sounds.output.disk_enabled;
  bool tape_sounds = g_drive_sounds.output.tape_enabled;
  bool smartwatch = g_smartwatch.enabled;
  bool amx_mouse = g_amx_mouse.enabled;
  bool symbiface = g_symbiface.enabled;
  std::string ide_master = g_symbiface.ide_master.image_path;
  std::string ide_slave = g_symbiface.ide_slave.image_path;
  bool ide_master_present = g_symbiface.ide_master.present;
  bool ide_slave_present = g_symbiface.ide_slave.present;
  SerialConfig serial = g_serial_interface.get_config();
  void restore() const {
    g_silicon_disc.enabled = silicon_disc;
    g_amdrum.enabled = amdrum;
    g_drive_sounds.output.disk_enabled = disk_sounds;
    g_drive_sounds.output.tape_enabled = tape_sounds;
    g_smartwatch.enabled = smartwatch;
    g_amx_mouse.enabled = amx_mouse;
    g_symbiface.enabled = symbiface;
    g_symbiface.ide_master.image_path = ide_master;
    g_symbiface.ide_slave.image_path = ide_slave;
    g_symbiface.ide_master.present = ide_master_present;
    g_symbiface.ide_slave.present = ide_slave_present;
    g_serial_interface.set_config(serial);
  }
};
}  // namespace

// beads-ab4j: loadConfiguration() fills CPC.devices and nothing else. It
// used to switch eight process-global devices on or off as a side effect,
// so under --gtest_shuffle every test after a config load inherited them
// (an enabled Silicon Disc broke RamExpansionTest's bank clamp).
TEST_F(ConfigurationTest, loadConfigurationLeavesDeviceGlobalsAlone) {
  std::ofstream configFile(getTmpFilename(0));
  configFile << "[system]\n"
             << "silicon_disc=1\n"
             << "smartwatch=1\n"
             << "[sound]\n"
             << "amdrum=1\n"
             << "disk_sounds=1\n"
             << "tape_sounds=1\n"
             << "[input]\n"
             << "amx_mouse=1\n"
             << "[peripheral]\n"
             << "symbiface=1\n"
             << "serial_enabled=1\n"
             << "serial_backend=1\n"
             << "serial_baud=19200\n";
  configFile.close();

  // Every live device is off and the file turns every one on, so any write
  // shows up. Other tests may have left them in any state: force, then
  // restore.
  DeviceGlobals const before;
  DeviceGlobals all_off = before;
  all_off.silicon_disc = false;
  all_off.amdrum = false;
  all_off.disk_sounds = false;
  all_off.tape_sounds = false;
  all_off.smartwatch = false;
  all_off.amx_mouse = false;
  all_off.symbiface = false;
  all_off.restore();
  SerialConfig const serial = g_serial_interface.get_config();

  t_CPC CPC;
  loadConfiguration(CPC, getTmpFilename(0));
  DeviceGlobals const after;
  SerialConfig const serial_after = g_serial_interface.get_config();
  before.restore();

  // The settings were read...
  EXPECT_TRUE(CPC.devices.silicon_disc);
  EXPECT_TRUE(CPC.devices.smartwatch);
  EXPECT_TRUE(CPC.devices.amdrum);
  EXPECT_TRUE(CPC.devices.disk_sounds);
  EXPECT_TRUE(CPC.devices.tape_sounds);
  EXPECT_TRUE(CPC.devices.amx_mouse);
  EXPECT_TRUE(CPC.devices.symbiface);
  EXPECT_TRUE(CPC.devices.serial.enabled);
  EXPECT_EQ(SerialBackendType::File, CPC.devices.serial.backend_type);
  EXPECT_EQ(19200, CPC.devices.serial.baud_rate);

  // ...and none of them went live.
  EXPECT_FALSE(after.silicon_disc);
  EXPECT_FALSE(after.amdrum);
  EXPECT_FALSE(after.disk_sounds);
  EXPECT_FALSE(after.tape_sounds);
  EXPECT_FALSE(after.smartwatch);
  EXPECT_FALSE(after.amx_mouse);
  EXPECT_FALSE(after.symbiface);
  EXPECT_TRUE(serial == serial_after) << "the serial config was replaced";
}

// apply_device_config() and capture_device_config() are inverses over every
// device the config drives: what startup applies is what a save captures.
TEST_F(ConfigurationTest, applyThenCaptureRoundTripsEveryDevice) {
  DeviceGlobals const before;
  for (bool const on : {true, false}) {
    SCOPED_TRACE(on ? "all on" : "all off");
    t_CPC in;
    in.devices.silicon_disc = on;
    in.devices.smartwatch = on;
    in.devices.amdrum = on;
    in.devices.disk_sounds = on;
    in.devices.tape_sounds = on;
    in.devices.amx_mouse = on;
    in.devices.symbiface = on;
    in.devices.serial.baud_rate = on ? 19200 : 2400;  // enabled stays off
    apply_device_config(in);

    t_CPC out;
    capture_device_config(out);
    EXPECT_EQ(on, out.devices.silicon_disc);
    EXPECT_EQ(on, out.devices.smartwatch);
    EXPECT_EQ(on, out.devices.amdrum);
    EXPECT_EQ(on, out.devices.disk_sounds);
    EXPECT_EQ(on, out.devices.tape_sounds);
    EXPECT_EQ(on, out.devices.amx_mouse);
    EXPECT_EQ(on, out.devices.symbiface);
    EXPECT_TRUE(in.devices.serial == out.devices.serial);
  }
  before.restore();
  g_serial_interface.apply_config();
}

// A runtime toggle reaches the file through the live save, and only there:
// saveConfiguration() itself serializes CPC.devices as it stands.
TEST_F(ConfigurationTest, liveSaveCapturesARuntimeToggle) {
  DeviceGlobals const before;
  t_CPC CPC;
  CPC.devices.amdrum = false;
  g_amdrum.enabled = true;
  capture_device_config(CPC);
  before.restore();
  EXPECT_TRUE(CPC.devices.amdrum);
  ASSERT_TRUE(saveConfiguration(CPC, getTmpFilename(0)));
  config::Config saved;
  saved.parseFile(getTmpFilename(0));
  EXPECT_EQ(1, saved.getIntValue("sound", "amdrum", 0));
}

// The IDE images are mounted only while the Symbiface is on. With it off the
// live paths are empty; a save must keep the configured ones rather than
// erase them.
TEST_F(ConfigurationTest, captureKeepsIdePathsWhileSymbifaceIsOff) {
  DeviceGlobals const before;
  t_CPC CPC;
  CPC.devices.ide_master = "master.img";
  CPC.devices.ide_slave = "slave.img";

  g_symbiface.enabled = false;
  g_symbiface.ide_master.image_path.clear();
  g_symbiface.ide_slave.image_path.clear();
  g_symbiface.ide_master.present = false;
  g_symbiface.ide_slave.present = false;
  capture_device_config(CPC);
  EXPECT_EQ("master.img", CPC.devices.ide_master);
  EXPECT_EQ("slave.img", CPC.devices.ide_slave);

  g_symbiface.enabled = true;
  g_symbiface.ide_master.image_path = "swapped.img";
  g_symbiface.ide_master.present = true;
  capture_device_config(CPC);
  EXPECT_EQ("swapped.img", CPC.devices.ide_master) << "a live swap was lost";
  before.restore();
}

// The same erasure, with the board switched on: symbiface_ide_attach()
// detaches first and returns with an empty path when the image will not
// open, and the runtime toggle never attaches at all. Copying the live path
// then would drop the user's ide_master= line from the file on the next MRU
// push or clean exit. `present` is what says a mount actually succeeded.
TEST_F(ConfigurationTest, captureKeepsIdePathsWhenTheImageIsNotMounted) {
  DeviceGlobals const before;
  t_CPC CPC;
  CPC.devices.ide_master = "master.img";
  CPC.devices.ide_slave = "slave.img";

  g_symbiface.enabled = true;  // board on...
  g_symbiface.ide_master.image_path.clear();
  g_symbiface.ide_slave.image_path.clear();
  g_symbiface.ide_master.present = false;  // ...image never opened
  g_symbiface.ide_slave.present = false;
  capture_device_config(CPC);
  before.restore();

  EXPECT_EQ("master.img", CPC.devices.ide_master)
      << "a failed mount erased the configured image";
  EXPECT_EQ("slave.img", CPC.devices.ide_slave)
      << "a failed mount erased the configured image";
}

// Saving over an existing file edits it: a comment and an unrecognised key
// written by hand (or by a newer build) are still there afterwards.
TEST_F(ConfigurationTest, saveConfigurationEditsTheFileInsteadOfReplacingIt) {
  std::ofstream configFile(getTmpFilename(0));
  configFile << "# a hand-written note\n"
             << "[system]\n"
             << "model=2\n"
             << "a_key_from_a_newer_build=keep me\n";
  configFile.close();

  t_CPC CPC;
  loadConfiguration(CPC, getTmpFilename(0));
  saveConfiguration(CPC, getTmpFilename(0));

  std::string const text = readFile(getTmpFilename(0));
  EXPECT_NE(std::string::npos, text.find("# a hand-written note"))
      << "comments were stripped:\n"
      << text;
  EXPECT_NE(std::string::npos, text.find("a_key_from_a_newer_build=keep me"))
      << "an unknown key was deleted:\n"
      << text;
}

// Real unit tests

TEST_F(ConfigurationTest, hasValueReturnsFalseOnNonExistingSystem) {
  ASSERT_FALSE(config::hasValue(configuration_.getConfigMapForTests(), "system",
                                "model"));
}

TEST_F(ConfigurationTest, hasValueReturnsFalseOnNonExistingKey) {
  std::string config = "[system]\nmodel=42";
  configuration_.parseString(config);

  ASSERT_FALSE(config::hasValue(configuration_.getConfigMapForTests(), "system",
                                "something"));
}

TEST_F(ConfigurationTest, hasValueReturnsTrueOnExistingKey) {
  std::string config = "[system]\nmodel=42";
  configuration_.parseString(config);

  ASSERT_TRUE(config::hasValue(configuration_.getConfigMapForTests(), "system",
                               "model"));
}

TEST_F(ConfigurationTest, getIntOnEmptyConfigReturnsDefault) {
  ASSERT_EQ(0, configuration_.getIntValue("system", "model", 0));
  ASSERT_EQ(18, configuration_.getIntValue("system", "model", 18));
}

TEST_F(ConfigurationTest, getIntOnParsedStringConfigReturnsParsedValue) {
  std::string config = "[system]\nmodel=42";
  configuration_.parseString(config);

  ASSERT_EQ(42, configuration_.getIntValue("system", "model", 0));
}

TEST_F(ConfigurationTest, getIntWithValueInMultipleSectionsReturnsTheRightOne) {
  std::string config = "[system]\nmodel=42\n[video]\nmodel=17";
  configuration_.parseString(config);

  ASSERT_EQ(42, configuration_.getIntValue("system", "model", 0));
  ASSERT_EQ(17, configuration_.getIntValue("video", "model", 0));
}

TEST_F(ConfigurationTest, getStringOnEmptyConfigReturnsDefault) {
  ASSERT_EQ("/path/by/default", configuration_.getStringValue(
                                    "system", "path", "/path/by/default"));
  ASSERT_EQ("/other/path/by/default",
            configuration_.getStringValue("system", "path",
                                          "/other/path/by/default"));
}

TEST_F(ConfigurationTest, getStringOnParsedStringConfigReturnsParsedValue) {
  std::string config = "[system]\npath=/path/defined";
  configuration_.parseString(config);

  ASSERT_EQ("/path/defined", configuration_.getStringValue("system", "path",
                                                           "/path/by/default"));
}

TEST_F(ConfigurationTest,
       getStringWithValueInMultipleSectionsReturnsTheRightOne) {
  std::string config = "[system]\npath=/path/system\n[video]\npath=/path/video";
  configuration_.parseString(config);

  ASSERT_EQ("/path/system", configuration_.getStringValue("system", "path",
                                                          "/path/by/default"));
  ASSERT_EQ("/path/video",
            configuration_.getStringValue("video", "path", "/path/by/default"));
}

TEST_F(ConfigurationTest, setStringValueModifiesValue) {
  std::string config = "[system]\npath=/path/original";
  configuration_.parseString(config);
  ASSERT_EQ("/path/original",
            configuration_.getStringValue("system", "path", "/path/default"));

  configuration_.setStringValue("system", "path", "/path/modified");
  ASSERT_EQ("/path/modified",
            configuration_.getStringValue("system", "path", "/path/default"));
}

TEST_F(ConfigurationTest, setIntValueModifiesValue) {
  std::string config = "[system]\nmodel=17";
  configuration_.parseString(config);
  ASSERT_EQ(17, configuration_.getIntValue("system", "model", 0));

  configuration_.setIntValue("system", "model", 42);
  ASSERT_EQ(42, configuration_.getIntValue("system", "model", 0));
}

// beads-iorb: a -O override is one-run intent. At save time the live state
// echoes the override's value back through the setters; persisting that echo
// turns a temporary flag into permanent config (a scratch-dir m4_sd_path was
// written into a real user's file exactly this way). The echo must not reach
// the written file — while a genuine in-session change to the same key must.
TEST_F(ConfigurationTest, anOverrideEchoedBackAtSaveDoesNotPersist) {
  configuration_.parseString("[peripheral]\nm4_sd_path=\nm4board=0\n");
  config::ConfigMap overrides;
  overrides["peripheral"]["m4_sd_path"] = "/tmp/scratch/m4sd";
  configuration_.setOverrides(overrides);

  // Reads serve the override — that part of the contract is unchanged.
  ASSERT_EQ("/tmp/scratch/m4sd",
            configuration_.getStringValue("peripheral", "m4_sd_path", ""));

  // Save time: the live state hands every current value back, including the
  // override's.
  configuration_.setStringValue("peripheral", "m4_sd_path",
                                "/tmp/scratch/m4sd");
  configuration_.setIntValue("peripheral", "m4board", 0);

  std::ostringstream oss;
  configuration_.toStream(oss);
  EXPECT_EQ(oss.str().find("/tmp/scratch"), std::string::npos)
      << "the one-run -O value was persisted into the file:\n"
      << oss.str();
  EXPECT_NE(oss.str().find("m4_sd_path="), std::string::npos)
      << "the key itself must survive the save";
  // The live view still serves the override after the save.
  EXPECT_EQ("/tmp/scratch/m4sd",
            configuration_.getStringValue("peripheral", "m4_sd_path", ""));
}

TEST_F(ConfigurationTest, aRealChangeToAnOverriddenKeyPersists) {
  configuration_.parseString("[peripheral]\nm4_sd_path=/home/sd\n");
  config::ConfigMap overrides;
  overrides["peripheral"]["m4_sd_path"] = "/tmp/scratch/m4sd";
  configuration_.setOverrides(overrides);

  // The user changes the setting in-session: that is not an echo, and from
  // here on the key belongs to them — including a later save-time echo of
  // the NEW value.
  configuration_.setStringValue("peripheral", "m4_sd_path", "/home/newsd");
  ASSERT_EQ("/home/newsd",
            configuration_.getStringValue("peripheral", "m4_sd_path", ""));

  std::ostringstream oss;
  configuration_.toStream(oss);
  EXPECT_NE(oss.str().find("m4_sd_path=/home/newsd"), std::string::npos)
      << oss.str();

  // And a subsequent save-echo of the user's value keeps persisting it.
  configuration_.setStringValue("peripheral", "m4_sd_path", "/home/newsd");
  std::ostringstream oss2;
  configuration_.toStream(oss2);
  EXPECT_NE(oss2.str().find("m4_sd_path=/home/newsd"), std::string::npos);
}

// A key whose live value is unchanged since load must not be written back:
// the file keeps whatever it holds NOW. Every clean exit used to write the
// whole live state over the file — and a SIGTERM is a clean exit, SDL turns
// it into SDL_EVENT_QUIT — so a stale kbd_layout was re-persisted over a hand
// fix the moment the running instance was killed.
TEST_F(ConfigurationTest, anUnchangedValueDoesNotOverwriteAHandEdit) {
  // The file as it is at save time: edited by hand while the emulator ran.
  configuration_.parseString("[control]\nkbd_layout=keymap_us.map\n");
  // What this session loaded at boot.
  config::ConfigMap loaded;
  loaded["control"]["kbd_layout"] = "keymap_es_linux.map";
  configuration_.setBaseline(loaded);

  // Save time: live state echoes the loaded value back, unchanged.
  configuration_.setStringValue("control", "kbd_layout", "keymap_es_linux.map");

  std::ostringstream oss;
  configuration_.toStream(oss);
  EXPECT_NE(oss.str().find("kbd_layout=keymap_us.map"), std::string::npos)
      << "the hand edit was overwritten by the stale live value:\n"
      << oss.str();
  EXPECT_EQ(oss.str().find("keymap_es_linux"), std::string::npos);
}

TEST_F(ConfigurationTest, aValueChangedSinceLoadPersists) {
  configuration_.parseString("[control]\nkbd_layout=keymap_es_linux.map\n");
  config::ConfigMap loaded;
  loaded["control"]["kbd_layout"] = "keymap_es_linux.map";
  configuration_.setBaseline(loaded);

  configuration_.setStringValue("control", "kbd_layout", "keymap_fr_win.map");

  std::ostringstream oss;
  configuration_.toStream(oss);
  EXPECT_NE(oss.str().find("kbd_layout=keymap_fr_win.map"), std::string::npos)
      << oss.str();
}

// An unchanged value is still written when the target file lacks the key:
// older files must keep gaining the keys a newer build reads (see
// saveConfigurationPreservesEverySettingItReads), and a save to a different
// file must be complete.
TEST_F(ConfigurationTest, anUnchangedValueIsWrittenWhenTheFileLacksTheKey) {
  configuration_.parseString("[control]\n");
  config::ConfigMap loaded;
  loaded["control"]["kbd_layout"] = "keymap_us.map";
  configuration_.setBaseline(loaded);

  configuration_.setStringValue("control", "kbd_layout", "keymap_us.map");

  std::ostringstream oss;
  configuration_.toStream(oss);
  EXPECT_NE(oss.str().find("kbd_layout=keymap_us.map"), std::string::npos)
      << oss.str();
}

// End to end through loadConfiguration/saveConfiguration: boot with one
// value, fix the file by hand while "running", save on exit — the fix
// survives.
TEST_F(ConfigurationTest, saveOnExitKeepsAHandEditMadeWhileRunning) {
  {
    std::ofstream f(getTmpFilename(0));
    f << "[control]\nkbd_layout=keymap_es_linux.map\n";
  }
  t_CPC CPC;
  loadConfiguration(CPC, getTmpFilename(0));
  ASSERT_EQ("keymap_es_linux.map", CPC.kbd_layout);

  {
    std::ofstream f(getTmpFilename(0));
    f << "[control]\nkbd_layout=keymap_us.map\n";
  }
  saveConfiguration(CPC, getTmpFilename(0));

  config::Config saved;
  saved.parseFile(getTmpFilename(0));
  EXPECT_EQ("keymap_us.map", saved.getStringValue("control", "kbd_layout", ""));
}

// A value persisted by one save is the reference for the next. Without this,
// change -> save -> revert -> save loses the revert: the reverted value equals
// the boot baseline, so the second save skips it and the file keeps the
// intermediate value. The MRU auto-save on every file open makes such an
// intermediate save routine.
TEST_F(ConfigurationTest, aPersistedValueBecomesTheBaselineForTheNextSave) {
  configuration_.parseString("[system]\nlimit_speed=1\nmodel=3\n");
  config::ConfigMap loaded;
  loaded["system"]["limit_speed"] = "1";
  loaded["system"]["model"] = "2";  // the file was hand-edited to 3 meanwhile
  configuration_.setBaseline(loaded);

  configuration_.setIntValue("system", "limit_speed", 0);  // a real change
  configuration_.setIntValue("system", "model", 2);        // unchanged: skipped

  const config::ConfigMap& next = configuration_.baseline();
  EXPECT_EQ("0", next.at("system").at("limit_speed"))
      << "a written value must become the next baseline";
  EXPECT_EQ("2", next.at("system").at("model"))
      << "a skipped key keeps its loaded baseline, not the file's hand edit";
}

// ─── Which file wins ─────────────────────────────────────────────────────
// The user's profile config outranks a koncepcja.cfg in the working
// directory: a debug-style build run from a source checkout used the
// checkout's untracked file — stale for months, invisible from inside the
// app — ahead of the config the user maintains (beads-825s).

namespace {
void set_env(const char* name, const std::string& value) {
#ifdef _WIN32
  _putenv_s(name, value.c_str());
#else
  setenv(name, value.c_str(), 1);
#endif
}
void unset_env(const char* name) {
#ifdef _WIN32
  _putenv_s(name, "");
#else
  unsetenv(name);
#endif
}
// Puts a variable back as it was, or away when it was not set.
class SavedEnv {
 public:
  explicit SavedEnv(const char* name) : name_(name) {
    if (const char* v = getenv(name)) value_ = v;
  }
  ~SavedEnv() {
    if (value_) {
      set_env(name_, *value_);
    } else {
      unset_env(name_);
    }
  }
  SavedEnv(const SavedEnv&) = delete;
  SavedEnv& operator=(const SavedEnv&) = delete;

 private:
  const char* name_;
  std::optional<std::string> value_;
};
void write_file(const std::filesystem::path& p, const char* text) {
  std::filesystem::create_directories(p.parent_path());
  std::ofstream f(p);
  f << text;
}
}  // namespace

class ConfigLookupTest : public testing::Test {
 protected:
  void SetUp() override {
    // First: TearDown() also runs after a SetUp() that threw.
    snprintf(saved_app_path_, sizeof(saved_app_path_), "%s", chAppPath);
    // A per-test, per-process sandbox: two test binaries may run at once.
#ifdef _WIN32
    int const pid = _getpid();
#else
    int const pid = getpid();
#endif
    root_ = std::filesystem::temp_directory_path() /
            ("koncepcja-cfg-lookup-" + std::to_string(pid) + "-" +
             std::to_string(reinterpret_cast<std::uintptr_t>(this)));
    std::filesystem::create_directories(root_ / "cwd");
    std::filesystem::create_directories(root_ / "home");
    std::filesystem::create_directories(root_ / "xdg");
    // Point every candidate at the sandbox so nothing on the machine leaks in.
    set_env("HOME", (root_ / "home").string());
    set_env("XDG_CONFIG_HOME", (root_ / "xdg").string());
    set_env("APPDATA", (root_ / "appdata").string());
    snprintf(chAppPath, sizeof(chAppPath), "%s",
             (root_ / "cwd").string().c_str());
  }
  void TearDown() override {
    snprintf(chAppPath, sizeof(chAppPath), "%s", saved_app_path_);
    binPath = saved_bin_path_;
    std::error_code ec;
    std::filesystem::current_path(saved_folder_, ec);
    if (!root_.empty()) std::filesystem::remove_all(root_, ec);
  }

  std::filesystem::path root_;
  std::filesystem::path saved_bin_path_ = binPath;
  std::filesystem::path saved_folder_ = std::filesystem::current_path();
  SavedEnv home_{"HOME"};
  SavedEnv xdg_{"XDG_CONFIG_HOME"};
  SavedEnv appdata_{"APPDATA"};
  char saved_app_path_[_MAX_PATH + 1] = {};

  // Compare as paths, element-wise: the lookup joins its candidates with
  // '/' while path::string() yields the native separator ('\\' on Windows).
  static void expect_found(const std::filesystem::path& expected) {
    EXPECT_EQ(expected, std::filesystem::path(getConfigurationFilename()));
  }
};

namespace {
// A buffer that keeps each write it was given apart.
class WriteRecordingBuf : public std::streambuf {
 public:
  std::vector<std::string> writes;

 protected:
  std::streamsize xsputn(const char* s, std::streamsize n) override {
    writes.emplace_back(s, static_cast<size_t>(n));
    return n;
  }
  int_type overflow(int_type ch) override {
    if (!traits_type::eq_int_type(ch, traits_type::eof())) {
      writes.emplace_back(1, traits_type::to_char_type(ch));
    }
    return traits_type::not_eof(ch);
  }
};
}  // namespace

// Scripts read the path from this line. Written in pieces, it could have
// another thread's log line inside it (beads-naqs).
TEST_F(ConfigLookupTest, TheFileInUseIsNamedInOneWrite) {
  write_file(root_ / "xdg" / "koncepcja" / "koncepcja.cfg",
             "[system]\nmodel=2\n");
  WriteRecordingBuf out;
  std::streambuf* saved = std::cout.rdbuf(&out);
  std::string const to_read = getConfigurationFilename();
  std::cout.rdbuf(saved);

  EXPECT_EQ(root_ / "xdg" / "koncepcja" / "koncepcja.cfg",
            std::filesystem::path(to_read));
  EXPECT_EQ(out.writes, (std::vector<std::string>{
                            "Using configuration file: " + to_read + "\n"}));
}

TEST_F(ConfigLookupTest, TheProfileConfigOutranksTheWorkingDirectory) {
  write_file(root_ / "cwd" / "koncepcja.cfg", "[system]\nmodel=0\n");
  write_file(root_ / "xdg" / "koncepcja" / "koncepcja.cfg",
             "[system]\nmodel=2\n");

  expect_found(root_ / "xdg" / "koncepcja" / "koncepcja.cfg");
}

TEST_F(ConfigLookupTest, TheHomeProfileConfigAlsoOutranksTheWorkingDirectory) {
  write_file(root_ / "cwd" / "koncepcja.cfg", "[system]\nmodel=0\n");
  write_file(root_ / "home" / ".config" / "koncepcja" / "koncepcja.cfg",
             "[system]\nmodel=2\n");

  expect_found(root_ / "home" / ".config" / "koncepcja" / "koncepcja.cfg");
}

TEST_F(ConfigLookupTest, TheLegacyFlatPathsAlsoOutrankTheWorkingDirectory) {
  write_file(root_ / "cwd" / "koncepcja.cfg", "[system]\nmodel=0\n");
  write_file(root_ / "home" / ".koncepcja.cfg", "[system]\nmodel=2\n");

  expect_found(root_ / "home" / ".koncepcja.cfg");

  // The flat XDG file outranks the home dotfile, as before.
  write_file(root_ / "xdg" / "koncepcja.cfg", "[system]\nmodel=1\n");
  expect_found(root_ / "xdg" / "koncepcja.cfg");
}

TEST_F(ConfigLookupTest, TheWorkingDirectoryIsTheFallbackWithoutAProfile) {
  write_file(root_ / "cwd" / "koncepcja.cfg", "[system]\nmodel=0\n");

  expect_found(root_ / "cwd" / "koncepcja.cfg");
}

TEST_F(ConfigLookupTest, LoadRecordsTheFileForTheAppToShow) {
  write_file(root_ / "cwd" / "koncepcja.cfg", "[system]\nmodel=0\n");
  t_CPC CPC;
  loadConfiguration(CPC, (root_ / "cwd" / "koncepcja.cfg").string());
  EXPECT_EQ((root_ / "cwd" / "koncepcja.cfg").string(), koncpc_config_file());
}

// Options offers "save without restart" for a serial edit the user does not
// want to reboot the machine for: the new values go to the file while the
// live interface keeps running the old ones. Every later write-back (the MRU
// push on the next file open, clean exit) captures the LIVE config, so
// without the intent snapshot it silently undoes that deliberate save.
TEST_F(ConfigLookupTest, AStagedSerialSaveSurvivesTheNextWriteBack) {
  auto const cfg = root_ / "xdg" / "koncepcja" / "koncepcja.cfg";
  write_file(cfg, "[peripheral]\nserial_enabled=0\nserial_baud=2400\n");
  ASSERT_EQ(cfg, std::filesystem::path(getConfigurationFilename()));

  t_CPC const saved_cpc = CPC;
  bool const saved_loaded = g_config_loaded;
  SerialConfig const saved_intent = g_cfg_intent_serial;
  SerialConfig const saved_live = g_serial_interface.get_config();

  loadConfiguration(CPC, cfg.string());
  g_config_loaded = true;
  koncpc_capture_config_intent();
  ASSERT_FALSE(CPC.devices.serial.enabled);
  // The user declined the restart, so the live config stays as it was.
  g_serial_interface.set_config(CPC.devices.serial);

  SerialConfig staged = CPC.devices.serial;
  staged.enabled = true;
  staged.baud_rate = 19200;
  ASSERT_TRUE(koncpc_save_live_configuration(cfg.string(), &staged));
  koncpc_capture_config_intent();

  // ...and then anything at all writes the config again.
  ASSERT_TRUE(koncpc_save_configuration_preserving_intent());

  config::Config saved;
  saved.parseFile(cfg.string());
  EXPECT_EQ(1, saved.getIntValue("peripheral", "serial_enabled", -1))
      << "the write-back overwrote the deliberate save with the live config";
  EXPECT_EQ(19200, saved.getIntValue("peripheral", "serial_baud", -1));

  g_serial_interface.set_config(saved_live);
  g_cfg_intent_serial = saved_intent;
  g_config_loaded = saved_loaded;
  CPC = saved_cpc;
}

// The emulation, render and IPC threads read these fields while the file is
// written, so the save must not put other values in them even for a moment.
TEST_F(ConfigLookupTest, ASaveWritesTheIntentWithoutTouchingTheLiveValues) {
  auto const cfg = root_ / "xdg" / "koncepcja" / "koncepcja.cfg";
  write_file(cfg, "[system]\nprinter=1\n[video]\nscr_window=1\n");
  t_CPC const saved_cpc = CPC;
  t_CPC live;
  loadConfiguration(live, cfg.string());
  live.printer = 0;     // printer_start() failed
  live.scr_window = 0;  // a live fullscreen toggle

  ConfigIntent const intent{1, 1};
  ASSERT_TRUE(saveConfiguration(live, cfg.string(), &intent));
  EXPECT_EQ(0u, live.printer);
  EXPECT_EQ(0u, live.scr_window);
  config::Config saved;
  saved.parseFile(cfg.string());
  EXPECT_EQ(1, saved.getIntValue("system", "printer", -1));
  EXPECT_EQ(1, saved.getIntValue("video", "scr_window", -1));
  CPC = saved_cpc;
}

TEST_F(ConfigLookupTest, TheIntentSaveNeverChangesTheLiveConfiguration) {
  auto const cfg = root_ / "xdg" / "koncepcja" / "koncepcja.cfg";
  write_file(cfg, "[video]\nscr_window=1\n");
  t_CPC const saved_cpc = CPC;
  bool const saved_loaded = g_config_loaded;
  loadConfiguration(CPC, cfg.string());
  g_config_loaded = true;
  koncpc_capture_config_intent();
  CPC.scr_window = 0;

  std::atomic<bool> done{false};
  std::atomic<int> seen{0};
  std::thread watcher([&] {
    const volatile unsigned int& window = CPC.scr_window;
    while (!done.load()) {
      if (window != 0) ++seen;
    }
  });
  for (int i = 0; i < 20; ++i) {
    EXPECT_TRUE(koncpc_save_configuration_preserving_intent());
  }
  done.store(true);
  watcher.join();
  EXPECT_EQ(0, seen.load());
  g_config_loaded = saved_loaded;
  CPC = saved_cpc;
}

// Settings edits CPC in place. A disc loaded while it is open must not write
// those edits: Cancel takes them back.
TEST_F(ConfigLookupTest, ADiscLoadedBesideOpenSettingsDoesNotSaveTheEdits) {
  auto const cfg = root_ / "xdg" / "koncepcja" / "koncepcja.cfg";
  write_file(cfg, "[system]\nmodel=2\n");
  ASSERT_EQ(cfg, std::filesystem::path(getConfigurationFilename()));

  t_CPC const saved_cpc = CPC;
  bool const saved_loaded = g_config_loaded;
  bool const saved_options = imgui_state.show_options;
  SerialConfig const saved_intent = g_cfg_intent_serial;
  loadConfiguration(CPC, cfg.string());
  g_config_loaded = true;
  koncpc_capture_config_intent();

  auto const model_on_disk = [&] {
    config::Config on_disk;
    on_disk.parseFile(cfg.string());
    return on_disk.getIntValue("system", "model", -1);
  };
  imgui_state.show_options = true;
  CPC.model = 0;
  koncpc_mru_push(CPC.mru_disks, "/games/game.dsk");
  EXPECT_EQ(2, model_on_disk());
  EXPECT_EQ("/games/game.dsk", CPC.mru_disks.front());

  // Cancel puts the settings back, closes the window and writes the list.
  CPC.model = 2;
  imgui_state.show_options = false;
  koncpc_mru_save_deferred();
  config::Config on_disk;
  on_disk.parseFile(cfg.string());
  EXPECT_EQ(2, on_disk.getIntValue("system", "model", -1));
  EXPECT_EQ("/games/game.dsk",
            on_disk.getStringValue("file", "mru_disk_00", ""));

  // Nothing left over: a second call leaves the file alone.
  write_file(cfg, "[system]\nmodel=1\n");
  koncpc_mru_save_deferred();
  EXPECT_EQ(1, model_on_disk());

  g_cfg_intent_serial = saved_intent;
  imgui_state.show_options = saved_options;
  g_config_loaded = saved_loaded;
  CPC = saved_cpc;
}

// A session started with `-c FILE` for a file that does not exist yet.
class ConfigNamedNewFileTest : public ConfigLookupTest {
 protected:
  void SetUp() override {
    ConfigLookupTest::SetUp();
    saved_named_ = args.cfgFilePath;
    saved_cpc_ = CPC;
    saved_loaded_ = g_config_loaded;
    saved_intent_ = g_cfg_intent_serial;
  }
  void TearDown() override {
    args.cfgFilePath = saved_named_;
    loadConfiguration(CPC, "");  // the baseline and the file of no session
    CPC = saved_cpc_;
    g_config_loaded = saved_loaded_;
    g_cfg_intent_serial = saved_intent_;
    ConfigLookupTest::TearDown();
  }
  // What koncpc_main() does with `-c named` when `found` is what it read.
  void start(const std::filesystem::path& named, const std::string& found) {
    args.cfgFilePath = named.string();
    loadConfiguration(CPC, found);
    g_config_loaded = true;
    koncpc_capture_config_intent();
  }
  static int saved_model(const std::filesystem::path& file) {
    config::Config saved;
    saved.parseFile(file.string());
    return saved.getIntValue("system", "model", -1);
  }

  std::string saved_named_;
  t_CPC saved_cpc_;
  bool saved_loaded_ = false;
  SerialConfig saved_intent_;
};

TEST_F(ConfigNamedNewFileTest, TheProfileConfigIsReadAndNotWritten) {
  auto const profile = root_ / "xdg" / "koncepcja" / "koncepcja.cfg";
  auto const named = root_ / "cwd" / "new.cfg";
  const char* const text = "# mine\n[system]\nmodel=1\n";
  write_file(profile, text);
  start(named, profile.string());
  ASSERT_EQ(1u, CPC.model);

  CPC.model = 0;
  ASSERT_TRUE(koncpc_save_configuration_preserving_intent());
  EXPECT_EQ(0, saved_model(named));
  EXPECT_EQ(named, std::filesystem::path(koncpc_config_file()));
  std::ifstream in(profile);
  std::string const kept((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());
  EXPECT_EQ(text, kept);
}

// The next session reads the paths in it against the folder it is started
// from, not the one that this session's configuration set.
TEST_F(ConfigNamedNewFileTest, TheCopyNamesTheFoldersThisSessionUses) {
  namespace fs = std::filesystem;
  auto const profile = root_ / "xdg" / "koncepcja" / "koncepcja.cfg";
  auto const named = root_ / "cwd" / "new.cfg";
  std::string const absolute = (root_ / "discs").string();
  write_file(
      profile,
      ("# mine\n[system]\nresources_path=../Resources/resources\n"
       "[file]\ndsk_path=" +
       absolute + "\n[rom]\nrom_path=../Resources/rom\nslot07=amsdos.rom\n")
          .c_str());
  start(named, profile.string());
  ASSERT_TRUE(koncpc_save_configuration_preserving_intent());

  config::Config saved;
  saved.parseFile(named.string());
  EXPECT_EQ(fs::current_path() / "../Resources/rom",
            fs::path(saved.getStringValue("rom", "rom_path", "")));
  EXPECT_EQ(fs::current_path() / "../Resources/resources",
            fs::path(saved.getStringValue("system", "resources_path", "")));
  EXPECT_EQ(absolute, saved.getStringValue("file", "dsk_path", ""));
  EXPECT_EQ("amsdos.rom", saved.getStringValue("rom", "slot07", ""));

  // A second save of the session leaves them alone.
  ASSERT_TRUE(koncpc_save_configuration_preserving_intent());
  config::Config again;
  again.parseFile(named.string());
  EXPECT_EQ(saved.getStringValue("rom", "rom_path", ""),
            again.getStringValue("rom", "rom_path", ""));
}

TEST_F(ConfigNamedNewFileTest, ItIsMadeWithItsFolderWhenNoConfigWasRead) {
  auto const named = root_ / "missing" / "dir" / "new.cfg";
  start(named, "");
  EXPECT_EQ(named, std::filesystem::path(koncpc_config_save_target("")));

  CPC.model = 1;
  ASSERT_TRUE(koncpc_save_configuration_preserving_intent());
  EXPECT_EQ(1, saved_model(named));
  EXPECT_EQ(named, std::filesystem::path(koncpc_config_file()));
}

// Options saves to the file the lookup finds, which here is none.
TEST_F(ConfigNamedNewFileTest, OptionsSaveMakesItToo) {
  auto const named = root_ / "missing" / "new.cfg";
  start(named, "");
  CPC.model = 1;
  ASSERT_TRUE(koncpc_save_live_configuration(""));
  EXPECT_EQ(1, saved_model(named));
}

// A session without -c whose configuration cannot take a save:
// /etc/koncepcja.cfg of an installed .deb, or none at all in the AppImage
// (beads-1z7a).
class ConfigNotWritableTest : public ConfigNamedNewFileTest {
 protected:
  void SetUp() override {
    ConfigNamedNewFileTest::SetUp();
    saved_overrides_ = args.cfgOverrides;
  }
  void TearDown() override {
    args.cfgOverrides = saved_overrides_;
    // Windows does not delete a read-only file.
    for (const auto& file : read_only_) {
      std::error_code ec;
      std::filesystem::permissions(file, std::filesystem::perms::owner_write,
                                   std::filesystem::perm_options::add, ec);
    }
    ConfigNamedNewFileTest::TearDown();
  }
  // False when this user writes to a read-only file all the same (root).
  bool make_read_only(const std::filesystem::path& file) {
    namespace fs = std::filesystem;
    fs::permissions(file,
                    fs::perms::owner_write | fs::perms::group_write |
                        fs::perms::others_write,
                    fs::perm_options::remove);
    read_only_.push_back(file);
    return access(file.string().c_str(), W_OK) != 0;
  }
  static std::string text_of(const std::filesystem::path& file) {
    std::ifstream in(file);
    return {std::istreambuf_iterator<char>(in),
            std::istreambuf_iterator<char>()};
  }
  std::filesystem::path profile() const {
#ifdef _WIN32
    return root_ / "appdata" / "konCePCja" / "koncepcja.cfg";
#else
    return root_ / "xdg" / "koncepcja" / "koncepcja.cfg";
#endif
  }

  SavedEnv appdir_{"APPDIR"};
  std::vector<std::filesystem::path> read_only_;
  config::ConfigMap saved_overrides_;
};

TEST_F(ConfigNotWritableTest, AReadOnlyConfigIsSavedToTheProfile) {
  auto const loaded = root_ / "cwd" / "koncepcja.cfg";
  const char* const text =
      "# system\n[system]\nmodel=1\n[rom]\nrom_path=./rom\n";
  write_file(loaded, text);
  if (!make_read_only(loaded)) GTEST_SKIP() << "this user writes to any file";
  start("", loaded.string());

  CPC.model = 0;
  ASSERT_TRUE(koncpc_save_configuration_preserving_intent());
  EXPECT_EQ(text, text_of(loaded));
  EXPECT_EQ(0, saved_model(profile()));
  EXPECT_EQ(0u, text_of(profile()).find("# system\n")) << "not a copy";
  EXPECT_EQ(profile(), std::filesystem::path(koncpc_config_file()));

  // The next session reads the profile, from any folder.
  expect_found(profile());
  config::Config saved;
  saved.parseFile(profile().string());
  EXPECT_EQ(std::filesystem::current_path() / "rom",
            std::filesystem::path(saved.getStringValue("rom", "rom_path", ""))
                .lexically_normal());

  // The rest of the session saves there too: the copy is not read-only.
  CPC.model = 2;
  ASSERT_TRUE(koncpc_save_configuration_preserving_intent());
  EXPECT_EQ(2, saved_model(profile()));
}

// Another start in that folder reads it again; it is not the user's profile.
TEST_F(ConfigNotWritableTest, OnlyAnAskedForSaveMovesAFileOfSomeFolder) {
  auto const loaded = root_ / "cwd" / "koncepcja.cfg";
  write_file(loaded, "[system]\nmodel=1\n[rom]\nrom_path=./rom\n");
  if (!make_read_only(loaded)) GTEST_SKIP() << "this user writes to any file";
  start("", loaded.string());
  CPC.model = 0;
  testing::internal::CaptureStderr();
  EXPECT_FALSE(koncpc_autosave_configuration());
  EXPECT_FALSE(koncpc_autosave_configuration());
  std::string const log = testing::internal::GetCapturedStderr();
  size_t const said = log.find("cannot be written");
  EXPECT_NE(std::string::npos, said) << log;
  EXPECT_EQ(std::string::npos, log.find("cannot be written", said + 1)) << log;
  EXPECT_FALSE(std::filesystem::exists(profile()));

  // Settings Save, and from then on the automatic ones follow.
  ASSERT_TRUE(koncpc_save_live_configuration(koncpc_config_file()));
  EXPECT_EQ(0, saved_model(profile()));
  CPC.model = 2;
  EXPECT_TRUE(koncpc_autosave_configuration());
  EXPECT_EQ(2, saved_model(profile()));
}

TEST_F(ConfigNotWritableTest, WithNoConfigAnAutomaticSaveMakesTheProfile) {
  start("", "");
  CPC.model = 1;
  EXPECT_TRUE(koncpc_autosave_configuration());
  EXPECT_EQ(1, saved_model(profile()));
}

// A piece of the file would outrank the whole one on the next start.
TEST_F(ConfigNotWritableTest, ACopyThatFailsLeavesNothing) {
  if (!ScopedFileSizeLimit::supported()) GTEST_SKIP() << "no file size limit";
  auto const loaded = root_ / "cwd" / "koncepcja.cfg";
  write_file(loaded,
             ("[system]\nmodel=1\n#" + std::string(40000, 'x') + "\n").c_str());
  if (!make_read_only(loaded)) GTEST_SKIP() << "this user writes to any file";
  start("", loaded.string());
  bool saved = true;
  {
    const ScopedFileSizeLimit full(4096);
    ASSERT_TRUE(full.active());
    saved = koncpc_save_configuration_preserving_intent();
  }
  EXPECT_FALSE(saved);
  EXPECT_TRUE(std::filesystem::is_empty(profile().parent_path()));
  EXPECT_EQ(loaded, std::filesystem::path(koncpc_config_file()));

  ASSERT_TRUE(koncpc_save_configuration_preserving_intent());
  EXPECT_GT(text_of(profile()).size(), 40000U);
}

// The folders worked out from the one the program was started in are not the
// user's choice: the next start works them out again.
TEST_F(ConfigNotWritableTest, WithNoConfigTheLaunchFolderIsNotSaved) {
  start("", "");
  std::string const discs = (root_ / "discs").string();
  CPC.dsk_path = discs;
  ASSERT_TRUE(koncpc_save_configuration_preserving_intent());
  ASSERT_TRUE(koncpc_save_configuration_preserving_intent());
  config::Config saved;
  saved.parseFile(profile().string());
  EXPECT_EQ(discs, saved.getStringValue("file", "dsk_path", ""));
  for (const char* key :
       {"snap_path", "sdump_dir", "printer_file", "tape_path", "cart_path"}) {
    EXPECT_EQ("", saved.getStringValue("file", key, "")) << key;
  }
  EXPECT_EQ("", saved.getStringValue("rom", "rom_path", ""));
  EXPECT_EQ("", saved.getStringValue("system", "resources_path", ""));
}

// A saved launch folder would hold every later start to it, also when that
// start read a file which lacks the key.
TEST_F(ConfigNotWritableTest, NoSessionSavesTheFolderItWasStartedIn) {
  const auto session = [&](const char* folder, const std::string& found) {
    snprintf(chAppPath, sizeof(chAppPath), "%s",
             (root_ / folder).string().c_str());
    start("", found);
    EXPECT_EQ(std::string(chAppPath) + "/snap/", CPC.snap_path);
    EXPECT_EQ(std::string(chAppPath) + "/rom/", CPC.rom_path);
  };
  const auto save = [&] {
    EXPECT_TRUE(koncpc_save_configuration_preserving_intent());
    std::string const text = text_of(profile());
    for (const char* folder : {"launch-1", "launch-2", "launch-3"}) {
      EXPECT_EQ(std::string::npos, text.find(folder)) << text;
    }
  };
  const auto saved_discs = [&] {
    config::Config saved;
    saved.parseFile(profile().string());
    return saved.getStringValue("file", "dsk_path", "");
  };
  session("launch-1", "");
  save();

  session("launch-2", profile().string());
  std::string const discs = (root_ / "discs").string();
  // Changed and set back before any save: still no setting.
  std::string const by_default = CPC.dsk_path;
  CPC.dsk_path = discs;
  CPC.dsk_path = by_default;
  save();
  EXPECT_EQ("", saved_discs());
  CPC.dsk_path = discs;
  save();
  EXPECT_EQ(discs, saved_discs());

  session("launch-3", profile().string());
  EXPECT_EQ(discs, CPC.dsk_path);
  save();
  EXPECT_EQ(discs, saved_discs());
}

// Set back after it was saved, the folder is one the user picked. A key added
// to the file by hand while the program ran is the user's too.
TEST_F(ConfigNotWritableTest, ASavedFolderCanBeSetBackAndAHandEditStays) {
  write_file(profile(), "[system]\nmodel=1\n");
  start("", profile().string());
  std::string const by_default = CPC.dsk_path;
  CPC.dsk_path = (root_ / "discs").string();
  ASSERT_TRUE(koncpc_save_configuration_preserving_intent());
  CPC.dsk_path = by_default;
  write_file(profile(),
             (text_of(profile()) + "\n[file]\ntape_path=/mine\n").c_str());
  ASSERT_TRUE(koncpc_save_configuration_preserving_intent());
  config::Config saved;
  saved.parseFile(profile().string());
  EXPECT_EQ(by_default, saved.getStringValue("file", "dsk_path", ""));
  EXPECT_EQ("/mine", saved.getStringValue("file", "tape_path", ""));
}

// Looking the file up again could find the one beside the program, and go to
// its folder.
TEST_F(ConfigNotWritableTest, ASaveStaysInTheWorkingFolder) {
  auto const loaded = root_ / "home" / "mine.cfg";
  write_file(loaded, "[system]\nmodel=1\n");
  write_file(root_ / "program" / "koncepcja.cfg", "[system]\nmodel=0\n");
  binPath = root_ / "program";
  start("", loaded.string());
  std::filesystem::current_path(root_ / "home");
  auto const before = std::filesystem::current_path();
  ASSERT_TRUE(koncpc_save_live_configuration(koncpc_config_file()));
  EXPECT_EQ(loaded, std::filesystem::path(koncpc_config_file()));
  EXPECT_EQ(before, std::filesystem::current_path());
}

TEST_F(ConfigNotWritableTest, AnotherSessionMadeTheProfileFirst) {
  start("", "");
  write_file(profile(), "[system]\nmodel=1\n");
  CPC.model = 2;
  EXPECT_FALSE(koncpc_autosave_configuration());
  EXPECT_EQ(1, saved_model(profile()));
  EXPECT_TRUE(koncpc_config_file().empty());
  ASSERT_TRUE(koncpc_save_configuration_preserving_intent());
  EXPECT_EQ(2, saved_model(profile()));
  EXPECT_EQ(profile(), std::filesystem::path(koncpc_config_file()));
}

TEST_F(ConfigNotWritableTest, FailedFirstSaveDoesNotPublishAMissingProfile) {
  start("", "");
  const auto parent = profile().parent_path();
  write_file(parent, "not a directory");
  EXPECT_FALSE(koncpc_save_configuration_preserving_intent());
  EXPECT_TRUE(koncpc_config_file().empty());
  std::filesystem::remove(parent);
  ASSERT_TRUE(koncpc_save_configuration_preserving_intent());
  EXPECT_EQ(profile(), std::filesystem::path(koncpc_config_file()));
}

TEST_F(ConfigNotWritableTest, WithNoConfigTheProfileIsMade) {
  start("", "");
  CPC.model = 1;
  ASSERT_TRUE(koncpc_save_configuration_preserving_intent());
  EXPECT_EQ(1, saved_model(profile()));
  EXPECT_EQ(profile(), std::filesystem::path(koncpc_config_file()));
  expect_found(profile());
}

// Options saves to the file the lookup finds, which here is none.
TEST_F(ConfigNotWritableTest, OptionsSaveMakesTheProfileToo) {
  start("", "");
  CPC.model = 1;
  ASSERT_TRUE(koncpc_save_live_configuration(""));
  EXPECT_EQ(1, saved_model(profile()));
}

// AppRun names the mounted folders with -O: they are another folder on the
// next launch, and so is that of a ROM picked from them.
TEST_F(ConfigNotWritableTest, AnAppImagesMountPointIsNotSaved) {
  auto const mount = root_ / "mount_abc";
  std::filesystem::create_directories(mount / "rom");
  args.cfgOverrides["rom"]["rom_path"] = (mount / "rom").string();
  args.cfgOverrides["system"]["resources_path"] =
      (mount / "resources").string();
  set_env("APPDIR", mount.string());
  start("", "");
  CPC.rom_file[5] = (mount / "rom" / "picked.rom").string();
  CPC.rom_file[6] = (root_ / "mine.rom").string();
  ASSERT_TRUE(koncpc_save_configuration_preserving_intent());

  EXPECT_EQ(std::string::npos, text_of(profile()).find("mount_abc"));
  // With a ROM folder of the user's own, the name alone would name a file in
  // that one.
  EXPECT_EQ(CPC.rom_file[5],
            config_rom_slot_value(CPC.rom_file[5], (root_ / "home").string(),
                                  mount.string().c_str()));
  std::string const own = (root_ / "home" / "own.rom").string();
  EXPECT_EQ(own, config_rom_slot_value(own, (root_ / "home").string(),
                                       mount.string().c_str()));
  config::Config saved;
  saved.parseFile(profile().string());
  EXPECT_EQ("picked.rom", saved.getStringValue("rom", "slot05", ""));
  EXPECT_EQ((root_ / "mine.rom").string(),
            saved.getStringValue("rom", "slot06", ""));
}

TEST_F(ConfigNotWritableTest, AWritableConfigStaysTheTarget) {
  auto const loaded = root_ / "cwd" / "koncepcja.cfg";
  write_file(loaded, "[system]\nmodel=1\n");
  start("", loaded.string());
  CPC.model = 0;
  ASSERT_TRUE(koncpc_save_configuration_preserving_intent());
  EXPECT_EQ(0, saved_model(loaded));
  EXPECT_FALSE(std::filesystem::exists(profile()));

  // Also when it was deleted since: the save makes it again.
  std::filesystem::remove(loaded);
  ASSERT_TRUE(koncpc_save_configuration_preserving_intent());
  EXPECT_TRUE(std::filesystem::exists(loaded));
  EXPECT_FALSE(std::filesystem::exists(profile()));
}

TEST_F(ConfigNotWritableTest, AReadOnlyFileNamedWithCIsNotRedirected) {
  auto const named = root_ / "cwd" / "mine.cfg";
  write_file(named, "[system]\nmodel=1\n");
  if (!make_read_only(named)) GTEST_SKIP() << "this user writes to any file";
  start(named, named.string());
  EXPECT_EQ(named.string(), koncpc_config_save_target(named.string()));
  EXPECT_FALSE(koncpc_save_configuration_preserving_intent());
  EXPECT_FALSE(std::filesystem::exists(profile()));
}

TEST_F(ConfigNotWritableTest, AReadOnlyProfileReportsTheFailure) {
  write_file(profile(), "[system]\nmodel=1\n");
  if (!make_read_only(profile()))
    GTEST_SKIP() << "this user writes to any file";
  start("", profile().string());
  CPC.model = 0;
  EXPECT_FALSE(koncpc_save_configuration_preserving_intent());
  EXPECT_EQ(1, saved_model(profile()));
}

#ifdef _WIN32
// It is read before the profile in %APPDATA%: a copy there would be ignored.
TEST_F(ConfigNotWritableTest, AReadOnlyFileUnderHomeReportsTheFailure) {
  auto const loaded = root_ / "home" / ".koncepcja.cfg";
  write_file(loaded, "[system]\nmodel=1\n");
  ASSERT_TRUE(make_read_only(loaded));
  start("", loaded.string());
  EXPECT_FALSE(koncpc_save_configuration_preserving_intent());
  EXPECT_FALSE(std::filesystem::exists(profile()));
}
#endif

TEST_F(ConfigNotWritableTest, AFailedLayoutCopyCanBeRetried) {
  const auto dir = root_ / "cwd";
  const auto cfg = dir / "koncepcja.cfg";
  write_file(cfg, "[system]\nmodel=1\n");
  write_file(dir / "layouts" / "mine.ini", "mine");
  if (!make_read_only(cfg)) GTEST_SKIP() << "this user writes to any file";
  const auto layouts = profile().parent_path() / "layouts";
  write_file(layouts, "blocked");
  start("", cfg.string());
  EXPECT_EQ(cfg, std::filesystem::path(koncpc_config_sidecar_file()));
  EXPECT_FALSE(koncpc_save_configuration_preserving_intent());
  EXPECT_FALSE(std::filesystem::exists(profile()));
  EXPECT_EQ("blocked", text_of(layouts));
  std::filesystem::remove(layouts);
  start("", getConfigurationFilename());
  ASSERT_TRUE(koncpc_save_configuration_preserving_intent());
  EXPECT_EQ("mine", text_of(layouts / "mine.ini"));
  EXPECT_EQ("mine", text_of(dir / "layouts" / "mine.ini"));
  expect_found(profile());
}

// The window layouts follow, as the user's own files.
TEST_F(ConfigNotWritableTest, TheSidecarsFollowAndAreWritable) {
  auto const dir = root_ / "cwd";
  write_file(dir / "koncepcja.cfg", "[system]\nmodel=1\n");
  write_file(dir / "imgui.ini", "layout");
  std::filesystem::create_directories(dir / "layouts");
  write_file(dir / "layouts" / "a.ini", "mine");
  if (!make_read_only(dir / "koncepcja.cfg"))
    GTEST_SKIP() << "this user writes to any file";
  make_read_only(dir / "imgui.ini");
  make_read_only(dir / "layouts" / "a.ini");

  auto const beside = profile().parent_path();
  EXPECT_EQ(profile(), std::filesystem::path(koncpc_config_sidecar_file()));
  EXPECT_EQ("layout", text_of(beside / "imgui.ini"));
  EXPECT_EQ("mine", text_of(beside / "layouts" / "a.ini"));
  std::ofstream ini(beside / "imgui.ini", std::ios::app);
  std::ofstream layout(beside / "layouts" / "a.ini", std::ios::app);
  EXPECT_TRUE(ini.is_open());
  EXPECT_TRUE(layout.is_open());
}

// A hand-edited value outside its range is the default, not a wrapped or
// endless one.
TEST_F(ConfigurationTest, ValuesOutOfRangeReadAsTheirDefaults) {
  std::ofstream(getTmpFilename(0))
      << "[system]\nboot_time=-1\njoystick_menu_button=-4\n"
         "joystick_vkeyboard_button=1000\n[video]\nscr_scale=9\n";
  t_CPC CPC;
  loadConfiguration(CPC, getTmpFilename(0));
  EXPECT_EQ(5u, CPC.boot_time);
  EXPECT_EQ(8u, CPC.joystick_menu_button);
  EXPECT_EQ(9u, CPC.joystick_vkeyboard_button);
  EXPECT_EQ(1u, CPC.scr_scale);

  std::ofstream(getTmpFilename(0))
      << "[system]\nboot_time=42\njoystick_menu_button=0\n"
         "[video]\nscr_scale=0\n";
  loadConfiguration(CPC, getTmpFilename(0));
  EXPECT_EQ(42u, CPC.boot_time);
  EXPECT_GT(CPC.joystick_menu_button, 255u) << "0 is no button";
  EXPECT_EQ(0u, CPC.scr_scale);
}

TEST_F(ConfigurationTest, theTextSizeIsReadBackAndKeptInRange) {
  t_CPC cpc;
  loadConfiguration(cpc, getTmpFilename(0));
  EXPECT_EQ(100u, cpc.ui_text_size);
  cpc.ui_text_size = 150;
  ASSERT_TRUE(saveConfiguration(cpc, getTmpFilename(0)));
  t_CPC again;
  loadConfiguration(again, getTmpFilename(0));
  EXPECT_EQ(150u, again.ui_text_size);
  cpc.ui_text_size = 900;
  ASSERT_TRUE(saveConfiguration(cpc, getTmpFilename(0)));
  loadConfiguration(again, getTmpFilename(0));
  EXPECT_EQ(200u, again.ui_text_size);
}

// The baseline advances to what was actually persisted — only after a save
// that succeeded.  Advancing it on a failed save would make the change look
// 'unchanged' to the next save, which would then leave the file's old value.
TEST_F(ConfigurationTest, aFailedSaveDoesNotAdvanceTheBaseline) {
  {
    std::ofstream f(getTmpFilename(0));
    f << "[system]\nmodel=2\n";
  }
  t_CPC CPC;
  loadConfiguration(CPC, getTmpFilename(0));
  ASSERT_EQ(2, CPC.model);

  CPC.model = 3;
  std::filesystem::path const nowhere = std::filesystem::temp_directory_path() /
                                        "koncepcja-no-such-dir" /
                                        "koncepcja.cfg";
  ASSERT_FALSE(saveConfiguration(CPC, nowhere.string()));
  ASSERT_TRUE(saveConfiguration(CPC, getTmpFilename(0)));

  config::Config saved;
  saved.parseFile(getTmpFilename(0));
  EXPECT_EQ(3, saved.getIntValue("system", "model", -1))
      << "the failed save must not have made the change look 'unchanged'";
}

TEST_F(ConfigurationTest, changeSaveRevertSavePersistsTheRevert) {
  {
    std::ofstream f(getTmpFilename(0));
    f << "[system]\nmodel=2\n";
  }
  t_CPC CPC;
  loadConfiguration(CPC, getTmpFilename(0));
  ASSERT_EQ(2, CPC.model);

  CPC.model = 3;
  ASSERT_TRUE(saveConfiguration(CPC, getTmpFilename(0)));
  CPC.model = 2;
  ASSERT_TRUE(saveConfiguration(CPC, getTmpFilename(0)));

  config::Config saved;
  saved.parseFile(getTmpFilename(0));
  EXPECT_EQ(2, saved.getIntValue("system", "model", -1))
      << "the revert to the loaded value was mistaken for 'unchanged' and lost";
}

// The baseline guard skips only a key whose live value still EQUALS the loaded
// one. A live fullscreen toggle flips scr_window, so it is kept out of the
// file solely by koncpc_save_configuration_preserving_intent() swapping the
// load-time intent back in before the save. Pin that contract: with the swap
// the file keeps 1; without it the toggle persists.
TEST_F(ConfigurationTest,
       liveFullscreenToggleIsKeptOutOfTheFileOnlyByTheIntentSwap) {
  {
    std::ofstream f(getTmpFilename(0));
    f << "[video]\nscr_window=1\n";
  }
  t_CPC CPC;
  loadConfiguration(CPC, getTmpFilename(0));
  ASSERT_EQ(1u, CPC.scr_window);
  unsigned int const intent = CPC.scr_window;

  CPC.scr_window = 0;  // a live fullscreen toggle
  // What the preserving-intent wrapper does around the save:
  CPC.scr_window = intent;
  ASSERT_TRUE(saveConfiguration(CPC, getTmpFilename(0)));
  CPC.scr_window = 0;
  {
    config::Config saved;
    saved.parseFile(getTmpFilename(0));
    EXPECT_EQ(1, saved.getIntValue("video", "scr_window", -1));
  }

  // Without the swap the baseline guard alone does NOT protect it.
  ASSERT_TRUE(saveConfiguration(CPC, getTmpFilename(0)));
  config::Config saved;
  saved.parseFile(getTmpFilename(0));
  EXPECT_EQ(0, saved.getIntValue("video", "scr_window", -1));
}

TEST_F(ConfigurationTest, keysWithoutOverridesSaveExactlyAsBefore) {
  configuration_.parseString("[system]\nmodel=2\n");
  config::ConfigMap overrides;
  overrides["peripheral"]["m4board"] = "1";  // unrelated key
  configuration_.setOverrides(overrides);

  configuration_.setIntValue("system", "model", 3);
  std::ostringstream oss;
  configuration_.toStream(oss);
  EXPECT_NE(oss.str().find("model=3"), std::string::npos) << oss.str();
}

// A line break in a value would come back as settings of its own.
TEST_F(ConfigurationTest, aValueOfMoreThanOneLineIsNotSaved) {
  configuration_.parseString("[file]\ndrvA_path=/discs\n");
  configuration_.setStringValue("file", "drvA_path", "/x\n[system]\nmodel=1");
  configuration_.setStringValue("file", "drvB_path", std::string("/y\0z", 4));
  std::ostringstream oss;
  configuration_.toStream(oss);
  EXPECT_EQ("[file]\ndrvA_path=/discs\n", oss.str());
}

TEST_F(ConfigurationTest, toStreamDumpsConfig) {
  std::string config = "[system]\nmodel=1\n";
  configuration_.parseString(config);

  std::ostringstream oss;
  configuration_.toStream(oss);

  ASSERT_EQ(config, oss.str());
}

TEST_F(ConfigurationTest, parseDiskFormatValid2sides4sectors) {
  std::string diskFormat("DSK format label,42,2,4,1,82,229,1,2,3,4,5,6,7,8");

  auto df = parseDiskFormat(diskFormat);
  auto dfString = serializeDiskFormat(df);

  ASSERT_EQ("DSK format label", df.label);
  ASSERT_EQ(42, df.tracks);
  ASSERT_EQ(2, df.sides);
  ASSERT_EQ(4, df.sectors);
  ASSERT_EQ(1, df.sector_size);
  ASSERT_EQ(82, df.gap3_length);
  ASSERT_EQ(229, df.filler_byte);
  ASSERT_EQ(1, df.sector_ids[0][0]);
  ASSERT_EQ(2, df.sector_ids[0][1]);
  ASSERT_EQ(3, df.sector_ids[0][2]);
  ASSERT_EQ(4, df.sector_ids[0][3]);
  ASSERT_EQ(5, df.sector_ids[1][0]);
  ASSERT_EQ(6, df.sector_ids[1][1]);
  ASSERT_EQ(7, df.sector_ids[1][2]);
  ASSERT_EQ(8, df.sector_ids[1][3]);
  ASSERT_EQ(diskFormat, dfString);
}

TEST_F(ConfigurationTest, parseDiskFormatValid1side5sectors) {
  std::string diskFormat("DSK format label,17,1,5,2,31,119,1,2,3,4,5");

  auto df = parseDiskFormat(diskFormat);
  auto dfString = serializeDiskFormat(df);

  ASSERT_EQ("DSK format label", df.label);
  ASSERT_EQ(17, df.tracks);
  ASSERT_EQ(1, df.sides);
  ASSERT_EQ(5, df.sectors);
  ASSERT_EQ(2, df.sector_size);
  ASSERT_EQ(31, df.gap3_length);
  ASSERT_EQ(119, df.filler_byte);
  ASSERT_EQ(1, df.sector_ids[0][0]);
  ASSERT_EQ(2, df.sector_ids[0][1]);
  ASSERT_EQ(3, df.sector_ids[0][2]);
  ASSERT_EQ(4, df.sector_ids[0][3]);
  ASSERT_EQ(5, df.sector_ids[0][4]);
  ASSERT_EQ(diskFormat, dfString);
}

// TODO(cpitrat): Clarify why it behaves like this.
// This test validates existing behaviour. The reason why missing sector is
// accepted and why its default value is the sector's index + 1 is a mystery to
// me.
TEST_F(ConfigurationTest, parseDiskFormatValidMissingSectors) {
  std::string diskFormat("DSK format label,17,2,4,2,31,119,9,10");

  auto df = parseDiskFormat(diskFormat);
  auto dfString = serializeDiskFormat(df);

  ASSERT_EQ("DSK format label", df.label);
  ASSERT_EQ(17, df.tracks);
  ASSERT_EQ(2, df.sides);
  ASSERT_EQ(4, df.sectors);
  ASSERT_EQ(2, df.sector_size);
  ASSERT_EQ(31, df.gap3_length);
  ASSERT_EQ(119, df.filler_byte);
  ASSERT_EQ(9, df.sector_ids[0][0]);
  ASSERT_EQ(10, df.sector_ids[0][1]);
  ASSERT_EQ(3, df.sector_ids[0][2]);
  ASSERT_EQ(4, df.sector_ids[0][3]);
  ASSERT_EQ(1, df.sector_ids[1][0]);
  ASSERT_EQ(2, df.sector_ids[1][1]);
  ASSERT_EQ(3, df.sector_ids[1][2]);
  ASSERT_EQ(4, df.sector_ids[1][3]);
  ASSERT_EQ(diskFormat + ",3,4,1,2,3,4",
            dfString);  // Description is completed with missing sectors
}
