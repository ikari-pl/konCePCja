#include "m4board_http.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <thread>

#include "emu_frame.h"
#include "koncepcja.h"
#include "m4board.h"
#include "net_socket.h"
#include "test_bridge_rom.h"

#ifdef _WIN32
#include <process.h>
#include <winsock2.h>
#include <ws2tcpip.h>
using test_sock_t = SOCKET;
#define TEST_INVALID_SOCK INVALID_SOCKET
static void test_sock_close(test_sock_t s) { closesocket(s); }
static int test_sock_send(test_sock_t s, const void* buf, int len) {
  return ::send(s, static_cast<const char*>(buf), len, 0);
}
static int test_sock_recv(test_sock_t s, void* buf, int len) {
  return ::recv(s, static_cast<char*>(buf), len, 0);
}
static void test_sock_set_timeout(test_sock_t s, int secs) {
  DWORD timeout = static_cast<DWORD>(secs * 1000);
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO,
             reinterpret_cast<const char*>(&timeout), sizeof(timeout));
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO,
             reinterpret_cast<const char*>(&timeout), sizeof(timeout));
}
static int test_getpid() { return static_cast<int>(_getpid()); }
// RAII WSA init for the test suite
struct WsaInit {
  WsaInit() {
    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
  }
  ~WsaInit() { WSACleanup(); }
};
static WsaInit g_wsa_init;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
using test_sock_t = int;
#define TEST_INVALID_SOCK (-1)
static void test_sock_close(test_sock_t s) { ::close(s); }
static int test_sock_send(test_sock_t s, const void* buf, int len) {
  return static_cast<int>(::write(s, buf, static_cast<size_t>(len)));
}
static int test_sock_recv(test_sock_t s, void* buf, int len) {
  return static_cast<int>(::read(s, buf, static_cast<size_t>(len)));
}
static void test_sock_set_timeout(test_sock_t s, int secs) {
  timeval tv{secs, 0};
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv),
             sizeof(tv));
}
static int test_getpid() { return static_cast<int>(::getpid()); }
#endif

// ── Helpers ──

static std::string http_get(int port, const std::string& path) {
  test_sock_t fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd == TEST_INVALID_SOCK) return "";

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(static_cast<uint16_t>(port));
  inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

  if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    test_sock_close(fd);
    return "";
  }

  std::string req = "GET " + path + " HTTP/1.1\r\nHost: localhost\r\n\r\n";
  test_sock_send(fd, req.c_str(), static_cast<int>(req.size()));

  std::string response;
  char buf[4096];
  test_sock_set_timeout(fd, 10);

  while (true) {
    int n = test_sock_recv(fd, buf, sizeof(buf));
    if (n <= 0) break;
    response.append(buf, static_cast<size_t>(n));
  }
  test_sock_close(fd);
  return response;
}

static std::string http_post(int port, const std::string& path,
                             const std::string& content_type,
                             const std::string& body) {
  test_sock_t fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd == TEST_INVALID_SOCK) return "";

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(static_cast<uint16_t>(port));
  inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

  if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    test_sock_close(fd);
    return "";
  }

  std::string req = "POST " + path +
                    " HTTP/1.1\r\n"
                    "Host: localhost\r\n"
                    "Content-Type: " +
                    content_type +
                    "\r\n"
                    "Content-Length: " +
                    std::to_string(body.size()) +
                    "\r\n"
                    "\r\n" +
                    body;
  test_sock_send(fd, req.c_str(), static_cast<int>(req.size()));

  std::string response;
  char buf[4096];
  test_sock_set_timeout(fd, 10);

  while (true) {
    int n = test_sock_recv(fd, buf, sizeof(buf));
    if (n <= 0) break;
    response.append(buf, static_cast<size_t>(n));
  }
  test_sock_close(fd);
  return response;
}

// Sends `request` byte for byte and returns the whole reply. half_close tells
// the server that nothing more will follow.
static std::string http_raw(int port, const std::string& request,
                            bool half_close = false) {
  test_sock_t fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd == TEST_INVALID_SOCK) return "";

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(static_cast<uint16_t>(port));
  inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
  if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    test_sock_close(fd);
    return "";
  }
  test_sock_send(fd, request.data(), static_cast<int>(request.size()));
  if (half_close) ::shutdown(fd, 1);  // SHUT_WR / SD_SEND

  std::string response;
  char buf[4096];
  test_sock_set_timeout(fd, 10);
  while (true) {
    int n = test_sock_recv(fd, buf, sizeof(buf));
    if (n <= 0) break;
    response.append(buf, static_cast<size_t>(n));
  }
  test_sock_close(fd);
  return response;
}

// A one-file multipart body; `closed` = with its closing boundary.
static std::string multipart(const std::string& name, const std::string& data,
                             bool closed = true) {
  return "--BOUND\r\nContent-Disposition: form-data; name=\"file\"; "
         "filename=\"" +
         name + "\"\r\nContent-Type: application/octet-stream\r\n\r\n" + data +
         (closed ? "\r\n--BOUND--\r\n" : "");
}

static std::string read_all(const std::filesystem::path& path) {
  std::ifstream ifs(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(ifs),
          std::istreambuf_iterator<char>()};
}

static std::string extract_body(const std::string& response) {
  size_t pos = response.find("\r\n\r\n");
  if (pos == std::string::npos) return "";
  return response.substr(pos + 4);
}

static int extract_status(const std::string& response) {
  // "HTTP/1.1 200 OK\r\n..."
  size_t sp1 = response.find(' ');
  if (sp1 == std::string::npos) return 0;
  try {
    return std::stoi(response.substr(sp1 + 1));
  } catch (...) {
    return 0;
  }
}

