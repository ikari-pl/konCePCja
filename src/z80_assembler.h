#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "types.h"

struct AsmError {
  int line;  // 1-based source line number
  std::string message;
};

struct AsmResult {
  bool success;
  std::vector<AsmError> errors;
  // Lines that assemble but are probably not what was meant; each message
  // starts with "warning:". They do not stop the program from being written.
  std::vector<AsmError> warnings;
  std::map<std::string, word> symbols;
  // The labels alone, spelt as in the source: names for addresses. An EQU or
  // DEFL constant is none, so it does not belong in a debugger's symbols.
  std::vector<std::pair<word, std::string>> labels;
  word start_addr;    // lowest address written
  word end_addr;      // highest address written + 1
  int bytes_written;  // 0 when there were errors: then nothing is written
  bool machine_busy = false;  // the commit could not have the machine
};

// How assemble() puts its bytes into the machine: runs write(), which writes
// `bytes` bytes, as one change, held the way the calling thread has to hold
// the machine (beads-tddf). False when the machine could not be had; write()
// did not run then.
using AsmCommit =
    std::function<bool(std::size_t bytes, const std::function<void()>& write)>;

class Z80Assembler {
 public:
  // Assemble source text and write it to CPC memory through `commit`, unless
  // there was an error
  AsmResult assemble(const std::string& source, const AsmCommit& commit);

  // Assemble but don't write to memory (dry run)
  AsmResult check(const std::string& source);

  // Expression evaluator — left-to-right (Maxam compat)
  // Public for testing
  static bool eval_expr(const std::string& expr,
                        const std::map<std::string, word>& symbols,
                        word current_addr, int32_t& result, std::string& error);

  // Whether an uppercased word is an assembler directive (ORG, DEFB, ...).
  static bool is_directive(const std::string& mnemonic);

  // The label a statement starts with; no name when it has none. `statement`
  // has no blanks in front and no comment.
  struct Label {
    std::string name;
    std::size_t end = 0;  // where the rest of the statement starts
    bool colon = false;   // a ':' marks it, which `end` is behind
  };
  static Label split_label(const std::string& statement);

  // The end of the quoted text that opens at s[i], or i when none does. An
  // apostrophe right after a letter or digit belongs to the word (AF'), and one
  // with no partner is a character literal without its closing quote.
  static std::size_t quoted_end(const std::string& s, std::size_t i);

 private:
  struct Line {
    int number = 0;  // 1-based source line number
    std::string label;
    std::string mnemonic;     // uppercased
    std::string operands;     // raw operand string (whitespace-trimmed)
    bool bare_label = false;  // the label is all there is, without a ':'
    // Set by pass 1
    int size = 0;       // bytes; pass 2 has to emit exactly these
    bool bad = false;   // pass 1 reported this line
    std::string error;  // why an instruction has no size
  };

  std::vector<Line> parse(const std::string& source);

  AsmResult build(const std::string& source,
                  std::vector<std::pair<word, byte>>& writes);

  // Measure every line and find the value of every symbol. False when they
  // never settle; the lines with an error of their own are marked bad.
  bool pass1(std::vector<Line>& lines, std::map<std::string, word>& symbols,
             std::vector<AsmError>& errors);

  // One round of pass 1; returns how many lines could not be resolved.
  size_t place_lines(std::vector<Line>& lines,
                     std::map<std::string, word>& symbols,
                     std::vector<AsmError>& errors);

  // Encode the lines. Takes its own copy of the symbols: DEFL changes them
  // from line to line.
  void pass2(const std::vector<Line>& lines,
             std::map<std::string, word> symbols, AsmResult& result,
             std::vector<std::pair<word, byte>>& writes);

  static void find_stray_labels(const std::vector<Line>& lines,
                                std::vector<AsmError>& warnings);

  // Instruction size calculation (pass 1) — returns byte count, 0 on error
  int instruction_size(const std::string& mnemonic, const std::string& operands,
                       std::string& error);

  // Instruction encoding (pass 2) — returns encoded bytes
  bool encode_instruction(const std::string& mnemonic,
                          const std::string& operands,
                          const std::map<std::string, word>& symbols,
                          word current_addr, std::vector<byte>& output,
                          std::string& error);

  // Directive helpers; the size is -1 on error
  int directive_size(const Line& line,
                     const std::map<std::string, word>& symbols,
                     word current_addr, std::string& error);
  bool encode_directive(const Line& line,
                        const std::map<std::string, word>& symbols,
                        word current_addr, std::vector<byte>& output,
                        std::string& error);
};

extern Z80Assembler g_assembler;
