#include "debug_target_remote.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <system_error>
#include <utility>

#include "chip_view.h"
#include "host_state.h"
#include "log.h"
#include "symfile.h"

namespace remote {

namespace {

constexpr std::uint32_t kSpaceSize = 0x10000;
// Ranges of one view less than this far apart are read as one.
constexpr std::uint32_t kMergeGap = 64;
// Tickets answered and not waited for are forgotten beyond this many.
constexpr std::size_t kMaxDone = 64;
// Notes for the user not yet shown are dropped beyond this many, oldest
// first.
constexpr std::size_t kMaxNotes = 16;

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
    case kcpc::Status::kTooLarge:
      return "the core's list does not fit one reply";
    default:
      break;
  }
  if (!r.message.empty()) return r.message;
  return "refused (status " + std::to_string(static_cast<int>(r.status)) + ")";
}

// Why a breakpoint or symbol edit was refused, for the user.
std::string list_refusal_text(const kcpc::Result& r) {
  if (r.outcome == kcpc::Outcome::kReplied) {
    if (r.status == kcpc::Status::kLimitReached) {
      return "the core's probe has no comparator left (it arms 32 "
             "breakpoints, 16 watchpoints and 8 I/O breakpoints)";
    }
    if (r.status == kcpc::Status::kNotFound && r.message.empty()) {
      return "the core has no such entry";
    }
  }
  return refusal_text(r);
}

}  // namespace

namespace {

bool same_name(const kcpc::BpEntry& a, const kcpc::BpEntry& b) {
  if (a.kind != b.kind || a.addr != b.addr) return false;
  return a.kind != static_cast<std::uint8_t>(kcpc::BpKind::kIo) ||
         a.len_or_mask == b.len_or_mask;
}

const char* kind_word(std::uint8_t kind) {
  switch (static_cast<kcpc::BpKind>(kind)) {
    case kcpc::BpKind::kWatch:
      return "watchpoint";
    case kcpc::BpKind::kIo:
      return "I/O breakpoint";
    default:
      return "breakpoint";
  }
}

std::string name_text(const kcpc::BpEntry& e) {
  char buf[32];
  if (e.kind == static_cast<std::uint8_t>(kcpc::BpKind::kIo)) {
    std::snprintf(buf, sizeof(buf), "&%04X/&%04X", e.addr, e.len_or_mask);
  } else {
    std::snprintf(buf, sizeof(buf), "&%04X", e.addr);
  }
  return buf;
}

}  // namespace

// Declared in debug_target_remote.h; the tests call it.
// NOLINTNEXTLINE(misc-use-internal-linkage)
int debug_bp_same_name(const DebugLists& lists, const kcpc::BpEntry& entry) {
  return static_cast<int>(std::count_if(
      lists.entries.begin(), lists.entries.end(),
      [&](const kcpc::BpEntry& e) { return same_name(e, entry); }));
}

// Declared in debug_target_remote.h; debug_target_ipc.cpp calls it.
// NOLINTNEXTLINE(misc-use-internal-linkage)
bool debug_save_symbols(const DebugSymbols& symbols, const std::string& path) {
  // addSymbols() fills it.
  // NOLINTNEXTLINE(misc-const-correctness)
  Symfile table;
  table.addSymbols(std::vector<std::pair<word, std::string>>(
      symbols.by_addr.begin(), symbols.by_addr.end()));
  return table.SaveTo(path);
}

// Declared in debug_target_remote.h; the tests call it.
// NOLINTNEXTLINE(misc-use-internal-linkage)
void debug_lists_from(const std::vector<kcpc::BpEntry>& entries,
                      DebugLists& out) {
  out.entries = entries;
  out.bps.clear();
  out.wps.clear();
  out.iobps.clear();
  for (const kcpc::BpEntry& e : entries) {
    int const pass = static_cast<int>(
        std::min<std::uint32_t>(e.pass_count, kcpc::kMaxBpPassCount));
    int const hits = static_cast<int>(
        std::min<std::uint32_t>(e.hit_count, kcpc::kMaxBpPassCount));
    // `access` 1, 2, 3 are WatchpointType's and IOBreakpointDir's values.
    std::uint8_t const access =
        e.access >= kcpc::kBpAccessRead && e.access <= kcpc::kBpAccessBoth
            ? e.access
            : kcpc::kBpAccessBoth;
    switch (static_cast<kcpc::BpKind>(e.kind)) {
      case kcpc::BpKind::kExec:
        out.bps.push_back({e.addr, NORMAL, pass, hits, e.condition});
        break;
      case kcpc::BpKind::kWatch:
        out.wps.push_back({e.addr, e.len_or_mask,
                           static_cast<WatchpointType>(access), pass, hits,
                           e.condition});
        break;
      case kcpc::BpKind::kIo:
        out.iobps.push_back({e.addr, e.len_or_mask,
                             static_cast<IOBreakpointDir>(access), e.condition,
                             pass, hits});
        break;
      default:
        break;  // a kind this frontend does not know
    }
  }
}

// Declared in debug_target_remote.h; debug_target_ipc.cpp calls it.
// NOLINTNEXTLINE(misc-use-internal-linkage)
void debug_copy_regs(const kcpc::Regs& from, t_z80regs& to) {
  to.AF.d = from.af;
  to.BC.d = from.bc;
  to.DE.d = from.de;
  to.HL.d = from.hl;
  to.IX.d = from.ix;
  to.IY.d = from.iy;
  to.SP.d = from.sp;
  to.PC.d = from.pc;
  to.AFx.d = from.af_alt;
  to.BCx.d = from.bc_alt;
  to.DEx.d = from.de_alt;
  to.HLx.d = from.hl_alt;
  to.I = from.i;
  to.R = from.r;
  to.IFF1 = from.iff1;
  to.IFF2 = from.iff2;
  to.IM = from.im;
  to.HALT = from.halt;
}

