#include "config_profile.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

#include "imgui_ui_testable.h"  // RAM_SIZES / SAMPLE_RATE_COUNT: the one list
#include "koncepcja.h"

namespace fs = std::filesystem;

extern t_CPC CPC;

ConfigProfileManager g_profile_manager;

static const std::vector<std::string> builtin_names = {"cpc464", "cpc664",
                                                       "cpc6128", "6128plus"};

void ConfigProfileManager::set_profile_dir(const std::string& dir) {
  profile_dir_ = dir;
}

std::string ConfigProfileManager::profile_dir() const {
  if (!profile_dir_.empty()) return profile_dir_;
  const char* home = getenv("HOME");
  if (!home) home = getenv("USERPROFILE");
  if (!home) return ".koncepcja/profiles";
  return (fs::path(home) / ".koncepcja" / "profiles").string();
}

std::string ConfigProfileManager::profile_path(const std::string& name) const {
  return (fs::path(profile_dir()) / (name + ".kpf")).string();
}

bool ConfigProfileManager::is_builtin(const std::string& name) const {
  return std::find(builtin_names.begin(), builtin_names.end(), name) !=
         builtin_names.end();
}

bool ConfigProfileManager::valid_name(const std::string& name) {
  if (name.empty() || name.size() > 64) return false;
  for (char const c : name) {
    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-')
      return false;
  }
  return true;
}

ConfigProfile ConfigProfileManager::builtin_profile(const std::string& name) {
  ConfigProfile p;
  if (name == "cpc464") {
    p.model = 0;
    p.ram_size = 64;
  } else if (name == "cpc664") {
    p.model = 1;
    p.ram_size = 64;
  } else if (name == "cpc6128") {
    p.model = 2;
    p.ram_size = 128;
  } else if (name == "6128plus") {
    // Model 3, not 4: the model range is 0..3 (464/664/6128/6128+), enforced
    // everywhere else by read_clamped("system", "model", 2, 0, 3). A 4 here
    // indexed past chROMFile[4] and made set_asic(CPC.model == 3) false, so the
    // "6128plus" profile silently produced a Plus-less machine.
    p.model = 3;
    p.ram_size = 128;
  }
  return p;
}

void ConfigProfileManager::sanitize(ConfigProfile& p) {
  auto clamp = [](unsigned int v, unsigned int lo, unsigned int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
  };

  // Bounds mirror the read_clamped() calls in loadConfiguration().
  p.model = clamp(p.model, 0, 3);  // 464 / 664 / 6128 / 6128+
  p.speed = clamp(p.speed, static_cast<unsigned int>(MIN_SPEED_SETTING),
                  static_cast<unsigned int>(MAX_SPEED_SETTING));
  p.scr_scanlines = clamp(p.scr_scanlines, 0, 100);
  p.snd_volume = clamp(p.snd_volume, 0, 100);
  p.snd_playback_rate =
      clamp(p.snd_playback_rate, 0, SAMPLE_RATE_COUNT - 1);  // index, not Hz

  // ram_size sizes a heap allocation (pbRAMbuffer) and drives the banking
  // manager, so it must be one of the sizes the machine actually supports.
  // Snap to the largest supported size at or below the request — never above,
  // so an edited file cannot inflate the allocation.
  if (!is_valid_ram_size(p.ram_size)) {
    unsigned int best = RAM_SIZES[0];
    for (const unsigned int s : RAM_SIZES)
      if (p.ram_size >= s) best = s;
    p.ram_size = best;
  }

  // Flags are stored as ints but consumed as bools.
  p.frameskip = clamp(p.frameskip, 0, 99);
  p.snd_enabled = p.snd_enabled != 0 ? 1 : 0;
  p.snd_bits = p.snd_bits != 0 ? 1 : 0;
  p.snd_stereo = p.snd_stereo != 0 ? 1 : 0;

  // These are cast straight to enum class values; a value outside the
  // enumeration would be UB-adjacent and would reach switch statements that do
  // not handle it. Fall back to the 0 member rather than clamping to Last,
  // which is a sentinel and not a real mode.
  if (p.joystick_emulation >=
      static_cast<unsigned int>(JoystickEmulation::Last))
    p.joystick_emulation = static_cast<unsigned int>(JoystickEmulation::None);
  if (p.keyboard_support_mode >=
      static_cast<unsigned int>(KeyboardSupportMode::Last))
    p.keyboard_support_mode =
        static_cast<unsigned int>(KeyboardSupportMode::Direct);
}

