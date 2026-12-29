#include <gtest/gtest.h>
#include <zlib.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "errors.h"
#include "startup_manifest.h"
#include "stored_zip.h"
#include "utf8.h"
#include "zip_archive.h"

/*
 * These tests are not really unit tests as they use files that can be found
 * in test/zip/
 * The files content are the following:
 *  - test1.zip
 *     - README.txt
 *     - empty.dsk
 *     - hello.dsk
 */

TEST(Zip, DirOnFileWithNoMatchingEntry) {
  zip::t_zip_info file_infos;
  file_infos.filename = "test/zip/test1.zip";
  file_infos.extensions = ".zzz";

  int rc = zip::dir(&file_infos);

  // Returns ERR_FILE_EMPTY_ZIP although zip file is not really empty,
  // it just has no matching file
  ASSERT_EQ(ERR_FILE_EMPTY_ZIP, rc);
  ASSERT_EQ(0, file_infos.filesOffsets.size());
}

TEST(Zip, DirOnFileWithOneExtensionAndMultipleEntries) {
  zip::t_zip_info file_infos;
  file_infos.filename = "test/zip/test1.zip";
  file_infos.extensions = ".dsk";

  int rc = zip::dir(&file_infos);

  ASSERT_EQ(0, rc);
  ASSERT_EQ(2, file_infos.filesOffsets.size());
  ASSERT_EQ("disk/empty.dsk", file_infos.filesOffsets[0].first);
  ASSERT_EQ(91, file_infos.filesOffsets[0].second);
  ASSERT_EQ("disk/hello.dsk", file_infos.filesOffsets[1].first);
  ASSERT_EQ(1862, file_infos.filesOffsets[1].second);
}

TEST(Zip, DirOnFileWithMultipleExtensions) {
  zip::t_zip_info file_infos;
  file_infos.filename = "test/zip/test1.zip";
  file_infos.extensions = ".dsk.txt";

  int rc = zip::dir(&file_infos);

  ASSERT_EQ(0, rc);
  ASSERT_EQ(3, file_infos.filesOffsets.size());
  ASSERT_EQ("README.txt", file_infos.filesOffsets[0].first);
  ASSERT_EQ("disk/empty.dsk", file_infos.filesOffsets[1].first);
  ASSERT_EQ("disk/hello.dsk", file_infos.filesOffsets[2].first);
}

TEST(Zip, ExtractOnFileWithMultipleEntries) {
  FILE* file;
  // Retrieve offset
  zip::t_zip_info file_infos;
  file_infos.filename = "test/zip/test1.zip";
  file_infos.extensions = ".txt";
  int rc = zip::dir(&file_infos);
  ASSERT_EQ(0, rc);

  rc = zip::extract(file_infos, &file);

  ASSERT_EQ(0, rc);
  ASSERT_NE(nullptr, file);
  char buffer[256];
  size_t r = fread(buffer, 1, 256, file);
  buffer[r] = 0;
  ASSERT_STREQ("This file is a sample zip file used by konCePCja tests.\n",
               buffer);
  ASSERT_EQ(0, fclose(file));
}

// A zip whose End-Of-Central-Directory advertises a central directory larger
// than the 32K scan buffer must NOT overflow that buffer. It used to be read
// with an unchecked `fread(pbGPBuffer[32768], wCentralDirSize, ...)`, so any
// directory > 32K smashed the stack (canary abort / SIGABRT seen loading a
// .zip). The parser now reads it into a right-sized heap buffer; a directory of
// zeros has no matching entries → a clean ERR_FILE_EMPTY_ZIP. The point is that
// zip::dir *returns* rather than aborting.
TEST(Zip, DirDoesNotOverflowOnOversizedCentralDirectory) {
  namespace fs = std::filesystem;
  const fs::path path =
      fs::temp_directory_path() / "koncpc_zip_overflow_test.zip";

  const uint32_t kCentralDirSize = 40000;         // > 32768 (old stack buffer)
  std::vector<uint8_t> buf(kCentralDirSize, 0u);  // central directory region
  // 22-byte End Of Central Directory record at the tail (offset 0, size 40000).
  const uint8_t eocd[22] = {
      0x50, 0x4B, 0x05, 0x06,  // signature
      0x00, 0x00,              // number of this disk
      0x00, 0x00,              // disk with central dir
      0x01, 0x00,              // entries on this disk
      0x01, 0x00,              // total entries = 1
      0x40, 0x9C, 0x00, 0x00,  // central dir size: low word 0x9C40 = 40000
      0x00, 0x00, 0x00, 0x00,  // central dir offset = 0
      0x00, 0x00};             // comment length = 0
  buf.insert(buf.end(), eocd, eocd + sizeof(eocd));
  {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(buf.data()),
              static_cast<std::streamsize>(buf.size()));
  }

  zip::t_zip_info info;
  info.filename = path.string();
  info.extensions = ".dsk";

  const int rc = zip::dir(&info);  // must return, not abort
  EXPECT_EQ(ERR_FILE_EMPTY_ZIP, rc);
  EXPECT_TRUE(info.filesOffsets.empty());

  std::error_code ec;
  fs::remove(path, ec);
}