namespace {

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

void DebugSnapshot::store(dbg::View view, std::uint32_t addr,
                          const std::vector<std::uint8_t>& data) {
  int const v = view_index(view);
  if (bytes[v].empty()) {
    bytes[v].assign(kSpaceSize, 0);
    known[v].assign(kSpaceSize / 8, 0);
  }
  for (std::size_t i = 0; i < data.size(); ++i) {
    std::uint32_t const a = (addr + static_cast<std::uint32_t>(i)) & 0xFFFFU;
    bytes[v][a] = data[i];
    known[v][a >> 3] =
        static_cast<std::uint8_t>(known[v][a >> 3] | (1U << (a & 7)));
  }
}

// Declared in debug_target_remote.h; debug_target_ipc.cpp calls it.
// NOLINTNEXTLINE(misc-use-internal-linkage)
kcpc::RegsSetRequest debug_regs_edit(const t_z80regs& edited,
                                     const kcpc::Regs& base) {
  kcpc::RegsSetRequest request;
  request.regs = base;
  struct Field {
    std::uint16_t now;
    std::uint16_t* wire;
  };
  const Field fields[] = {
      {edited.AF.w.l, &request.regs.af},
      {edited.BC.w.l, &request.regs.bc},
      {edited.DE.w.l, &request.regs.de},
      {edited.HL.w.l, &request.regs.hl},
      {edited.IX.w.l, &request.regs.ix},
      {edited.IY.w.l, &request.regs.iy},
      {edited.SP.w.l, &request.regs.sp},
      {edited.PC.w.l, &request.regs.pc},
      {edited.AFx.w.l, &request.regs.af_alt},
      {edited.BCx.w.l, &request.regs.bc_alt},
      {edited.DEx.w.l, &request.regs.de_alt},
      {edited.HLx.w.l, &request.regs.hl_alt},
  };
  // Bit N of the mask is the Nth field of the block (section 12).
  for (std::size_t bit = 0; bit < std::size(fields); ++bit) {
    if (fields[bit].now != *fields[bit].wire) {
      *fields[bit].wire = fields[bit].now;
      request.mask |= 1U << bit;
    }
  }
  if (edited.I != base.i) {
    request.regs.i = edited.I;
    request.mask |= 1U << 12;
  }
  if (edited.R != base.r) {
    request.regs.r = edited.R;
    request.mask |= 1U << 13;
  }
  return request;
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
    frame_error_ = failures_ > 0 ? last_error_ : std::string();
  }
  // What the windows showed last frame, handed to the cache. A range it
  // lacks is fetched now, not at the next poll: a window moved or opened.
  // A range derived from the content (the Stack's return-address context)
  // moves with every refresh of a running core, so it only starts one early
  // while the core is paused; running, the next refresh due brings it.
  bool const lacking = [&] {
    if (!connected || frame_interests_.empty()) return false;
    bool const paused = frame_status_.paused;
    for (const dbg::Interest& i : frame_interests_) {
      if (i.derived && !paused) continue;
      if (!snap || !snap->covers({i})) return true;
    }
    return false;
  }();
  bool wake = false;
  std::shared_ptr<const DebugLists> bps;
  std::shared_ptr<const DebugSymbols> syms;
  {
    std::scoped_lock const lock(mutex_);
    window_interests_.swap(frame_interests_);
    window_time_ = now;
    if (lacking && !wanted_) {
      wanted_ = true;
      wake = true;
    }
    // A window showed a list last frame: it counts as wanted, and one that
    // is out of date (or never read) is read now.
    std::pair<bool, ListState*> const shown[] = {
        {frame_bps_used_, &lists_[0]}, {frame_syms_used_, &lists_[1]}};
    for (const auto& [used, l] : shown) {
      if (!used) continue;
      bool const was_wanted =
          now - l->used < std::chrono::milliseconds(timing_.interest_ttl_ms);
      l->used = now;
      if (connected && (!was_wanted || l->answered < l->dirty) &&
          !l->in_flight) {
        wake = true;
      }
    }
    bps = published_bps_;
    syms = published_syms_;
    view_list_locked(0, connected, bps != nullptr && bps->known,
                     frame_list_views_[0]);
    view_list_locked(1, connected, syms != nullptr && syms->known,
                     frame_list_views_[1]);
  }
  frame_bps_used_ = false;
  frame_syms_used_ = false;
  frame_bps_ = std::move(bps);
  frame_syms_ = std::move(syms);
  frame_interests_.clear();
  if (wake) session_.wake();
  if (snap != nullptr && snap->generation != frame_gen_) {
    frame_gen_ = snap->generation;
    frame_snap_ = snap;
    // A new refresh replaces what an edit left in the fields: the core has
    // answered it by now, so the refresh shows its result.
    if (snap->have_regs) debug_copy_regs(snap->regs, frame_regs_);
  }
  frame_status_ = session_.status();
}

const char* DebugTarget::stale_reason() const {
  return frame_error_.empty() ? nullptr : frame_error_.c_str();
}

