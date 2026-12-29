#include "z80_assembler.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <initializer_list>
#include <map>
#include <string>
#include <vector>

#include "koncepcja.h"
#include "z80_disassembly.h"
#include "z80_opcode_table.h"

extern byte *membank_read[4], *membank_write[4];
extern t_CPC CPC;

namespace {

// ── Expression evaluator tests ──

class ExprEvalTest : public ::testing::Test {
 protected:
  std::map<std::string, word> symbols;
  void SetUp() override {
    z80_opcode_table_init();
    symbols["LABEL1"] = 0x4000;
    symbols["FOO"] = 42;
  }

  int32_t eval(const std::string& expr, word addr = 0) {
    int32_t result;
    std::string error;
    bool ok = Z80Assembler::eval_expr(expr, symbols, addr, result, error);
    EXPECT_TRUE(ok) << "eval_expr failed for '" << expr << "': " << error;
    return result;
  }

  void expect_fail(const std::string& expr) {
    int32_t result;
    std::string error;
    bool ok = Z80Assembler::eval_expr(expr, symbols, 0, result, error);
    EXPECT_FALSE(ok) << "expected failure for '" << expr << "' but got "
                     << result;
  }
};

TEST_F(ExprEvalTest, DecimalLiterals) {
  EXPECT_EQ(eval("0"), 0);
  EXPECT_EQ(eval("42"), 42);
  EXPECT_EQ(eval("255"), 255);
  EXPECT_EQ(eval("65535"), 65535);
}

TEST_F(ExprEvalTest, HexLiterals) {
  EXPECT_EQ(eval("#FF"), 0xFF);
  EXPECT_EQ(eval("$FF"), 0xFF);
  EXPECT_EQ(eval("&FF"), 0xFF);
  EXPECT_EQ(eval("0xFF"), 0xFF);
  EXPECT_EQ(eval("0x4000"), 0x4000);
  EXPECT_EQ(eval("#C000"), 0xC000);
}

TEST_F(ExprEvalTest, HexSuffix) {
  EXPECT_EQ(eval("0FFh"), 0xFF);
  EXPECT_EQ(eval("38h"), 0x38);
}

TEST_F(ExprEvalTest, BinaryLiterals) {
  EXPECT_EQ(eval("%10110011"), 0xB3);
  EXPECT_EQ(eval("%11111111"), 0xFF);
  EXPECT_EQ(eval("%00000000"), 0);
}

TEST_F(ExprEvalTest, CharLiterals) {
  EXPECT_EQ(eval("'A'"), 65);
  EXPECT_EQ(eval("'Z'"), 90);
  EXPECT_EQ(eval("' '"), 32);
}

TEST_F(ExprEvalTest, CurrentAddress) {
  EXPECT_EQ(eval("$", 0x4000), 0x4000);
  EXPECT_EQ(eval("$+2", 0x1000), 0x1002);
}

TEST_F(ExprEvalTest, Symbols) {
  EXPECT_EQ(eval("LABEL1"), 0x4000);
  EXPECT_EQ(eval("label1"), 0x4000);  // case insensitive
  EXPECT_EQ(eval("FOO"), 42);
}

TEST_F(ExprEvalTest, BasicArithmetic) {
  EXPECT_EQ(eval("1+2"), 3);
  EXPECT_EQ(eval("10-3"), 7);
  EXPECT_EQ(eval("4*5"), 20);
  EXPECT_EQ(eval("20/4"), 5);
}

TEST_F(ExprEvalTest, LeftToRightEval) {
  // Maxam evaluates left-to-right: 3+2*4 = (3+2)*4 = 20, NOT 3+(2*4)=11
  EXPECT_EQ(eval("3+2*4"), 20);
  EXPECT_EQ(eval("10-3+2"), 9);
}

TEST_F(ExprEvalTest, Parentheses) {
  EXPECT_EQ(eval("(3+2)*4"), 20);
  EXPECT_EQ(eval("3+(2*4)"), 11);
}

TEST_F(ExprEvalTest, BitwiseOps) {
  EXPECT_EQ(eval("0xFF&0x0F"), 0x0F);
  EXPECT_EQ(eval("0xF0|0x0F"), 0xFF);
  EXPECT_EQ(eval("0xFF^0x0F"), 0xF0);
  EXPECT_EQ(eval("1<<4"), 16);
  EXPECT_EQ(eval("256>>4"), 16);
}

TEST_F(ExprEvalTest, UnaryMinus) {
  EXPECT_EQ(eval("-1"), -1);
  EXPECT_EQ(eval("-5+10"), 5);
}

TEST_F(ExprEvalTest, BitwiseNot) {
  // ~0 = -1 (all bits set in 32-bit)
  EXPECT_EQ(eval("~0"), -1);
  EXPECT_EQ(eval("~0xFF"), ~0xFF);
}

TEST_F(ExprEvalTest, Errors) {
  expect_fail("");
  expect_fail("UNDEFINED_SYMBOL");
}

TEST_F(ExprEvalTest, DivisionByZero) {
  expect_fail("1/0");
  expect_fail("1%0");
}

// ── Assembler tests ──

class Z80AssemblerTest : public ::testing::Test {
 protected:
  byte ram[65536];
  Z80Assembler asm_;

