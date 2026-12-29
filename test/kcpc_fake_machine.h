#pragma once

// The fake machine the KCPC server and client tests run kcpc::Server
// against: each Fake* fills in one group of ServerConfig callbacks and
// records what the server handed it. Moved out of kcpc_server_test.cpp so
// kcpc_client_test.cpp drives the same machine (beads-3sp.1).

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "kcpc/kcpc_events.h"
#include "kcpc/kcpc_proto.h"
#include "kcpc/kcpc_server.h"

namespace kcpc_fake {

using kcpc::Opcode;
using kcpc::Status;

inline kcpc::MachineInfo fake_machine() {
  kcpc::MachineInfo m;
  m.model = 2;
  m.crtc_type = 1;
  m.effective_tier = 0;
  m.flags = kcpc::kMachineFlagHeadless;
  m.ram_bytes = 128U * 1024U;
  m.rom_slots = 0x81;
  m.stamp = {1234, false};
  return m;
}

// A machine with something to read: 64 KiB in which no two neighbouring bytes
// are alike, registers that are all different, and a record of what the
// server asked for.
struct FakeReads {
  static constexpr std::uint32_t kSize = 0x10000;

  FakeReads() : memory(kSize) {
    for (std::uint32_t a = 0; a < kSize; ++a) {
      memory[a] = static_cast<std::uint8_t>((a * 7) ^ (a >> 8));
    }
  }

  static kcpc::Regs regs() {
    kcpc::Regs g;
    g.af = 0x0102;
    g.bc = 0x0304;
    g.de = 0x0506;
    g.hl = 0x0708;
    g.ix = 0x090A;
    g.iy = 0x0B0C;
    g.sp = 0x0D0E;
    g.pc = 0x0F10;
    g.af_alt = 0x1112;
    g.bc_alt = 0x1314;
    g.de_alt = 0x1516;
    g.hl_alt = 0x1718;
    g.i = 0x19;
    g.r = 0x1A;
    g.iff1 = 1;
    g.iff2 = 0;
    g.im = 2;
    g.halt = 1;
    return g;
  }

  void attach(kcpc::ServerConfig& c) {
    c.regs_get = [this](kcpc::Stamp& stamp, kcpc::Regs& out) {
      if (refuse != Status::kOk) return refuse.load();
      stamp = {77, true};
      out = regs();
      return Status::kOk;
    };
    c.mem_info = [this](kcpc::MemInfo& info) {
      if (refuse != Status::kOk) return refuse.load();
      info.ram_bytes = kSize;
      info.ram_config = 0xC4;
      info.rom_config = 0x89;
      info.upper_rom = 7;
      info.rom_slots = 0x80;
      info.stamp = {78, false};
      return Status::kOk;
    };
    c.mem_read = [this](const kcpc::MemReadRequest& request, kcpc::Stamp& stamp,
                        std::uint8_t* dst) {
      std::scoped_lock const lock(mutex);
      last_ = request;
      mem_reads.fetch_add(1);
      if (refuse != Status::kOk) return refuse.load();
      if (!kcpc::mem_range_ok(request.addr, request.len, kSize)) {
        return Status::kOutOfRange;
      }
      std::copy_n(memory.begin() + request.addr, request.len, dst);
      stamp = {79, false};
      return Status::kOk;
    };
  }

  std::vector<std::uint8_t> memory;
  std::atomic<Status> refuse{Status::kOk};
  std::atomic<int> mem_reads{0};
  mutable std::mutex mutex;
  kcpc::MemReadRequest last() const {
    std::scoped_lock const lock(mutex);
    return last_;
  }