bool DebugTarget::has_state(const char*& why) const {
  if (frame_status_.link != Link::kConnected) {
    why = "Not connected to the core";
    return false;
  }
  if (frame_snap_ == nullptr || !frame_snap_->have_regs) {
    why = frame_error_.empty() ? "Reading the core..." : frame_error_.c_str();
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
  kcpc::RegsSetRequest const request =
      debug_regs_edit(frame_regs_, frame_snap_->regs);
  if (request.mask != 0) submit_regs(request);
}

void DebugTarget::set_pc(word pc) {
  kcpc::RegsSetRequest request;
  request.mask = kcpc::kRegBitPc;
  request.regs.pc = pc;
  submit_regs(request);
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

namespace {

// What a list's line says (DebugTarget::ListView::state).
enum ListViewState : std::uint8_t {
  kListOk,
  kListOffline,
  kListReading,
  kListFailed,
  kListStale,
};

}  // namespace

void DebugTarget::view_list_locked(int k, bool connected, bool known,
                                   ListView& view) {
  const ListState& l = lists_[k];
  int state = kListOk;
  if (!connected) {
    state = kListOffline;
  } else if (!l.error.empty()) {
    state = known ? kListStale : kListFailed;
  } else if (!known) {
    state = kListReading;
  }
  // Rebuilt only when it changed: nothing is formatted per frame.
  bool const failed = state == kListFailed || state == kListStale;
  if (state == view.state && (!failed || l.error == view.error)) return;
  view.state = state;
  view.error = failed ? l.error : std::string();
  const char* const what = k == 0 ? "breakpoints" : "symbols";
  switch (state) {
    case kListOffline:
      view.text = "Not connected to the core";
      break;
    case kListReading:
      view.text = std::string("Reading the core's ") + what + "...";
      break;
    case kListStale:
      // A copy read before is still shown: older than it looks.
      view.text = "STALE: " + l.error;
      break;
    case kListFailed:
      view.text =
          std::string("Cannot read the core's ") + what + ": " + l.error;
      break;
    default:
      view.text.clear();
      break;
  }
}

const char* DebugTarget::breakpoints_status() const {
  const ListView& v = frame_list_views_[0];
  return v.text.empty() ? nullptr : v.text.c_str();
}

const char* DebugTarget::symbols_status() const {
  const ListView& v = frame_list_views_[1];
  return v.text.empty() ? nullptr : v.text.c_str();
}

std::uint64_t DebugTarget::breakpoint_generation() const {
  frame_bps_used_ = true;
  return frame_bps_ != nullptr ? frame_bps_->generation : 0;
}

void DebugTarget::breakpoint_snapshots(
    std::vector<BreakpointSnapshot>& bps, std::vector<WatchpointSnapshot>& wps,
    std::vector<IOBreakpointSnapshot>& iobps) {
  frame_bps_used_ = true;
  if (frame_bps_ == nullptr) {
    bps.clear();
    wps.clear();
    iobps.clear();
    return;
  }
  bps = frame_bps_->bps;
  wps = frame_bps_->wps;
  iobps = frame_bps_->iobps;
}

void DebugTarget::add_breakpoint(word addr) {
  kcpc::BpEntry entry;
  entry.kind = static_cast<std::uint8_t>(kcpc::BpKind::kExec);
  entry.addr = addr;
  submit_bp_add(entry);  // the gutter
}

void DebugTarget::del_breakpoint(word addr) {
  kcpc::BpDelRequest request;
  request.kind = static_cast<std::uint8_t>(kcpc::BpKind::kExec);
  request.addr = addr;
  submit_bp_del(request);
}

bool DebugTarget::add_breakpoint_cond(word addr, const std::string& condition,
                                      int pass, std::string& error,
                                      dbg::EditTicket& ticket) {
  error.clear();
  kcpc::BpEntry entry;
  entry.kind = static_cast<std::uint8_t>(kcpc::BpKind::kExec);
  entry.addr = addr;
  entry.pass_count = static_cast<std::uint32_t>(std::max(pass, 0));
  entry.condition = condition;
  // A form follows the ticket (edit_outcome()): its outcome is kept for it.
  ticket = submit_bp_add_watched(entry);
  return true;
}

bool DebugTarget::add_watchpoint(word addr, word len, WatchpointType type,
                                 std::string& error, dbg::EditTicket& ticket) {
  error.clear();  // the core refuses later, as a note
  kcpc::BpEntry entry;
  entry.kind = static_cast<std::uint8_t>(kcpc::BpKind::kWatch);
  entry.access = static_cast<std::uint8_t>(type);
  entry.addr = addr;
  entry.len_or_mask = len;
  // A form follows the ticket (edit_outcome()): its outcome is kept for it.
  ticket = submit_bp_add_watched(entry);
  return true;
}

void DebugTarget::del_watchpoint(int /*index*/,
                                 const WatchpointSnapshot& entry) {
  kcpc::BpDelRequest request;
  request.kind = static_cast<std::uint8_t>(kcpc::BpKind::kWatch);
  request.addr = static_cast<std::uint16_t>(entry.address);
  submit_bp_del(request, frame_bps_.get());
}

bool DebugTarget::add_io_breakpoint(word port, word mask, IOBreakpointDir dir,
                                    std::string& error,
                                    dbg::EditTicket& ticket) {
  error.clear();  // the core refuses later, as a note
  kcpc::BpEntry entry;
  entry.kind = static_cast<std::uint8_t>(kcpc::BpKind::kIo);
  entry.access = static_cast<std::uint8_t>(dir);
  entry.addr = port;
  entry.len_or_mask = mask;
  // A form follows the ticket (edit_outcome()): its outcome is kept for it.
  ticket = submit_bp_add_watched(entry);
  return true;
}

void DebugTarget::del_io_breakpoint(int /*index*/,
                                    const IOBreakpointSnapshot& entry) {
  kcpc::BpDelRequest request;
  request.kind = static_cast<std::uint8_t>(kcpc::BpKind::kIo);
  request.addr = entry.port;
  request.len_or_mask = entry.mask;
  submit_bp_del(request, frame_bps_.get());
}

void DebugTarget::clear_breakpoints(dbg::BpList list) {
  submit_bp_clear(static_cast<std::uint8_t>(list));
}

std::uint64_t DebugTarget::symbol_generation() const {
  frame_syms_used_ = true;
  return frame_syms_ != nullptr ? frame_syms_->generation : 0;
}

std::string DebugTarget::symbol_at(word addr) const {
  frame_syms_used_ = true;
  if (frame_syms_ == nullptr) return {};
  auto const it = frame_syms_->by_addr.find(addr);
  return it != frame_syms_->by_addr.end() ? it->second : std::string();
}

bool DebugTarget::symbol_address(const std::string& name, word& addr) const {
  frame_syms_used_ = true;
  if (frame_syms_ == nullptr) return false;
  auto const it = frame_syms_->by_name.find(name);
  if (it == frame_syms_->by_name.end()) return false;
  addr = it->second;
  return true;
}

std::vector<std::pair<word, std::string>> DebugTarget::symbols(
    const std::string& filter) const {
  frame_syms_used_ = true;
  std::vector<std::pair<word, std::string>> out;
  if (frame_syms_ == nullptr) return out;
  for (const auto& [addr, name] : frame_syms_->by_addr) {
    if (filter.empty() || name.find(filter) != std::string::npos) {
      out.emplace_back(addr, name);
    }
  }
  return out;
}

dbg::EditTicket DebugTarget::add_symbol(word addr, const std::string& name) {
  // The Symbols window's form follows this ticket.
  Action action;
  action.kind = ActionKind::kSymAdd;
  action.addr = addr;
  action.text = name;
  action.watched = true;
  return submit_named(action, "Symbol: ");
}

void DebugTarget::del_symbol(const std::string& name) { submit_sym_del(name); }

bool DebugTarget::load_symbols(const std::string& path, std::string& result) {
  (void)result;
  submit_sym_load(path);
  return true;
}

bool DebugTarget::save_symbols(const std::string& path) {
  if (dbg::path_has_traversal(path)) {
    std::scoped_lock const lock(mutex_);
    note_locked("Save .sym: path-traversal-blocked");
    return false;
  }
  if (frame_syms_ == nullptr || !frame_syms_->known) {
    std::scoped_lock const lock(mutex_);
    note_locked("Save .sym: the core's symbols have not been read yet");
    return false;
  }
  if (debug_save_symbols(*frame_syms_, path)) return true;
  std::scoped_lock const lock(mutex_);
  note_locked("Save .sym: cannot write " + path);
  return false;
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
  if (kcpc::step_mode_walks(mode))
    action.step.timeout_ms = timing_.step_timeout_ms;
  {
    std::scoped_lock const lock(mutex_);
    step_what_ = what;
    step_request_ = 0;
    step_sent_ = false;
    overrun_since_send_ = false;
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
  scopes_supported_ = (client.hello().caps & kcpc::kCapScopes) != 0;
  client_id_ = client.client_id();
  stale_ = true;  // whatever the last connection read is another moment's
  refresh_.reset();
  retry_after_ = {};
  failures_ = 0;
  last_error_.clear();
  // The lists: read again from this core, replies of the last connection
  // dropped.
  ++epoch_;
  for (ListState& l : lists_) {
    ++l.dirty;
    l.in_flight = false;
    l.retry_after = {};
    l.failures = 0;
    l.error.clear();
    l.covered = 0;  // another core counts from elsewhere
  }
  bp_pending_.clear();
}

void DebugTarget::on_disconnected() {
  {
    std::scoped_lock const lock(mutex_);
    bool const nothing = !connected_ && actions_.empty() &&
                         !step_running_.load(std::memory_order_acquire) &&
                         (published_ == nullptr || !published_->have_regs);
    connected_ = false;
    audio_.reset();
    tape_.reset();
    next_scope_ = {};
    client_id_ = 0;
    refresh_.reset();  // its replies will not come
    for (const Action& action : actions_) {
      if (action.kind != ActionKind::kStep) {
        push_done_locked(action.ticket, "not connected to the core",
                         action.watched);
      }
    }
    actions_.clear();
    bp_pending_.clear();
    if (step_running_.load(std::memory_order_acquire)) {
      finish_step_locked(0, "the connection to the core ended");
    }
    ++epoch_;
    for (ListState& l : lists_) l.in_flight = false;
    if (!nothing) publish_empty_lists_locked();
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
      // The hit counts moved, and a one-shot entry may be gone.
      list_dirty_locked(ListKind::kBreakpoints);
      auto const reason = static_cast<kcpc::StopReason>(e.reason);
      if (reason == kcpc::StopReason::kBreakpoint ||
          reason == kcpc::StopReason::kWatchpoint ||
          reason == kcpc::StopReason::kIoBreakpoint) {
        breakpoint_stops_.fetch_add(1, std::memory_order_acq_rel);
      }
      if (!step_running_.load(std::memory_order_acquire) || !step_sent_) break;
      Stop const stop{e.cause_client, e.cause_request, e.reason};
      if (step_request_ == 0) {
        // The step's reply has not reached the session thread yet: it
        // matches the stop to its request when it does.
        stops_since_send_.push_back(stop);
        break;
      }
      if (ends_step_locked(stop, step_request_)) {
        finish_step_locked(e.reason, "");
      }
      break;
    }
    case kcpc::Opcode::kEvtReset:
    case kcpc::Opcode::kEvtControlChanged:
      // A frontend that just took control edits against fresh registers.
      stale_ = true;
      break;
    case kcpc::Opcode::kEvtBreakpointsChanged:
    case kcpc::Opcode::kEvtSymbolsChanged: {
      // A change the copy (or the read this frontend's own edit asked for)
      // already covers costs nothing; a newer one is read.
      ListKind const kind = e.opcode == kcpc::Opcode::kEvtBreakpointsChanged
                                ? ListKind::kBreakpoints
                                : ListKind::kSymbols;
      const ListState& l = lists_[static_cast<int>(kind)];
      // (An own edit's reply raises `covered` too, but it also marks the
      // list for a read, which sees at least that generation, and so every
      // change before it: a skipped event never leaves the copy unread.)
      if (e.generation > l.covered) list_dirty_locked(kind);
      break;
    }
    case kcpc::Opcode::kEvtOverrun:
      // Events were lost: a stop among them, perhaps the step's, and a
      // change of the lists.
      stale_ = true;
      list_dirty_locked(ListKind::kBreakpoints);
      list_dirty_locked(ListKind::kSymbols);
      if (step_running_.load(std::memory_order_acquire) && step_sent_) {
        if (step_request_ != 0) {
          finish_step_locked(0, "");
        } else {
          overrun_since_send_ = true;
        }
      }
      break;
    default:
      break;
  }
}

bool DebugTarget::ends_step_locked(const Stop& stop,
                                   std::uint32_t request) const {
  // The one stop that names the step (its end, or a breakpoint on its way).
  if (stop.cause_client == client_id_ && stop.cause_request == request) {
    return true;
  }
  // Somebody's pause ends a walk; it names the pause, and reaches the client
  // that stepped as well. Not a pause of ours sent before the step: request
  // ids grow, so its stop is the end of that pause, not of this step.
  if (stop.reason == static_cast<std::uint8_t>(kcpc::StopReason::kPaused)) {
    return stop.cause_client != client_id_ || stop.cause_request == 0 ||
           stop.cause_request >= request;
  }
  return false;
}

void DebugTarget::finish_step_locked(std::uint8_t reason,
                                     const std::string& refusal) {
  std::string const what = step_what_;
  step_request_ = 0;
  step_sent_ = false;
  overrun_since_send_ = false;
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
  if (!step_outcome_.empty()) note_locked(step_outcome_);
  step_running_.store(false, std::memory_order_release);
  cv_.notify_all();
}

void DebugTarget::note_locked(const std::string& note) {
  if (!notes_.empty() && notes_.back() == note) return;
  notes_.push_back(note);
  while (notes_.size() > kMaxNotes) notes_.pop_front();
}

std::vector<dbg::Interest> DebugTarget::interests_locked(
    Clock::time_point now) const {
  std::vector<dbg::Interest> out;
  if (now - window_time_ < std::chrono::milliseconds(timing_.interest_ttl_ms)) {
    out = window_interests_;
  }
  for (const auto& ask : ipc_asks_) {
    out.insert(out.end(), ask.second.begin(), ask.second.end());
  }
  return out;
}

bool DebugTarget::forced_locked() const {
  // A fetch still waiting whose request no refresh has answered yet.
  std::uint64_t const answered =
      published_ != nullptr ? published_->answers : 0;
  return !ipc_asks_.empty() && ipc_asks_.rbegin()->first > answered;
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
  int const lists = service_lists(client);
  int const refresh = service_refresh(client);
  int const scopes = service_scopes(client);
  int wait = -1;
  for (int const delay : {lists, refresh, scopes}) {
    if (delay >= 0 && (wait < 0 || delay < wait)) wait = delay;
  }
  return wait;
}

bool DebugTarget::scopes_unsupported() const {
  std::scoped_lock const lock(mutex_);
  return connected_ && !scopes_supported_;
}

std::shared_ptr<const AudioScope> DebugTarget::audio_scope() {
  const auto now = Clock::now();
  bool wake = false;
  std::shared_ptr<const AudioScope> out;
  {
    std::scoped_lock const lock(mutex_);
    wake = now >= audio_until_;
    audio_until_ = now + std::chrono::milliseconds(400);
    out = audio_;
  }
  if (wake) session_.wake();
  return out;
}

std::shared_ptr<const HostTapeScope> DebugTarget::tape_scope() {
  const auto now = Clock::now();
  bool wake = false;
  std::shared_ptr<const HostTapeScope> out;
  {
    std::scoped_lock const lock(mutex_);
    wake = now >= tape_until_;
    tape_until_ = now + std::chrono::milliseconds(400);
    out = tape_;
  }
  if (wake) session_.wake();
  return out;
}

int DebugTarget::service_scopes(kcpc::Client& client) {
  const auto now = Clock::now();
  bool audio = false, tape = false;
  {
    std::scoped_lock const lock(mutex_);
    if (!scopes_supported_) return -1;
    audio = now < audio_until_;
    tape = now < tape_until_;
    if (!audio && !tape) return -1;
    if (now < next_scope_)
      return static_cast<int>(
          std::chrono::duration_cast<std::chrono::milliseconds>(next_scope_ -
                                                                now)
              .count());
    next_scope_ = now + std::chrono::milliseconds(100);
  }
  // Order the reply into the same rings the local renderer walks. Never
  // hold the cache lock over the network or while unpacking a trace.
  if (audio) {
    kcpc::ScopeReply s;
    if (client.scope_read({kcpc::Scope::kPsg}, s).ok()) {
      auto a = std::make_shared<AudioScope>();
      std::copy(s.regs.begin(), s.regs.end(), a->psg.reg);
      a->psg.env_level = s.level;
      a->psg.env_step = s.step;
      a->psg.env_attack = s.attack;
      a->psg.env_direction = s.direction;
      auto& trace = a->trace;
      trace.ticks = s.end;
      trace.frames = s.other_end;
      auto tick = s.end - s.wave.size();
      for (auto v : s.wave) trace.samples[tick++ % trace.samples.size()] = v;
      auto frame = s.other_end - (s.history.size() / 6);
      for (std::size_t i = 0; i < s.history.size();) {
        auto& band = trace.history[frame++ % trace.history.size()];
        for (auto& range : band) {
          range.low = s.history[i++];
          range.high = s.history[i++];
        }
      }
      std::scoped_lock const lock(mutex_);
      audio_ = std::move(a);
    }
  }
  if (tape) {
    kcpc::ScopeReply s;
    if (client.scope_read({kcpc::Scope::kTape}, s).ok()) {
      auto t = std::make_shared<HostTapeScope>();
      t->blocks = static_cast<int>(s.deck.blocks);
      t->current_block = static_cast<int>(s.deck.block);
      t->motor = s.deck.motor != 0;
      t->playing = s.deck.playing != 0;
      t->wave_sequence = s.end;
      t->decoded_sequence = s.other_end;
      // The next sample goes at zero. Pad a short ring on the left.
      std::copy(s.raw.begin(), s.raw.end(),
                std::end(t->wave_buf) - s.raw.size());
      std::copy(s.bits.begin(), s.bits.end(),
                std::end(t->decoded_buf) - s.bits.size());
      std::scoped_lock const lock(mutex_);
      tape_ = std::move(t);
    }
  }
  return std::max(
      0, static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                              next_scope_ - Clock::now())
                              .count()));
}

