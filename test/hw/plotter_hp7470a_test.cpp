/* plotter_hp7470a_test.cpp — the HP 7470A plotter Device: the HP-GL parser
 * against recorded pages (acid test 1), the response protocol
 * end-to-end through the RS232 card on the same board (acid 2), XON/XOFF
 * thresholds, and a mid-plot snapshot. See docs/hardware/plotter-device.md. */

#include "hw/plotter_hp7470a.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>  // std::memcmp — libstdc++ does not provide it transitively
#include <string>
#include <vector>

#include "hw/board.h"
#include "hw/plotter_page.h"
#include "hw/rs232.h"

namespace {

constexpr uint32_t BIT_TIME = 128;  // divisor 1
constexpr uint32_t BYTE_TIME = 10 * BIT_TIME;
constexpr uint32_t DRAIN_TIME = 2 * BYTE_TIME;  // the device's service period

// ── plotter-only rig: the test drives serial.txd like the card would ────

struct PlotterRig {
  std::vector<uint8_t> mem;
  Board board;
  Device dev;

  void tick(bool txd_level = true) {
    board.bus.serial.txd = txd_level;
    board_tick(&board);
  }
};

void make_plotter_rig(PlotterRig& rig) {
  rig.mem.assign(plotter_hp7470a_state_size(), 0);
  rig.dev = plotter_hp7470a_init(rig.mem.data());
  board_init(&rig.board);
  board_add(&rig.board, rig.dev);
  board_reset(&rig.board);
  plotter_hp7470a_set_plugged(&rig.dev, 1);
  plotter_hp7470a_set_baud_divisor(&rig.dev, 1);
}

// Clock one 8N1 frame into the plotter's receive line.
void drive_frame(PlotterRig& rig, uint8_t byte) {
  for (uint32_t i = 0; i < BIT_TIME; i++) rig.tick(false);  // start
  for (int bit = 0; bit < 8; bit++) {
    const bool level = (byte >> bit) & 1;
    for (uint32_t i = 0; i < BIT_TIME; i++) rig.tick(level);
  }
  for (uint32_t i = 0; i < BIT_TIME; i++) rig.tick(true);  // stop
}

// Frame + enough idle that the input buffer drains before the next byte.
void drive_byte_paced(PlotterRig& rig, uint8_t byte) {
  drive_frame(rig, byte);
  for (uint32_t i = 0; i < DRAIN_TIME + 64; i++) rig.tick(true);
}

void feed_paced(PlotterRig& rig, const std::string& bytes) {
  for (char c : bytes) drive_byte_paced(rig, static_cast<uint8_t>(c));
  for (uint32_t i = 0; i < 3 * DRAIN_TIME; i++) rig.tick(true);
}

// ── the page, checked against a recorded one ─────────────────────────────

using plotter_page::kArc;
using plotter_page::kCircle;
using plotter_page::kLabel;
using plotter_page::kLine;

struct Want {
  plotter_page::SegType type;
  int pen;
  float x1, y1, x2, y2, radius, start_angle, sweep_angle;
  const char* text = "";
  float char_height = 0.269f;
};

// Feeds `hpgl` and compares the page, solid lines all of it, with `want`. The
// pages below were recorded from a second, independent HP-GL parser, the one
// the emulator had before the Device.
void expect_page(const std::string& hpgl, const std::vector<Want>& want) {
  PlotterRig rig;
  make_plotter_rig(rig);
  feed_paced(rig, hpgl);
  const PlotSeg* segs = nullptr;
  const size_t n = plotter_hp7470a_segments(&rig.dev, &segs);
  ASSERT_EQ(n, want.size()) << hpgl;
  for (size_t i = 0; i < n; i++) {
    SCOPED_TRACE("segment " + std::to_string(i) + " of: " + hpgl);
    const PlotSeg& s = segs[i];
    const Want& w = want[i];
    EXPECT_EQ(static_cast<int>(s.type), static_cast<int>(w.type));
    EXPECT_EQ(static_cast<int>(s.pen), w.pen);
    EXPECT_EQ(static_cast<int>(s.line_type), -1);
    EXPECT_NEAR(s.x1, w.x1, 0.001f);
    EXPECT_NEAR(s.y1, w.y1, 0.001f);
    EXPECT_NEAR(s.x2, w.x2, 0.001f);
    EXPECT_NEAR(s.y2, w.y2, 0.001f);
    EXPECT_NEAR(s.radius, w.radius, 0.001f);
    EXPECT_NEAR(s.start_angle, w.start_angle, 0.001f);
    EXPECT_NEAR(s.sweep_angle, w.sweep_angle, 0.001f);
    EXPECT_FLOAT_EQ(s.pattern_len, 0);
    EXPECT_STREQ(s.text, w.text);
    if (w.type == kLabel) {
      EXPECT_FLOAT_EQ(s.char_height, w.char_height);
    }
  }
}

// ── card + plotter rig for the wire-level response tests ─────────────────

struct DuoRig {
  std::vector<uint8_t> card_mem, plt_mem;
  Board board;
  Device card, plt;