 private:
  kcpc::MemReadRequest last_;
};

// A reply on a socket does not synchronize C++ memory. Take the same
// lock as the server callback to copy its record, including strings and
// vectors. Never hold it while waiting for the server to reply.
//
// A machine that can be written: it records what the server handed it.
struct FakeWrites {
  void attach(kcpc::ServerConfig& c) {
    c.regs_set = [this](std::uint32_t mask, const kcpc::Regs& values,
                        kcpc::Stamp& stamp, kcpc::Regs& after) {
      std::scoped_lock const lock(mutex);
      regs_sets.fetch_add(1);
      if (refuse != Status::kOk) return refuse.load();
      last_.mask = mask;
      last_.regs = values;
      stamp = {90, true};
      after = FakeReads::regs();
      after.hl = values.hl;
      return Status::kOk;
    };
    c.mem_write = [this](const kcpc::MemWriteRequest& request,
                         const std::uint8_t* data, std::size_t len,
                         kcpc::Stamp& stamp) {
      std::scoped_lock const lock(mutex);
      mem_writes.fetch_add(1);
      if (refuse != Status::kOk) return refuse.load();
      if (!kcpc::mem_range_ok(request.addr, static_cast<std::uint32_t>(len),
                              FakeReads::kSize)) {
        return Status::kOutOfRange;
      }
      last_.write = request;
      last_.written.assign(data, data + len);
      stamp = {91, false};
      return Status::kOk;
    };
  }

  std::atomic<Status> refuse{Status::kOk};
  std::atomic<int> regs_sets{0};
  std::atomic<int> mem_writes{0};
  mutable std::mutex mutex;
  struct Record {
    std::uint32_t mask = 0;
    kcpc::Regs regs;
    kcpc::MemWriteRequest write;
    std::vector<std::uint8_t> written;
  };
  Record last() const {
    std::scoped_lock const lock(mutex);
    return last_;
  }

 private:
  Record last_{};
};

// Run control that records what the server handed it. A request can be made
// to post an event that names it before it returns, as the real machine does
// under the pause mutex.
struct FakeRun {
  void attach(kcpc::ServerConfig& c, kcpc::Server& server) {
    c.run_state = [this](kcpc::Stamp& stamp, bool& walk_active) {
      if (refuse_run_state.exchange(false)) return Status::kBusy;
      stamp = {55, paused.load()};
      walk_active = walking.load();
      return Status::kOk;
    };
    c.pause = [this, &server](const kcpc::Cause& cause, kcpc::Stamp& stamp) {
      {
        std::scoped_lock const lock(mutex);
        last_.cause = cause;
        pauses.fetch_add(1);
      }
      if (refuse != Status::kOk) return refuse.load();
      paused = true;
      if (post_from_request) {
        kcpc::Event e;
        e.opcode = Opcode::kEvtStopped;
        e.frame = 56;
        e.reason = static_cast<std::uint8_t>(kcpc::StopReason::kPaused);
        e.pc = 0x1234;
        e.cause_client = cause.client;
        e.cause_request = cause.request;
        server.post(e);
        // The test's handshake with the fan-out thread: the reply waits
        // here until the test knows the event reached the connection, so
        // the order the server keeps is what is tested, never a race.
        if (after_post) after_post();
      }
      stamp = {56, true};
      return Status::kOk;
    };
    c.run = [this](const kcpc::Cause& cause, kcpc::Stamp& stamp) {
      note_run(cause);
      if (refuse != Status::kOk) return refuse.load();
      paused = false;
      stamp = {57, false};
      return Status::kOk;
    };
    c.reset = [this](const kcpc::Cause& cause, bool stay_paused,
                     kcpc::Stamp& stamp) {
      std::scoped_lock const lock(mutex);
      resets.fetch_add(1);
      last_.cause = cause;
      last_.stay_paused = stay_paused;
      if (refuse != Status::kOk) return refuse.load();
      stamp = {58, stay_paused};
      return Status::kOk;
    };
    c.step = [this](const kcpc::Cause& cause, const kcpc::StepRequest& step) {
      std::scoped_lock const lock(mutex);
      steps.fetch_add(1);
      last_.cause = cause;
      last_.step = step;
      return refuse.load();
    };
  }