// ── Suite-scoped HTTP fixture (beads-pfr0) ──
// One server for M4HttpTest only — avoids 24 start/stop cycles / TIME_WAIT on
// Win32, but does NOT use a process-global Environment: other suites
// (M4BoardTest, UrlDecode, IPC…) mutate g_m4board / the filesystem, and a
// process-long Environment left the SD tree and bind state stale by the time
// M4HttpTest ran in the full suite.
// Port 0 = OS-assigned ephemeral (avoids collisions with parallel CI jobs).

static std::filesystem::path g_test_sd_dir;
static int g_test_port = 0;

static void m4http_write_baseline_files(const std::filesystem::path& root) {
  std::filesystem::create_directories(root);
  std::ofstream(root / "test.bas") << "10 PRINT \"HELLO\"\n20 GOTO 10\n";
  std::ofstream(root / "game.dsk");  // empty file
  std::filesystem::create_directories(root / "games");
  std::ofstream(root / "games" / "demo.bin") << std::string(256, 'X');
}

static void m4http_wait_for_port() {
  for (int i = 0; i < 300 && g_m4_http.port() == 0; i++) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
}

class M4HttpTest : public ::testing::Test {
 protected:
  static void SetUpTestSuite() {
    // Unique per-process dir so parallel runners / leftover /tmp trees cannot
    // collide on the old fixed "m4http_test" name.
    g_test_sd_dir = std::filesystem::temp_directory_path() /
                    ("m4http_test_" + std::to_string(test_getpid()));
    std::filesystem::remove_all(g_test_sd_dir);
    m4http_write_baseline_files(g_test_sd_dir);

    g_m4board.enabled = true;
    g_m4board.sd_root_path = g_test_sd_dir.string();
    g_m4board.current_dir = "/";

    if (g_m4_http.is_running()) g_m4_http.stop();
    g_m4_http.start(0, "127.0.0.1");
    m4http_wait_for_port();
    g_test_port = g_m4_http.port();
    if (g_test_port <= 0) {
      g_m4_http.stop();
      throw std::runtime_error(
          "M4 HTTP test server never published a port (bind/listen failed?)");
    }
  }

  static void TearDownTestSuite() {
    g_m4_http.stop();
    g_m4board.enabled = false;
    g_m4board.sd_root_path.clear();
    g_m4board.current_dir = "/";
    std::filesystem::remove_all(g_test_sd_dir);
    g_test_port = 0;
  }

  // Re-assert SD tree + g_m4board + live server after any cross-suite
  // pollution.
  void restore_fixture_state() {
    sd_dir_ = g_test_sd_dir;
    m4http_write_baseline_files(g_test_sd_dir);

    g_m4board.enabled = true;
    g_m4board.sd_root_path = g_test_sd_dir.string();
    g_m4board.current_dir = "/";
    g_m4_http.pending_reset.store(false);
    g_m4_http.pending_pause_toggle.store(false);
    g_m4_http.pending_nmi.store(false);

    if (!g_m4_http.is_running()) {
      g_m4_http.start(0, "127.0.0.1");
      m4http_wait_for_port();
      g_test_port = g_m4_http.port();
    }
    port_ = g_test_port;
  }

  void SetUp() override {
    restore_fixture_state();
    ASSERT_GT(port_, 0);
    ASSERT_TRUE(g_m4_http.is_running());
  }

  // A request queued for the main thread stays queued in g_m4_http
  // until something drains it, and nothing here does. Left behind, the next
  // suite to call drain_pending() resets a machine it never asked to reset.
  void TearDown() override {
    g_m4_http.pending_reset.store(false);
    g_m4_http.pending_pause_toggle.store(false);
    g_m4_http.pending_nmi.store(false);
  }

  std::filesystem::path sd_dir_;
  int port_ = 0;
};

// ── Tests ──

TEST_F(M4HttpTest, ServerStartsAndListens) {
  ASSERT_TRUE(g_m4_http.is_running());
  ASSERT_GT(port_, 0);
}

// beads-pfr0: listing/download tests used to fail in the full suite when a
// prior suite wiped the shared SD tree or redirected g_m4board. SetUp must
// rebuild the baseline and rebind state — prove that recovery path here.
TEST_F(M4HttpTest, RecoversFromCrossSuitePollution) {
  std::filesystem::remove_all(sd_dir_);
  g_m4board.enabled = false;
  g_m4board.sd_root_path = "/nonexistent-m4http-pollution";
  g_m4board.current_dir = "/stale";
  g_m4_http.stop();

  restore_fixture_state();
  ASSERT_GT(port_, 0);
  ASSERT_TRUE(g_m4_http.is_running());

  auto resp = http_get(port_, "/config.cgi?ls=/");
  ASSERT_FALSE(resp.empty());
  EXPECT_EQ(200, extract_status(resp));
  auto body = extract_body(resp);
  EXPECT_NE(std::string::npos, body.find("test.bas"));
  EXPECT_NE(std::string::npos, body.find("game.dsk"));

  resp = http_get(port_, "/sd/games/demo.bin");
  ASSERT_FALSE(resp.empty());
  EXPECT_EQ(200, extract_status(resp));
  EXPECT_EQ(256u, extract_body(resp).size());
}

TEST_F(M4HttpTest, GetIndexReturnsHtml) {
  auto resp = http_get(port_, "/");
  ASSERT_FALSE(resp.empty());
  EXPECT_EQ(200, extract_status(resp));
  auto body = extract_body(resp);
  EXPECT_NE(std::string::npos, body.find("<!DOCTYPE html"));
  EXPECT_NE(std::string::npos, body.find("M4 Board"));
}

