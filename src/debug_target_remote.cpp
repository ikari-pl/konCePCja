#include "debug_target_remote.h"

#include <algorithm>
#include <cstdio>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <utility>

namespace remote {

namespace {

constexpr std::uint32_t kSpaceSize = 0x10000;
// Ranges of one view less than this far apart are read as one.
constexpr std::uint32_t kMergeGap = 64;
// At most this many MEM_READs per view and refresh.
constexpr std::size_t kMaxRangesPerView = 8;
// A text IPC fetch's ranges count this long after it asked.
constexpr int kIpcInterestTtlMs = 2000;
// Tickets answered and not waited for are forgotten beyond this many.
constexpr std::size_t kMaxDone = 64;

std::uint32_t resolve(const dbg::Interest& in, const kcpc::Regs& regs) {
  int base = in.offset;
  if (in.anchor == dbg::Anchor::kPc) base += regs.pc;
  if (in.anchor == dbg::Anchor::kSp) base += regs.sp;
  return static_cast<std::uint32_t>(base) & 0xFFFFU;
}

int view_index(dbg::View view) { return static_cast<int>(view); }

std::uint8_t space_of(dbg::View view) {
  return static_cast<std::uint8_t>(
      view == dbg::View::kCpu ? kcpc::MemSpace::kCpu : kcpc::MemSpace::kCpuRam);
}

std::string refusal_text(const kcpc::Result& r) {
  switch (r.outcome) {
    case kcpc::Outcome::kClosed:
      return "not connected to the core";
    case kcpc::Outcome::kTimeout:
      return "the core did not answer";
    case kcpc::Outcome::kBadReply:
      return "the core's answer was short";
    case kcpc::Outcome::kReplied:
      break;
  }
  switch (r.status) {
    case kcpc::Status::kNotController:
      return "another client controls the core";
    case kcpc::Status::kBusy:
      return "the core is busy (a step is under way)";
    case kcpc::Status::kLimitReached:
      return "no breakpoint comparator is free for the step";
    default:
      break;
  }
  if (!r.message.empty()) return r.message;
  return "refused (status " + std::to_string(static_cast<int>(r.status)) + ")";
}

void copy_regs(const kcpc::Regs& g, t_z80regs& z) {
  z.AF.d = g.af;
  z.BC.d = g.bc;
  z.DE.d = g.de;
  z.HL.d = g.hl;
  z.IX.d = g.ix;
  z.IY.d = g.iy;
  z.SP.d = g.sp;
  z.PC.d = g.pc;
  z.AFx.d = g.af_alt;
  z.BCx.d = g.bc_alt;
  z.DEx.d = g.de_alt;
  z.HLx.d = g.hl_alt;
  z.I = g.i;
  z.R = g.r;
  z.IFF1 = g.iff1;
  z.IFF2 = g.iff2;
  z.IM = g.im;
  z.HALT = g.halt;
}

byte read_snapshot(const void* context, word addr) {
  const auto* snapshot = static_cast<const DebugSnapshot*>(context);
  return snapshot == nullptr ? 0 : snapshot->at(dbg::View::kCpu, addr);
}

}  // namespace

bool DebugSnapshot::has(dbg::View view, std::uint16_t addr,
                        std::uint32_t len) const {
  const std::vector<std::uint8_t>& bits = known[view_index(view)];
  if (len == 0) return true;
  if (bits.empty()) return false;
  len = std::min(len, kSpaceSize);
  for (std::uint32_t i = 0; i < len; ++i) {
    std::uint32_t const a = (addr + i) & 0xFFFFU;
    if ((bits[a >> 3] & (1U << (a & 7))) == 0) return false;
  }
  return true;
}

std::uint8_t DebugSnapshot::at(dbg::View view, std::uint16_t addr) const {
  const std::vector<std::uint8_t>& mem = bytes[view_index(view)];
  return mem.empty() ? 0 : mem[addr];
}

bool DebugSnapshot::covers(const std::vector<dbg::Interest>& interests) const {
  for (const dbg::Interest& in : interests) {
    if (in.anchor != dbg::Anchor::kAbsolute && !have_regs) return false;
    if (!has(in.view, static_cast<std::uint16_t>(resolve(in, regs)), in.len)) {
      return false;
    }
  }
  return true;
}

// Declared in debug_target_remote.h; the tests call it.
// NOLINTNEXTLINE(misc-use-internal-linkage)
std::vector<DebugRange> debug_plan_ranges(
    const std::vector<dbg::Interest>& interests, const kcpc::Regs& regs,
    std::uint32_t gap, std::size_t max_per_view) {
  std::vector<DebugRange> out;
  for (int v = 0; v < dbg::kViewCount; ++v) {
    auto const view = static_cast<dbg::View>(v);
    std::vector<std::pair<std::uint32_t, std::uint32_t>> spans;  // [from, to)
    for (const dbg::Interest& in : interests) {
      if (in.view != view || in.len == 0) continue;
      std::uint32_t const len = std::min(in.len, kSpaceSize);
      std::uint32_t const from = resolve(in, regs);
      std::uint32_t const to = from + len;
      if (to <= kSpaceSize) {
        spans.emplace_back(from, to);
      } else {
        spans.emplace_back(from, kSpaceSize);
        spans.emplace_back(0, to - kSpaceSize);
      }
    }
    if (spans.empty()) continue;
    std::sort(spans.begin(), spans.end());
    std::vector<std::pair<std::uint32_t, std::uint32_t>> merged;
    for (const auto& span : spans) {
      if (!merged.empty() && span.first <= merged.back().second + gap) {
        merged.back().second = std::max(merged.back().second, span.second);
      } else {
        merged.push_back(span);
      }
    }
    // Too many: join the two neighbours closest together until few enough.
    while (merged.size() > std::max<std::size_t>(max_per_view, 1)) {
      std::size_t best = 0;
      for (std::size_t i = 1; i + 1 < merged.size(); ++i) {
        if (merged[i + 1].first - merged[i].second <
            merged[best + 1].first - merged[best].second) {
          best = i;
        }
      }
      merged[best].second = merged[best + 1].second;
      merged.erase(merged.begin() + static_cast<std::ptrdiff_t>(best) + 1);
    }
    for (const auto& span : merged) {
      out.push_back({view, span.first, span.second - span.first});
    }
  }
  return out;
}

DisassembledLine debug_disassemble(const DebugSnapshot& snapshot, word addr) {
  // disassemble_one() fills it in.
  // NOLINTNEXTLINE(misc-const-correctness)
  DisassembledCode code;
  std::vector<dword> entry_points;
  return disassemble_one(addr, code, entry_points, read_snapshot, &snapshot);
}

DebugTarget::DebugTarget(Session& session, DebugTiming timing)
    : session_(session), timing_(timing) {}

void DebugTarget::set_notify(std::function<void(const std::string&)> notify) {
  notify_ = std::move(notify);
}

// ---------------------------------------------------------------------------
// The render thread
// ---------------------------------------------------------------------------

void DebugTarget::begin_frame() {
  Clock::time_point const now = Clock::now();
  std::shared_ptr<const DebugSnapshot> snap;
  bool connected = false;
  {
    std::scoped_lock const lock(mutex_);
    snap = published_;
    connected = connected_;
  }
  // What the windows showed last frame, handed to the cache. A range it
  // lacks is fetched now, not at the next poll (a stopped core polls not
  // at all).
  bool const lacking = connected && !frame_interests_.empty() &&
                       (!snap || !snap->covers(frame_interests_));
  bool wake = false;
  {
    std::scoped_lock const lock(mutex_);
    window_interests_.swap(frame_interests_);
    window_time_ = now;
    if (lacking && !wanted_) {
      wanted_ = true;
      wake = true;
    }
  }
  frame_interests_.clear();
  if (wake) session_.wake();
  if (snap != nullptr && snap->generation != frame_gen_) {
    frame_gen_ = snap->generation;
    frame_snap_ = snap;
    // A new refresh replaces what an edit left in the fields: the core has
    // answered it by now, so the refresh shows its result.
    if (snap->have_regs) copy_regs(snap->regs, frame_regs_);
  }
  frame_status_ = session_.status();
}

bool DebugTarget::has_state(const char*& why) const {
  if (frame_status_.link != Link::kConnected) {
    why = "Not connected to the core";
    return false;
  }
  if (frame_snap_ == nullptr || !frame_snap_->have_regs) {
    why = "Reading the core...";
    return false;
  }
  why = nullptr;
  return true;
}

bool DebugTarget::can_control(const char*& why) const {
  if (frame_status_.link != Link::kConnected) {
    why = "Not connected to the core";
    return false;
  }
  if (!frame_status_.is_controller()) {
    why =
        "Another client controls the core: take control (the topbar, or "
        "'remote take') to step or edit it";
    return false;
  }
  why = nullptr;
  return true;
}

bool DebugTarget::regs_editable() const {
  const char* why = nullptr;
  return frame_status_.paused && can_control(why) && frame_snap_ != nullptr &&
         frame_snap_->have_regs;
}

const char* DebugTarget::regs_locked_hint() const {
  const char* why = nullptr;
  if (!can_control(why)) return "(another client controls the core)";
  return "(pause to edit registers)";
}

void DebugTarget::commit_regs() {
  if (frame_snap_ == nullptr || !frame_snap_->have_regs) return;
  const kcpc::Regs& was = frame_snap_->regs;
  kcpc::RegsSetRequest request;
  request.regs = was;
  struct Field {
    std::uint16_t now;
    std::uint16_t* wire;
  };
  const Field fields[] = {
      {frame_regs_.AF.w.l, &request.regs.af},
      {frame_regs_.BC.w.l, &request.regs.bc},
      {frame_regs_.DE.w.l, &request.regs.de},
      {frame_regs_.HL.w.l, &request.regs.hl},
      {frame_regs_.IX.w.l, &request.regs.ix},
      {frame_regs_.IY.w.l, &request.regs.iy},
      {frame_regs_.SP.w.l, &request.regs.sp},
      {frame_regs_.PC.w.l, &request.regs.pc},
      {frame_regs_.AFx.w.l, &request.regs.af_alt},
      {frame_regs_.BCx.w.l, &request.regs.bc_alt},
      {frame_regs_.DEx.w.l, &request.regs.de_alt},
      {frame_regs_.HLx.w.l, &request.regs.hl_alt},
  };
  // Bit N of the mask is the Nth field of the block (section 12).
  for (std::size_t bit = 0; bit < std::size(fields); ++bit) {
    if (fields[bit].now != *fields[bit].wire) {
      *fields[bit].wire = fields[bit].now;
      request.mask |= 1U << bit;
    }
  }
  if (frame_regs_.I != was.i) {
    request.regs.i = frame_regs_.I;
    request.mask |= 1U << 12;
  }
  if (frame_regs_.R != was.r) {
    request.regs.r = frame_regs_.R;
    request.mask |= 1U << 13;
  }
  if (request.mask == 0) return;
  Action action;
  action.kind = ActionKind::kRegsSet;
  action.regs = request;
  submit(action);
}

void DebugTarget::set_pc(word pc) {
  Action action;
  action.kind = ActionKind::kRegsSet;
  action.regs.mask = kcpc::kRegBitPc;
  action.regs.regs.pc = pc;
  submit(action);
}

bool DebugTarget::tstates(std::uint64_t& out) const {
  out = 0;
  return false;  // KCPC carries no T-state counter
}

void DebugTarget::want(const dbg::Interest& interest) {
  frame_interests_.push_back(interest);
}

byte DebugTarget::read(dbg::View view, word addr) const {
  return frame_snap_ == nullptr ? 0 : frame_snap_->at(view, addr);
}

bool DebugTarget::known(dbg::View view, word addr, std::uint32_t len) const {
  return frame_snap_ != nullptr && frame_snap_->has(view, addr, len);
}

bool DebugTarget::write(word addr, byte value) {
  submit_write(addr, value);
  return true;
}

bool DebugTarget::slot_in_rom(int slot) const {
  if (frame_snap_ == nullptr || !frame_snap_->have_info) return false;
  std::uint8_t const mode = frame_snap_->info.rom_config;
  if (slot == 0) return (mode & 0x04) == 0;  // lower ROM on
  if (slot == 3) return (mode & 0x08) == 0;  // upper ROM on
  return false;
}

byte DebugTarget::ram_config() const {
  return frame_snap_ != nullptr && frame_snap_->have_info
             ? frame_snap_->info.ram_config
             : 0;
}

byte DebugTarget::rom_config() const {
  return frame_snap_ != nullptr && frame_snap_->have_info
             ? frame_snap_->info.rom_config
             : 0;
}

byte DebugTarget::ram_bank() const {
  return ram_config() & 7;  // the banking field, as the bridge mirrors it
}

DisassembledLine DebugTarget::disassemble(dword addr, DisassembledCode& code,
                                          std::vector<dword>& entry_points) {
  return disassemble_one(addr, code, entry_points, read_snapshot,
                         frame_snap_.get());
}

bool DebugTarget::stopped() const { return frame_status_.paused; }

bool DebugTarget::step_running() const {
  return step_running_.load(std::memory_order_acquire);
}

void DebugTarget::poll_step_outcome() {
  std::deque<std::string> notes;
  {
    std::scoped_lock const lock(mutex_);
    notes.swap(notes_);
  }
  if (!notify_) return;
  for (const std::string& note : notes) notify_(note);
}

void DebugTarget::start_step(kcpc::StepMode mode, word addr, const char* what) {
  if (step_running_.exchange(true, std::memory_order_acq_rel)) return;
  Action action;
  action.kind = ActionKind::kStep;
  action.step.mode = static_cast<std::uint8_t>(mode);
  action.step.addr = addr;
  {
    std::scoped_lock const lock(mutex_);
    step_what_ = what;
    step_request_ = 0;
    step_sent_ = false;
    stops_since_send_.clear();
    step_outcome_.clear();
    if (!connected_) {
      finish_step_locked(0, "not connected to the core");
      return;
    }
    action.ticket = ++tickets_;
    actions_.push_back(action);
  }
  session_.wake();
}

void DebugTarget::step_in() { start_step(kcpc::StepMode::kIn, 0, "Step In"); }

void DebugTarget::step_over() {
  start_step(kcpc::StepMode::kOver, 0, "Step Over");
}

void DebugTarget::step_out() {
  start_step(kcpc::StepMode::kOut, 0, "Step Out");
}

void DebugTarget::run_to(word addr) {
  start_step(kcpc::StepMode::kTo, addr, "Run to here");
}

void DebugTarget::run_pause_toggle() { session_.post(Command::kTogglePause); }

void DebugTarget::run() { session_.post(Command::kRun); }

void DebugTarget::pause() { session_.post(Command::kPause); }

// ---------------------------------------------------------------------------
// The session thread and the reader thread
// ---------------------------------------------------------------------------

void DebugTarget::on_connected(kcpc::Client& client) {
  std::scoped_lock const lock(mutex_);
  connected_ = true;
  client_id_ = client.client_id();
  stale_ = true;  // whatever the last connection read is another moment's
  retry_after_ = {};
}

void DebugTarget::on_disconnected() {
  {
    std::scoped_lock const lock(mutex_);
    bool const nothing = !connected_ && actions_.empty() &&
                         !step_running_.load(std::memory_order_acquire) &&
                         (published_ == nullptr || !published_->have_regs);
    connected_ = false;
    client_id_ = 0;
    for (const Action& action : actions_) {
      if (action.kind != ActionKind::kStep) {
        done_.push_back({action.ticket, "not connected to the core"});
      }
    }
    actions_.clear();
    if (step_running_.load(std::memory_order_acquire)) {
      finish_step_locked(0, "the connection to the core ended");
    }
    cv_.notify_all();
    if (nothing) return;  // a retry that failed again: nothing to forget
  }
  publish_empty();
}

void DebugTarget::on_event(const kcpc::ClientEvent& event) {
  const kcpc::Event& e = event.event;
  std::scoped_lock const lock(mutex_);
  switch (e.opcode) {
    case kcpc::Opcode::kEvtStopped: {
      stale_ = true;  // live while stopped: refetch after every stop
      auto const reason = static_cast<kcpc::StopReason>(e.reason);
      if (reason == kcpc::StopReason::kBreakpoint ||
          reason == kcpc::StopReason::kWatchpoint ||
          reason == kcpc::StopReason::kIoBreakpoint) {
        breakpoint_stops_.fetch_add(1, std::memory_order_acq_rel);
      }
      if (!step_running_.load(std::memory_order_acquire) || !step_sent_) break;
      if (step_request_ == 0) {
        // The step's reply has not reached the session thread yet: it
        // matches the stop to its request when it does.
        stops_since_send_.push_back(
            {e.cause_client, e.cause_request, e.reason});
        break;
      }
      // A step ends in one stop that names it, or in somebody's pause (which
      // names the pause, and reaches the client that stepped as well).
      if ((e.cause_client == client_id_ && e.cause_request == step_request_) ||
          reason == kcpc::StopReason::kPaused) {
        finish_step_locked(e.reason, "");
      }
      break;
    }
    case kcpc::Opcode::kEvtReset:
      stale_ = true;
      break;
    case kcpc::Opcode::kEvtOverrun:
      // Events were lost: a stop among them, perhaps the step's.
      stale_ = true;
      if (step_running_.load(std::memory_order_acquire) && step_request_ != 0) {
        finish_step_locked(0, "");
      }
      break;
    default:
      break;
  }
}

void DebugTarget::finish_step_locked(std::uint8_t reason,
                                     const std::string& refusal) {
  std::string const what = step_what_;
  step_request_ = 0;
  step_sent_ = false;
  stops_since_send_.clear();
  if (!refusal.empty()) {
    step_outcome_ = what + ": " + refusal;
  } else if (reason ==
             static_cast<std::uint8_t>(kcpc::StopReason::kStepTimeout)) {
    step_outcome_ = what + " timed out";
  } else if (reason ==
             static_cast<std::uint8_t>(kcpc::StopReason::kStepStalled)) {
    step_outcome_ = what + ": this never returns";
  } else {
    step_outcome_.clear();
  }
  if (!step_outcome_.empty()) notes_.push_back(step_outcome_);
  step_running_.store(false, std::memory_order_release);
  cv_.notify_all();
}

std::vector<dbg::Interest> DebugTarget::interests_locked(
    Clock::time_point now) const {
  std::vector<dbg::Interest> out;
  if (now - window_time_ < std::chrono::milliseconds(timing_.interest_ttl_ms)) {
    out = window_interests_;
  }
  if (now - ipc_time_ < std::chrono::milliseconds(kIpcInterestTtlMs)) {
    out.insert(out.end(), ipc_interests_.begin(), ipc_interests_.end());
  }
  return out;
}

int DebugTarget::service(kcpc::Client& client) {
  while (true) {
    // Taken off the queue under the lock below.
    // NOLINTNEXTLINE(misc-const-correctness)
    Action action;
    {
      std::scoped_lock const lock(mutex_);
      if (actions_.empty()) break;
      action = actions_.front();
      actions_.pop_front();
    }
    run_action(client, action);
  }

  Clock::time_point const now = Clock::now();
  {
    std::scoped_lock const lock(mutex_);
    if (step_running_.load(std::memory_order_acquire) && step_request_ != 0 &&
        now >= step_deadline_) {
      finish_step_locked(0, "the core never said how it ended");
    }
    // Nothing on screen: nothing to fetch, whatever is stale.
    bool const forced =
        asked_ > (published_ != nullptr ? published_->answers : 0);
    if (!forced && interests_locked(now).empty()) return -1;
  }
  bool const paused = session_.status().paused;
  std::vector<dbg::Interest> ask;
  std::uint64_t answers = 0;
  int period = timing_.running_ms;
  {
    std::scoped_lock const lock(mutex_);
    ask = interests_locked(now);
    answers = asked_;
    bool const forced =
        asked_ > (published_ != nullptr ? published_->answers : 0);
    if (ask.empty() && !forced) return -1;
    bool const live = std::any_of(
        ask.begin(), ask.end(), [](const dbg::Interest& i) { return i.live; });
    if (live) period = timing_.live_ms;
    auto const since = std::chrono::duration_cast<std::chrono::milliseconds>(
        now - last_refresh_);
    bool const periodic = !paused && since.count() >= period;
    bool const due = forced || stale_ || (wanted_ && paused) || periodic;
    if (now < retry_after_) {
      return static_cast<int>(
          std::chrono::duration_cast<std::chrono::milliseconds>(retry_after_ -
                                                                now)
              .count());
    }
    if (!due) {
      if (paused) return -1;
      return static_cast<int>(period - since.count());
    }
    stale_ = false;
    wanted_ = false;
  }
  bool const ok = refresh(client, ask, answers);
  {
    std::scoped_lock const lock(mutex_);
    last_refresh_ = now;
    if (!ok) {
      stale_ = true;
      retry_after_ = now + std::chrono::milliseconds(timing_.retry_ms);
      return timing_.retry_ms;
    }
  }
  return paused ? -1 : period;
}

bool DebugTarget::refresh(kcpc::Client& client,
                          const std::vector<dbg::Interest>& ask,
                          std::uint64_t answers) {
  auto snap = std::make_shared<DebugSnapshot>();
  if (!client.regs_get(snap->stamp, snap->regs).ok()) return false;
  snap->have_regs = true;
  snap->have_info = client.mem_info(snap->info).ok();
  for (const DebugRange& range :
       debug_plan_ranges(ask, snap->regs, kMergeGap, kMaxRangesPerView)) {
    kcpc::MemReadRequest request;
    request.space = space_of(range.view);
    request.addr = range.addr;
    request.len = range.len;
    kcpc::Stamp stamp;
    std::vector<std::uint8_t> data;
    if (!client.mem_read(request, stamp, data).ok() ||
        data.size() != range.len) {
      return false;
    }
    int const v = view_index(range.view);
    if (snap->bytes[v].empty()) {
      snap->bytes[v].assign(kSpaceSize, 0);
      snap->known[v].assign(kSpaceSize / 8, 0);
    }
    std::copy(data.begin(), data.end(),
              snap->bytes[v].begin() + static_cast<std::ptrdiff_t>(range.addr));
    for (std::uint32_t a = range.addr; a < range.addr + range.len; ++a) {
      snap->known[v][a >> 3] =
          static_cast<std::uint8_t>(snap->known[v][a >> 3] | (1U << (a & 7)));
    }
  }
  {
    std::scoped_lock const lock(mutex_);
    snap->generation = ++generation_;
    snap->answers = answers;
    published_ = std::move(snap);
  }
  refreshes_.fetch_add(1, std::memory_order_acq_rel);
  cv_.notify_all();
  return true;
}

void DebugTarget::publish_empty() {
  auto snap = std::make_shared<DebugSnapshot>();
  {
    std::scoped_lock const lock(mutex_);
    snap->generation = ++generation_;
    snap->answers = published_ != nullptr ? published_->answers : 0;
    published_ = std::move(snap);
  }
  cv_.notify_all();
}

void DebugTarget::run_action(kcpc::Client& client, const Action& action) {
  kcpc::Stamp stamp;
  kcpc::Result r;
  switch (action.kind) {
    case ActionKind::kStep: {
      {
        std::scoped_lock const lock(mutex_);
        step_sent_ = true;
        std::uint32_t const timeout = action.step.timeout_ms != 0
                                          ? action.step.timeout_ms
                                          : kcpc::kDefaultStepTimeoutMs;
        step_deadline_ = Clock::now() + std::chrono::milliseconds(timeout) +
                         std::chrono::milliseconds(timing_.step_grace_ms);
      }
      std::uint32_t id = 0;
      r = client.step(action.step, id);
      std::scoped_lock const lock(mutex_);
      if (!r.ok()) {
        finish_step_locked(0, refusal_text(r));
        return;
      }
      step_request_ = id;
      for (const Stop& stop : stops_since_send_) {
        if (stop.cause_client == client_id_ && stop.cause_request == id) {
          finish_step_locked(stop.reason, "");
          return;
        }
      }
      stops_since_send_.clear();
      return;
    }
    case ActionKind::kRegsSet: {
      kcpc::Regs after;
      r = client.regs_set(action.regs, stamp, after);
      break;
    }
    case ActionKind::kMemWrite: {
      kcpc::MemWriteRequest request;
      request.space = space_of(dbg::View::kCpuRam);
      request.addr = action.addr;
      r = client.mem_write(request, &action.value, 1, stamp);
      break;
    }
  }
  std::scoped_lock const lock(mutex_);
  std::string const error = r.ok() ? std::string() : refusal_text(r);
  if (!error.empty()) {
    notes_.push_back(std::string(action.kind == ActionKind::kRegsSet
                                     ? "Register edit: "
                                     : "Memory edit: ") +
                     error);
  }
  done_.push_back({action.ticket, error});
  while (done_.size() > kMaxDone) done_.pop_front();
  stale_ = true;  // refetch after every edit, taken or not
  cv_.notify_all();
}

// ---------------------------------------------------------------------------
// Any thread
// ---------------------------------------------------------------------------

std::uint64_t DebugTarget::submit(Action action) {
  std::uint64_t ticket = 0;
  {
    std::scoped_lock const lock(mutex_);
    ticket = ++tickets_;
    if (!connected_) {
      done_.push_back({ticket, "not connected to the core"});
      notes_.emplace_back("Edit: not connected to the core");
      cv_.notify_all();
      return ticket;
    }
    action.ticket = ticket;
    actions_.push_back(action);
  }
  session_.wake();
  return ticket;
}

std::uint64_t DebugTarget::submit_write(word addr, byte value) {
  Action action;
  action.kind = ActionKind::kMemWrite;
  action.addr = addr;
  action.value = value;
  return submit(action);
}

std::shared_ptr<const DebugSnapshot> DebugTarget::snapshot() const {
  std::scoped_lock const lock(mutex_);
  return published_;
}

bool DebugTarget::fetch(const std::vector<dbg::Interest>& interests,
                        int timeout_ms,
                        std::shared_ptr<const DebugSnapshot>& out) {
  std::uint64_t mine = 0;
  {
    std::scoped_lock const lock(mutex_);
    if (!connected_) return false;
    ipc_interests_ = interests;
    ipc_time_ = Clock::now();
    mine = ++asked_;
  }
  session_.wake();
  std::unique_lock lock(mutex_);
  bool const answered =
      cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                   [&] {
                     return !connected_ || (published_ != nullptr &&
                                            published_->answers >= mine);
                   }) &&
      published_ != nullptr && published_->answers >= mine;
  out = published_;
  return answered;
}

