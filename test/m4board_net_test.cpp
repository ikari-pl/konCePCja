// konCePCja — the M4 Board's network commands, as CPC programs use them: the
// packets are laid out like those of the M4 ROM and of its author's published
// samples (telnet.s, tcp.s, tcpserv.s, lookup.s).

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include "m4_net_job.h"
#include "m4board.h"
#include "net_socket.h"
#include "startup_manifest.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"
#include "test_bridge_rom.h"

namespace {

constexpr uint16_t kHttpGet = 0x4320;
constexpr uint16_t kHttpGetMem = 0x4328;
constexpr uint16_t kCopyBuf = 0x4329;
constexpr uint16_t kNetSocket = 0x4331;
constexpr uint16_t kNetConnect = 0x4332;
constexpr uint16_t kNetSend = 0x4334;
constexpr uint16_t kNetRecv = 0x4335;
constexpr uint16_t kNetHostIp = 0x4336;
constexpr uint16_t kNetBind = 0x4338;
constexpr uint16_t kNetListen = 0x4339;
constexpr uint16_t kNetAccept = 0x433A;

uint8_t lo(int v) { return static_cast<uint8_t>(v & 0xFF); }
uint8_t hi(int v) { return static_cast<uint8_t>((v >> 8) & 0xFF); }

void command(uint16_t cmd, const std::vector<uint8_t>& data) {
  g_m4board.cmd_buf = {static_cast<uint8_t>(data.size() + 2), lo(cmd), hi(cmd)};
  g_m4board.cmd_buf.insert(g_m4board.cmd_buf.end(), data.begin(), data.end());
  m4board_execute();
}

std::vector<uint8_t> text(const std::string& s) {
  std::vector<uint8_t> v(s.begin(), s.end());
  v.push_back(0);
  return v;
}

// Look every few milliseconds, as the emulator does every frame.
bool eventually(const std::function<bool()>& done, int timeout_ms = 10000) {
  for (int waited = 0; waited < timeout_ms; waited += 5) {
    if (done()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return false;
}

struct Record {
  uint8_t bytes[16];
  int status() const { return bytes[0]; }
  int received() const { return bytes[2] | (bytes[3] << 8); }
  int port() const { return bytes[8] | (bytes[9] << 8); }
};

Record record(int socket) {
  uint8_t all[M4Board::SOCKINFO_SIZE];
  m4board_socket_info(all);
  Record r{};
  std::copy_n(all + (socket * 16), 16, r.bytes);
  return r;
}

// A server for one connection on a port of its own.
struct Listener {
  net::Socket socket = net::kInvalidSocket;
  int port = 0;
  Listener() {
    net::startup();
    net::ListenResult const r = net::listen_ipv4("127.0.0.1", 0, 4);
    socket = r.socket;
    port = r.port;
  }
  ~Listener() {
    net::close_socket(socket);
    net::cleanup();
  }
  net::Socket accept() const {
    if (!net::wait_readable(socket, 10000)) return net::kInvalidSocket;
    return net::accept_client(socket);
  }
};

void send_text(net::Socket s, const std::string& what) {
  size_t at = 0;
  while (at < what.size()) {
    if (!net::wait_writable(s, 5000)) return;
    auto const r =
        net::send_some(s, reinterpret_cast<const uint8_t*>(what.data()) + at,
                       what.size() - at);
    if (r.status != net::IoStatus::kOk) return;
    at += r.bytes;
  }
}

class M4BoardNet : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() / "m4board_net_test";
    std::filesystem::remove_all(dir_);
    std::filesystem::create_directories(dir_);
    m4board_cleanup();
    m4board_reset();
    g_m4board.enabled = true;
    g_m4board.allow_loopback = true;
    g_m4board.sd_root_path = dir_.string();
  }
  void TearDown() override {
    m4board_cleanup();
    m4board_reset();
    EXPECT_TRUE(m4net::wait_for_workers(10000));
    g_m4board.enabled = false;
    g_m4board.allow_loopback = false;
    g_m4board.sd_root_path.clear();
    std::filesystem::remove_all(dir_);
  }

  // telnet.s: the first octet typed is stored last, `dw port` low byte first.
  static int connect_to(int port) {
    command(kNetSocket, {0, 0, 6});
    int const s = g_m4board.response[3];
    command(kNetConnect,
            {static_cast<uint8_t>(s), 1, 0, 0, 127, lo(port), hi(port)});
    return s;
  }

  // Serve `body` once over HTTP while the board runs `cmd`.
  void http(uint16_t cmd, std::vector<uint8_t> args, const std::string& path,
            const std::string& body, const std::string& suffix = "") {
    Listener const server;
    std::thread peer([&server, &body] {
      net::Socket const s = server.accept();
      if (s == net::kInvalidSocket) return;
      net::wait_readable(s, 5000);
      uint8_t request[2048];
      net::recv_some(s, request, sizeof(request));
      send_text(s, "HTTP/1.1 200 OK\r\nContent-Length: " +
                       std::to_string(body.size()) +
                       "\r\nConnection: close\r\n\r\n" + body);
      net::shutdown_send(s);
      net::wait_readable(s, 5000);
      net::close_socket(s);
    });
    auto const url =
        text("http://127.0.0.1:" + std::to_string(server.port) + path + suffix);
    args.insert(args.end(), url.begin(), url.end());
    command(cmd, args);
    answered_ = m4board_busy() && eventually([] { return m4board_poll(); });
    peer.join();
  }

  std::filesystem::path dir_;
  bool answered_ = false;
};

std::string file_text(const std::filesystem::path& path) {
  std::ifstream f(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

}  // namespace

TEST_F(M4BoardNet, ConnectSendReceiveAndTheClose) {
  Listener const server;
  int const s = connect_to(server.port);
  EXPECT_EQ(s, 1);
  ASSERT_EQ(g_m4board.response[3], 0);
  net::Socket const peer = server.accept();
  ASSERT_NE(peer, net::kInvalidSocket) << "address and port in the ROM's order";
  EXPECT_TRUE(eventually([s] { return record(s).status() == 0; }));
  EXPECT_EQ(record(s).received(), 0);

  send_text(peer, "hello");
  EXPECT_TRUE(eventually([s] { return record(s).received() == 5; }));
  net::close_socket(peer);
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  EXPECT_EQ(record(s).status(), 0) << "not closed while data is waiting";
  command(kNetRecv, {lo(s), 0x00, 0x08});
  EXPECT_EQ(g_m4board.response[4], 5);
  EXPECT_EQ(g_m4board.response[6], 'h');
  EXPECT_TRUE(eventually([s] { return record(s).status() == 3; }));
  EXPECT_EQ(record(s).received(), 0);
}

// A peer that reads slowly: the host's socket fills up and takes only part of
// a send. What was answered OK arrives whole, and the record says "sending"
// until it has gone.
TEST_F(M4BoardNet, ASendTheSocketTakesPartOfArrivesWhole) {
  Listener const server;
  int const s = connect_to(server.port);
  net::Socket const peer = server.accept();
  ASSERT_NE(peer, net::kInvalidSocket);
  ASSERT_TRUE(eventually([s] { return record(s).status() == 0; }));

  constexpr int kSize = 60001;
  size_t accepted = 0;
  uint8_t next = 0;
  bool sending = false;
  for (int i = 0; i < 4000 && !sending; i++) {
    std::vector<uint8_t> data = {lo(s), lo(kSize), hi(kSize)};
    for (int n = 0; n < kSize; n++)
      data.push_back(static_cast<uint8_t>((next + n) % 251));
    command(kNetSend, data);
    if (g_m4board.response[3] != 0) break;  // full, and nothing was taken
    accepted += kSize;
    next = static_cast<uint8_t>((next + kSize) % 251);
    sending = !g_m4board.sock_info[s].unsent.empty();
    if (sending) {
      EXPECT_EQ(record(s).status(), 2);
      command(kNetSend, {lo(s), 1, 0, 'x'});
      EXPECT_EQ(g_m4board.response[3], 0xFF) << "no room before the rest left";
    }
  }

  size_t got = 0;
  bool in_order = true;
  std::vector<uint8_t> chunk(65536);
  EXPECT_TRUE(eventually([&] {
    record(s);
    while (net::wait_readable(peer, 0)) {
      auto const r = net::recv_some(peer, chunk.data(), chunk.size());
      if (r.status != net::IoStatus::kOk || r.bytes == 0) break;
      for (size_t i = 0; i < r.bytes; i++)
        in_order = in_order && chunk[i] == (got + i) % 251;
      got += r.bytes;
    }
    return got >= accepted;
  }));
  EXPECT_EQ(got, accepted);
  EXPECT_TRUE(in_order);
  EXPECT_EQ(record(s).status(), 0);
  net::close_socket(peer);
  if (!sending) GTEST_SKIP() << "this host never took part of a send";
}

TEST_F(M4BoardNet, ARefusedConnectEndsInAnError) {
  int port = 0;
  {
    Listener const gone;
    port = gone.port;
  }
  int const s = connect_to(port);
  EXPECT_TRUE(eventually([s] { return record(s).status() == 0xFF; }));
}

// This computer's own services are not for CPC programs unless asked for.
TEST_F(M4BoardNet, ThisComputerIsOutOfReachByDefault) {
  g_m4board.allow_loopback = false;
  Listener const server;
  int const s = connect_to(server.port);
  EXPECT_EQ(g_m4board.response[3], 0xFF);
  EXPECT_EQ(record(s).status(), 0xFF);
  EXPECT_FALSE(net::wait_readable(server.socket, 0)) << "nobody connected";
}

TEST_F(M4BoardNet, ThisComputersAddresses) {
  EXPECT_TRUE(m4net::is_this_computer(0x7F000001));
  EXPECT_TRUE(m4net::is_this_computer(0x7FFFFFFF));
  EXPECT_TRUE(m4net::is_this_computer(0));
  EXPECT_FALSE(m4net::is_this_computer(0xC0A80101));
}

// tcpserv.s: accept answers at once, the record says when a client is there.
TEST_F(M4BoardNet, AcceptWaitsInTheSocketRecord) {
  int port = 0;
  {
    Listener const probe;  // a port that is free
    port = probe.port;
  }
  command(kNetSocket, {0, 0, 6});
  uint8_t const s = g_m4board.response[3];
  command(kNetAccept, {s});
  EXPECT_EQ(g_m4board.response[3], 0xFF) << "not listening";
  command(kNetBind, {s, 0, 0, 0, 0, lo(port), hi(port)});
  ASSERT_EQ(g_m4board.response[3], 0);
  command(kNetListen, {s});
  ASSERT_EQ(g_m4board.response[3], 0);
  command(kNetAccept, {s});
  EXPECT_EQ(g_m4board.response[3], 0);
  EXPECT_EQ(record(s).status(), 4);

  net::startup();
  net::Socket client = net::kInvalidSocket;
  for (int p = port; p < port + 10 && client == net::kInvalidSocket; p++)
    client = net::connect_loopback(p, 1000);
  ASSERT_NE(client, net::kInvalidSocket);
  EXPECT_TRUE(eventually([s] { return record(s).status() == 0; }));
  EXPECT_EQ(record(s).bytes[7], 127) << "first octet last";
  EXPECT_NE(record(s).port(), 0);
  command(kNetSend, {s, 2, 0, 'h', 'i'});
  uint8_t got[2] = {};
  ASSERT_TRUE(net::wait_readable(client, 5000));
  net::recv_some(client, got, 2);
  EXPECT_EQ(got[0], 'h');
  net::close_socket(client);
  net::cleanup();
}

// lookup.s: 1 = started, then record 0.
TEST_F(M4BoardNet, LookupAnswersInRecordZero) {
  command(kNetHostIp, text("127.0.0.3"));
  EXPECT_EQ(g_m4board.response[3], 1);
  ASSERT_TRUE(eventually([] { return record(0).status() != 5; }));
  Record const r = record(0);
  EXPECT_EQ(r.status(), 0);
  EXPECT_EQ(r.bytes[4], 3);
  EXPECT_EQ(r.bytes[7], 127);

  command(kNetHostIp, text(""));
  EXPECT_NE(g_m4board.response[3], 1);
}

#ifdef HAS_LIBCURL

TEST_F(M4BoardNet, DownloadsFromThisComputerAreRefusedByDefault) {
  g_m4board.allow_loopback = false;
  Listener const server;
  std::vector<uint8_t> args = {0x00, 0x04};
  auto const url = text("localhost:" + std::to_string(server.port) + "/f.bin");
  args.insert(args.end(), url.begin(), url.end());
  command(kHttpGetMem, args);
  ASSERT_TRUE(m4board_busy());
  ASSERT_TRUE(eventually([] { return m4board_poll(); }));
  EXPECT_EQ(g_m4board.response[0], 0xFF);
  EXPECT_FALSE(net::wait_readable(server.socket, 0)) << "nobody connected";
}

TEST_F(M4BoardNet, HttpGetSavesTheFile) {
  std::ofstream(dir_ / "OLD.BIN") << "previous";
  http(kHttpGet, {}, "/file.bin", "new contents", ">old.bin");
  ASSERT_TRUE(answered_);
  EXPECT_EQ(g_m4board.response[0], 0x00);
  EXPECT_EQ(file_text(dir_ / "OLD.BIN"), "new contents");
}

// The file on the card is replaced by a whole one or not at all.
TEST_F(M4BoardNet, AFailedDownloadKeepsTheOldFile) {
  std::ofstream(dir_ / "keep.bin") << "previous";
  {
    Listener const server;
    // Two emulators can share the folder, so the name tells whose file it is.
    std::string const ours =
        ".m4-download-" + std::to_string(startup_manifest_self_pid()) + "-";
    std::thread peer([this, &server, &ours] {
      net::Socket const s = server.accept();
      net::wait_readable(s, 5000);
      uint8_t request[2048];
      net::recv_some(s, request, sizeof(request));
      for (auto const& file : std::filesystem::directory_iterator(dir_)) {
        std::string const name = file.path().filename().string();
        EXPECT_TRUE(name == "keep.bin" || name.rfind(ours, 0) == 0) << name;
      }
      send_text(s, "HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\npart");
      net::shutdown_send(s);
      net::wait_readable(s, 5000);
      net::close_socket(s);
    });
    command(kHttpGet,
            text("127.0.0.1:" + std::to_string(server.port) + "/keep.bin"));
    EXPECT_TRUE(eventually([] { return m4board_poll(); }));
    peer.join();
  }
  EXPECT_EQ(g_m4board.response[0], 0xFF);
  EXPECT_EQ(file_text(dir_ / "keep.bin"), "previous");
  EXPECT_EQ(std::distance(std::filesystem::directory_iterator(dir_),
                          std::filesystem::directory_iterator()),
            1)
      << "no partial file left";
}

// A folder is no file to save to, the card's own one least of all: the download
// is written beside its destination first.
TEST_F(M4BoardNet, ADownloadOntoAFolderIsRefusedAtOnce) {
  std::filesystem::create_directories(dir_ / "sd" / "games");
  g_m4board.sd_root_path = (dir_ / "sd").string();
  Listener const server;
  std::string const url = "127.0.0.1:" + std::to_string(server.port);
  for (const char* const target : {"/f.bin>.", "/f.bin>/", "/.", "/games"}) {
    SCOPED_TRACE(target);
    command(kHttpGet, text(url + target));
    EXPECT_FALSE(m4board_busy());
    EXPECT_EQ(g_m4board.response[0], 0xFF);
  }
  EXPECT_FALSE(net::wait_readable(server.socket, 0)) << "nobody connected";
}

// |HTTPMEM: sizes low byte first both ways, then the ROM fetches the data in
// pieces with C_COPYBUF.
TEST_F(M4BoardNet, HttpGetMemFillsTheBufferCopybufReads) {
  std::string body(9000, '\0');
  for (size_t i = 0; i < body.size(); i++)
    body[i] = static_cast<char>((i * 7) + (i >> 8));
  http(kHttpGetMem, {0x00, 0x20}, "/f.bin", body);
  ASSERT_TRUE(answered_);
  ASSERT_EQ(g_m4board.response[0], 0x00);
  EXPECT_EQ(g_m4board.response[3] | (g_m4board.response[4] << 8), 0x2000);
  std::string got;
  for (int at = 0; at < 0x2000; at += 0x200) {
    command(kCopyBuf, {lo(at), hi(at), 0x00, 0x02});
    ASSERT_EQ(g_m4board.response_len, 3 + 0x200);
    got.append(reinterpret_cast<const char*>(g_m4board.response + 3), 0x200);
  }
  EXPECT_TRUE(got == body.substr(0, 0x2000));

  http(kHttpGetMem, {0x10, 0x00}, "/f.bin", body, ", offset=0x1000");
  ASSERT_TRUE(answered_);
  EXPECT_EQ(g_m4board.response[3], 0x10);
  command(kCopyBuf, {0, 0, 0x10, 0});
  EXPECT_EQ(std::string(reinterpret_cast<char*>(g_m4board.response + 3), 16),
            body.substr(0x1000, 16));
}

// A server that takes the request and never answers.
TEST_F(M4BoardNet, ADownloadNeverHoldsTheCallerAndAResetDropsIt) {
  Listener const server;
  auto const t0 = std::chrono::steady_clock::now();
  command(kHttpGet,
          text("127.0.0.1:" + std::to_string(server.port) + "/slow.bin"));
  net::Socket const peer = server.accept();
  EXPECT_TRUE(m4board_busy());
  EXPECT_FALSE(m4board_poll());
  m4board_reset();
  EXPECT_FALSE(m4board_busy());
  auto const took = std::chrono::steady_clock::now() - t0;
  EXPECT_LT(took, std::chrono::seconds(5)) << "curl's own limit is 30 s";
  EXPECT_TRUE(m4net::wait_for_workers(5000)) << "the worker stops too";
  EXPECT_TRUE(std::filesystem::is_empty(dir_));
  net::close_socket(peer);
}

// A sample of the Speed Test ends by loading the machine's state, which gives
// up on a command that is still being worked on.
TEST_F(M4BoardNet, TheSpeedTestWaitsForADownload) {
  TestBridgeRom const rom({0x18, 0xFE});  // JR $
  ASSERT_TRUE(rom.started());
  auto const frame = [] {
    uint8_t rows[16];
    std::fill(std::begin(rows), std::end(rows), uint8_t{0xFF});
    subcycle_bridge_frame(rows, nullptr, /*limit=*/false);
    subcycle_bridge_debug_sync();
  };
  Listener const server;
  command(kHttpGet,
          text("127.0.0.1:" + std::to_string(server.port) + "/file.bin"));
  subcycle::Machine* const m = subcycle_bridge_machine();
  m->m4_hold_cpu();
  net::Socket const peer = server.accept();
  subcycle_bridge_bench_request();
  for (int i = 0; i < 3; i++) frame();
  EXPECT_TRUE(m->m4_cpu_held()) << "answered before the download ended";
  EXPECT_TRUE(subcycle_bridge_bench_waiting());

  send_text(peer,
            "HTTP/1.1 200 OK\r\nContent-Length: 4\r\nConnection: "
            "close\r\n\r\ndata");
  EXPECT_TRUE(eventually([&] {
    frame();
    return !m->m4_cpu_held();
  }));
  net::close_socket(peer);
  EXPECT_EQ(g_m4board.response[0], 0x00);
  EXPECT_EQ(file_text(dir_ / "file.bin"), "data");
  frame();
  EXPECT_GE(subcycle_bridge_bench_running(), 0) << "now it samples";
  EXPECT_FALSE(subcycle_bridge_bench_waiting());
  subcycle_bridge_bench_drop_for_test();
}

#endif  // HAS_LIBCURL
