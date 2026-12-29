/* konCePCja - Amstrad CPC Emulator
   M4 Board — Embedded HTTP server

   Serves the M4 web interface for file browsing, upload/download,
   remote run, and CPC control. Compatible with cpcxfer and the
   M4 Board Android app.

   Architecture: one thread accepts clients and gives each a short-lived thread
   of its own (a capped number of them), so a slow or silent client keeps no
   other waiting. Requests that change something run one at a time. What
   touches the machine is deferred to the main thread or done with the machine
   held still.
*/

#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "m4board.h"
#include "net_socket.h"

struct M4PortMapping {
  uint16_t cpc_port = 0;       // Port the CPC software requested
  uint16_t host_port = 0;      // Actual host port (may differ)
  bool user_override = false;  // true = manually set, false = auto-assigned
  bool active = false;         // Currently bound/listening
  std::string description;     // Auto-detected or user-set label
};

class M4HttpServer {
 public:
  ~M4HttpServer();

  // Binds the first free port from `port` to `port` + 9, or any free one when
  // port <= 0, and serves it; port() says which. False, with the reason in the
  // log, when there is none. True when the server was running already.
  // `bind_ip` is an IPv4 address; "localhost" and "" are 127.0.0.1, and so is
  // an address that cannot be used here: bind_ip() says what was bound.
  // start() and stop() may be called from any thread.
  bool start(int port = 8080, const std::string& bind_ip = "127.0.0.1");
  // Returns within moments, whatever the clients are doing.
  void stop();

  // Called from main loop each frame — executes deferred CPC actions.
  void drain_pending();

  int port() const { return actual_port.load(); }
  bool is_running() const { return running.load(); }
  std::string bind_ip() const { return bind_ip_; }

  // Port forwarding table: the machine, the UI and the IPC share it.
  std::vector<M4PortMapping> get_port_mappings_snapshot() const {
    std::scoped_lock const lock(port_mutex_);
    return port_mappings_;
  }
  void set_port_mapping(uint16_t cpc_port, uint16_t host_port,
                        bool user_override = true, bool active = false);
  // A socket bound to this host port is closed, or all of them are.
  void set_host_port_inactive(uint16_t host_port);
  void set_all_ports_inactive();
  void remove_port_mapping(uint16_t cpc_port);
  uint16_t resolve_host_port(
      uint16_t cpc_port);  // returns host port for CPC port

 private:
  void run(net::Socket listener);
  void serve(net::Socket client);

  // HTTP request parsing and response generation
  struct HttpRequest {
    std::string method;        // GET, POST, HEAD
    std::string path;          // /files?path=/
    std::string query_string;  // path=/ (decoded)
    std::string body;
    std::string content_type;
    std::string boundary;  // multipart boundary
    bool is_websocket_upgrade = false;
    std::string websocket_key;  // Sec-WebSocket-Key header
    // Who the request is addressed to and who made it (see from_another_site).
    std::string host;
    std::string origin;
    std::string referer;
    std::string user_agent;
    std::string sec_fetch_site;
    std::string sec_fetch_mode;
    std::string sec_fetch_dest;
  };

  struct HttpResponse {
    int status = 200;
    std::string status_text = "OK";
    std::string content_type = "text/html; charset=utf-8";
    std::string body;
    std::string content_encoding;  // "gzip" if pre-compressed
    bool send_file = false;
    std::string file_path;
    bool head_request = false;  // suppress body in format_response
  };

  void serve_preview(net::Socket client, const HttpRequest& req);
  bool parse_request(const std::string& raw, HttpRequest& req);
  // Turns what receive_request() returned into a request to serve, or fills
  // `refusal` and returns false.
  bool admit_request(int receive_status, const std::string& raw,
                     HttpRequest& req, HttpResponse& refusal);
  static bool from_another_site(const HttpRequest& req);
  HttpResponse handle_request(const HttpRequest& req);

  // Route handlers
  HttpResponse handle_index(const HttpRequest& req);
  HttpResponse handle_files_api(const HttpRequest& req);
  HttpResponse handle_download(const HttpRequest& req);
  HttpResponse handle_upload(const HttpRequest& req);
  HttpResponse handle_config_cgi(const HttpRequest& req);
  HttpResponse handle_status(const HttpRequest& req);
  HttpResponse handle_static(const HttpRequest& req);
  HttpResponse handle_sd_file(const HttpRequest& req);
  HttpResponse handle_preview(const HttpRequest& req);
  HttpResponse handle_roms_api(const HttpRequest& req);

  // Utility
  // `form`: a '+' stands for a space, as in a query. In a path it is a '+'.
  static std::string url_decode(const std::string& str, bool form = true);
  static std::string get_query_param(const std::string& query,
                                     const std::string& key);
  static std::string mime_type_for(const std::string& path);
  static std::string format_response(const HttpResponse& resp);
  std::string build_dir_txt(
      const std::string& path);  // M4-compatible dir listing

  std::atomic<bool> running{false};
  std::atomic<int> actual_port{0};
  SharedString bind_ip_{"127.0.0.1"};
  std::mutex lifecycle_mutex_;  // guards start(), stop() and server_thread
  std::thread server_thread;
  std::mutex change_mutex_;  // one upload or command at a time
  std::atomic<int> preview_clients_{0};

  // Port forwarding
  mutable std::mutex port_mutex_;
  std::vector<M4PortMapping> port_mappings_;

  // Status snapshots — written by main thread in drain_pending(), read by HTTP
  // thread.
  std::atomic<bool> snapshot_paused{false};

 public:
  // Deferred actions — set by HTTP thread, consumed by main loop.
  // These ensure thread-unsafe CPC operations happen on the main thread.
  std::atomic<bool> pending_reset{false};
  std::atomic<bool> pending_pause_toggle{false};
  std::atomic<bool> pending_nmi{false};
};

extern M4HttpServer g_m4_http;
