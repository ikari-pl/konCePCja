#include "update_fetch.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <memory>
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

// The worker owns the request handle. The last callback owns this state,
// including WinHTTP's read buffer: cancellation can return to the UI while
// the OS is still completing an operation on it.
struct WinTransfer {
  std::mutex mutex;
  std::condition_variable cv;
  bool ready = false;
  bool stopped = false;
  DWORD error = ERROR_SUCCESS;
  DWORD bytes = 0;
  std::vector<char> chunk = std::vector<char>(16 * 1024);

  static void stop(void* ptr) {
    auto& t = *static_cast<WinTransfer*>(ptr);
    const std::scoped_lock lock(t.mutex);
    t.stopped = true;
    t.cv.notify_one();
  }

  static void CALLBACK completed(HINTERNET, DWORD_PTR context, DWORD event,
                                 void* info, DWORD length) {
    auto* const t = reinterpret_cast<WinTransfer*>(context);
    if (!t) return;
    if (event == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) {
      // WinHTTP guarantees no other callback is executing or will follow.
      delete t;
      return;
    }
    const std::scoped_lock lock(t->mutex);
    switch (event) {
      case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
        t->error = static_cast<WINHTTP_ASYNC_RESULT*>(info)->dwError;
        break;
      case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
        t->bytes = length;
        break;
      case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
      case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
        break;
      default:
        return;
    }
    t->ready = true;
    t->cv.notify_one();
  }
};

}  // namespace

bool update_fetch_available() { return true; }

// WinHTTP forbids closing a request from another thread during a blocking
// call. Start one asynchronous operation at a time, then wait on our own
// condition variable. Only this worker closes the request, after the API
// call has returned. All waits share one deadline, including proxy lookup.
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
  const DWORD proxy = host == L"127.0.0.1"
                          ? WINHTTP_ACCESS_TYPE_NO_PROXY
                          : WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY;
  const WinHttpHandle session(
      WinHttpOpen(agent.c_str(), proxy, WINHTTP_NO_PROXY_NAME,
                  WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC));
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
  const WinHttpHandle request(opened);
  if (!WinHttpSetTimeouts(opened, kTimeoutMs, kTimeoutMs, kTimeoutMs,
                          kTimeoutMs)) {
    return update_fetch_result(cancel, win_error("WinHttpSetTimeouts"), 0, {});
  }
  constexpr DWORD events = WINHTTP_CALLBACK_FLAG_HANDLES |
                           WINHTTP_CALLBACK_FLAG_SENDREQUEST_COMPLETE |
                           WINHTTP_CALLBACK_FLAG_HEADERS_AVAILABLE |
                           WINHTTP_CALLBACK_FLAG_READ_COMPLETE |
                           WINHTTP_CALLBACK_FLAG_REQUEST_ERROR;
  if (WinHttpSetStatusCallback(opened, WinTransfer::completed, events, 0) ==
      WINHTTP_INVALID_STATUS_CALLBACK) {
    return update_fetch_result(cancel, win_error("WinHttpSetStatusCallback"), 0,
                               {});
  }
  auto state = std::make_unique<WinTransfer>();
  DWORD_PTR context = reinterpret_cast<DWORD_PTR>(state.get());
  if (!WinHttpSetOption(opened, WINHTTP_OPTION_CONTEXT_VALUE, &context,
                        sizeof(context))) {
    return update_fetch_result(cancel, win_error("WinHttpSetOption"), 0, {});
  }
  // Release the slot before closing the request. The slot wakes the
  // worker but never closes a handle or frees the callback state.
  auto* const t = state.release();
  FetchAbortSlot slot(cancel, t, WinTransfer::stop);
  std::string error;
  const auto wait = [&](BOOL started, const char* operation) {
    if (!started) {
      error = win_error(operation);
      return false;
    }
    std::unique_lock lock(t->mutex);
    if (std::chrono::steady_clock::now() >= deadline ||
        !t->cv.wait_until(lock, deadline,
                          [t] { return t->ready || t->stopped; })) {
      error = "timed out";
      return false;
    }
    if (t->stopped) return false;
    if (t->error != ERROR_SUCCESS) {
      error = std::string(operation) + " failed (error " +
              std::to_string(t->error) + ")";
      return false;
    }
    t->ready = false;
    return true;
  };

  if (cancel.load() ||
      !wait(WinHttpSendRequest(opened, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                               WINHTTP_NO_REQUEST_DATA, 0, 0, context),
            "WinHttpSendRequest") ||
      cancel.load() ||
      !wait(WinHttpReceiveResponse(opened, nullptr),
            "WinHttpReceiveResponse")) {
    return update_fetch_result(cancel, error, 0, {});
  }
  DWORD status = 0;
  DWORD status_size = sizeof(status);
  if (!WinHttpQueryHeaders(
          opened, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
          WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
          WINHTTP_NO_HEADER_INDEX)) {
    return update_fetch_result(cancel, win_error("WinHttpQueryHeaders"), 0, {});
  }

  std::string body;
  while (!cancel.load()) {
    if (!wait(WinHttpReadData(opened, t->chunk.data(),
                              static_cast<DWORD>(t->chunk.size()), nullptr),
              "WinHttpReadData"))
      break;
    if (t->bytes == 0 || !update_fetch_append(body, t->chunk.data(), t->bytes))
      break;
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