int DebugTarget::service_refresh(kcpc::Client& client) {
  Clock::time_point const now = Clock::now();
  {
    std::scoped_lock const lock(mutex_);
    if (step_running_.load(std::memory_order_acquire) && step_request_ != 0 &&
        now >= step_deadline_) {
      finish_step_locked(0, "the core never said how it ended");
    }
    if (refresh_ == nullptr && !forced_locked() &&
        interests_locked(now).empty()) {
      return -1;  // nothing on screen: nothing to fetch, whatever is stale
    }
  }
  bool const in_flight = [this] {
    std::scoped_lock const lock(mutex_);
    return refresh_ != nullptr;
  }();
  if (in_flight) return advance_refresh(client);

  bool const paused = session_.status().paused;
  std::vector<dbg::Interest> ask;
  std::uint64_t answers = 0;
  {
    std::scoped_lock const lock(mutex_);
    ask = interests_locked(now);
    answers = asked_;
    bool const forced = forced_locked();
    if (ask.empty() && !forced) return -1;
    bool const live =
        force_live_.load(std::memory_order_acquire) ||
        std::any_of(ask.begin(), ask.end(),
                    [](const dbg::Interest& i) { return i.live; });
    int period = paused ? timing_.paused_ms : timing_.running_ms;
    if (live) period = timing_.live_ms;
    auto const since = std::chrono::duration_cast<std::chrono::milliseconds>(
                           now - last_refresh_)
                           .count();
    if (now < retry_after_) {
      return static_cast<int>(
          std::chrono::duration_cast<std::chrono::milliseconds>(retry_after_ -
                                                                now)
              .count());
    }
    bool const due = forced || stale_ || wanted_ || since >= period;
    if (!due) return static_cast<int>(period - since);
    stale_ = false;
    wanted_ = false;
    last_refresh_ = now;
  }
  start_refresh(client, ask, answers, paused);
  return advance_refresh(client);
}

