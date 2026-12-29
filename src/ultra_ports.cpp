#include "ultra_ports.h"

#ifdef KONCPC_ULTRA
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <utility>

namespace {
std::string env(const char* key) {
  const char* value = std::getenv(key);
  return value ? value : "";
}

bool flag(const std::string& value) {
  if (value.empty() || value == "0") return false;
  if (value == "1") return true;
  throw std::invalid_argument("expected 0 or 1 for Ultra flags");
}

// The host names bit 4 Fire 2, the emulator binds Fire 1 to column 4.
// Leave the other keyboard switches on both shared rows alone.
uint8_t matrix(uint8_t raw) {
  return 0xc0 | (raw & 15) | ((raw & 16) << 1) | ((raw & 32) >> 1);
}
}  // namespace

UltraPorts::Drives UltraPorts::Drives::parse(const std::string& a,
                                             const std::string& b,
                                             const std::string& write_a,
                                             const std::string& write_b) {
  auto select = [](const std::string& value) {
    if (value.empty() || value == "image") return Image;
    if (value == "none") return None;
    if (value == "ds0") return DS0;
    if (value == "ds1") return DS1;
    throw std::invalid_argument("Ultra drives take image, none, ds0 or ds1");
  };
  Drives d{{select(a), select(b)}, {flag(write_a), flag(write_b)}};
  if (d.physical(0) && d.source[0] == d.source[1])
    throw std::invalid_argument("Ultra drive selected twice");
  for (uint8_t unit = 0; unit < 2; ++unit)
    if (!d.physical(unit) && d.write[unit])
      throw std::invalid_argument(
          "disk write permission requires a physical drive");
  return d;
}

namespace {
UltraPorts::Drives drive_config() {
  return UltraPorts::Drives::parse(
      env("KONCPC_ULTRA_DRIVE_A"), env("KONCPC_ULTRA_DRIVE_B"),
      env("KONCPC_ULTRA_DISK_WRITE_A"), env("KONCPC_ULTRA_DISK_WRITE_B"));
}
}  // namespace

bool UltraPorts::accepts_image(uint8_t unit) {
  try {
    return unit < 2 && drive_config().source[unit] == Drives::Image;
  } catch (const std::invalid_argument& e) {
    std::fprintf(stderr, "CoPyCat Ultra drives disabled: %s\n", e.what());
    return false;
  }
}

UltraPorts::Config UltraPorts::Config::parse(const std::string& ports,
                                             const std::string& write,
                                             const std::string& joy,
                                             Drives drives) {
  Config c{{}, flag(write), flag(joy), drives};
  if (ports.empty() && (c.joy || drives.physical(0) || drives.physical(1)) &&
      !c.write)
    return c;
  // Exact expansion addresses. Keep built-in devices (including the
  // partially decoded FDC) local. Never interpret a typo as a wildcard.
  for (size_t i = 0;; i += 5) {
    uint16_t port = 0;
    const auto* start = ports.data() + i;
    if (ports.size() - i < 4 ||
        std::from_chars(start, start + 4, port, 16).ptr != start + 4 ||
        port < 0xfa00 || (port & 0x0480) == 0 ||
        (i + 4 < ports.size() && start[4] != ',')) {
      throw std::invalid_argument(
          "expected expansion addresses like FE22,FE23");
    }
    c.io.set(port);
    if (i + 4 == ports.size()) return c;
  }
}

// Every fitted device sees the same strobes. Reject overlapping decoders
// to avoid two data drivers or sending OUT to both peripherals.
bool UltraPorts::Config::conflicts(Local local) const {
  if (local.serial) {
    for (unsigned port = 0xfadc; port <= 0xfadf; ++port)
      if (io[port] || io[port + 0x100]) return true;
  }
  if (local.magnum && write && io[0xfbfe]) return true;
  if (local.m4 && write && io[0xfe00]) return true;
  if (local.mf2 && write && (io[0xfee8] || io[0xfeea])) return true;
  auto page = [this](unsigned base) {
    for (unsigned i = 0; i < 256; ++i)
      if (io[base + i]) return true;
    return false;
  };
  return (local.m4 && write && page(0xfc00)) ||
         (local.symbiface && page(0xfd00)) ||
         (local.amdrum && write && page(0xff00));
}

void UltraPorts::check_local(Local local) {
  if (active() && config_.conflicts(local)) {
    disconnect();
    std::fprintf(stderr, "CoPyCat Ultra disconnected: virtual port overlap\n");
  }
}