  void SetUp() override {
    z80_opcode_table_init();
    memset(ram, 0, sizeof(ram));
    // Point memory banks to our test RAM
    for (int i = 0; i < 4; i++) {
      membank_read[i] = ram + (i * 0x4000);
      membank_write[i] = ram + (i * 0x4000);
    }
  }

  AsmResult assemble(const std::string& source) {
    return asm_.assemble(source,
                         [](std::size_t, const std::function<void()>& write) {
                           write();
                           return true;
                         });
  }

  AsmResult check(const std::string& source) { return asm_.check(source); }

  void expect_bytes(word addr, std::initializer_list<byte> expected) {
    int i = 0;
    for (byte b : expected) {
      EXPECT_EQ(ram[addr + i], b)
          << "byte mismatch at $" << std::hex << (addr + i) << ": expected $"
          << (int)b << " got $" << (int)ram[addr + i];
      i++;
    }
  }
};

TEST_F(Z80AssemblerTest, EmptySource) {
  auto r = assemble("");
  EXPECT_TRUE(r.success);
  EXPECT_EQ(r.bytes_written, 0);
}

TEST_F(Z80AssemblerTest, NOP) {
  auto r = assemble("org &4000\nnop");
  EXPECT_TRUE(r.success) << r.errors[0].message;
  EXPECT_EQ(r.bytes_written, 1);
  expect_bytes(0x4000, {0x00});
}

TEST_F(Z80AssemblerTest, SimpleInstructions) {
  auto r = assemble(
      "org &4000\n"
      "nop\n"
      "halt\n"
      "ret\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  EXPECT_EQ(r.bytes_written, 3);
  expect_bytes(0x4000, {0x00, 0x76, 0xC9});
}

TEST_F(Z80AssemblerTest, LdImmediate8) {
  auto r = assemble("org &4000\nld a,&42\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0x3E, 0x42});
}

TEST_F(Z80AssemblerTest, LdImmediate16) {
  auto r = assemble("org &4000\nld bc,&1234\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0x01, 0x34, 0x12});  // little-endian
}

TEST_F(Z80AssemblerTest, LdRegReg) {
  auto r = assemble("org &4000\nld a,b\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0x78});
}

TEST_F(Z80AssemblerTest, JpAbsolute) {
  auto r = assemble("org &4000\njp &C000\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0xC3, 0x00, 0xC0});
}

TEST_F(Z80AssemblerTest, JrRelativeForward) {
  auto r = assemble(
      "org &4000\n"
      "jr target\n"
      "nop\n"
      "nop\n"
      "target:\n"
      "ret\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  // JR at $4000, target at $4004, offset = $4004 - ($4000 + 2) = 2
  expect_bytes(0x4000, {0x18, 0x02, 0x00, 0x00, 0xC9});
}

TEST_F(Z80AssemblerTest, JrRelativeBackward) {
  auto r = assemble(
      "org &4000\n"
      "loop:\n"
      "nop\n"
      "jr loop\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  // JR at $4001, target at $4000, offset = $4000 - ($4001 + 2) = -3
  expect_bytes(0x4000, {0x00, 0x18, 0xFD});  // FD = -3 signed
}

TEST_F(Z80AssemblerTest, CallAbsolute) {
  auto r = assemble("org &4000\ncall &BB5A\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0xCD, 0x5A, 0xBB});
}

TEST_F(Z80AssemblerTest, CBprefix) {
  auto r = assemble("org &4000\nrlc b\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0xCB, 0x00});
}

TEST_F(Z80AssemblerTest, BitInstruction) {
  auto r = assemble("org &4000\nbit 7,a\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0xCB, 0x7F});
}

TEST_F(Z80AssemblerTest, EDprefix) {
  auto r = assemble("org &4000\nldir\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0xED, 0xB0});
}

TEST_F(Z80AssemblerTest, DDprefix) {
  auto r = assemble("org &4000\nld ix,&1234\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0xDD, 0x21, 0x34, 0x12});
}

TEST_F(Z80AssemblerTest, IndexedAddress) {
  auto r = assemble("org &4000\nld a,(ix+5)\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0xDD, 0x7E, 0x05});
}

TEST_F(Z80AssemblerTest, DDCBprefix) {
  auto r = assemble("org &4000\nrlc (ix+3)\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  // DD CB 03 06
  expect_bytes(0x4000, {0xDD, 0xCB, 0x03, 0x06});
}

TEST_F(Z80AssemblerTest, PushPop) {
  auto r = assemble("org &4000\npush af\npop bc\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0xF5, 0xC1});
}

TEST_F(Z80AssemblerTest, RstInstruction) {
  auto r = assemble("org &4000\nrst 38h\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0xFF});
}

TEST_F(Z80AssemblerTest, InOut) {
  auto r = assemble("org &4000\nin a,(&FE)\nout (&FE),a\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0xDB, 0xFE, 0xD3, 0xFE});
}

// ── Directive tests ──

TEST_F(Z80AssemblerTest, DefbBytes) {
  auto r = assemble("org &4000\ndefb 1,2,3\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0x01, 0x02, 0x03});
}

TEST_F(Z80AssemblerTest, DefbString) {
  auto r = assemble("org &4000\ndefb \"AB\",0\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0x41, 0x42, 0x00});
}

TEST_F(Z80AssemblerTest, DefwWords) {
  auto r = assemble("org &4000\ndefw &1234,&5678\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0x34, 0x12, 0x78, 0x56});  // little-endian
}

TEST_F(Z80AssemblerTest, DefsReserve) {
  auto r = assemble("org &4000\ndefs 4,&FF\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0xFF, 0xFF, 0xFF, 0xFF});
}

TEST_F(Z80AssemblerTest, EquDirective) {
  auto r = assemble(
      "txt_output equ &BB5A\n"
      "org &4000\n"
      "call txt_output\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0xCD, 0x5A, 0xBB});
  EXPECT_EQ(r.symbols["TXT_OUTPUT"], 0xBB5A);
}

TEST_F(Z80AssemblerTest, EndDirective) {
  auto r = assemble(
      "org &4000\n"
      "nop\n"
      "end\n"
      "halt\n"  // should not be assembled
  );
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  EXPECT_EQ(r.bytes_written, 1);
}

// ── Label tests ──

TEST_F(Z80AssemblerTest, ForwardReference) {
  auto r = assemble(
      "org &4000\n"
      "jp target\n"
      "target:\n"
      "ret\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0xC3, 0x03, 0x40, 0xC9});
}

TEST_F(Z80AssemblerTest, LabelWithColon) {
  auto r = assemble(
      "org &4000\n"
      "start: nop\n"
      "ret\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  EXPECT_EQ(r.symbols["START"], 0x4000);
}

TEST_F(Z80AssemblerTest, SymbolsExported) {
  auto r = assemble(
      "org &4000\n"
      "start:\n"
      "nop\n"
      "middle:\n"
      "ret\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  EXPECT_EQ(r.symbols["START"], 0x4000);
  EXPECT_EQ(r.symbols["MIDDLE"], 0x4001);
}

// ── Comment & multi-statement tests ──

TEST_F(Z80AssemblerTest, Comments) {
  auto r = assemble(
      "org &4000\n"
      "; this is a comment\n"
      "nop ; inline comment\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  EXPECT_EQ(r.bytes_written, 1);
}

// ── Error tests ──

TEST_F(Z80AssemblerTest, UnknownInstruction) {
  // A standalone unknown word is treated as a label in Maxam-style assemblers.
  // But an unknown word used as a mnemonic (followed by operands) should fail.
  auto r = assemble("org &4000\nfoobar a,b\n");
  EXPECT_FALSE(r.success);
  EXPECT_FALSE(r.errors.empty());
}

TEST_F(Z80AssemblerTest, JrOutOfRange) {
  // JR can only jump -128..+127 bytes. Create a gap > 127 bytes.
  std::string source = "org &4000\njr target\n";
  for (int i = 0; i < 130; i++) source += "nop\n";
  source += "target: ret\n";
  auto r = assemble(source);
  EXPECT_FALSE(r.success);
}

// ── Check (dry run) test ──

TEST_F(Z80AssemblerTest, CheckDoesNotWriteMemory) {
  memset(ram, 0xAA, sizeof(ram));  // fill with sentinel
  auto r = check("org &4000\nnop\nret\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  EXPECT_EQ(r.bytes_written, 2);
  // Memory should still be 0xAA (not written)
  EXPECT_EQ(ram[0x4000], 0xAA);
  EXPECT_EQ(ram[0x4001], 0xAA);
}

// ── Full program test ──

TEST_F(Z80AssemblerTest, FullProgram) {
  auto r = assemble(
      "        org &4000\n"
      "start:  ld a,&41        ; 'A'\n"
      "        call &BB5A      ; TXT_OUTPUT\n"
      "        jr start\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  EXPECT_EQ(r.bytes_written, 7);  // 2 + 3 + 2 = 7
  expect_bytes(0x4000, {
                           0x3E, 0x41,        // LD A,&41
                           0xCD, 0x5A, 0xBB,  // CALL &BB5A
                           0x18, 0xF9         // JR -7 (back to &4000)
                       });
  EXPECT_EQ(r.symbols["START"], 0x4000);
}

TEST_F(Z80AssemblerTest, DbAlternativeMnemonics) {
  auto r = assemble("org &4000\ndb 1,2,3\nbyte 4,5\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {1, 2, 3, 4, 5});
}

TEST_F(Z80AssemblerTest, DwAlternativeMnemonics) {
  auto r = assemble("org &4000\ndw &1234\nword &5678\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0x34, 0x12, 0x78, 0x56});
}

TEST_F(Z80AssemblerTest, IndirectAddress) {
  auto r = assemble("org &4000\nld (&C000),a\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0x32, 0x00, 0xC0});
}

TEST_F(Z80AssemblerTest, ConditionalJp) {
  auto r = assemble("org &4000\njp nz,&C000\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0xC2, 0x00, 0xC0});
}

TEST_F(Z80AssemblerTest, ConditionalCall) {
  auto r = assemble("org &4000\ncall z,&BB06\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0xCC, 0x06, 0xBB});
}

TEST_F(Z80AssemblerTest, ConditionalRet) {
  auto r = assemble("org &4000\nret nz\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0xC0});
}

TEST_F(Z80AssemblerTest, AddSubWithA) {
  auto r = assemble("org &4000\nadd a,b\nsub c\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0x80, 0x91});
}

TEST_F(Z80AssemblerTest, ExchangeInstructions) {
  auto r = assemble("org &4000\nex af,af'\nexx\nex de,hl\n");
  EXPECT_TRUE(r.success) << (r.errors.empty() ? "" : r.errors[0].message);
  expect_bytes(0x4000, {0x08, 0xD9, 0xEB});
}

// ── Both passes agree on every size ──

// Assembles `line` with a label right behind it, and expects the label to sit
// where the bytes end.
#define EXPECT_MEASURED(line)                                                  \
  do {                                                                         \
    std::string const source_ = std::string("n equ 2\norg &4000\n") + (line) + \
                                "\nafter: ds later\n"                          \
                                "later equ 1\n";                               \
    auto const r_ = check(source_);                                            \
    ASSERT_TRUE(r_.success)                                                    \
        << (line) << ": " << (r_.errors.empty() ? "" : r_.errors[0].message);  \
    EXPECT_EQ(r_.symbols.at("AFTER"), 0x4000 + r_.bytes_written - 1)           \
        << (line);                                                             \
  } while (0)

TEST_F(Z80AssemblerTest, EveryInstructionIsMeasuredAsItIsEncoded) {
  // Each form of the opcode table, with a number, an EQU and a name defined
  // further down as its operand.
  for (int i = 0; i < g_z80_opcode_count; i++) {
    for (const char* operand : {"2", "n", "later", "n*2+1", "'A'"}) {
      std::string line = g_z80_opcodes[i].mnemonic;
      std::string const value = g_z80_opcodes[i].is_relative
                                    ? std::string(operand) + "-n+$"
                                    : operand;
      for (size_t p = line.find('*'); p != std::string::npos;
           p = line.find('*', p + value.size()))
        line.replace(p, line.compare(p, 2, "**") == 0 ? 2 : 1, value);
      EXPECT_MEASURED(line);
      if (HasFatalFailure()) return;
    }
  }
}

TEST_F(Z80AssemblerTest, EveryOtherAddressingFormIsMeasuredAsItIsEncoded) {
  for (const char* line : {"ld a,(ix)",
                           "ld a,(ix-1)",
                           "ld a,(ix-n)",
                           "ld a,(ix + n)",
                           "ld (iy+later),n",
                           "ld (iy-later),later",
                           "ld (ix+n),a",
                           "inc (ix+n)",
                           "set n,(ix+n)",
                           "res later,(iy-n),b",
                           "bit n,a",
                           "bit n+1,(hl)",
                           "rst 0",
                           "rst 56",
                           "rst &38",
                           "rst n*4",
                           "im n",
                           "jp (ix)",
                           "jr $",
                           "jr nz,after",
                           "djnz after",
                           "call nz,after",
                           "ld a,(after)",
                           "ld (after),hl",
                           "ld bc,(after)",
                           "in a,(n)",
                           "out (n),a",
                           "cp \"A\"",
                           "cp ';'",
                           "ld a,','",
                           "ld a,':'",
                           "ld hl,';'",
                           "ex af,af'",
                           "ex af,af' : cp 'A'"}) {
    EXPECT_MEASURED(line);
  }
}

TEST_F(Z80AssemblerTest, EveryDirectiveIsMeasuredAsItIsEncoded) {
  for (const char* line : {"db 1",
                           "db 1,2,3,4",
                           "db \"AB\"",
                           "db \"AB\",0",
                           "db \"AB\",13,10",
                           "db 1,\"AB\",2,'C'",
                           "db 'Hello',0",
                           "db \"a,b\",\"c;d\",\"e:f\"",
                           "db \"it's\",','",
                           "db ',',';'",
                           "db \"\"",
                           "db \"A\"+128",
                           "db n,later",
                           "db (n+1)*2,3",
                           "db 1,",
                           "defb 1,2",
                           "byte 1,2",
                           "defm \"abc\"",
                           "text \"abc\",0",
                           "dw 1",
                           "dw 1,2,3",
                           "dw after,n",
                           "dw \"A\",','",
                           "dw 1,",
                           "defw 1,2",
                           "word 1,2",
                           "ds 4",
                           "ds n",
                           "ds later+3",
                           "ds 4,\",\"",
                           "ds n,later",
                           "ds 0",
                           "defs 3",
                           "rmem 3",
                           "nolist",
                           "db 1:dw 2:db 3,4",
                           "x: db 1,2"}) {
    EXPECT_MEASURED(line);
  }
}

TEST_F(Z80AssemblerTest, LabelsBehindDataLists) {
  auto r = assemble(
      "org &4000\n"
      "ld hl,msg\n"
      "ld de,tbl2\n"
      "ret\n"
      "tbl: db 1,2,3,4\n"
      "tbl2: db 9\n"
      "msg: db 65,0\n");
  ASSERT_TRUE(r.success);
  EXPECT_EQ(r.symbols["TBL2"], 0x400B);
  EXPECT_EQ(r.symbols["MSG"], 0x400C);
  expect_bytes(
      0x4000, {0x21, 0x0C, 0x40, 0x11, 0x0B, 0x40, 0xC9, 1, 2, 3, 4, 9, 65, 0});
}

TEST_F(Z80AssemblerTest, LabelsBehindSymbolicIndexOffsets) {
  auto r = assemble(
      "hp equ 2\n"
      "org &4000\n"
      "ld a,(ix+hp)\n"
      "jr z,dead\n"
      "ld (ix+hp),a\n"
      "dead: ret\n");
  ASSERT_TRUE(r.success);
  EXPECT_EQ(r.symbols["DEAD"], 0x4008);
  expect_bytes(0x4000, {0xDD, 0x7E, 0x02, 0x28, 0x03, 0xDD, 0x77, 0x02, 0xC9});
}

TEST_F(Z80AssemblerTest, IndexDisplacementForms) {
  auto r = assemble(
      "minus equ -3\n"
      "ixsave equ &1234\n"
      "org &4000\n"
      "ld a,(ix + 5)\n"
      "ld a,(ix-2+1)\n"
      "ld a,(ix+minus)\n"
      "ld a,(ixsave)\n");
  ASSERT_TRUE(r.success) << r.errors[0].message;
  expect_bytes(0x4000, {0xDD, 0x7E, 0x05, 0xDD, 0x7E, 0xFF, 0xDD, 0x7E, 0xFD,
                        0x3A, 0x34, 0x12});
}

// ── Names defined further down, and DEFL ──

TEST_F(Z80AssemblerTest, DeflChangesFromLineToLine) {
  auto r = assemble("org &4000\nx defl 1\ndb x\nx defl x+1\ndb x\n");
  ASSERT_TRUE(r.success) << r.errors[0].message;
  expect_bytes(0x4000, {1, 2});
}

TEST_F(Z80AssemblerTest, DefsCountDefinedFurtherDown) {
  auto r = assemble("org &4000\nds size\nafter: dw after\nsize equ 4\n");
  ASSERT_TRUE(r.success) << r.errors[0].message;
  EXPECT_EQ(r.symbols["AFTER"], 0x4004);
  expect_bytes(0x4000, {0, 0, 0, 0, 0x04, 0x40});
}

TEST_F(Z80AssemblerTest, EquOfNamesDefinedFurtherDown) {
  auto r = assemble(
      "org base\n"
      "len equ finish-start\n"
      "start: db \"abc\"\n"
      "finish: ld a,len\n"
      "base equ &4000\n");
  ASSERT_TRUE(r.success) << r.errors[0].message;
  expect_bytes(0x4000, {'a', 'b', 'c', 0x3E, 0x03});

  // Each round of pass 1 resolves one more of these.
  std::string chain = "org &4000\ndb n0\n";
  for (int i = 0; i < 100; i++)
    chain += "n" + std::to_string(i) + " equ n" + std::to_string(i + 1) + "\n";
  chain += "n100 equ 7\n";
  r = assemble(chain);
  ASSERT_TRUE(r.success) << r.errors[0].message;
  expect_bytes(0x4000, {7});
}

TEST_F(Z80AssemblerTest, UnresolvedConstantIsReportedAtItsLine) {
  for (const char* line : {"x equ foo+1", "x defl foo", "ds foo", "org foo"}) {
    auto r = check(std::string("nop\n") + line + "\nnop\n");
    ASSERT_EQ(r.errors.size(), 1u) << line;
    EXPECT_EQ(r.errors[0].line, 2) << line;
    EXPECT_NE(r.errors[0].message.find("undefined symbol 'foo'"),
              std::string::npos)
        << r.errors[0].message;
  }
}

TEST_F(Z80AssemblerTest, ConstantsThatNeverSettleAreAnError) {
  auto r = check("x equ x+1\n");
  ASSERT_EQ(r.errors.size(), 1u);
  r = check("org 0\nds 5-size\nsize equ $\n");
  ASSERT_EQ(r.errors.size(), 1u);
  EXPECT_EQ(r.errors[0].line, 3);
}

TEST_F(Z80AssemblerTest, EquHasOneValue) {
  EXPECT_FALSE(check("x equ 1\nx equ 2\n").success);
  EXPECT_FALSE(check("x equ 1\nx: nop\n").success);
  EXPECT_FALSE(check("x: nop\nx: nop\n").success);
  EXPECT_FALSE(check("equ 1\n").success);
  EXPECT_TRUE(check("x equ 1\nx equ 1\n").success);
}

// ── Nothing is written after an error ──

TEST_F(Z80AssemblerTest, AnErrorLeavesMemoryAlone) {
  memset(ram, 0xEE, sizeof(ram));
  auto r = assemble("org &4000\nld a,1\nld hl,nosuch\nld b,2\nret\n");
  EXPECT_FALSE(r.success);
  EXPECT_EQ(r.bytes_written, 0);
  for (int i = 0; i < 8; i++) EXPECT_EQ(ram[0x4000 + i], 0xEE) << i;
}

TEST_F(Z80AssemblerTest, AllErrorsAreReportedTogether) {
  auto r = check("ds nowhere\nld hl,nosuch\nfoobar 1\nld a,999\n");
  ASSERT_EQ(r.errors.size(), 4u);
  for (int i = 0; i < 4; i++) EXPECT_EQ(r.errors[i].line, i + 1);
}

// ── Ranges ──

TEST_F(Z80AssemblerTest, OutOfRangeOperandsAreErrors) {
  for (const char* line :
       {"ld a,300", "ld a,256", "ld a,-257", "and &100", "out (&7F00),a",
        "ld (ix+1),256", "db 256", "ds 1,256", "ld (ix+200),1", "ld a,(ix+128)",
        "ld a,(ix-129)", "set 0,(iy+128)", "bit 8,a", "rst 1", "rst 64", "im 3",
        "ds -1", "ds 65537"}) {
    auto r = check(line);
    EXPECT_EQ(r.errors.size(), 1u) << line;
  }
  for (const char* line :
       {"ld a,255", "ld a,-128", "and ~&80", "ld a,(ix+127)", "ld a,(ix-128)",
        "m equ -1\nld a,m", "db -1,255", "bit 7,a"}) {
    EXPECT_TRUE(check(line).success) << line;
  }
}

TEST_F(Z80AssemblerTest, CodePastTheEndOfMemoryIsAnError) {
  auto r = assemble("org &fffe\nld hl,&1234\nnop\nnop\n");
  ASSERT_EQ(r.errors.size(), 1u);
  EXPECT_EQ(r.errors[0].line, 2);
  EXPECT_FALSE(check("org &ffff\nnop\nnop\n").success);
  EXPECT_TRUE(check("org &ffff\nnop\norg 0\nnop\n").success);

  r = assemble("org &fffd\nld hl,&1234\n");
  EXPECT_TRUE(r.success);
  EXPECT_EQ(r.end_addr, 0);
  expect_bytes(0xFFFD, {0x21, 0x34, 0x12});
}

// ── Quotes ──

TEST_F(Z80AssemblerTest, SeparatorsBetweenQuotes) {
  auto r = assemble(
      "org &4000\n"
      "cp ';' ; a comment\n"
      "ld a,',' : ld b,':'\n"
      "cp \"A\"\n"
      "db 'Hello',\"it's\"\n");
  ASSERT_TRUE(r.success) << r.errors[0].message;
  expect_bytes(0x4000, {0xFE, ';', 0x3E, ',', 0x06, ':', 0xFE, 'A', 'H', 'e',
                        'l', 'l', 'o', 'i', 't', '\'', 's'});
  EXPECT_FALSE(check("ld a,\"AB\"").success);
  EXPECT_FALSE(check("ld a,\"").success);
  EXPECT_FALSE(check("db \"abc").success);
  EXPECT_FALSE(check("ld a,''").success);
}

// ── Maxam spellings ──

TEST_F(Z80AssemblerTest, DottedLabels) {
  auto r = assemble("org &4000\n.loop djnz loop\n.next\njr .loop\ndw next\n");
  ASSERT_TRUE(r.success) << r.errors[0].message;
  EXPECT_EQ(r.symbols.count("LOOP"), 1u);
  expect_bytes(0x4000, {0x10, 0xFE, 0x18, 0xFC, 0x02, 0x40});
  EXPECT_TRUE(r.warnings.empty());
}

TEST_F(Z80AssemblerTest, OpcodeNumbersCanBeExpressions) {
  auto r = assemble(
      "n equ 3\norg &4000\n"
      "rst &38\nrst 0\nrst 56\nbit n,a\nset n+1,(ix+n)\nim n-1\n");
  ASSERT_TRUE(r.success) << r.errors[0].message;
  expect_bytes(0x4000, {0xFF, 0xC7, 0xFF, 0xCB, 0x5F, 0xDD, 0xCB, 0x03, 0xE6,
                        0xED, 0x5E});
}

TEST_F(Z80AssemblerTest, OperatorsAsWords) {
  auto r = assemble(
      "org &4000\ndb 6 and 3,4 OR 1,7 xor 2,17 mod 5\nand 1 or 2\n"
      "mod equ 9\ndb mod mod 4\n");
  ASSERT_TRUE(r.success) << r.errors[0].message;
  expect_bytes(0x4000, {2, 5, 5, 2, 0xE6, 3, 1});
}

TEST_F(Z80AssemblerTest, TextIsADirectiveOrALabel) {
  auto r = assemble("org &4000\ntext \"ab\"\ndefm 'cd'\n");
  ASSERT_TRUE(r.success) << r.errors[0].message;
  expect_bytes(0x4000, {'a', 'b', 'c', 'd'});
  for (const char* source : {"org &4000\ntext db 1\nld hl,text\n",
                             "org &4000\ntext: db 1\ndw text\n",
                             "org &4000\ntext\ndb 1\ndw text\n"}) {
    r = check(source);
    ASSERT_TRUE(r.success) << source << r.errors[0].message;
    EXPECT_EQ(r.symbols["TEXT"], 0x4000);
  }
}

TEST_F(Z80AssemblerTest, ErrorsNameWhatIsWrong) {
  struct {
    const char* line;
    const char* message;
  } const cases[] = {
      {"ld hl,foo", "undefined symbol 'foo'"},
      {"ld a,(ix+foo)", "undefined symbol 'foo'"},
      {"bit foo,a", "undefined symbol 'foo'"},
      {"align 256", "ALIGN is not supported by this assembler"},
      {"here include \"x.asm\"", "INCLUDE is not supported by this assembler"},
      {"lda 5", "unknown instruction: LDA"},
      {"ld (hl),(hl)", "cannot match instruction: LD (hl),(hl)"},
  };
  for (auto const& c : cases) {
    auto r = check(c.line);
    ASSERT_EQ(r.errors.size(), 1u) << c.line;
    EXPECT_EQ(r.errors[0].message, c.message);
  }
}

TEST_F(Z80AssemblerTest, AWordNothingRefersToIsAWarning) {
  auto r = check("org &4000\nstart\nld a,1\nexz\nkept:\njp start\n");
  EXPECT_TRUE(r.success);
  ASSERT_EQ(r.warnings.size(), 1u);
  EXPECT_EQ(r.warnings[0].line, 4);
  EXPECT_TRUE(check("nolist\nnop\nnolist\n").warnings.empty());
}

// ── Exported disassembly ──

TEST_F(Z80AssemblerTest, DisassembledSourceAssemblesBackToTheSameBytes) {
  DisassembledCode code;
  std::vector<dword> entry_points;
  for (int i = 0; i < g_z80_opcode_count; i++) {
    for (byte const operand : {0x00, 0x05, 0x7F, 0x80, 0xFE}) {
      for (word const at : {0x0000, 0x4000, 0xFF00}) {
        auto const& op = g_z80_opcodes[i];
        std::vector<byte> bytes;
        int const key = z80_opcode_to_legacy_key(op);
        if (key > 0xFFFF) bytes.push_back(static_cast<byte>(key >> 16));
        if (key > 0xFF) bytes.push_back(static_cast<byte>((key >> 8) & 0xFF));
        if (key > 0xFFFF) bytes.push_back(operand);  // before the opcode
        bytes.push_back(op.opcode);
        while (bytes.size() < op.length) bytes.push_back(operand);

        memset(ram + at, 0, 8);
        std::copy(bytes.begin(), bytes.end(), ram + at);
        std::string const text =
            disassembled_source(disassemble_one(at, code, entry_points));
        memset(ram + at, 0xEE, 8);
        auto r = assemble("org " + std::to_string(at) + "\n" + text + "\n");
        ASSERT_TRUE(r.success) << text << ": " << r.errors[0].message;
        ASSERT_EQ(r.bytes_written, static_cast<int>(bytes.size())) << text;
        ASSERT_TRUE(std::equal(bytes.begin(), bytes.end(), ram + at)) << text;
      }
    }
  }
}

TEST_F(Z80AssemblerTest, DisassembledSourcePutsTheTargetInTheOperand) {
  DisassembledCode code;
  std::vector<dword> entry_points;
  auto source = [&](std::initializer_list<byte> bytes) {
    memset(ram + 0x4000, 0, 8);
    std::copy(bytes.begin(), bytes.end(), ram + 0x4000);
    return disassembled_source(disassemble_one(0x4000, code, entry_points));
  };
  EXPECT_EQ(source({0x10, 0xFE}), "djnz $4000");
  EXPECT_EQ(source({0x20, 0x02}), "jr nz,$4004");
  EXPECT_EQ(source({0xDD, 0x36, 0xFB, 0x99}), "ld (ix-$05),$99");
  EXPECT_EQ(source({0xFD, 0xCB, 0x80, 0xC6}), "set 0,(iy-$80)");
  EXPECT_EQ(source({0xC3, 0x34, 0x12}), "jp $1234");
  EXPECT_EQ(source({0xED, 0x6B, 0x34, 0x12}),
            "db $ed,$6b,$34,$12  ; ld hl,($1234)");
}

TEST_F(ExprEvalTest, NestingIsLimited) {
  auto const nested = [](int levels) {
    return std::string(levels, '(') + "1" + std::string(levels, ')');
  };
  EXPECT_EQ(eval(nested(50)), 1);
  for (auto const& text :
       {nested(5000), std::string(60000, '-') + "1",
        std::string(60000, '~') + "1", std::string(60000, '+') + "1"}) {
    int32_t result = 0;
    std::string error;
    EXPECT_FALSE(Z80Assembler::eval_expr(text, {}, 0, result, error));
    EXPECT_EQ(error, "expression too deeply nested");
  }
}

// The same on every processor: x86 stops the program on &80000000 / -1.
TEST_F(ExprEvalTest, ArithmeticWrapsAt32Bits) {
  EXPECT_EQ(eval("&80000000/-1"), INT32_MIN);
  EXPECT_EQ(eval("&80000000 MOD -1"), 0);
  EXPECT_EQ(eval("&7FFFFFFF+1"), INT32_MIN);
  EXPECT_EQ(eval("&80000000-1"), INT32_MAX);
  EXPECT_EQ(eval("&10000*&10000"), 0);
  EXPECT_EQ(eval("1<<4"), 16);
  EXPECT_EQ(eval("&80000000>>4"), -0x8000000);
}

}  // namespace