  void tick() { board_tick(&board); }
};

void make_duo_rig(DuoRig& rig) {
  rig.card_mem.assign(rs232_state_size(), 0);
  rig.plt_mem.assign(plotter_hp7470a_state_size(), 0);
  rig.card = rs232_init(rig.card_mem.data());
  rig.plt = plotter_hp7470a_init(rig.plt_mem.data());
  board_init(&rig.board);
  board_add(&rig.board, rig.card);
  board_add(&rig.board, rig.plt);
  board_reset(&rig.board);
  rs232_set_plugged(&rig.card, 1);
  plotter_hp7470a_set_plugged(&rig.plt, 1);
  plotter_hp7470a_set_baud_divisor(&rig.plt, 1);
}

void duo_io_write(DuoRig& rig, uint16_t addr, uint8_t val) {
  rig.board.bus.cpu.iorq = true;
  rig.board.bus.cpu.wr = true;
  rig.board.bus.cpu.addr = addr;
  rig.board.bus.cpu.data = val;
  rig.tick();
  rig.tick();  // deassert
}

uint8_t duo_io_read(DuoRig& rig, uint16_t addr) {
  rig.board.bus.cpu.iorq = true;
  rig.board.bus.cpu.rd = true;
  rig.board.bus.cpu.addr = addr;
  rig.tick();
  const uint8_t val = rig.board.bus.cpu.data;
  rig.tick();  // deassert
  return val;
}

void duo_set_card_divisor(DuoRig& rig, uint16_t divisor) {
  duo_io_write(rig, 0xFBDF, 0x36);  // counter 0, LSB/MSB, mode 3
  duo_io_write(rig, 0xFBDC, static_cast<uint8_t>(divisor & 0xFF));
  duo_io_write(rig, 0xFBDC, static_cast<uint8_t>(divisor >> 8));
}

// Send one byte through the DART, waiting for TX-buffer-empty first.
void dart_send(DuoRig& rig, uint8_t byte) {
  for (int guard = 0; guard < 40; guard++) {
    if (duo_io_read(rig, 0xFADD) & 0x04) break;  // RR0 TX buffer empty
    for (int i = 0; i < 200; i++) rig.tick();
  }
  duo_io_write(rig, 0xFADC, byte);
}

// Collect the plotter's reply through the DART until CR (or timeout).
std::string dart_recv_line(DuoRig& rig) {
  std::string line;
  for (int guard = 0; guard < 4000; guard++) {
    if (duo_io_read(rig, 0xFADD) & 0x01) {  // RR0 RX available
      const char c = static_cast<char>(duo_io_read(rig, 0xFADC));
      line += c;
      if (c == '\r') return line;
    }
    for (int i = 0; i < 200; i++) rig.tick();
  }
  return line;
}

std::string query(DuoRig& rig, const std::string& q) {
  for (char c : q) dart_send(rig, static_cast<uint8_t>(c));
  return dart_recv_line(rig);
}

// ── a UART sniffer for the plotter's TX line (flow-control test) ─────────

struct Sniffer {
  uint8_t phase = 0, shift = 0, bits = 0;
  uint32_t cycle = 0;
  uint8_t prev = 1;
  std::vector<uint8_t> bytes;

  void sample(uint8_t line) {
    switch (phase) {
      case 0:
        if (prev && !line) {
          phase = 1;
          cycle = 0;
        }
        break;
      case 1:
        if (++cycle >= BIT_TIME / 2) {
          phase = line ? 0 : 2;
          cycle = 0;
          shift = 0;
          bits = 0;
        }
        break;
      case 2:
        if (++cycle >= BIT_TIME) {
          cycle = 0;
          shift = static_cast<uint8_t>((shift >> 1) | (line ? 0x80u : 0u));
          if (++bits == 8) phase = 3;
        }
        break;
      default:
        if (++cycle >= BIT_TIME) {
          if (line) bytes.push_back(shift);
          phase = 0;
          cycle = 0;
        }
        break;
    }
    prev = line;
  }
};

}  // namespace

// ── acid 1: the HP-GL parser ─────────────────────────────────────────────

TEST(PlotterHp7470a, FullCommandSet) {
  expect_page(
      "IN;SP1;PA100,100;PD;PA500,100,500,500;PU;CI250;AA400,400,90;"
      "EA600,600;LT2;PA0,0;PR50,50;LBHello\x03"
      "DT*;SP1;PD;LBWorld*PU;SC0,100,0,100;IP100,100,900,900;"
      "IW0,0,5000,5000;DF;AR100,100,45;ER200,200;SI0.5,0.7;DI0,1;"
      "SP2;PD;PA1000,1000;PU;",
      {
          {kLine, 1, 100, 100, 500, 100, 0, 0, 0},
          {kLine, 1, 500, 100, 500, 500, 0, 0, 0},
          {kCircle, 1, 500, 500, 0, 0, 250, 0, 0},
          {kArc, 1, 400, 400, 0, 0, 141.4214f, 45, 90},
          {kLine, 1, 300, 500, 600, 500, 0, 0, 0},
          {kLine, 1, 600, 500, 600, 600, 0, 0, 0},
          {kLine, 1, 600, 600, 300, 600, 0, 0, 0},
          {kLine, 1, 300, 600, 300, 500, 0, 0, 0},
          {kLabel, 1, 50, 50, 0, 0, 0, 0, 0, "Hello"},
          {kLabel, 1, 424, 50, 0, 0, 0, 0, 0, "World"},
          {kArc, 1, 897.9999f, 150, 0, 0, 141.4214f, -135, 45},
          {kLine, 1, 897.9999f, 8.578644f, 1098, 8.578644f, 0, 0, 0},
          {kLine, 1, 1098, 8.578644f, 1098, 208.5786f, 0, 0, 0},
          {kLine, 1, 1098, 208.5786f, 897.9999f, 208.5786f, 0, 0, 0},
          {kLine, 1, 897.9999f, 208.5786f, 897.9999f, 8.578644f, 0, 0, 0},
          {kLine, 2, 897.9999f, 8.578644f, 1000, 1000, 0, 0, 0},
      });
}

