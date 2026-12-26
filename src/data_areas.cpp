#include "data_areas.h"

#include <algorithm>
#include <iomanip>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>

DataAreaManager g_data_areas;

void DataAreaManager::mark(uint16_t start, uint16_t end, DataType type,
                           const std::string& label) {
  std::scoped_lock const lock(mutex_);
  // Remove any existing areas that overlap with the new one
  auto it = areas_.begin();
  while (it != areas_.end()) {
    if (it->second.start <= end && it->second.end >= start) {
      it = areas_.erase(it);
    } else {
      ++it;
    }
  }
  areas_[start] = DataArea{start, end, type, label};
}

void DataAreaManager::clear(uint16_t start) {
  std::scoped_lock const lock(mutex_);
  areas_.erase(start);
}

void DataAreaManager::clear_all() {
  std::scoped_lock const lock(mutex_);
  areas_.clear();
}

std::vector<DataArea> DataAreaManager::list() const {
  std::scoped_lock const lock(mutex_);
  std::vector<DataArea> result;
  result.reserve(areas_.size());
  for (const auto& kv : areas_) {
    result.push_back(kv.second);
  }
  return result;
}

std::optional<DataArea> DataAreaManager::find(uint16_t addr) const {
  std::scoped_lock const lock(mutex_);
  // O(log N) binary search using map ordering by start address
  auto it = areas_.upper_bound(addr);
  if (it == areas_.begin()) return std::nullopt;
  --it;
  if (addr >= it->second.start && addr <= it->second.end) {
    return it->second;
  }
  return std::nullopt;
}

std::string DataAreaManager::format_at(uint16_t addr, const uint8_t* mem,
                                       size_t mem_size,
                                       int* bytes_consumed) const {
  int consumed = 0;
  std::string line;
  if (std::optional<DataArea> const area = find(addr))
    line = format_area(*area, addr, mem, mem_size, consumed);
  if (bytes_consumed) *bytes_consumed = consumed;
  return line;
}

std::string DataAreaManager::format_area(const DataArea& area, uint16_t addr,
                                         const uint8_t* mem, size_t mem_size,
                                         int& bytes_consumed) {
  std::ostringstream oss;
  oss << std::hex << std::uppercase << std::setfill('0');
  int consumed = 0;

  switch (area.type) {
    case DataType::BYTES: {
      oss << "db ";
      int const remaining =
          static_cast<int>(area.end) - static_cast<int>(addr) + 1;
      int const count = std::min(remaining, 8);
      for (int i = 0; i < count; i++) {
        if (static_cast<size_t>(i) >= mem_size) break;
        if (i > 0) oss << ",";
        oss << '$' << std::setw(2) << static_cast<int>(mem[i]);
        consumed++;
      }
      break;
    }
    case DataType::WORDS: {
      int const remaining_bytes =
          static_cast<int>(area.end) - static_cast<int>(addr) + 1;
      if (remaining_bytes == 1 || mem_size == 1) {
        // The last byte of an odd-sized area is no word.
        oss << "db $" << std::setw(2) << static_cast<int>(mem[0]);
        consumed = 1;
        break;
      }
      oss << "dw ";
      int const word_count = std::min(remaining_bytes / 2, 4);
      for (int i = 0; i < word_count; i++) {
        size_t const off = static_cast<size_t>(i * 2);
        if (off + 1 >= mem_size) break;
        if (i > 0) oss << ",";
        uint16_t const w =
            static_cast<uint16_t>(mem[off] | (mem[off + 1] << 8));
        oss << '$' << std::setw(4) << w;
        consumed += 2;
      }
      break;
    }
    case DataType::TEXT: {
      oss << "db ";
      int const remaining =
          static_cast<int>(area.end) - static_cast<int>(addr) + 1;
      int const count = std::min(remaining, 64);
      bool in_string = false;
      bool first = true;
      for (int i = 0; i < count; i++) {
        if (static_cast<size_t>(i) >= mem_size) break;
        uint8_t const c = mem[i];
        // A quote would end the string, so it goes out as a number.
        if (c >= 0x20 && c < 0x7F && c != '"') {
          if (!in_string) {
            if (!first) oss << ",";
            oss << "\"";
            in_string = true;
          }
          oss << static_cast<char>(c);
        } else {
          if (in_string) {
            oss << "\"";
            in_string = false;
          }
          if (!first) oss << ",";
          oss << '$' << std::setw(2) << static_cast<int>(c);
        }
        first = false;
        consumed++;
      }
      if (in_string) oss << "\"";
      break;
    }
  }

  bytes_consumed = consumed;
  return oss.str();
}