  std::atomic<Status> refuse{Status::kOk};
  std::atomic<bool> refuse_run_state{false};  // the next RUN_STATE, once
  std::atomic<bool> paused{false};
  std::atomic<bool> walking{false};
  std::atomic<bool> post_from_request{false};
  // Called by `pause` after it posted its stop (post_from_request), on the
  // controller's reader thread, before the reply exists. Set before the
  // request.
  std::function<void()> after_post;
  std::atomic<int> pauses{0};
  std::atomic<int> runs{0};
  std::atomic<int> resets{0};
  std::atomic<int> steps{0};
  void note_run(const kcpc::Cause& cause) {
    std::scoped_lock const lock(mutex);
    last_.cause = cause;
    runs.fetch_add(1);
  }
  mutable std::mutex mutex;
  struct Record {
    kcpc::Cause cause;
    bool stay_paused = false;
    kcpc::StepRequest step;
  };
  Record last() const {
    std::scoped_lock const lock(mutex);
    return last_;
  }

 private:
  Record last_{};
};

// The breakpoint lists of a machine that records what the server handed it.
// An edit posts EVT_BREAKPOINTS_CHANGED naming the request before it
// returns, as the real lists do from under their lock.
struct FakeBreakpoints {
  void attach(kcpc::ServerConfig& c, kcpc::Server& server) {
    c.bp_list = [this](std::uint64_t& out, std::vector<kcpc::BpEntry>& list) {
      std::scoped_lock const lock(mutex);
      lists.fetch_add(1);
      out = generation;
      list = entries;
      return Status::kOk;
    };
    c.bp_add = [this, &server](const kcpc::Cause& cause,
                               const kcpc::BpEntry& entry, std::uint64_t& out,
                               std::string& message) {
      std::scoped_lock const lock(mutex);
      adds.fetch_add(1);
      last_.cause = cause;
      last_.entry = entry;
      if (refuse != Status::kOk) {
        message = refusal;
        return refuse.load();
      }
      // Put, as the core's z80_bp_put(): the entry of that name (kind and
      // address; an I/O one by its mask too) is replaced.
      auto const same = [&entry](const kcpc::BpEntry& e) {
        return e.kind == entry.kind && e.addr == entry.addr &&
               (entry.kind != static_cast<std::uint8_t>(kcpc::BpKind::kIo) ||
                e.len_or_mask == entry.len_or_mask);
      };
      entries.erase(std::remove_if(entries.begin(), entries.end(), same),
                    entries.end());
      entries.push_back(entry);
      changed(server, cause, out);
      return Status::kOk;
    };
    c.bp_del = [this, &server](const kcpc::Cause& cause,
                               const kcpc::BpDelRequest& del,
                               std::uint64_t& out) {
      std::scoped_lock const lock(mutex);
      dels.fetch_add(1);
      last_.cause = cause;
      last_.del = del;
      if (refuse != Status::kOk) return refuse.load();
      // The entry of that name goes, as on the core (an I/O entry is named
      // by its mask too).
      // Every entry of that name goes, as on the core; none there is
      // NOT_FOUND, with no new generation and no event (z80_bp_remove()).
      std::size_t const before = entries.size();
      entries.erase(
          std::remove_if(entries.begin(), entries.end(),
                         [&del](const kcpc::BpEntry& e) {
                           return e.kind == del.kind && e.addr == del.addr &&
                                  (del.kind != static_cast<std::uint8_t>(
                                                   kcpc::BpKind::kIo) ||
                                   e.len_or_mask == del.len_or_mask);
                         }),
          entries.end());
      if (entries.size() == before) {
        out = generation;
        return Status::kNotFound;
      }
      changed(server, cause, out);
      return Status::kOk;
    };
    c.bp_clear = [this, &server](const kcpc::Cause& cause, std::uint8_t kind,
                                 std::uint64_t& out) {
      std::scoped_lock const lock(mutex);
      clears.fetch_add(1);
      last_.cause = cause;
      last_.clear_kind = kind;
      if (kind == kcpc::kBpKindAll) {
        entries.clear();
      } else {
        entries.erase(std::remove_if(entries.begin(), entries.end(),
                                     [kind](const kcpc::BpEntry& e) {
                                       return e.kind == kind;
                                     }),
                      entries.end());
      }
      changed(server, cause, out);
      return Status::kOk;
    };
  }

  void changed(kcpc::Server& server, const kcpc::Cause& cause,
               std::uint64_t& out) {
    out = ++generation;
    if (!post_events) return;  // the test posts the event itself
    kcpc::Event e;
    e.opcode = Opcode::kEvtBreakpointsChanged;
    e.generation = out;
    e.cause_client = cause.client;
    e.cause_request = cause.request;
    server.post(e);
  }

