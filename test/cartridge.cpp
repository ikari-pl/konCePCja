#include "cartridge.h"

#include <gtest/gtest.h>

#include <cstdio>
#include <vector>

#include "errors.h"
#include "types.h"

extern byte* pbGPBuffer;
extern std::unique_ptr<byte[]> pbCartridgeImage;
extern byte* pbCartridgePages[];

class Cartridge : public testing::Test {
 public:
  void SetUp() {
    // attempt to allocate the general purpose buffer
    pbGPBuffer = new byte[128 * 1024];
    ASSERT_NE(nullptr, pbGPBuffer);
  }

  void TearDown() { delete[] pbGPBuffer; }
};

TEST_F(Cartridge, CprLoadOnNonExistingFileReturnsError) {
  int rc = cpr_load("test/cartridge/non_existent.cpr");

  ASSERT_EQ(ERR_FILE_NOT_FOUND, rc);
}

TEST_F(Cartridge, CprLoadOnEmptyCPRFileReturnsError) {
  int rc = cpr_load("test/cartridge/invalid_empty.cpr");

  ASSERT_EQ(ERR_CPR_INVALID, rc);
}

TEST_F(Cartridge, CprLoadOnNonRIFFFileReturnsError) {
  int rc = cpr_load("test/cartridge/invalid_noriff.cpr");

  ASSERT_EQ(ERR_CPR_INVALID, rc);
}

TEST_F(Cartridge, CprLoadOnNonAMSFileReturnsError) {
  int rc = cpr_load("test/cartridge/invalid_noams.cpr");

  ASSERT_EQ(ERR_CPR_INVALID, rc);
}

// The board reads the cartridge through a raw pointer to this image. A file
// that is refused must not take the cartridge that is in the port with it.
TEST_F(Cartridge, RefusedCartridgeLeavesTheLoadedOneInPlace) {
  ASSERT_EQ(0, cpr_load("test/cartridge/dummy.cpr"));
  const byte* const image = pbCartridgeImage.get();
  ASSERT_NE(nullptr, image);

  ASSERT_EQ(ERR_CPR_INVALID, cpr_load("test/cartridge/invalid_noams.cpr"));

  ASSERT_EQ(image, pbCartridgeImage.get());
  ASSERT_EQ(image, pbCartridgePages[0]);
  ASSERT_EQ('t', pbCartridgeImage[0]);
}

TEST_F(Cartridge, CprLoadOnDummyCPRFile) {
  int rc = cpr_load("test/cartridge/dummy.cpr");

  ASSERT_EQ(0, rc);
  ASSERT_EQ('t', pbCartridgeImage[0]);
  ASSERT_EQ('e', pbCartridgeImage[1]);
  ASSERT_EQ('s', pbCartridgeImage[2]);
  ASSERT_EQ('t', pbCartridgeImage[3]);
  for (int i = 4; i < 512 * 1024; i++) {
    ASSERT_EQ('\0', pbCartridgeImage[i]) << "with i = " << i;
  }
}

TEST_F(Cartridge, CprLoadOnSystemCPRFile) {
  int rc = cpr_load("rom/system.cpr");

  ASSERT_EQ(0, rc);
  // Check the first byte of each page
  ASSERT_EQ('\x01', pbCartridgeImage[0]);
  // ASSERT_EQ('\x80', pbCartridgeImage[16*1024]);
  ASSERT_EQ('\x3a', pbCartridgeImage[32 * 1024]);
  ASSERT_EQ('\x01', pbCartridgeImage[48 * 1024]);
  // ASSERT_EQ('\xf3', pbCartridgeImage[64*1024]);
  ASSERT_EQ('\x21', pbCartridgeImage[80 * 1024]);
  ASSERT_EQ('\x60', pbCartridgeImage[96 * 1024]);
  // ASSERT_EQ('\x80', pbCartridgeImage[112*1024]);
  for (int i = 128 * 1024; i < 512 * 1024; i++) {
    ASSERT_EQ('\0', pbCartridgeImage[i]) << "with i = " << i;
  }
}

// ---- PicoGX .xpr (docs/hardware/picogx.md §6). The images are built here:
// "RIFF" <size> "CXME", "NBBK" 2 00 20, then "CX" <hi> <lo> 16 KiB pages.
namespace {

void put_le32(std::vector<byte>& v, dword x) {
  for (int i = 0; i < 4; ++i) v.push_back(static_cast<byte>(x >> (8 * i)));
}

// Pages `ids` in that order; every byte of page g is g + 1 (0 = missing).
std::vector<byte> xpr_file(const std::vector<int>& ids, byte nbbk_lo = 0x20,
                           dword page_size = 0x4000) {
  std::vector<byte> body = {'C', 'X', 'M', 'E', 'N', 'B', 'B', 'K'};
  put_le32(body, 2);
  body.push_back(0x00);
  body.push_back(nbbk_lo);
  for (int g : ids) {
    body.push_back('C');
    body.push_back('X');
    body.push_back(static_cast<byte>(g >> 8));
    body.push_back(static_cast<byte>(g & 0xFF));
    put_le32(body, page_size);
    body.insert(body.end(), page_size, static_cast<byte>(g + 1));
  }
  std::vector<byte> file = {'R', 'I', 'F', 'F'};
  put_le32(file, static_cast<dword>(body.size()));
  file.insert(file.end(), body.begin(), body.end());
  return file;
}

int load_bytes(const std::vector<byte>& bytes) {
  std::FILE* f = std::tmpfile();
  if (f == nullptr) return -1;
  std::fwrite(bytes.data(), 1, bytes.size(), f);
  std::rewind(f);
  int const rc = cpr_load(f);
  std::fclose(f);
  return rc;
}

std::vector<int> pages(int n) {
  std::vector<int> v;
  for (int g = 0; g < n; ++g) v.push_back(g);
  return v;
}

}  // namespace

