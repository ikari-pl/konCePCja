#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// DK'Tronics Silicon Disc: 256K battery-backed RAM
// Occupies expansion banks 4-7 (4 banks x 64K each)
// Memory persists across emulator resets (simulating battery backup)

constexpr int SILICON_DISC_BANKS = 4;       // banks 4-7
constexpr int SILICON_DISC_FIRST_BANK = 4;  // first bank index
constexpr size_t SILICON_DISC_BANK_SIZE = 65536;
constexpr size_t SILICON_DISC_SIZE =
    SILICON_DISC_BANKS * SILICON_DISC_BANK_SIZE;  // 256K

struct SiliconDisc {
  bool enabled;
  uint8_t* data;  // 256K buffer, NOT cleared on reset

  SiliconDisc() : enabled(false), data(nullptr) {}

  // Get pointer to a specific bank's 64K region (bank_index 0-3, mapped from
  // expansion banks 4-7)
  uint8_t* bank_ptr(int bank_index) const {
    if (!data || bank_index < 0 || bank_index >= SILICON_DISC_BANKS)
      return nullptr;
    return data + (bank_index * SILICON_DISC_BANK_SIZE);
  }

  // Check if an expansion bank number falls in the Silicon Disc range
  bool owns_bank(int expansion_bank) const {
    return enabled && expansion_bank >= SILICON_DISC_FIRST_BANK &&
           expansion_bank < SILICON_DISC_FIRST_BANK + SILICON_DISC_BANKS;
  }
};

// Allocate/free Silicon Disc buffer
void silicon_disc_init(SiliconDisc& sd);
void silicon_disc_free(SiliconDisc& sd);

// Clear Silicon Disc contents (like removing the battery)
void silicon_disc_clear(SiliconDisc& sd);

// Save/load Silicon Disc contents to/from file
bool silicon_disc_save(const SiliconDisc& sd, const std::string& path);
bool silicon_disc_load(SiliconDisc& sd, const std::string& path);

// The file the disc's contents outlive the process in; "" (the default) for
// none. Set at startup.
void silicon_disc_keep_in(const std::string& path);
// Selects `kept` for persistence and copies `name` there from the
// first of `places` that has it. A file already at `kept` stays, and a copy
// that fails is logged. Restore then reads the original, and store retries
// the copy with the current contents. True if the initial copy succeeded.
bool silicon_disc_adopt(const std::vector<std::filesystem::path>& places,
                        const std::string& name,
                        const std::filesystem::path& kept);
// Fills the disc from that file, the first time it is called after
// silicon_disc_keep_in().
void silicon_disc_restore(SiliconDisc& sd);
// Writes the contents to that file when they are not what it has. A file that
// is no Silicon Disc image is left alone.
void silicon_disc_store(const SiliconDisc& sd);

extern SiliconDisc g_silicon_disc;