// The clean-room extractor also handles STORED (method 0) entries, which the
// old inflate-only path could not. Synthesize a one-entry stored zip in-test.
TEST(Zip, ExtractsAStoredEntry) {
  namespace fs = std::filesystem;
  const fs::path path = fs::temp_directory_path() / "koncpc_zip_stored.zip";
  const std::string payload = "stored payload";
  const std::string name = "file.dsk";
  std::vector<uint8_t> const z = stored_zip(name, payload);
  {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(z.data()),
              static_cast<std::streamsize>(z.size()));
  }

  zip::t_zip_info info;
  info.filename = path.string();
  info.extensions = ".dsk";
  ASSERT_EQ(0, zip::dir(&info));
  ASSERT_EQ(1u, info.filesOffsets.size());

  FILE* out = nullptr;
  ASSERT_EQ(0, zip::extract(info, &out));
  ASSERT_NE(nullptr, out);
  char buf[64] = {};
  const size_t got = fread(buf, 1, sizeof(buf), out);
  EXPECT_EQ(payload, std::string(buf, got));
  fclose(out);
  std::error_code ec;
  fs::remove(path, ec);
}

// An entry that inflates to more than the limit is refused, and no file is left
// open.
TEST(Zip, AnEntryLargerThanTheLimitIsRefused) {
  namespace fs = std::filesystem;
  const fs::path path =
      fs::temp_directory_path() /
      ("koncpc_zip_limit_" + std::to_string(startup_manifest_self_pid()));
  constexpr size_t kSize = 100000;
  std::vector<Bytef> raw(kSize), packed(kSize);
  z_stream z{};
  ASSERT_EQ(Z_OK,
            deflateInit2(&z, 9, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY));
  z.next_in = raw.data();
  z.avail_in = static_cast<uInt>(raw.size());
  z.next_out = packed.data();
  z.avail_out = static_cast<uInt>(packed.size());
  ASSERT_EQ(Z_STREAM_END, deflate(&z, Z_FINISH));
  const std::string payload(reinterpret_cast<const char*>(packed.data()),
                            z.total_out);
  deflateEnd(&z);
  const std::string name = "file.dsk";
  std::vector<uint8_t> zipped = stored_zip(name, payload);
  zipped[8] = 8;                                       // deflated: local header
  zipped[30 + name.size() + payload.size() + 10] = 8;  // central directory
  {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(zipped.data()),
              static_cast<std::streamsize>(zipped.size()));
  }
  zip::t_zip_info info;
  info.filename = path.string();
  info.extensions = ".dsk";
  ASSERT_EQ(0, zip::dir(&info));
  FILE* out = nullptr;
  EXPECT_NE(0, zip::extract(info, &out, kSize - 1));
  EXPECT_EQ(nullptr, out);
  ASSERT_EQ(0, zip::extract(info, &out, kSize));
  fseek(out, 0, SEEK_END);
  EXPECT_EQ(static_cast<long>(kSize), ftell(out));
  fclose(out);
  std::error_code ec;
  fs::remove(path, ec);
}

// The name of an entry becomes a file name when what it holds is saved, so it
// is UTF-8 whatever the archive has.
TEST(Zip, EntryNamesAreUtf8) {
  namespace fs = std::filesystem;
  const fs::path path = fs::temp_directory_path() /
                        ("koncpc_zip_names-" +
                         std::to_string(startup_manifest_self_pid()) + ".zip");
  const auto name_read = [&path](const std::string& stored) {
    const std::vector<uint8_t> z = stored_zip(stored, "x");
    std::ofstream(path, std::ios::binary)
        .write(reinterpret_cast<const char*>(z.data()),
               static_cast<std::streamsize>(z.size()));
    zip::t_zip_info info;
    info.filename = path.string();
    info.extensions = ".dsk";
    return zip::dir(&info) == 0 ? info.filesOffsets.at(0).first : "";
  };
  EXPECT_EQ("a/\xC5\xBB.dsk", name_read("a/\xC5\xBB.dsk"));  // UTF-8 already
  EXPECT_EQ("a/\xC3\xBC.dsk", name_read("a/\x81.dsk"));      // u umlaut
  EXPECT_EQ("\xE2\x96\x91\xC2\xA0.dsk", name_read("\xB0\xFF.dsk"));
  std::error_code ec;
  fs::remove(path, ec);
}

TEST(Utf8, KnowsWellFormedText) {
  for (const char* good :
       {"", "plain", "\xC2\x80", "\xDF\xBF", "\xE0\xA0\x80", "\xED\x9F\xBF",
        "\xEF\xBF\xBF", "\xF0\x90\x80\x80", "\xF4\x8F\xBF\xBF"}) {
    EXPECT_TRUE(utf8_is_valid(good)) << good;
  }
  for (const char* bad : {"\x80", "\xC3", "\xC3z", "\xC0\xAF", "\xE0\x9F\xBF",
                          "\xE2\x82", "\xED\xA0\x80", "\xF0\x8F\xBF\xBF",
                          "\xF4\x90\x80\x80", "\xF5\x80\x80\x80", "\xFF"}) {
    EXPECT_FALSE(utf8_is_valid(bad));
  }
}
