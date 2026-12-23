#include "update_fetch.h"

#include <algorithm>
#include <chrono>
#include <utility>

#include "update_core.h"

#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>

#include <vector>
#elif defined(HAS_LIBCURL)
#include <curl/curl.h>
#endif

namespace {

constexpr long kTimeoutMs = 15000;
constexpr const char* kUserAgent = "konCePCja-update-check";

}  // namespace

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

}  // namespace

bool update_fetch_available() { return true; }

FetchResult update_fetch_https(const std::string& url,
                               const std::atomic<bool>& cancel) {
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
  WinHttpSetTimeouts(session.h, kTimeoutMs, kTimeoutMs, kTimeoutMs, kTimeoutMs);
  const WinHttpHandle connection(
      WinHttpConnect(session.h, host.c_str(), uc.nPort, 0));
  if (connection.h == nullptr) {
    return update_fetch_result(cancel, win_error("WinHttpConnect"), 0, {});
  }
  const WinHttpHandle request(WinHttpOpenRequest(
      connection.h, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
      WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
  if (request.h == nullptr) {
    return update_fetch_result(cancel, win_error("WinHttpOpenRequest"), 0, {});
  }
  if (cancel.load()) return update_fetch_result(cancel, {}, 0, {});
  if (!WinHttpSendRequest(request.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                          WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
    return update_fetch_result(cancel, win_error("WinHttpSendRequest"), 0, {});
  }
  if (!WinHttpReceiveResponse(request.h, nullptr)) {
    return update_fetch_result(cancel, win_error("WinHttpReceiveResponse"), 0,
                               {});
  }
  DWORD status = 0;
  DWORD status_size = sizeof(status);
  if (!WinHttpQueryHeaders(
          request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
          WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
          WINHTTP_NO_HEADER_INDEX)) {
    return update_fetch_result(cancel, win_error("WinHttpQueryHeaders"), 0, {});
  }

  // WinHTTP's timeouts are per operation; this bounds the whole body.
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(kTimeoutMs);
  std::string body;
  std::vector<char> chunk(16 * 1024);
  std::string error;
  while (!cancel.load()) {
    if (std::chrono::steady_clock::now() > deadline) {
      error = "timed out";
      break;
    }
    DWORD got = 0;
    if (!WinHttpReadData(request.h, chunk.data(),
                         static_cast<DWORD>(chunk.size()), &got)) {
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
