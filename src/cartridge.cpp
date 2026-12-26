// konCePCja — loading of Plus-range cartridge files (.cpr, PicoGX .xpr).

#include "cartridge.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "errors.h"
#include "log.h"
#include "types.h"

constexpr dword CARTRIDGE_NB_PAGES = 32;  // one 512 KiB block
constexpr dword CARTRIDGE_PAGE_SIZE = 16 * 1024;
constexpr dword CARTRIDGE_MAX_SIZE = CARTRIDGE_NB_PAGES * CARTRIDGE_PAGE_SIZE;
// A PicoGX .xpr: up to three blocks of 32 pages (its firmware's 1.5 MiB).
constexpr dword XPR_MAX_PAGES = 3 * CARTRIDGE_NB_PAGES;

// The parsed cartridge image (sequential 16 KiB pages: 32 for a .cpr or a
// one-block .xpr, 96 for a larger .xpr) and a per-page pointer table into
// its first block. Consumed by the board bring-up (Plus boot) and the ROM
// banking code.
extern std::unique_ptr<byte[]> pbCartridgeImage;
std::unique_ptr<byte[]> pbCartridgeImage = nullptr;
extern byte* pbCartridgePages[CARTRIDGE_NB_PAGES];
byte* pbCartridgePages[CARTRIDGE_NB_PAGES] = {nullptr};

extern byte* pbROMlo;

namespace {

dword cartridge_pages = 0;  // pages in the image cartridge_init installed
const byte* cartridge_paged = nullptr;  // ...and that image

// Makes `image` (`pages` pages) the cartridge and rebuilds the page table.
void cartridge_init(std::unique_ptr<byte[]> image, dword pages) {
  // The board goes on using the outgoing image until the new one is attached,
  // and a debugger window may be reading through it: it lives until the next
  // cartridge.
  static std::unique_ptr<byte[]> outgoing;
  outgoing = std::move(pbCartridgeImage);
  pbCartridgeImage = std::move(image);
  cartridge_pages = pages;
  cartridge_paged = pbCartridgeImage.get();
  for (dword i = 0; i < CARTRIDGE_NB_PAGES; ++i) {
    pbCartridgePages[i] = &pbCartridgeImage[i * CARTRIDGE_PAGE_SIZE];
  }
}

dword read_le32(const byte* p) {
  return static_cast<dword>(p[0]) | (static_cast<dword>(p[1]) << 8) |
         (static_cast<dword>(p[2]) << 16) | (static_cast<dword>(p[3]) << 24);
}

// Reads the remaining stream content into a byte vector.
std::vector<byte> slurp(std::FILE* pfile) {
  std::vector<byte> data;
  byte buffer[16384];
  size_t read;
  while ((read = std::fread(buffer, 1, sizeof(buffer), pfile)) > 0) {
    data.insert(data.end(), buffer, buffer + read);
  }
  return data;
}

// A PicoGX .xpr (RASM's BUILDCPR EXTENDED, the layout PicoGX firmware 1.2.2
// loads): "RIFF" <le32 size> "CXME", an "NBBK" chunk of 2 bytes 00 20 (32
// pages a block - the only value the firmware takes), then "CX" <hi> <lo>
// chunks of 16 KiB, page hi * 256 + lo. Measured on a GX4000 + PicoGX
// (test/cartridge/xpr/): a file of more than 32 pages switches blocks; one
// of 1-32 pages never does, so it loads as a .cpr would. Pages the file
// lacks are not defined by it: a PicoGX serves what an earlier cart left in
// its memory. They read 0x00 here.
int xpr_parse(const std::vector<byte>& data, dword totalSize,
              std::unique_ptr<byte[]>& image, dword& pages) {
  constexpr size_t kHeader = 12;
  constexpr size_t kChunkHeader = 8;
  // The RIFF size is the file's word, so it is compared without adding to it
  // (totalSize + 8 wraps on a 32-bit build). cpr_load checked the 12 bytes of
  // header.
  const size_t end = totalSize > data.size() - 8
                         ? data.size()
                         : static_cast<size_t>(totalSize) + 8;
  std::vector<bool> present(XPR_MAX_PAGES, false);
  std::unique_ptr<byte[]> img(
      new byte[static_cast<size_t>(XPR_MAX_PAGES) * CARTRIDGE_PAGE_SIZE]());
  bool nbbk = false;
  dword top = 0;  // highest page + 1
  size_t cursor = kHeader;
  while (cursor + kChunkHeader <= end) {
    const byte* chunk = data.data() + cursor;
    const dword size = read_le32(chunk + 4);
    cursor += kChunkHeader;
    // Compared without adding: on a 32-bit build cursor + size wraps.
    if (size > data.size() - cursor) {
      LOG_DEBUG("XPR: chunk past the end of the file");
      return ERR_CPR_INVALID;
    }
    if (std::memcmp(chunk, "NBBK", 4) == 0) {
      if (size != 2 || chunk[8] != 0x00 || chunk[9] != 0x20) {
        LOG_DEBUG("XPR: NBBK is not 32 pages a block");
        return ERR_CPR_INVALID;
      }
      nbbk = true;
    } else if (chunk[0] == 'C' && chunk[1] == 'X') {
      const dword page = (static_cast<dword>(chunk[2]) << 8) | chunk[3];
      if (!nbbk) {
        LOG_DEBUG("XPR: a page before NBBK");
        return ERR_CPR_INVALID;
      }
      if (size != CARTRIDGE_PAGE_SIZE) {
        LOG_DEBUG("XPR: page " << page << " is " << size << " bytes");
        return ERR_CPR_INVALID;
      }
      if (page >= XPR_MAX_PAGES || present[page]) {
        LOG_DEBUG("XPR: page " << page << " out of range or twice");
        return ERR_CPR_INVALID;
      }
      present[page] = true;
      std::memcpy(&img[static_cast<size_t>(page) * CARTRIDGE_PAGE_SIZE],
                  data.data() + cursor, CARTRIDGE_PAGE_SIZE);
      top = std::max(top, page + 1);
    } else {
      LOG_DEBUG("XPR: chunk '" << std::string(chunk, chunk + 4) << "' skipped");
    }
    cursor += size;
    if ((size & 1) != 0 && cursor < data.size()) ++cursor;  // RIFF pad
  }
  if (top == 0) {
    LOG_DEBUG("XPR: no pages");
    return ERR_CPR_INVALID;
  }
  pages = top > CARTRIDGE_NB_PAGES ? XPR_MAX_PAGES : CARTRIDGE_NB_PAGES;
  dword missing = 0;
  for (dword i = 0; i < pages; ++i) {
    if (!present[i]) ++missing;
  }
  if (missing != 0 && pages == XPR_MAX_PAGES) {
    LOG_INFO("XPR: " << missing << " of the " << pages
                     << " pages are not in the file; they read 0x00 here "
                        "(a PicoGX serves what an earlier cart left there)");
  }
  image = std::move(img);
  return 0;
}

}  // namespace

