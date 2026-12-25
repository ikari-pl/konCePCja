/* m4.cpp — the M4 Board Device. See docs/hardware/m4-device.md.
 *
 * The silicon half of the golden master src/m4board.cpp: a pure conduit. It
 * accumulates command bytes, latches a completed frame to a mailbox and reports
 * busy (the async STM32), and overlays the host-written response/config buffers
 * on reads of the M4 ROM's &E800/&F400/&FE00 windows — the SmartWatch snoop-
 * and-override pattern. All filesystem/network work is the host's, between
 * frames.
 */

#include "m4.h"

#include <cstring>
#include <new>

#include "state_load.h"

namespace {

// Response window at ROM offset 0x2800 -> &E800; config at 0x3400 -> &F400;
// socket records at 0x3E00 -> &FE00.
constexpr uint16_t kRespBase = 0xE800;
constexpr uint16_t kConfigBase = 0xF400;
constexpr uint16_t kSockInfoBase = 0xFE00;

struct m4_state {
  uint8_t plugged = 0;
  uint8_t slot = 6;           // upper-ROM slot the M4 ROM answers in
  uint8_t upper_rom_off = 0;  // snooped GA config bit 3 (ROM-enable)
  uint8_t rom_select = 0;     // snooped &DFxx ROM number
  bool io_prev = false;       // previous cycle was an owned I/O write

  // Command protocol.
  uint16_t acc_len = 0;
  uint8_t acc[M4_FRAME_MAX] = {0};
  uint8_t busy = 0;
  M4Pending pending = {};
  uint8_t pending_valid = 0;
  uint16_t last_cmd = 0;

  // Host-written read overlays (device state, serialized). Once a response
  // has landed the whole window is the board's, zero past the answer; only the
  // first config_len bytes of the config overlay the ROM.
  uint8_t response[M4_RESPONSE_SIZE] = {0};
  uint16_t response_len = 0;
  uint8_t config[M4_CONFIG_SIZE] = {0};
  uint16_t config_len = 0;

  // New in version 3: `held` stays the first of them (kV2Head).
  uint8_t held = 0;  // the answer is still being worked out (m4_hold)
  uint8_t sock_info[M4_SOCKINFO_SIZE] = {0};

