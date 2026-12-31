#pragma once

#include <string>

#include "hw_views.h"

std::string asic_dump_dma(const asic_t& view);
std::string asic_dump_dma_channel(const asic_t& view, int channel);
std::string asic_dump_sprites(const asic_t& view);
std::string asic_dump_sprite(const asic_t& view, int index);
std::string asic_dump_interrupts(const asic_t& view);
std::string asic_dump_palette(const asic_t& view);
std::string asic_dump_all(const asic_t& view);

// For the UI thread, every frame: a copy of the ASIC view made between two
// frames, at most a frame old. It never waits for a running machine.
asic_t asic_view();

// The frame runner's half (frame_epilogue()): makes that copy, if wanted.
void asic_view_service_frame();