TEST(PlotterHp7470a, LowercaseAndWhitespace) {
  expect_page(
      "in;sp1;pa 200 , 300;pd;pa4000,4000;pu;PD;PA-100,-100;PU;"
      "sp0;PD;PA50,50;CI99;SP1;LT;CI42;PA;PD;PU;",
      {
          {kLine, 1, 200, 300, 4000, 4000, 0, 0, 0},
          {kLine, 1, 4000, 4000, 0, 0, 0, 0, 0},
          {kCircle, 1, 50, 50, 0, 0, 42, 0, 0},
      });
}

// What the plotter draws for `hpgl`.
std::vector<PlotSeg> plot(const std::string& hpgl) {
  PlotterRig rig;
  make_plotter_rig(rig);
  feed_paced(rig, hpgl);
  const PlotSeg* segs = nullptr;
  const size_t n = plotter_hp7470a_segments(&rig.dev, &segs);
  return std::vector<PlotSeg>(segs, segs + n);
}

void expect_line(const PlotSeg& s, float x1, float y1, float x2, float y2) {
  EXPECT_EQ(s.type, 0);
  EXPECT_NEAR(s.x1, x1, 0.01f);
  EXPECT_NEAR(s.y1, y1, 0.01f);
  EXPECT_NEAR(s.x2, x2, 0.01f);
  EXPECT_NEAR(s.y2, y2, 0.01f);
}

// HP 7470A manual, ch. 1: spaces and a sign separate numbers like a comma
// does, and the next mnemonic ends an instruction like a semicolon does.
TEST(PlotterHp7470a, SeparatorsAndMissingSemicolons) {
  for (const char* hpgl : {
           "IN;SP1;PU100,200;PD700,800;PU;",
           "IN;SP1;PU100 200;PD700 800;PU;",
           "INSP1PU100,200PD700,800PU",
           "IN SP 1 PU 100 200 P D , 700 , 800;",
           "IN;SP1;PU100+200;PD700+800;",
           "\x1b.I81;;17:\x1b.N;19:INSP1PA100,200PDPA700,800PU;",
           "\x1b.(\x1b.I81;;:IN;SP1PU100,200PD700,800;",
       }) {
    SCOPED_TRACE(hpgl);
    std::vector<PlotSeg> const s = plot(hpgl);
    ASSERT_EQ(s.size(), 1u);
    expect_line(s[0], 100, 200, 700, 800);
  }
  std::vector<PlotSeg> const s =
      plot("IN;SP1;SC-10,10,-10,10;IP0 0 1000 1000PU-5-5PD5-5SMAPU0,0DTxLBabx");
  ASSERT_EQ(s.size(), 2u);
  expect_line(s[0], 250, 250, 750, 250);
  EXPECT_STREQ(s[1].text, "ab");
}

// P1 and P2 after IN are inside the paper's corners, not on them.
TEST(PlotterHp7470a, ScalingUsesTheDefaultP1P2) {
  for (const char* ip : {"", "IP;", "IP1,1,2,2;IN;SP1;", "IP1,1,2,2;IP;"}) {
    SCOPED_TRACE(ip);
    std::vector<PlotSeg> const s =
        plot(std::string("IN;SP1;") + ip + "SC0,1,0,1;PU0,0;PD1,1;");
    ASSERT_EQ(s.size(), 1u);
    expect_line(s[0], 250, 279, 10250, 7479);
  }
}

TEST(PlotterHp7470a, RelativeArcAndRectangleAreScaled) {
  // One user unit is 100 plotter units across, 50 up; user 0,0 is not at 0,0.
  std::string const setup = "IN;SP1;IP1000,1000,2000,1500;SC0,10,0,10;PU1,1;";
  std::vector<PlotSeg> s = plot(setup + "ER2,4;");
  ASSERT_EQ(s.size(), 4u);
  expect_line(s[0], 1100, 1050, 1300, 1050);
  expect_line(s[1], 1300, 1050, 1300, 1250);
  s = plot(setup + "AR3,2,90;");
  ASSERT_EQ(s.size(), 1u);
  EXPECT_FLOAT_EQ(s[0].x1, 1400);
  EXPECT_FLOAT_EQ(s[0].y1, 1150);
  EXPECT_FLOAT_EQ(s[0].radius, std::hypot(300.0f, 100.0f));
}

TEST(PlotterHp7470a, WindowClipsLines) {
  std::string const w = "IN;SP1;IW1000,1000,2000,2000;";
  std::vector<PlotSeg> s = plot(w + "PU0,1500;PD3000,1500;");
  ASSERT_EQ(s.size(), 1u);
  expect_line(s[0], 1000, 1500, 2000, 1500);
  s = plot(w + "PU500,1000;PD1500,2000;");  // over the corner region
  ASSERT_EQ(s.size(), 1u);
  expect_line(s[0], 1000, 1500, 1500, 2000);
  EXPECT_TRUE(plot(w + "PU0,0;PD3000,500;").empty());
  EXPECT_TRUE(plot("IN;SP1;IW2000,2000,1000,1000;PU0,0;PD3000,3000;").empty());
  // IW without parameters, DF and IN open it to the whole sheet again.
  for (const char* reset : {"IW;", "DF;", "IN;SP1;"})
    EXPECT_EQ(plot(w + reset + "PU0,0;PD3000,500;").size(), 1u) << reset;
  // The edge of the paper clips too.
  s = plot("IN;SP1;PU5000,5000;PD20000,5000;");
  ASSERT_EQ(s.size(), 1u);
  expect_line(s[0], 5000, 5000, 10900, 5000);
}

