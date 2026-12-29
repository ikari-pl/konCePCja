/* utf8: text from outside that may not be UTF-8. Paths are UTF-8 inside the
 * program; on Windows std::filesystem throws on a name that is not, and macOS
 * refuses to create such a file. */

#pragma once

#include <string>
#include <string_view>

// Whether `text` is well-formed UTF-8: no stray or missing continuation
// bytes, no overlong forms, no surrogates, nothing past U+10FFFF.
bool utf8_is_valid(std::string_view text);

// UTF-8 for `text` in code page 437, the one the ZIP format names for entry
// names without its UTF-8 flag. Every byte has a character of its own there,
// so two names never become one.
std::string utf8_from_cp437(std::string_view text);

#ifdef _WIN32
// UTF-8 for `text` in the ANSI code page the system is set to, which is not
// the process code page: the application manifest makes that one UTF-8.
std::string utf8_from_system_ansi(std::string_view text);
#endif