void DebugTarget::start_refresh(kcpc::Client& client,
                                const std::vector<dbg::Interest>& ask,
                                std::uint64_t answers, bool paused) {
  auto r = std::make_shared<Refresh>();
  r->started = Clock::now();
  r->snap = std::make_shared<DebugSnapshot>();
  r->answers = answers;
  r->max_ranges =
      paused ? timing_.max_ranges_paused : timing_.max_ranges_running;
  std::vector<dbg::Interest> absolute;
  for (const dbg::Interest& i : ask) {
    (i.anchor == dbg::Anchor::kAbsolute ? absolute : r->anchored).push_back(i);
  }
  bool need_info = true;
  {
    std::scoped_lock const lock(mutex_);
    refresh_ = r;
    if (!paused && published_ != nullptr && published_->have_info &&
        ++since_info_ < timing_.info_every_running) {
      need_info = false;
      r->snap->info = published_->info;
      r->snap->have_info = true;
    } else {
      since_info_ = 0;
    }
    r->outstanding = need_info ? 2 : 1;  // REGS_GET, MEM_INFO
    r->requests = r->outstanding;
  }
  // Every request at once: the core's gate answers them at one frame
  // boundary. The replies land on the reader thread, which only stores them
  // and wakes the session thread.
  std::weak_ptr<Refresh> const weak = r;
  auto landed = [this, weak](const std::function<void(Refresh&)>& apply) {
    {
      std::scoped_lock const lock(mutex_);
      std::shared_ptr<Refresh> const now = weak.lock();
      if (now == nullptr || now != refresh_) return;  // a refresh given up
      apply(*now);
      --now->outstanding;
    }
    session_.wake();
  };
  bool sent =
      client.send(
          kcpc::Opcode::kRegsGet, {}, [landed](const kcpc::Reply& reply) {
            landed([&reply](Refresh& rf) {
              kcpc::Reader rd(reply.fields);
              if (!reply.ok() || !kcpc::read_stamp(rd, rf.snap->stamp) ||
                  !kcpc::read_regs(rd, rf.snap->regs)) {
                rf.error = "REGS_GET: " + refusal_text(reply);
                return;
              }
              rf.snap->have_regs = true;
              rf.regs_done = true;
            });
          }) != 0;
  sent = sent && (!need_info || client.send(kcpc::Opcode::kMemInfo, {},
                                            [landed](const kcpc::Reply& reply) {
                                              landed([&reply](Refresh& rf) {
                                                kcpc::Reader rd(reply.fields);
                                                rf.snap->have_info =
                                                    reply.ok() &&
                                                    kcpc::read_mem_info(
                                                        rd, rf.snap->info);
                                              });
                                            }) != 0);
  sent = sent && send_reads(client, r,
                            debug_plan_ranges(absolute, kcpc::Regs{}, kMergeGap,
                                              r->max_ranges));
  if (!sent) {
    std::scoped_lock const lock(mutex_);
    if (refresh_ == r && r->error.empty())
      r->error = "a request could not be sent";
  }
}

bool DebugTarget::send_reads(kcpc::Client& client,
                             const std::shared_ptr<Refresh>& r,
                             const std::vector<DebugRange>& ranges) {
  std::weak_ptr<Refresh> const weak = r;
  for (const DebugRange& range : ranges) {
    {
      std::scoped_lock const lock(mutex_);
      ++r->outstanding;
      ++r->requests;
    }
    kcpc::MemReadRequest request;
    request.space = space_of(range.view);
    request.addr = range.addr;
    request.len = range.len;
    kcpc::Writer w;
    kcpc::write_mem_read_request(w, request);
    std::uint32_t const id =
        client.send(kcpc::Opcode::kMemRead, w.data(),
                    [this, weak, range](const kcpc::Reply& reply) {
                      {
                        std::scoped_lock const lock(mutex_);
                        std::shared_ptr<Refresh> const now = weak.lock();
                        if (now == nullptr || now != refresh_) return;
                        kcpc::Reader rd(reply.fields);
                        kcpc::Stamp stamp;
                        std::vector<std::uint8_t> data;
                        if (!reply.ok() || !kcpc::read_stamp(rd, stamp) ||
                            !rd.bytes(data) || data.size() != range.len) {
                          now->error = "MEM_READ: " + refusal_text(reply);
                        } else {
                          now->snap->store(range.view, range.addr, data);
                        }
                        --now->outstanding;
                      }
                      session_.wake();
                    });
    if (id == 0) return false;
  }
  return true;
}

int DebugTarget::advance_refresh(kcpc::Client& client) {
  Clock::time_point const now = Clock::now();
  std::shared_ptr<Refresh> r;
  bool send_anchored = false;
  {
    std::scoped_lock const lock(mutex_);
    r = refresh_;
    if (r == nullptr) return 0;
    if (!r->error.empty()) {
      refresh_failed_locked(r->error, now);
      return timing_.retry_ms;
    }
    auto const budget = std::chrono::milliseconds(timing_.refresh_budget_ms);
    if (now - r->started > budget) {
      refresh_failed_locked("the core took longer than " +
                                std::to_string(timing_.refresh_budget_ms) +
                                " ms to answer a refresh",
                            now);
      return timing_.retry_ms;
    }
    if (r->regs_done && !r->anchored_sent) {
      r->anchored_sent = true;
      send_anchored = !r->anchored.empty();
    }
  }
  if (send_anchored &&
      !send_reads(client, r,
                  debug_plan_ranges(r->anchored, r->snap->regs, kMergeGap,
                                    r->max_ranges))) {
    std::scoped_lock const lock(mutex_);
    if (refresh_ == r && r->error.empty())
      r->error = "a request could not be sent";
  }
  std::shared_ptr<DebugSnapshot> snap;
  {
    std::scoped_lock const lock(mutex_);
    if (refresh_ != r) return 0;
    if (!r->error.empty()) {
      refresh_failed_locked(r->error, now);
      return timing_.retry_ms;
    }
    if (!r->anchored_sent || r->outstanding > 0) {
      // Replies outstanding: the reader wakes the session thread for each.
      auto const left = std::chrono::duration_cast<std::chrono::milliseconds>(
          r->started + std::chrono::milliseconds(timing_.refresh_budget_ms) -
          now);
      return static_cast<int>(std::max<std::int64_t>(1, left.count()));
    }
    snap = r->snap;
    refresh_.reset();
    snap->generation = ++generation_;
    snap->answers = r->answers;
    published_ = snap;
    landed_ = now;
    have_landed_ = true;
    refresh_ms_ =
        std::chrono::duration_cast<std::chrono::milliseconds>(now - r->started)
            .count();
    refresh_requests_ = r->requests;
    failures_ = 0;
    last_error_.clear();
    retry_after_ = {};
  }
  refreshes_.fetch_add(1, std::memory_order_acq_rel);
  cv_.notify_all();
  return 0;  // the next turn says when the next refresh is due
}