size_t cpr_image_bytes() {
  if (pbCartridgeImage == nullptr) return 0;
  // An image put in place by other means than cpr_load (a test's own) is
  // what one always was before .xpr: one block of 32 pages.
  if (pbCartridgeImage.get() != cartridge_paged) return CARTRIDGE_MAX_SIZE;
  return static_cast<size_t>(cartridge_pages) * CARTRIDGE_PAGE_SIZE;
}

void cpr_eject() {
  pbCartridgeImage = nullptr;
  cartridge_pages = 0;
  cartridge_paged = nullptr;
  for (auto& page : pbCartridgePages) {
    page = nullptr;
  }
}

int cpr_load(const std::string& filename) {
  LOG_DEBUG("cpr_load " << filename);
  std::FILE* pfile = std::fopen(filename.c_str(), "rb");
  if (pfile == nullptr) {
    LOG_DEBUG("File not found: " << filename);
    return ERR_FILE_NOT_FOUND;
  }
  int const iRetCode = cpr_load(pfile);
  std::fclose(pfile);
  return iRetCode;
}

int cpr_load(std::FILE* pfile) {
  constexpr dword CPR_HEADER_SIZE = 12;
  constexpr dword CPR_CHUNK_HEADER_SIZE = 8;

  const std::vector<byte> data = slurp(pfile);

  // RIFF container header: "RIFF" <le32 size> "AMS!"
  if (data.size() < CPR_HEADER_SIZE) {
    LOG_DEBUG("Cartridge file less than " << CPR_HEADER_SIZE
                                          << " bytes long !");
    return ERR_CPR_INVALID;
  }
  if (std::memcmp(data.data(), "RIFF", 4) != 0) {
    LOG_DEBUG("Cartridge file is not a RIFF file");
    return ERR_CPR_INVALID;
  }
  const dword totalSize = read_le32(data.data() + 4);
  if (std::memcmp(data.data() + 8, "CXME", 4) == 0) {
    std::unique_ptr<byte[]> image;
    dword pages = 0;
    int const rc = xpr_parse(data, totalSize, image, pages);
    if (rc != 0) return rc;
    cartridge_init(std::move(image), pages);
    pbROMlo = &pbCartridgeImage[0];
    return 0;
  }
  if (std::memcmp(data.data() + 8, "AMS!", 4) != 0) {
    LOG_DEBUG("Cartridge file is not a CPR file");
    return ERR_CPR_INVALID;
  }
  LOG_DEBUG("CPR size: " << totalSize);

  // Parsed into an image of its own, and made the cartridge only once it is
  // whole: a file that is refused leaves the one in the port where it was.
  std::unique_ptr<byte[]> image(
      new byte[CARTRIDGE_MAX_SIZE]());  // value-initialized

  // Walk the chunks. `cursor` mirrors the historical file position;
  // `offset` keeps the historical loop bound (header size + declared chunk
  // sizes, unpadded) so any CPR that loaded before still loads bit-for-bit.
  size_t cursor = CPR_HEADER_SIZE;
  dword offset = CPR_HEADER_SIZE;
  dword cartridgeOffset = 0;
  while (offset < totalSize) {
    if (cursor + CPR_CHUNK_HEADER_SIZE > data.size()) {
      LOG_DEBUG("Failed reading chunk header");
      return ERR_CPR_INVALID;
    }
    const byte* chunkHeader = data.data() + cursor;
    cursor += CPR_CHUNK_HEADER_SIZE;
    offset += CPR_CHUNK_HEADER_SIZE;

    const dword chunkSize = read_le32(chunkHeader + 4);
    LOG_DEBUG("Chunk '" << std::string(chunkHeader, chunkHeader + 4)
                        << "' at offset " << offset << " of size "
                        << chunkSize);

    // A page chunk is normally 16 KiB. Smaller chunks leave the rest of the
    // page zeroed; larger chunks are truncated to the page and the excess
    // (plus the RIFF pad byte for odd sizes) is skipped.
    dword chunkKept = std::min(chunkSize, CARTRIDGE_PAGE_SIZE);
    if (chunkKept % 2 != 0) {
      ++chunkKept;  // odd chunk: the RIFF pad byte rides along
    }
    if (chunkKept == 0) continue;  // empty chunks exist in the wild

    if (cartridgeOffset + CARTRIDGE_PAGE_SIZE > CARTRIDGE_MAX_SIZE) {
      LOG_DEBUG("Maximum cartridge size exceeded ! (" << CARTRIDGE_MAX_SIZE
                                                      << " bytes)");
      return ERR_CPR_INVALID;
    }
    if (cursor + chunkKept > data.size()) {
      LOG_DEBUG("Failed reading chunk content");
      return ERR_CPR_INVALID;
    }
    std::memcpy(&image[cartridgeOffset], data.data() + cursor, chunkKept);
    cursor += chunkKept;
    if (chunkKept >= CARTRIDGE_PAGE_SIZE && chunkKept < chunkSize) {
      LOG_DEBUG("This chunk is bigger than the max allowed size !!!");
      cursor += ((static_cast<size_t>(chunkSize) + 1) & ~size_t{1}) -
                chunkKept;  // skip the excess + pad
      if (cursor > data.size()) {
        LOG_DEBUG("Failed skipping excessive chunk content");
        return ERR_CPR_INVALID;
      }
    }
    cartridgeOffset += CARTRIDGE_PAGE_SIZE;
    offset += chunkSize;
  }
  LOG_DEBUG("Final offset: " << offset);
  LOG_DEBUG("Final cartridge offset: " << cartridgeOffset);
  cartridge_init(std::move(image), CARTRIDGE_NB_PAGES);
  pbROMlo = &pbCartridgeImage[0];
  return 0;
}
