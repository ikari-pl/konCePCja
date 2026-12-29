#ifdef KONCPC_ULTRA
#include "ultra_ports.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

#include "flux_ingest.h"
#include "flux_save.h"
#include "hw/flux.h"
#include "hw/flux_synth.h"
#include "koncepcja.h"
#include "slotshandler.h"
#include "subcycle/machine.h"

namespace {
using copycat::ultra::Bytes;
using namespace std::chrono_literals;

struct Trace {
  std::atomic<int> renew{0};
  std::atomic<bool> closed{false};
  int releases = 0;
  bool busy = false, fault = false;
  std::vector<Bytes> cycles;
  std::vector<Bytes> disk_commands;
  std::vector<std::vector<fluxsynth::Sector>> platter;
  std::array<Bytes, 2> media{Bytes(512, 0x68), Bytes(512, 0x7d)};
  std::atomic<uint8_t> disk_error{0};
  std::atomic<int> motor_stops{0};
};

// Exercise the real client framing, grant and data paths. Inspect the trace
// only after UltraPorts has joined the worker (except atomic renewal count).
class Fake : public copycat::ultra::Transport {
 public:
  explicit Fake(Trace& trace) : trace_(trace) {}
  ~Fake() override { trace_.closed = true; }
  Bytes exchange(const Bytes& request) override {
    const auto op = request.at(1);
    uint8_t value = 0;
    if ((op == 0x40 || op == 0x41) && request.at(4) >= 0x44) {
      if (!owned_) throw std::runtime_error("disk access without grant");
      value = disk(request.at(4), op == 0x41, request.at(5));
    } else if (op == 0x40) {
      switch (request.at(4)) {
        case 0:
          value = owned_ || trace_.busy ? 0xa1 : 0xa0;
          break;
        case 0x10:
          value = 0xde;
          break;
        case 0x11:
          value = 0xef;
          break;
        default:
          throw std::runtime_error("unexpected register");
      }
    } else if (op == 0x41) {
      switch (request.at(5)) {
        case 0xa5:
          owned_ = true;
          break;
        case 0x5a:
          ++trace_.renew;
          break;
        case 0:
          ++trace_.releases;
          owned_ = false;
          break;
      }
    } else {
      if (!owned_) throw std::runtime_error("missing grant");
      trace_.cycles.emplace_back(request.begin() + 4, request.end() - 1);
      if (trace_.fault) return {};
      std::this_thread::sleep_for(1ms);
      value = 0x5b;
    }
    Bytes reply{0xa5, uint8_t(op | 128), uint8_t(op == 0x11 ? 1 : 2), 0, 0};
    if (op != 0x11) reply.push_back(value);
    uint8_t sum = 0;
    for (size_t i = 1; i < reply.size(); ++i) sum ^= reply[i];
    reply.push_back(sum);
    return reply;
  }

