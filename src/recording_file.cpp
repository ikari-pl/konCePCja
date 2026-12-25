/* recording_file.cpp — see recording_file.h. */
#include "recording_file.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>

#ifndef _WIN32
#include <sys/file.h>
#endif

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

// Takes the advisory lock that says a recorder writes this file; closing it
// lets go. False when another recorder, here or in another process, has it.
// Windows needs none: it does not replace a file that is open.
bool claim(FILE* f) {
#ifdef _WIN32
  static_cast<void>(f);
  return true;
#else
  return flock(fileno(f), LOCK_EX | LOCK_NB) == 0 || errno != EWOULDBLOCK;
#endif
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
    bool const free = claim(old);
    static_cast<void>(fclose(old));  // nothing was written
    if (!free) {
      errno = EBUSY;
      return nullptr;
    }
    fs::path const real = fs::canonical(path, ec);  // a symlink stays one
    target_ = ec ? path : real.string();
    work_ = work_name_for(target_).string();
    created_ = true;
  } else {
    // A dangling symlink is somebody's too: only a bare name is ours.
    created_ = fs::symlink_status(path, ec).type() == fs::file_type::not_found;
  }
  FILE* f = fopen(work_.c_str(), "wb");
  if (f == nullptr) {
    created_ = false;
    // The folder takes no new file, but the old one can be written.
    if (target_.empty() ||
        (errno != EACCES && errno != EPERM && errno != EROFS)) {
      return nullptr;
    }
    work_ = target_;
    target_.clear();
    f = fopen(work_.c_str(), "wb");
    if (f == nullptr) return nullptr;
  } else if (!target_.empty()) {
    // Before the first byte: who may not read the old one may not read this.
    fs::permissions(work_, there.permissions(), ec);  // best effort
  }
  static_cast<void>(claim(f));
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
  fs::rename(work_, target_, ec);
  if (!ec) return "";
  return "cannot replace " + target_ + ": " + ec.message() +
         "; the recording is in " + work_;
}

std::string RecordingFile::keep() {
  created_ = false;
  if (target_.empty()) return "";
  return target_ + " is as it was; what was recorded is in " + work_;
}

void RecordingFile::discard() {
  if (!created_) return;
  created_ = false;
  std::error_code ec;
  fs::remove(work_, ec);
}
