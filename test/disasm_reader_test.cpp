// konCePCja — disassemble_one() through a byte reader (what a --connect
// frontend disassembles its copy of a core's memory with, beads-3sp.6) says
// exactly what the machine-reading form says, over every opcode of every
// prefix group and across the end of the address space. It also pins the
// decoder's operand bytes as an index into its own copy: a pointer dangled
// when the decode was returned by copy (MSVC Debug read 0xCC everywhere).

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "z80_disassembly.h"
#include "z80_view.h"

extern byte *membank_read[4], *membank_write[4];

namespace {

class DisasmReaderTest : public ::testing::Test {
 protected:
  void SetUp() override {
    for (int i = 0; i < 4; ++i) {
      saved_read_[i] = membank_read[i];
      saved_write_[i] = membank_write[i];
      membank_read[i] = ram_.data() + (i * 0x4000);
      membank_write[i] = ram_.data() + (i * 0x4000);
    }
  }
  void TearDown() override {
    for (int i = 0; i < 4; ++i) {
      membank_read[i] = saved_read_[i];
      membank_write[i] = saved_write_[i];
    }
  }

  static byte read(const void* context, word addr) {
    return static_cast<const std::vector<byte>*>(context)->at(addr);
  }

  // Both forms at `addr`, the same memory under both.
  void expect_same(word addr, const std::string& what) {
    DisassembledCode c1;
    DisassembledCode c2;
    std::vector<dword> e1;
    std::vector<dword> e2;
    DisassembledLine const local = disassemble_one(addr, c1, e1);
    DisassembledLine const reader =
        disassemble_one(addr, c2, e2, &DisasmReaderTest::read, &ram_);
    ASSERT_EQ(local.instruction_, reader.instruction_) << what;
    ASSERT_EQ(local.Size(), reader.Size()) << what;
    ASSERT_EQ(local.opcode_, reader.opcode_) << what;
    ASSERT_EQ(e1, e2) << what;
    // No operand of these programs is 0xCC: a dangling operand read shows.
    ASSERT_EQ(reader.instruction_.find("$cc"), std::string::npos) << what;
  }

  std::vector<byte> ram_ = std::vector<byte>(0x10000, 0);
  byte* saved_read_[4] = {};
  byte* saved_write_[4] = {};
};

}  // namespace

TEST_F(DisasmReaderTest, EveryOpcodeOfEveryPrefixReadsTheSame) {
  const std::vector<std::vector<byte>> prefixes = {{},
                                                   {0xCB},
                                                   {0xED},
                                                   {0xDD},
                                                   {0xFD},
                                                   {0xDD, 0xCB, 0x05},
                                                   {0xFD, 0xCB, 0xFB}};
  for (word const at : {word{0x8000}, word{0xFFFE}, word{0xFFFF}}) {
    for (const std::vector<byte>& prefix : prefixes) {
      for (int op = 0; op < 256; ++op) {
        std::vector<byte> bytes = prefix;
        bytes.push_back(static_cast<byte>(op));
        bytes.push_back(0x34);  // operands: never 0xCC
        bytes.push_back(0x12);
        for (std::size_t i = 0; i < bytes.size(); ++i) {
          ram_[static_cast<word>(at + i)] = bytes[i];
        }
        char what[64];
        std::snprintf(what, sizeof(what), "at %04X prefix %zu op %02X", at,
                      prefix.size(), op);
        expect_same(at, what);
      }
    }
  }
}

// The word and byte operands of the decode, read back through a copy.
TEST_F(DisasmReaderTest, OperandsSurviveTheDecodeBeingCopied) {
  const byte program[] = {0xCD, 0x05, 0x40,        // call $4005
                          0x3E, 0x42,              // ld a,$42
                          0xDD, 0xCB, 0x7F, 0x06,  // rlc (ix+$7f)
                          0x18, 0x05};             // jr +5
  for (std::size_t i = 0; i < sizeof(program); ++i) ram_[i] = program[i];
  DisassembledCode code;
  std::vector<dword> eps;
  EXPECT_EQ(disassemble_one(0, code, eps, &DisasmReaderTest::read, &ram_)
                .instruction_,
            "call $4005");
  EXPECT_EQ(disassemble_one(3, code, eps, &DisasmReaderTest::read, &ram_)
                .instruction_,
            "ld a,$42");
  EXPECT_EQ(disassemble_one(5, code, eps, &DisasmReaderTest::read, &ram_)
                .instruction_,
            "rlc (ix+$7f)");
  EXPECT_EQ(disassemble_one(9, code, eps).instruction_.rfind("jr $05", 0), 0u);
}
