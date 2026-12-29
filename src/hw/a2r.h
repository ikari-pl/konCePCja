/* a2r.h — Applesauce A2R (v3 RWCP flux) → in-memory SCP transcoder.
 *
 * The flux decoder (src/hw/flux) speaks SCP only. A2R is the same *kind* of
 * artifact — raw flux transition timings — just a different container, so we
 * transcode rather than write a second decoder: parse the A2R3 RWCP capture and
 * emit an SCP byte image that flux_scp_* consumes unchanged.
 *
 * Only side-0 timing captures are emitted (the decoder is side-0 only). A2R's
 * tick is in the file (RWCP resolution, in ps). A whole multiple of 25 ns goes
 * into the SCP resolution byte (125 ns = 4) and the flux values copy across;
 * any other tick, such as Applesauce's default 62.5 ns, is converted to 25 ns
 * ticks.
 *
 * This is a container transcode, NOT an encoding conversion: an Apple-GCR A2R
 * transcodes fine but still won't decode (the MFM decoder finds no sectors).
 */
#ifndef HW_A2R_H
#define HW_A2R_H

#include <cstddef>
#include <cstdint>
#include <vector>

enum : std::int8_t {
  A2R_E_NOT_A2R = -1,     /* missing "A2R3" signature                        */
  A2R_E_UNSUPPORTED = -2, /* A2R2/STRM, a non-timing (bit) capture only, or a
                           * tick length MFM cannot be read at               */
  A2R_E_TRUNCATED = -3,   /* a chunk / capture entry runs past the buffer    */
  A2R_E_NO_FLUX = -4,     /* no usable side-0 timing capture found           */
};

/* Transcode `a2r`/`len` into `out` (an SCP image). Returns 0 on success or a
 * negative A2R_E_* code; on error `out` is left empty. */
int a2r_to_scp(const uint8_t* a2r, size_t len, std::vector<uint8_t>& out);

#endif  // HW_A2R_H