std::vector<std::string> ConfigProfileManager::list() const {
  std::vector<std::string> names = builtin_names;
  std::string const dir = profile_dir();
  std::error_code ec;
  if (fs::is_directory(dir, ec)) {
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
      if (entry.path().extension() == ".kpf") {
        std::string const n = entry.path().stem().string();
        if (std::find(names.begin(), names.end(), n) == names.end()) {
          names.push_back(n);
        }
      }
    }
  }
  std::sort(names.begin(), names.end());
  return names;
}

std::string ConfigProfileManager::current() const { return current_name_; }

namespace {
ConfigProfile current_settings() {
  ConfigProfile p;
  p.model = CPC.model;
  p.ram_size = CPC.ram_size;
  p.speed = CPC.speed;
  p.frameskip = CPC.frameskip;
  p.scr_scale = CPC.scr_scale;
  p.scr_scanlines = CPC.scr_oglscanlines;
  p.snd_enabled = CPC.snd_enabled;
  p.snd_playback_rate = CPC.snd_playback_rate;
  p.snd_bits = CPC.snd_bits;
  p.snd_stereo = CPC.snd_stereo;
  p.snd_volume = CPC.snd_volume;
  p.joystick_emulation = static_cast<unsigned int>(CPC.joystick_emulation);
  p.keyboard_support_mode =
      static_cast<unsigned int>(CPC.keyboard_support_mode);
  return p;
}
}  // namespace

std::string ConfigProfileManager::load(const std::string& name) {
  if (!valid_name(name)) return "invalid profile name";

  // A profile changes what it names: for the rest the settings stay.
  ConfigProfile p = current_settings();
  if (is_builtin(name)) {
    // Check if user has an override file
    std::string const path = profile_path(name);
    std::error_code ec;
    if (fs::exists(path, ec)) {
      auto err = read_profile(path, p);
      if (!err.empty()) return err;
    } else {
      const ConfigProfile machine = builtin_profile(name);
      p.model = machine.model;
      p.ram_size = machine.ram_size;
    }
  } else {
    std::string const path = profile_path(name);
    auto err = read_profile(path, p);
    if (!err.empty()) return err;
  }

  // Never let an unvalidated value reach the global CPC struct: a .kpf is
  // user-editable and these fields index arrays and size allocations.
  sanitize(p);

  // Apply to CPC struct. Caller responsibility at runtime: idle + rebuild
  // when model/ram_size change (IPC profile load / Options Apply). This keeps
  // startup-time loads from double-init'ing.
  CPC.model = p.model;
  CPC.ram_size = p.ram_size;
  CPC.speed = p.speed;
  CPC.frameskip = p.frameskip;
  CPC.scr_scale = p.scr_scale;
  CPC.scr_oglscanlines = p.scr_scanlines;
  CPC.snd_enabled = p.snd_enabled;
  // The profile's playback_rate/bits/stereo are kept in the file but not
  // applied: the board makes one audio format, and the SDL stream (opened
  // already) and the WAV/AVI headers must say that one (beads-lltf).
  cpc_force_board_audio_format(CPC);
  CPC.snd_volume = p.snd_volume;
  audio_apply_volume();  // gain lives on the SDL stream — push the new value
  CPC.joystick_emulation = static_cast<JoystickEmulation>(p.joystick_emulation);
  CPC.keyboard_support_mode =
      static_cast<KeyboardSupportMode>(p.keyboard_support_mode);

  current_name_ = name;
  return "";
}