  // Live wiring (never serialized): MUST stay last.
  const uint8_t* rom = nullptr;
  size_t rom_len = 0;
};

m4_state* self_of(void* self) { return static_cast<m4_state*>(self); }

// Latch the accumulated frame for the host (spec §3, step 1). A frame shorter
// than 3 bytes is discarded (m4board_execute, :2591); if the mailbox is still
// full the execute is held — the CPC cannot outrun the coprocessor.
void latch_execute(m4_state* m) {
  if (m->pending_valid) {
    // The host has not drained the last frame yet. Drop THIS frame whole —
    // never leave its bytes in the accumulator, or the next command is built
    // from this one's tail and both are lost. That merge is what corrupted
    // every directory listing: frames arrived as 23/52/20 bytes of spliced
    // commands, decoded to a nonsense opcode, and the CPC got a zero-filled
    // response back, which the ROM printed as garbage.
    m->acc_len = 0;
    return;
  }
  if (m->acc_len >= 3) {
    m->pending.cmd = static_cast<uint16_t>(m->acc[1] | (m->acc[2] << 8));
    m->pending.len = m->acc_len;
    std::memcpy(m->pending.frame, m->acc, m->acc_len);
    m->pending_valid = 1;
    m->busy = 1;
    m->last_cmd = m->pending.cmd;
  }
  m->acc_len = 0;  // the accumulator drains on every execute (:2783)
}

// The M4 ROM is paged into &C000-&FFFF right now.
bool rom_selected(const m4_state* m) {
  return m->rom != nullptr && !m->upper_rom_off && m->rom_select == m->slot;
}

void m4_tick(void* self, const Bus* __restrict in, Bus* __restrict out) {
  m4_state* m = self_of(self);
  if (!m->plugged) return;

  // Snoop the ROM enable + ROM select the memory Device latches, so the Device
  // knows when its ROM (and its overlay windows) are visible (spec §2).
  const bool io_wr = in->cpu.iorq && !in->cpu.m1 && in->cpu.wr;
  if (io_wr) {
    if ((in->cpu.addr & 0xC000) == 0x4000 && (in->cpu.data >> 6) == 2)
      m->upper_rom_off = (in->cpu.data >> 3) & 1;  // GA mode/ROM config
    if ((in->cpu.addr & 0x2000) == 0)
      m->rom_select = in->cpu.data;  // &DFxx upper-ROM select
  }

  // Command ports, edge-latched (one byte / one execute per access, spec §1).
  const bool cmd_wr = io_wr && (in->cpu.addr & 0xFF00) == 0xFE00 &&
                      (in->cpu.addr & 0xFF) == 0x00;
  const bool exec_wr = io_wr && (in->cpu.addr & 0xFF00) == 0xFC00;
  // A long job (m4_hold): the ROM reads the answer straight after the execute,
  // so the CPU waits there, and at the next execute, until the answer is in.
  if (m->held && exec_wr) {
    out->cpu.wait = true;
    return;
  }
  const bool owned = cmd_wr || exec_wr;
  const bool edge = owned && !m->io_prev;
  m->io_prev = owned;
  if (edge) {
    if (cmd_wr) {
      if (m->acc_len < M4_FRAME_MAX) m->acc[m->acc_len++] = in->cpu.data;
    } else {
      latch_execute(m);
    }
  }

  // Read overlays on the M4 ROM's windows (spec §2): drive the response/config
  // byte under romdis, keeping the caller ROM image immutable.
  if (in->cpu.mreq && in->cpu.rd && !in->cpu.rfsh && rom_selected(m)) {
    const uint16_t a = in->cpu.addr;
    if (m->busy && a >= kRespBase && a - kRespBase < M4_RESPONSE_SIZE) {
      // Busy sentinel (beads-315e, beads-bx36): while the coprocessor is
      // working, the WHOLE response window reads 0xFF ("not ready"), not just
      // the status byte. The M4 ROM's ready-poll watches the TAIL of the
      // response it expects — the last byte of a directory entry, not &E800 —
      // waiting for it to stop reading as blank ROM. Guarding only &E800
      // let a previous same-length response satisfy that poll instantly, and
      // the ROM copied five stale bytes ("READM" where "GAMES" belonged)
      // before the host's answer landed at the frame boundary.
      // m4_complete_response clears busy and the window serves real bytes.
      out->cpu.romdis = true;
      out->cpu.data = 0xFF;
      if (m->held) out->cpu.wait = true;
    } else if (m->response_len != 0 && a >= kRespBase &&
               a - kRespBase < M4_RESPONSE_SIZE) {
      out->cpu.romdis = true;
      out->cpu.data = m->response[a - kRespBase];
    } else if (a >= kConfigBase && a - kConfigBase < m->config_len) {
      out->cpu.romdis = true;
      out->cpu.data = m->config[a - kConfigBase];
    } else if (a >= kSockInfoBase && a - kSockInfoBase < M4_SOCKINFO_SIZE) {
      out->cpu.romdis = true;
      out->cpu.data = m->sock_info[a - kSockInfoBase];
    }
  }
}

void m4_dev_reset(void* self) {
  m4_state* m = self_of(self);
  // m4board_reset (:2556): drain the protocol; slot/plugged/ROM persist.
  m->acc_len = 0;
  m->busy = 0;
  m->pending_valid = 0;
  m->pending = M4Pending{};
  m->last_cmd = 0;
  std::memset(m->response, 0, sizeof(m->response));
  m->response_len = 0;
  std::memset(m->config, 0, sizeof(m->config));
  m->config_len = 0;
  m->held = 0;
  std::memset(m->sock_info, 0, sizeof(m->sock_info));
  m->io_prev = false;
}

// Serialize everything BEFORE the live ROM wiring (spec §4).
constexpr size_t kSaveBytes = offsetof(m4_state, rom);

// The version 2 blob ended after config_len (and the padding `rom` needs).
constexpr size_t kV2Head = offsetof(m4_state, held);
constexpr size_t kV2Bytes =
    (kV2Head + alignof(m4_state) - 1) / alignof(m4_state) * alignof(m4_state);

// The version 1 blob: version 2's fields, with a 0x600 byte response window.
constexpr size_t kV1Response = 0x600;
constexpr size_t kV1Cut = M4_RESPONSE_SIZE - kV1Response;
constexpr size_t kV1Bytes = kV2Bytes - kV1Cut;
static_assert(kV1Cut % alignof(m4_state) == 0,
              "the fields after the window keep their alignment");

size_t m4_dev_state_size(const void* /*unused*/) { return kSaveBytes + 1; }
void m4_save(const void* self, void* buf) {
  uint8_t* b = static_cast<uint8_t*>(buf);
  b[0] = 3;
  std::memcpy(b + 1, self, kSaveBytes);
}
void m4_load(void* self, const void* buf) {
  const uint8_t* b = static_cast<const uint8_t*>(buf);
  if (b[0] < 1 || b[0] > 3) return;
  // plugged and slot are straps the host sets once, when it attaches the M4
  // ROM (nothing re-applies them per frame): board wiring, kept across a
  // load like the ROM pointer, so a snapshot saved with the M4 off (or in
  // another slot) cannot unplug or move it for the rest of the session.
  m4_state* m = static_cast<m4_state*>(self);
  const uint8_t plugged = m->plugged;
  const uint8_t slot = m->slot;
  if (b[0] == 1) {
    constexpr size_t kHead = offsetof(m4_state, response) + kV1Response;
    uint8_t* to = static_cast<uint8_t*>(self);
    std::memcpy(to, b + 1, kHead);
    std::memset(to + kHead, 0, kV1Cut);
    std::memcpy(to + kHead + kV1Cut, b + 1 + kHead, kV2Head - kV1Cut - kHead);
  } else if (b[0] == 2) {
    std::memcpy(self, b + 1, kV2Head);
  } else {
    std::memcpy(self, b + 1, kSaveBytes);
  }
  if (b[0] < 3) {
    m->held = 0;
    std::memset(m->sock_info, 0, sizeof(m->sock_info));
  }
  m->plugged = plugged;
  m->slot = slot;
  hw_load::norm_bool(m->io_prev);
  // The blob can come from a file (the .SNA KCDV chunk): lengths stay
  // within their buffers.
  if (m->acc_len > M4_FRAME_MAX) m->acc_len = 0;
  if (m->pending.len > M4_FRAME_MAX) {
    m->pending_valid = 0;
    m->pending.len = 0;
  }
  if (m->response_len > M4_RESPONSE_SIZE) m->response_len = 0;
  if (m->config_len > M4_CONFIG_SIZE) m->config_len = 0;
  if (m->held) {
    // The host job behind it does not travel with the state: answer with an
    // error, or the CPU would wait for ever.
    std::memset(m->response, 0, sizeof(m->response));
    m->response[0] = 0xFF;
    m->response[3] = 0xFF;
    m->response_len = 4;
    m->held = 0;
    m->busy = 0;
  }
}

}  // namespace