TEST_F(M4HttpTest, GetStylesheetReturnsCss) {
  auto resp = http_get(port_, "/stylesheet.css");
  ASSERT_FALSE(resp.empty());
  EXPECT_EQ(200, extract_status(resp));
  auto body = extract_body(resp);
  EXPECT_NE(std::string::npos, body.find("body"));
}

TEST_F(M4HttpTest, GetStatusReturnsJson) {
  auto resp = http_get(port_, "/status");
  ASSERT_FALSE(resp.empty());
  EXPECT_EQ(200, extract_status(resp));
  auto body = extract_body(resp);
  EXPECT_NE(std::string::npos, body.find("\"enabled\": true"));
  EXPECT_NE(std::string::npos, body.find("\"version\": \"koncepcja-m4\""));
}

TEST_F(M4HttpTest, GetDirTxtListsFiles) {
  auto resp = http_get(port_, "/sd/m4/dir.txt");
  ASSERT_FALSE(resp.empty());
  EXPECT_EQ(200, extract_status(resp));
  auto body = extract_body(resp);
  // First line should be current directory
  EXPECT_EQ('/', body[0]);
  // Should list our test files
  EXPECT_NE(std::string::npos, body.find("test.bas"));
  EXPECT_NE(std::string::npos, body.find("game.dsk"));
  EXPECT_NE(std::string::npos, body.find("games,0"));  // directory
}

TEST_F(M4HttpTest, ConfigCgiLsListsDirectory) {
  auto resp = http_get(port_, "/config.cgi?ls=/");
  ASSERT_FALSE(resp.empty());
  EXPECT_EQ(200, extract_status(resp));
  auto body = extract_body(resp);
  EXPECT_NE(std::string::npos, body.find("test.bas"));
}

TEST_F(M4HttpTest, ConfigCgiLsSubdir) {
  auto resp = http_get(port_, "/config.cgi?ls=/games/");
  ASSERT_FALSE(resp.empty());
  EXPECT_EQ(200, extract_status(resp));
  auto body = extract_body(resp);
  EXPECT_NE(std::string::npos, body.find("demo.bin"));
}

TEST_F(M4HttpTest, SdFileDownload) {
  auto resp = http_get(port_, "/sd/test.bas");
  ASSERT_FALSE(resp.empty());
  EXPECT_EQ(200, extract_status(resp));
  auto body = extract_body(resp);
  EXPECT_NE(std::string::npos, body.find("PRINT"));
}

TEST_F(M4HttpTest, SdFileDownloadSubdir) {
  auto resp = http_get(port_, "/sd/games/demo.bin");
  ASSERT_FALSE(resp.empty());
  EXPECT_EQ(200, extract_status(resp));
  auto body = extract_body(resp);
  EXPECT_EQ(256u, body.size());
}

TEST_F(M4HttpTest, SdPathIsDecoded) {
  std::ofstream(sd_dir_ / "a b+c.bas") << "10 REM spaced";
  auto const resp = http_get(port_, "/sd/a%20b+c.bas");
  EXPECT_EQ(200, extract_status(resp));
  EXPECT_NE(std::string::npos, extract_body(resp).find("spaced"));
  EXPECT_EQ(403, extract_status(http_get(port_, "/sd/%2e%2e/%2e%2e/x")));
  EXPECT_EQ(403, extract_status(http_get(port_, "/sd/test.bas%00.txt")));
}

TEST_F(M4HttpTest, SdFileNotFound) {
  auto resp = http_get(port_, "/sd/nonexistent.bin");
  ASSERT_FALSE(resp.empty());
  EXPECT_EQ(404, extract_status(resp));
}

TEST_F(M4HttpTest, PathTraversalBlocked) {
  auto resp = http_get(port_, "/sd/../../../etc/passwd");
  ASSERT_FALSE(resp.empty());
  int status = extract_status(resp);
  // Either 403 (blocked) or 404 (not found after normalization)
  EXPECT_TRUE(status == 403 || status == 404);
}

TEST_F(M4HttpTest, Upload) {
  std::string boundary = "----TestBoundary12345";
  std::string body =
      "------TestBoundary12345\r\n"
      "Content-Disposition: form-data; name=\"file\"; "
      "filename=\"/uploaded.txt\"\r\n"
      "Content-Type: text/plain\r\n"
      "\r\n"
      "Hello from upload!\r\n"
      "------TestBoundary12345--\r\n";

  auto resp = http_post(
      port_, "/", "multipart/form-data; boundary=----TestBoundary12345", body);
  ASSERT_FALSE(resp.empty());
  EXPECT_EQ(200, extract_status(resp));

  // Verify the file was written
  auto file_path = sd_dir_ / "uploaded.txt";
  ASSERT_TRUE(std::filesystem::exists(file_path));
  std::ifstream ifs(file_path);
  std::string content((std::istreambuf_iterator<char>(ifs)),
                      std::istreambuf_iterator<char>());
  EXPECT_EQ("Hello from upload!", content);
  ifs.close();
  std::filesystem::remove(file_path);  // cleanup
}

// ── Uploads arrive whole or not at all ──

static const char* const kMultipartType = "multipart/form-data; boundary=BOUND";

// The size of an ordinary 3.5" disc image, well past one socket read.
TEST_F(M4HttpTest, UploadKeepsEveryByteOfALargeFile) {
  std::string data(737280, '\0');
  for (size_t i = 0; i < data.size(); i++)
    data[i] = static_cast<char>((i * 7) + (i >> 8));
  auto resp = http_post(port_, "/", kMultipartType, multipart("big.dsk", data));
  EXPECT_EQ(200, extract_status(resp));
  EXPECT_TRUE(read_all(sd_dir_ / "big.dsk") == data);
  std::filesystem::remove(sd_dir_ / "big.dsk");
}

