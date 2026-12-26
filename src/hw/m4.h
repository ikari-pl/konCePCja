/* m4.h — the M4 Board as a Device. THE SPEC: docs/hardware/m4-device.md.
 * A command/response coprocessor on the expansion port: OUT &FE00 accumulates
 * command bytes, OUT &FCxx latches the frame for the host to execute, and the
 * result is read back through a RAM overlay on the M4 ROM's &E800 window. The
 * board's STM32 is genuinely asynchronous, so the Device latches + reports busy
 * and the host executes the filesystem/network work between frames (§3). */
#ifndef KONCPC_HW_M4_H
#define KONCPC_HW_M4_H

#include <stddef.h>
#include <stdint.h>

#include <cstdint>

#include "device.h"

#ifdef __cplusplus
extern "C" {
#endif

enum : std::uint16_t {
  // &E800-&F1FF. The ROM asks for 0x800 bytes at a time and C_READ2 puts 8 in
  // front of them; the ROM's own workspace starts at &F200.
  M4_RESPONSE_SIZE = 0xA00,
  M4_CONFIG_SIZE = 128,
  // Five 16 byte records at &FE00: the DNS lookup's, then sockets 1-4.
  M4_SOCKINFO_SIZE = 80,
  M4_FRAME_MAX = 4096
};

typedef struct M4Regs {
  uint8_t plugged;
  uint8_t slot;          /* upper-ROM slot the M4 ROM answers in (default 6) */
  uint8_t busy;          /* a command is latched, awaiting the host */
  uint16_t cmd_count;    /* accumulator length */
  uint16_t response_len; /* bytes in the response window */
  uint16_t last_cmd;     /* last latched 16-bit command */
} M4Regs;

/* The latched command frame the host drains and executes (spec §3). */
typedef struct M4Pending {
  uint16_t cmd;                /* buf[1] | buf[2]<<8 */
  uint16_t len;                /* frame length */
  uint8_t frame[M4_FRAME_MAX]; /* the accumulated bytes */
} M4Pending;

size_t m4_state_size(void);
/* Whether a saved state of `len` bytes is one m4 load() takes: this build's,
 * or an older one: version 2 had no socket records, version 1 also a 0x600
 * byte response window. */
int m4_state_fits(const void* buf, size_t len);
/* The mailbox's "command waiting" line, as a stable pointer into the Device's
 * state: non-zero while a latched frame awaits the host. The Machine polls it
 * per cycle to fire the host service with coprocessor latency (µs, like the
 * real STM32) instead of frame latency (20ms) — the M4 ROM's poll loops time
 * out and print garbage at frame latency. Read-only for the caller. */
const uint8_t* m4_command_waiting(const Device* dev);
Device m4_init(void* storage);
void m4_peek(const Device* dev, M4Regs* out);

/* The M4's 16K upper ROM (caller-owned live wiring, like every ROM). */
void m4_attach_rom(const Device* dev, const uint8_t* rom16k, size_t len);
void m4_set_slot(const Device* dev, int slot);
void m4_set_plugged(const Device* dev, int on);

/* Deferred bridge (spec §3): the ONLY path filesystem/network results enter.
 * m4_pending_command removes and returns the latched frame (0 if none);
 * m4_complete_response fills the &E800 window and clears busy;
 * m4_write_config fills the &F400 config overlay (C_CONFIG results).
 * m4_hold says the drained command needs longer (a download): the CPU then
 * waits where it reads the answer, while the rest of the machine runs on, until
 * m4_complete_response. m4_held is 0 again once answered, reset or loaded over.
 * m4_write_sockinfo fills the socket records at &FE00 (M4_SOCKINFO_SIZE). */
int m4_pending_command(const Device* dev, M4Pending* out);
void m4_complete_response(const Device* dev, const uint8_t* buf, uint16_t len);
void m4_write_config(const Device* dev, const uint8_t* buf, uint16_t len);
void m4_hold(const Device* dev);
int m4_held(const Device* dev);
void m4_write_sockinfo(const Device* dev, const uint8_t* buf);

#ifdef __cplusplus
}
#endif

#endif /* KONCPC_HW_M4_H */
