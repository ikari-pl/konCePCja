/* konCePCja - Amstrad CPC Emulator
   Cheetah AmDrum - 8-bit DAC on port &FFxx

   The host side holds the switch only: the DAC itself is src/hw/amdrum.cpp,
   which gets it once a frame.
*/

#pragma once

struct AmDrum {
  bool enabled = false;
};

extern AmDrum g_amdrum;