TEST_F(M4HttpTest, UploadCutShortLeavesTheOldFile) {
  std::ofstream(sd_dir_ / "keep.txt") << "good";
  std::string const body = multipart("keep.txt", "half of the new cont", false);
  std::string const head =
      std::string("POST / HTTP/1.1\r\nHost: localhost\r\nContent-Type: ") +
      kMultipartType + "\r\nContent-Length: ";

  // The connection ends before Content-Length bytes arrived.
  auto resp = http_raw(
      port_, head + std::to_string(body.size() + 500) + "\r\n\r\n" + body,
      true);
  EXPECT_EQ(400, extract_status(resp));
  EXPECT_EQ("good", read_all(sd_dir_ / "keep.txt"));

  // All bytes arrived, but the part never ends.
  resp =
      http_raw(port_, head + std::to_string(body.size()) + "\r\n\r\n" + body);
  EXPECT_EQ(400, extract_status(resp));
  EXPECT_EQ("good", read_all(sd_dir_ / "keep.txt"));
  std::filesystem::remove(sd_dir_ / "keep.txt");
}

TEST_F(M4HttpTest, UploadOverTheLimitIsRefusedBeforeItsBody) {
  auto resp = http_raw(
      port_,
      std::string("POST / HTTP/1.1\r\nHost: localhost\r\nContent-Type: ") +
          kMultipartType + "\r\nContent-Length: 4000000000\r\n\r\n");
  EXPECT_EQ(413, extract_status(resp));
}

TEST_F(M4HttpTest, UploadThatCannotBeStoredIsAnErrorAndLeavesNothing) {
  // "games" is a directory with a file in it: nothing can take its place.
  auto resp = http_post(port_, "/", kMultipartType, multipart("games", "data"));
  EXPECT_EQ(500, extract_status(resp));
  EXPECT_TRUE(std::filesystem::is_directory(sd_dir_ / "games"));
  for (const auto& e : std::filesystem::directory_iterator(sd_dir_))
    EXPECT_EQ(std::string::npos, e.path().filename().string().find(".upload"))
        << e.path();
}

#ifndef _WIN32  // Windows needs a privilege to create a link
TEST_F(M4HttpTest, UploadStaysInsideTheSdFolder) {
  auto const outside = sd_dir_.parent_path() / "m4_http_outside.txt";
  std::ofstream(outside) << "mine";
  std::filesystem::create_symlink(outside, sd_dir_ / "link.txt");
  auto resp =
      http_post(port_, "/", kMultipartType, multipart("link.txt", "data"));
  EXPECT_NE(200, extract_status(resp));
  std::string content;
  std::ifstream(outside) >> content;
  EXPECT_EQ("mine", content);
  std::filesystem::remove(sd_dir_ / "link.txt");
  std::filesystem::remove(outside);
}
#endif

