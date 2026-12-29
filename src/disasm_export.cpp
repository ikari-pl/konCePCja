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

std::string disasm_data_line(const DataArea& area, word pos, word last,
                             std::vector<byte>& bytes) {
  dword const longest = area.type == DataType::TEXT ? 64 : 8;
  dword const to = std::min<dword>({area.end, last, pos + longest - 1});
  bytes.clear();
  for (dword at = pos; at <= to; at++)
    bytes.push_back(z80_read_mem(static_cast<word>(at)));
  int size = 0;
  std::string text =
      DataAreaManager::format_area(area, pos, bytes.data(), bytes.size(), size);
  bytes.resize(std::max(size, 1));
  return text;
}

void disasm_name_operand(std::string& text, const DisassembledLine& line,
                         const DisasmSymbolAt& symbol_at) {
  if (line.ref_address_string_.empty()) return;
  std::string const name = symbol_at(line.ref_address_);
  auto const at = text.find(line.ref_address_string_);
  if (!name.empty() && at != std::string::npos)
    text.replace(at, line.ref_address_string_.size(), name);
}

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

    if (std::optional<DataArea> const area = g_data_areas.find(out.address)) {
      out.data = true;
      out.text = disasm_data_line(*area, out.address, end, out.bytes);
    } else {
      auto const line = disassemble_one(pos, code, entry_points);
      for (int i = 0; i < line.Size(); i++)
        out.bytes.push_back(z80_read_mem(static_cast<word>(pos + i)));
      out.text = disassembled_source(line);
      if (symbol_at) disasm_name_operand(out.text, line, symbol_at);
    }
    pos += out.bytes.size();
    lines.push_back(std::move(out));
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