  std::atomic<Status> refuse{Status::kOk};
  std::string refusal;
  std::atomic<bool> post_events{true};
  std::atomic<int> lists{0};
  std::atomic<int> adds{0};
  std::atomic<int> dels{0};
  std::atomic<int> clears{0};
  void set_entries(const std::vector<kcpc::BpEntry>& initial) {
    std::scoped_lock const lock(mutex);
    entries = initial;
  }

  std::atomic<std::uint64_t> generation{40};
  std::vector<kcpc::BpEntry> entries;
  mutable std::mutex mutex;
  struct Record {
    kcpc::Cause cause;
    kcpc::BpEntry entry;
    kcpc::BpDelRequest del;
    std::uint8_t clear_kind = 0;
  };
  Record last() const {
    std::scoped_lock const lock(mutex);
    return last_;
  }

 private:
  Record last_{};
};

// A keyboard matrix, a typing queue and a mouse, and a record of what the
// server did to them. The callbacks come from several reader threads (a key
// is released by whichever thread took control away), so everything is read
// and written under one mutex.
struct FakeInput {
  FakeInput() { matrix.fill(0xFF); }

  void attach(kcpc::ServerConfig& c) {
    c.key = [this](std::uint8_t row, std::uint8_t bit, bool down) {
      if (before_key) before_key();
      std::scoped_lock const lock(mutex);
      (down ? presses : releases) += 1;
      log.push_back("K" + std::to_string(row) + "." + std::to_string(bit) +
                    (down ? "d" : "u"));
      auto const mask = static_cast<std::uint8_t>(1U << bit);
      if (down) {
        matrix[row] &= static_cast<std::uint8_t>(~mask);
      } else {
        matrix[row] |= mask;
      }
      return Status::kOk;
    };
    c.keys_release = [this] {
      std::scoped_lock const lock(mutex);
      release_alls += 1;
      log.emplace_back("R");
      matrix.fill(0xFF);
      return Status::kOk;
    };
    c.text_release = [this] {
      std::scoped_lock const lock(mutex);
      text_releases += 1;
    };
    c.text = [this](const std::string& text, bool replace,
                    std::uint32_t& pending, std::string& message) {
      if (before_text) before_text();
      std::scoped_lock const lock(mutex);
      if (text.find("~NOPE~") != std::string::npos) {
        message = "unknown key: NOPE";
        return Status::kBadPayload;
      }
      if (replace) typed.clear();
      typed += text;
      log.push_back("T" + text);
      pending = static_cast<std::uint32_t>(typed.size());
      return Status::kOk;
    };
    c.mouse = [this](int dx, int dy, bool set_buttons, std::uint8_t buttons) {
      std::scoped_lock const lock(mutex);
      mouse_calls += 1;
      if (!mouse_fitted) return Status::kNotPresent;
      mouse_x += dx;
      mouse_y += dy;
      if (set_buttons) mouse_buttons = buttons;
      return Status::kOk;
    };
    c.input_state = [this](kcpc::KeyMatrix& rows) {
      std::scoped_lock const lock(mutex);
      rows = matrix;
      return Status::kOk;
    };
    c.gun = [this](bool aim, std::uint16_t x, std::uint16_t y, bool set_trigger,
                   bool pulled) {
      std::scoped_lock const lock(mutex);
      gun_calls += 1;
      if (!gun_fitted) return Status::kNotPresent;
      if (aim) {
        gun_x = x;
        gun_y = y;
      }
      if (set_trigger) gun_pulled = pulled;
      return Status::kOk;
    };
  }

