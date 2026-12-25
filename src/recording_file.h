/* recording_file.h — the file a recorder writes, never at the cost of one that
 * was there before. The one-shot exports (PNG, SVG, trace) use it too.
 *
 * A path with nothing at it is created and written directly. An existing
 * regular file is left alone while the recording runs: the recording goes to a
 * new file beside it, and commit() moves that over the old one. Anything else
 * (a device, a pipe) is written directly and never removed or replaced.
 *
 * The caller owns the FILE* and closes it before commit() or discard().
 */
#pragma once

#include <cstdio>
#include <filesystem>
#include <string>

class RecordingFile {
 public:
  // Opens the file to write ("wb"). nullptr with errno set when it cannot; a
  // file already at `path` is then as it was.
  FILE* open(const std::string& path);

  // Where the bytes are until commit().
  const std::string& work_path() const { return work_; }

  // Puts the closed recording at `path`. Empty string on success, else why it
  // is not there; a recording that could not be moved is kept, and the message
  // names it.
  std::string commit();

  // Removes the file open() created, and nothing else.
  void discard();

 private:
  std::string work_;
  std::string target_;    // the file work_ replaces; empty: none
  bool created_ = false;  // work_ did not exist before open()
  std::filesystem::perms permissions_ = std::filesystem::perms::unknown;
};
