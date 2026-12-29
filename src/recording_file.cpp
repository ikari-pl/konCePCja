/* recording_file.cpp — see recording_file.h. */
#include "recording_file.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>

#ifndef _WIN32
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "startup_manifest.h"  // startup_manifest_self_pid: the work name

namespace fs = std::filesystem;

namespace {

// A free name beside `target` that keeps its extension: a recording left there
// by a crash can still be found and opened. A long name is cut to make room.
fs::path work_name_for(const fs::path& target) {
  static std::atomic<unsigned> count{0};
  constexpr size_t kLongestName = 255;  // bytes, on every usual file system
  constexpr size_t kLongestExtension = 16;
  std::string stem = target.stem().string();
  std::string extension = target.extension().string();
  if (extension.size() > kLongestExtension) {  // a dot in a long title
    stem += extension;
    extension.clear();
  }
  std::error_code ec;
  for (;;) {
    std::string const tail = ".recording-" +
                             std::to_string(startup_manifest_self_pid()) + "-" +
                             std::to_string(count.fetch_add(1)) + extension;
    if (stem.size() + tail.size() > kLongestName) {
      size_t end = kLongestName - tail.size();
      // Not in the middle of a UTF-8 character: macOS refuses such a name.
      while (end > 0 && (static_cast<unsigned char>(stem[end]) & 0xC0) == 0x80)
        end--;
      stem.resize(end);
    }
    fs::path name = target;
    name.replace_filename(stem + tail);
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

// A second handle on an open file; nullptr where there is none to be had.
FILE* another_handle(FILE* f) {
#ifdef _WIN32
  static_cast<void>(f);
  return nullptr;
#else
  int const fd = dup(fileno(f));
  if (fd < 0) return nullptr;
  FILE* const second = fdopen(fd, "wb");
  if (second == nullptr) static_cast<void>(close(fd));
  return second;
#endif
}

// False when `path` no longer names the regular file `f` is open on. Both are
// asked now: on FAT a file's number changes when it gets its first byte.
bool still_names(const std::string& path, FILE* f) {
#ifdef _WIN32
  static_cast<void>(path);
  static_cast<void>(f);
  return true;
#else
  struct stat open_file{};
  if (f == nullptr || fstat(fileno(f), &open_file) != 0 ||
      !S_ISREG(open_file.st_mode)) {
    return true;  // nothing to compare
  }
  struct stat named{};
  return stat(path.c_str(), &named) == 0 && named.st_dev == open_file.st_dev &&
         named.st_ino == open_file.st_ino;
#endif
}

}  // namespace

FILE* RecordingFile::open(const std::string& path) {
  work_ = path;
  target_.clear();
  created_ = false;
  claimed_.reset();
  written_.reset();
  std::error_code ec;
  fs::file_status const there = fs::status(path, ec);
  if (fs::is_regular_file(there)) {
    // The move would replace a read-only file: ask the file, not its folder.
    claimed_.reset(fopen(path.c_str(), "r+b"));
    if (claimed_ == nullptr) return nullptr;
    if (!claim(claimed_.get())) {
      claimed_.reset();
      errno = EBUSY;
      return nullptr;
    }
#ifdef _WIN32
    claimed_.reset();
#endif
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
      int const why = errno;
      claimed_.reset();
      errno = why;
      return nullptr;
    }
    work_ = target_;
    target_.clear();
    f = fopen(work_.c_str(), "wb");
    if (f == nullptr) {
      int const why = errno;
      claimed_.reset();
      errno = why;
      return nullptr;
    }
  } else if (!target_.empty()) {
    // Before the first byte: who may not read the old one may not read this.
    fs::permissions(work_, there.permissions(), ec);  // best effort
  }
  static_cast<void>(claim(f));  // written in place, claimed_ has it already
  written_.reset(another_handle(f));
  return f;
}

std::string RecordingFile::commit() {
  auto const claimed = std::move(claimed_);  // locked until it is replaced
  auto const written = std::move(written_);
  bool const created = std::exchange(created_, false);
  std::error_code ec;
  if ((created && !fs::exists(work_, ec)) ||
      !still_names(work_, written.get())) {
    return "the file is gone: " + work_;
  }
  if (target_.empty()) return "";
  if (fs::exists(fs::symlink_status(target_, ec)) &&
      !still_names(target_, claimed.get())) {
    return "another file is at " + target_ + " now; the recording is in " +
           work_;
  }
  fs::rename(work_, target_, ec);
  if (!ec) return "";
  return "cannot replace " + target_ + ": " + ec.message() +
         "; the new file is " + work_;
}

bool RecordingFile::still_there() const {
  return still_names(work_, written_.get());
}

std::string RecordingFile::keep() {
  bool const gone = !still_there();
  claimed_.reset();
  written_.reset();
  created_ = false;
  if (gone) return "the file is gone: " + work_;
  if (target_.empty()) return "";
  return target_ + " is as it was; what was recorded is in " + work_;
}

void RecordingFile::discard() {
  claimed_.reset();
  auto const written = std::move(written_);
  if (!std::exchange(created_, false)) return;
  if (!still_names(work_, written.get())) return;
  std::error_code ec;
  fs::remove(work_, ec);
}
