#include "pokes.h"

#include <algorithm>
#include <climits>
#include <iterator>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "fileutils.h"

PokeManager g_poke_manager;

bool Poke::needs_input() const {
  return std::any_of(values.begin(), values.end(),
                     [](const PokeValue& v) { return v.needs_input; });
}

std::string PokeManager::load(const std::string& path) {
  std::string content;
  if (!file_read_all(path, content)) return "cannot read file";
  return load_from_string(content);
}

std::string PokeManager::load_from_string(const std::string& content) {
  games_.clear();
  std::string const error = parse_pok(content);
  if (!error.empty()) games_.clear();  // not the part before the bad line
  return error;
}

const std::vector<PokeGame>& PokeManager::games() const { return games_; }

void PokeManager::clear() { games_.clear(); }

namespace {
size_t field_count(const std::string& text) {
  std::istringstream fields(text);
  return static_cast<size_t>(
      std::distance(std::istream_iterator<std::string>(fields), {}));
}
}  // namespace

// Two layouts share the letters. The usual one has one cheat per N line, and
// its value lines are M (more follow) and Z (the last one); a bare Y ends the
// file. The other groups cheats under a game: N is the game, M a cheat's
// title, and its value lines are Z (more follow) and Y (the last one).
std::string PokeManager::parse_pok(const std::string& content) {
  std::istringstream stream(content);
  std::string line;
  PokeGame* current_game = nullptr;
  Poke* current_poke = nullptr;

  while (std::getline(stream, line)) {
    // Strip trailing CR if present
    if (!line.empty() && line.back() == '\r') line.pop_back();
    // Skip empty lines
    if (line.empty()) continue;

    char const prefix = line[0];
    std::string const rest = line.substr(1);

    if (prefix == 'N') {
      // New game
      PokeGame game;
      game.title = rest;
      games_.push_back(std::move(game));
      current_game = &games_.back();
      current_poke = nullptr;
      continue;
    }
    if (prefix == 'Y' && rest.find_first_not_of(" \t") == std::string::npos) {
      break;  // end of the file
    }
    if (prefix != 'M' && prefix != 'Z' && prefix != 'Y') {
      continue;  // Unknown prefix, skip (be lenient)
    }

    std::istringstream vals(rest);
    std::vector<unsigned long long> numbers;
    unsigned long long number = 0;
    while (numbers.size() < 4 && vals >> number) numbers.push_back(number);
    bool const too_long = numbers.size() < 4 && number == ULLONG_MAX;

    // An M line of three numbers or more is a value line; fewer are a title,
    // as in "M1942".
    bool const is_title =
        prefix == 'M' &&
        ((numbers.size() < 3 && field_count(rest) < 3) ||
         rest.find_first_not_of("0123456789- \t") != std::string::npos);
    if (is_title) {
      // New poke (cheat) within current game
      if (!current_game) return "M line before any N line";
      Poke poke;
      poke.description = rest;
      current_game->pokes.push_back(std::move(poke));
      current_poke = &current_game->pokes.back();
    } else {
      // Poke value line
      if (!current_poke && current_game && current_game->pokes.empty()) {
        // No M title: the N line named the cheat itself.
        Poke poke;
        poke.description = current_game->title;
        current_game->pokes.push_back(std::move(poke));
        current_poke = &current_game->pokes.back();
      }
      if (!current_poke) return "value line before any N or M line: " + line;
      // "bank address value original", or the same without the bank. The bank
      // is a Spectrum 128 page (8 = any), which says nothing about a CPC: the
      // poke goes to the memory that is paged in.
      if (too_long) return "address or value out of range: " + line;
      if (numbers.size() < 3) return "invalid poke value line: " + line;
      size_t const first = numbers.size() - 3;
      unsigned long long const addr = numbers[first];
      unsigned long long const value = numbers[first + 1];
      unsigned long long const orig = numbers[first + 2];
      if (addr > 0xFFFF || value > 256)
        return "address or value out of range: " + line;
      PokeValue pv;
      pv.address = static_cast<uint16_t>(addr);
      if (value == 256) {
        pv.value = 0;  // the user chooses it: see apply()
        pv.needs_input = true;
      } else {
        pv.value = static_cast<uint8_t>(value);
        pv.needs_input = false;
      }
      pv.original_value = static_cast<uint8_t>(orig);
      current_poke->values.push_back(pv);
      // Y = last value in this poke. After a Z more may follow; the next N or
      // M title starts another poke in either layout.
      if (prefix == 'Y') current_poke = nullptr;
    }
  }

  if (games_.empty()) return "no games found in file";
  return "";  // success
}

int PokeManager::apply(size_t game_idx, size_t poke_idx, WriteFn write_fn,
                       ReadFn read_fn, std::optional<uint8_t> user_value) {
  if (game_idx >= games_.size()) return kBadIndex;
  auto& game = games_[game_idx];
  if (poke_idx >= game.pokes.size()) return kBadIndex;
  auto& poke = game.pokes[poke_idx];
  if (poke.applied) return 0;
  if (poke.needs_input() && !user_value) return kNeedsValue;

  for (auto& val : poke.values) {
    // Save the current value for unapply
    val.original_value = read_fn(val.address);
    write_fn(val.address, val.needs_input ? *user_value : val.value);
  }
  poke.applied = true;
  return static_cast<int>(poke.values.size());
}

int PokeManager::apply_all(size_t game_idx, WriteFn write_fn, ReadFn read_fn,
                           int* total_values, int* needing_value) {
  if (game_idx >= games_.size()) return -1;
  auto& game = games_[game_idx];
  int pokes_applied = 0;
  int values_total = 0;
  int left_out = 0;
  for (size_t i = 0; i < game.pokes.size(); i++) {
    int const n = apply(game_idx, i, write_fn, read_fn);
    if (n > 0) {
      pokes_applied++;
      values_total += n;
    } else if (n == kNeedsValue) {
      left_out++;
    }
  }
  if (total_values) *total_values = values_total;
  if (needing_value) *needing_value = left_out;
  return pokes_applied;
}

int PokeManager::unapply(size_t game_idx, size_t poke_idx, WriteFn write_fn) {
  if (game_idx >= games_.size()) return -1;
  auto& game = games_[game_idx];
  if (poke_idx >= game.pokes.size()) return -1;
  auto& poke = game.pokes[poke_idx];
  if (!poke.applied) return -1;

  // Backwards: when a poke writes one address twice, the first value saved is
  // the byte the game had there.
  for (auto it = poke.values.rbegin(); it != poke.values.rend(); ++it) {
    write_fn(it->address, it->original_value);
  }
  poke.applied = false;
  return static_cast<int>(poke.values.size());
}
