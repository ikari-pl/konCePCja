#include "disasm_export.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "data_areas.h"
#include "z80_disassembly.h"
#include "z80_view.h"

std::vector<DisasmExportLine> disasm_export_lines(
    word start, word end, const DisasmSymbolAt& symbol_at,
    std::size_t max_lines) {
  std::vector<DisasmExportLine> lines;
  // clang-tidy FP: disassemble_one() takes it by reference.
  // NOLINTNEXTLINE(misc-const-correctness)
  DisassembledCode code;
  std::vector<dword> entry_points;

  for (dword pos = start; pos <= end && lines.size() < max_lines;) {
    DisasmExportLine out;
    out.address = static_cast<word>(pos);
    if (symbol_at) out.label = symbol_at(out.address);

    int size = 0;
    if (std::optional<DataArea> const area = g_data_areas.find(out.address)) {
      out.data = true;
      dword const longest = area->type == DataType::TEXT ? 64 : 8;
      dword const last = std::min<dword>({area->end, end, pos + longest - 1});
      for (dword at = pos; at <= last; at++)
        out.bytes.push_back(z80_read_mem(static_cast<word>(at)));
      out.text = DataAreaManager::format_area(
          *area, out.address, out.bytes.data(), out.bytes.size(), size);
      size = std::max(size, 1);
      out.bytes.resize(size);
    } else {
      auto const line = disassemble_one(pos, code, entry_points);
      size = line.Size();
      for (int i = 0; i < size; i++)
        out.bytes.push_back(z80_read_mem(static_cast<word>(pos + i)));
      out.text = disassembled_source(line);
      if (symbol_at && !line.ref_address_string_.empty()) {
        std::string const name = symbol_at(line.ref_address_);
        auto const at = out.text.find(line.ref_address_string_);
        if (!name.empty() && at != std::string::npos)
          out.text.replace(at, line.ref_address_string_.size(), name);
      }
    }
    lines.push_back(std::move(out));
    pos += size;
  }
  return lines;
}

std::string disasm_export_source(word start, word end,
                                 const DisasmSymbolAt& symbol_at,
                                 bool with_bytes) {
  // Text data goes out in long lines; this many bytes of one are enough.
  constexpr std::size_t kCommentBytes = 8;
  char buf[16];
  snprintf(buf, sizeof(buf), "$%04X", static_cast<unsigned>(start));
  std::string source = "; Disassembly export from konCePCja\norg ";
  source += buf;
  source += "\n\n";
  for (auto const& line : disasm_export_lines(start, end, symbol_at)) {
    if (!line.label.empty()) source += line.label + ":\n";
    source += "  " + line.text;
    if (with_bytes) {
      snprintf(buf, sizeof(buf),
               "  ; %04X:", static_cast<unsigned>(line.address));
      source += buf;
      for (std::size_t i = 0; i < line.bytes.size() && i < kCommentBytes; i++) {
        snprintf(buf, sizeof(buf), " %02X",
                 static_cast<unsigned>(line.bytes[i]));
        source += buf;
      }
    }
    source += "\n";
  }
  return source;
}
