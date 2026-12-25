#include "m4_net_job.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

#ifdef _WIN32
/* clang-format off */
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
/* clang-format on */
#else
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif
#ifdef HAS_LIBCURL
#include <curl/curl.h>

#include "curl_ca_bundle.h"
#endif

#include "startup_manifest.h"

namespace m4net {

struct State {
  std::mutex mutex;  // `done` and `result`, and who removes `part`
  std::atomic<bool> cancelled{false};
  bool done = false;
  Result result;
  std::string part;  // where a file download goes until it is whole
  std::string path;  // and where then
};

namespace {

// A resolver that never answers keeps its worker: a program that asks again and
// again must not pile up threads without end.
constexpr int kMaxWorkers = 8;
std::atomic<int> g_workers{0};

void remove_quietly(const std::string& path) {
  std::error_code ec;
  if (!path.empty()) std::filesystem::remove(path, ec);
}

using Work = std::function<void(State&, Result&)>;

std::shared_ptr<State> start(std::shared_ptr<State> state, Work work) {
  if (g_workers.fetch_add(1) >= kMaxWorkers) {
    g_workers.fetch_sub(1);
    return nullptr;
  }
  try {
    std::thread([state, work = std::move(work)] {
      {
        Result result;
        work(*state, result);
        std::scoped_lock const lock(state->mutex);
        if (state->cancelled) {
          remove_quietly(state->part);
        } else {
          state->result = std::move(result);
          state->done = true;
        }
      }
      g_workers.fetch_sub(1);
    }).detach();
  } catch (const std::system_error&) {  // no thread to be had
    g_workers.fetch_sub(1);
    return nullptr;
  }
  return state;
}

#ifdef HAS_LIBCURL

struct Transfer {
  State* state;
  bool allow_loopback;
  bool refused = false;
  FILE* file = nullptr;
  std::vector<uint8_t>* memory = nullptr;
  size_t skip = 0;
  size_t size = 0;
};

size_t on_data(char* bytes, size_t unit, size_t count, void* user) {
  auto* t = static_cast<Transfer*>(user);
  size_t const total = unit * count;
  if (t->file != nullptr) return fwrite(bytes, 1, total, t->file);
  size_t const skipped = std::min(t->skip, total);
  t->skip -= skipped;
  size_t const take = std::min(total - skipped, t->size - t->memory->size());
  t->memory->insert(t->memory->end(), bytes + skipped, bytes + skipped + take);
  return skipped + take;  // less than was given: that ends the transfer
}

int on_progress(void* user, curl_off_t /*dltotal*/, curl_off_t /*dlnow*/,
                curl_off_t /*ultotal*/, curl_off_t /*ulnow*/) {
  return static_cast<Transfer*>(user)->state->cancelled ? 1 : 0;
}

bool is_this_computer(const struct sockaddr* addr) {
  if (addr->sa_family == AF_INET) {
    struct sockaddr_in in{};
    std::memcpy(&in, addr, sizeof(in));
    return m4net::is_this_computer(ntohl(in.sin_addr.s_addr));
  }
  if (addr->sa_family == AF_INET6) {
    struct sockaddr_in6 in{};
    std::memcpy(&in, addr, sizeof(in));
    const auto* b = reinterpret_cast<const uint8_t*>(&in.sin6_addr);
    bool const zeros = std::all_of(b, b + 10, [](uint8_t v) { return v == 0; });
    if (!zeros) return false;
    // ::, ::1 and IPv4 written as IPv6 (::a.b.c.d, ::ffff:a.b.c.d)
    if ((b[10] == 0 && b[11] == 0) || (b[10] == 0xFF && b[11] == 0xFF))
      return b[12] == 127 || b[12] == 0;
  }
  return false;
}

// Called with the address about to be connected to, so it holds for whatever
// name or redirect led there.
curl_socket_t on_open_socket(void* user, curlsocktype /*purpose*/,
                             struct curl_sockaddr* addr) {
  auto* t = static_cast<Transfer*>(user);
  if (!t->allow_loopback && is_this_computer(&addr->addr)) {
    t->refused = true;
    return CURL_SOCKET_BAD;
  }
  return socket(addr->family, addr->socktype, addr->protocol);
}

void transfer(const std::string& url, Transfer& t, Result& result) {
  CURL* curl = curl_easy_init();
  if (curl == nullptr) {
    result.error = "HTTP init failed";
    return;
  }
  curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
  curl_use_system_ca_bundle(curl);
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, on_data);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &t);
  curl_easy_setopt(curl, CURLOPT_OPENSOCKETFUNCTION, on_open_socket);
  curl_easy_setopt(curl, CURLOPT_OPENSOCKETDATA, &t);
  curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, on_progress);
  curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &t);
  curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
  curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);  // not the main thread
  curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
  curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
  curl_easy_setopt(curl, CURLOPT_USERAGENT, "M4Board/2.0");
  curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
  CURLcode const res = curl_easy_perform(curl);
  curl_easy_cleanup(curl);

  // Stopping the transfer when the buffer is full reads as a write error.
  bool const full = t.memory != nullptr && t.memory->size() == t.size;
  result.ok = res == CURLE_OK || (res == CURLE_WRITE_ERROR && full);
  if (!result.ok) {
    result.error = t.refused ? "Address is this computer (m4_allow_loopback)"
                             : curl_easy_strerror(res);
  }
}