TEST(PlotterHp7470a, WindowClipsCirclesAndArcs) {
  std::string const w = "IN;SP1;IW1000,1000,2000,2000;";
  std::vector<PlotSeg> s = plot(w + "PU1500,1500;CI100;");
  ASSERT_EQ(s.size(), 1u);
  EXPECT_EQ(s[0].type, 1);  // whole
  // Around the lower left corner: the quarter from 0 to 90 degrees is left.
  s = plot(w + "PU1000,1000;CI500;");
  ASSERT_EQ(s.size(), 1u);
  EXPECT_EQ(s[0].type, 2);
  EXPECT_NEAR(s[0].start_angle, 0, 0.01);
  EXPECT_NEAR(s[0].sweep_angle, 90, 0.01);
  // Cut by the left edge: the arc clockwise from the top to the bottom.
  s = plot(w + "PU1000,1800;AA1000,1500,-360;");
  ASSERT_EQ(s.size(), 1u);
  EXPECT_NEAR(s[0].start_angle, 90, 0.01);
  EXPECT_NEAR(s[0].sweep_angle, -180, 0.01);
  // Larger than the window on all sides, and elsewhere.
  EXPECT_TRUE(plot(w + "PU1500,1500;CI800;").empty());
  EXPECT_TRUE(plot(w + "PU5000,5000;CI100;").empty());
  // Through all four sides: four pieces.
  EXPECT_EQ(plot(w + "PU1500,1500;CI600;").size(), 4u);
}

TEST(PlotterHp7470a, AnArcIsAtMostOneTurn) {
  // The pen still goes the whole way: 450 degrees end a quarter turn on.
  for (std::string const sweep : {"450", "-450", "99999999999"}) {
    std::string const hpgl =
        "IN;SP1;PU5000,3000;AA5000,4000," + sweep + ";PD5000,4000;";
    std::vector<PlotSeg> const s = plot(hpgl);
    ASSERT_EQ(s.size(), 2u) << sweep;
    EXPECT_EQ(s[0].sweep_angle, sweep[0] == '-' ? -360 : 360) << sweep;
    if (sweep == "450") expect_line(s[1], 6000, 4000, 5000, 4000);
    if (sweep == "-450") expect_line(s[1], 4000, 4000, 5000, 4000);
  }
}

TEST(PlotterHp7470a, LineTypes) {
  std::string const line = "PU0,0;PD1000,0;PU;";
  // 4 % of the distance P1-P2 unless LT says otherwise.
  float const diagonal = std::hypot(10000.0f, 7200.0f);
  std::vector<PlotSeg> s =
      plot("IN;SP1;" + line + "LT2;" + line + "LT5,10;" + line + "LT7;" + line +
           "LT;" + line + "LT3;LT-1;" + line);
  ASSERT_EQ(s.size(), 6u);
  int const types[] = {-1, 2, 5, 5, -1, -1};
  for (size_t i = 0; i < s.size(); ++i) EXPECT_EQ(s[i].line_type, types[i]);
  EXPECT_NEAR(s[1].pattern_len, diagonal * 0.04f, 0.01f);
  EXPECT_NEAR(s[2].pattern_len, diagonal * 0.10f, 0.01f);
  EXPECT_NEAR(s[3].pattern_len, diagonal * 0.10f, 0.01f);
}

TEST(PlotterHp7470a, LabelControlCharacters) {
  // Characters 0.5 x 1 cm: a step is 200 units, a line 800.
  std::vector<PlotSeg> const s = plot(
      "IN;SP1;SI0.5,1;PU1000,5000;LBab\r\n\x07"
      "cd\b_\nef\x03"
      "LBg\x03");
  ASSERT_EQ(s.size(), 5u);
  const char* const text[] = {"ab", "cd", "_", "ef", "g"};
  float const x[] = {1000, 1000, 1200, 1400, 1800};
  float const y[] = {5000, 4200, 4200, 3400, 3400};
  for (size_t i = 0; i < s.size(); ++i) {
    SCOPED_TRACE(i);
    EXPECT_STREQ(s[i].text, text[i]);
    EXPECT_NEAR(s[i].x1, x[i], 0.01f);
    EXPECT_NEAR(s[i].y1, y[i], 0.01f);
    EXPECT_FLOAT_EQ(s[i].char_height, 1);
  }
}

TEST(PlotterHp7470a, LabelDirectionAndClipping) {
  std::vector<PlotSeg> s =
      plot("IN;SP1;SI0.5,1;DI0,3;PU1000,1000;LBab\ncd\x03");
  ASSERT_EQ(s.size(), 2u);
  EXPECT_FLOAT_EQ(s[0].start_angle, 90);
  EXPECT_NEAR(s[1].x1, 1800, 0.01f);  // down a line is to the right here
  EXPECT_NEAR(s[1].y1, 1400, 0.01f);
  // Characters that would start outside the window are not printed.
  s = plot("IN;SP1;SI0.5,1;IW1000,0,1500,2000;PU700,100;LBabcdefg\x03");
  ASSERT_EQ(s.size(), 1u);
  EXPECT_STREQ(s[0].text, "cde");
  EXPECT_NEAR(s[0].x1, 1100, 0.01f);
}

