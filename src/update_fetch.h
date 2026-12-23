// One HTTPS GET of the update feed, and the rules every fetcher shares.
//
// update_fetch_https() is WinHTTP on Windows and libcurl where the build has
// it (HAS_LIBCURL); anywhere else it fails at once and
// update_fetch_available() is false. The size cap, cancel and status rules
// live in update_fetch_append() and update_fetch_result(), which every build
// compiles and the unit tests cover, so the platform code only moves bytes.

#pragma once

#include <atomic>
#include <cstddef>
#include <functional>
#include <string>

struct FetchResult {
  bool ok = false;
  long http_status = 0;
  std::string body;
  std::string error;  // empty when ok
};

// What the checker calls to fetch the feed. `cancel` turns true when the
// checker stops; a fetch should give up soon after.
using FetchFn = std::function<FetchResult(const std::string& url,
                                          const std::atomic<bool>& cancel)>;

// GET `url` (https only, redirects followed), 15 s timeout, reading at most
// update::kMaxFeedBytes + 1 bytes of body. Checks `cancel` while it waits.
FetchResult update_fetch_https(const std::string& url,
                               const std::atomic<bool>& cancel);

// Whether this build has a fetcher at all.
bool update_fetch_available();

// Appends `n` bytes to `body` but keeps at most kMaxFeedBytes + 1 of them.
// False once `body` holds more than kMaxFeedBytes: stop reading.
bool update_fetch_append(std::string& body, const char* data, std::size_t n);

// The result of a finished transfer. Not ok, in this order, when: `cancel`
// is set ("cancelled"), the body went over the cap ("response too large"),
// the transport failed (`transport_error`), or the status is not 200
// ("HTTP <n>"). The body is kept only when ok.
FetchResult update_fetch_result(const std::atomic<bool>& cancel,
                                std::string transport_error, long http_status,
                                std::string body);