std::string ConfigProfileManager::save(const std::string& name) {
  if (!valid_name(name)) return "invalid profile name";

  std::string const dir = profile_dir();
  std::error_code ec;
  fs::create_directories(dir, ec);
  if (ec) return "cannot create profile directory: " + ec.message();

  auto err = write_profile(profile_path(name), current_settings());
  if (!err.empty()) return err;

  current_name_ = name;
  return "";
}

std::string ConfigProfileManager::remove(const std::string& name) {
  if (!valid_name(name)) return "invalid profile name";

  // A file saved under a built-in's name hides the built-in: deleting it
  // brings the built-in back.
  std::string const path = profile_path(name);
  std::error_code ec;
  if (!fs::exists(path, ec))
    return is_builtin(name) ? "cannot delete built-in profile"
                            : "profile not found";
  if (!fs::remove(path, ec)) return "failed to delete: " + ec.message();

  if (current_name_ == name) current_name_.clear();
  return "";
}

// --- INI writer ---
std::string ConfigProfileManager::write_profile(const std::string& path,
                                                const ConfigProfile& p) {
  std::ofstream f(path);
  if (!f.is_open()) return "cannot open file for writing";

  f << "; konCePCja profile\n";
  f << "[general]\n";
  f << "model = " << p.model << "\n";
  f << "ram_size = " << p.ram_size << "\n";
  f << "speed = " << p.speed << "\n";
  f << "frameskip = " << p.frameskip << "\n";
  f << "[display]\n";
  f << "scale = " << p.scr_scale << "\n";
  f << "scanlines = " << p.scr_scanlines << "\n";
  f << "[sound]\n";
  f << "enabled = " << p.snd_enabled << "\n";
  f << "playback_rate = " << p.snd_playback_rate << "\n";
  f << "bits = " << p.snd_bits << "\n";
  f << "stereo = " << p.snd_stereo << "\n";
  f << "volume = " << p.snd_volume << "\n";
  f << "[input]\n";
  f << "joystick = " << p.joystick_emulation << "\n";
  f << "keyboard_mode = " << p.keyboard_support_mode << "\n";

  if (!f.good()) return "write error";
  return "";
}

// --- INI reader ---
namespace {
std::string trim(const std::string& s) {
  size_t const start = s.find_first_not_of(" \t\r\n");
  if (start == std::string::npos) return "";
  size_t const end = s.find_last_not_of(" \t\r\n");
  return s.substr(start, end - start + 1);
}
}  // namespace

std::string ConfigProfileManager::read_profile(const std::string& path,
                                               ConfigProfile& p) {
  std::ifstream f(path);
  if (!f.is_open()) return "cannot open profile file";

  std::string line;
  while (std::getline(f, line)) {
    line = trim(line);
    if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[')
      continue;

    auto eq = line.find('=');
    if (eq == std::string::npos) continue;

    std::string const key = trim(line.substr(0, eq));
    std::string val_str = line.substr(eq + 1);
    // Strip inline comments
    auto comment = val_str.find_first_of(";#");
    if (comment != std::string::npos) val_str = val_str.substr(0, comment);
    val_str = trim(val_str);

    if (val_str.empty()) continue;

    unsigned int val;
    try {
      val = static_cast<unsigned int>(std::stoul(val_str));
    } catch (const std::logic_error&) {
      continue;  // skip unparseable values
    }

    if (key == "model")
      p.model = val;
    else if (key == "ram_size")
      p.ram_size = val;
    else if (key == "speed")
      p.speed = val;
    else if (key == "frameskip")
      p.frameskip = val;
    else if (key == "scale")
      p.scr_scale = val;
    else if (key == "scanlines")
      p.scr_scanlines = val;
    else if (key == "enabled")
      p.snd_enabled = val;
    else if (key == "playback_rate")
      p.snd_playback_rate = val;
    else if (key == "bits")
      p.snd_bits = val;
    else if (key == "stereo")
      p.snd_stereo = val;
    else if (key == "volume")
      p.snd_volume = val;
    else if (key == "joystick")
      p.joystick_emulation = val;
    else if (key == "keyboard_mode")
      p.keyboard_support_mode = val;
  }
  return "";
}
