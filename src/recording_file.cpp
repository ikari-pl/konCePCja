/* recording_file.cpp — see recording_file.h. */
#include "recording_file.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>

#include "startup_manifest.h"  // startup_manifest_self_pid: the work name

namespace fs = std::filesystem;

namespace {

// A free name beside `target` that keeps its extension: a recording left there
// by a crash can still be found and opened.
fs::path work_name_for(const fs::path& target) {
  static std::atomic<unsigned> count{0};
  std::error_code ec;
  for (;;) {
    fs::path name = target;
    name.replace_filename(target.stem().string() + ".recording-" +
                          std::to_string(startup_manifest_self_pid()) + "-" +
                          std::to_string(count.fetch_add(1)) +
                          target.extension().string());
    if (!fs::exists(fs::symlink_status(name, ec))) return name;
  }
}

}  // namespace

FILE* RecordingFile::open(const std::string& path) {
  work_ = path;
  target_.clear();
  created_ = false;
  std::error_code ec;
  fs::file_status const there = fs::status(path, ec);
  if (fs::is_regular_file(there)) {
    // The move would replace a read-only file: ask the file, not its folder.
    FILE* old = fopen(path.c_str(), "r+b");
    if (old == nullptr) return nullptr;
    static_cast<void>(fclose(old));                 // nothing was written
    fs::path const real = fs::canonical(path, ec);  // a symlink stays one
    target_ = ec ? path : real.string();
    permissions_ = there.permissions();
    work_ = work_name_for(target_).string();
    created_ = true;
  } else {
    // A dangling symlink is somebody's too: only a bare name is ours.
    created_ = fs::symlink_status(path, ec).type() == fs::file_type::not_found;
  }
  FILE* f = fopen(work_.c_str(), "wb");
  if (f == nullptr) created_ = false;
  return f;
}

std::string RecordingFile::commit() {
  std::error_code ec;
  if (created_ && !fs::exists(work_, ec)) {
    created_ = false;
    return "the file is gone: " + work_;
  }
  created_ = false;
  if (target_.empty()) return "";
  fs::permissions(work_, permissions_, ec);  // best effort
  fs::rename(work_, target_, ec);
  if (!ec) return "";
  return "cannot replace " + target_ + ": " + ec.message() +
         "; the recording is in " + work_;
}

void RecordingFile::discard() {
  if (!created_) return;
  created_ = false;
  std::error_code ec;
  fs::remove(work_, ec);
}
