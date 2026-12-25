#pragma once

// Tells a web browser from a text client on the loopback ports that take
// plain lines (the text IPC, the telnet console).
//
// A page on any site can make the browser send a request to 127.0.0.1 without
// asking first, and these ports read whatever arrives as commands or key
// presses. An HTTP request always opens with its request line, so a
// connection that sends one is closed before anything from it is used.

#include <algorithm>
#include <array>
#include <cctype>
#include <string_view>

namespace http_guard {

// `line` (without its newline) is an HTTP request line, or the beginning of a
// long one. The target must look like one too: DELETE is also a BASIC keyword.
inline bool is_request_line(std::string_view line) {
  constexpr std::array<std::string_view, 7> kMethods = {
      "GET", "HEAD", "POST", "PUT", "DELETE", "OPTIONS", "PATCH"};
  auto const method_end = line.find(' ');
  if (method_end == std::string_view::npos) return false;
  std::string_view const rest = line.substr(method_end + 1);
  if (!rest.empty() && rest.front() == '/' &&
      std::find(kMethods.begin(), kMethods.end(), line.substr(0, method_end)) !=
          kMethods.end()) {
    return true;
  }
  // Any other method: a page may name its own.
  auto const target_end = rest.find(' ');
  return target_end != std::string_view::npos &&
         rest.substr(target_end + 1, 5) == "HTTP/";
}

// `line` is a header that every browser request carries, or one that says
// which site sent it.
inline bool is_browser_header(std::string_view line) {
  auto const starts_with = [line](std::string_view name) {
    return line.size() >= name.size() &&
           std::equal(
               name.begin(), name.end(), line.begin(), [](char want, char got) {
                 return want == std::tolower(static_cast<unsigned char>(got));
               });
  };
  return starts_with("host:") || starts_with("origin:");
}

// A line no text IPC client sends. A NUL byte marks a binary protocol (a TLS
// or STUN handshake), which can carry bytes a page chose as well.
inline bool is_foreign_to_ipc(std::string_view line) {
  return is_request_line(line) || is_browser_header(line) ||
         line.find('\0') != std::string_view::npos;
}

}  // namespace http_guard
