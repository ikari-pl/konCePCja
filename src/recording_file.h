/* recording_file.h — the file a recorder writes, never at the cost of one that
 * was there before. The one-shot exports (PNG, SVG, trace) use it too.
 *
 * A path with nothing at it is created and written directly. An existing
 * regular file is left alone while the recording runs: the recording goes to a
 * new file beside it, and commit() moves that over the old one. Only in a
 * folder that takes no new file is the old one overwritten in place. Anything
 * else (a device, a pipe) is written directly and never removed or replaced.
 *
 * The caller owns the FILE* and closes it before commit(), keep() or discard().
 */
#pragma once

#include <cstdio>
#include <memory>
#include <string>

class RecordingFile {
 public:
  // Opens the file to write ("wb"). nullptr with errno set when it cannot; a
  // file already at `path` is then as it was. EBUSY: another recorder is
  // writing that file.
  FILE* open(const std::string& path);

  // Where the bytes are until commit().
  const std::string& work_path() const { return work_; }

  // Whether work_path() still names the file open() made. False once the file
  // was moved or removed, also when another one has the name now: who writes by
  // that name again must ask first. Always true on Windows, where an open file
  // keeps its name, and for a device or a pipe.
  bool still_there() const;

  // Puts the closed recording at `path`. Empty string on success, else why it
  // is not there; a recording that could not be moved is kept, and the message
  // names it. A file that took the name since open() is not replaced.
  std::string commit();

  // Ends a recording that failed part-way: what there is of it stays, but not
  // in place of a whole file. Says where it is when that is not `path`, or that
  // it is gone from there.
  std::string keep();

  // Removes the file open() created, and nothing else.
  void discard();

 private:
  struct Close {
    void operator()(FILE* f) const { static_cast<void>(fclose(f)); }
  };

  std::string work_;
  std::string target_;  // the file work_ replaces; empty: none
  // The old file, held open for its lock while the recording is in work_: the
  // next recorder looks at `path` and knows nothing of work_. Never held on
  // Windows, where an open file cannot be replaced.
  std::unique_ptr<FILE, Close> claimed_;
  // work_, held open until the recording ends: the name can be given to
  // another file meanwhile. Never held on Windows, which does not let it.
  std::unique_ptr<FILE, Close> written_;
  bool created_ = false;  // work_ did not exist before open()
};