TEST(PlotterHp7470a, EscSequencesShedTheirEsc) {
  // The GSX init preamble: ESC is a dropped control character; the
  // printable remainder parses as unknown mnemonics and is ignored.
  expect_page("\x1b.I81;;17:\x1b.N;19:IN;SP1;PD;PA10,10;PU;",
              {
                  {kLine, 1, 0, 0, 10, 10, 0, 0, 0},
              });
}

TEST(PlotterHp7470a, ScalingAndRelativeMoves) {
  expect_page(
      "IN;SC0,10,0,10;IP0,0,1000,1000;SP1;PD;PA5,5;PR1,1,2,0;PU;CI3;"
      "AA5,5,180;SC;PD;PA100,100;PU;",
      {
          {kLine, 1, 0, 0, 500, 500, 0, 0, 0},
          {kLine, 1, 500, 500, 600, 600, 0, 0, 0},
          {kLine, 1, 600, 600, 800, 600, 0, 0, 0},
          {kCircle, 1, 800, 600, 0, 0, 300, 0, 0},
          {kArc, 1, 500, 500, 0, 0, 316.2278f, 18.43495f, 180},
          {kLine, 1, 200, 399.9999f, 100, 100, 0, 0, 0},
      });
}

TEST(PlotterHp7470a, LabelsAndTerminators) {
  expect_page(
      "IN;SP1;LB\x03"            // empty label: no segment
      "PA100,200;LBabc def\x03"  // spaces inside label text
      "DT#;SI1,1;DI1,0.5;LBwith#SP2;LBpen2\x03;PU;",
      {
          {kLabel, 1, 100, 200, 0, 0, 0, 0, 0, "abc def"},
          {kLabel, 1, 623.6f, 200, 0, 0, 0, 26.56505f, 0, "with", 1},
      });
}

// The layout has no heap to put a run in: a long one comes in pieces that
// follow each other on the paper.
TEST(PlotterHp7470a, ALongLabelIsLaidOutInPieces) {
  std::string text;
  for (int i = 0; i < 600; ++i) text += static_cast<char>('a' + (i % 26));
  plotter_page::Window const paper{0, 0, plotter_page::kMaxX,
                                   plotter_page::kMaxY};
  plotter_page::LabelStyle const style{0.025f, 0.05f, 1, 0};  // 10 units a step
  plotter_page::LabelPen pen{100, 200, 100, 200};
  std::string got;
  plotter_page::lay_out_label(
      paper, style, text.data(), text.size(), pen,
      [&](float at_x, float at_y, const char* run, size_t len) {
        EXPECT_FLOAT_EQ(at_x, 100 + (10.0f * static_cast<float>(got.size())));
        EXPECT_FLOAT_EQ(at_y, 200);
        got.append(run, len);
      });
  EXPECT_EQ(got, text);
}

std::string points(int from, int to) {
  std::string s;
  for (int i = from; i <= to; ++i) {
    if (!s.empty()) s += i % 7 == 0 ? " , " : ",";
    s += std::to_string(i * 10) + (i % 5 == 0 ? "-" : ",") +
         std::to_string(i % 2 != 0 ? 100 : 200);
  }
  return s;
}

// A move takes any number of points, not the 32 or so its buffer holds.
TEST(PlotterHp7470a, AMoveOfManyPointsIsDrawnToItsEnd) {
  std::vector<PlotSeg> s = plot("IN;SP1;PU0,0;PD" + points(1, 400) + ";PU;");
  // Every fifth point has y < 0, off the paper: its two lines are clipped.
  ASSERT_EQ(s.size(), 400u);
  expect_line(s[0], 0, 0, 10, 100);
  expect_line(s[395], 3950 + (10.0f * 100 / 300), 0, 3960, 200);
  expect_line(s[398], 3980, 200, 3990, 100);
  // Short numbers: over 64 of them come before the buffer is full.
  std::string ones = "IN;SP1;PU0,0;PD;PR";
  for (int i = 0; i < 300; ++i) ones += "1,1,";
  s = plot(ones + ";PU1,1;");
  ASSERT_EQ(s.size(), 300u);
  expect_line(s[299], 299, 299, 300, 300);
  EXPECT_EQ(plot("IN;SP1;PU" + points(1, 200) + ";PD7,7;").size(), 1u);
}

// All the text of a long label is on the page, in segments that follow each
// other, and CR still goes back to where its line began.
TEST(PlotterHp7470a, ALongLabelIsDrawnToItsEnd) {
  std::string text;
  for (int i = 0; i < 600; ++i) text += static_cast<char>('a' + (i % 26));
  std::string const hpgl =
      "IN;SP1;SI0.025,0.05;PU100,500;LB" + text + "\r\nnext\x03PU;";
  std::vector<PlotSeg> const s = plot(hpgl);
  std::string got;
  for (const PlotSeg& seg : s) {
    if (std::string(seg.text) == "next") {
      EXPECT_NEAR(seg.x1, 100, 0.01f);
      EXPECT_NEAR(seg.y1, 460, 0.01f);
      continue;
    }
    EXPECT_NEAR(seg.x1, 100 + (10.0f * static_cast<float>(got.size())), 0.1f);
    got += seg.text;
  }
  EXPECT_EQ(got, text);
}

TEST(PlotterHp7470a, CrLfAsWhitespace) {
  expect_page("IN;\r\nSP1;\rPD;\nPA1,1;\r\nPA2,2;PU;",
              {
                  {kLine, 1, 0, 0, 1, 1, 0, 0, 0},
                  {kLine, 1, 1, 1, 2, 2, 0, 0, 0},
              });
}

// ── acid 2: the response protocol, end-to-end through the card ───────────

