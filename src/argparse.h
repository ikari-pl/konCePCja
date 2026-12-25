#pragma once

// konCePCja — command-line parsing for the emulator binary.

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

class CapriceArgs {
 public:
  CapriceArgs() = default;
  std::string autocmd;
  std::string cfgFilePath;
  std::string binFile;
  size_t binOffset = 0x6000;  // documented default for -i without -o
  std::map<std::string, std::map<std::string, std::string>> cfgOverrides;
  std::string symFilePath;
  bool headless = false;
  std::string exitAfter;  // e.g. "100f", "5s", "3000ms"
  bool exitOnBreak = false;
  bool debug = false;
  bool fps = false;  // --fps: log once-per-second FPS to stdout
  // --connect <port>: build no machine and show the core on this KCPC port
  // (beads-3sp.3). 0 = run a machine of our own.
  int connectPort = 0;
};

// A build without the modern UI (make KONCPC_MODERN_UI=0, cmake
// -DKONCPC_BUILD_MODERN_UI=OFF) has no window to open, so it IS
// `koncepcja -H`: it runs the headless loop with or without the flag
// (beads-6oa, beads-cv2 decision D3).
#ifdef KONCPC_MODERN_UI
inline constexpr bool kBuiltWithModernUi = true;
#else
inline constexpr bool kBuiltWithModernUi = false;
#endif

// What -H asked for, combined with what the build can do.
inline bool koncpc_runs_headless(const CapriceArgs& args) {
  return args.headless || !kBuiltWithModernUi;
}

// Expands KONCPC_*/CPC_* keywords in an autocmd string into the internal
// keystroke escape sequences understood by the autotype queue.
std::string replaceKoncpcKeys(std::string command);

// Whether an autocmd (as replaceKoncpcKeys() expanded it) ends the run with
// KONCPC_EXIT.
bool koncpc_autocmd_exits(const std::string& autocmd);

// One command-line option: the short flag, the long name, and whether it
// takes a value.
struct CliOption {
  char short_name;
  std::string_view long_name;
  bool takes_value;
};

// Every option parseArguments() accepts. Exposed so the docs that copy the
// option list (AGENTS.md) can be checked against it (beads-5bcr).
const std::vector<CliOption>& cli_options();
// The option a long name means: an exact name, or a prefix of exactly one
// (getopt_long's rule); nullptr when it is unknown or ambiguous. `--c` is
// ambiguous since --connect joined --cfg_file.
const CliOption* cli_find_long(std::string_view name);

// Parses argv into `args`; every non-option argument lands in `slot_list`.
// Exits the process for --help/--version/--list-plugins and on bad usage.
void parseArguments(int argc, char** argv, std::vector<std::string>& slot_list,
                    CapriceArgs& args);

// `path` made absolute against `base` (the directory the process was launched
// in): an empty path and an absolute one are returned as given, and a path in
// double quotes (which fillSlots() strips) keeps them around the result. The
// path is not normalised, so a "..", or a symlink in it, means what it meant.
std::string koncpc_launch_path(const std::string& path,
                               const std::filesystem::path& base);
// Makes every file the command line names (the slot files, -i and -s, and
// the value of each path key given with -O, config_key_is_path(), unless it
// starts with "~") absolute against `base` with koncpc_launch_path(). Called
// right after parseArguments(), before anything may change the working
// directory (getConfigurationFilename() moves it to the binary's directory for
// a config it finds next to the binary or in a macOS bundle).
void koncpc_absolutize_launch_paths(std::vector<std::string>& slot_list,
                                    CapriceArgs& args,
                                    const std::filesystem::path& base);

// A TCP port in decimal, 1..65535 and nothing else; false leaves `port`.
bool koncpc_parse_port(const std::string& text, int& port);

// An --exit-after length: "100f" or "100" (frames), "5s" or "3000ms" (host
// time). Digits and one of those units, nothing else; false leaves `limit`.
struct ExitAfter {
  bool frames = true;  // false: `count` is milliseconds
  uint32_t count = 0;
};
bool koncpc_parse_exit_after(const std::string& text, ExitAfter& limit);

// Why these arguments cannot start a --connect frontend, or "" when they can
// (or when --connect was not given). A frontend builds no machine, so every
// option that acts on one is refused rather than silently dropped, and so is
// a build without a window.
std::string koncpc_connect_conflict(const CapriceArgs& args,
                                    const std::vector<std::string>& slot_list);
