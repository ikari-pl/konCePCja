#include "recording_replies.h"

#include <gtest/gtest.h>

// The `record wav|ym|avi stop|status` replies docs/ipc-protocol.md documents
// (beads-vtww).

TEST(RecordingReplies, StopWhenNothingRecords) {
  RecordingStopResult r;
  EXPECT_EQ(record_stop_reply(r), "ERR not-recording\n");
}

TEST(RecordingReplies, StopOfACompleteFile) {
  RecordingStopResult r;
  r.was_recording = true;
  r.path = "/tmp/a.avi";
  r.count = 50;
  EXPECT_EQ(record_stop_reply(r), "OK /tmp/a.avi 50\n");
}

// The size-limit note goes after the existing fields, which keep their order.
TEST(RecordingReplies, StopAtTheSizeLimitIsASuccessWithANote) {
  RecordingStopResult r;
  r.was_recording = true;
  r.path = "/tmp/a.wav";
  r.count = 4294967252ULL;
  r.truncated = true;
  EXPECT_EQ(record_stop_reply(r),
            "OK /tmp/a.wav 4294967252 truncated=size-limit\n");
}

// A real write failure is ERR 500 with the reason and the path, even when the
// file also hit the limit.
TEST(RecordingReplies, StopAfterAWriteFailure) {
  RecordingStopResult r;
  r.was_recording = true;
  r.path = "/tmp/a.avi";
  r.count = 7;
  r.error = "cannot write: No space left on device";
  r.truncated = true;
  EXPECT_EQ(record_stop_reply(r),
            "ERR 500 write-failed: cannot write: No space left on device "
            "(/tmp/a.avi)\n");
}

TEST(RecordingReplies, StatusNote) {
  EXPECT_EQ(record_status_note(false, ""), "");
  EXPECT_EQ(record_status_note(true, ""), " truncated=size-limit");
  EXPECT_EQ(record_status_note(false, "cannot write: x"), " write-failed");
  EXPECT_EQ(record_status_note(true, "cannot write: x"),
            " truncated=size-limit");
}