bool DebugTarget::wait_action(std::uint64_t ticket, int timeout_ms,
                              std::string& error) {
  std::unique_lock lock(mutex_);
  auto find = [&] {
    return std::find_if(done_.begin(), done_.end(),
                        [ticket](const Done& d) { return d.ticket == ticket; });
  };
  if (!cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                    [&] { return find() != done_.end(); })) {
    return false;
  }
  auto const it = find();
  error = it->error;
  done_.erase(it);
  return true;
}

bool DebugTarget::wait_step_done(int timeout_ms, std::string& outcome) {
  std::unique_lock lock(mutex_);
  bool const done = cv_.wait_for(
      lock, std::chrono::milliseconds(timeout_ms),
      [this] { return !step_running_.load(std::memory_order_acquire); });
  outcome = step_outcome_;
  return done;
}

// ---------------------------------------------------------------------------
// The frontend's text IPC: `remote dbg ...`
// ---------------------------------------------------------------------------

namespace {

constexpr int kIpcWaitMs = 8000;

// A number in the text IPC's spellings: decimal, or hex with 0x, $, & or #.
std::optional<unsigned long> parse_ipc_number(const std::string& text) {
  std::string digits = text;
  int base = 10;
  if (digits.rfind("0x", 0) == 0 || digits.rfind("0X", 0) == 0) {
    digits = digits.substr(2);
    base = 16;
  } else if (!digits.empty() &&
             (digits[0] == '$' || digits[0] == '&' || digits[0] == '#')) {
    digits = digits.substr(1);
    base = 16;
  }
  if (digits.empty()) return std::nullopt;
  try {
    std::size_t used = 0;
    unsigned long const value = std::stoul(digits, &used, base);
    if (used != digits.size()) return std::nullopt;
    return value;
  } catch (const std::invalid_argument&) {
    return std::nullopt;
  } catch (const std::out_of_range&) {
    return std::nullopt;
  }
}

std::string hex_bytes(const DebugSnapshot& snap, dbg::View view,
                      std::uint16_t addr, std::uint32_t len) {
  std::string out;
  out.reserve(std::size_t{len} * 2);
  for (std::uint32_t i = 0; i < len; ++i) {
    char buf[4];
    std::snprintf(buf, sizeof(buf), "%02X",
                  snap.at(view, static_cast<std::uint16_t>(addr + i)));
    out += buf;
  }
  return out;
}

}  // namespace