void DebugTarget::refresh_failed_locked(const std::string& why,
                                        Clock::time_point now) {
  refresh_.reset();
  stale_ = true;
  ++failures_;
  if (failures_ == 1) {
    LOG_WARNING("--connect: a DevTools refresh failed: " << why);
  }
  last_error_ = why;
  int const shift = std::min(failures_ - 1, 4);
  int const wait = std::min(timing_.retry_ms << shift, timing_.retry_max_ms);
  retry_after_ = now + std::chrono::milliseconds(wait);
  cv_.notify_all();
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

void DebugTarget::republish_locked() {
  if (published_ == nullptr) return;
  auto again = std::make_shared<DebugSnapshot>(*published_);
  again->generation = ++generation_;
  published_ = std::move(again);
}

void DebugTarget::run_action(kcpc::Client& client, const Action& action) {
  kcpc::Stamp stamp;
  kcpc::Result r;
  bool const machine = action.kind == ActionKind::kStep ||
                       action.kind == ActionKind::kRegsSet ||
                       action.kind == ActionKind::kMemWrite;
  if (machine) {
    // A refresh in flight read the core before this change: its replies
    // are dropped, and the change marks the cache stale for a new one.
    std::scoped_lock const lock(mutex_);
    if (refresh_ != nullptr) {
      refresh_.reset();
      stale_ = true;
    }
  }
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
      if (!step_running_.load(std::memory_order_acquire)) return;  // ended
      if (!r.ok()) {
        finish_step_locked(0, refusal_text(r));
        return;
      }
      step_request_ = id;
      // What arrived before the reply reached this thread.
      for (const Stop& stop : stops_since_send_) {
        if (ends_step_locked(stop, id)) {
          finish_step_locked(stop.reason, "");
          return;
        }
      }
      stops_since_send_.clear();
      if (overrun_since_send_) finish_step_locked(0, "");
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
    case ActionKind::kBpAdd:
    case ActionKind::kBpDel:
    case ActionKind::kBpClear:
    case ActionKind::kSymAdd:
    case ActionKind::kSymDel:
    case ActionKind::kSymLoad: {
      std::uint64_t generation = 0;
      std::uint32_t loaded = 0;
      const char* what = "Breakpoint: ";
      ListKind list = ListKind::kBreakpoints;
      switch (action.kind) {
        case ActionKind::kBpAdd:
          r = client.bp_add(action.bp, generation);
          break;
        case ActionKind::kBpDel:
          r = client.bp_del(action.bp_del, generation);
          break;
        case ActionKind::kBpClear:
          r = client.bp_clear(action.value, generation);
          break;
        case ActionKind::kSymAdd:
          r = client.sym_add({action.addr, action.text}, generation);
          what = "Symbol: ";
          list = ListKind::kSymbols;
          break;
        case ActionKind::kSymDel:
          r = client.sym_del(action.text, generation);
          what = "Symbol: ";
          list = ListKind::kSymbols;
          break;
        default:
          r = client.sym_load(action.text, generation, loaded);
          what = "Load .sym: ";
          list = ListKind::kSymbols;
          break;
      }
      std::scoped_lock const lock(mutex_);
      std::string const error = r.ok() ? std::string() : list_refusal_text(r);
      if (!error.empty()) note_locked(what + error);
      if (error.empty() && !action.done_note.empty()) {
        note_locked(action.done_note);
      }
      // Read the list again, taken or not: the event says so too, but a
      // copy must not wait for it. The event of this very edit carries the
      // generation the reply did, so it does not cost a second read.
      ListState& l = lists_[static_cast<int>(list)];
      if (r.ok()) l.covered = std::max(l.covered, generation);
      // Taken, refused or unanswered (a timeout with the link up): the copy
      // is not current until a read asked from now on lands.
      list_dirty_locked(list);
      if (list == ListKind::kBreakpoints) {
        bp_pending_.erase(std::remove_if(bp_pending_.begin(), bp_pending_.end(),
                                         [&action](const Action& p) {
                                           return p.ticket == action.ticket;
                                         }),
                          bp_pending_.end());
      }
      push_done_locked(action.ticket, error, action.watched);
      cv_.notify_all();
      return;
    }
  }
  std::scoped_lock const lock(mutex_);
  std::string const error = r.ok() ? std::string() : refusal_text(r);
  if (!error.empty()) {
    note_locked(std::string(action.kind == ActionKind::kRegsSet
                                ? "Register edit: "
                                : "Memory edit: ") +
                error);
    // The fields must not go on showing the refused value as if it were
    // applied, whether or not the next refresh lands.
    republish_locked();
  }
  push_done_locked(action.ticket, error, action.watched);
  stale_ = true;  // refetch after every edit, taken or not
  cv_.notify_all();
}

void DebugTarget::list_dirty_locked(ListKind kind) {
  ++lists_[static_cast<int>(kind)].dirty;
}

void DebugTarget::push_done_locked(std::uint64_t ticket,
                                   const std::string& error, bool watched) {
  done_.push_back({ticket, error});
  while (done_.size() > kMaxDone) done_.pop_front();
  // A window's form waits for this one: kept until it read it, whatever
  // else is answered meanwhile (done_ is shared and capped).
  if (watched) watched_[ticket] = error;
}

dbg::EditOutcome DebugTarget::edit_outcome(dbg::EditTicket ticket) const {
  std::scoped_lock const lock(mutex_);
  auto const it = watched_.find(ticket);
  if (it == watched_.end()) return dbg::EditOutcome::kPending;
  dbg::EditOutcome const outcome =
      it->second.empty() ? dbg::EditOutcome::kDone : dbg::EditOutcome::kRefused;
  watched_.erase(it);  // the final read: the form lets go of its ticket
  return outcome;
}

void DebugTarget::publish_empty_lists_locked() {
  auto bps = std::make_shared<DebugLists>();
  bps->generation = ++list_generation_;
  published_bps_ = std::move(bps);
  auto syms = std::make_shared<DebugSymbols>();
  syms->generation = ++list_generation_;
  published_syms_ = std::move(syms);
}