  std::uint8_t row(std::size_t index) {
    std::scoped_lock const lock(mutex);
    return matrix[index];
  }
  // A key some other source holds down: the text IPC, the user's keyboard.
  void press_from_elsewhere(std::uint8_t row_index, std::uint8_t bit) {
    std::scoped_lock const lock(mutex);
    matrix[row_index] &= static_cast<std::uint8_t>(~(1U << bit));
  }
  int count(int FakeInput::* counter) {
    std::scoped_lock const lock(mutex);
    return this->*counter;
  }
  std::uint8_t buttons() {
    std::scoped_lock const lock(mutex);
    return mouse_buttons;
  }
  bool pulled() {
    std::scoped_lock const lock(mutex);
    return gun_pulled;
  }
  std::vector<std::string> events() {
    std::scoped_lock const lock(mutex);
    return log;
  }

  std::mutex mutex;
  kcpc::KeyMatrix matrix{};  // the matrix's polarity: a clear bit is down
  int presses = 0;
  int releases = 0;
  int release_alls = 0;
  int text_releases = 0;
  int mouse_calls = 0;
  std::string typed;
  bool mouse_fitted = true;
  int mouse_x = 0;
  int mouse_y = 0;
  std::uint8_t mouse_buttons = 0;
  int gun_calls = 0;
  bool gun_fitted = true;
  int gun_x = -1;
  int gun_y = -1;
  bool gun_pulled = false;
  // KEY ("K<row>.<bit>d" or "u"), KEYS_RELEASE ("R") and TEXT ("T<text>"),
  // in the order the server made them.
  std::vector<std::string> log;
  // Called by KEY before it takes the mutex, on the server's reader thread:
  // a test holds the session's sends back with it.
  std::function<void()> before_key;
  // The same for TEXT: holds the session in a request that takes no key
  // lock on the server, so control can change hands meanwhile.
  std::function<void()> before_text;
};

// A machine with chips, a symbol table and a frame. The table posts
// EVT_SYMBOLS_CHANGED for every change, as the real one does.
struct FakeDevtools {
  void attach(kcpc::ServerConfig& c, kcpc::Server& server) {
    c.scope_read = [](const kcpc::ScopeRequest& q, kcpc::ScopeReply& s) {
      if (q.kind == kcpc::Scope::kPsg) {
        s.wave = {31};
        s.end = 1;
      } else {
        s.deck.blocks = 1;
        s.deck.block = 1;  // Playback reached the end.
        s.offsets = {0};
      }
      return Status::kOk;
    };
    c.chip_get = [this](kcpc::ChipState& state) {
      std::scoped_lock const lock(mutex);
      chip_calls += 1;
      auto const chip = static_cast<kcpc::Chip>(state.chip);
      if (chip == kcpc::Chip::kAsic && !has_asic) return Status::kNotPresent;
      std::uint8_t const asked = state.chip;
      state = chips;
      state.chip = asked;
      state.stamp.frame = 77;
      state.stamp.paused = true;
      return chip_status;
    };
    c.sym_list = [this](std::uint64_t& generation,
                        std::vector<kcpc::Symbol>& out) {
      std::scoped_lock const lock(mutex);
      sym_lists += 1;
      generation = sym_generation;
      out = symbols;
      return Status::kOk;
    };
    c.sym_add = [this, &server](const kcpc::Cause& cause,
                                const kcpc::Symbol& symbol,
                                std::uint64_t& generation) {
      std::scoped_lock const lock(mutex);
      if (sym_refuse != Status::kOk) return sym_refuse;
      symbols.push_back(symbol);
      generation = changed(server, cause);
      return Status::kOk;
    };
    c.sym_del = [this, &server](const kcpc::Cause& cause,
                                const std::string& name,
                                std::uint64_t& generation) {
      std::scoped_lock const lock(mutex);
      for (auto it = symbols.begin(); it != symbols.end(); ++it) {
        if (it->name != name) continue;
        symbols.erase(it);
        generation = changed(server, cause);
        return Status::kOk;
      }
      return Status::kNotFound;
    };
    c.sym_load = [this, &server](
                     const kcpc::Cause& cause, const std::string& path,
                     std::uint64_t& generation, std::uint32_t& loaded,
                     std::string& /*message*/) {
      std::scoped_lock const lock(mutex);
      last_load_path = path;
      // "game.sym", in whatever directory the client named.
      std::string const file = "game.sym";
      if (path.size() < file.size() ||
          path.compare(path.size() - file.size(), file.size(), file) != 0) {
        return Status::kNotFound;
      }
      symbols.push_back(kcpc::Symbol{0xC000, "rom_entry"});
      symbols.push_back(kcpc::Symbol{0xC003, "rom_name"});
      loaded = 2;
      generation = changed(server, cause);
      return Status::kOk;
    };
    c.fb_info = [this](kcpc::FbInfo& info) {
      info.width = 768;
      info.height = 272;
      info.stride = 2304;
      if (fb_ring) {  // as a core whose frame ring runs
        info.transport = kcpc::kFbTransportShm;
        info.fb_seq = fb_seq.load();
        info.shm_name = "/kcpc-fb-4242";
      }
      return Status::kOk;
    };
    c.media_state = [this](std::uint8_t slot, kcpc::MediaNote& note) {
      std::scoped_lock const lock(mutex);
      media_asked.push_back(slot);
      if (slot == 0) {
        note.present = true;
        note.path = "/discs/game.dsk";
      }
    };
  }

