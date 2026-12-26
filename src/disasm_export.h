#pragma once

// A stretch of the machine's memory as assembler source: marked data areas as
// db/dw, everything else disassembled. The Disassembly Export window (its
// preview and its file) and the IPC `disasm export` command all come from
// here, so they show the same source.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "types.h"

class DisassembledLine;
struct DataArea;

struct DisasmExportLine {
  word address = 0;
  std::string label;  // the symbol at this address, or empty
  std::string text;   // the statement, without indent or line end
  std::vector<byte> bytes;
  bool data = false;  // from a marked data area
};

// The name of an address, or empty when it has none.
using DisasmSymbolAt = std::function<std::string(word)>;

// What a listing shows of a marked data area and of an operand; the IPC
// `disasm` command uses them too.
//
// The line of the data area at `pos`, not past `last`. `bytes` gets the bytes
// the line shows, always one at least.
std::string disasm_data_line(const DataArea& area, word pos, word last,
                             std::vector<byte>& bytes);
// Puts the name of the address `line` refers to into `text` in place of the
// number, if it has one.
void disasm_name_operand(std::string& text, const DisassembledLine& line,
                         const DisasmSymbolAt& symbol_at);

// `start` to `end` inclusive, at most `max_lines` lines. An empty `symbol_at`
// means no labels and no names in operands.
std::vector<DisasmExportLine> disasm_export_lines(
    word start, word end, const DisasmSymbolAt& symbol_at,
    std::size_t max_lines = SIZE_MAX);

// The same as the text of a source file. `with_bytes` puts the address and
// the bytes in a comment behind each statement.
std::string disasm_export_source(word start, word end,
                                 const DisasmSymbolAt& symbol_at,
                                 bool with_bytes);
