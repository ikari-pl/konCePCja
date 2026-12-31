// The HARDWARE commands of the text IPC server: discs, expansion ROMs, the
// Silicon Disc, the ASIC, and the serial, plotter and M4 boards.
// Each handler sits above the registration that names it, at the end of the
// file.
#include <zlib.h>

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "asic_debug.h"
#include "disk_file_editor.h"
#include "disk_format.h"
#include "disk_sector_editor.h"
#include "flux_save.h"
#include "hw/fdc.h"
#include "hw_views.h"
#include "ipc_args_testable.h"
#include "ipc_commands.h"
#include "kcpc/kcpc_host.h"
#include "koncepcja.h"
#include "m4board.h"
#include "m4board_http.h"
#include "plotter.h"
#include "plotter_view.h"
#include "serial_interface.h"
#include "silicon_disc.h"
#include "slotshandler.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"
#include "z80_view.h"

extern t_CPC CPC;

extern t_drive driveA;
extern t_drive driveB;
extern byte* memmap_ROM[256];

namespace ipc_commands {
namespace {

constexpr const char* kDiskNewUsage =
    "ERR 400 usage: disk new <path> [format] [sector|flux] [--force]\n";

// Top-level "asic" commands for detailed views
std::string cmd_asic(const Words& parts, const std::string& /*line*/) {
  if (parts.size() < 2) return unknown_command(parts[0]);
  if (parts[1] == "sprite") {
    if (parts.size() < 3) return "ERR 400 bad-args (asic sprite <0-15>)\n";
    int idx = 0;
    try {
      idx = parse_int(parts[2]);
    } catch (const std::exception&) {
      return "ERR 400 bad-args (asic sprite <0-15>)\n";
    }
    if (idx < 0 || idx > 15)
      return "ERR 400 sprite index out of range (0-15)\n";
    return asic_reply(
        [idx](const asic_t& view) { return asic_dump_sprite(view, idx); });
  }
  if (parts[1] == "palette") {
    return asic_reply(asic_dump_palette);
  }
  if (parts[1] == "dma") {
    if (parts.size() >= 3) {
      int ch = 0;
      try {
        ch = parse_int(parts[2]);
      } catch (const std::exception&) {
        return "ERR 400 bad-args (asic dma <0-2>)\n";
      }
      if (ch < 0 || ch > 2) return "ERR 400 DMA channel out of range (0-2)\n";
      return asic_reply(
          [ch](const asic_t& view) { return asic_dump_dma_channel(view, ch); });
    }
    return asic_reply(asic_dump_dma);
  }
  return "ERR 400 bad-args (asic sprite|palette|dma)\n";
}

// --- Disk management commands ---
std::string cmd_disk(const Words& parts, const std::string& /*line*/) {
  if (parts.size() < 2)
    return "ERR 400 missing subcommand "
           "(formats|format|new|status|save|eject|ls|cat|get|put|rm|info|"
           "sector)\n";
  if (parts[1] == "formats") {
    auto names = disk_format_names();
    std::ostringstream resp;
    resp << "OK";
    for (const auto& n : names) resp << " " << n;
    resp << "\n";
    return resp.str();
  }
  // Helper: resolve drive letter to unit (0=A, 1=B) or -1.
  auto resolve_unit = [&](const std::string& letter) -> int {
    if (letter.empty()) return -1;
    char const c =
        static_cast<char>(std::toupper(static_cast<unsigned char>(letter[0])));
    if (c == 'A') return 0;
    if (c == 'B') return 1;
    return -1;
  };
  // These tools edit the host's image. Only the guest 765 path can
  // request a physical write, including a format.
  if (parts[1] != "new" && parts[1] != "status") {
    const size_t drive_arg = parts[1] == "sector" ? 3 : 2;
    if (parts.size() > drive_arg) {
      const int unit = resolve_unit(parts[drive_arg]);
      if (unit >= 0 && !drive_takes_image(unit))
        return "ERR 409 drive is disabled or reserved for hardware\n";
    }
  }
  if (parts[1] == "format") {
    if (parts.size() < 4)
      return "ERR 400 usage: disk format <A|B> <format_name>\n";
    // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
    // mutated (out-param/compound-assign/loop/reference)
    char const drive = parts[2][0];
    CpcPauseLease lease;  // idle before replacing the live medium
    if (!lease.idle()) return z80_not_idle(lease);
    std::string const err = disk_format_drive(drive, parts[3]);
    lease.restore_run_state();
    if (!err.empty()) return "ERR " + err + "\n";
    return "OK\n";
  }
  if (parts[1] == "new") {
    if (parts.size() < 3) return kDiskNewUsage;
    std::vector<std::string> args(parts.begin() + 2, parts.end());
    auto const forced = std::remove(args.begin(), args.end(), "--force");
    bool const force = forced != args.end();
    args.erase(forced, args.end());
    if (args.empty()) return kDiskNewUsage;
    if (args.size() > 3) return kSurplusWords;
    const std::string& path = args[0];
    if (!is_safe_path(path)) return "ERR 403 path-traversal-blocked\n";
    std::string const fmt = (args.size() >= 2) ? args[1] : "data";
    DiskBacking backing = DiskBacking::Sector;
    if (args.size() >= 3) {
      if (args[2] == "flux")
        backing = DiskBacking::Flux;
      else if (args[2] != "sector")
        return "ERR 400 backing must be sector or flux\n";
    }
    // A blank disc over somebody's image cannot be undone.
    std::error_code ec;
    if (!force && std::filesystem::exists(path, ec))
      return "ERR 409 file-exists (add --force to replace it)\n";
    std::string const err = disk_create_new(path, fmt, backing);
    if (!err.empty()) return "ERR " + err + "\n";
    return "OK\n";
  }
  auto disk_caps = [&](int unit) -> FluxSaveCaps {
    if (subcycle_bridge_active()) return flux_save_caps(unit);
    FluxSaveCaps caps;
    const t_drive& d = unit == 0 ? driveA : driveB;
    if (d.tracks > 0) {
      caps.present = true;
      caps.can_dsk = true;
    }
    return caps;
  };
  // Machine medium is authoritative (beads-lly6): pull into the host view
  // before tools read/edit; push after mutations. Lease owns pause through
  // the critical section (zx8h).
  auto with_synced_drive =
      [&](const std::string& letter, bool commit,
          const std::function<std::string(t_drive*)>& body) -> std::string {
    const int unit = resolve_unit(letter);
    if (unit < 0) return "ERR 400 invalid drive letter\n";
    t_drive* drv = unit == 0 ? &driveA : &driveB;
    CpcPauseLease lease;
    if (!lease.idle()) return z80_not_idle(lease);
    // Also when body() throws: the machine must not stay paused then.
    struct PutBack {
      CpcPauseLease& lease;
      ~PutBack() { lease.restore_run_state(); }
    } const put_back{lease};
    if (subcycle_bridge_active()) {
      subcycle_bridge_pull_drive_view(static_cast<uint8_t>(unit));
    }
    std::vector<uint8_t> snapshot;
    if (commit && subcycle_bridge_active() && drv->tracks > 0) {
      (void)dsk_to_bytes(drv, snapshot);
    }
    std::string result = body(drv);
    if (commit && result.rfind("OK", 0) == 0 && subcycle_bridge_active()) {
      if (!subcycle_bridge_push_drive_view(static_cast<uint8_t>(unit))) {
        subcycle_bridge_rollback_host_view(static_cast<uint8_t>(unit),
                                           snapshot);
        result = "ERR failed to update live FDC medium\n";
      }
    }
    return result;
  };

  if (parts[1] == "ls") {
    if (parts.size() < 3) return "ERR 400 usage: disk ls <A|B>\n";
    return with_synced_drive(parts[2], false, [&](t_drive* drv) -> std::string {
      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP —
      // variable is mutated (out-param/compound-assign/loop/reference)
      std::string err;
      auto files = disk_list_files(drv, err);
      if (!err.empty()) return "ERR " + err + "\n";
      std::ostringstream resp;
      resp << "OK\n";
      for (const auto& f : files) {
        resp << f.display_name << " " << f.size_bytes;
        if (f.read_only) resp << " R/O";
        if (f.system) resp << " SYS";
        resp << "\n";
      }
      return resp.str();
    });
  }
  if (parts[1] == "cat") {
    if (parts.size() < 4) return "ERR 400 usage: disk cat <A|B> <filename>\n";
    return with_synced_drive(parts[2], false, [&](t_drive* drv) -> std::string {
      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP —
      // variable is mutated (out-param/compound-assign/loop/reference)
      std::string err;
      auto raw = disk_read_file(drv, parts[3], err);
      if (!err.empty()) return "ERR " + err + "\n";
      // Check for AMSDOS header -- if present, skip it and report
      // actual length
      auto hdr_info = disk_parse_amsdos_header(raw);
      size_t offset = 0;
      size_t reported_size = raw.size();
      if (hdr_info.valid && raw.size() >= 128) {
        offset = 128;
        reported_size = hdr_info.file_length;
      }
      std::ostringstream resp;
      resp << "OK size=" << reported_size << "\n";
      resp << std::hex << std::uppercase << std::setfill('0');
      for (size_t i = offset; i < raw.size() && (i - offset) < reported_size;
           i++) {
        if (i > offset) resp << ' ';
        resp << std::setw(2) << static_cast<unsigned>(raw[i]);
      }
      resp << "\n";
      return resp.str();
    });
  }
  if (parts[1] == "get") {
    if (parts.size() < 5)
      return "ERR 400 usage: disk get <A|B> <filename> <local_path>\n";
    if (parts.size() > 5) return kSurplusWords;
    if (!is_safe_path(parts[4])) return "ERR 403 path-traversal-blocked\n";
    return with_synced_drive(parts[2], false, [&](t_drive* drv) -> std::string {
      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP —
      // variable is mutated (out-param/compound-assign/loop/reference)
      std::string err;
      auto raw = disk_read_file(drv, parts[3], err);
      if (!err.empty()) return "ERR " + err + "\n";
      // Strip AMSDOS header if present
      auto hdr_info = disk_parse_amsdos_header(raw);
      size_t offset = 0;
      size_t length = raw.size();
      if (hdr_info.valid && raw.size() >= 128) {
        offset = 128;
        length = hdr_info.file_length;
      }
      if (offset + length > raw.size()) length = raw.size() - offset;
      std::ofstream out(parts[4], std::ios::binary);
      if (!out) return "ERR failed to open " + parts[4] + "\n";
      out.write(reinterpret_cast<const char*>(raw.data() + offset),
                static_cast<std::streamsize>(length));
      out.close();
      // Only the close says whether the last buffer reached the disk.
      if (!out) return "ERR 500 write-failed " + parts[4] + "\n";
      return "OK bytes=" + std::to_string(length) + "\n";
    });
  }
  if (parts[1] == "put") {
    static const char* const kPutUsage =
        "ERR 400 usage: disk put <A|B> <local_path> [cpc_filename] "
        "[auto|basic|binary|ascii]\n";
    if (parts.size() < 4 || parts.size() > 6) return kPutUsage;
    // The trailing type word is optional and so is the name before it:
    // `disk put A prog.bas ascii` names the type, not a file "ASCII".
    DiskPutMode mode = DiskPutMode::AUTO;
    size_t name_args = parts.size() - 4;
    if (name_args > 0 && disk_parse_put_mode(parts.back(), mode)) {
      --name_args;
    } else if (name_args > 1) {
      return kPutUsage;  // two extra words, the last not a type
    }
    if (!is_safe_path(parts[3])) return "ERR 403 path-traversal-blocked\n";
    // Made before the machine is held: on Windows this throws on a name
    // that is not UTF-8, and a lease left that way keeps it paused.
    std::filesystem::path const local_file(parts[3]);
    return with_synced_drive(parts[2], true, [&](t_drive* drv) -> std::string {
      const std::string& local_path = parts[3];
      std::string cpc_name;
      if (name_args == 1) {
        cpc_name = parts[4];
        // Uppercase it
        for (auto& c : cpc_name)
          c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
      } else {
        cpc_name = disk_to_cpc_filename(local_path);
        if (cpc_name.empty())
          return "ERR cannot derive CPC filename from path\n";
      }
      // A directory opens as a stream on POSIX and reads as empty, so
      // it used to land on the disc as an empty file with an OK.
      std::error_code ec;
      if (!std::filesystem::is_regular_file(local_file, ec))
        return "ERR cannot open " + local_path + "\n";
      // Read after a size check, not before: the biggest thing that
      // can fit on a CPC disc is ~200K, so a mistyped path pointing at
      // a DVD image should be refused, not pulled into memory first.
      constexpr uintmax_t kMaxPutBytes = 1024u * 1024u;
      auto const size = std::filesystem::file_size(local_file, ec);
      if (!ec && size > kMaxPutBytes)
        return "ERR file too large (" + std::to_string(size) + " bytes, max " +
               std::to_string(kMaxPutBytes) + ")\n";
      std::ifstream in(local_path, std::ios::binary);
      if (!in) return "ERR cannot open " + local_path + "\n";
      std::vector<uint8_t> data;
      if (!read_rest(in, data)) return "ERR cannot read " + local_path + "\n";
      in.close();
      std::string const err =
          disk_put_file(drv, cpc_name, local_path, data, mode);
      if (!err.empty()) return "ERR " + err + "\n";
      return "OK\n";
    });
  }
  if (parts[1] == "rm") {
    if (parts.size() < 4) return "ERR 400 usage: disk rm <A|B> <filename>\n";
    return with_synced_drive(parts[2], true, [&](t_drive* drv) -> std::string {
      std::string const err = disk_delete_file(drv, parts[3]);
      if (!err.empty()) return "ERR " + err + "\n";
      return "OK\n";
    });
  }
  if (parts[1] == "info") {
    if (parts.size() < 4) return "ERR 400 usage: disk info <A|B> <filename>\n";
    return with_synced_drive(parts[2], false, [&](t_drive* drv) -> std::string {
      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP —
      // variable is mutated (out-param/compound-assign/loop/reference)
      std::string err;
      auto raw = disk_read_file(drv, parts[3], err);
      if (!err.empty()) return "ERR " + err + "\n";
      auto info = disk_parse_amsdos_header(raw);
      if (!info.valid) return "ERR no valid AMSDOS header\n";
      char buf[256];
      const char* type_str = "unknown";
      switch (info.type) {
        case AmsdosFileType::BASIC:
          type_str = "basic";
          break;
        case AmsdosFileType::PROTECTED:
          type_str = "protected";
          break;
        case AmsdosFileType::BINARY:
          type_str = "binary";
          break;
        default:
          break;
      }
      std::snprintf(buf, sizeof(buf),
                    "OK type=%s load=%04X exec=%04X size=%u\n", type_str,
                    info.load_addr, info.exec_addr, info.file_length);
      return std::string{buf};
    });
  }
  if (parts[1] == "sector") {
    if (parts.size() < 3)
      return "ERR 400 usage: disk sector (read|write|info) ...\n";

    if (parts[2] == "read") {
      // disk sector read <drive> <track> <side> <sector_id>
      if (parts.size() < 7)
        return "ERR 400 usage: disk sector read <drive> <track> <side> "
               "<sector_id>\n";
      // Read before the machine is held.
      auto const trk = static_cast<unsigned int>(parse_number(parts[4]));
      auto const side = static_cast<unsigned int>(parse_number(parts[5]));
      std::optional<uint8_t> const id = ipc_args::parse_sector_id(parts[6]);
      if (!id) return "ERR 400 bad-sector-id (hex, e.g. C1)\n";
      uint8_t const sector_id = *id;
      return with_synced_drive(
          parts[3], false, [&](t_drive* drv) -> std::string {
            // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP —
            // variable is mutated
            // (out-param/compound-assign/loop/reference)
            std::string err;
            auto data = disk_sector_read(drv, trk, side, sector_id, err);
            if (!err.empty()) return "ERR " + err + "\n";
            std::ostringstream resp;
            resp << "OK size=" << data.size() << "\n";
            resp << std::hex << std::uppercase << std::setfill('0');
            for (size_t i = 0; i < data.size(); i++) {
              if (i > 0) resp << ' ';
              resp << std::setw(2) << static_cast<unsigned>(data[i]);
            }
            resp << "\n";
            return resp.str();
          });
    }
    if (parts[2] == "write") {
      // disk sector write <drive> <track> <side> <sector_id> <hex_data>
      if (parts.size() < 8)
        return "ERR 400 usage: disk sector write <drive> <track> <side> "
               "<sector_id> <hex_data>\n";
      // Read before the machine is held.
      auto const trk = static_cast<unsigned int>(parse_number(parts[4]));
      auto const side = static_cast<unsigned int>(parse_number(parts[5]));
      std::optional<uint8_t> const id = ipc_args::parse_sector_id(parts[6]);
      if (!id) return "ERR 400 bad-sector-id (hex, e.g. C1)\n";
      uint8_t const sector_id = *id;
      auto const hex = ipc_args::parse_hex_bytes(parts, 7);
      if (!hex) return kBadHex;
      std::vector<uint8_t> const data(hex->begin(), hex->end());
      return with_synced_drive(
          parts[3], true, [&](t_drive* drv) -> std::string {
            // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP —
            // variable is mutated
            // (out-param/compound-assign/loop/reference)
            std::string const err =
                disk_sector_write(drv, trk, side, sector_id, data);
            if (!err.empty()) return "ERR " + err + "\n";
            return "OK\n";
          });
    }
    if (parts[2] == "info") {
      // disk sector info <drive> <track> <side>
      if (parts.size() < 6)
        return "ERR 400 usage: disk sector info <drive> <track> <side>\n";
      // Read before the machine is held.
      auto const trk = static_cast<unsigned int>(parse_number(parts[4]));
      auto const side = static_cast<unsigned int>(parse_number(parts[5]));
      return with_synced_drive(
          parts[3], false, [&](t_drive* drv) -> std::string {
            // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP —
            // variable is mutated
            // (out-param/compound-assign/loop/reference)
            std::string err;
            auto sectors = disk_sector_info(drv, trk, side, err);
            if (!err.empty()) return "ERR " + err + "\n";
            std::ostringstream resp;
            resp << "OK sectors=" << sectors.size() << "\n";
            resp << std::hex << std::uppercase << std::setfill('0');
            for (const auto& s : sectors) {
              resp << "C=" << std::setw(2) << static_cast<unsigned>(s.C)
                   << " H=" << std::setw(2) << static_cast<unsigned>(s.H)
                   << " R=" << std::setw(2) << static_cast<unsigned>(s.R)
                   << " N=" << std::setw(2) << static_cast<unsigned>(s.N)
                   << " size=" << std::dec << s.size << "\n";
              resp << std::hex;  // reset for next iteration
            }
            return resp.str();
          });
    }
    return "ERR 400 unknown sector subcommand (read|write|info)\n";
  }
  if (parts[1] == "status") {
    if (parts.size() < 3) return "ERR 400 usage: disk status <A|B>\n";
    const int unit = resolve_unit(parts[2]);
    if (unit < 0) return "ERR 400 invalid drive letter\n";
    CpcPauseLease lease;
    if (!lease.idle()) return z80_not_idle(lease);
    // A just-issued `load` only queues the FDC insert. Apply it while
    // idle so caps match the disc the agent thinks is mounted.
    subcycle_bridge_apply_pending_media();
    const FluxSaveCaps caps = disk_caps(unit);
    const auto* fdc = subcycle_bridge_fdc();
    const bool external =
        !drive_takes_image(unit) && fdc && fdc_media_present_unit(fdc, unit);
    lease.restore_run_state();
    if (external)
      return "OK present=1 backing=physical can_dsk=0 can_scp=0 can_hfe=0\n";
    const char* backing = "empty";
    if (caps.present) backing = caps.can_scp ? "flux" : "sector";
    std::ostringstream resp;
    resp << "OK present=" << (caps.present ? 1 : 0) << " backing=" << backing
         << " can_dsk=" << (caps.can_dsk ? 1 : 0)
         << " can_scp=" << (caps.can_scp ? 1 : 0)
         << " can_hfe=" << (caps.can_hfe ? 1 : 0) << "\n";
    return resp.str();
  }
  if (parts[1] == "save") {
    if (parts.size() < 4)
      return "ERR 400 usage: disk save <A|B> <path> [dsk|scp|hfe]\n";
    if (parts.size() > 5) return kSurplusWords;
    const int unit = resolve_unit(parts[2]);
    if (unit < 0) return "ERR 400 invalid drive letter\n";
    const std::string& path = parts[3];
    if (!is_safe_path(path)) return "ERR 403 path-traversal-blocked\n";
    std::string fmt_name = parts.size() >= 5 ? parts[4] : "dsk";
    for (auto& c : fmt_name)
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    SaveFormat fmt = SaveFormat::Dsk;
    if (fmt_name == "dsk") {
      fmt = SaveFormat::Dsk;
    } else if (fmt_name == "scp") {
      fmt = SaveFormat::Scp;
    } else if (fmt_name == "hfe") {
      fmt = SaveFormat::Hfe;
    } else {
      return "ERR 400 format must be dsk, scp, or hfe\n";
    }
    CpcPauseLease lease;
    if (!lease.idle()) return z80_not_idle(lease);
    subcycle_bridge_apply_pending_media();
    const FluxSaveCaps caps = disk_caps(unit);
    const bool allowed = (fmt == SaveFormat::Dsk && caps.can_dsk) ||
                         (fmt == SaveFormat::Scp && caps.can_scp) ||
                         (fmt == SaveFormat::Hfe && caps.can_hfe);
    if (!allowed) {
      lease.restore_run_state();
      if (!caps.present && fmt == SaveFormat::Dsk)
        return "ERR 404 empty-drive\n";
      return "ERR 409 save-format-unavailable\n";
    }
    std::string err;
    bool ok = false;
    if (subcycle_bridge_active()) {
      ok = flux_save_to_file(unit, fmt, path, err);
    } else {
      ok = dsk_save(path, unit == 0 ? &driveA : &driveB) == 0;
      if (!ok) err = "write error";
    }
    lease.restore_run_state();
    if (!ok) return "ERR 500 " + err + "\n";
    return "OK\n";
  }
  if (parts[1] == "eject") {
    if (parts.size() < 3) return "ERR 400 usage: disk eject <A|B>\n";
    const int unit = resolve_unit(parts[2]);
    if (unit < 0) return "ERR 400 invalid drive letter\n";
    CpcPauseLease lease;
    if (!lease.idle()) return z80_not_idle(lease);
    dsk_eject(unit == 0 ? &driveA : &driveB);
    // dsk_eject only queues FDC unmount for the next frame. Apply now
    // while the Z80 is idle so the next IPC command cannot pull
    // the disc back into the host view. This must run BEFORE clearing
    // CPC.driveA/B.file below: the deferred apply flushes any dirty
    // sectors back to that path (flush_dirty_media_unit), so clearing
    // it first would make the flush a silent no-op and drop the writes.
    subcycle_bridge_apply_pending_media();
    slot_clear(unit == 0 ? CPC.driveA : CPC.driveB);
    DiscWritesWent const went =
        subcycle_bridge_disc_writes_went(static_cast<uint8_t>(unit));
    lease.restore_run_state();
    if (went.unsaved) return "OK unsaved=1\n";
    if (!went.saved_as.empty())
      return "OK saved=" + quoted_path(went.saved_as) + "\n";
    return "OK\n";
  }
  return "ERR 400 unknown disk subcommand\n";
}

// --- Silicon Disc commands ---
std::string cmd_sdisc(const Words& parts, const std::string& /*line*/) {
  if (parts.size() < 2) return unknown_command(parts[0]);
  if (parts[1] == "status") {
    std::string const status = g_silicon_disc.enabled ? "enabled" : "disabled";
    std::string const allocated =
        g_silicon_disc.data ? "allocated" : "not-allocated";
    return "OK " + status + " " + allocated + " size=256K banks=4-7\n";
  }
  if (parts[1] == "clear") {
    if (!g_silicon_disc.enabled) return "ERR 400 silicon-disc-not-enabled\n";
    // The disc the CPC sees, not only the copy the next build loads
    // (beads-mtfy): the board's, changed with the machine held still.
    if (!config_change_machine(IpcConfigHold::Lease, [] {
          subcycle_bridge_silicon_disc_copy_in(nullptr);
        }))
      return err_with_context(409, "z80-not-idle");
    return "OK cleared 256K\n";
  }
  if (parts[1] == "save" && parts.size() >= 3) {
    if (!g_silicon_disc.enabled || !g_silicon_disc.data)
      return "ERR 400 silicon-disc-not-enabled\n";
    if (parts.size() > 3) return kSurplusWords;
    if (!is_safe_path(parts[2])) return "ERR 403 path-traversal-blocked\n";
    SiliconDisc image;  // copied out under the lease, written after it
    silicon_disc_init(image);
    bool saved = config_change_machine(IpcConfigHold::Lease, [&image] {
      subcycle_bridge_silicon_disc_copy_out(image.data);
    });
    if (!saved) {
      silicon_disc_free(image);
      return err_with_context(409, "z80-not-idle");
    }
    saved = silicon_disc_save(image, parts[2]);
    silicon_disc_free(image);
    if (saved) return "OK saved to " + parts[2] + "\n";
    return "ERR 500 save-failed\n";
  }
  if (parts[1] == "load" && parts.size() >= 3) {
    if (parts.size() > 3) return kSurplusWords;
    if (!is_safe_path(parts[2])) return "ERR 403 path-traversal-blocked\n";
    SiliconDisc image;  // read before the lease, copied in under it
    if (!silicon_disc_load(image, parts[2])) {
      silicon_disc_free(image);
      return "ERR 500 load-failed\n";
    }
    bool const loaded = config_change_machine(IpcConfigHold::Lease, [&image] {
      subcycle_bridge_silicon_disc_fit(true);  // a disabled disc too
      subcycle_bridge_silicon_disc_copy_in(image.data);
      ga_memory_manager();
    });
    silicon_disc_free(image);
    if (!loaded) return err_with_context(409, "z80-not-idle");
    return "OK loaded from " + parts[2] + "\n";
  }
  return "ERR 400 usage: sdisc (status|clear|save|load) [path]\n";
}

// --- Serial Interface commands ---
std::string cmd_serial(const Words& parts, const std::string& line) {
  if (parts.size() < 2) {
    return "ERR 400 usage: serial (status|send|send_string|config)\n";
  }
  if (parts[1] == "status") {
    auto cfg = g_serial_interface.get_config();
    std::stringstream ss;
    // The card's own registers, read off the board (the `tape status`
    // precedent): what the CPC sees at $FADD, not a host-side model.
    Rs232Regs card{};
    card.rr0 = 0x04;  // no board yet: nothing in flight, nothing received
    if (subcycle::Machine const* mach = subcycle_bridge_machine())
      rs232_peek(mach->rs232_card(), &card);
    ss << "OK enabled=" << (cfg.enabled ? 1 : 0)
       << " backend=" << static_cast<int>(cfg.backend_type)
       << " tx_empty=" << ((card.rr0 & 0x04) ? 1 : 0)
       << " rx_available=" << ((card.rr0 & 0x01) ? 1 : 0)
       << " rx_fifo=" << static_cast<int>(card.fifo_depth)
       << " rx_pending=" << g_serial_interface.rx_pending()
       << " rx_overrun=" << ((card.rr1 & 0x20) ? 1 : 0)
       << " baud=" << cfg.baud_rate;
    ss << " tx_dropped=" << g_serial_interface.tx_dropped();
    if (const auto backend = g_serial_interface.backend()) {
      ss << " backend_name=" << backend->name();
      ss << " backend_connected=" << (backend->connected() ? 1 : 0);
      ss << " backend_status=" << backend->status();
    }
    ss << "\n";
    return ss.str();
  }
  if ((parts[1] == "send" || parts[1] == "send_string") && parts.size() >= 3) {
    // Queued for the card's RX FIFO; the bridge feeds it as the FIFO
    // has room.
    if (!g_serial_interface.host_wired())
      return "ERR 409 serial-card-not-on-host-wire\n";
    std::string bytes;
    if (parts[1] == "send") {
      int byte = 0;
      try {
        byte = parse_int(parts[2]);
      } catch (const std::invalid_argument&) {
        return "ERR 400 bad-byte\n";
      } catch (const std::out_of_range&) {
        return "ERR 400 bad-byte\n";
      }
      if (byte < 0 || byte > 255) return "ERR 400 byte must be 0-255\n";
      bytes.push_back(static_cast<char>(byte));
    } else {
      size_t const pos = line.find("send_string ");
      if (pos == std::string::npos) return "ERR 400 bad-args\n";
      bytes = line.substr(pos + 12);
    }
    size_t const queued = g_serial_interface.queue_rx(
        reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
    if (queued < bytes.size())
      return "ERR 507 rx-queue-full queued=" + std::to_string(queued) + "\n";
    if (parts[1] == "send") return "OK sent byte " + parts[2] + "\n";
    return "OK sent " + std::to_string(bytes.size()) + " bytes\n";
  }
  if (parts[1] == "config") {
    if (parts.size() == 3 && parts[2] == "get") {
      auto cfg = g_serial_interface.get_config();
      std::stringstream ss;
      ss << "OK enabled=" << (cfg.enabled ? 1 : 0)
         << " backend=" << static_cast<int>(cfg.backend_type)
         << " device=" << cfg.device_path << " tcp_host=" << cfg.tcp_host
         << " tcp_port=" << cfg.tcp_port << " baud=" << cfg.baud_rate << "\n";
      return ss.str();
    }
    if (parts.size() >= 5 && parts[2] == "set") {
      if (parts[3] == "enabled") {
        auto cfg = g_serial_interface.get_config();
        cfg.enabled = (parse_int(parts[4]) != 0);
        g_serial_interface.set_config(cfg);
        g_serial_interface.apply_config();
        return "OK\n";
      }
      if (parts[3] == "backend") {
        auto cfg = g_serial_interface.get_config();
        cfg.backend_type = static_cast<SerialBackendType>(parse_int(parts[4]));
        g_serial_interface.set_config(cfg);
        g_serial_interface.apply_config();
        return "OK (reset to apply backend change)\n";
      }
      if (parts[3] == "baud") {
        auto cfg = g_serial_interface.get_config();
        cfg.baud_rate = parse_int(parts[4]);
        g_serial_interface.set_config(cfg);
        g_serial_interface.apply_config();
        return "OK\n";
      }
      return "ERR 400 unknown serial config key\n";
    }
    return "ERR 400 usage: serial config (get|set key value)\n";
  }
  return "ERR 400 usage: serial (status|send|send_string|config)\n";
}

// --- Plotter commands ---
std::string cmd_plotter(const Words& parts, const std::string& /*line*/) {
  if (parts.size() < 2) {
    return "ERR 400 usage: plotter (status|export [path]|clear)\n";
  }
  if (parts[1] == "status") {
    // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
    // mutated (out-param/compound-assign/loop/reference)
    std::stringstream ss;
    PlotterViewStatus pv;
    if (!plotter_view_status(pv)) return err_with_context(409, "z80-not-idle");
    ss << "OK pen=" << pv.pen << " pen_down=" << (pv.pen_down ? 1 : 0)
       << " x=" << pv.x << " y=" << pv.y << " segments=" << pv.segments
       << " page_overflow=" << (pv.page_overflow ? 1 : 0) << "\n";
    return ss.str();
  }
  if (parts[1] == "export") {
    if (parts.size() > 3) return kSurplusWords;
    std::string const path =
        (parts.size() >= 3) ? parts[2] : "plotter_output.svg";
    // Reject path traversal and absolute paths
    if (std::filesystem::path(path).is_absolute() ||
        path.find("..") != std::string::npos) {
      return "ERR 403 path-traversal-blocked\n";
    }
    PlotExportError err;
    if (plotter_view_export_svg(path, err)) {
      return "OK exported to " + path + "\n";
    }
    return std::string("ERR 500 export-failed ") + err.token() + " " +
           err.reason + "\n";
  }
  if (parts[1] == "clear") {
    if (!plotter_view_clear()) return err_with_context(409, "z80-not-idle");
    return "OK\n";
  }
  return "ERR 400 usage: plotter (status|export [path]|clear)\n";
}

// --- ROM slot management ---
std::string cmd_rom(const Words& parts, const std::string& /*line*/) {
  if (parts.size() < 2) return unknown_command(parts[0]);
  if (parts[1] == "list") {
    // rom_file is written by rom load/unload and the rebuild under a
    // lease; snapshot it under the same lease.
    CpcPauseLease lease;
    if (!lease.idle()) return z80_not_idle(lease);
    std::ostringstream oss;
    oss << "OK";
    for (int i = 0; i < MAX_ROM_SLOTS; i++) {
      oss << " " << i << "=";
      if (CPC.rom_file[i].empty()) {
        oss << "(empty)";
      } else {
        oss << CPC.rom_file[i];
      }
    }
    oss << "\n";
    lease.restore_run_state();
    return oss.str();
  }
  if (parts[1] == "load" && parts.size() >= 4) {
    int slot = -1;
    try {
      slot = parse_int(parts[2]);
    } catch (const std::exception&) {
    }
    if (slot < 0 || slot >= MAX_ROM_SLOTS) return "ERR 400 slot must be 0-31\n";
    std::string path;
    for (size_t pi = 3; pi < parts.size(); pi++) {
      if (!path.empty()) path += " ";
      path += parts[pi];
    }
    // Strip surrounding quotes
    if (path.size() >= 2 && path.front() == '"' && path.back() == '"') {
      path = path.substr(1, path.size() - 2);
    }
    if (path.empty()) return "ERR 400 missing-path\n";
    if (!is_safe_path(path)) return "ERR 403 path-traversal-blocked\n";
    // Resolve relative paths against rom_path
    if (path[0] != '/' && path[0] != '\\' &&
        (path.size() < 2 || path[1] != ':')) {
      path = CPC.rom_path + "/" + path;
    }
    // Read outside the lease, by the reader the boot path uses.
    RomImageError why = RomImageError::None;
    auto image = read_expansion_rom(path, why);
    switch (why) {
      case RomImageError::None:
        break;
      case RomImageError::Missing:
        return "ERR 404 file-not-found\n";
      case RomImageError::TooShort:
        return "ERR 400 file-too-small\n";
      case RomImageError::TooBig:
        return "ERR 400 rom-too-big (max 16K)\n";
      case RomImageError::NotARom:
        return "ERR 400 not-a-valid-rom\n";
      case RomImageError::ReadError:
        return "ERR 400 rom-read-error\n";
    }
    // Mutate the live ROM table under a pause lease: a concurrent machine
    // rebuild (release_previous_machine) frees memmap_ROM, and a double
    // free here is the same crash class as beads-nzhe.
    CpcPauseLease lease;
    if (!lease.idle()) return z80_not_idle(lease);
    fit_expansion_rom(slot, std::move(image));
    CPC.rom_file[slot] = path;
    lease.restore_run_state();
    return "OK\n";
  }
  if (parts[1] == "unload" && parts.size() >= 3) {
    int slot = -1;
    try {
      slot = parse_int(parts[2]);
    } catch (const std::exception&) {
    }
    if (slot < 0 || slot >= MAX_ROM_SLOTS) return "ERR 400 slot must be 0-31\n";
    if (slot < 2) return "ERR 400 cannot-unload-system-rom\n";
    // Same lease as `rom load`: free under the pause so a rebuild cannot
    // free the same image concurrently (beads-nzhe).
    CpcPauseLease lease;
    if (!lease.idle()) return z80_not_idle(lease);
    unload_expansion_rom(slot);
    lease.restore_run_state();
    return "OK\n";
  }
  if (parts[1] == "info" && parts.size() >= 3) {
    int slot = -1;
    try {
      slot = parse_int(parts[2]);
    } catch (const std::exception&) {
    }
    if (slot < 0 || slot >= MAX_ROM_SLOTS) return "ERR 400 slot must be 0-31\n";
    // Read the image under a pause lease: `rom load/unload` frees it, and
    // a crc32 over a freed 16K is the same UAF class as beads-nzhe.
    CpcPauseLease lease;
    if (!lease.idle()) return z80_not_idle(lease);
    // Load the pointer once: `rom unload` replaces it under its own lease.
    byte const* const img = memmap_ROM[slot];
    if (img == nullptr) {
      lease.restore_run_state();
      return "OK slot=" + std::to_string(slot) + " loaded=false\n";
    }
    // Compute CRC32 of ROM data
    uLong crc = crc32(0L, nullptr, 0);
    crc = crc32(crc, img, 16384);
    std::string const path = CPC.rom_file[slot];
    lease.restore_run_state();
    char buf[64];
    snprintf(buf, sizeof(buf), "OK slot=%d loaded=true size=16384 crc=%08lX",
             slot, static_cast<unsigned long>(crc));
    return std::string(buf) + " path=" + path + "\n";
  }
  return "ERR 400 bad-rom-cmd (list|load|unload|info)\n";
}

// ── m4 ──
std::string cmd_m4(const Words& parts, const std::string& /*line*/) {
  if (parts.size() < 2) return unknown_command(parts[0]);
  if (parts[1] == "status") {
    int open_files = 0;
    for (auto& open_file : g_m4board.open_files) {
      if (open_file) open_files++;
    }
    std::string const sd_path = g_m4board.sd_root_path;
    std::ostringstream oss;
    oss << "OK enabled=" << (g_m4board.enabled ? 1 : 0)
        << " sd_path=" << (sd_path.empty() ? "(none)" : sd_path)
        << " dir=" << g_m4board.current_dir.get() << " files=" << open_files
        << "/" << M4Board::MAX_FILES - 1  // 0 is no descriptor
        << " cmds=" << g_m4board.cmd_count << "\n";
    return oss.str();
  }
  if (parts[1] == "ls") {
    if (g_m4board.sd_root_path.empty()) return "ERR 400 no-sd-path\n";
    // Inside a DSK container — list files from the disk image, not the host
    // FS
    if (g_m4board.container_type != M4Board::ContainerType::NONE &&
        g_m4board.container_drive) {
      // NOLINTNEXTLINE(misc-const-correctness): clang-tidy FP — variable is
      // mutated (out-param/compound-assign/loop/reference)
      std::string err;
      std::vector<DiskFileEntry> files;
      if (cpc_with_machine_held([&] {
            if (g_m4board.container_drive)
              files = disk_list_files(g_m4board.container_drive, err);
            return 0;
          }) != 0)
        return "ERR 409 z80-not-idle\n";
      if (!err.empty()) return "ERR 500 " + err + "\n";
      std::string resp = "OK\n";
      for (const auto& f : files) resp += f.display_name + "\n";
      return resp;
    }
    try {
      auto const dir = m4_sd_resolve(g_m4board.current_dir);
      if (!dir) return "ERR 403 path-traversal\n";
      std::string resp = "OK\n";
      for (const auto& entry : std::filesystem::directory_iterator(dir->host)) {
        std::string const name = m4_host_name(entry.path());
        if (name.empty() || name[0] == '.') continue;
        if (entry.is_directory())
          resp += ">" + name + "\n";
        else
          resp += name + "\n";
      }
      return resp;
    } catch (const std::system_error& e) {
      return "ERR 500 " + std::string(e.what()) + "\n";
    }
  }
  if (parts[1] == "cd" && parts.size() >= 3) {
    if (parts.size() > 3) return kSurplusWords;
    // Between two frames: the CPC's own M4 commands use the directory and
    // the disc image it may be in.
    M4CdResult result = M4CdResult::HostError;
    std::string error;
    if (cpc_with_machine_held([&] {
          result = m4board_change_dir(parts[2], error);
          return 0;
        }) != 0)
      return "ERR 409 z80-not-idle\n";
    switch (result) {
      case M4CdResult::Ok:
        return "OK " + g_m4board.current_dir.get() + "\n";
      case M4CdResult::NoSdPath:
        return "ERR 400 no-sd-path\n";
      case M4CdResult::Outside:
        return "ERR 403 path-traversal\n";
      case M4CdResult::InImage:
        return "ERR 400 cannot-cd-inside-container\n";
      case M4CdResult::NotADirectory:
        return "ERR 404 not-a-directory\n";
      case M4CdResult::BadImage:
        return "ERR 500 cannot-open-dsk\n";
      case M4CdResult::HostError:
        break;
    }
    return "ERR 500 " + error + "\n";
  }
  if (parts[1] == "reset") {
    if (!CPC.paused) return "ERR 400 pause-first\n";
    m4board_cleanup();
    m4board_reset();
    return "OK\n";
  }
  if (parts[1] == "wifi") {
    if (parts.size() < 3) {
      return std::string("OK ") + (g_m4board.network_enabled ? "1" : "0") +
             "\n";
    }
    g_m4board.network_enabled = (parts[2] != "0");
    return "OK\n";
  }
  if (parts[1] == "http") {
    if (parts.size() < 3 || parts[2] == "status") {
      std::ostringstream oss;
      oss << "OK running=" << (g_m4_http.is_running() ? 1 : 0)
          << " port=" << g_m4_http.port() << " bind=" << g_m4_http.bind_ip()
          << "\n";
      return oss.str();
    }
    if (parts[2] == "start") {
      if (g_m4_http.is_running()) return "OK already-running\n";
      if (!g_m4_http.start(CPC.m4_http_port, CPC.m4_bind_ip))
        return "ERR 500 no-free-port\n";
      return "OK started\n";
    }
    if (parts[2] == "stop") {
      g_m4_http.stop();
      return "OK stopped\n";
    }
    return "ERR 400 usage: m4 http [start|stop|status]\n";
  }
  if (parts[1] == "ports") {
    auto mappings = g_m4_http.get_port_mappings_snapshot();
    if (mappings.empty()) return "OK count=0\n";
    std::ostringstream oss;
    oss << "OK count=" << mappings.size();
    for (const auto& m : mappings) {
      oss << " " << m.cpc_port << ":" << m.host_port
          << (m.user_override ? ":user" : ":auto")
          << (m.active ? ":active" : ":idle");
    }
    oss << "\n";
    return oss.str();
  }
  if (parts[1] == "port" && parts.size() >= 3) {
    if (parts[2] == "set" && parts.size() >= 5) {
      try {
        unsigned long const cpc_val = std::stoul(parts[3]);
        unsigned long const host_val = std::stoul(parts[4]);
        if (cpc_val < 1 || cpc_val > 65535)
          return "ERR 400 cpc port out of range (1-65535)\n";
        if (host_val < 1 || host_val > 65535)
          return "ERR 400 host port out of range (1-65535)\n";
        g_m4_http.set_port_mapping(static_cast<uint16_t>(cpc_val),
                                   static_cast<uint16_t>(host_val), true);
        return "OK\n";
      } catch (const std::exception& e) {
        return std::string("ERR 400 ") + e.what() + "\n";
      }
    }
    if (parts[2] == "del" && parts.size() >= 4) {
      try {
        unsigned long const cpc_val = std::stoul(parts[3]);
        if (cpc_val < 1 || cpc_val > 65535)
          return "ERR 400 port out of range (1-65535)\n";
        g_m4_http.remove_port_mapping(static_cast<uint16_t>(cpc_val));
        return "OK\n";
      } catch (const std::exception& e) {
        return std::string("ERR 400 ") + e.what() + "\n";
      }
    }
    return "ERR 400 usage: m4 port set <cpc> <host> | m4 port del <cpc>\n";
  }
  return "ERR 400 usage: m4 (status|ls|cd|reset|wifi|http|ports|port)\n";
}

}  // namespace

void register_hardware_commands() {
  register_command(
      "disk", "HARDWARE",
      "disk formats | format <A|B> <format> | new <path> [format] "
      "[sector|flux] [--force] | status|eject <A|B> | save <A|B> <path> "
      "[dsk|scp|hfe] | "
      "ls|info <A|B> | cat|rm <A|B> <file> | get <A|B> <file> <path> | put "
      "<A|B> <path> [file] [auto|basic|binary|ascii] | sector ...",
      "Manage emulated floppy disks",
      "`new` keeps a file that is already there unless --force is given.\n"
      "High-level disk management. Mutations (format/put/rm/sector write) "
      "push to the live FDC; a failed push rolls the host view back so "
      "`disk ls` cannot show the rejected edit. Save writes the live FDC "
      "medium (never a stale host t_drive when the board is running).\n"
      "  status: Presence and save caps (present, backing, can_dsk/scp/hfe).\n"
      "  save: Persist drive A/B to a host path. Default format dsk. scp/hfe "
      "require flux backing on A; otherwise ERR 409. ERR 404 for dsk on an "
      "empty drive. ERR 500 on a genuine write failure. Traversal "
      "rejected.\n"
      "  eject: Unmount the drive (no GUI confirm). Dirty media follows the "
      "same flush-on-eject path as the File menu. Replies OK "
      "saved=\"<path>\" when the writes went to another file than the disc's "
      "own, OK unsaved=1 when no file took them (kept in memory and tried "
      "again).\n"
      "  ls: Lists files on the disk currently in the specified drive.\n"
      "  put: Copies a file from the host machine onto the emulated disk. "
      "The optional last word picks how: basic (AMSDOS header type 0, a "
      "tokenised program), binary (header type 2, load/exec 0), ascii (no "
      "header, as SAVE\"x\",A writes it: bare LF becomes CR LF and the "
      "text ends at the first ^Z, so RUN\" tokenises it). Without it (auto): "
      "a file that already has an AMSDOS header is written unchanged; "
      ".txt/.asc are ascii; a .bas is basic when it holds a 0x00 byte (it is "
      "tokenised) and ascii otherwise; anything else is binary. The host "
      "extension decides, or the CPC name's when the host one is none of "
      "these.",
      cmd_disk);

  register_command("rom", "HARDWARE",
                   "rom list | rom load <slot> <path> | rom unload <slot> | "
                   "rom info <slot>",
                   "Manage expansion ROMs",
                   "Lists currently mapped ROMs or loads a new ROM image into "
                   "a specific slot (0-31). A ROM is up to 16K.",
                   cmd_rom);

  register_command(
      "serial", "HARDWARE",
      "serial status | serial send <byte> | serial send_string <text> | "
      "serial config get | serial config set <key> <value>",
      "Inspect and control the Amstrad serial interface",
      "Reports card/backend state, sends bytes or text, and reads or changes "
      "serial settings.",
      cmd_serial);

  register_command(
      "asic", "HARDWARE",
      "asic sprite <0-15> | asic palette | asic dma [<0-2>]",
      "Read 6128+ ASIC hardware state",
      "Query Plus Range hardware registers.\n"
      "  sprite:  Position, magnification and visibility for sprite 0-15.\n"
      "  palette: 32-colour ASIC RGB palette.\n"
      "  dma:     DMA channel transfer registers (0-2, or all).",
      cmd_asic);

  register_command(
      "sdisc", "HARDWARE",
      "sdisc status | sdisc clear | sdisc save <path> | sdisc load <path>",
      "Silicon Disc (256 KB RAM disc)",
      "Manage the 256 KB battery-backed Silicon Disc in banks 4-7 (6128+ "
      "only).\n"
      "  status: Show enabled/disabled and allocation.\n"
      "  clear:  Zero all contents.\n"
      "  save/load: Persist to/from file.",
      cmd_sdisc);

  register_command(
      "plotter", "HARDWARE",
      "plotter status | plotter export [path] | plotter clear",
      "HP-GL plotter emulation",
      "Query and control the HP 7470A plotter emulation.\n"
      "  status: Show pen position, pen up/down, selected pen, segment count "
      "and page_overflow (1 if drawing was truncated).\n"
      "  export: Export current drawing to SVG (default: plotter_output.svg).\n"
      "          On failure: ERR 500 export-failed "
      "<cannot-open|write-error|machine-busy> <reason>.\n"
      "  clear:  Clear all drawn segments.",
      cmd_plotter);

  register_command(
      "m4", "HARDWARE",
      "m4 status | m4 ls | m4 cd <path> | m4 reset | m4 wifi [0|1] | m4 http "
      "[start|stop|status] | m4 ports | m4 port set/del <cpc> [host]",
      "M4 Board virtual filesystem & HTTP server",
      "Manage M4 Board virtual SD card backed by a host directory.\n"
      "  status: Show enabled state, open files, command count.\n"
      "  ls:     List files in current directory.\n"
      "  cd:     Change directory (path traversal protected).\n"
      "  reset:  Reset board state.\n"
      "  wifi:   Toggle network enable.",
      cmd_m4);
}
}  // namespace ipc_commands
