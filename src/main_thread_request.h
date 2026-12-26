#pragma once
// A piece of work only the main thread may run (a machine rebuild, a
// configuration save), asked for by a socket thread that waits for the answer.
// The main loop calls drain() once per frame; request_and_wait() blocks the
// asking thread until a drain has run the work for it, or gives up.
//
// Requests are numbered. One run answers every request made before it
// started; a request made while a run is in flight waits for the next one, so
// a late result never answers a newer request. A request no drain claimed
// within `claim_timeout` is withdrawn (unless a newer one stands on it) and
// reported NotDrained; one claimed but still running after a further
// `finish_timeout` is reported StillRunning.
//
// A main thread that is about to stop draining calls shut_down(): requests no
// drain has claimed are answered ShutDown at once, and so is every later one.

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <utility>

enum class MainThreadWait : uint8_t {
  Done,          // the work ran; its result is in `out`
  NotDrained,    // no drain claimed the request in time (withdrawn)
  StillRunning,  // a drain claimed it but had not finished in time
  ShutDown,      // no drain will come any more (withdrawn)
};

template <class Result>
class MainThreadRequest {
 public:
  explicit MainThreadRequest(
      std::chrono::milliseconds claim_timeout = std::chrono::seconds(10),
      std::chrono::milliseconds finish_timeout = std::chrono::seconds(30))
      : claim_timeout_(claim_timeout), finish_timeout_(finish_timeout) {}

  // Socket side: ask for one run and wait for it. On Done, `out` holds the
  // result of the run that covered this request.
  MainThreadWait request_and_wait(Result& out) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (shut_) return MainThreadWait::ShutDown;
    uint64_t const seq = ++requested_;
    ++unclaimed_;
    auto const finished = [this, seq] { return done_ >= seq; };
    cv_.wait_for(lock, claim_timeout_,
                 [&] { return finished() || (shut_ && claimed_ < seq); });
    if (!finished()) {
      if (claimed_ < seq) {
        // Never claimed: with nobody else waiting for a run, none is pending.
        if (--unclaimed_ == 0) requested_ = claimed_;
        return shut_ ? MainThreadWait::ShutDown : MainThreadWait::NotDrained;
      }
      if (!cv_.wait_for(lock, finish_timeout_, finished))
        return MainThreadWait::StillRunning;
    }
    out = result_;
    return MainThreadWait::Done;
  }

  // Main-thread side: when a request is pending, run `work` (unlocked) and
  // answer every request made before it started. Returns whether it ran.
  template <class Work>
  bool drain(Work&& work) {
    uint64_t target = 0;
    {
      std::scoped_lock const lock(mutex_);
      if (shut_ || claimed_ == requested_) return false;
      target = requested_;
      claimed_ = target;
      unclaimed_ = 0;
    }
    Result result = std::forward<Work>(work)();
    {
      std::scoped_lock const lock(mutex_);
      done_ = target;
      result_ = result;
    }
    cv_.notify_all();
    return true;
  }

  // Requests waiting for a drain to start on them.
  uint64_t waiting() const {
    std::scoped_lock const lock(mutex_);
    return unclaimed_;
  }

  void shut_down() {
    {
      std::scoped_lock const lock(mutex_);
      shut_ = true;
    }
    cv_.notify_all();
  }
  // The main thread drains again (a server started a second time, in tests).
  void reopen() {
    std::scoped_lock const lock(mutex_);
    shut_ = false;
  }

 private:
  std::chrono::milliseconds const claim_timeout_;
  std::chrono::milliseconds const finish_timeout_;
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  uint64_t requested_{0};  // the last request number handed out
  uint64_t claimed_{0};    // the last request a drain started on
  uint64_t unclaimed_{0};  // waiters no drain has started on
  uint64_t done_{0};       // the last request a finished run covered
  Result result_{};        // that run's result
  bool shut_{false};
};
