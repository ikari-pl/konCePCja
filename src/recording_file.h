/* recording_file.h — the file a recorder writes, never at the cost of one that
 * was there before.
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
#include <string>

class RecordingFile {
 public:
  // Opens the file to write ("wb"). nullptr with errno set when it cannot; a
  // file already at `path` is then as it was. EBUSY: another recorder is
  // writing that file.
  FILE* open(const std::string& path);

  // Where the bytes are until commit().
  const std::string& work_path() const { return work_; }

  // Puts the closed recording at `path`. Empty string on success, else why it
  // is not there; a recording that could not be moved is kept, and the message
  // names it.
  std::string commit();

  // Ends a recording that failed part-way: what there is of it stays, but not
  // in place of a whole file. Says where it is when that is not `path`.
  std::string keep();

  // Removes the file open() created, and nothing else.
  void discard();

 private:
  std::string work_;
  std::string target_;    // the file work_ replaces; empty: none
  bool created_ = false;  // work_ did not exist before open()
};
