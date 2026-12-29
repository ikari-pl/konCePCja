#include "disk_file_editor.h"

#include <gtest/gtest.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

#include "disk_format.h"
#include "koncepcja.h"
#include "slotshandler.h"

extern t_drive driveA;
extern t_drive driveB;
extern t_disk_format disk_format[];

namespace {

class DiskFileEditorTest : public testing::Test {
 protected:
  void SetUp() override {
    dsk_eject(&driveA);
    // Format drive A as DATA format
    std::string err = disk_format_drive('A', "data");
    ASSERT_EQ("", err);
  }

  void TearDown() override {
    dsk_eject(&driveA);
    dsk_eject(&driveB);
    for (const auto& f : created_files) {
      std::filesystem::remove(f);
    }
  }

  std::string make_temp_path(const std::string& name) {
    auto p = std::filesystem::temp_directory_path() / name;
    created_files.push_back(p);
    return p.string();
  }

  std::vector<std::filesystem::path> created_files;
};

// -----------------------------------------------
// disk_to_cpc_filename tests
// -----------------------------------------------

TEST(CpcFilename, SimpleConversion) {
  EXPECT_EQ("HELLO.BAS", disk_to_cpc_filename("hello.bas"));
}

TEST(CpcFilename, NoExtension) {
  EXPECT_EQ("README", disk_to_cpc_filename("readme"));
}

TEST(CpcFilename, TruncatesLongName) {
  EXPECT_EQ("LONGFILE.TXT", disk_to_cpc_filename("longfilename.txt"));
}

TEST(CpcFilename, TruncatesLongExt) {
  EXPECT_EQ("FILE.BAS", disk_to_cpc_filename("file.basic"));
}

TEST(CpcFilename, StripsDirPath) {
  EXPECT_EQ("TEST.BIN", disk_to_cpc_filename("/path/to/test.bin"));
}

TEST(CpcFilename, EmptyFilename) {
  EXPECT_EQ("", disk_to_cpc_filename(""));
  EXPECT_EQ("", disk_to_cpc_filename("/path/to/"));
}

// -----------------------------------------------
// AMSDOS header tests
// -----------------------------------------------

TEST(AmsdosHeader, CreateAndParse) {
  auto hdr = disk_make_amsdos_header("TEST.BIN", AmsdosFileType::BINARY, 0x4000,
                                     0x4000, 1234);
  ASSERT_EQ(128u, hdr.size());

  auto info = disk_parse_amsdos_header(hdr);
  EXPECT_TRUE(info.valid);
  EXPECT_EQ(AmsdosFileType::BINARY, info.type);
  EXPECT_EQ(0x4000u, info.load_addr);
  EXPECT_EQ(0x4000u, info.exec_addr);
  EXPECT_EQ(1234u, info.file_length);
}

TEST(AmsdosHeader, BasicType) {
  auto hdr = disk_make_amsdos_header("PROG.BAS", AmsdosFileType::BASIC, 0x0170,
                                     0x0000, 500);
  auto info = disk_parse_amsdos_header(hdr);
  EXPECT_TRUE(info.valid);
  EXPECT_EQ(AmsdosFileType::BASIC, info.type);
  EXPECT_EQ(0x0170u, info.load_addr);
  EXPECT_EQ(500u, info.file_length);
}

TEST(AmsdosHeader, InvalidChecksum) {
  auto hdr = disk_make_amsdos_header("TEST.BIN", AmsdosFileType::BINARY, 0x4000,
                                     0x4000, 100);
  hdr[0] = 0xFF;  // Corrupt the header
  auto info = disk_parse_amsdos_header(hdr);
  EXPECT_FALSE(info.valid);
}

TEST(AmsdosHeader, TooShort) {
  std::vector<uint8_t> short_data(64, 0);
  auto info = disk_parse_amsdos_header(short_data);
  EXPECT_FALSE(info.valid);
}

// -----------------------------------------------
// disk_list_files tests
// -----------------------------------------------

TEST_F(DiskFileEditorTest, EmptyDiscHasNoFiles) {
  std::string err;
  auto files = disk_list_files(&driveA, err);
  EXPECT_EQ("", err);
  EXPECT_TRUE(files.empty());
}

TEST_F(DiskFileEditorTest, ListAfterWrite) {
  std::vector<uint8_t> data(256, 0x42);
  std::string err =
      disk_write_file(&driveA, "TEST.BIN", data, true, 0x4000, 0x4000);
  ASSERT_EQ("", err);

  auto files = disk_list_files(&driveA, err);
  EXPECT_EQ("", err);
  ASSERT_EQ(1u, files.size());
  EXPECT_EQ("TEST.BIN", files[0].display_name);
  // File on disc includes 128-byte AMSDOS header + 256 bytes data = 384 bytes
  // Rounded up to nearest 128-byte record: 384 / 128 = 3 records = 384 bytes
  EXPECT_EQ(384u, files[0].size_bytes);
}

TEST_F(DiskFileEditorTest, NoDiskReturnsError) {
  dsk_eject(&driveA);
  std::string err;
  auto files = disk_list_files(&driveA, err);
  EXPECT_NE("", err);
  EXPECT_TRUE(files.empty());
}

// -----------------------------------------------
// disk_write_file / disk_read_file round-trip
// -----------------------------------------------

TEST_F(DiskFileEditorTest, WriteAndReadBackRaw) {
  std::vector<uint8_t> data(512, 0xAB);
  std::string err = disk_write_file(&driveA, "DATA.BIN", data, false);
  ASSERT_EQ("", err);

  auto read_data = disk_read_file(&driveA, "DATA.BIN", err);
  ASSERT_EQ("", err);
  ASSERT_EQ(512u, read_data.size());
  EXPECT_EQ(data, read_data);
}

TEST_F(DiskFileEditorTest, WriteWithHeaderAndReadBack) {
  std::vector<uint8_t> data(100, 0x55);
  std::string err =
      disk_write_file(&driveA, "HELLO.BIN", data, true, 0x8000, 0x8000);
  ASSERT_EQ("", err);

  auto raw = disk_read_file(&driveA, "HELLO.BIN", err);
  ASSERT_EQ("", err);
  // Raw data includes AMSDOS header (128) + data rounded to records.
  // 228 bytes rounds up to 256 (2 * 128-byte records).
  ASSERT_EQ(256u, raw.size());

  // Parse the AMSDOS header
  auto info = disk_parse_amsdos_header(raw);
  EXPECT_TRUE(info.valid);
  EXPECT_EQ(AmsdosFileType::BINARY, info.type);
  EXPECT_EQ(0x8000u, info.load_addr);
  EXPECT_EQ(0x8000u, info.exec_addr);
  EXPECT_EQ(100u, info.file_length);

  // Actual data starts at offset 128; only first 100 bytes are real data
  std::vector<uint8_t> payload(raw.begin() + 128, raw.begin() + 128 + 100);
  EXPECT_EQ(data, payload);
}

// `disk put` used to give every file a BINARY header (load/exec 0), so a
// pushed BASIC program was RUN" as machine code at address 0 (beads-otjf).
TEST(DiskPutMode, ParsesTheFourWordsInAnyCase) {
  DiskPutMode m = DiskPutMode::BINARY;
  EXPECT_TRUE(disk_parse_put_mode("auto", m));
  EXPECT_EQ(DiskPutMode::AUTO, m);
  EXPECT_TRUE(disk_parse_put_mode("BASIC", m));
  EXPECT_EQ(DiskPutMode::BASIC, m);
  EXPECT_TRUE(disk_parse_put_mode("Binary", m));
  EXPECT_EQ(DiskPutMode::BINARY, m);
  EXPECT_TRUE(disk_parse_put_mode("ascii", m));
  EXPECT_EQ(DiskPutMode::ASCII, m);
  EXPECT_FALSE(disk_parse_put_mode("PROG.BAS", m));
  EXPECT_FALSE(disk_parse_put_mode("", m));
}

TEST(DiskPutMode, AutoPicksFromExtensionAndContents) {
  const std::vector<uint8_t> listing = {'1', '0', ' ', 'P', 'R', 'I', 'N',
                                        'T', ' ', '"', 'H', 'I', '"', '\n'};
  // A tokenised line: length word, line number word, PRINT token (0xBF).
  const std::vector<uint8_t> tokenised = {0x0A, 0x00, 0x0A, 0x00, 0xBF,
                                          0x20, 0x22, 0x48, 0x22, 0x00};
  EXPECT_EQ(DiskPutMode::ASCII,
            disk_resolve_put_mode(DiskPutMode::AUTO, "/x/prog.bas", listing));
  EXPECT_EQ(DiskPutMode::BASIC,
            disk_resolve_put_mode(DiskPutMode::AUTO, "/x/PROG.BAS", tokenised));
  EXPECT_EQ(DiskPutMode::ASCII,
            disk_resolve_put_mode(DiskPutMode::AUTO, "notes.TXT", tokenised));
  EXPECT_EQ(DiskPutMode::ASCII,
            disk_resolve_put_mode(DiskPutMode::AUTO, "prog.asc", listing));
  EXPECT_EQ(DiskPutMode::BINARY,
            disk_resolve_put_mode(DiskPutMode::AUTO, "code.bin", listing));
  EXPECT_EQ(DiskPutMode::BINARY,
            disk_resolve_put_mode(DiskPutMode::AUTO, "noext", listing));
  // An explicit mode always wins over the guess.
  EXPECT_EQ(DiskPutMode::BINARY,
            disk_resolve_put_mode(DiskPutMode::BINARY, "prog.bas", listing));
}

// Review of PR #63: "all printable" misread listings as tokenised BASIC --
// a CPC graphics character, a UTF-8 BOM, or the 0xE5 record padding that
// `disk get` returns after the ^Z of an ASCII file each gave a listing a
// type-0 header. Only a tokenised program holds 0x00 bytes.
TEST(DiskPutMode, AutoReadsAListingWithHighBytesOrPaddingAsAscii) {
  std::vector<uint8_t> listing = {'1',  '0',  ' ',  'R',  'E',  'M',  ' ',
                                  0xE4, '\r', '\n', 0x1A, 0xE5, 0xE5, 0xE5};
  EXPECT_EQ(DiskPutMode::ASCII,
            disk_resolve_put_mode(DiskPutMode::AUTO, "p.bas", listing));
  std::vector<uint8_t> const bom = {0xEF, 0xBB, 0xBF, '1', '0',
                                    ' ',  'E',  'N',  'D', '\n'};
  EXPECT_EQ(DiskPutMode::ASCII,
            disk_resolve_put_mode(DiskPutMode::AUTO, "p.bas", bom));
  // A tokenised program whose first line is 26 bytes long starts with 0x1A:
  // still BASIC.
  std::vector<uint8_t> const tok = {0x1A, 0x00, 0x0A, 0x00, 0xBF, 0x00};
  EXPECT_EQ(DiskPutMode::BASIC,
            disk_resolve_put_mode(DiskPutMode::AUTO, "p.bas", tok));
  EXPECT_EQ(DiskPutMode::ASCII,
            disk_resolve_put_mode(DiskPutMode::AUTO, "p.bas", {}));
}

// A host temp file with no extension pushed as GAME.BAS used to get a BINARY
// header (load/exec 0) -- RUN" of it reset the machine.
TEST(DiskPutMode, AutoFallsBackToTheCpcNameExtension) {
  std::vector<uint8_t> const listing = {'1', '0', ' ', 'E', 'N', 'D', '\n'};
  EXPECT_EQ(DiskPutMode::ASCII,
            disk_resolve_put_mode(DiskPutMode::AUTO, "/tmp/tmpXYZ", listing,
                                  "GAME.BAS"));
  EXPECT_EQ(DiskPutMode::BINARY,
            disk_resolve_put_mode(DiskPutMode::AUTO, "/tmp/tmpXYZ", listing,
                                  "GAME.BIN"));
  EXPECT_EQ(
      DiskPutMode::ASCII,
      disk_resolve_put_mode(DiskPutMode::AUTO, "prog.txt", listing, "GAME.BIN"))
      << "a host .bas/.txt/.asc wins over the CPC name";
}

TEST_F(DiskFileEditorTest, PutAsciiEdgeCases) {
  std::string err;
  // Empty file: just the ^Z.
  ASSERT_EQ("",
            disk_put_file(&driveA, "E.TXT", "e.txt", {}, DiskPutMode::ASCII));
  auto raw = disk_read_file(&driveA, "E.TXT", err);
  ASSERT_EQ("", err);
  ASSERT_FALSE(raw.empty());
  EXPECT_EQ(0x1A, raw[0]);
  // Input that already ends in ^Z gets exactly one; a lone LF at the start
  // gains its CR.
  ASSERT_EQ("",
            disk_put_file(&driveA, "Z.TXT", "z.txt",
                          {'\n', 'A', '\r', '\n', 0x1A}, DiskPutMode::ASCII));
  raw = disk_read_file(&driveA, "Z.TXT", err);
  ASSERT_EQ("", err);
  const std::vector<uint8_t> expect = {'\r', '\n', 'A', '\r', '\n', 0x1A};
  ASSERT_GE(raw.size(), expect.size());
  EXPECT_EQ(expect, std::vector<uint8_t>(raw.begin(), raw.begin() + 6));
  EXPECT_NE(0x1A, raw[6]) << "the ^Z was doubled";
  // A BOM-emitting editor (Notepad) prefixes EF BB BF. It was copied through
  // verbatim, so BASIC saw a first line that did not start with a line number,
  // ran it as a direct command and dropped line 10.
  const std::vector<uint8_t> bom_listing = {0xEF, 0xBB, 0xBF, '1', '0',
                                            ' ',  'E',  'N',  'D', '\n'};
  ASSERT_EQ("", disk_put_file(&driveA, "BOM.BAS", "bom.bas", bom_listing,
                              DiskPutMode::ASCII));
  raw = disk_read_file(&driveA, "BOM.BAS", err);
  ASSERT_EQ("", err);
  ASSERT_GE(raw.size(), 2u);
  EXPECT_EQ('1', raw[0]) << "the BOM was written ahead of the line number";
  EXPECT_EQ('0', raw[1]);
}

// The AMSDOS checksum is the sum of bytes 0..66 against the word at 67..68,
// which 69 zero bytes satisfy. A 16K screen whose first rows are pen 0, a
// zero-padded bank dump or a cleared-RAM save therefore looked "already
// headered" and went to the disc with NO header: AMSDOS then read the file's
// own first 128 bytes as a type-0, length-0 header and LOAD read nothing.
TEST_F(DiskFileEditorTest, AutoPutHeadersAZeroPrefixedBinary) {
  const std::vector<uint8_t> zeros(256, 0x00);
  ASSERT_TRUE(disk_parse_amsdos_header(zeros).valid)
      << "the premise: the checksum alone accepts this";
  ASSERT_EQ("", disk_put_file(&driveA, "ZEROS.BIN", "zeros.bin", zeros,
                              DiskPutMode::AUTO));
  std::string err;
  auto const raw = disk_read_file(&driveA, "ZEROS.BIN", err);
  ASSERT_EQ("", err);
  auto const info = disk_parse_amsdos_header(raw);
  ASSERT_TRUE(info.valid);
  EXPECT_EQ(AmsdosFileType::BINARY, info.type);
  EXPECT_EQ(zeros.size(), info.file_length);
}

// The same sniff must not take a header whose length cannot fit the bytes
// after it (a truncated fetch) for a real one.
TEST_F(DiskFileEditorTest, AutoPutRehandlesAnImplausibleHeaderLength) {
  std::vector<uint8_t> data(160, 0x00);
  data[18] = 0x02;  // BINARY
  data[64] = 0xFF;  // file_length 0xFFFF, far past the 32 bytes that follow
  data[65] = 0xFF;
  uint16_t sum = 0;
  for (int i = 0; i < 67; i++) sum = static_cast<uint16_t>(sum + data[i]);
  data[67] = static_cast<uint8_t>(sum & 0xFF);
  data[68] = static_cast<uint8_t>(sum >> 8);
  ASSERT_TRUE(disk_parse_amsdos_header(data).valid);
  ASSERT_EQ("", disk_put_file(&driveA, "TRUNC.BIN", "trunc.bin", data,
                              DiskPutMode::AUTO));
  std::string err;
  auto const raw = disk_read_file(&driveA, "TRUNC.BIN", err);
  ASSERT_EQ("", err);
  auto const info = disk_parse_amsdos_header(raw);
  ASSERT_TRUE(info.valid);
  EXPECT_EQ(data.size(), info.file_length) << "a header of our own was added";
}

// put(ascii) -> get -> put(auto): the fetched copy carries the ^Z plus 0xE5
// record padding. It must go back as the same headerless listing.
TEST_F(DiskFileEditorTest, AsciiRoundTripsThroughGetAndAutoPut) {
  const std::string listing = "10 PRINT \"HI\"\r\n";
  ASSERT_EQ(
      "", disk_put_file(&driveA, "A.BAS", "a.bas",
                        {listing.begin(), listing.end()}, DiskPutMode::ASCII));
  std::string err;
  auto const fetched = disk_read_file(&driveA, "A.BAS", err);
  ASSERT_EQ("", err);
  ASSERT_EQ(128u, fetched.size()) << "whole records, padded after the ^Z";
  ASSERT_EQ(
      "", disk_put_file(&driveA, "B.BAS", "b.bas", fetched, DiskPutMode::AUTO));
  auto const again = disk_read_file(&driveA, "B.BAS", err);
  ASSERT_EQ("", err);
  EXPECT_FALSE(disk_parse_amsdos_header(again).valid);
  EXPECT_EQ(fetched, again) << "same bytes, padding re-generated";
}

// A host file that already starts with a valid AMSDOS header (a `disk get`
// of a BINARY file) goes back unchanged, not with a second header.
TEST_F(DiskFileEditorTest, AutoPutKeepsAnExistingAmsdosHeader) {
  const std::vector<uint8_t> code = {0xC9, 0x00, 0x01};
  ASSERT_EQ("", disk_write_file(&driveA, "C.BIN", code, true, 0x4000, 0x4000,
                                AmsdosFileType::BINARY));
  std::string err;
  auto const fetched = disk_read_file(&driveA, "C.BIN", err);
  ASSERT_EQ("", err);
  ASSERT_EQ(
      "", disk_put_file(&driveA, "D.BIN", "d.bin", fetched, DiskPutMode::AUTO));
  auto const again = disk_read_file(&driveA, "D.BIN", err);
  ASSERT_EQ("", err);
  auto const info = disk_parse_amsdos_header(again);
  ASSERT_TRUE(info.valid);
  EXPECT_EQ(0x4000u, info.load_addr) << "the original header, not a new one";
  EXPECT_EQ(code.size(), info.file_length);
}

TEST_F(DiskFileEditorTest, PutBasicWritesHeaderType0) {
  const std::vector<uint8_t> tokenised = {0x0A, 0x00, 0x0A, 0x00, 0xBF,
                                          0x20, 0x22, 0x48, 0x22, 0x00};
  ASSERT_EQ("", disk_put_file(&driveA, "PROG.BAS", "prog.bas", tokenised,
                              DiskPutMode::AUTO));
  std::string err;
  auto raw = disk_read_file(&driveA, "PROG.BAS", err);
  ASSERT_EQ("", err);
  auto info = disk_parse_amsdos_header(raw);
  ASSERT_TRUE(info.valid);
  EXPECT_EQ(AmsdosFileType::BASIC, info.type);
  EXPECT_EQ(0x00, raw[18]) << "header type byte";
  EXPECT_EQ(tokenised.size(), info.file_length);
}

TEST_F(DiskFileEditorTest, PutBinaryWritesHeaderType2) {
  const std::vector<uint8_t> code = {0xC9};
  ASSERT_EQ("", disk_put_file(&driveA, "PROG.BAS", "prog.bas", code,
                              DiskPutMode::BINARY));
  std::string err;
  auto raw = disk_read_file(&driveA, "PROG.BAS", err);
  ASSERT_EQ("", err);
  auto info = disk_parse_amsdos_header(raw);
  ASSERT_TRUE(info.valid);
  EXPECT_EQ(AmsdosFileType::BINARY, info.type);
  EXPECT_EQ(0x02, raw[18]) << "header type byte";
}

TEST_F(DiskFileEditorTest, PutAsciiIsHeaderlessWithCrLfAndEofMarker) {
  const std::string text = "10 PRINT \"HI\"\n20 GOTO 10\r\n";
  const std::vector<uint8_t> data(text.begin(), text.end());
  ASSERT_EQ("", disk_put_file(&driveA, "PROG.BAS", "prog.bas", data,
                              DiskPutMode::AUTO));
  std::string err;
  auto raw = disk_read_file(&driveA, "PROG.BAS", err);
  ASSERT_EQ("", err);
  EXPECT_FALSE(disk_parse_amsdos_header(raw).valid)
      << "BASIC reads only a HEADERLESS file as a listing to tokenise";
  const std::string expect = "10 PRINT \"HI\"\r\n20 GOTO 10\r\n\x1A";
  ASSERT_GE(raw.size(), expect.size());
  EXPECT_EQ(expect, std::string(raw.begin(), raw.begin() + expect.size()))
      << "bare LF gains its CR, CR LF is kept, ^Z ends the text";
}

TEST_F(DiskFileEditorTest, WriteMultipleFiles) {
  std::vector<uint8_t> d1(100, 0x11);
  std::vector<uint8_t> d2(200, 0x22);
  std::vector<uint8_t> d3(300, 0x33);

  ASSERT_EQ("", disk_write_file(&driveA, "FILE1.BIN", d1, false));
  ASSERT_EQ("", disk_write_file(&driveA, "FILE2.BIN", d2, false));
  ASSERT_EQ("", disk_write_file(&driveA, "FILE3.BIN", d3, false));

  std::string err;
  auto files = disk_list_files(&driveA, err);
  EXPECT_EQ("", err);
  EXPECT_EQ(3u, files.size());
}

TEST_F(DiskFileEditorTest, DuplicateFileReturnsError) {
  std::vector<uint8_t> data(100, 0);
  ASSERT_EQ("", disk_write_file(&driveA, "DUP.BIN", data, false));
  std::string err = disk_write_file(&driveA, "DUP.BIN", data, false);
  EXPECT_NE("", err);
}

// -----------------------------------------------
// Multi-extent files (>16K)
// -----------------------------------------------

TEST_F(DiskFileEditorTest, LargeFileMultiExtent) {
  // 20K file -> needs 2 extents (each extent covers up to 16K)
  std::vector<uint8_t> data(20 * 1024);
  for (size_t i = 0; i < data.size(); i++) {
    data[i] = static_cast<uint8_t>(i & 0xFF);
  }

  std::string err = disk_write_file(&driveA, "BIG.BIN", data, false);
  ASSERT_EQ("", err);

  auto read_data = disk_read_file(&driveA, "BIG.BIN", err);
  ASSERT_EQ("", err);
  ASSERT_EQ(data.size(), read_data.size());
  EXPECT_EQ(data, read_data);
}

// -----------------------------------------------
// disk_delete_file tests
// -----------------------------------------------

TEST_F(DiskFileEditorTest, DeleteFile) {
  std::vector<uint8_t> data(100, 0x42);
  ASSERT_EQ("", disk_write_file(&driveA, "DEL.BIN", data, false));

  std::string err;
  auto files = disk_list_files(&driveA, err);
  ASSERT_EQ(1u, files.size());

  err = disk_delete_file(&driveA, "DEL.BIN");
  EXPECT_EQ("", err);

  files = disk_list_files(&driveA, err);
  EXPECT_TRUE(files.empty());
}

TEST_F(DiskFileEditorTest, DeleteNonexistentFile) {
  std::string err = disk_delete_file(&driveA, "NOPE.BIN");
  EXPECT_NE("", err);
}

TEST_F(DiskFileEditorTest, DeleteMultiExtentFile) {
  std::vector<uint8_t> data(20 * 1024, 0xBB);
  ASSERT_EQ("", disk_write_file(&driveA, "BIG.BIN", data, false));

  std::string err = disk_delete_file(&driveA, "BIG.BIN");
  EXPECT_EQ("", err);

  auto files = disk_list_files(&driveA, err);
  EXPECT_TRUE(files.empty());
}

TEST_F(DiskFileEditorTest, DeleteThenReuse) {
  std::vector<uint8_t> d1(100, 0x11);
  ASSERT_EQ("", disk_write_file(&driveA, "OLD.BIN", d1, false));
  ASSERT_EQ("", disk_delete_file(&driveA, "OLD.BIN"));

  // Should be able to write a new file with the same name
  std::vector<uint8_t> d2(200, 0x22);
  ASSERT_EQ("", disk_write_file(&driveA, "OLD.BIN", d2, false));

  std::string err;
  auto read_data = disk_read_file(&driveA, "OLD.BIN", err);
  EXPECT_EQ("", err);
  // Size rounded to 128-byte records: 200 -> 256
  ASSERT_EQ(256u, read_data.size());
  // First 200 bytes should match d2
  std::vector<uint8_t> trimmed(read_data.begin(), read_data.begin() + 200);
  EXPECT_EQ(d2, trimmed);
}

// -----------------------------------------------
// Error cases
// -----------------------------------------------

TEST_F(DiskFileEditorTest, ReadNonexistentFile) {
  std::string err;
  auto data = disk_read_file(&driveA, "NOPE.BIN", err);
  EXPECT_NE("", err);
  EXPECT_TRUE(data.empty());
}

TEST_F(DiskFileEditorTest, WriteInvalidFilename) {
  std::vector<uint8_t> data(100, 0);
  std::string err =
      disk_write_file(&driveA, "TOOLONGNAME.TOOLONG", data, false);
  EXPECT_NE("", err);
}

TEST_F(DiskFileEditorTest, DiscFullError) {
  // DATA format has 178 usable blocks (blocks 2-179), each 1K
  // Fill the disc completely
  // 178 blocks = 178K = 182272 bytes
  // Write files until disc is full
  int file_num = 0;
  while (file_num < 20) {
    std::string fname = "F" + std::to_string(file_num) + ".BIN";
    // Pad to 8.3
    while (fname.size() < 5) fname = fname;   // already fine
    std::vector<uint8_t> data(10 * 1024, 0);  // 10K each
    std::string err = disk_write_file(&driveA, fname, data, false);
    if (!err.empty()) break;
    file_num++;
  }
  // At some point we should get a "disc full" error
  EXPECT_LT(file_num, 20);
}

// -----------------------------------------------
// Save to file and load back
// -----------------------------------------------

TEST_F(DiskFileEditorTest, SaveLoadRoundTrip) {
  // Write a file to driveA
  std::vector<uint8_t> data(256, 0x42);
  ASSERT_EQ("",
            disk_write_file(&driveA, "SAVE.BIN", data, true, 0x1000, 0x2000));

  // Save the DSK
  std::string path = make_temp_path("roundtrip.dsk");
  ASSERT_EQ(0, dsk_save(path, &driveA));

  // Load into driveB
  ASSERT_EQ(0, dsk_load(path, &driveB));

  // Read the file back from driveB
  std::string err;
  auto read_data = disk_read_file(&driveB, "SAVE.BIN", err);
  ASSERT_EQ("", err);
  ASSERT_EQ(128u + 256u, read_data.size());

  auto info = disk_parse_amsdos_header(read_data);
  EXPECT_TRUE(info.valid);
  EXPECT_EQ(0x1000u, info.load_addr);
  EXPECT_EQ(0x2000u, info.exec_addr);
  EXPECT_EQ(256u, info.file_length);
}

// -----------------------------------------------
// R/O and SYS flags
// -----------------------------------------------

TEST_F(DiskFileEditorTest, ReadOnlyAndSystemFlags) {
  // Write a file, then manually set the R/O and SYS flags in the directory
  std::vector<uint8_t> data(100, 0);
  ASSERT_EQ("", disk_write_file(&driveA, "FLAGS.BIN", data, false));

  // First check default state: neither R/O nor SYS set
  std::string err;
  auto files = disk_list_files(&driveA, err);
  ASSERT_EQ(1u, files.size());
  EXPECT_FALSE(files[0].read_only);
  EXPECT_FALSE(files[0].system);

  // Now manually set R/O (bit 7 of byte 9) and SYS (bit 7 of byte 10)
  // in the directory entry on disc.
  // Directory is in block 0 (sectors C1, C2 on track 0).
  // Read block 0 (first 1K of directory)
  t_track& trk = driveA.track[0][0];
  uint8_t* dir_sector = nullptr;
  for (unsigned int s = 0; s < trk.sectors; s++) {
    if (trk.sector[s].CHRN[2] == 0xC1) {
      dir_sector = trk.sector[s].getDataForWrite();
      break;
    }
  }
  ASSERT_NE(nullptr, dir_sector);

  // Find the FLAGS.BIN entry in the directory sector
  // Each directory entry is 32 bytes. Scan for user=0, name matches.
  uint8_t* found_entry = nullptr;
  for (int i = 0; i < 16; i++) {  // 512 / 32 = 16 entries per sector
    uint8_t* ent = dir_sector + i * 32;
    if (ent[0] == 0xE5) continue;
    if (ent[0] > 15) continue;
    // Check name: "FLAGS   BIN"
    if ((ent[1] & 0x7F) == 'F' && (ent[2] & 0x7F) == 'L' &&
        (ent[3] & 0x7F) == 'A' && (ent[4] & 0x7F) == 'G' &&
        (ent[5] & 0x7F) == 'S') {
      found_entry = ent;
      break;
    }
  }
  ASSERT_NE(nullptr, found_entry);

  // Set R/O bit (bit 7 of extension byte 0, which is entry byte 9)
  found_entry[9] |= 0x80;
  // Set SYS bit (bit 7 of extension byte 1, which is entry byte 10)
  found_entry[10] |= 0x80;

  // Re-list and verify flags are now true
  files = disk_list_files(&driveA, err);
  ASSERT_EQ("", err);
  ASSERT_EQ(1u, files.size());
  EXPECT_TRUE(files[0].read_only);
  EXPECT_TRUE(files[0].system);
}

// -----------------------------------------------
// The other AMSDOS formats
// -----------------------------------------------

struct DiscFormat {
  const char* description;
  unsigned int directory_track;
  uint8_t first_id;
  size_t capacity_kb;  // without the directory
};

TEST_F(DiskFileEditorTest, SystemAndIbmDiscsHaveTheirDirectoryElsewhere) {
  for (const DiscFormat& format :
       {DiscFormat{"system,40,1,9,2,82,0xE5,0x41,0x46,0x42,0x47,0x43,0x48,0x44,"
                   "0x49,0x45",
                   2, 0x41, 169},
        DiscFormat{"ibm,40,1,8,2,80,0xE5,1,2,3,4,5,6,7,8", 1, 0x01, 154}}) {
    SCOPED_TRACE(format.description);
    dsk_eject(&driveA);
    const t_disk_format saved = disk_format[0];
    disk_format[0] = parseDiskFormat(format.description);
    const int rc = dsk_format(&driveA, 0);
    disk_format[0] = saved;
    ASSERT_EQ(0, rc);

    std::string err;
    EXPECT_TRUE(disk_list_files(&driveA, err).empty());
    EXPECT_EQ("", err);
    std::vector<uint8_t> data(format.capacity_kb * 1024);
    for (size_t i = 0; i < data.size(); ++i)
      data[i] = static_cast<uint8_t>(i >> 7);
    ASSERT_EQ("", disk_write_file(&driveA, "FULL.BIN", data, false));
    EXPECT_EQ(data, disk_read_file(&driveA, "FULL.BIN", err));
    EXPECT_NE("", disk_write_file(&driveA, "MORE.BIN", {1}, false));

    t_track& track = driveA.track[format.directory_track][0];
    for (unsigned int s = 0; s < track.sectors; s++) {
      if (track.sector[s].CHRN[2] != format.first_id) continue;
      EXPECT_EQ(0, std::memcmp(track.sector[s].getDataForWrite() + 1,
                               "FULL    BIN", 11));
    }
  }
}

TEST_F(DiskFileEditorTest, ASectorStoredShorterThan512BytesIsNotUsed) {
  t_track& track = driveA.track[0][0];
  for (unsigned int s = 0; s < track.sectors; s++)
    if (track.sector[s].CHRN[2] == 0xC2) track.sector[s].setSizes(512, 128);
  std::string err;
  disk_list_files(&driveA, err);
  EXPECT_NE("", err);
}

}  // namespace
