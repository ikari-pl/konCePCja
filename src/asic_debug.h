#pragma once

#include <string>

#include "hw_views.h"

std::string asic_dump_dma();
std::string asic_dump_dma_channel(int channel);
std::string asic_dump_sprites();
std::string asic_dump_sprite(int index);
std::string asic_dump_interrupts();
std::string asic_dump_palette();
std::string asic_dump_all();

// For the UI thread, every frame: a copy of the ASIC view made between two
// frames, at most a frame old. It never waits for a running machine. (The
// dumps above read the view itself: only for whoever holds the machine.)
asic_t asic_view();

// The frame runner's half (frame_epilogue()): makes that copy, if wanted.
void asic_view_service_frame();
