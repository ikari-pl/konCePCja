// konCePCja — a --connect frontend's input translation (beads-3sp.4): the
// matrix lines a key becomes are exactly those the local path writes, and the
// text paste and the virtual keyboard type becomes TEXT the core's queue
// types the same way the local queue would.

#include "remote_input.h"

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "autotype.h"
#include "keyboard.h"

namespace {

using Matrix = std::array<std::atomic<byte>, 16>;

void fill(Matrix& m, const std::array<byte, 10>& rows) {
  for (std::size_t i = 0; i < m.size(); ++i) {
    m[i].store(i < rows.size() ? rows[i] : 0xFF);
  }
}

// What the queue does with its keys, tick by tick, until it is empty.
std::vector<std::pair<std::uint16_t, bool>> typed_by(AutoTypeQueue& q) {
  std::vector<std::pair<std::uint16_t, bool>> keys;
  auto const record = [&keys](std::uint16_t key, bool pressed) {
    keys.emplace_back(key, pressed);
  };
  int ticks = 0;
  while (q.tick(record) && ++ticks < 100000) {
  }
  return keys;
}

}  // namespace

// Every line the CPC scans, pressed or released, with every state of SHIFT and
// CONTROL or neither touched, from matrices with nothing, the modifiers, or a
// scatter of keys down: the lines sent leave the matrix as applyKeyLines()
// leaves it.
TEST(RemoteInput, KeyLinesWriteWhatApplyKeyLinesWrites) {
  std::array<std::array<byte, 10>, 3> const starts = {{
      {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF},
      {0xFF, 0xFF, 0x5F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF},
      {0x7E, 0xBD, 0x00, 0xDB, 0xE7, 0xFF, 0x3C, 0xA5, 0x5A, 0xF0},
  }};
  std::optional<CPCScancode> const states[] = {std::nullopt, 0, MOD_CPC_SHIFT,
                                               MOD_CPC_CTRL,
                                               MOD_CPC_SHIFT | MOD_CPC_CTRL};
  int checked = 0;
  for (const auto& start : starts) {
    for (int line = 0; line < 0xA0; ++line) {
      if ((line & 0x0F) > 7) continue;  // not a line of the matrix
      auto const key = static_cast<CPCScancode>(line);
      for (std::optional<CPCScancode> const& modifiers : states) {
        for (bool const pressed : {true, false}) {
          Matrix local;
          Matrix remote_side;
          fill(local, start);
          fill(remote_side, start);
          applyKeyLines(key, local.data(), pressed, modifiers);
          for (const kcpc::KeyRequest& k :
               remote::key_lines_with(key, pressed, modifiers)) {
            auto const mask = static_cast<byte>(1U << k.bit);
            if (k.down != 0) {
              remote_side[k.row].fetch_and(static_cast<byte>(~mask));
            } else {
              remote_side[k.row].fetch_or(mask);
            }
          }
          for (int row = 0; row < 10; ++row) {
            ASSERT_EQ(remote_side[row].load(), local[row].load())
                << "key 0x" << std::hex << key << " pressed " << pressed
                << " modifiers " << modifiers.value_or(0xFFFF) << " row "
                << row;
          }
          ++checked;
        }
      }
    }
  }
  EXPECT_EQ(checked, 3 * 80 * 5 * 2);
}

TEST(RemoteInput, AnUnmappedKeySendsNothing) {
  EXPECT_TRUE(remote::key_lines_with(0xFF, true, 0).empty());
  EXPECT_TRUE(remote::key_lines_with(0xFF | MOD_CPC_SHIFT, false, 0).empty());
}

TEST(RemoteInput, LegacyTextBecomesTokens) {
  int skipped = -1;
  std::string const autocmd = std::string("run\"a") + '\a' +
                              static_cast<char>(CPC_RETURN) + "~x" + '\a' +
                              static_cast<char>(CPC_F1);
  std::vector<std::string> const text =
      remote::autocmd_to_text(autocmd, 1024, skipped);
  ASSERT_EQ(text.size(), 1u);
  EXPECT_EQ(text[0], "run\"a~ENTER~x~F1~");
  EXPECT_EQ(skipped, 0);
}

TEST(RemoteInput, WhatTextCannotSayIsCounted) {
  int skipped = -1;
  std::string const autocmd = std::string("a") + '\a' +
                              static_cast<char>(CPC_CTRL_a) + '\f' +
                              static_cast<char>(KONCPC_EXIT & 0xFF) + "b";
  std::vector<std::string> const text =
      remote::autocmd_to_text(autocmd, 1024, skipped);
  ASSERT_EQ(text.size(), 1u);
  EXPECT_EQ(text[0], "ab");
  EXPECT_EQ(skipped, 2);
}

TEST(RemoteInput, LongTextIsSplitBetweenTokens) {
  std::string autocmd;
  for (int i = 0; i < 300; ++i) {
    autocmd += "ab";
    autocmd += '\a';
    autocmd += static_cast<char>(CPC_RETURN);
  }
  int skipped = -1;
  std::vector<std::string> const chunks =
      remote::autocmd_to_text(autocmd, 64, skipped);
  ASSERT_GT(chunks.size(), 1u);
  std::string joined;
  for (const std::string& chunk : chunks) {
    EXPECT_LE(chunk.size(), 64u);
    // Every chunk parses on its own: no token is cut.
    AutoTypeQueue q;
    EXPECT_EQ(q.enqueue(chunk), "") << chunk;
    joined += chunk;
  }
  int again = -1;
  EXPECT_EQ(joined, remote::autocmd_to_text(autocmd, 1 << 20, again)[0]);
}

// The core types TEXT with AutoTypeQueue::enqueue(); the local machine types
// the same paste with enqueue_legacy(). The keys they press, in order, are
// the same.
TEST(RemoteInput, TheCoreTypesWhatTheLocalQueueWouldType) {
  std::string const autocmd =
      std::string(
          "10 PRINT \"Hi, there!\" ; 3*4+(5/2)-[x]{y}<>?@#$%^&|\\'`_\n") +
      '\a' + static_cast<char>(CPC_CUR_UP) + '\a' +
      static_cast<char>(CPC_COPY) + "~" + '\a' + static_cast<char>(CPC_ESC);
  AutoTypeQueue local;
  local.enqueue_legacy(autocmd);
  int skipped = -1;
  std::vector<std::string> const text =
      remote::autocmd_to_text(autocmd, 1024, skipped);
  ASSERT_EQ(text.size(), 1u);
  EXPECT_EQ(skipped, 0);
  AutoTypeQueue core;
  ASSERT_EQ(core.enqueue(text[0]), "") << text[0];
  auto const want = typed_by(local);
  EXPECT_GT(want.size(), 80u);
  EXPECT_EQ(typed_by(core), want) << text[0];
}
