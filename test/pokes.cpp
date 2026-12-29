#include "pokes.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <string>

namespace {

// Mock memory for testing
static std::map<uint16_t, uint8_t> mock_mem;

void mock_write(uint16_t addr, uint8_t val) { mock_mem[addr] = val; }

uint8_t mock_read(uint16_t addr) {
  auto it = mock_mem.find(addr);
  return (it != mock_mem.end()) ? it->second : 0;
}

class PokesTest : public ::testing::Test {
 protected:
  void SetUp() override {
    mgr.clear();
    mock_mem.clear();
  }
  PokeManager mgr;
};

// --- Parsing tests ---

TEST_F(PokesTest, ParseValidSingleGame) {
  std::string pok =
      "NJet Set Willy\n"
      "MInfinite Lives\n"
      "Z 35899 0 0\n"
      "Y 35900 0 0\n"
      "MNo Nasties\n"
      "Y 34795 195 0\n";

  auto err = mgr.load_from_string(pok);
  EXPECT_EQ(err, "");
  ASSERT_EQ(mgr.games().size(), 1u);
  EXPECT_EQ(mgr.games()[0].title, "Jet Set Willy");
  ASSERT_EQ(mgr.games()[0].pokes.size(), 2u);

  // First poke: Infinite Lives, 2 values
  EXPECT_EQ(mgr.games()[0].pokes[0].description, "Infinite Lives");
  ASSERT_EQ(mgr.games()[0].pokes[0].values.size(), 2u);
  EXPECT_EQ(mgr.games()[0].pokes[0].values[0].address, 35899);
  EXPECT_EQ(mgr.games()[0].pokes[0].values[0].value, 0);
  EXPECT_EQ(mgr.games()[0].pokes[0].values[1].address, 35900);
  EXPECT_EQ(mgr.games()[0].pokes[0].values[1].value, 0);

  // Second poke: No Nasties, 1 value
  EXPECT_EQ(mgr.games()[0].pokes[1].description, "No Nasties");
  ASSERT_EQ(mgr.games()[0].pokes[1].values.size(), 1u);
  EXPECT_EQ(mgr.games()[0].pokes[1].values[0].address, 34795);
  EXPECT_EQ(mgr.games()[0].pokes[1].values[0].value, 195);
}

TEST_F(PokesTest, ParseMultipleGames) {
  std::string pok =
      "NJet Set Willy\n"
      "MInfinite Lives\n"
      "Y 35899 0 0\n"
      "NManic Miner\n"
      "MInfinite Lives\n"
      "Y 35136 0 0\n";

  auto err = mgr.load_from_string(pok);
  EXPECT_EQ(err, "");
  ASSERT_EQ(mgr.games().size(), 2u);
  EXPECT_EQ(mgr.games()[0].title, "Jet Set Willy");
  EXPECT_EQ(mgr.games()[1].title, "Manic Miner");
  ASSERT_EQ(mgr.games()[0].pokes.size(), 1u);
  ASSERT_EQ(mgr.games()[1].pokes.size(), 1u);
}

TEST_F(PokesTest, ParseAskUserValue256) {
  std::string pok =
      "NTest Game\n"
      "MLives\n"
      "Y 1000 256 0\n";

  auto err = mgr.load_from_string(pok);
  EXPECT_EQ(err, "");
  ASSERT_EQ(mgr.games().size(), 1u);
  ASSERT_EQ(mgr.games()[0].pokes[0].values.size(), 1u);
  EXPECT_TRUE(mgr.games()[0].pokes[0].values[0].needs_input);
  EXPECT_EQ(mgr.games()[0].pokes[0].values[0].value, 0);  // default
}

TEST_F(PokesTest, ParseEmptyFileReturnsError) {
  auto err = mgr.load_from_string("");
  EXPECT_NE(err, "");
  EXPECT_EQ(mgr.games().size(), 0u);
}

TEST_F(PokesTest, ParseInvalidMBeforeN) {
  std::string pok =
      "MInfinite Lives\n"
      "Y 1000 0 0\n";
  auto err = mgr.load_from_string(pok);
  EXPECT_NE(err, "");
}

TEST_F(PokesTest, ParseInvalidValueLine) {
  std::string pok =
      "NGame\n"
      "MPoke\n"
      "Y not_a_number\n";
  auto err = mgr.load_from_string(pok);
  EXPECT_NE(err, "");
}

TEST_F(PokesTest, ParseWithWindowsCRLF) {
  std::string pok =
      "NGame\r\n"
      "MPoke\r\n"
      "Y 1000 42 0\r\n";
  auto err = mgr.load_from_string(pok);
  EXPECT_EQ(err, "");
  ASSERT_EQ(mgr.games().size(), 1u);
  EXPECT_EQ(mgr.games()[0].title, "Game");
  EXPECT_EQ(mgr.games()[0].pokes[0].values[0].value, 42);
}

TEST_F(PokesTest, ParseSkipsUnknownPrefixes) {
  // Lines starting with unknown chars should be skipped
  std::string pok =
      "; This is a comment\n"
      "NGame\n"
      "MPoke\n"
      "Y 1000 42 0\n";
  auto err = mgr.load_from_string(pok);
  EXPECT_EQ(err, "");
  ASSERT_EQ(mgr.games().size(), 1u);
}

TEST_F(PokesTest, ParseOriginalValuePreserved) {
  std::string pok =
      "NGame\n"
      "MPoke\n"
      "Y 1000 42 99\n";
  auto err = mgr.load_from_string(pok);
  EXPECT_EQ(err, "");
  EXPECT_EQ(mgr.games()[0].pokes[0].values[0].original_value, 99);
}

// --- Apply/Unapply tests ---

TEST_F(PokesTest, ApplyWritesValues) {
  std::string pok =
      "NGame\n"
      "MCheat\n"
      "Z 1000 42 0\n"
      "Y 1001 99 0\n";
  ASSERT_EQ(mgr.load_from_string(pok), "");

  mock_mem[1000] = 10;
  mock_mem[1001] = 20;

  int n = mgr.apply(0, 0, mock_write, mock_read);
  EXPECT_EQ(n, 2);
  EXPECT_EQ(mock_mem[1000], 42);
  EXPECT_EQ(mock_mem[1001], 99);
  EXPECT_TRUE(mgr.games()[0].pokes[0].applied);
}

TEST_F(PokesTest, ApplySavesOriginalValues) {
  std::string pok =
      "NGame\n"
      "MCheat\n"
      "Y 1000 42 0\n";
  ASSERT_EQ(mgr.load_from_string(pok), "");

  mock_mem[1000] = 77;  // current memory value

  int n = mgr.apply(0, 0, mock_write, mock_read);
  EXPECT_EQ(n, 1);
  // original_value should be updated to what was read from memory
  EXPECT_EQ(mgr.games()[0].pokes[0].values[0].original_value, 77);
}

TEST_F(PokesTest, UnapplyRestoresValues) {
  std::string pok =
      "NGame\n"
      "MCheat\n"
      "Z 1000 42 0\n"
      "Y 1001 99 0\n";
  ASSERT_EQ(mgr.load_from_string(pok), "");

  mock_mem[1000] = 10;
  mock_mem[1001] = 20;

  mgr.apply(0, 0, mock_write, mock_read);
  EXPECT_EQ(mock_mem[1000], 42);
  EXPECT_EQ(mock_mem[1001], 99);

  int n = mgr.unapply(0, 0, mock_write);
  EXPECT_EQ(n, 2);
  EXPECT_EQ(mock_mem[1000], 10);  // restored
  EXPECT_EQ(mock_mem[1001], 20);  // restored
  EXPECT_FALSE(mgr.games()[0].pokes[0].applied);
}

TEST_F(PokesTest, UnapplyFailsIfNotApplied) {
  std::string pok =
      "NGame\n"
      "MCheat\n"
      "Y 1000 42 0\n";
  ASSERT_EQ(mgr.load_from_string(pok), "");

  int n = mgr.unapply(0, 0, mock_write);
  EXPECT_EQ(n, -1);
}

TEST_F(PokesTest, ApplyAllAppliesAllPokes) {
  std::string pok =
      "NGame\n"
      "MCheat1\n"
      "Y 1000 42 0\n"
      "MCheat2\n"
      "Z 2000 10 0\n"
      "Y 2001 20 0\n";
  ASSERT_EQ(mgr.load_from_string(pok), "");

  auto const applied = mgr.apply_all(0, mock_write, mock_read);
  EXPECT_EQ(applied.pokes, 2);
  EXPECT_EQ(applied.values, 3);  // 1 + 2 values
  EXPECT_EQ(applied.needing_value, 0);
  EXPECT_EQ(mock_mem[1000], 42);
  EXPECT_EQ(mock_mem[2000], 10);
  EXPECT_EQ(mock_mem[2001], 20);
}

TEST_F(PokesTest, ApplyInvalidIndicesReturnsError) {
  std::string pok =
      "NGame\n"
      "MCheat\n"
      "Y 1000 42 0\n";
  ASSERT_EQ(mgr.load_from_string(pok), "");

  EXPECT_EQ(mgr.apply(99, 0, mock_write, mock_read), -1);
  EXPECT_EQ(mgr.apply(0, 99, mock_write, mock_read), -1);
  EXPECT_EQ(mgr.unapply(99, 0, mock_write), -1);
  EXPECT_EQ(mgr.unapply(0, 99, mock_write), -1);
  EXPECT_EQ(mgr.apply_all(99, mock_write, mock_read).pokes, -1);
}

// --- File loading test ---

TEST_F(PokesTest, LoadFromFile) {
  auto tmp = std::filesystem::temp_directory_path() / "test_pokes.pok";
  {
    std::ofstream f(tmp);
    f << "NTest Game\n"
      << "MInfinite Lives\n"
      << "Y 1000 42 0\n";
  }

  auto err = mgr.load(tmp.string());
  EXPECT_EQ(err, "");
  ASSERT_EQ(mgr.games().size(), 1u);
  EXPECT_EQ(mgr.games()[0].title, "Test Game");

  std::filesystem::remove(tmp);
}

TEST_F(PokesTest, LoadNonexistentFileReturnsError) {
  auto err = mgr.load("/nonexistent/path/file.pok");
  EXPECT_NE(err, "");
}

// --- Clear test ---

TEST_F(PokesTest, ClearRemovesAllGames) {
  std::string pok =
      "NGame\n"
      "MCheat\n"
      "Y 1000 42 0\n";
  ASSERT_EQ(mgr.load_from_string(pok), "");
  ASSERT_EQ(mgr.games().size(), 1u);

  mgr.clear();
  EXPECT_EQ(mgr.games().size(), 0u);
}

// --- List formatting test ---

TEST_F(PokesTest, ListFormatting) {
  std::string pok =
      "NJet Set Willy\n"
      "MInfinite Lives\n"
      "Z 35899 0 0\n"
      "Y 35900 0 0\n"
      "MNo Nasties\n"
      "Y 34795 195 0\n"
      "NManic Miner\n"
      "MSkip Level\n"
      "Z 1000 0 0\n"
      "Y 1001 0 0\n";
  ASSERT_EQ(mgr.load_from_string(pok), "");

  // Verify structure for list formatting
  ASSERT_EQ(mgr.games().size(), 2u);
  EXPECT_EQ(mgr.games()[0].title, "Jet Set Willy");
  ASSERT_EQ(mgr.games()[0].pokes.size(), 2u);
  EXPECT_EQ(mgr.games()[0].pokes[0].description, "Infinite Lives");
  EXPECT_EQ(mgr.games()[0].pokes[0].values.size(), 2u);
  EXPECT_EQ(mgr.games()[0].pokes[1].description, "No Nasties");
  EXPECT_EQ(mgr.games()[0].pokes[1].values.size(), 1u);
  EXPECT_EQ(mgr.games()[1].title, "Manic Miner");
  ASSERT_EQ(mgr.games()[1].pokes.size(), 1u);
  EXPECT_EQ(mgr.games()[1].pokes[0].description, "Skip Level");
  EXPECT_EQ(mgr.games()[1].pokes[0].values.size(), 2u);
}

// --- Z/Y continuation test ---

TEST_F(PokesTest, ZContinuationYTermination) {
  // Z means more values follow, Y means last value
  std::string pok =
      "NGame\n"
      "MBig Cheat\n"
      "Z 1000 1 0\n"
      "Z 1001 2 0\n"
      "Z 1002 3 0\n"
      "Y 1003 4 0\n";
  ASSERT_EQ(mgr.load_from_string(pok), "");
  ASSERT_EQ(mgr.games()[0].pokes[0].values.size(), 4u);
  EXPECT_EQ(mgr.games()[0].pokes[0].values[0].value, 1);
  EXPECT_EQ(mgr.games()[0].pokes[0].values[1].value, 2);
  EXPECT_EQ(mgr.games()[0].pokes[0].values[2].value, 3);
  EXPECT_EQ(mgr.games()[0].pokes[0].values[3].value, 4);
}

TEST_F(PokesTest, DoubleApplyPreservesOriginalValue) {
  std::string pok =
      "NGame\n"
      "MCheat\n"
      "Y 1000 42 0\n";
  ASSERT_EQ(mgr.load_from_string(pok), "");

  mock_mem[1000] = 77;  // original memory value

  // First apply: should succeed and save original_value=77
  int n = mgr.apply(0, 0, mock_write, mock_read);
  EXPECT_EQ(n, 1);
  EXPECT_EQ(mock_mem[1000], 42);
  EXPECT_EQ(mgr.games()[0].pokes[0].values[0].original_value, 77);

  // Second apply: should return 0 (already applied), not overwrite
  // original_value
  n = mgr.apply(0, 0, mock_write, mock_read);
  EXPECT_EQ(n, 0);
  // original_value must still be 77, not 42
  EXPECT_EQ(mgr.games()[0].pokes[0].values[0].original_value, 77);

  // Unapply: should restore original value
  n = mgr.unapply(0, 0, mock_write);
  EXPECT_EQ(n, 1);
  EXPECT_EQ(mock_mem[1000], 77);  // correctly restored
}

// A folder opens as a file on some systems and fails at the first read: an
// error, and the pokes already loaded stay.
TEST_F(PokesTest, LoadingAFolderIsAnErrorAndKeepsTheGames) {
  ASSERT_EQ(mgr.load_from_string("NGame\nMLives\nY 1000 42 0\n"), "");
  EXPECT_NE(mgr.load(std::filesystem::temp_directory_path().string()), "");
  EXPECT_EQ(mgr.games().size(), 1u);
}

// --- Lines with a bank column ---

TEST_F(PokesTest, ParseFourNumbersAsBankAddressValueOriginal) {
  ASSERT_EQ(mgr.load_from_string("NGame\nMLives\nZ  8 47196 201  33\n"
                                 "Y  8 16384 256   0\n"),
            "");
  auto const& values = mgr.games()[0].pokes[0].values;
  ASSERT_EQ(values.size(), 2u);
  EXPECT_EQ(values[0].address, 47196);
  EXPECT_EQ(values[0].value, 201);
  EXPECT_EQ(values[0].original_value, 33);
  EXPECT_EQ(values[1].address, 16384);
  EXPECT_TRUE(values[1].needs_input);
}

TEST_F(PokesTest, ParseRefusesNumbersThatDoNotFit) {
  for (const char* line : {"Y 65536 1 0", "Y 1000 257 0", "Y 8 65536 1 0",
                           "Y 8 1000 257 0", "Y -1 1 0", "Y 1000 1"}) {
    EXPECT_NE(mgr.load_from_string(std::string("NG\nMP\n") + line + "\n"), "")
        << line;
    EXPECT_TRUE(mgr.games().empty()) << line;
  }
}

// --- One cheat per N line: M more values follow, Z the last, Y the end ---

TEST_F(PokesTest, ParseFileWithOneCheatPerNLine) {
  ASSERT_EQ(mgr.load_from_string("NImmunity\r\n"
                                 "M  8 44278  58   0\r\n"
                                 "M  8 44279 201   0\r\n"
                                 "Z  8 44284   0   5\r\n"
                                 "NLives\r\n"
                                 "Z  8 16384 256   3\r\n"
                                 "Y\r\n"
                                 "not part of the file\r\n"
                                 "Z\r\n"),
            "");
  ASSERT_EQ(mgr.games().size(), 2u);
  ASSERT_EQ(mgr.games()[0].pokes.size(), 1u);
  EXPECT_EQ(mgr.games()[0].pokes[0].description, "Immunity");
  auto const& values = mgr.games()[0].pokes[0].values;
  ASSERT_EQ(values.size(), 3u);
  EXPECT_EQ(values[0].address, 44278);
  EXPECT_EQ(values[0].value, 58);
  EXPECT_EQ(values[1].address, 44279);
  EXPECT_EQ(values[2].address, 44284);
  EXPECT_EQ(values[2].original_value, 5);
  ASSERT_EQ(mgr.games()[1].pokes.size(), 1u);
  EXPECT_EQ(mgr.games()[1].pokes[0].description, "Lives");
  ASSERT_EQ(mgr.games()[1].pokes[0].values.size(), 1u);
  EXPECT_TRUE(mgr.games()[1].pokes[0].needs_input());
}

TEST_F(PokesTest, ParseBareYEndsAFileWithTitledCheats) {
  ASSERT_EQ(mgr.load_from_string("NGame\nMLives\nZ 16384 99 0\nY\n"), "");
  ASSERT_EQ(mgr.games().size(), 1u);
  ASSERT_EQ(mgr.games()[0].pokes.size(), 1u);
  EXPECT_EQ(mgr.games()[0].pokes[0].description, "Lives");
  EXPECT_EQ(mgr.games()[0].pokes[0].values.size(), 1u);
}

// Three fields of digits are a value line even when a number does not fit.
TEST_F(PokesTest, ParseMLineWithANumberThatDoesNotFit) {
  for (const char* line : {"M 1000 99999999999999999999999 0",
                           "M 99999999999999999999999 1 0", "M 1000 -1 0"}) {
    EXPECT_EQ(mgr.load_from_string(std::string("NCheat\n") + line +
                                   "\nZ 1001 1 0\nY\n"),
              std::string("address or value out of range: ") + line);
  }
}

TEST_F(PokesTest, ParseMTitleMadeOfNumbers) {
  ASSERT_EQ(mgr.load_from_string("NGame\nM1942\nY 1000 1 0\n"
                                 "M8 lives, 3 bombs\nY 1001 1 0\n"),
            "");
  ASSERT_EQ(mgr.games()[0].pokes.size(), 2u);
  EXPECT_EQ(mgr.games()[0].pokes[0].description, "1942");
  EXPECT_EQ(mgr.games()[0].pokes[1].description, "8 lives, 3 bombs");
}

TEST_F(PokesTest, UnapplyRestoresAnAddressWrittenTwice) {
  ASSERT_EQ(mgr.load_from_string("NG\nMP\nZ 1000 1 0\nY 1000 2 0\n"), "");
  mock_mem[1000] = 77;
  EXPECT_EQ(mgr.apply(0, 0, mock_write, mock_read), 2);
  EXPECT_EQ(mock_mem[1000], 2);
  EXPECT_EQ(mgr.unapply(0, 0, mock_write), 2);
  EXPECT_EQ(mock_mem[1000], 77);
}

// --- Pokes that ask for a value ---

TEST_F(PokesTest, ApplyWithoutTheValueAPokeAsksForWritesNothing) {
  ASSERT_EQ(mgr.load_from_string("NGame\nMLives\nZ 1000 256 0\nY 1001 7 0\n"),
            "");
  mock_mem[1000] = 55;
  mock_mem[1001] = 66;
  EXPECT_TRUE(mgr.games()[0].pokes[0].needs_input());
  EXPECT_EQ(mgr.apply(0, 0, mock_write, mock_read), PokeManager::kNeedsValue);
  EXPECT_FALSE(mgr.games()[0].pokes[0].applied);
  EXPECT_EQ(mock_mem[1000], 55);
  EXPECT_EQ(mock_mem[1001], 66);

  EXPECT_EQ(mgr.apply(0, 0, mock_write, mock_read, uint8_t{9}), 2);
  EXPECT_EQ(mock_mem[1000], 9);
  EXPECT_EQ(mock_mem[1001], 7);
  EXPECT_EQ(mgr.unapply(0, 0, mock_write), 2);
  EXPECT_EQ(mock_mem[1000], 55);
}

TEST_F(PokesTest, ApplyAllLeavesOutPokesThatAskForAValue) {
  ASSERT_EQ(
      mgr.load_from_string("NGame\nMLives\nY 1000 256 0\nMTime\nY 1001 7 0\n"),
      "");
  mock_mem[1000] = 55;
  auto const applied = mgr.apply_all(0, mock_write, mock_read);
  EXPECT_EQ(applied.pokes, 1);
  EXPECT_EQ(applied.values, 1);
  EXPECT_EQ(applied.needing_value, 1);
  EXPECT_EQ(mock_mem[1000], 55);
  EXPECT_EQ(mock_mem[1001], 7);
}

}  // namespace