TEST_F(Cartridge, XprOfThreeBlocksLoadsEveryPageInPlace) {
  ASSERT_EQ(0, load_bytes(xpr_file(pages(96))));
  ASSERT_EQ(96u * 0x4000, cpr_image_bytes());
  for (int g = 0; g < 96; ++g) {
    ASSERT_EQ(g + 1, pbCartridgeImage[g * 0x4000]) << "page " << g;
    ASSERT_EQ(g + 1, pbCartridgeImage[g * 0x4000 + 0x3FFF]) << "page " << g;
  }
  ASSERT_EQ(pbCartridgeImage.get(), pbCartridgePages[0]);
}

TEST_F(Cartridge, XprPagesPlacedByNumberNotByOrder) {
  std::vector<int> ids = pages(64);
  std::swap(ids[0], ids[40]);
  ASSERT_EQ(0, load_bytes(xpr_file(ids)));
  EXPECT_EQ(1, pbCartridgeImage[0]);
  EXPECT_EQ(41, pbCartridgeImage[40 * 0x4000]);
}

// A PicoGX serves an earlier cart's leftovers from pages a file lacks
// (test/cartridge/xpr/README.md); here they read 0x00, and the image is
// three blocks.
TEST_F(Cartridge, XprMissingPagesReadZero) {
  ASSERT_EQ(0, load_bytes(xpr_file(pages(40))));
  ASSERT_EQ(96u * 0x4000, cpr_image_bytes());
  EXPECT_EQ(40, pbCartridgeImage[39 * 0x4000]);
  for (size_t i = 40u * 0x4000; i < 96u * 0x4000; i += 0x1000)
    ASSERT_EQ(0, pbCartridgeImage[i]) << "offset " << i;
}

// One block (1-32 pages) never switches on a PicoGX: a .cpr-sized image.
TEST_F(Cartridge, XprOfOneBlockIsCprSized) {
  ASSERT_EQ(0, load_bytes(xpr_file(pages(32))));
  EXPECT_EQ(32u * 0x4000, cpr_image_bytes());
  ASSERT_EQ(0, load_bytes(xpr_file(pages(3))));
  EXPECT_EQ(32u * 0x4000, cpr_image_bytes());
}

TEST_F(Cartridge, CprImageIsOneBlock) {
  ASSERT_EQ(0, cpr_load("test/cartridge/dummy.cpr"));
  EXPECT_EQ(32u * 0x4000, cpr_image_bytes());
}

TEST_F(Cartridge, XprRefusedFilesLeaveTheLoadedCartInPlace) {
  ASSERT_EQ(0, cpr_load("test/cartridge/dummy.cpr"));
  const byte* const image = pbCartridgeImage.get();
  const std::vector<std::vector<byte>> bad = {
      xpr_file(pages(33), 0x10),          // NBBK not 32 banks a block
      xpr_file(pages(33), 0x20, 0x2000),  // a page of 8 KiB
      xpr_file({0, 96}),                  // a page past 1.5 MiB
      xpr_file({0, 5, 5}),                // a page twice
      xpr_file({}),                       // no pages
  };
  for (size_t i = 0; i < bad.size(); ++i) {
    EXPECT_EQ(ERR_CPR_INVALID, load_bytes(bad[i])) << "case " << i;
    EXPECT_EQ(image, pbCartridgeImage.get()) << "case " << i;
  }
  std::vector<byte> no_nbbk = xpr_file(pages(2));
  no_nbbk.erase(no_nbbk.begin() + 12, no_nbbk.begin() + 22);
  EXPECT_EQ(ERR_CPR_INVALID, load_bytes(no_nbbk));
  std::vector<byte> cut = xpr_file(pages(40));
  cut.resize(cut.size() - 100);
  EXPECT_EQ(ERR_CPR_INVALID, load_bytes(cut));
  EXPECT_EQ(image, pbCartridgeImage.get());
  EXPECT_EQ(32u * 0x4000, cpr_image_bytes());
}

// An image installed directly (as tests do) is one 512K block, whatever was
// loaded before it: a stale 1.5 MB size would let the board read past it.
TEST_F(Cartridge, AnImageInstalledDirectlyIsOneBlock) {
  ASSERT_EQ(0, load_bytes(xpr_file(pages(96))));
  ASSERT_EQ(96u * 0x4000, cpr_image_bytes());
  pbCartridgeImage = std::make_unique<byte[]>(32 * 0x4000);
  EXPECT_EQ(32u * 0x4000, cpr_image_bytes());
  pbCartridgeImage = nullptr;
  EXPECT_EQ(0u, cpr_image_bytes());
}