 private:
  std::array<uint8_t, 0x55> reg_{};
  Bytes buffer_;
  size_t cursor_ = 0;
  uint8_t disk(uint8_t reg, bool write, uint8_t value) {
    if (!write) {
      if (reg == 0x44) return 0x88 | reg_[reg];
      if (reg == 0x50) return buffer_.at(cursor_++);
      if (reg == 0x53 || reg == 0x54) {
        uint16_t crc = 0xffff;
        for (auto v : buffer_) {
          crc ^= uint16_t(v) << 8;
          for (int i = 0; i < 8; i++)
            crc = uint16_t((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
        }
        return reg == 0x53 ? uint8_t(crc) : uint8_t(crc >> 8);
      }
      return reg_.at(reg);
    }
    reg_.at(reg) = value;
    if (reg == 0x4f) buffer_.clear();
    if (reg == 0x50) buffer_.push_back(value);
    if (reg != 0x51) return 0;
    uint8_t select = reg_[0x46];
    auto* medium = &trace_.media[select & 1];
    if (!trace_.platter.empty() && (value == 2 || value == 3)) {
      medium = &trace_.platter.at(reg_[0x47]).at(reg_[0x4a] - 0xc1).data;
    }
    auto& media = *medium;
    trace_.disk_commands.push_back({value, select, reg_[0x47], reg_[0x4a]});
    if (value == 5) ++trace_.motor_stops;
    reg_[0x44] = value == 5 ? 2 : 0x52;
    reg_[0x45] = trace_.disk_error.exchange(0);
    if (reg_[0x45]) return 0;
    if (value == 1) {
      reg_[0x48] = reg_[0x47];
      reg_[0x49] = select >> 1;
      reg_[0x4a] = 0xc1;
      reg_[0x4b] = 2;
    } else if (value == 2) {
      buffer_ = media;
      cursor_ = 0;
    } else if (value == 3 || value == 4) {
      if (reg_[0x52] != 0xc3) throw std::runtime_error("unarmed write");
      reg_[0x52] = 0;
      if (value == 3)
        media = buffer_;
      else {
        if (buffer_ != Bytes{0xc1, 0xc3, 0xc2} || reg_[0x4e] != 3 ||
            reg_[0x4c] != 0x4e)
          throw std::runtime_error("format mismatch");
        media.assign(512, reg_[0x4d]);
      }
    }
    return 0;
  }

  Trace& trace_;
  bool owned_ = false;
};

TEST(UltraPorts, ExplicitExpansionListOnly) {
  for (const auto* bad : {"", "FE", "FE22,", "FE22/FF00", "FE22,FFFZ", "7F00",
                          "F400", "FB7F", "FA7E", "FE22, FE23"}) {
    EXPECT_THROW(UltraPorts::Config::parse(bad, "", ""), std::invalid_argument);
  }
  EXPECT_THROW(UltraPorts::Config::parse("FE22", "yes", ""),
               std::invalid_argument);
  EXPECT_EQ(UltraPorts::Config::parse("FE22,fB80", "", "").io.count(), 2u);
  Trace t;
  t.busy = true;
  EXPECT_THROW(UltraPorts(UltraPorts::Config::parse("FE22", "1", ""),
                          std::make_unique<Fake>(t)),
               copycat::ultra::Denied);
  EXPECT_TRUE(t.cycles.empty());
  EXPECT_EQ(t.releases, 0);
}

TEST(UltraPorts, LocalDevicesCannotShareAnAddress) {
  UltraPorts::Local all{true, true, true, true, true, true};
  for (auto* port :
       {"FADC", "FBDF", "FBFE", "FC01", "FD44", "FE00", "FEE8", "FFAA"}) {
    auto c = UltraPorts::Config::parse(port, "1", "");
    EXPECT_TRUE(c.conflicts(all));
    EXPECT_FALSE(c.conflicts({}));
  }
  EXPECT_FALSE(UltraPorts::Config::parse("FE22", "1", "").conflicts(all));
  EXPECT_FALSE(UltraPorts::Config::parse("FFAA", "", "").conflicts(all));
}

TEST(UltraPorts, RealZ80WaitThenReadAndWriteOnce) {
  Trace t;
  {
    UltraPorts ports(UltraPorts::Config::parse("FE22,FE23", "1", ""),
                     std::make_unique<Fake>(t));
    // LD BC,FE22 / IN A,(C) / INC C / OUT (C),A / INC C / OUT (C),A / HALT.
    // The second OUT is deliberately outside the allowlist.
    const std::array<uint8_t, 32768> rom{1,    0x22, 0xfe, 0xed, 0x78, 0x0c,
                                         0xed, 0x79, 0x0c, 0xed, 0x79, 0x76};
    subcycle::Machine m;
    ASSERT_TRUE(m.build(rom.data(), rom.size()));
    const auto state = m.save_devices();
    ASSERT_GE(board_add(m.board(), ports.device()), 0);
    m.recompose_active();
    EXPECT_EQ(m.effective_run_tier(), subcycle::Machine::RunTier::Faithful);
    EXPECT_EQ(state, m.save_devices());
    EXPECT_EQ(state.size(), m.devices_blob_size());
    m.step_instruction();  // LD BC,FE22
    const auto before = m.regs().instr_count;
    m.step_instruction();  // IN must finish even with a delayed transfer.
    ASSERT_EQ(m.regs().instr_count, before + 1);
    EXPECT_EQ(m.regs().af >> 8, 0x5b);
    for (int i = 0; i < 3000000 && !m.board()->bus.cpu.halt; ++i)
      board_tick(m.board());
    ASSERT_TRUE(m.board()->bus.cpu.halt);
    EXPECT_TRUE(ports.active());
    ASSERT_TRUE(m.load_devices(state));
    EXPECT_FALSE(ports.active());
  }
  EXPECT_EQ(t.cycles,
            (std::vector<Bytes>{{1, 0x22, 0xfe}, {1, 0x23, 0xfe, 0x5b}}));
  EXPECT_EQ(t.releases, 1);
}

TEST(UltraPorts, NoWriteByDefaultAndNoRetryOnFault) {
  Trace t;
  t.fault = true;
  {
    UltraPorts ports(UltraPorts::Config::parse("FE22", "", ""),
                     std::make_unique<Fake>(t));
    auto d = ports.device();
    auto in = bus_resting(), out = bus_resting();
    in.cpu.addr = 0xfe22;
    in.cpu.iorq = in.cpu.wr = true;
    d.tick(d.self, &in, &out);
    EXPECT_FALSE(out.cpu.wait);
    in.cpu.wr = false;
    in.cpu.m1 = in.cpu.rd = true;
    d.tick(d.self, &in, &out);
    EXPECT_FALSE(out.cpu.wait);
    in.cpu.m1 = false;
    d.tick(d.self, &in, &out);
    EXPECT_TRUE(out.cpu.wait);
    for (int i = 0; i < 200 && ports.active(); ++i)
      std::this_thread::sleep_for(1ms);
    ASSERT_FALSE(ports.active());
    out = bus_resting();
    for (int i = 0; i < 100; ++i) d.tick(d.self, &in, &out);
    EXPECT_FALSE(out.cpu.wait);
    EXPECT_EQ(out.cpu.data, 0xff);
  }
  EXPECT_EQ(t.cycles.size(), 1u);
}

TEST(UltraPorts, JoysticksCombineWithLocalKeysAndIdleLeaseRenews) {
  Trace t;
  {
    UltraPorts ports(UltraPorts::Config::parse("", "", "1"),
                     std::make_unique<Fake>(t));
    for (int i = 0; i < 400 && t.renew == 0; ++i)
      std::this_thread::sleep_for(1ms);
    ASSERT_GT(t.renew, 0);
    EXPECT_EQ(ports.keys(9, 0xfd), 0xec);
    EXPECT_EQ(ports.keys(6, 0xff), 0xdf);
    EXPECT_EQ(ports.keys(8, 0xaa), 0xaa);
    ports.stop();
    EXPECT_TRUE(t.closed.load());
    EXPECT_EQ(ports.keys(9, 0xfd), 0xfd);
  }
  EXPECT_TRUE(t.cycles.empty());
  EXPECT_EQ(t.releases, 1);
}
struct DriveRig {
  std::vector<uint8_t> memory = std::vector<uint8_t>(fdc_state_size());
  Device dev = fdc_init(memory.data());
  uint8_t port(uint16_t address, bool write, uint8_t value = 0) {
    Bus in = bus_resting(), out = bus_resting();
    in.cpu.iorq = true;
    in.cpu.addr = address;
    in.cpu.wr = write;
    in.cpu.rd = !write;
    in.cpu.data = value;
    dev.tick(dev.self, &in, &out);
    fdc_advance(&dev, 1);
    return out.cpu.data;
  }
  void spin() {
    port(0xfa7e, true, 1);
    fdc_advance(&dev, 8000004);
  }
  void command(std::initializer_list<uint8_t> values) {
    for (auto byte : values) port(0xfb7f, true, byte);
  }
  uint8_t transfer(bool writing = false, uint8_t byte = 0) {
    FdcRegs r{};
    for (int i = 0; i < 120000; ++i) {
      fdc_peek(&dev, &r);
      if (r.msr & 0x80) {
        EXPECT_EQ(bool(r.msr & 0x40), !writing);
        return port(0xfb7f, writing, byte);
      }
      fdc_advance(&dev, 64);
    }
    ADD_FAILURE() << "controller never became ready";
    return 0;
  }
  Bytes get(size_t count) {
    Bytes out(count);
    for (auto& byte : out) byte = transfer();
    return out;
  }
  void put(const Bytes& data) {
    for (auto byte : data) transfer(true, byte);
  }
};

TEST(UltraPorts, IndependentSelectionsDefaultToImages) {
  using D = UltraPorts::Drives;
  auto defaults = D::parse("", "", "", "");
  EXPECT_EQ(defaults.source[0], D::Image);
  EXPECT_EQ(defaults.source[1], D::Image);
  EXPECT_FALSE(defaults.write[0] || defaults.write[1]);
  EXPECT_EQ(D::parse("none", "ds1", "", "").source[0], D::None);
  EXPECT_THROW(D::parse("ds0", "ds0", "1", ""), std::invalid_argument);
  EXPECT_THROW(D::parse("ds1", "image", "", "1"), std::invalid_argument);
  EXPECT_THROW(D::parse("none", "unknown", "", ""), std::invalid_argument);
}

TEST(UltraPorts, FileArgumentsSkipPhysicalAndEmptyDrives) {
  struct Env {
    const char* name;
    bool had = std::getenv(name) != nullptr;
    std::string old = had ? std::getenv(name) : "";
    ~Env() {
      if (had)
        setenv(name, old.c_str(), 1);
      else
        unsetenv(name);
    }
  };
  Env a{"KONCPC_ULTRA_DRIVE_A"}, b{"KONCPC_ULTRA_DRIVE_B"};
  Env wa{"KONCPC_ULTRA_DISK_WRITE_A"}, wb{"KONCPC_ULTRA_DISK_WRITE_B"};
  unsetenv(wa.name);
  unsetenv(wb.name);
  setenv(b.name, "image", 1);
  for (auto selection : {"ds1", "none"}) {
    setenv(a.name, selection, 1);
    for (auto image : {"disk.dsk", "disk.hfe", "disk.scp"}) {
      auto cfg = std::make_unique<t_CPC>();
      fillSlots({image}, *cfg);
      EXPECT_TRUE(cfg->driveA.file.empty());
      EXPECT_EQ(cfg->driveB.file, image);
    }
  }
  setenv(a.name, "image", 1);
  setenv(b.name, "ds0", 1);
  auto cfg = std::make_unique<t_CPC>();
  fillSlots({"disk.dsk", "second.hfe"}, *cfg);
  EXPECT_EQ(cfg->driveA.file, "disk.dsk");
  EXPECT_TRUE(cfg->driveB.file.empty());
}

TEST(UltraPorts, Real765RoutesEachDriveAndCommitsOnlyCompleteWrites) {
  Trace t;
  auto drives = UltraPorts::Drives::parse("ds1", "ds0", "1", "");
  UltraPorts ports(UltraPorts::Config::parse("", "", "", drives),
                   std::make_unique<Fake>(t));
  DriveRig rig;
  ports.attach_drives(&rig.dev);
  rig.spin();
  rig.command({0x4a, 5});
  EXPECT_EQ(rig.get(7), (Bytes{5, 0, 0, 0, 1, 0xc1, 2}));
  rig.command({4, 5});
  EXPECT_EQ(rig.get(1)[0], 0x75);  // B is logically protected
  rig.command({0x46, 1, 0, 0, 0xc1, 2, 0xc1, 0x2a, 0xff});
  EXPECT_EQ(rig.get(512), Bytes(512, 0x68));
  EXPECT_EQ(rig.get(7)[1], 0x80);
  rig.command({0x45, 1, 0, 0, 0xc1, 2, 0xc1, 0x2a, 0xff});
  EXPECT_EQ(rig.get(7)[1], 2);
  rig.command({0x4d, 1, 2, 3, 0x4e, 0xe5});
  EXPECT_EQ(rig.get(7)[1], 2);
  rig.command({0x45, 0, 0, 0, 0xc1, 2, 0xc1, 0x2a, 0xff});
  rig.put(Bytes(512, 0xa6));
  EXPECT_EQ(rig.get(7)[1], 0x80);
  rig.command({0x46, 0, 0, 0, 0xc1, 2, 0xc1, 0x2a, 0xff});
  EXPECT_EQ(rig.get(512), Bytes(512, 0xa6));
  EXPECT_EQ(rig.get(7)[1], 0x80);
  rig.command({4, 0});
  EXPECT_EQ(rig.get(1)[0], 0x30);  // A is writable and at track zero
  rig.command({0x4d, 0, 2, 3, 0x4e, 0xe5});
  rig.put({0, 0, 0xc1, 2, 0, 0, 0xc3, 2, 0, 0, 0xc2, 2});
  EXPECT_EQ(rig.get(7)[0], 0);
  t.disk_error = 5;
  rig.command({0x46, 0, 0, 0, 0xc1, 2, 0xc1, 0x2a, 0xff});
  EXPECT_EQ(rig.get(7), (Bytes{0x40, 0x20, 0x20, 0, 0, 0xc1, 2}));
  EXPECT_TRUE(ports.active());
  rig.command({0x45, 0, 0, 0, 0xc1, 2, 0xc1, 0x2a, 0xff});
  rig.put(Bytes(511, 0xff));  // an incomplete write is never uploaded
  fdc_advance(&rig.dev, 2000);
  EXPECT_EQ(rig.get(7)[1], 0x10);
  rig.port(0xfa7e, true, 0);
  EXPECT_EQ(t.motor_stops, 1);
  rig.spin();
  Bytes snapshot(rig.dev.state_size(rig.dev.self));
  rig.dev.save(rig.dev.self, snapshot.data());
  rig.dev.load(rig.dev.self, snapshot.data());
  rig.command({0x4a, 0});
  EXPECT_EQ(rig.get(7)[0] & 0x48, 0x48);
  ports.stop();
  EXPECT_EQ(t.media[0], Bytes(512, 0x68));
  EXPECT_EQ(t.media[1], Bytes(512, 0xe5));
  ASSERT_EQ(t.disk_commands.size(), 9u);
  EXPECT_EQ(t.disk_commands[0][1], 2);
  EXPECT_EQ(t.disk_commands[1][0], 6);  // SENSE never needs an ID
  EXPECT_EQ(t.disk_commands[2][1], 0);
  EXPECT_EQ(t.disk_commands[3][1], 1);
  EXPECT_EQ(t.disk_commands.back()[0], 5);
}

// Exercise the guest firmware and 765 all the way through the worker and
// the real client. No drive image is attached to the emulated controller.
TEST(UltraPorts, AmsdosCataloguesAndSavesThroughThePhysicalBridge) {
  auto rom = [](const char* path) {
    std::ifstream in(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), {});
  };
  auto os = rom("rom/cpc6128.rom"), amsdos = rom("rom/amsdos.rom");
  if (os.size() < 0x8000 || amsdos.size() < 0x4000)
    GTEST_SKIP() << "ROMs unavailable";
  Trace t;
  t.platter = fluxsynth::amsdos_content(40);
  UltraPorts ports(
      UltraPorts::Config::parse(
          "", "", "", UltraPorts::Drives::parse("ds0", "none", "1", "")),
      std::make_unique<Fake>(t));
  subcycle::Machine m;
  ASSERT_TRUE(m.build(os.data(), os.size()));
  m.attach_amsdos(amsdos.data(), amsdos.size());
  ASSERT_GE(board_add(m.board(), ports.device()), 0);
  ports.attach_drives(m.fdc());
  auto frames = [&](int n) {
    while (n-- > 0) m.run_frame();
  };
  auto tap = [&](std::initializer_list<uint8_t> sequence) {
    for (auto key : sequence) {
      m.key(key, true);
      frames(4);
      m.key(key, false);
      frames(4);
    }
  };
  frames(150);
  tap({0x76, 0x85, 0x63, 0x22});  // CAT
  frames(190);
  FdcRegs f{};
  fdc_peek(m.fdc(), &f);
  ASSERT_GE(f.sectors_read, 4u);
  tap({0x80, 0x57, 0x76, 0x44, 0x74, 0x22});  // 1 CLS
  tap({0x74, 0x85, 0x67, 0x72});              // SAVE
  m.key(0x25, true);
  frames(2);
  tap({0x81});  // SHIFT+2 is the quote
  m.key(0x25, false);
  frames(2);
  tap({0x63, 0x22});  // T, ENTER
  frames(250);
  ASSERT_TRUE(ports.active());
  ports.stop();
  EXPECT_FALSE(m.disk_dirty());
  const auto& directory = t.platter[0][0].data;
  const std::string name = "T       BAS";
  EXPECT_NE(
      std::search(directory.begin(), directory.end(), name.begin(), name.end()),
      directory.end());
}

TEST(UltraPorts, BothFluxDrivesKeepSeparatePayloadsAndWrites) {
  auto content = fluxsynth::amsdos_content(1);
  auto a = fluxsynth::scp_from_sectors(content);
  content[0][0].data[0] = 0x27;
  auto b = fluxsynth::scp_from_sectors(content);
  DriveRig rig;
  std::array<Bytes, 2> overlay{Bytes(65536), Bytes(65536)};
  for (uint8_t unit = 0; unit < 2; unit++) {
    auto& scp = unit ? b : a;
    auto& disk = overlay[unit];
    const auto len = flux_scp_to_dsk(scp.data(), scp.size(), disk.data(),
                                     disk.size(), nullptr);
    ASSERT_GT(len, 0);
    ASSERT_EQ(fdc_attach_flux_writable(&rig.dev, scp.data(), scp.size(),
                                       disk.data(), len, unit),
              0);
  }
  rig.spin();
  for (uint8_t unit : {0, 1, 0}) {
    rig.command({0x46, unit, 0, 0, 0xc1, 2, 0xc1, 0x2a, 0xff});
    EXPECT_EQ(rig.get(512).front(), unit ? 0x27 : 0);
    EXPECT_EQ(rig.get(7)[1], 0x80);
  }
  rig.command({0x45, 1, 0, 0, 0xc1, 2, 0xc1, 0x2a, 0xff});
  rig.put(Bytes(512, 0xb7));
  EXPECT_EQ(rig.get(7)[1], 0x80);
  EXPECT_EQ(fdc_media_dirty_unit(&rig.dev, 0), 0);
  EXPECT_EQ(fdc_media_dirty_unit(&rig.dev, 1), 1);
  for (auto fmt : {SaveFormat::Scp, SaveFormat::Hfe}) {
    std::string err;
    auto saved = flux_save_bytes_dev(&rig.dev, 1, fmt, err);
    ASSERT_FALSE(saved.empty()) << err;
    auto scp = flux::to_scp(saved.data(), saved.size(),
                            fmt == SaveFormat::Scp ? ".scp" : ".hfe");
    Bytes disk(65536);
    ASSERT_GT(flux_scp_to_dsk(scp.data(), scp.size(), disk.data(), disk.size(),
                              nullptr),
              0);
    EXPECT_EQ(disk[0x200], 0xb7);
  }
}
}  // namespace
#endif
