#pragma once

// The host's half of a machine for emulator_reset(): RAM, the bank tables that
// point into it and a video plugin with a palette to set. All of it is put
// back at the end of the scope.

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <vector>

#include "hw_views.h"
#include "koncepcja.h"
#include "video_plugin.h"

extern t_CRTC CRTC;
extern t_GateArray GateArray;
extern std::atomic<size_t> g_host_ram_bytes;
extern std::atomic<bool> g_machine_memory_ready;
extern byte* pbRAM;
extern byte* membank_read[4];
extern byte* membank_write[4];
extern video_plugin* vid_plugin;

class ResetHost {
 public:
  explicit ResetHost(size_t ram_bytes) : ram_(ram_bytes) {
    std::copy_n(membank_read, 4, read_);
    std::copy_n(membank_write, 4, write_);
    stub_.set_palette = [](HostColor*) {};
    vid_plugin = &stub_;
    pbRAM = ram_.data();
    g_host_ram_bytes.store(ram_bytes);
    g_machine_memory_ready.store(true);
  }
  ~ResetHost() {
    g_machine_memory_ready.store(ready_);
    g_host_ram_bytes.store(host_ram_bytes_);
    pbRAM = pb_ram_;
    vid_plugin = plugin_;
    GateArray.RAM_bank = 255;  // rebuild the bank table: it points into ram_
    ga_memory_manager();
    GateArray = gate_array_;
    std::copy_n(read_, 4, membank_read);
    std::copy_n(write_, 4, membank_write);
    CRTC = crtc_;
  }
  ResetHost(const ResetHost&) = delete;
  ResetHost& operator=(const ResetHost&) = delete;

 private:
  std::vector<byte> ram_;
  video_plugin stub_{};
  byte* pb_ram_ = pbRAM;
  size_t host_ram_bytes_ = g_host_ram_bytes.load();
  bool ready_ = g_machine_memory_ready.load();
  video_plugin* plugin_ = vid_plugin;
  t_CRTC crtc_ = CRTC;
  t_GateArray gate_array_ = GateArray;
  byte* read_[4];
  byte* write_[4];
};
