#include "update_fetch.h"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <utility>
#include <vector>

#include "update_core.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#elif defined(HAS_LIBCURL)
#include <curl/curl.h>

#include "curl_ca_bundle.h"
#endif

namespace {

constexpr long kTimeoutMs = 15000;
constexpr const char* kUserAgent = "konCePCja-update-check";

// Every live FetchAbortSlot. Normally zero or one.
std::mutex& slots_mutex() {
  static std::mutex m;
  return m;
}
std::vector<FetchAbortSlot*>& slots() {
  static std::vector<FetchAbortSlot*> v;
  return v;
}

}  // namespace

FetchAbortSlot::FetchAbortSlot(const std::atomic<bool>& cancel, void* handle,
                               CloseFn close)
    : cancel_(cancel), handle_(handle), close_(close) {
  const std::scoped_lock lock(slots_mutex());
  slots().push_back(this);
}

FetchAbortSlot::~FetchAbortSlot() {
  const std::scoped_lock lock(slots_mutex());
  auto& v = slots();
  v.erase(std::remove(v.begin(), v.end(), this), v.end());
  if (!closed_) {
    close_(handle_);
    closed_ = true;
  }
}

void* FetchAbortSlot::begin_step() {
  const std::scoped_lock lock(slots_mutex());
  if (closed_ || cancel_.load()) return nullptr;
  return handle_;
}

void FetchAbortSlot::abort_all(const std::atomic<bool>& cancel) {
  const std::scoped_lock lock(slots_mutex());
  for (FetchAbortSlot* slot : slots()) {
    if (&slot->cancel_ != &cancel || slot->closed_) continue;
    slot->close_(slot->handle_);
    slot->closed_ = true;
  }
}

void update_fetch_abort(const std::atomic<bool>& cancel) {
  FetchAbortSlot::abort_all(cancel);
}

bool update_fetch_append(std::string& body, const char* data, std::size_t n) {
  const std::size_t limit = update::kMaxFeedBytes + 1;
  if (body.size() < limit) body.append(data, std::min(n, limit - body.size()));
  return body.size() <= update::kMaxFeedBytes;
}

FetchResult update_fetch_result(const std::atomic<bool>& cancel,
                                std::string transport_error, long http_status,
                                std::string body) {
  FetchResult r;
  r.http_status = http_status;
  if (cancel.load()) {
    r.error = "cancelled";
  } else if (body.size() > update::kMaxFeedBytes) {
    r.error = "response too large";
  } else if (!transport_error.empty()) {
    r.error = std::move(transport_error);
  } else if (http_status != 200) {
    r.error = "HTTP " + std::to_string(http_status);
  } else {
    r.ok = true;
    r.body = std::move(body);
  }
  return r;
}

#ifdef _WIN32

namespace {

std::wstring widen(const std::string& s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(),
                                    static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring w(static_cast<std::size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                      w.data(), n);
  return w;
}

// Closes a WinHTTP handle when it goes out of scope.
struct WinHttpHandle {
  HINTERNET h = nullptr;
  explicit WinHttpHandle(HINTERNET handle) : h(handle) {}
  ~WinHttpHandle() {
    if (h != nullptr) WinHttpCloseHandle(h);
  }
  WinHttpHandle(const WinHttpHandle&) = delete;
  WinHttpHandle& operator=(const WinHttpHandle&) = delete;
};

std::string win_error(const char* what) {
  return std::string(what) + " failed (error " +
         std::to_string(GetLastError()) + ")";
}

void close_winhttp(void* handle) {
  WinHttpCloseHandle(static_cast<HINTERNET>(handle));
}

// Milliseconds left before `deadline`, at least 1; 0 once it has passed.
DWORD ms_left(std::chrono::steady_clock::time_point deadline) {
  const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                        deadline - std::chrono::steady_clock::now())
                        .count();
  return left <= 0 ? 0 : static_cast<DWORD>(left);
}

}  // namespace

bool update_fetch_available() { return true; }