// cpcxfer ends its Content-Length line with CR CR LF.
TEST_F(M4HttpTest, UploadFromCpcxferIsAccepted) {
  std::string const body = multipart("/xfer.bin", std::string(5000, 'x'));
  auto resp = http_raw(
      port_, std::string("POST /upload.html HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                         "Connection: keep-alive\r\nContent-Type: ") +
                 kMultipartType + "\r\nContent-Length: " +
                 std::to_string(body.size()) + "\r\r\n\r\n" + body);
  EXPECT_EQ(200, extract_status(resp));
  EXPECT_EQ(5000u, read_all(sd_dir_ / "xfer.bin").size());
  std::filesystem::remove(sd_dir_ / "xfer.bin");
}

// ── Requests another web site made ──

class M4HttpSiteTest : public M4HttpTest {
 protected:
  int status_of(const std::string& path, const std::string& headers) {
    return extract_status(
        http_raw(port_, "GET " + path + " HTTP/1.1\r\n" + headers + "\r\n"));
  }
  std::string here() const { return "localhost:" + std::to_string(port_); }
};

TEST_F(M4HttpSiteTest, AnotherSitesRequestChangesNothing) {
  const std::string own_host = "Host: " + here() + "\r\n";
  const std::string foreign[] = {
      "Host: site.example\r\n",
      "Host: site.example:" + std::to_string(port_) + "\r\n",
      own_host + "Origin: http://site.example\r\n",
      own_host + "Origin: null\r\n",
      own_host + "Origin: http://localhost:1\r\n",
      own_host + "Sec-Fetch-Site: cross-site\r\n",
      own_host + "Sec-Fetch-Site: same-site\r\n",
      own_host + "sec-fetch-site:cross-site\r\n",
  };
  for (const std::string& h : foreign) {
    EXPECT_EQ(403, status_of("/config.cgi?rm=/test.bas", h)) << h;
    EXPECT_EQ(403, status_of("/sd/test.bas", h)) << h;
    EXPECT_TRUE(std::filesystem::exists(sd_dir_ / "test.bas")) << h;
  }
  const std::string body = multipart("planted.bas", "10 REM");
  auto resp =
      http_raw(port_, "POST / HTTP/1.1\r\n" + own_host +
                          "Origin: http://site.example\r\nContent-Type: " +
                          kMultipartType + "\r\nContent-Length: " +
                          std::to_string(body.size()) + "\r\n\r\n" + body);
  EXPECT_EQ(403, extract_status(resp));
  EXPECT_FALSE(std::filesystem::exists(sd_dir_ / "planted.bas"));
}

TEST_F(M4HttpSiteTest, OwnPageAndToolsStillWork) {
  const std::string own_host = "Host: " + here() + "\r\n";
  const std::string fine[] = {
      "",  // HTTP/1.0 tools may leave Host out
      own_host,
      "Host: 127.0.0.1\r\nUser-Agent: cpcxfer\r\n",
      own_host +
          "User-Agent: Mozilla/5.0 (Windows NT; Windows NT 10.0; en-US) "
          "WindowsPowerShell/5.1.19041.1\r\n",
      "Host: 192.168.1.20:8080\r\nUser-Agent: Mozilla/5.0 (Windows NT 10.0; "
      "Microsoft Windows 10.0.19045; en-US) PowerShell/7.4.0\r\n",
      "Host: 192.168.1.20:8080\r\n",
      "Host: [::1]:8080\r\n",
      "Host: mymac\r\n",
      "Host: MyMac.local:8080\r\n",
      own_host + "Origin: http://" + here() + "\r\n",
      own_host + "Origin: http://" + here() +
          "\r\nSec-Fetch-Site: same-origin\r\n",
      own_host + "Sec-Fetch-Site: none\r\n",
  };
  for (const std::string& h : fine)
    EXPECT_EQ(200, status_of("/sd/test.bas", h)) << h;
}

// To an address a browser does not trust it sends neither Origin nor
// Sec-Fetch-Site with a plain GET.
TEST_F(M4HttpSiteTest, ABrowserThatSaysLessMustComeFromOurPage) {
  for (const std::string host : {"0.0.0.0:8080", "192.168.1.20:8080"}) {
    const std::string browser =
        "Host: " + host + "\r\nUser-Agent: Mozilla/5.0 (X11)\r\n";
    for (const std::string& referer :
         {std::string(), std::string("Referer: http://site.example/\r\n"),
          std::string("Referer: http://192.168.1.20:80801/\r\n"),
          "Referer: http://site.example/http://" + host + "/\r\n"}) {
      EXPECT_EQ(403, status_of("/config.cgi?rm=/test.bas", browser + referer))
          << host << referer;
      EXPECT_EQ(403, status_of("/sd/test.bas", browser + referer))
          << host << referer;
      EXPECT_TRUE(std::filesystem::exists(sd_dir_ / "test.bas"));
      EXPECT_EQ(200, status_of("/", browser + referer)) << host << referer;
    }
    EXPECT_EQ(200, status_of("/sd/test.bas",
                             browser + "Referer: http://" + host + "/\r\n"))
        << host;
  }
}

TEST_F(M4HttpSiteTest, ABrowserThatSaysLessUploadsFromOurPageOnly) {
  const std::string body = multipart("sent.bas", "10 REM");
  const std::string rest =
      std::string("Content-Type: ") + kMultipartType +
      "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
  for (const char* path : {"/", "/upload.html"}) {
    const std::string browser = std::string("POST ") + path +
                                " HTTP/1.1\r\nHost: " + here() +
                                "\r\nUser-Agent: Mozilla/5.0 (X11)\r\n";
    EXPECT_EQ(403, extract_status(http_raw(port_, browser + rest))) << path;
    EXPECT_FALSE(std::filesystem::exists(sd_dir_ / "sent.bas")) << path;
    EXPECT_EQ(200, extract_status(http_raw(port_, browser + "Referer: http://" +
                                                      here() + "/\r\n" + rest)))
        << path;
    EXPECT_TRUE(std::filesystem::remove(sd_dir_ / "sent.bas")) << path;
  }
}

// A link to the web page is followed; the page inside another site's frame is
// not, nor is a link that asks for anything else.
TEST_F(M4HttpSiteTest, ALinkOpensThePageOnly) {
  const std::string link = "Host: " + here() +
                           "\r\nSec-Fetch-Site: cross-site\r\n"
                           "Sec-Fetch-Mode: navigate\r\nSec-Fetch-Dest: ";
  EXPECT_EQ(200, status_of("/", link + "document\r\n"));
  EXPECT_EQ(403, status_of("/", link + "iframe\r\n"));
  EXPECT_EQ(403, status_of("/config.cgi?rm=/test.bas", link + "document\r\n"));
  EXPECT_TRUE(std::filesystem::exists(sd_dir_ / "test.bas"));
}

TEST_F(M4HttpSiteTest, RepliesAreNotSharedWithOtherOrigins) {
  auto resp = http_get(port_, "/sd/test.bas");
  EXPECT_EQ(200, extract_status(resp));
  EXPECT_EQ(std::string::npos, resp.find("Access-Control-Allow-Origin"));
}

TEST_F(M4HttpTest, ConfigCgiDelete) {
  // Create a file to delete
  std::ofstream(sd_dir_ / "deleteme.txt") << "delete this";
  ASSERT_TRUE(std::filesystem::exists(sd_dir_ / "deleteme.txt"));

  auto resp = http_get(port_, "/config.cgi?rm=/deleteme.txt");
  ASSERT_FALSE(resp.empty());
  EXPECT_EQ(200, extract_status(resp));
  EXPECT_FALSE(std::filesystem::exists(sd_dir_ / "deleteme.txt"));
}

TEST_F(M4HttpTest, ConfigCgiMkdir) {
  auto resp = http_get(port_, "/config.cgi?mkdir=/newdir");
  ASSERT_FALSE(resp.empty());
  EXPECT_EQ(200, extract_status(resp));
  EXPECT_TRUE(std::filesystem::is_directory(sd_dir_ / "newdir"));
  std::filesystem::remove(sd_dir_ / "newdir");  // cleanup
}

TEST_F(M4HttpTest, ResetQueuesDeferred) {
  auto resp = http_post(port_, "/reset", "text/plain", "");
  ASSERT_FALSE(resp.empty());
  EXPECT_EQ(200, extract_status(resp));
  // The reset should be queued, not executed immediately
  EXPECT_TRUE(g_m4_http.pending_reset.load());
}

TEST_F(M4HttpTest, PauseToggleQueuesDeferred) {
  auto resp = http_post(port_, "/pause", "text/plain", "");
  ASSERT_FALSE(resp.empty());
  EXPECT_EQ(200, extract_status(resp));
  EXPECT_TRUE(g_m4_http.pending_pause_toggle.load());
}

TEST_F(M4HttpTest, UnknownRouteReturns404) {
  auto resp = http_get(port_, "/nonexistent");
  ASSERT_FALSE(resp.empty());
  EXPECT_EQ(404, extract_status(resp));
}

TEST_F(M4HttpTest, MethodNotAllowed) {
  // DELETE method not supported
  test_sock_t fd = ::socket(AF_INET, SOCK_STREAM, 0);
  ASSERT_NE(fd, TEST_INVALID_SOCK);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(static_cast<uint16_t>(port_));
  inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
  ASSERT_EQ(0, connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)));
  std::string req = "DELETE /test HTTP/1.1\r\nHost: localhost\r\n\r\n";
  test_sock_send(fd, req.c_str(), static_cast<int>(req.size()));
  char buf[4096];
  test_sock_set_timeout(fd, 10);
  int n = test_sock_recv(fd, buf, sizeof(buf));
  test_sock_close(fd);
  ASSERT_GT(n, 0);
  std::string resp(buf, static_cast<size_t>(n));
  EXPECT_EQ(405, extract_status(resp));
}

