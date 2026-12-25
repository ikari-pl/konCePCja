#include "cartridge.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "errors.h"
#include "koncepcja.h"
#include "slotshandler.h"
#include "types.h"

extern t_CPC CPC;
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

// The port keeps its cartridge, so nobody is told it holds something else.
TEST_F(Cartridge, ARefusedCartridgeIsNoMediaChange) {
  t_CPC const saved = CPC;
  CPC.model = 3;
  t_slot good;
  good.drive = DRIVE::CARTRIDGE;
  good.file = "test/cartridge/dummy.cpr";
  ASSERT_EQ(0, file_load(good));
  uint64_t const generation = media_generation(MediaSlot::Cartridge);
  std::string const path = media_state(MediaSlot::Cartridge).path;

  t_slot bad = good;
  bad.file = "test/cartridge/invalid_noams.cpr";
  EXPECT_NE(0, file_load(bad));
  EXPECT_EQ(generation, media_generation(MediaSlot::Cartridge));
  EXPECT_TRUE(media_state(MediaSlot::Cartridge).present);
  EXPECT_EQ(path, media_state(MediaSlot::Cartridge).path);

  cpr_eject();
  media_note(MediaSlot::Cartridge, false, "");
  CPC = saved;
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

// A debugger window may be reading through the board's pointer to the image
// while another cartridge is loaded: it is freed only by the load after that.
TEST_F(Cartridge, TheOutgoingCartridgeStaysReadableUntilTheNextLoad) {
  ASSERT_EQ(0, cpr_load("test/cartridge/dummy.cpr"));
  const byte* const first = pbCartridgeImage.get();
  ASSERT_EQ(0, cpr_load("test/cartridge/dummy.cpr"));
  EXPECT_NE(first, pbCartridgeImage.get());
  EXPECT_EQ('t', first[0]);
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

// Insert `chunk` right after the NBBK chunk (file offset 22) and add its
// length to the RIFF size.
std::vector<byte> with_chunk_after_nbbk(std::vector<byte> file,
                                        const std::vector<byte>& chunk) {
  file.insert(file.begin() + 22, chunk.begin(), chunk.end());
  dword riff = 0;
  for (int i = 0; i < 4; ++i)
    riff |= static_cast<dword>(file[4 + i]) << (8 * i);
  riff += static_cast<dword>(chunk.size());
  for (int i = 0; i < 4; ++i) file[4 + i] = static_cast<byte>(riff >> (8 * i));
  return file;
}

std::vector<byte> chunk_header(const char* id, dword size) {
  std::vector<byte> c(id, id + 4);
  put_le32(c, size);
  return c;
}

TEST_F(Cartridge, XprNbbkMustBeTwoBytesOfZeroAndThirtyTwo) {
  ASSERT_EQ(0, cpr_load("test/cartridge/dummy.cpr"));
  const byte* const image = pbCartridgeImage.get();
  std::vector<byte> hi = xpr_file(pages(33));
  hi[20] = 0x01;  // NBBK 01 20
  EXPECT_EQ(ERR_CPR_INVALID, load_bytes(hi));
  std::vector<byte> three = xpr_file(pages(33));
  three[16] = 3;  // NBBK of 3 bytes
  EXPECT_EQ(ERR_CPR_INVALID, load_bytes(three));
  EXPECT_EQ(image, pbCartridgeImage.get());
}

// A chunk the loader does not know is skipped, with the RIFF pad byte an
// odd size carries: the pages after it land where they belong.
TEST_F(Cartridge, XprSkipsAnUnknownChunkAndItsPadByte) {
  std::vector<byte> junk = chunk_header("JUNK", 5);
  junk.insert(junk.end(), {1, 2, 3, 4, 5, 0});  // 5 bytes and the pad
  ASSERT_EQ(0, load_bytes(with_chunk_after_nbbk(xpr_file(pages(40)), junk)));
  ASSERT_EQ(96u * 0x4000, cpr_image_bytes());
  EXPECT_EQ(1, pbCartridgeImage[0]);
  EXPECT_EQ(40, pbCartridgeImage[39 * 0x4000 + 0x3FFF]);
}

// A last chunk may end exactly at the end of the file, an odd one with no
// pad byte after it too; one byte more than the file holds is refused.
TEST_F(Cartridge, XprLastChunkMayEndAtTheEndOfTheFile) {
  std::vector<byte> file = xpr_file(pages(2));
  std::vector<byte> tail = chunk_header("JUNK", 5);
  tail.insert(tail.end(), {1, 2, 3, 4, 5});  // no pad byte
  file.insert(file.end(), tail.begin(), tail.end());
  const dword riff = static_cast<dword>(file.size() - 8);
  for (int i = 0; i < 4; ++i) file[4 + i] = static_cast<byte>(riff >> (8 * i));
  ASSERT_EQ(0, load_bytes(file));
  EXPECT_EQ(2, pbCartridgeImage[0x4000 + 0x3FFF]);
  file[file.size() - 9] = 6;  // the chunk now claims 6 bytes; 5 are there
  EXPECT_EQ(ERR_CPR_INVALID, load_bytes(file));
}

// The RIFF size field is not trusted: one larger than the file (4 GB - 1
// wraps when 8 is added on a 32-bit build) loads what the file holds, and
// one smaller ends the file there.
TEST_F(Cartridge, XprRiffSizeLargerOrSmallerThanTheFile) {
  std::vector<byte> big = xpr_file(pages(2));
  for (int i = 4; i < 8; ++i) big[i] = 0xFF;
  ASSERT_EQ(0, load_bytes(big));
  EXPECT_EQ(2, pbCartridgeImage[0x4000]);
  std::vector<byte> small = xpr_file(pages(2));
  small[4] = 14;  // "CXME" and the NBBK chunk only
  small[5] = small[6] = small[7] = 0;
  EXPECT_EQ(ERR_CPR_INVALID, load_bytes(small)) << "no pages inside it";
}

// A chunk that claims almost 4 GB: cursor + size wraps on a 32-bit build,
// which once passed the bounds check and walked the cursor backwards for
// ever. It is refused on every build (only a 32-bit one took it before, so
// only there can this test fail).
TEST_F(Cartridge, XprChunkSizeNearFourGigabytesIsRefused) {
  ASSERT_EQ(0, cpr_load("test/cartridge/dummy.cpr"));
  const byte* const image = pbCartridgeImage.get();
  for (dword const size : {0xFFFFFFF8u, 0xFFFFFFFFu, 0xFFFFFFECu}) {
    const std::vector<byte> file =
        with_chunk_after_nbbk(xpr_file(pages(2)), chunk_header("JUNK", size));
    EXPECT_EQ(ERR_CPR_INVALID, load_bytes(file)) << "size " << size;
    EXPECT_EQ(image, pbCartridgeImage.get()) << "size " << size;
  }
}

// The carts that measured the switch on a GX4000 + PicoGX
// (test/cartridge/xpr/README.md), as the assembler and build.py wrote them.
// Bank k of block b carries "XPRT" b k (32b+k) ~(32b+k) at 0x3F00, and bank
// 0 of block b ends B0+b D0+b C9 F0+b.
TEST_F(Cartridge, TheHardwareTestCartsLoadWithEveryBankInPlace) {
  struct Cart {
    const char* name;
    int banks;  // in the file
    size_t image_pages;
  };
  const Cart carts[] = {
      {"xpr_test.xpr", 96, 96}, {"xpr_ctrl.cpr", 32, 32},
      {"xpr_q96.xpr", 96, 96},  {"xpr_q64.xpr", 64, 96},
      {"xpr_q40.xpr", 40, 96},  {"xpr_q32.xpr", 32, 32},
  };
  for (const Cart& cart : carts) {
    SCOPED_TRACE(cart.name);
    ASSERT_EQ(0, cpr_load(std::string("test/cartridge/xpr/") + cart.name));
    ASSERT_EQ(cart.image_pages * 0x4000, cpr_image_bytes());
    for (int g = 0; g < cart.banks; ++g) {
      const byte* const sig = &pbCartridgeImage[g * 0x4000 + 0x3F00];
      const byte want[8] = {'X',
                            'P',
                            'R',
                            'T',
                            static_cast<byte>(g / 32),
                            static_cast<byte>(g % 32),
                            static_cast<byte>(g),
                            static_cast<byte>(~g)};
      ASSERT_TRUE(std::equal(want, want + 8, sig)) << "bank " << g;
    }
    for (int b = 0; b * 32 < cart.banks; ++b) {
      const byte* const top = &pbCartridgeImage[b * 32 * 0x4000 + 0x3FFC];
      EXPECT_EQ(0xB0 + b, top[0]) << "block " << b;
      EXPECT_EQ(0xD0 + b, top[1]) << "block " << b;
      EXPECT_EQ(0xC9, top[2]) << "block " << b;
      EXPECT_EQ(0xF0 + b, top[3]) << "block " << b;
    }
    for (size_t g = cart.banks; g < cart.image_pages; ++g)
      ASSERT_EQ(0, pbCartridgeImage[g * 0x4000 + 0x3F00]) << "bank " << g;
  }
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