  // Under `mutex`. One change of the table: a new generation, and the event.
  std::uint64_t changed(kcpc::Server& server, const kcpc::Cause& cause) {
    sym_generation += 1;
    kcpc::Event event;
    event.opcode = Opcode::kEvtSymbolsChanged;
    event.generation = sym_generation;
    event.cause_client = cause.client;
    event.cause_request = cause.request;
    server.post(event);
    return sym_generation;
  }

  std::mutex mutex;
  int chip_calls = 0;
  bool has_asic = true;
  Status chip_status = Status::kOk;
  kcpc::ChipState chips;
  std::uint64_t sym_generation = 10;
  std::vector<kcpc::Symbol> symbols;
  std::string last_load_path;       // SYM_LOAD's
  int sym_lists = 0;                // SYM_LISTs answered
  Status sym_refuse = Status::kOk;  // SYM_ADD answers this when not kOk
  std::vector<std::uint8_t> media_asked;
  // FB_INFO: whether the frame ring runs, and its latest frame.
  std::atomic<bool> fb_ring{true};
  std::atomic<std::uint64_t> fb_seq{0};
};

// A machine with two drives, a deck, snapshots and one setting. A change of
// a slot and a rebuild post their events named after the request, as the
// real machine's side does.
struct FakeMedia {
  void attach(kcpc::ServerConfig& c, kcpc::Server& server) {
    c.media_insert = [this, &server](const kcpc::Cause& cause,
                                     const kcpc::MediaInsertRequest& insert,
                                     std::uint64_t& generation,
                                     std::string& message) {
      std::scoped_lock const lock(mutex);
      calls += 1;
      if (insert.path == "missing.dsk") return Status::kNotFound;
      if (insert.path == "junk.dsk") {
        message = "this slot takes .dsk.ipf.raw";
        return Status::kBadPayload;
      }
      path[insert.slot] = insert.path;
      generation = changed(server, insert.slot, cause);
      return Status::kOk;
    };
    c.media_eject = [this, &server](const kcpc::Cause& cause, std::uint8_t slot,
                                    kcpc::MediaEjected& ejected,
                                    std::string& /*message*/) {
      std::scoped_lock const lock(mutex);
      calls += 1;
      ejected.saved_as = path[slot] + ".saved";
      ejected.flags = kcpc::kMediaEjectUnsaved;
      path[slot].clear();
      ejected.generation = changed(server, slot, cause);
      return Status::kOk;
    };
    c.media_info = [this](kcpc::MediaInfo& info) {
      std::scoped_lock const lock(mutex);
      info.present = path[info.slot].empty() ? 0 : 1;
      info.flags = kcpc::kMediaFlagUnsaved;
      info.generation = generations[info.slot];
      info.path = path[info.slot];
      info.tape = tape;
      if (info.slot == static_cast<std::uint8_t>(kcpc::MediaSlot::kCartridge))
        info.cart = kcpc::CartridgeState{1, 96, 0};
      // The server keeps the slot that was asked for.
      info.slot = 0xEE;
      return Status::kOk;
    };
    c.tape_control = [this](const kcpc::TapeControlRequest& control,
                            kcpc::TapeState& out) {
      std::scoped_lock const lock(mutex);
      calls += 1;
      if (path[2].empty()) return Status::kNotPresent;
      if (control.action ==
          static_cast<std::uint8_t>(kcpc::TapeAction::kSeek)) {
        if (control.block >= tape.blocks) return Status::kOutOfRange;
        tape.block = control.block;
      }
      tape.playing =
          control.action == static_cast<std::uint8_t>(kcpc::TapeAction::kPlay);
      out = tape;
      return Status::kOk;
    };
    c.snapshot_save = [this](const std::string& file, kcpc::Stamp& stamp,
                             std::string& message) {
      std::scoped_lock const lock(mutex);
      calls += 1;
      if (file == "/nowhere/state.sna") {
        message = "no such directory";
        return Status::kNotFound;
      }
      saved = file;
      stamp.frame = 500;
      stamp.paused = true;
      return Status::kOk;
    };
    c.snapshot_load = [this, &server](const kcpc::Cause& cause,
                                      const kcpc::SnapshotLoadRequest& load,
                                      kcpc::Stamp& stamp,
                                      std::string& /*message*/) {
      std::scoped_lock const lock(mutex);
      calls += 1;
      if (load.path != "state.sna") return Status::kBadPayload;
      loaded_flags = load.flags;
      stamp.frame = 501;
      stamp.paused = (load.flags & kcpc::kSnapshotFlagStayPaused) != 0;
      kcpc::Event event;
      event.opcode = Opcode::kEvtReset;
      event.frame = 501;
      event.cause_client = cause.client;
      event.cause_request = cause.request;
      server.post(event);
      return Status::kOk;
    };
    c.config_get = [this](const std::string& key, kcpc::ConfigValue& value) {
      std::scoped_lock const lock(mutex);
      if (key == "fullscreen") return Status::kNotPresent;
      if (key != "model") return Status::kNotFound;
      value.value = std::to_string(model);
      value.has_pending = staged != model;
      value.pending = std::to_string(staged);
      return Status::kOk;
    };
    c.config_set = [this](const std::string& key, const std::string& value,
                          kcpc::ConfigEffect& effect, std::string& message) {
      std::scoped_lock const lock(mutex);
      calls += 1;
      if (key != "model") return Status::kNotFound;
      if (value.size() != 1 || value[0] < '0' || value[0] > '3') {
        message = "model must be 0-3";
        return Status::kBadPayload;
      }
      staged = value[0] - '0';
      effect = kcpc::ConfigEffect::kStaged;
      return Status::kOk;
    };
    c.config_apply = [this, &server](const kcpc::Cause& cause,
                                     kcpc::Stamp& stamp, std::string& message) {
      std::scoped_lock const lock(mutex);
      calls += 1;
      if (apply_status != Status::kOk) {
        message = "the machine could not be rebuilt (code 7)";
        return apply_status;
      }
      model = staged;
      kcpc::Event event;
      event.opcode = Opcode::kEvtMachineChanged;
      event.machine.model = static_cast<std::uint8_t>(model);
      event.cause_client = cause.client;
      event.cause_request = cause.request;
      server.post(event);
      stamp.frame = 900;
      return Status::kOk;
    };
  }

  // Under `mutex`.
  std::uint64_t changed(kcpc::Server& server, std::uint8_t slot,
                        const kcpc::Cause& cause) {
    generations[slot] += 1;
    kcpc::Event event;
    event.opcode = Opcode::kEvtMediaChanged;
    event.slot = slot;
    event.generation = generations[slot];
    event.cause_client = cause.client;
    event.cause_request = cause.request;
    server.post(event);
    return generations[slot];
  }

  std::mutex mutex;
  int calls = 0;  // requests that reached a callback that changes something
  std::string path[kcpc::kMediaSlots];
  std::uint64_t generations[kcpc::kMediaSlots] = {20, 30, 40, 50};
  kcpc::TapeState tape{0, 1, 0, 3};
  std::string saved;
  std::uint8_t loaded_flags = 0xFF;
  int model = 2;
  int staged = 2;
  Status apply_status = Status::kOk;
};

}  // namespace kcpc_fake
