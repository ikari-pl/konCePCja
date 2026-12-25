#include "remote_input.h"

#include <chrono>
#include <utility>

#include "cpc_key_tables.h"

namespace remote {

namespace {

constexpr int kRows = 10;  // the rows the CPC scans
// The same notice is not repeated sooner than this.
constexpr std::int64_t kNoticeEveryMs = 3000;

void add_line(std::vector<kcpc::KeyRequest>& out, byte scancode, bool down) {
  int const row = scancode >> 4;
  if (row >= kRows) return;
  kcpc::KeyRequest k;
  k.row = static_cast<std::uint8_t>(row);
  k.bit = static_cast<std::uint8_t>(scancode & 7);
  k.down = down ? 1 : 0;
  out.push_back(k);
}

// The ~NAME~ token for a CPC key, or empty when no token names it.
std::string token_for(CPC_KEYS key) {
  for (const auto& [name, value] : cpc_key_names()) {
    if (value == key) return "~" + name + "~";
  }
  std::string token;
  for (const auto& [ch, value] : cpc_char_to_key()) {
    if (value == key && ch != '~') {
      token.assign(1, ch);
      break;
    }
  }
  return token;
}

std::int64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

}  // namespace

std::vector<kcpc::KeyRequest> key_lines_with(
    CPCScancode key, bool pressed, std::optional<CPCScancode> modifiers) {
  std::vector<kcpc::KeyRequest> out;
  if (static_cast<byte>(key) == 0xff) return out;
  auto const line = static_cast<byte>(key);
  // The modifiers go before a pressed key and after a released one (see
  // "Order" in the header). When the key is SHIFT or CONTROL itself, its line
  // is among them.
  bool const own_line =
      !modifiers || (line != kShiftScancode && line != kControlScancode);
  if (own_line && !pressed) add_line(out, line, false);
  if (modifiers) {
    add_line(out, kShiftScancode, (*modifiers & MOD_CPC_SHIFT) != 0);
    add_line(out, kControlScancode, (*modifiers & MOD_CPC_CTRL) != 0);
  }
  if (own_line && pressed) add_line(out, line, true);
  return out;
}

std::vector<std::string> autocmd_to_text(const std::string& autocmd,
                                         std::size_t max_bytes, int& skipped) {
  skipped = 0;
  std::vector<std::string> chunks;
  std::string chunk;
  auto add = [&](const std::string& unit) {
    if (unit.empty()) return;
    if (!chunk.empty() && chunk.size() + unit.size() > max_bytes) {
      chunks.push_back(std::move(chunk));
      chunk.clear();
    }
    chunk += unit;
  };
  bool escaped = false;  // '\a': the next byte is a CPC key code
  bool command = false;  // '\f': the next byte is an emulator command
  for (char const c : autocmd) {
    if (c == '\a') {
      escaped = true;
      continue;
    }
    if (c == '\f') {
      command = true;
      continue;
    }
    if (command) {
      // KONCPC_* commands act on the frontend's own machine; TEXT has none.
      command = false;
      ++skipped;
    } else if (escaped) {
      escaped = false;
      auto const code = static_cast<unsigned char>(c);
      std::string const token =
          isCPCKey(code) ? token_for(static_cast<CPC_KEYS>(code)) : "";
      if (token.empty()) {
        ++skipped;
      } else {
        add(token);
      }
    } else if (c != '~') {
      // The core skips what its keyboard cannot type, as the local queue
      // does; a '~' would open a token there, and is not a CPC key either.
      add(std::string(1, c));
    }
  }
  if (!chunk.empty()) chunks.push_back(std::move(chunk));
  return chunks;
}

// Focus loss lets go of exactly the lines this frontend holds (KEY ups from
// the session's shadow; nothing when it holds none), never KEYS_RELEASE,
// which would also let go of keys another client, the core's text IPC or
// its typing queue holds (the maintainer's narrowing of decision D-H).
// KEYS_RELEASE stays for what the frontend cannot know it holds: a release
// dropped from a full queue, or one the core did not answer.
constexpr InputOp::Kind kFocusRelease = InputOp::Kind::kReleaseOwn;

RemoteInputSink::RemoteInputSink(Session& session, Notice notice)
    : session_(session), notice_(std::move(notice)) {}

void RemoteInputSink::key(CPCScancode key, bool pressed,
                          bool release_modifiers) {
  // No keyboard manager here (see "Timing" in the header): key() and
  // key_direct() send the same lines.
  key_direct(key, pressed, release_modifiers);
}

void RemoteInputSink::key_direct(CPCScancode key, bool pressed,
                                 bool release_modifiers) {
  if (static_cast<byte>(key) == 0xff) return;
  InputQueued queued = InputQueued::kQueued;
  {
    // Held across the queueing: two threads' keys reach the core in the
    // order the modifiers were worked out in.
    std::scoped_lock const lock(keys_mutex_);
    std::optional<CPCScancode> modifiers =
        pressed ? modifiers_.press(key) : modifiers_.release(key);
    if (!pressed && !release_modifiers) modifiers.reset();
    std::vector<InputOp> event;
    for (const kcpc::KeyRequest& k : key_lines_with(key, pressed, modifiers)) {
      InputOp op;
      op.kind = InputOp::Kind::kKey;
      op.key = k;
      event.push_back(op);
    }
    if (event.empty()) return;
    queued = session_.post_input(std::move(event));
  }
  // Said for what the user did, not for each release that follows it.
  if (queued != InputQueued::kQueued && pressed) tell(queued);
}

void RemoteInputSink::type_autocmd(const std::string& text) { type_text(text); }

void RemoteInputSink::type_keys(const std::string& text) {
  // TEXT is this syntax already.
  if (text.empty()) return;
  InputOp op;
  op.kind = InputOp::Kind::kText;
  op.text = text;
  {
    std::scoped_lock const lock(mutex_);
    op.paste = ++next_paste_;
    if (op.paste == 0) op.paste = ++next_paste_;
  }
  std::vector<InputOp> event;
  event.push_back(std::move(op));
  post(std::move(event));
}

InputQueued RemoteInputSink::type_text(const std::string& autocmd,
                                       std::size_t* cut_at) {
  // Well inside TEXT's 64 KiB string, and small enough that one request
  // never holds the session thread for long.
  constexpr std::size_t kTextChunk = 1024;
  int skipped = 0;
  std::vector<std::string> chunks =
      autocmd_to_text(autocmd, kTextChunk, skipped);
  std::uint32_t paste = 0;
  {
    std::scoped_lock const lock(mutex_);
    paste = ++next_paste_;
    if (paste == 0) paste = ++next_paste_;
  }
  std::vector<InputOp> event;
  std::size_t bytes = 0;
  bool cut = false;
  for (std::string& chunk : chunks) {
    if (bytes + chunk.size() > kMaxPasteBytes) {
      cut = true;
      break;
    }
    bytes += chunk.size();
    InputOp op;
    op.kind = InputOp::Kind::kText;
    op.text = std::move(chunk);
    op.paste = paste;
    event.push_back(std::move(op));
  }
  if (skipped > 0) {
    session_.note_dropped(static_cast<std::uint64_t>(skipped),
                          DropReason::kSkippedText);
    if (notice_) {
      notice_(std::to_string(skipped) +
              " key(s) not sent: the remote core types only keys a ~KEY~ "
              "token names (no CONTROL+letter, no emulator commands)");
    }
  }
  if (cut_at != nullptr) *cut_at = cut ? bytes : 0;
  if (cut && notice_) {
    notice_("The paste was cut at " + std::to_string(kMaxPasteBytes / 1024) +
            " KiB: the remote core takes no more at once");
  }
  return event.empty() ? InputQueued::kQueued : post(std::move(event));
}

void RemoteInputSink::release_all() {
  InputOp op;
  op.kind = kFocusRelease;
  std::scoped_lock const lock(keys_mutex_);
  modifiers_.clear();
  session_.post_input(std::move(op));
}

InputQueued RemoteInputSink::post(std::vector<InputOp> event) {
  InputQueued const queued = session_.post_input(std::move(event));
  if (queued != InputQueued::kQueued) tell(queued);
  return queued;
}

void RemoteInputSink::tell(InputQueued why) {
  if (!notice_) return;
  {
    std::scoped_lock const lock(mutex_);
    std::int64_t const now = now_ms();
    if (why == last_notice_ && now - last_notice_ms_ < kNoticeEveryMs) return;
    last_notice_ = why;
    last_notice_ms_ = now;
  }
  switch (why) {
    case InputQueued::kObserver:
      notice_("Another client controls the core: take control to type into it");
      break;
    case InputQueued::kNotConnected:
      notice_("Not connected to the core: input is not sent");
      break;
    case InputQueued::kFull:
      notice_("The core is not keeping up: input dropped");
      break;
    case InputQueued::kQueued:
      break;
  }
}

}  // namespace remote