std::unique_ptr<UltraPorts> UltraPorts::from_environment(Local local) {
  const auto serial = env("KONCPC_ULTRA_SERIAL");
  // A machine rebuild can be triggered by an unrelated settings change.
  // Only process startup grants permission to claim hardware, once.
  static std::atomic<bool> attempted{false};
  if (attempted.exchange(true)) return {};
  try {
    const auto drives = drive_config();
    if (serial.empty()) {
      if (drives.physical(0) || drives.physical(1))
        throw std::invalid_argument(
            "physical drives require KONCPC_ULTRA_SERIAL");
      return {};
    }
    if (std::getenv("KONCPC_ACTIVE"))
      throw std::invalid_argument("KONCPC_ACTIVE overrides board composition");
    auto config =
        Config::parse(env("KONCPC_ULTRA_IO"), env("KONCPC_ULTRA_WRITE"),
                      env("KONCPC_ULTRA_JOY"), drives);
    if (config.conflicts(local))
      throw std::invalid_argument("virtual port overlap");
    return std::make_unique<UltraPorts>(config,
                                        copycat::ultra::open_d3xx(serial));
  } catch (const std::exception& e) {
    std::fprintf(stderr, "CoPyCat Ultra disabled: %s\n", e.what());
    return {};
  }
}

UltraPorts::UltraPorts(Config config,
                       std::unique_ptr<copycat::ultra::Transport> transport)
    : config_(config) {
  auto client = std::make_unique<copycat::ultra::Client>(std::move(transport));
  client->acquire();
  if (config_.drives.physical(0) || config_.drives.physical(1)) {
    const auto flags = client->drive_flags();
    if (!(flags & 0x80))
      throw std::runtime_error("physical disk controller unavailable");
    if (!(flags & 8) && (config_.drives.write[0] || config_.drives.write[1])) {
      config_.drives.write = {};
      std::fprintf(stderr, "CoPyCat Ultra disk controller is read-only\n");
    }
  }
  // Close the FTDI handle when the worker exits, even if the board retains
  // its inert Device until the next rebuild.
  worker_ = std::thread([this, c = std::move(client)] { run(*c); });
}

UltraPorts::~UltraPorts() { stop(); }

void UltraPorts::stop() {
  disconnect();
  if (worker_.joinable()) worker_.join();
}

void UltraPorts::disconnect() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    phase_.store(Phase::Offline);
  }
  wake_.notify_all();
}

bool UltraPorts::active() const { return phase_.load() != Phase::Offline; }

uint8_t UltraPorts::keys(uint8_t row, uint8_t local) const {
  if (!active()) return local;
  if (row == 9) return local & joy1_.load();
  if (row == 6) return local & joy2_.load();
  return local;
}

Device UltraPorts::device() {
  return {this,
          "copycat-ultra",
          [](void* self, const Bus* in, Bus* out) {
            static_cast<UltraPorts*>(self)->tick(in->cpu, out->cpu);
          },
          [](void* self) { static_cast<UltraPorts*>(self)->disconnect(); },
          nullptr,
          nullptr,
          nullptr};
}

void UltraPorts::tick(const CpuBus& in, CpuBus& out) {
  // The committed /IORQ may stay low for many master ticks. Drive the same
  // result until it ends, even if a different device keeps WAIT asserted.
  if (!in.iorq || in.reset || in.m1 || in.mreq || in.wr == in.rd) {
    if (!selected_) return;
    selected_ = false;
    auto state = phase_.load();
    if (state == Phase::Pending) disconnect();  // aborted, never retry
    if (state == Phase::Done)
      phase_.compare_exchange_strong(state, Phase::Idle);
    return;
  }
  if (!config_.io[in.addr] || (in.wr && !config_.write)) return;
  auto state = phase_.load();
  if (state == Phase::Idle) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      address_ = in.addr;
      value_ = in.data;
      writing_ = in.wr;
      if (!phase_.compare_exchange_strong(state, Phase::Pending)) return;
    }
    selected_ = true;
    wake_.notify_one();
    out.wait |= true;
  } else if (state == Phase::Pending) {
    out.wait |= true;
  } else if (state == Phase::Done && in.rd) {
    out.data = value_;
  }
}

void UltraPorts::attach_drives(const Device* fdc) {
  for (uint8_t unit = 0; unit < 2; ++unit) {
    if (!config_.drives.physical(unit)) continue;
    FdcExternal drive{
        this, [](void* ctx) { return static_cast<UltraPorts*>(ctx)->active(); },
        [](void* ctx, FdcPacket* packet) {
          static_cast<UltraPorts*>(ctx)->transfer(*packet);
        },
        config_.drives.write[unit]};
    if (!fdc_attach_external(fdc, unit, drive)) {
      disconnect();
      std::fprintf(stderr,
                   "CoPyCat Ultra disconnected: FDC is not empty or idle\n");
      return;
    }
  }
}

