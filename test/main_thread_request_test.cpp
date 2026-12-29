// MainThreadRequest: the rendezvous `config apply` and `config save` use to
// run work on the main thread and wait for it.

#include "main_thread_request.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <thread>

namespace {

using std::chrono::milliseconds;

// Drains on a thread of its own until stopped, like the main loop's frames.
class Drainer {
 public:
  Drainer(MainThreadRequest<int>& request, std::atomic<int>& runs, int result)
      : thread_([&request, &runs, result, this] {
          while (!stop_.load()) {
            request.drain([&runs, result] {
              ++runs;
              return result;
            });
            std::this_thread::sleep_for(milliseconds(1));
          }
        }) {}
  ~Drainer() {
    stop_.store(true);
    thread_.join();
  }
  Drainer(const Drainer&) = delete;
  Drainer& operator=(const Drainer&) = delete;

 private:
  std::atomic<bool> stop_{false};
  std::thread thread_;
};

TEST(MainThreadRequest, DrainWithoutRequestRunsNothing) {
  MainThreadRequest<int> request;
  int runs = 0;
  EXPECT_FALSE(request.drain([&runs] { return ++runs; }));
  EXPECT_EQ(runs, 0);
}

TEST(MainThreadRequest, DrainAnswersTheRequestWithItsResult) {
  MainThreadRequest<int> request;
  std::atomic<int> runs{0};
  Drainer const drainer(request, runs, 42);
  int out = 0;
  EXPECT_EQ(request.request_and_wait(out), MainThreadWait::Done);
  EXPECT_EQ(out, 42);
  EXPECT_EQ(runs.load(), 1);
}

TEST(MainThreadRequest, UnclaimedRequestIsWithdrawn) {
  MainThreadRequest<int> request(milliseconds(20), milliseconds(20));
  int out = 7;
  EXPECT_EQ(request.request_and_wait(out), MainThreadWait::NotDrained);
  EXPECT_EQ(out, 7);
  // The withdrawn request leaves nothing for a later drain to run.
  int runs = 0;
  EXPECT_FALSE(request.drain([&runs] { return ++runs; }));
  EXPECT_EQ(runs, 0);
}

TEST(MainThreadRequest, ClaimedButSlowRunIsStillRunningThenAnswersNext) {
  MainThreadRequest<int> request(milliseconds(50), milliseconds(20));
  std::atomic<bool> release{false};
  std::thread slow([&] {
    // Wait for the request, then claim it and run long.
    while (!request.drain([&release] {
      while (!release.load()) std::this_thread::sleep_for(milliseconds(1));
      return 1;
    })) {
      std::this_thread::sleep_for(milliseconds(1));
    }
  });
  // A busy computer may take longer than the 50 ms to start on it: ask again.
  auto const ask = [&request](int& out) {
    MainThreadWait seen = MainThreadWait::NotDrained;
    while (seen == MainThreadWait::NotDrained) {
      seen = request.request_and_wait(out);
    }
    return seen;
  };
  int out = 0;
  EXPECT_EQ(ask(out), MainThreadWait::StillRunning);
  release.store(true);
  slow.join();
  // A newer request is not answered by the late result: it needs a run of
  // its own.
  std::atomic<int> runs{0};
  Drainer const drainer(request, runs, 2);
  EXPECT_EQ(ask(out), MainThreadWait::Done);
  EXPECT_EQ(out, 2);
  EXPECT_EQ(runs.load(), 1);
}

TEST(MainThreadRequest, RequestsThatAllTimedOutLeaveNoRunBehind) {
  MainThreadRequest<int> request(milliseconds(300), milliseconds(20));
  MainThreadWait first = MainThreadWait::Done;
  std::thread a([&] {
    int out = 0;
    first = request.request_and_wait(out);
  });
  std::this_thread::sleep_for(milliseconds(100));
  int out = 0;
  EXPECT_EQ(request.request_and_wait(out), MainThreadWait::NotDrained);
  a.join();
  EXPECT_EQ(first, MainThreadWait::NotDrained);
  EXPECT_FALSE(request.drain([] { return 1; }))
      << "a run for requests that were all answered as not done";
}

TEST(MainThreadRequest, OneRunAnswersEveryWaitingRequest) {
  MainThreadRequest<int> request;
  int out_a = 0;
  int out_b = 0;
  std::thread a([&] { request.request_and_wait(out_a); });
  std::thread b([&] { request.request_and_wait(out_b); });
  // Let both requests land before the single drain.
  while (request.waiting() < 2) std::this_thread::sleep_for(milliseconds(1));
  int runs = 0;
  EXPECT_TRUE(request.drain([&runs] {
    ++runs;
    return 5;
  }));
  a.join();
  b.join();
  EXPECT_EQ(runs, 1);
  EXPECT_EQ(out_a, 5);
  EXPECT_EQ(out_b, 5);
}

TEST(MainThreadRequest, ShutDownEndsAWaitAtOnceAndReopenAllowsTheNext) {
  MainThreadRequest<int> request;  // the 10 s claim timeout
  int out = 0;
  MainThreadWait seen = MainThreadWait::Done;
  std::thread waiting([&] { seen = request.request_and_wait(out); });
  std::this_thread::sleep_for(milliseconds(100));
  auto const begin = std::chrono::steady_clock::now();
  request.shut_down();
  waiting.join();
  EXPECT_LT(std::chrono::steady_clock::now() - begin, std::chrono::seconds(2));
  EXPECT_EQ(seen, MainThreadWait::ShutDown);
  EXPECT_EQ(request.request_and_wait(out), MainThreadWait::ShutDown);
  EXPECT_FALSE(request.drain([] { return 1; })) << "nothing was left to run";
  request.reopen();
  std::atomic<int> runs{0};
  Drainer const drainer(request, runs, 3);
  EXPECT_EQ(request.request_and_wait(out), MainThreadWait::Done);
  EXPECT_EQ(out, 3);
}

}  // namespace