TEST(PlotterHp7470a, RespondsToStatusQuery) {
  DuoRig rig;
  make_duo_rig(rig);
  duo_set_card_divisor(rig, 1);
  EXPECT_EQ(query(rig, "OS;"), "16\r");
}

TEST(PlotterHp7470a, RespondsToDimensionAndIdQueries) {
  DuoRig rig;
  make_duo_rig(rig);
  duo_set_card_divisor(rig, 1);
  EXPECT_EQ(query(rig, "OD;"), "0,0,10900,7650\r");
  EXPECT_EQ(query(rig, "OI;"), "7470A\r");
}

TEST(PlotterHp7470a, RespondsToPositionScaleAndErrorQueries) {
  DuoRig rig;
  make_duo_rig(rig);
  duo_set_card_divisor(rig, 1);
  EXPECT_EQ(query(rig, "IN;SP1;PA100,200;PD;OA;"), "100,200,1\r");
  EXPECT_EQ(query(rig, "OC;"), "100,200,1\r");
  EXPECT_EQ(query(rig, "IP0,0,1000,2000;SC0,10,0,10;OC;"), "1.0000,1.0000,1\r");
  EXPECT_EQ(query(rig, "OP;"), "0,0,1000,2000\r");
  EXPECT_EQ(query(rig, "IW1,2,3,4;OW;"), "1,2,3,4\r");
  EXPECT_EQ(query(rig, "OF;"), "40,40\r");
  EXPECT_EQ(query(rig, "OO;"), "0,1,0,0,1,0,0,0\r");
  EXPECT_EQ(query(rig, "IN;VS10;OE;"), "0\r") << "a known instruction";
  EXPECT_EQ(query(rig, "QQ1;AA1;OE;"), "1\r") << "the first error stays";
  EXPECT_EQ(query(rig, "OE;"), "0\r") << "read once";
  EXPECT_EQ(query(rig, "QQ1;OS;"), "48\r") << "ready, with an error to read";
  EXPECT_EQ(query(rig, "OS;"), "48\r") << "OS does not clear it";
  EXPECT_EQ(query(rig, "OE;"), "1\r");
  EXPECT_EQ(query(rig, "OS;"), "16\r");
  EXPECT_EQ(query(rig, "AA1;OE;"), "2\r");
}

// Numbers no coordinate or pen number holds.
TEST(PlotterHp7470a, NumbersOutOfRangeAreHeldInRange) {
  DuoRig rig;
  make_duo_rig(rig);
  duo_set_card_divisor(rig, 1);
  EXPECT_EQ(query(rig, "IN;PA99999999999,-99999999999;OA;"),
            "32767,-32768,0\r");
  EXPECT_EQ(query(rig, "PR30000,-30000;PR30000,-30000;OA;"),
            "32767,-32768,0\r");
  EXPECT_EQ(query(rig, "IN;SP257;PD100,100;OE;"), "0\r");
  PlotterRegs regs{};
  plotter_hp7470a_peek(&rig.plt, &regs);
  EXPECT_EQ(regs.selected_pen, 0);
}

// The program waits for the reply, so it must come whatever stands before the
// query, and at the CR some programs end it with. Text is no query.
TEST(PlotterHp7470a, AnswersAQueryAfterAnUnterminatedInstruction) {
  DuoRig rig;
  make_duo_rig(rig);
  duo_set_card_divisor(rig, 1);
  EXPECT_EQ(query(rig, "IN;SP1PU 1 1 OS;"), "16\r");
  EXPECT_EQ(query(rig, "OI\r"), "7470A\r");
  EXPECT_EQ(query(rig, "LBOS;OS;\x03OI;"), "7470A\r");
}

TEST(PlotterHp7470a, EnqReportsBufferSpace) {
  DuoRig rig;
  make_duo_rig(rig);
  duo_set_card_divisor(rig, 1);
  EXPECT_EQ(query(rig, "\x05"), "128\r");  // idle buffer: at most 128
}

// ── flow control ─────────────────────────────────────────────────────────

TEST(PlotterHp7470a, XoffWhenBufferFillsXonWhenDrained) {
  PlotterRig rig;
  make_plotter_rig(rig);
  Sniffer sniff;

  // Back-to-back frames outpace the 2-byte-time service rate: the buffer
  // climbs at one byte per two frames. 520 bytes crosses the XOFF line
  // (free < 32, i.e. fill > 223) with margin.
  for (int i = 0; i < 520; i++) {
    const uint8_t byte = 'A';
    for (uint32_t k = 0; k < BIT_TIME; k++) {
      rig.tick(false);
      sniff.sample(rig.board.bus.serial.rxd);
    }
    for (int bit = 0; bit < 8; bit++) {
      const bool level = (byte >> bit) & 1;
      for (uint32_t k = 0; k < BIT_TIME; k++) {
        rig.tick(level);
        sniff.sample(rig.board.bus.serial.rxd);
      }
    }
    for (uint32_t k = 0; k < BIT_TIME; k++) {
      rig.tick(true);
      sniff.sample(rig.board.bus.serial.rxd);
    }
  }
  PlotterRegs regs{};
  plotter_hp7470a_peek(&rig.dev, &regs);
  EXPECT_GT(regs.buffer_fill, 200);
  EXPECT_EQ(regs.flow_stopped, 1);
  ASSERT_FALSE(sniff.bytes.empty());
  bool saw_xoff = false;
  for (uint8_t b : sniff.bytes) saw_xoff |= (b == 0x13);
  EXPECT_TRUE(saw_xoff) << "XOFF never transmitted";

  // Stop sending; the buffer drains at one byte per two byte-times and XON
  // follows once free space recovers past 128.
  for (uint32_t k = 0; k < 300 * DRAIN_TIME; k++) {
    rig.tick(true);
    sniff.sample(rig.board.bus.serial.rxd);
  }
  plotter_hp7470a_peek(&rig.dev, &regs);
  EXPECT_EQ(regs.buffer_fill, 0);
  EXPECT_EQ(regs.flow_stopped, 0);
  bool saw_xon = false;
  for (uint8_t b : sniff.bytes) saw_xon |= (b == 0x11);
  EXPECT_TRUE(saw_xon) << "XON never transmitted";
}