extern "C" {

size_t m4_state_size(void) { return sizeof(m4_state); }

int m4_state_fits(const void* buf, size_t len) {
  if (len == 0) return 0;
  const uint8_t version = *static_cast<const uint8_t*>(buf);
  return (version == 3 && len == kSaveBytes + 1) ||
         (version == 2 && len == kV2Bytes + 1) ||
         (version == 1 && len == kV1Bytes + 1);
}

Device m4_init(void* storage) {
  // The pointer is stored in Device::self (void*), so it cannot be const.
  // NOLINTNEXTLINE(misc-const-correctness)
  m4_state* m = new (storage) m4_state();
  return Device{m,       "m4",   m4_tick, m4_dev_reset, m4_dev_state_size,
                m4_save, m4_load};
}

void m4_peek(const Device* dev, M4Regs* out) {
  const m4_state* m = static_cast<const m4_state*>(dev->self);
  out->plugged = m->plugged;
  out->slot = m->slot;
  out->busy = m->busy;
  out->cmd_count = m->acc_len;
  out->response_len = m->response_len;
  out->last_cmd = m->last_cmd;
}

void m4_attach_rom(const Device* dev, const uint8_t* rom16k, size_t len) {
  m4_state* m = static_cast<m4_state*>(dev->self);
  m->rom = rom16k;
  m->rom_len = len;
}

void m4_set_slot(const Device* dev, int slot) {
  static_cast<m4_state*>(dev->self)->slot = static_cast<uint8_t>(slot & 0xFF);
}

void m4_set_plugged(const Device* dev, int on) {
  static_cast<m4_state*>(dev->self)->plugged = on ? 1 : 0;
}

const uint8_t* m4_command_waiting(const Device* dev) {
  return &static_cast<const m4_state*>(dev->self)->pending_valid;
}

int m4_pending_command(const Device* dev, M4Pending* out) {
  m4_state* m = static_cast<m4_state*>(dev->self);
  if (!m->pending_valid) return 0;
  if (out != nullptr) *out = m->pending;
  m->pending_valid = 0;
  return 1;
}

void m4_complete_response(const Device* dev, const uint8_t* buf, uint16_t len) {
  m4_state* m = static_cast<m4_state*>(dev->self);
  const uint16_t cap = static_cast<uint16_t>(M4_RESPONSE_SIZE);
  const uint16_t n = len < cap ? len : cap;
  std::memset(m->response, 0, sizeof(m->response));
  if (buf != nullptr && n > 0) std::memcpy(m->response, buf, n);
  m->response_len = n;
  m->held = 0;
  m->busy = 0;  // the coprocessor answered; the CPC may read the window
}

void m4_hold(const Device* dev) {
  m4_state* m = static_cast<m4_state*>(dev->self);
  m->held = 1;
  m->busy = 1;
}

int m4_held(const Device* dev) {
  return static_cast<const m4_state*>(dev->self)->held;
}

void m4_write_sockinfo(const Device* dev, const uint8_t* buf) {
  m4_state* m = static_cast<m4_state*>(dev->self);
  std::memcpy(m->sock_info, buf, sizeof(m->sock_info));
}

void m4_write_config(const Device* dev, const uint8_t* buf, uint16_t len) {
  m4_state* m = static_cast<m4_state*>(dev->self);
  const uint16_t cap = static_cast<uint16_t>(M4_CONFIG_SIZE);
  const uint16_t n = len < cap ? len : cap;
  if (buf != nullptr && n > 0) std::memcpy(m->config, buf, n);
  m->config_len = n;
}

}  // extern "C"