int DebugTarget::service_lists(kcpc::Client& client) {
  Clock::time_point const now = Clock::now();
  int next = -1;
  for (int k = 0; k < kListKinds; ++k) {
    auto const kind = static_cast<ListKind>(k);
    std::uint64_t asked = 0;
    std::uint64_t epoch = 0;
    {
      std::scoped_lock const lock(mutex_);
      ListState& l = lists_[k];
      if (!connected_ || l.in_flight || l.answered >= l.dirty) continue;
      bool const shown =
          now - l.used < std::chrono::milliseconds(timing_.interest_ttl_ms);
      if (!shown && l.waiters == 0) continue;  // nothing shows it
      if (now < l.retry_after) {
        auto const wait = std::chrono::duration_cast<std::chrono::milliseconds>(
                              l.retry_after - now)
                              .count();
        int const ms = static_cast<int>(std::max<std::int64_t>(1, wait));
        next = next < 0 ? ms : std::min(next, ms);
        continue;
      }
      l.in_flight = true;
      asked = l.dirty;
      epoch = epoch_;
    }
    // Sent without waiting, like a refresh: the reply lands on the reader
    // thread, which stores the copy and wakes the session thread.
    auto landed = [this, kind, asked, epoch](const kcpc::Reply& reply) {
      kcpc::Reader rd(reply.fields);
      std::uint64_t generation = 0;
      std::uint32_t count = 0;
      bool ok = reply.ok() && rd.u64(generation) && rd.u32(count);
      std::shared_ptr<DebugLists> bps;
      std::shared_ptr<DebugSymbols> syms;
      if (ok && kind == ListKind::kBreakpoints) {
        std::vector<kcpc::BpEntry> entries;
        for (std::uint32_t i = 0; ok && i < count; ++i) {
          kcpc::BpEntry entry;
          ok = kcpc::read_bp_entry(rd, entry);
          if (ok) entries.push_back(std::move(entry));
        }
        if (ok) {
          bps = std::make_shared<DebugLists>();
          debug_lists_from(entries, *bps);
          bps->core_generation = generation;
          bps->known = true;
        }
      } else if (ok) {
        syms = std::make_shared<DebugSymbols>();
        for (std::uint32_t i = 0; ok && i < count; ++i) {
          kcpc::Symbol symbol;
          ok = kcpc::read_symbol(rd, symbol);
          if (ok) {
            syms->by_addr[symbol.addr] = symbol.name;
            syms->by_name[symbol.name] = symbol.addr;
          }
        }
        syms->core_generation = generation;
        syms->known = true;
      }
      {
        std::scoped_lock const lock(mutex_);
        if (epoch != epoch_) return;  // another connection's
        ListState& l = lists_[static_cast<int>(kind)];
        l.in_flight = false;
        if (!ok) {
          ++l.failures;
          int const shift = std::min(l.failures - 1, 4);
          l.retry_after = Clock::now() +
                          std::chrono::milliseconds(std::min(
                              timing_.retry_ms << shift, timing_.retry_max_ms));
          std::string const why =
              (kind == ListKind::kBreakpoints ? "BP_LIST: " : "SYM_LIST: ") +
              (reply.ok() ? std::string("the core's answer was short")
                          : refusal_text(reply));
          if (l.failures == 1) {
            LOG_WARNING("--connect: reading the core's list failed: " << why);
            note_locked(why);
          }
          // Shown on the window while the reads keep failing.
          l.error = why;
          // A fetch waiting for this read hears it failed, now.
          l.failed_at = std::max(l.failed_at, asked);
        } else {
          l.failures = 0;
          l.error.clear();
          l.covered = std::max(l.covered, generation);
          l.answered = std::max(l.answered, asked);
          ++list_reads_;
          if (bps != nullptr) {
            bps->generation = ++list_generation_;
            published_bps_ = std::move(bps);
          } else {
            syms->generation = ++list_generation_;
            published_syms_ = std::move(syms);
          }
        }
      }
      cv_.notify_all();
      session_.wake();
    };
    kcpc::Opcode const op = kind == ListKind::kBreakpoints
                                ? kcpc::Opcode::kBpList
                                : kcpc::Opcode::kSymList;
    if (client.send(op, {}, landed) == 0) {
      // send() called `landed` with the failure: it has retried or marked
      // the list for a retry already.
      continue;
    }
  }
  return next;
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
      push_done_locked(ticket, "not connected to the core");
      note_locked("Edit: not connected to the core");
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

std::uint64_t DebugTarget::submit_regs(const kcpc::RegsSetRequest& request) {
  Action action;
  action.kind = ActionKind::kRegsSet;
  action.regs = request;
  return submit(action);
}

std::uint64_t DebugTarget::queue_locked(Action action, const char* what) {
  std::uint64_t const ticket = ++tickets_;
  if (!connected_) {
    push_done_locked(ticket, "not connected to the core", action.watched);
    note_locked(std::string(what) + "not connected to the core");
    cv_.notify_all();
    return ticket;
  }
  action.ticket = ticket;
  if (action.kind == ActionKind::kBpAdd || action.kind == ActionKind::kBpDel ||
      action.kind == ActionKind::kBpClear) {
    bp_pending_.push_back(action);  // the copy no longer says what is there
  }
  actions_.push_back(action);
  return ticket;
}

std::uint64_t DebugTarget::submit_named(Action action, const char* what) {
  std::uint64_t ticket = 0;
  {
    std::scoped_lock const lock(mutex_);
    ticket = queue_locked(std::move(action), what);
  }
  session_.wake();
  return ticket;
}

std::uint64_t DebugTarget::submit_bp_add(const kcpc::BpEntry& entry) {
  return submit_bp_add_noted(entry, /*watched=*/false).ticket;
}

std::uint64_t DebugTarget::submit_bp_add_watched(const kcpc::BpEntry& entry) {
  return submit_bp_add_noted(entry, /*watched=*/true).ticket;
}

DebugTarget::AddSent DebugTarget::submit_bp_add_noted(
    const kcpc::BpEntry& entry, bool watched) {
  AddNote note = AddNote::kNone;
  Action action;
  action.kind = ActionKind::kBpAdd;
  action.bp = entry;
  action.watched = watched;
  std::string const what = kind_word(entry.kind);
  std::string const where = name_text(entry);
  std::uint64_t ticket = 0;
  {
    // The note is decided from the newest copy, and the add queued under the
    // same lock. An add is always sent: the core replaces an entry of that
    // name, and the note says so.
    std::scoped_lock const lock(mutex_);
    if (connected_) {
      const ListState& l = lists_[static_cast<int>(ListKind::kBreakpoints)];
      // Current: read, no re-read owed (a change announced, an own edit
      // answered or not), no own edit of the list on its way.
      bool const current = published_bps_ != nullptr && published_bps_->known &&
                           l.answered >= l.dirty && bp_pending_.empty();
      const kcpc::BpEntry* there = nullptr;
      if (current) {
        for (const kcpc::BpEntry& e : published_bps_->entries) {
          if (same_name(e, entry)) {
            there = &e;
            break;
          }
        }
      }
      if (!current) {
        note = AddNote::kMayHaveReplaced;
      } else if (there != nullptr) {
        note = AddNote::kReplaced;
      }
      if (note == AddNote::kReplaced) {
        std::string detail;
        if (!there->condition.empty()) detail = "if " + there->condition;
        if (there->pass_count > 0) {
          if (!detail.empty()) detail += ", ";
          detail += "pass " + std::to_string(there->pass_count);
        }
        // One name can hold several watchpoints (the core's own `wp add`
        // appends): the core replaced them all.
        int const count = debug_bp_same_name(*published_bps_, entry);
        action.done_note =
            count > 1 ? "Breakpoint: replaced all " + std::to_string(count) +
                            " " + what + "s at " + where
                      : "Breakpoint: replaced the " + what + " at " + where +
                            (detail.empty() ? "" : " (" + detail + ")");
      } else if (note == AddNote::kMayHaveReplaced) {
        action.done_note = "Breakpoint: if the core held a " + what + " at " +
                           where + ", this replaced it";
      }
    }
    ticket = queue_locked(std::move(action), "Breakpoint: ");
  }
  session_.wake();
  return {ticket, note};
}

std::uint64_t DebugTarget::submit_bp_del(const kcpc::BpDelRequest& request,
                                         const DebugLists* lists) {
  Action action;
  action.kind = ActionKind::kBpDel;
  action.bp_del = request;
  if (lists != nullptr) {
    // The core deletes every entry of that name; a window deleted a row.
    kcpc::BpEntry name;
    name.kind = request.kind;
    name.addr = request.addr;
    name.len_or_mask = request.len_or_mask;
    int const there = debug_bp_same_name(*lists, name);
    if (there > 1) {
      action.done_note = "Breakpoint: deleted all " + std::to_string(there) +
                         " " + kind_word(request.kind) + "s at " +
                         name_text(name) +
                         " (the core names one by its address)";
    }
  }
  return submit_named(action, "Breakpoint: ");
}

std::uint64_t DebugTarget::submit_bp_clear(std::uint8_t kind) {
  Action action;
  action.kind = ActionKind::kBpClear;
  action.value = kind;
  return submit_named(action, "Breakpoint: ");
}

std::uint64_t DebugTarget::submit_sym_add(word addr, const std::string& name) {
  Action action;
  action.kind = ActionKind::kSymAdd;
  action.addr = addr;
  action.text = name;
  return submit_named(action, "Symbol: ");
}

std::uint64_t DebugTarget::submit_sym_del(const std::string& name) {
  Action action;
  action.kind = ActionKind::kSymDel;
  action.text = name;
  return submit_named(action, "Symbol: ");
}

std::uint64_t DebugTarget::submit_sym_load(const std::string& path) {
  if (dbg::path_has_traversal(path)) {
    // Refused before the path is made absolute (which would fold the ".."
    // away), as the Symbols window and the core's own `sym load` refuse it:
    // no ticket, nothing queued.
    std::scoped_lock const lock(mutex_);
    note_locked("Load .sym: path-traversal-blocked");
    return 0;
  }
  Action action;
  action.kind = ActionKind::kSymLoad;
  // The core resolves a relative path against its own working directory,
  // not this process's: send it absolute (loopback only: the same machine).
  std::error_code ec;
  std::filesystem::path const absolute = std::filesystem::absolute(path, ec);
  action.text = ec ? path : absolute.lexically_normal().string();
  return submit_named(action, "Load .sym: ");
}

std::shared_ptr<const DebugLists> DebugTarget::breakpoint_list() const {
  std::scoped_lock const lock(mutex_);
  return published_bps_;
}

std::shared_ptr<const DebugSymbols> DebugTarget::symbol_table() const {
  std::scoped_lock const lock(mutex_);
  return published_syms_;
}

DebugTarget::Fetched DebugTarget::fetch_breakpoints(
    int timeout_ms, std::shared_ptr<const DebugLists>& out, std::string& why) {
  std::unique_lock lock(mutex_);
  ListState& l = lists_[static_cast<int>(ListKind::kBreakpoints)];
  out = published_bps_;
  if (!connected_) return Fetched::kOffline;
  std::uint64_t const mine = ++l.dirty;
  ++l.waiters;
  lock.unlock();
  session_.wake();
  lock.lock();
  cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&] {
    return !connected_ || l.answered >= mine || l.failed_at >= mine;
  });
  --l.waiters;
  out = published_bps_;
  if (l.answered >= mine) return Fetched::kOk;
  if (!connected_) return Fetched::kOffline;
  if (l.failed_at >= mine) {
    why = l.error;
    return Fetched::kFailed;
  }
  return Fetched::kTimeout;
}