// Declared in debug_target_remote.h; connect_mode.cpp calls it.
// NOLINTNEXTLINE(misc-use-internal-linkage)
std::string debug_ipc(DebugTarget& target,
                      const std::vector<std::string>& args) {
  static const char* const kUsage =
      "ERR 400 usage: remote dbg (state | regs | mem <addr> <len> [ram] | "
      "disasm <addr> <count> | step [in|over|out] | poke <addr> <byte>)\n";
  if (args.empty()) return kUsage;
  const std::string& cmd = args[0];
  std::shared_ptr<const DebugSnapshot> snap;
  if (cmd == "state") {
    snap = target.snapshot();
    char reply[160];
    std::snprintf(
        reply, sizeof(reply),
        "OK generation=%llu regs=%d step=%d refreshes=%llu "
        "breakpoint_stops=%llu\n",
        static_cast<unsigned long long>(snap != nullptr ? snap->generation : 0),
        snap != nullptr && snap->have_regs ? 1 : 0,
        target.step_running() ? 1 : 0,
        static_cast<unsigned long long>(target.refreshes()),
        static_cast<unsigned long long>(target.breakpoint_stops()));
    return reply;
  }
  if (cmd == "regs") {
    // What the Registers window shows: a refresh of the cache it draws.
    if (!target.fetch({{dbg::View::kCpu, dbg::Anchor::kPc, 0, 1, false}},
                      kIpcWaitMs, snap) ||
        snap == nullptr || !snap->have_regs) {
      return "ERR 503 not-connected no refresh of the core's registers\n";
    }
    const kcpc::Regs& g = snap->regs;
    char reply[256];
    std::snprintf(reply, sizeof(reply),
                  "OK A=%02X F=%02X B=%02X C=%02X D=%02X E=%02X H=%02X L=%02X "
                  "IX=%04X IY=%04X SP=%04X PC=%04X IM=%u HALT=%u\n",
                  g.af >> 8, g.af & 0xFF, g.bc >> 8, g.bc & 0xFF, g.de >> 8,
                  g.de & 0xFF, g.hl >> 8, g.hl & 0xFF, g.ix, g.iy, g.sp, g.pc,
                  g.im, g.halt);
    return reply;
  }
  if (cmd == "mem" && args.size() >= 3) {
    std::optional<unsigned long> const addr = parse_ipc_number(args[1]);
    std::optional<unsigned long> const len = parse_ipc_number(args[2]);
    if (!addr || !len || *addr > 0xFFFF || *len == 0 || *len > 0x10000) {
      return "ERR 400 bad-range\n";
    }
    dbg::View const view = args.size() >= 4 && args[3] == "ram"
                               ? dbg::View::kCpuRam
                               : dbg::View::kCpu;
    auto const a = static_cast<std::uint16_t>(*addr);
    auto const n = static_cast<std::uint32_t>(*len);
    if (!target.fetch(
            {{view, dbg::Anchor::kAbsolute, static_cast<int>(a), n, false}},
            kIpcWaitMs, snap) ||
        snap == nullptr || !snap->has(view, a, n)) {
      return "ERR 503 not-connected no refresh of that memory\n";
    }
    return "OK " + hex_bytes(*snap, view, a, n) + "\n";
  }
  if (cmd == "disasm" && args.size() >= 3) {
    std::optional<unsigned long> const addr = parse_ipc_number(args[1]);
    std::optional<unsigned long> const count = parse_ipc_number(args[2]);
    if (!addr || !count || *addr > 0xFFFF || *count == 0 || *count > 256) {
      return "ERR 400 bad-range\n";
    }
    auto const a = static_cast<std::uint16_t>(*addr);
    auto const n = static_cast<std::uint32_t>(*count * 4);
    if (!target.fetch({{dbg::View::kCpu, dbg::Anchor::kAbsolute,
                        static_cast<int>(a), n, false}},
                      kIpcWaitMs, snap) ||
        snap == nullptr || !snap->has(dbg::View::kCpu, a, n)) {
      return "ERR 503 not-connected no refresh of that memory\n";
    }
    // One line, the instructions apart by '|': "OK 0038 jp $b941|...".
    std::string reply = "OK ";
    std::uint16_t pos = a;
    for (unsigned long i = 0; i < *count; ++i) {
      DisassembledLine const line = debug_disassemble(*snap, pos);
      char head[8];
      std::snprintf(head, sizeof(head), "%04X ", pos);
      if (i != 0) reply += '|';
      reply += head + line.instruction_;
      pos = static_cast<std::uint16_t>(pos + std::max(1, line.Size()));
    }
    return reply + "\n";
  }
  if (cmd == "step") {
    // The step buttons' own calls, then the wait for its EVT_STOPPED.
    std::string const mode = args.size() >= 2 ? args[1] : "in";
    if (target.step_running()) return "ERR 409 busy a step is under way\n";
    if (mode == "in") {
      target.step_in();
    } else if (mode == "over") {
      target.step_over();
    } else if (mode == "out") {
      target.step_out();
    } else {
      return kUsage;
    }
    std::string outcome;
    if (!target.wait_step_done(kIpcWaitMs, outcome)) {
      return "ERR 504 timeout the step has not ended\n";
    }
    if (!outcome.empty()) return "ERR 409 " + outcome + "\n";
    return "OK\n";
  }
  if (cmd == "poke" && args.size() >= 3) {
    std::optional<unsigned long> const addr = parse_ipc_number(args[1]);
    std::optional<unsigned long> const value = parse_ipc_number(args[2]);
    if (!addr || !value || *addr > 0xFFFF || *value > 0xFF) {
      return "ERR 400 bad-args\n";
    }
    // The Memory Hex window's byte edit.
    std::uint64_t const ticket = target.submit_write(static_cast<word>(*addr),
                                                     static_cast<byte>(*value));
    std::string error;
    if (!target.wait_action(ticket, kIpcWaitMs, error)) {
      return "ERR 504 timeout the core has not answered\n";
    }
    if (!error.empty()) return "ERR 409 " + error + "\n";
    return "OK\n";
  }
  return kUsage;
}

}  // namespace remote
