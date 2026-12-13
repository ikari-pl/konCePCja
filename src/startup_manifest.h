#pragma once

// konCePCja — machine-consumable startup manifest.
//
// Everything an external harness needs to talk to this process, emitted once at
// startup as a single YAML document on stdout.
//
// WHY: every server probes forward when its preferred port is taken (IPC 6543 →
// 6545, telnet 6544 → 6546, …), so a stale instance silently steals the default
// and the next run lands somewhere else. A harness that assumes 6543 then
// drives the *zombie* and reports a false result. The ports must always be read
// from the process output — this manifest makes that a parse instead of a grep.

#include <functional>
#include <string>

// A port value of <= 0 means "that server is not running", and is emitted as
// YAML null. An empty m4_bind_ip likewise emits null rather than '' -- a
// consumer must not have to distinguish "absent" from "the empty string".
struct StartupManifest {
  std::string version;  // KONCPC_VERSION_STRING
  std::string build;    // short git hash, may be empty
  long pid = 0;         //
  bool headless = false;
  int ipc_port = 0;
  int telnet_port = 0;
  int binary_port = 0;  // the KCPC binary server (docs/protocol/)
  int m4_http_port = 0;
  std::string m4_bind_ip;
  unsigned int model = 0;        // 0=464, 1=664, 2=6128, 3=6128+
  unsigned int ram_size_kb = 0;  //
  // The run tier, the way IPC `tier` reports it (beads-tt7v): run_tier is the
  // POLICY as configured ([system] run_tier: auto/fast/wake/soldered/
  // faithful), effective_tier the tier the machine actually resolved to
  // (fast/wake/soldered/faithful). A harness needs the latter: it decides
  // whether per-cycle observability is on, which changes debugger semantics.
  // Either is empty when unknown. (There is deliberately no `engine` field --
  // there is one emulation core, so it cannot vary.)
  std::string run_tier;
  std::string effective_tier;
  std::string config_file;  // may be empty if no config was found
  // A --connect frontend (beads-3sp.3): the core's KCPC port it shows. It
  // builds no machine, so `machine` is null. 0 = an emulator of its own.
  int connect_port = 0;
  bool has_machine = true;
};

// Renders the manifest as one YAML document, framed by a `--- # koncepcja` line
// and a closing `...`, so a consumer can slice it out of interleaved log
// output. Pure: no globals, no I/O — this is the part worth unit testing.
std::string startup_manifest_yaml(const StartupManifest& m);

// Servers bind on their own threads, so a port read too early reads 0 — which
// would make this manifest actively misleading. Polls get_port() until it
// returns a positive value or the deadline passes; returns 0 on timeout.
int startup_manifest_await_port(const std::function<int()>& get_port,
                                int timeout_ms);

// Writes startup_manifest_yaml(m) to stdout and flushes, so a harness reading
// the pipe sees it immediately rather than when the buffer happens to drain.
void startup_manifest_emit(const StartupManifest& m);

// This process's pid. Wraps the getpid/_getpid split so the MINGW guard lives
// in exactly one place.
long startup_manifest_self_pid();