#endif  // HAS_LIBCURL

}  // namespace

bool is_this_computer(uint32_t ip) {
  uint32_t const top = ip >> 24;
  return top == 127 || top == 0;
}

#ifdef HAS_LIBCURL

bool Job::download_to_file(const std::string& url, const std::string& path,
                           bool allow_loopback) {
  cancel();
  static std::atomic<unsigned> serial{0};
  auto state = std::make_shared<State>();
  std::filesystem::path const dest(path);
  // Beside the destination, so that it can be renamed onto it; the dot keeps it
  // out of the CPC's listings, and the process id apart from another emulator's
  // on the same folder.
  state->part =
      (dest.parent_path() /
       (".m4-download-" + std::to_string(startup_manifest_self_pid()) + "-" +
        std::to_string(serial++) + ".part"))
          .string();
  state->path = path;
  state_ = start(state, [url, allow_loopback](State& s, Result& result) {
    Transfer t{&s, allow_loopback};
    t.file = fopen(s.part.c_str(), "wb");
    if (t.file == nullptr) {
      result.error = "Cannot create file";
      return;
    }
    transfer(url, t, result);
    if (fclose(t.file) != 0 && result.ok) {
      result.ok = false;
      result.error = "Cannot write file";
    }
  });
  return active();
}

bool Job::download_to_memory(const std::string& url, size_t skip, size_t size,
                             bool allow_loopback) {
  cancel();
  state_ = start(std::make_shared<State>(),
                 [url, skip, size, allow_loopback](State& s, Result& result) {
                   Transfer t{&s, allow_loopback};
                   t.memory = &result.data;
                   t.skip = skip;
                   t.size = size;
                   transfer(url, t, result);
                 });
  return active();
}

#else

bool Job::download_to_file(const std::string& /*url*/,
                           const std::string& /*path*/,
                           bool /*allow_loopback*/) {
  return false;
}
bool Job::download_to_memory(const std::string& /*url*/, size_t /*skip*/,
                             size_t /*size*/, bool /*allow_loopback*/) {
  return false;
}

#endif  // HAS_LIBCURL

bool Job::lookup(const std::string& host) {
  cancel();
  state_ = start(std::make_shared<State>(), [host](State&, Result& result) {
    struct addrinfo hints{};
    hints.ai_family = AF_INET;
    struct addrinfo* found = nullptr;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &found) != 0 ||
        found == nullptr) {
      result.error = "Host not found";
      return;
    }
    struct sockaddr_in in{};
    std::memcpy(&in, found->ai_addr, sizeof(in));
    freeaddrinfo(found);
    result.ip = ntohl(in.sin_addr.s_addr);
    result.ok = true;
  });
  return active();
}

bool Job::finished(Result& out) {
  if (!state_) return false;
  {
    std::scoped_lock const lock(state_->mutex);
    if (!state_->done) return false;
  }
  out = std::move(state_->result);
  if (out.ok && !state_->path.empty()) {
    std::error_code ec;
    std::filesystem::rename(state_->part, state_->path, ec);
    if (ec) {
      out.ok = false;
      out.error = "Cannot create file";
    }
  }
  if (!out.ok) remove_quietly(state_->part);
  state_.reset();
  return true;
}

void Job::cancel() {
  if (!state_) return;
  {
    std::scoped_lock const lock(state_->mutex);
    state_->cancelled = true;
    if (state_->done) remove_quietly(state_->part);
  }
  state_.reset();
}

bool wait_for_workers(int timeout_ms) {
  auto const until =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (g_workers != 0) {
    if (std::chrono::steady_clock::now() >= until) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return true;
}

}  // namespace m4net