// ── snapshot mid-plot ────────────────────────────────────────────────────

TEST(PlotterHp7470a, SnapshotMidPlotResumesIdentically) {
  PlotterRig a;
  make_plotter_rig(a);
  feed_paced(a, "IN;SP1;PA0,0;PD;PA100,100;");

  std::vector<uint8_t> blob(a.dev.state_size(a.dev.self));
  a.dev.save(a.dev.self, blob.data());

  PlotterRig b;
  make_plotter_rig(b);
  b.dev.load(b.dev.self, blob.data());

  const std::string rest = "PA200,50;PU;CI40;";
  feed_paced(a, rest);
  feed_paced(b, rest);

  const PlotSeg *sa = nullptr, *sb = nullptr;
  const size_t na = plotter_hp7470a_segments(&a.dev, &sa);
  const size_t nb = plotter_hp7470a_segments(&b.dev, &sb);
  ASSERT_EQ(na, nb);
  EXPECT_EQ(std::memcmp(sa, sb, na * sizeof(PlotSeg)), 0);
}

// The same in the middle of a long move and of a long label.
TEST(PlotterHp7470a, SnapshotInsideALongInstructionResumesIdentically) {
  std::string const label =
      "IN;SP1;SI0.025,0.05;PU100,500;LB" + std::string(300, 'x');
  std::string const move = "IN;SP1;PU0,0;PD" + points(1, 60);
  for (std::string const& begin : {label, move}) {
    std::string const rest =
        begin == label ? std::string(90, 'y') + "\r\nz\x03" : ",1000,1000;";
    PlotterRig a;
    make_plotter_rig(a);
    feed_paced(a, begin);
    std::vector<uint8_t> blob(a.dev.state_size(a.dev.self));
    a.dev.save(a.dev.self, blob.data());
    PlotterRig b;
    make_plotter_rig(b);
    b.dev.load(b.dev.self, blob.data());
    feed_paced(b, rest);
    std::vector<PlotSeg> const whole = plot(begin + rest);
    const PlotSeg* sb = nullptr;
    ASSERT_EQ(plotter_hp7470a_segments(&b.dev, &sb), whole.size());
    EXPECT_EQ(std::memcmp(whole.data(), sb, whole.size() * sizeof(PlotSeg)), 0);
  }
}

// The state blob holds the segments drawn and no more: it grows by one
// PlotSeg per segment, says so itself, and round-trips the page.
TEST(PlotterHp7470a, StateSizeFollowsTheSegmentsDrawn) {
  PlotterRig a;
  make_plotter_rig(a);
  const size_t empty = a.dev.state_size(a.dev.self);
  EXPECT_LT(empty, 4096u) << "a blank page is no 16384-segment store";
  feed_paced(a, "IN;SP1;PA0,0;PD;PA100,100;PA200,0;PU;");
  const PlotSeg* sa = nullptr;
  const size_t na = plotter_hp7470a_segments(&a.dev, &sa);
  ASSERT_GT(na, 0u);
  const size_t size = a.dev.state_size(a.dev.self);
  EXPECT_EQ(size, empty + (na * sizeof(PlotSeg)));

  std::vector<uint8_t> blob(size);
  a.dev.save(a.dev.self, blob.data());
  EXPECT_EQ(plotter_hp7470a_state_fits(blob.data(), blob.size()), 1);
  EXPECT_EQ(plotter_hp7470a_state_fits(blob.data(), blob.size() - 1), 0);
  blob.push_back(0);
  EXPECT_EQ(plotter_hp7470a_state_fits(blob.data(), blob.size()), 0);
  blob.pop_back();

  PlotterRig b;
  make_plotter_rig(b);
  b.dev.load(b.dev.self, blob.data());
  EXPECT_EQ(b.dev.state_size(b.dev.self), size);
  const PlotSeg* sb = nullptr;
  ASSERT_EQ(plotter_hp7470a_segments(&b.dev, &sb), na);
  EXPECT_EQ(std::memcmp(sa, sb, na * sizeof(PlotSeg)), 0);
}

