#pragma once

#ifdef KONCPC_ULTRA
#include <array>
#include <atomic>
#include <bitset>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "client.hpp"
#include "hw/fdc.h"

// CoPyCat is a live, optional host attachment. Only the worker touches the
// client after acquisition. A selected I/O cycle is the one-slot mailbox.
class UltraPorts {
 public:
  struct Local {
    bool serial, m4, symbiface, mf2, amdrum, magnum;
  };
  struct Drives {
    enum Source { Image, None, DS0, DS1 };
    std::array<Source, 2> source{Image, Image};
    std::array<bool, 2> write{};
    bool physical(uint8_t unit) const {
      return source[unit] == DS0 || source[unit] == DS1;
    }
    static Drives parse(const std::string& a, const std::string& b,
                        const std::string& write_a, const std::string& write_b);
  };
  struct Config {
    std::bitset<65536> io;
    bool write;
    bool joy;
    Drives drives{};
    bool conflicts(Local local) const;
    static Config parse(const std::string& ports, const std::string& write,
                        const std::string& joy, Drives drives);
    static Config parse(const std::string& ports, const std::string& write,
                        const std::string& joy) {
      return parse(ports, write, joy, {});
    }
  };

  static bool accepts_image(uint8_t unit);
  void attach_drives(const Device* fdc);
  static std::unique_ptr<UltraPorts> from_environment(Local local);
  UltraPorts(Config config,
             std::unique_ptr<copycat::ultra::Transport> transport);
  ~UltraPorts();
  Device device();
  void disconnect();
  void stop();
  void check_local(Local local);
  bool active() const;
  uint8_t keys(uint8_t row, uint8_t local) const;

 private:
  void tick(const CpuBus& in, CpuBus& out);
  void run(copycat::ultra::Client& client);
  void transfer(FdcPacket& packet);
  void service_disk(copycat::ultra::Client& client);
  enum class Phase { Idle, Pending, Disk, Done, Offline };
  FdcPacket disk_{};
  Config config_;
  std::atomic<uint8_t> joy1_{0xff}, joy2_{0xff};
  std::atomic<Phase> phase_{Phase::Idle};
  std::mutex mutex_;
  std::condition_variable wake_;
  uint16_t address_ = 0;
  bool writing_ = false;
  bool selected_ = false;  // emulation thread only
  uint8_t value_ = 0;
  std::thread worker_;
};
#endif