TEST_F(M4HttpTest, PreviewReturns503WithoutAMachine) {
  // No machine is built in this suite: there is no frame to show.
  auto resp = http_get(port_, "/preview.bmp");
  ASSERT_FALSE(resp.empty());
  EXPECT_EQ(503, extract_status(resp));
}

// beads-0ir.1: the preview is the machine's own frame (768x272 RGB24, each row
// shown twice so the picture keeps its shape: 768x544), copied on the HTTP
// thread through the KCPC gate when it is asked for. It used to be a BMP the
// render thread made every 10 frames from the scaled host surface, which the
// frame runner writes and swaps beside it; with no such surface (this test
// binary, a UI-free core between two snapshots) there was no preview at all.
TEST_F(M4HttpTest, PreviewIsTheMachineFrame) {
  bool const saved_paused = CPC.paused;
  bool const saved_emu_paused = g_emu_paused.load();
  std::string resp;
  std::string status;
  {
    TestBridgeRom const bridge(test_rom_red_border());
    ASSERT_TRUE(bridge.started());
    for (int i = 0; i < 3; ++i)
      ASSERT_EQ(EmuFrameResult::kFrameComplete, emu_run_frame());
    CPC.paused = true;
    g_emu_paused.store(true);
    resp = http_get(port_, "/preview.bmp");
    status = http_get(port_, "/status");
  }
  CPC.paused = saved_paused;
  g_emu_paused.store(saved_emu_paused);

  ASSERT_EQ(200, extract_status(resp)) << resp.substr(0, 200);
  std::string const body = extract_body(resp);
  auto u32 = [&body](size_t at) {
    return static_cast<uint32_t>(static_cast<unsigned char>(body[at])) |
           (static_cast<uint32_t>(static_cast<unsigned char>(body[at + 1]))
            << 8) |
           (static_cast<uint32_t>(static_cast<unsigned char>(body[at + 2]))
            << 16) |
           (static_cast<uint32_t>(static_cast<unsigned char>(body[at + 3]))
            << 24);
  };
  constexpr uint32_t kW = 768;
  constexpr uint32_t kH = 544;
  constexpr size_t kRow = kW * 3;
  ASSERT_EQ(54 + (kRow * kH), body.size());
  EXPECT_EQ('B', body[0]);
  EXPECT_EQ('M', body[1]);
  EXPECT_EQ(kW, u32(18));
  EXPECT_EQ(kH, u32(22));
  EXPECT_EQ(24, static_cast<unsigned char>(body[28]));
  // BMP rows run bottom-up: the picture's top row is the file's last. Its
  // first pixel is border, which the ROM painted bright red (BGR here), and
  // the row under it is the same machine row again.
  size_t const top = 54 + (kRow * (kH - 1));
  size_t const second = 54 + (kRow * (kH - 2));
  EXPECT_LT(static_cast<unsigned char>(body[top + 0]), 0x40);  // B
  EXPECT_LT(static_cast<unsigned char>(body[top + 1]), 0x40);  // G
  EXPECT_GT(static_cast<unsigned char>(body[top + 2]), 0xC0);  // R
  EXPECT_EQ(body.compare(top, kRow, body, second, kRow), 0);

  EXPECT_NE(std::string::npos, status.find("\"screen_w\": 768"))
      << extract_body(status);
  EXPECT_NE(std::string::npos, status.find("\"screen_h\": 544"))
      << extract_body(status);
}

TEST_F(M4HttpTest, RomsApiReturnsJson) {
  auto resp = http_get(port_, "/roms.json");
  ASSERT_FALSE(resp.empty());
  EXPECT_EQ(200, extract_status(resp));
  auto body = extract_body(resp);
  EXPECT_NE(std::string::npos, body.find("\"slot\""));
  EXPECT_NE(std::string::npos, body.find("\"loaded\""));
}

TEST_F(M4HttpTest, ConfigCgiCpcReset) {
  auto resp = http_get(port_, "/config.cgi?cres=1");
  ASSERT_FALSE(resp.empty());
  EXPECT_EQ(200, extract_status(resp));
  EXPECT_TRUE(g_m4_http.pending_reset.load());
}

TEST_F(M4HttpTest, ConfigCgiPauseToggle) {
  auto resp = http_get(port_, "/config.cgi?chlt=1");
  ASSERT_FALSE(resp.empty());
  EXPECT_EQ(200, extract_status(resp));
  EXPECT_TRUE(g_m4_http.pending_pause_toggle.load());
}