// Format 2 blobs, in snapshots saved before the line patterns were drawn, had
// neither the last field of the state nor the last two of a segment.
TEST(PlotterHp7470a, LoadsAFormat2Blob) {
  PlotterRig a;
  make_plotter_rig(a);
  feed_paced(a, "IN;SP1;LT2,20;PU0,0;PD100,100;PD200,0;");
  const PlotSeg* sa = nullptr;
  const size_t n = plotter_hp7470a_segments(&a.dev, &sa);
  ASSERT_EQ(n, 2u);
  std::vector<uint8_t> now(a.dev.state_size(a.dev.self));
  a.dev.save(a.dev.self, now.data());
  const size_t head = now.size() - (n * sizeof(PlotSeg));
  constexpr size_t kOldSeg = 96;
  std::vector<uint8_t> old(now.begin(),
                           now.begin() + static_cast<std::ptrdiff_t>(head - 4));
  old[0] = 2;
  for (size_t i = 0; i < n; ++i) {
    const uint8_t* from = now.data() + head + (i * sizeof(PlotSeg));
    old.insert(old.end(), from, from + kOldSeg);
  }
  ASSERT_EQ(plotter_hp7470a_state_fits(old.data(), old.size()), 1);
  EXPECT_EQ(plotter_hp7470a_state_fits(old.data(), old.size() - 1), 0);

  PlotterRig b;
  make_plotter_rig(b);
  b.dev.load(b.dev.self, old.data());
  const PlotSeg* sb = nullptr;
  ASSERT_EQ(plotter_hp7470a_segments(&b.dev, &sb), n);
  for (size_t i = 0; i < n; ++i) {
    EXPECT_EQ(std::memcmp(&sa[i], &sb[i], kOldSeg), 0) << i;
    EXPECT_NEAR(sb[i].pattern_len, 492.9f, 0.1f);
    EXPECT_FLOAT_EQ(sb[i].char_height, 0.269f);
  }
  feed_paced(b, "PD300,300;");  // and it goes on, with the default length
  ASSERT_EQ(plotter_hp7470a_segments(&b.dev, &sb), n + 1);
  EXPECT_NEAR(sb[n].pattern_len, 492.9f, 0.1f);
}

// A state blob with scaling on over an empty SC range (xmin == xmax, as two
// NaNs become after load's sanitising) must not divide by zero on the next
// plotted point: load turns scaling off, the way SC itself refuses that range.
TEST(PlotterHp7470a, LoadedDegenerateScalingPlotsFiniteCoordinates) {
  PlotterRig a;
  make_plotter_rig(a);
  feed_paced(a, "IN;SP1;SC1111,2222,3333,4444;");
  std::vector<uint8_t> blob(a.dev.state_size(a.dev.self));
  a.dev.save(a.dev.self, blob.data());
  const float sc[4] = {1111, 2222, 3333, 4444};
  const auto at = std::search(
      blob.begin(), blob.end(), reinterpret_cast<const uint8_t*>(sc),
      reinterpret_cast<const uint8_t*>(sc) + sizeof(sc));
  ASSERT_NE(at, blob.end()) << "SC range not found in the blob";
  const size_t off = static_cast<size_t>(at - blob.begin());

  // Read through memory, bit-wise: under -ffast-math a float argument is
  // assumed finite, and a test on its bits folds to "finite".
  auto finite = [](const float* v) {
    uint32_t bits = 0;
    std::memcpy(&bits, v, sizeof(bits));
    return (bits & 0x7F800000u) != 0x7F800000u;
  };
  const uint32_t nan_bits = 0x7FC00000u;
  for (const bool nan : {false, true}) {
    SCOPED_TRACE(nan ? "NaN range" : "equal range");
    std::vector<uint8_t> bad = blob;
    // Make xmax == xmin and ymax == ymin.
    for (const size_t k : {size_t{0}, size_t{2}}) {
      if (nan) {
        std::memcpy(&bad[off + (4 * k)], &nan_bits, 4);
        std::memcpy(&bad[off + (4 * k) + 4], &nan_bits, 4);
      } else {
        std::memcpy(&bad[off + (4 * k) + 4], &bad[off + (4 * k)], 4);
      }
    }
    PlotterRig b;
    make_plotter_rig(b);
    b.dev.load(b.dev.self, bad.data());
    feed_paced(b, "PA0,0;PD;PA100,100;PU;");
    const PlotSeg* segs = nullptr;
    const size_t n = plotter_hp7470a_segments(&b.dev, &segs);
    ASSERT_GT(n, 0u);
    for (size_t i = 0; i < n; ++i)
      for (const float* v :
           {&segs[i].x1, &segs[i].y1, &segs[i].x2, &segs[i].y2})
        EXPECT_TRUE(finite(v)) << "segment " << i << ": " << *v;
    PlotterRegs regs{};
    plotter_hp7470a_peek(&b.dev, &regs);
    EXPECT_TRUE(finite(&regs.pen_x) && finite(&regs.pen_y));
  }
}

// ── page management ──────────────────────────────────────────────────────

TEST(PlotterHp7470a, ClearPageTearsTheSheetOff) {
  PlotterRig rig;
  make_plotter_rig(rig);
  feed_paced(rig, "IN;SP1;PD;PA100,100;PU;");
  PlotterRegs regs{};
  plotter_hp7470a_peek(&rig.dev, &regs);
  const uint32_t rev_before = regs.page_rev;
  const PlotSeg* segs = nullptr;
  ASSERT_EQ(plotter_hp7470a_segments(&rig.dev, &segs), 1u);

  plotter_hp7470a_clear_page(&rig.dev);
  EXPECT_EQ(plotter_hp7470a_segments(&rig.dev, &segs), 0u);
  plotter_hp7470a_peek(&rig.dev, &regs);
  EXPECT_GT(regs.page_rev, rev_before);
}

TEST(PlotterHp7470a, UnpluggedIgnoresTheWire) {
  PlotterRig rig;
  make_plotter_rig(rig);
  plotter_hp7470a_set_plugged(&rig.dev, 0);
  feed_paced(rig, "IN;SP1;PD;PA100,100;PU;");
  const PlotSeg* segs = nullptr;
  EXPECT_EQ(plotter_hp7470a_segments(&rig.dev, &segs), 0u);
  EXPECT_TRUE(rig.board.bus.serial.rxd) << "wire rests at mark";
}