DebugTarget::Fetched DebugTarget::fetch_symbols(
    int timeout_ms, std::shared_ptr<const DebugSymbols>& out,
    std::string& why) {
  std::unique_lock lock(mutex_);
  ListState& l = lists_[static_cast<int>(ListKind::kSymbols)];
  out = published_syms_;
  if (!connected_) return Fetched::kOffline;
  std::uint64_t const mine = ++l.dirty;
  ++l.waiters;
  lock.unlock();
  session_.wake();
  lock.lock();
  cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&] {
    return !connected_ || l.answered >= mine || l.failed_at >= mine;
  });
  --l.waiters;
  out = published_syms_;
  if (l.answered >= mine) return Fetched::kOk;
  if (!connected_) return Fetched::kOffline;
  if (l.failed_at >= mine) {
    why = l.error;
    return Fetched::kFailed;
  }
  return Fetched::kTimeout;
}

bool DebugTarget::idle() const {
  std::scoped_lock const lock(mutex_);
  bool const lists_idle =
      std::none_of(std::begin(lists_), std::end(lists_),
                   [](const ListState& l) { return l.in_flight; });
  return refresh_ == nullptr && actions_.empty() && lists_idle;
}

std::shared_ptr<const DebugSnapshot> DebugTarget::snapshot() const {
  std::scoped_lock const lock(mutex_);
  return published_;
}

std::vector<dbg::Interest> DebugTarget::window_interests() const {
  std::scoped_lock const lock(mutex_);
  if (Clock::now() - window_time_ >=
      std::chrono::milliseconds(timing_.interest_ttl_ms)) {
    return {};
  }
  return window_interests_;
}

DebugState DebugTarget::state() const {
  DebugState s;
  Status const link = session_.status();
  s.control = link.is_controller();
  if (link.link != Link::kConnected) {
    s.why = "not connected to the core";
  } else if (!s.control) {
    s.why = "another client controls the core";
  }
  std::scoped_lock const lock(mutex_);
  if (published_ != nullptr) {
    s.generation = published_->generation;
    s.have_regs = published_->have_regs;
  }
  s.step_running = step_running_.load(std::memory_order_acquire);
  s.refreshes = refreshes_.load(std::memory_order_acquire);
  s.breakpoint_stops = breakpoint_stops_.load(std::memory_order_acquire);
  s.failures = failures_;
  s.last_error = last_error_;
  if (have_landed_) {
    s.age_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                   Clock::now() - landed_)
                   .count();
  }
  s.refresh_ms = refresh_ms_;
  s.refresh_requests = refresh_requests_;
  s.list_reads = list_reads_;
  bool const known[kListKinds] = {
      published_bps_ != nullptr && published_bps_->known,
      published_syms_ != nullptr && published_syms_->known};
  std::string* const out[kListKinds] = {&s.bp_list, &s.sym_list};
  for (int k = 0; k < kListKinds; ++k) {
    if (!connected_) {
      *out[k] = "offline";
    } else if (!lists_[k].error.empty()) {
      *out[k] = "failed";
      if (s.list_error.empty()) s.list_error = lists_[k].error;
    } else {
      *out[k] = known[k] ? "ok" : "unread";
    }
  }
  if (published_bps_ != nullptr)
    s.bp_generation = published_bps_->core_generation;
  if (published_syms_ != nullptr) {
    s.sym_generation = published_syms_->core_generation;
  }
  return s;
}

bool DebugTarget::fetch(const std::vector<dbg::Interest>& interests,
                        int timeout_ms,
                        std::shared_ptr<const DebugSnapshot>& out) {
  std::uint64_t mine = 0;
  {
    std::scoped_lock const lock(mutex_);
    if (!connected_) return false;
    mine = ++asked_;
    ipc_asks_[mine] = interests;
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
  // Answered or not, this request is done: its ranges stop counting (the
  // service stops refreshing for a caller that left), the others' stay.
  ipc_asks_.erase(mine);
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

int DebugTarget::step_wait_ms() const {
  constexpr int kMargin = 2000;
  int const timeout = timing_.step_timeout_ms != 0
                          ? static_cast<int>(timing_.step_timeout_ms)
                          : static_cast<int>(kcpc::kDefaultStepTimeoutMs);
  return timeout + timing_.step_grace_ms + kMargin;
}

bool DebugTarget::wait_step_done(int timeout_ms, std::string& outcome) {
  std::unique_lock lock(mutex_);
  bool const done = cv_.wait_for(
      lock, std::chrono::milliseconds(timeout_ms),
      [this] { return !step_running_.load(std::memory_order_acquire); });
  outcome = step_outcome_;
  return done;
}

}  // namespace remote