// Synchronous WinHTTP. The whole fetch, from name lookup to the last byte,
// has one 15 s budget: before each blocking step the request's timeouts are
// set to the time left. stop() cuts a blocked step short through
// update_fetch_abort(), which closes the request handle (WinHttpCloseHandle
// from another thread makes a blocked synchronous call on it fail at once).
// The slot hands the handle out per step and never after the close. The
// only gap is between begin_step() and the call entering WinHTTP; a call
// that lands on the just-closed handle fails with ERROR_INVALID_HANDLE, and
// nothing else in the process opens WinHTTP handles, so the value cannot
// have been reused by then.
FetchResult update_fetch_https(const std::string& url,
                               const std::atomic<bool>& cancel) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(kTimeoutMs);
  const std::wstring wurl = widen(url);
  URL_COMPONENTS uc = {};
  uc.dwStructSize = sizeof(uc);
  uc.dwHostNameLength = static_cast<DWORD>(-1);
  uc.dwUrlPathLength = static_cast<DWORD>(-1);
  uc.dwExtraInfoLength = static_cast<DWORD>(-1);
  if (wurl.empty() ||
      !WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &uc) ||
      uc.nScheme != INTERNET_SCHEME_HTTPS) {
    return update_fetch_result(cancel, "not an https URL", 0, {});
  }
  const std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
  // The query string follows the path in the same buffer.
  const std::wstring path(uc.lpszUrlPath,
                          uc.dwUrlPathLength + uc.dwExtraInfoLength);

  const std::wstring agent = widen(kUserAgent);
  const WinHttpHandle session(
      WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
  if (session.h == nullptr) {
    return update_fetch_result(cancel, win_error("WinHttpOpen"), 0, {});
  }
  // WinHttpConnect does no network I/O; the request carries the timeouts.
  const WinHttpHandle connection(
      WinHttpConnect(session.h, host.c_str(), uc.nPort, 0));
  if (connection.h == nullptr) {
    return update_fetch_result(cancel, win_error("WinHttpConnect"), 0, {});
  }
  HINTERNET opened = WinHttpOpenRequest(
      connection.h, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
      WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
  if (opened == nullptr) {
    return update_fetch_result(cancel, win_error("WinHttpOpenRequest"), 0, {});
  }
  // From here the slot owns the request handle (destroyed before
  // `connection` and `session`, as WinHTTP wants children closed first).
  FetchAbortSlot slot(cancel, opened, close_winhttp);

  std::string error;
  // The request handle for the next blocking step, its timeouts cut to the
  // time left; nullptr when cancelled, aborted or out of time.
  auto step = [&]() -> HINTERNET {
    const DWORD left = ms_left(deadline);
    if (left == 0) {
      error = "timed out";
      return nullptr;
    }
    auto* const h = static_cast<HINTERNET>(slot.begin_step());
    if (h == nullptr) return nullptr;
    const int t = static_cast<int>(left);
    WinHttpSetTimeouts(h, t, t, t, t);
    return h;
  };

  HINTERNET h = step();
  if (h == nullptr) return update_fetch_result(cancel, error, 0, {});
  if (!WinHttpSendRequest(h, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                          WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
    return update_fetch_result(cancel, win_error("WinHttpSendRequest"), 0, {});
  }
  h = step();
  if (h == nullptr) return update_fetch_result(cancel, error, 0, {});
  if (!WinHttpReceiveResponse(h, nullptr)) {
    return update_fetch_result(cancel, win_error("WinHttpReceiveResponse"), 0,
                               {});
  }
  h = step();
  if (h == nullptr) return update_fetch_result(cancel, error, 0, {});
  DWORD status = 0;
  DWORD status_size = sizeof(status);
  if (!WinHttpQueryHeaders(
          h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
          WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
          WINHTTP_NO_HEADER_INDEX)) {
    return update_fetch_result(cancel, win_error("WinHttpQueryHeaders"), 0, {});
  }

  std::string body;
  std::vector<char> chunk(16 * 1024);
  for (;;) {
    h = step();
    if (h == nullptr) break;
    DWORD got = 0;
    if (!WinHttpReadData(h, chunk.data(), static_cast<DWORD>(chunk.size()),
                         &got)) {
      error = win_error("WinHttpReadData");
      break;
    }
    if (got == 0) break;
    if (!update_fetch_append(body, chunk.data(), got)) break;
  }
  return update_fetch_result(cancel, std::move(error),
                             static_cast<long>(status), std::move(body));
}

#elif defined(HAS_LIBCURL)

namespace {

struct CurlTransfer {
  std::string body;
  const std::atomic<bool>* cancel = nullptr;
};

// The signature is libcurl's CURLOPT_WRITEFUNCTION type.
// NOLINTNEXTLINE(misc-const-correctness)
size_t on_write(char* data, size_t size, size_t count, void* user) {
  auto* t = static_cast<CurlTransfer*>(user);
  const size_t n = size * count;
  // Returning less than n aborts the transfer.
  return update_fetch_append(t->body, data, n) ? n : 0;
}

// The signature is libcurl's CURLOPT_XFERINFOFUNCTION type.
// NOLINTNEXTLINE(misc-const-correctness)
int on_progress(void* user, curl_off_t /*dltotal*/, curl_off_t /*dlnow*/,
                curl_off_t /*ultotal*/, curl_off_t /*ulnow*/) {
  const auto* t = static_cast<const CurlTransfer*>(user);
  return t->cancel->load() ? 1 : 0;  // non-zero aborts
}

}  // namespace

bool update_fetch_available() { return true; }

FetchResult update_fetch_https(const std::string& url,
                               const std::atomic<bool>& cancel) {
  CURL* curl = curl_easy_init();
  if (curl == nullptr) {
    return update_fetch_result(cancel, "curl_easy_init failed", 0, {});
  }
  CurlTransfer t;
  t.cancel = &cancel;
  curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
  curl_use_system_ca_bundle(curl);
#if LIBCURL_VERSION_NUM >= 0x075500
  curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
  curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
#else
  curl_easy_setopt(curl, CURLOPT_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS));
  curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS,
                   static_cast<long>(CURLPROTO_HTTPS));
#endif
  curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
  curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, kTimeoutMs);
  curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(curl, CURLOPT_USERAGENT, kUserAgent);
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, on_write);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &t);
  curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, on_progress);
  curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &t);
  curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);

  const CURLcode rc = curl_easy_perform(curl);
  long status = 0;
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
  curl_easy_cleanup(curl);
  std::string error;
  if (rc != CURLE_OK) error = curl_easy_strerror(rc);
  return update_fetch_result(cancel, std::move(error), status,
                             std::move(t.body));
}

#else

bool update_fetch_available() { return false; }

FetchResult update_fetch_https(const std::string& /*url*/,
                               const std::atomic<bool>& cancel) {
  return update_fetch_result(cancel, "not available in this build", 0, {});
}

#endif