TEST_F(M4HttpTest, ConfigCgiNmi) {
  auto resp = http_get(port_, "/config.cgi?cnmi=1");
  ASSERT_FALSE(resp.empty());
  EXPECT_EQ(200, extract_status(resp));
  EXPECT_TRUE(g_m4_http.pending_nmi.load());
}

TEST_F(M4HttpTest, ConfigCgiRunCommand) {
  auto resp = http_get(port_, "/config.cgi?run=cat");
  ASSERT_FALSE(resp.empty());
  EXPECT_EQ(200, extract_status(resp));
}

TEST_F(M4HttpTest, CdFollowsTheRulesOfTheBoard) {
  EXPECT_EQ(302, extract_status(http_get(port_, "/config.cgi?cd=/games")));
  EXPECT_EQ("/games/", g_m4board.current_dir.get());
  EXPECT_EQ(302, extract_status(http_get(port_, "/config.cgi?cd=/")));
  EXPECT_EQ(302, extract_status(http_get(port_, "/config.cgi?cd2=games")));
  EXPECT_EQ("/games/", g_m4board.current_dir.get());

  EXPECT_EQ(0u, extract_body(http_get(port_, "/files")).find("/games/\n"));

  EXPECT_EQ(404, extract_status(http_get(port_, "/config.cgi?cd=/nowhere/")));
  EXPECT_EQ(404, extract_status(http_get(port_, "/config.cgi?cd=/test.bas")));
  EXPECT_EQ(403, extract_status(http_get(port_, "/config.cgi?cd=/../")));
  EXPECT_EQ("/games/", g_m4board.current_dir.get());
}

TEST_F(M4HttpTest, AnotherDriveIsRefusedByEveryRoute) {
  for (const char* path : {"C:/x", "%5C%5Chost%5Cshare%5Cx"}) {
    for (const char* route :
         {"/config.cgi?rm=/", "/config.cgi?mkdir=/", "/config.cgi?cd=/",
          "/download?path=/", "/config.cgi?rm=", "/download?path="}) {
      EXPECT_EQ(403, extract_status(http_get(port_, std::string(route) + path)))
          << route << path;
    }
  }
  EXPECT_EQ(403, extract_status(http_get(port_, "/sd/C:/x")));
  for (const char* name : {"C:/x", "\\\\host\\share\\x", "/C:x", "."}) {
    auto resp = http_post(port_, "/", kMultipartType, multipart(name, "data"));
    EXPECT_EQ(403, extract_status(resp)) << name;
  }
}

// ── Several clients at once ──

// A connection of the test's own that need not behave.
class RawClient {
 public:
  explicit RawClient(int port, const std::string& request = "")
      : fd_(net::connect_loopback(port, 2000)) {
    send(request);
  }
  ~RawClient() { net::close_socket(fd_); }
  RawClient(const RawClient&) = delete;
  RawClient& operator=(const RawClient&) = delete;
  void send(const std::string& data) {
    if (data.empty()) return;
    auto const r = net::send_some(
        fd_, reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
    EXPECT_EQ(data.size(), r.bytes);
  }
  // Reads until `end` has arrived, or to the end of the connection for "".
  std::string read(const std::string& end = "") {
    std::string got;
    std::uint8_t buf[4096];
    while (end.empty() || got.find(end) == std::string::npos) {
      if (!net::wait_readable(fd_, 10000)) break;
      auto const r = net::recv_some(fd_, buf, sizeof(buf));
      if (r.status != net::IoStatus::kOk) break;
      got.append(reinterpret_cast<const char*>(buf), r.bytes);
    }
    return got;
  }

 private:
  net::Socket fd_;
};

static long long ms_since(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now() - start)
      .count();
}

// The bounds below are well under the seconds a silent or stalled client
// used to cost, and well over what a loaded machine needs.
TEST_F(M4HttpTest, SilentAndStalledClientsHoldUpNobody) {
  std::filesystem::path const big = sd_dir_ / "big.bin";
  std::ofstream(big, std::ios::binary) << std::string(32U << 20, 'x');
  RawClient const silent(port_);
  RawClient const half(port_, "GET /status HTTP/1.1\r\nHost: loc");
  RawClient const stalled(
      port_, "GET /sd/big.bin HTTP/1.1\r\nHost: localhost\r\n\r\n");
  std::this_thread::sleep_for(std::chrono::milliseconds(200));

  auto start = std::chrono::steady_clock::now();
  EXPECT_EQ(200, extract_status(http_get(port_, "/status")));
  EXPECT_LT(ms_since(start), 3000);

  // The next test starts the server again.
  start = std::chrono::steady_clock::now();
  g_m4_http.stop();
  EXPECT_LT(ms_since(start), 3000);
  EXPECT_FALSE(g_m4_http.is_running());
  std::filesystem::remove(big);
}

static std::string preview_request(int port, const std::string& origin) {
  return "GET /ws/preview HTTP/1.1\r\nHost: localhost:" + std::to_string(port) +
         "\r\nUser-Agent: Mozilla/5.0 (X11)\r\nConnection: keep-alive, "
         "Upgrade\r\nUpgrade: WebSocket\r\nOrigin: " +
         origin +
         "\r\nSec-WebSocket-Version: 13\r\n"
         "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n";
}

