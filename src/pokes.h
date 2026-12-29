#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

struct PokeValue {
  uint16_t address;
  uint8_t value;           // value to write; not used with needs_input
  uint8_t original_value;  // for unapply (stored when applied)
  bool needs_input;        // true if value was 256 in .POK (ask user)
};

struct Poke {
  std::string description;
  std::vector<PokeValue> values;
  bool applied = false;

  // Whether the user has to choose a value before this can be applied.
  bool needs_input() const;
};

struct PokeGame {
  std::string title;
  std::vector<Poke> pokes;
};

class PokeManager {
 public:
  std::string load(const std::string& path);
  std::string load_from_string(const std::string& content);
  const std::vector<PokeGame>& games() const;

  using WriteFn = void (*)(uint16_t addr, uint8_t val);
  using ReadFn = uint8_t (*)(uint16_t addr);

  static constexpr int kBadIndex = -1;
  static constexpr int kNeedsValue = -2;

  // Returns how many values were written, 0 if the poke was applied already,
  // kBadIndex, or kNeedsValue: the poke asks the user for a value and
  // `user_value` is empty (nothing is written then). read_fn must see the
  // memory write_fn changes, not a ROM over it: unapply() writes back what
  // it returned.
  int apply(size_t game_idx, size_t poke_idx, WriteFn write_fn, ReadFn read_fn,
            std::optional<uint8_t> user_value = std::nullopt);
  struct AppliedAll {
    int pokes = 0;          // how many were applied, or kBadIndex
    int values = 0;         // how many values they wrote
    int needing_value = 0;  // left out: they ask the user for a value
  };
  // Applies every poke that does not ask for a value.
  AppliedAll apply_all(size_t game_idx, WriteFn write_fn, ReadFn read_fn);
  int unapply(size_t game_idx, size_t poke_idx, WriteFn write_fn);
  void clear();

 private:
  std::vector<PokeGame> games_;
  std::string parse_pok(const std::string& content);
};

extern PokeManager g_poke_manager;