// The 765 is synchronous at sector boundaries. Freeze emulated time while
// the worker runs one operation, never one USB request per emulated byte.
void UltraPorts::transfer(FdcPacket& packet) {
  std::unique_lock<std::mutex> lock(mutex_);
  if (phase_.load() != Phase::Idle) {
    packet.st0 = 0x48;
    return;
  }
  disk_ = packet;
  phase_.store(Phase::Disk);
  wake_.notify_one();
  wake_.wait(lock, [this] { return phase_.load() != Phase::Disk; });
  if (!active()) {
    packet.st0 = 0x48;
    return;
  }
  packet = disk_;
  phase_.store(Phase::Idle);
}

void UltraPorts::service_disk(copycat::ultra::Client& client) {
  using namespace copycat::ultra;
  auto& p = disk_;
  const auto& d = config_.drives;
  if (p.unit > 1 || !d.physical(p.unit)) {
    p.st0 = 0x48;
    return;
  }
  const Drive drive{uint8_t(d.source[p.unit] == Drives::DS1), p.cylinder,
                    p.head};
  auto id = [](const uint8_t* v) { return Chrn{v[0], v[1], v[2], v[3]}; };
  try {
    client.enable_disk_writes(d.write[p.unit] && (p.op == 5 || p.op == 0x0d));
    switch (p.op) {
      case 0:
        client.deselect();
        break;
      case 4: {
        // Select without reading an ID so blank media can be formatted.
        const auto flags = client.select_drive(drive);
        if ((flags & 0x90) != 0x90) throw FdcError(drive, 1);
        p.st3 = (flags & 0x40 ? 0x20 : 0) |
                ((flags & 0x20) || !d.write[p.unit] ? 0x40 : 0);
        break;
      }
      case 0x0a: {
        const auto found = client.read_id(drive);
        p.chrn[0] = found.c;
        p.chrn[1] = found.h;
        p.chrn[2] = found.r;
        p.chrn[3] = found.n;
        break;
      }
      case 6: {
        const auto sector = client.read_sector(drive, id(p.chrn));
        std::copy(sector.data.begin(), sector.data.end(), p.bytes);
        if (sector.deleted) p.st2 = 0x40;
        break;
      }
      case 5: {
        Sector sector{id(p.chrn)};
        std::copy_n(p.bytes, sector.data.size(), sector.data.begin());
        client.write_sector(drive, sector);
        break;
      }
      case 0x0d: {
        std::vector<Chrn> ids;
        for (unsigned i = 0; i < p.count; ++i)
          ids.push_back(id(p.bytes + 4 * i));
        client.format_track(drive, ids, p.fill, p.gap);
        break;
      }
      default:
        throw FdcError(drive, 8);
    }
  } catch (const FdcError& error) {
    p.st0 = error.st0;
    p.st1 = error.st1;
    p.st2 = error.st2;
  }
  client.enable_disk_writes(false);
}

void UltraPorts::run(copycat::ultra::Client& client) {
  using namespace std::chrono;
  auto motor_off = steady_clock::time_point::max();
  auto renew = steady_clock::now() + milliseconds(70);
  auto poll =
      config_.joy ? steady_clock::now() : steady_clock::time_point::max();
  try {
    while (active()) {
      {
        std::unique_lock<std::mutex> lock(mutex_);
        wake_.wait_until(lock, std::min({poll, renew, motor_off}), [this] {
          const auto phase = phase_.load();
          return phase == Phase::Offline || phase == Phase::Pending ||
                 phase == Phase::Disk;
        });
      }
      if (!active()) break;
      if (steady_clock::now() >= renew) {
        renew = steady_clock::now() + milliseconds(70);
        client.renew();
      }
      if (phase_.load() == Phase::Disk) {
        service_disk(client);
        motor_off = disk_.op == 0 ? steady_clock::time_point::max()
                                  : steady_clock::now() + seconds(2);
        {
          std::lock_guard<std::mutex> lock(mutex_);
          auto pending = Phase::Disk;
          phase_.compare_exchange_strong(pending, Phase::Done);
        }
        wake_.notify_all();
      } else if (steady_clock::now() >= motor_off) {
        client.deselect();
        motor_off = steady_clock::time_point::max();
      }
      auto expected = Phase::Pending;
      if (phase_.load() == Phase::Pending) {
        if (writing_)
          client.bus_write(true, address_, value_);
        else
          value_ = client.bus_read(true, address_);
        phase_.compare_exchange_strong(expected, Phase::Done);
      }
      if (active() && steady_clock::now() >= poll) {
        joy1_ = matrix(client.read(0x10));
        joy2_ = matrix(client.read(0x11));
        poll = steady_clock::now() + milliseconds(16);
      }
    }
  } catch (const std::exception& e) {
    disconnect();
    std::fprintf(stderr, "CoPyCat Ultra disconnected: %s\n", e.what());
  }
  try {
    if (client.owned()) client.release();
  } catch (const std::exception& e) {
    std::fprintf(stderr, "CoPyCat Ultra release: %s\n", e.what());
  }
}
#endif