TEST_F(M4HttpTest, PreviewSocketOpensAndClosesBesideOtherRequests) {
  RawClient ws(port_, preview_request(
                          port_, "http://localhost:" + std::to_string(port_)));
  std::string const reply = ws.read("\r\n\r\n");
  EXPECT_EQ(101, extract_status(reply));
  // The key and its answer are the example in RFC 6455, section 1.3.
  EXPECT_NE(
      std::string::npos,
      reply.find("Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n"));
  EXPECT_EQ(200, extract_status(http_get(port_, "/status")));

  // A masked ping "hi", then a masked close with code 1000.
  ws.send(std::string("\x89\x82\x01\x02\x03\x04", 6) + char('h' ^ 1) +
          char('i' ^ 2));
  ws.send(std::string("\x88\x82\x00\x00\x00\x00\x03\xE8", 8));
  // No machine is built here, so no picture comes in between.
  EXPECT_EQ(std::string("\x8A\x02hi\x88\x02\x03\xE8", 8), ws.read());
}

TEST_F(M4HttpTest, PreviewSocketIsForOurOwnPage) {
  RawClient ws(port_, preview_request(port_, "http://site.example"));
  EXPECT_EQ(403, extract_status(ws.read()));
}

// ── Port mapping tests ──

TEST(M4PortMappingTest, SetAndResolve) {
  M4HttpServer server;
  server.set_port_mapping(80, 8080, true);
  EXPECT_EQ(8080, server.resolve_host_port(80));
}

TEST(M4PortMappingTest, UnmappedReturnsSamePort) {
  M4HttpServer server;
  EXPECT_EQ(23, server.resolve_host_port(23));
}

TEST(M4PortMappingTest, OverwriteExisting) {
  M4HttpServer server;
  server.set_port_mapping(80, 8080, true);
  server.set_port_mapping(80, 9090, true);
  EXPECT_EQ(9090, server.resolve_host_port(80));
  EXPECT_EQ(1u, server.get_port_mappings_snapshot().size());
}

TEST(M4PortMappingTest, RemoveMapping) {
  M4HttpServer server;
  server.set_port_mapping(80, 8080, true);
  server.set_port_mapping(23, 2323, false);
  server.remove_port_mapping(80);
  EXPECT_EQ(80, server.resolve_host_port(80));    // back to default
  EXPECT_EQ(2323, server.resolve_host_port(23));  // still there
  EXPECT_EQ(1u, server.get_port_mappings_snapshot().size());
}

TEST(M4PortMappingTest, ActiveFollowsTheSocket) {
  M4HttpServer server;
  server.set_port_mapping(80, 8080, true, /*active=*/true);
  server.set_port_mapping(23, 2323, false, /*active=*/true);
  auto active = [&server](size_t i) {
    return server.get_port_mappings_snapshot().at(i).active;
  };
  server.set_host_port_inactive(8080);
  EXPECT_FALSE(active(0));
  EXPECT_TRUE(active(1));
  server.set_all_ports_inactive();
  EXPECT_FALSE(active(1));
}

// ── URL decode tests ──

TEST(M4HttpUrlDecode, BasicDecoding) {
  // Exercise URL decoding indirectly via the config.cgi mkdir handler,
  // which decodes the query param value before using it.
  // Save/restore g_m4board so shuffle order cannot leak into M4HttpTest.
  const bool saved_enabled = g_m4board.enabled;
  const std::string saved_sd = g_m4board.sd_root_path;
  const std::string saved_dir = g_m4board.current_dir;

  auto sd_dir = std::filesystem::temp_directory_path() /
                ("m4_urldecode_test_" + std::to_string(test_getpid()));
  std::filesystem::remove_all(sd_dir);
  std::filesystem::create_directories(sd_dir);

  g_m4board.enabled = true;
  g_m4board.sd_root_path = sd_dir.string();
  g_m4board.current_dir = "/";

  M4HttpServer server;
  server.start(0, "127.0.0.1");
  for (int i = 0; i < 100 && server.port() == 0; i++) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  int port = server.port();
  ASSERT_GT(port, 0);

  // URL-encoded space: %20
  auto resp = http_get(port, "/config.cgi?mkdir=/hello%20world");
  ASSERT_FALSE(resp.empty());
  EXPECT_EQ(200, extract_status(resp));
  // The directory should be created with a decoded name
  EXPECT_TRUE(std::filesystem::is_directory(sd_dir / "hello world"));

  server.stop();
  g_m4board.enabled = saved_enabled;
  g_m4board.sd_root_path = saved_sd;
  g_m4board.current_dir = saved_dir;
  std::filesystem::remove_all(sd_dir);
}

TEST(M4HttpServerTest, StopWithoutStart) {
  M4HttpServer server;
  server.stop();  // Should not crash
}

TEST(M4HttpServerTest, DoubleStart) {
  M4HttpServer server;
  server.start(0);
  for (int i = 0; i < 100 && server.port() == 0; i++) {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  EXPECT_TRUE(server.is_running());
  int first_port = server.port();
  EXPECT_GT(first_port, 0);
  server.start(19081);                   // Should be no-op — already running
  EXPECT_EQ(first_port, server.port());  // Port unchanged
  server.stop();
}

// Port 65535 leaves the server no other port to try.
TEST(M4HttpServerTest, StartsAgainAfterItFoundNoPort) {
  ASSERT_TRUE(net::startup());
  net::ListenResult const taken = net::listen_ipv4("127.0.0.1", 65535, 1);
  M4HttpServer server;
  EXPECT_FALSE(server.start(65535));
  EXPECT_FALSE(server.is_running());
  EXPECT_FALSE(server.start(65535));
  EXPECT_TRUE(server.start(0));
  EXPECT_GT(server.port(), 0);
  server.stop();
  net::close_socket(taken.socket);
  net::cleanup();
}

TEST(M4HttpServerTest, AnUnusableBindAddressMeansThisMachineOnly) {
  for (const char* address : {"", "localhost", "127.0.0.", "nonsense"}) {
    M4HttpServer server;
    EXPECT_TRUE(server.start(0, address)) << address;
    EXPECT_EQ("127.0.0.1", server.bind_ip()) << address;
  }
}
