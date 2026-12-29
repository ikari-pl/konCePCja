#pragma once

// What a terminal sends, as the text AutoTypeQueue types on the CPC. A header
// of its own so that every key can be tested without a connection.

#include <cstdint>
#include <string>
#include <string_view>

namespace telnet_keys {

// A Telnet client sends option numbers and subnegotiation data even when
// nobody types. In particular SUPPRESS-GO-AHEAD is 3 (Ctrl+C to the CPC),
// and a window 80 columns wide contains 'P'. Strip protocol bytes before
// the frame queue. State belongs to a connection, not a TCP read or frame.
class InputFilter {
 public:
  std::string filter(std::string_view bytes) {
    std::string keys;
    for (const char c : bytes) {
      const auto b = static_cast<std::uint8_t>(c);
      switch (state_) {
        case State::Text:
          if (b == kIac) {
            state_ = State::Command;
          } else {
            keys += c;
          }
          break;
        case State::Command:
          if (b >= kWill && b <= kDont) {
            state_ = State::Option;
          } else if (b == kSb) {
            state_ = State::Sub;
          } else {
            // Single-byte commands and a quoted 0xff are not ASCII input.
            state_ = State::Text;
          }
          break;
        case State::Option:
          state_ = State::Text;
          break;
        case State::Sub:
          if (b == kIac) state_ = State::SubCommand;
          break;
        case State::SubCommand:
          // An escaped IAC inside SB is data, not the end of the block.
          state_ = b == kSe ? State::Text : State::Sub;
          break;
      }
    }
    return keys;
  }

 private:
  static constexpr std::uint8_t kIac = 255, kDont = 254, kWill = 251, kSb = 250,
                                kSe = 240;
  enum class State : std::uint8_t { Text, Command, Option, Sub, SubCommand };
  State state_ = State::Text;
};

// ANSI cursor keys, ESC, DEL, TAB and Return become autotype's ~KEY~ names
// (Return its newline), printable ASCII passes through, anything else is
// dropped.
inline std::string to_autotype(std::string_view buf) {
  std::string out;
  for (size_t i = 0; i < buf.size(); i++) {
    uint8_t const ch = static_cast<uint8_t>(buf[i]);

    // ANSI escape: \x1b[ followed by a letter
    if (ch == 0x1b && i + 2 < buf.size() && buf[i + 1] == '[') {
      char const code = buf[i + 2];
      i += 2;
      switch (code) {
        case 'A':
          out += "~UP~";
          continue;
        case 'B':
          out += "~DOWN~";
          continue;
        case 'C':
          out += "~RIGHT~";
          continue;
        case 'D':
          out += "~LEFT~";
          continue;
        default:
          break;  // unknown — fall through
      }
    }

    // Bare ESC (no [ follows, or end of buffer)
    if (ch == 0x1b) {
      out += "~ESC~";
      continue;
    }

    // DEL / Backspace
    if (ch == 0x7f || ch == 0x08) {
      out += "~DEL~";
      continue;
    }

    // Tab
    if (ch == 0x09) {
      out += "~TAB~";
      continue;
    }

    // Ctrl+C → ESC (common telnet interrupt)
    if (ch == 0x03) {
      out += "~ESC~";
      continue;
    }

    // CR or LF → newline (autotype maps \n to RETURN)
    if (ch == 0x0d) {
      out += '\n';
      // Skip a following LF (CR+LF pair)
      if (i + 1 < buf.size() && buf[i + 1] == 0x0a) i++;
      continue;
    }
    if (ch == 0x0a) {
      out += '\n';
      continue;
    }

    // Printable ASCII — pass through directly
    if (ch >= 0x20 && ch < 0x7f) {
      out += static_cast<char>(ch);
      continue;
    }

    // Everything else: skip
  }
  return out;
}

}  // namespace telnet_keys
