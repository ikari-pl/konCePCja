// The MEDIA commands of the text IPC server: tape, cartridge, snapshots,
// screenshots and recordings.
// Each handler sits above the registration that names it, at the end of the
// file.
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "avi_recorder.h"
#include "errors.h"
#include "gif_recorder.h"
#include "host_state.h"
#include "host_surface.h"
#include "hw/memory.h"
#include "hw/tape.h"
#include "hw_views.h"
#include "imgui_ui_testable.h"
#include "ipc_args_testable.h"
#include "ipc_commands.h"
#include "ipc_mru.h"
#include "kcpc/kcpc_host.h"
#include "koncepcja.h"
#include "log.h"
#include "slotshandler.h"
#include "subcycle/machine.h"
#include "subcycle_bridge.h"
#include "tape_line_in.h"
#include "wav_recorder.h"
#include "ym_recorder.h"
#include "z80_view.h"
#ifdef KONCPC_SDL
#include "video_host.h"
#endif

extern t_CPC CPC;

namespace ipc_commands {
namespace {
// The reply to `screenshot`, from what the copy and the write came to.
std::string screenshot_reply(kcpc::Status saved) {
  if (saved == kcpc::Status::kInternal) return "ERR 500 write-failed\n";
  if (const char* why = frame_copy_refusal(saved)) {
    return std::string("ERR 503 ") + why + "\n";
  }
  return "OK\n";
}

std::string cmd_screenshot(const Words& parts, const std::string& /*line*/) {
  if (parts.size() >= 3 && parts[1] == "window") {
#ifndef KONCPC_SDL
    // The SDL-free build has no window to photograph; `screenshot <path>`
    // writes the CPC frame.
    return "ERR 503 no-window\n";
#else
    if (parts.size() > 3) return kSurplusWords;
    const std::string& path = parts[2];
    if (!is_safe_path(path)) return "ERR 403 path-traversal-blocked\n";
    if (g_headless) return "ERR 503 no-window\n";
    // Force z80_execute to return so the main loop can render a frame.
    // Under a lease: the machine is borrowed, not stopped, and goes back
    // to what it was even with another actor's lease overlapping.
    z80_stop_requested.store(true, std::memory_order_relaxed);
    CpcPauseLease lease(CpcPauseLeaseMode::PauseOnly);
    std::uint64_t const before = video_window_screenshots_taken();
    video_request_window_screenshot(path);
    // Wait (up to 5 seconds) for the render thread to have served it. The
    // file alone says nothing: it may be an earlier one, or half written.
    auto const deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    std::string reply = "ERR 504 timeout\n";
    while (std::chrono::steady_clock::now() < deadline) {
      if (video_window_screenshots_taken() != before) {
        reply = video_window_screenshot_written() ? "OK\n"
                                                  : "ERR 500 write-failed\n";
        break;
      }
      if (ipc_server_stopping()) {
        reply = "ERR 503 shutting-down\n";
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    lease.restore_run_state();
    return reply;
#endif
  }
  if (parts.size() >= 2) {
    if (parts.size() > 2) return kSurplusWords;
    if (!is_safe_path(parts[1])) return "ERR 403 path-traversal-blocked\n";
    return screenshot_reply(dumpScreenTo(parts[1]));
  }
  return screenshot_reply(dumpScreen());
}

std::string cmd_cart(const Words& parts, const std::string& /*line*/) {
  if (parts.size() != 2 || parts[1] != "status") return "ERR 400 bad-args\n";
  // Both halves of the reply under one lease, so no frame — and no
  // cartridge load, which takes a lease of its own — runs while they are
  // read and the pair cannot mix. Copy under the lease, format after it
  // lets go.
  CpcPauseLease lease;
  if (!lease.idle()) return z80_not_idle(lease);
  int block = 0;
  int banks = 0;
  if (const subcycle::Machine* mach = subcycle_bridge_machine()) {
    const Device* mem = mach->memory();
    block = mem_cart_block(mem);
    banks = mem_cart_banks(mem);
  }
  // What the host last put in the port: a leaf lock, taken in the same
  // lease-then-notes order the loaders take.
  MediaState const held = media_state(MediaSlot::Cartridge);
  lease.restore_run_state();
  // The wire field is a u8; the loaders cap the image at 96 pages, but
  // mem_load_cartridge is public and computes bytes/16K unbounded.
  banks = banks > 255 ? 255 : banks;
  std::ostringstream os;
  os << "OK present=" << (held.present ? 1 : 0) << " block=" << block
     << " banks=" << banks << " file=" << quoted_path(held.path) << "\n";
  return os.str();
}

std::string cmd_tape(const Words& parts, const std::string& /*line*/) {
  if (parts.size() < 2) return "ERR 400 bad-args\n";
  subcycle::Machine* mach = subcycle_bridge_machine();
  if (parts[1] == "play" || parts[1] == "stop") {
    CpcPauseLease lease;
    if (!lease.idle()) return z80_not_idle(lease);
    CPC.tape_play_button = parts[1] == "play" ? 0x10 : 0;
    host_tape_publish(CPC.tape_motor, CPC.tape_play_button);
    lease.restore_run_state();
    return ok_with_context();
  }
  if (parts[1] == "rewind") {
    // The deck is live wiring: moved only while nothing clocks it.
    CpcPauseLease lease;
    if (!lease.idle()) return z80_not_idle(lease);
    if (mach) mach->tape_rewind_deck();
    lease.restore_run_state();
    return ok_with_context();
  }
  if (parts[1] == "eject") {
    // Through the loader's eject, like the File menu: the host's copy of
    // the tape goes with the deck's, and the change is announced. It
    // only queues the deck's half for the next frame; apply it now, with
    // the Z80 idle, as `disk eject` does.
    CpcPauseLease lease;
    if (!lease.idle()) return z80_not_idle(lease);
    tape_eject();
    subcycle_bridge_apply_pending_media();
    CPC.tape.file = "";
    tape_scan_blocks();  // no tape, no blocks
    lease.restore_run_state();
    return ok_with_context();
  }
  if (parts[1] == "seek" && parts.size() >= 3) {
    // tape seek <block> — jump the deck to the Nth scanned block
    // (engine=1); the deck walks its own cdt to the ordinal. Applied on the
    // Z80 thread at the frame boundary. Range-checked against the host
    // block table.
    if (!mach) return "ERR 409 subcycle-engine-only\n";
    CpcPauseLease lease;
    if (!lease.idle()) return z80_not_idle(lease);
    const int nblk = static_cast<int>(g_host_tape.block_offsets.size());
    lease.restore_run_state();
    if (nblk == 0) return "ERR 409 no-tape\n";
    try {
      const int blk = std::stoi(parts[2]);
      if (blk < 0 || blk >= nblk) return "ERR 400 block-out-of-range\n";
      subcycle_bridge_request_tape_seek(static_cast<uint32_t>(blk));
      return ok_with_context();
    } catch (const std::invalid_argument&) {
      return "ERR 400 bad-args\n";
    } catch (const std::out_of_range&) {
      return "ERR 400 bad-args\n";
    }
  }
  if (parts[1] == "status") {
    std::ostringstream os;
    CpcPauseLease lease;
    if (!lease.idle()) return z80_not_idle(lease);
    os << "OK play=" << (CPC.tape_play_button ? 1 : 0);
    if (mach) {
      TapeRegs tr{};
      tape_peek(mach->tape(), &tr);
      os << " attached=" << static_cast<int>(tr.attached)
         << " motor=" << static_cast<int>(tr.motor)
         << " level=" << static_cast<int>(tr.level) << " block=" << tr.block
         << " pos=" << tr.pos << " linein=" << static_cast<int>(tr.line_mode)
         << " lineout=" << (tape_line_out_active() ? 1 : 0)
         << " error=" << static_cast<int>(tr.error);
    }
    // Loaded cassette path (CPC.tape.file). Printed outside the `mach`
    // gate so it reports under either engine. Trailing field: existing
    // parsers keyed to the front of the line are unaffected.
    os << " file=\"" << CPC.tape.file << "\"";
    lease.restore_run_state();
    os << "\n";
    return os.str();
  }
  if (parts[1] == "volume") {
    // tape volume [<0-100>] — level of the tape data monitor ("screech");
    // no arg reports. Persists via [sound] tape_data_volume.
    if (parts.size() >= 3) {
      try {
        int const vol = std::clamp(std::stoi(parts[2]), 0, 100);
        tape_line_out_set_volume(vol / 100.0f);
      } catch (const std::invalid_argument&) {
        return "ERR 400 bad-args\n";
      } catch (const std::out_of_range&) {
        return "ERR 400 bad-args\n";
      }
    }
    std::ostringstream os;
    os << "OK volume="
       << static_cast<int>((tape_line_out_volume() * 100.0f) + 0.5f) << "\n";
    return os.str();
  }
  // The frame runner feeds both streams at the end of every frame, so they
  // are opened and closed only while it is idle.
  if (parts[1] == "lineout" && parts.size() >= 3) {
    if (!mach) return "ERR 409 subcycle-engine-only\n";
    if (parts[2] == "off") {
      CpcPauseLease lease;
      if (!lease.idle()) return z80_not_idle(lease);
      tape_line_out_disarm(*mach);
      lease.restore_run_state();
      return "OK\n";
    }
    if (parts[2] == "on") {
      // tape lineout on [left|right] [rdata|wdata] — opt-in, soft-ramped,
      // auto-disarmed on any audio device change (cable-swap guard).
      int ch = 0;
      bool src_rdata = true;
      for (size_t i = 3; i < parts.size(); i++) {
        if (parts[i] == "right")
          ch = 1;
        else if (parts[i] == "left")
          ch = 0;
        else if (parts[i] == "wdata")
          src_rdata = false;
        else if (parts[i] == "rdata")
          src_rdata = true;
      }
      CpcPauseLease lease;
      if (!lease.idle()) return z80_not_idle(lease);
      bool const armed = tape_line_out_arm(*mach, ch, src_rdata);
      lease.restore_run_state();
      return armed ? "OK ramping\n" : "ERR 503 no-playback-device\n";
    }
  }
  if (parts[1] == "linein" && parts.size() >= 3) {
    if (!mach) return "ERR 409 subcycle-engine-only\n";
    if (parts[2] == "off") {
      CpcPauseLease lease;
      if (!lease.idle()) return z80_not_idle(lease);
      tape_line_in_stop();
      mach->tape_line_in(false);
      lease.restore_run_state();
      return "OK\n";
    }
    if (parts[2] == "on") {
      if (!tape_line_in_speed_ok()) return "ERR 409 speed-not-real-time\n";
      int ch = 0;
      if (parts.size() >= 4)
        // NOLINTNEXTLINE(readability-avoid-nested-conditional-operator)
        ch = parts[3] == "right" ? 1 : parts[3] == "mix" ? 2 : 0;
      std::string error;
      CpcPauseLease lease;
      if (!lease.idle()) return z80_not_idle(lease);
      bool const started = tape_line_in_start(ch, &error);
      // Opening a new input closes the old stream even if the open fails.
      mach->tape_line_in(started);
      lease.restore_run_state();
      if (!started) {
        LOG_ERROR("tape line-in: cannot start recording: " << error);
        return "ERR 503 no-recording-device\n";
      }
      const char* const channels[] = {"left", "right", "mix"};
      LOG_INFO("tape line-in: recording (channel " << channels[ch] << ")");
      return "OK\n";
    }
  }
  return "ERR 400 bad-args\n";
}

std::string cmd_snapshot(const Words& parts, const std::string& /*line*/) {
  if (parts.size() < 2) return "ERR 400 usage: snapshot (save|load) <path>\n";
  if (parts[1] == "save") {
    if (parts.size() < 3) return "ERR 400 bad-args\n";
    if (parts.size() > 3) return kSurplusWords;
    if (!is_safe_path(parts[2])) return "ERR 403 path-traversal-blocked\n";
    // Only a file is written: a pipe would hold the machine paused until
    // somebody read it.
    std::error_code ec;
    if (std::filesystem::exists(parts[2], ec) &&
        !std::filesystem::is_regular_file(parts[2], ec))
      return "ERR 500 snapshot-save\n";
    CpcPauseLease lease;
    if (!lease.idle()) return z80_not_idle(lease);
    int const rc = snapshot_save(parts[2]);
    lease.restore_run_state();
    return rc == 0 ? ok_with_context() : "ERR 500 snapshot-save\n";
  }
  if (parts[1] == "load") {
    if (parts.size() < 3) return "ERR 400 bad-args\n";
    if (parts.size() > 3) return kSurplusWords;
    if (!is_safe_path(parts[2])) return "ERR 403 path-traversal-blocked\n";
    int const rc = snapshot_load_alone(parts[2]);
    if (rc == ERR_Z80_NOT_IDLE) return err_with_context(409, "z80-not-idle");
    if (rc != 0) return "ERR 500 snapshot-load\n";
    ipc_mru_stage(&t_CPC::mru_snaps, parts[2]);
    return ok_with_context();
  }
  return "ERR 400 usage: snapshot (save|load) <path>\n";
}

// Frame dumps: frames dump <path_pattern> <count> [delay_cs]
// If path ends in .gif → animated GIF; otherwise → PNG series
std::string cmd_frames(const Words& parts, const std::string& /*line*/) {
  if (parts.size() >= 4 && parts[1] == "dump") {
    const std::string& pattern = parts[2];
    if (!is_safe_path(pattern)) return "ERR 403 path-traversal-blocked\n";
    if (parts.size() > 5) return kSurplusWords;
    int const frame_count = parse_int(parts[3]);
    if (frame_count < 1 || frame_count > 10000) return "ERR 400 bad-count\n";

    // Check if output is GIF
    std::string lower_pattern = pattern;
    for (auto& c : lower_pattern)
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    bool const is_gif =
        (lower_pattern.size() >= 4 &&
         lower_pattern.substr(lower_pattern.size() - 4) == ".gif");

    // Advance one frame. False when a breakpoint stopped the machine
    // mid-step: the frame never completes, and the old unbounded spin on
    // frame_step_active wedged this connection for good. The recording
    // ends there with what it has; the stop is the caller's `wait bp`.
    auto step_one_frame = [&]() -> bool {
      if (!g_ipc_instance) return true;
      uint64_t const ticket = g_ipc_instance->arm_frame_step(1);
      // Another actor's frame step: the recording ends here, as at a stop.
      if (ticket == 0) return false;
      // cpc_run(), not cpc_resume(): the latter is dropped while another
      // actor holds a pause lease, and the frame then never came
      // (beads-pja3).
      cpc_run();
      g_ipc_instance->wait_frame_step_done(ticket);
      return !g_ipc_instance->breakpoint_hit_pending() &&
             !ipc_server_stopping();
    };
    if (g_ipc_instance && g_ipc_instance->frame_step_active.load()) {
      return err_with_context(409, "frame-step-busy");
    }
    if (is_gif) {
      // Animated GIF of the machine's own frame, each row shown twice so
      // the picture keeps its shape (768x544), copied once the step has
      // stopped the machine (beads-0ir.1). Not the host surface: that is
      // the window's size, and the runner has moved on to its next buffer.
      int delay_cs = 2;  // default: 50fps (matches CPC VBL rate)
      if (parts.size() >= 5) delay_cs = parse_int(parts[4]);
      // The file format keeps the delay in 16 bits.
      if (delay_cs < 1 || delay_cs > 65535)
        return "ERR 400 delay must be 1-65535\n";
      int const gif_w = subcycle::kFbWidth;
      int const gif_h = subcycle::kFbHeight * 2;
      std::vector<uint8_t> rgb;
      std::vector<uint8_t> rgba(static_cast<size_t>(gif_w) * gif_h * 4);
      kcpc::Stamp stamp;
      if (const char* why =
              frame_copy_refusal(kcpc_host_frame_copy(rgb, stamp))) {
        return std::string("ERR 503 ") + why + "\n";
      }
      GifRecorder gif;
      if (!gif.begin(gif_w, gif_h, delay_cs)) {
        return "ERR 500 gif-begin-failed\n";
      }
      int recorded = 0;
      for (int i = 0; i < frame_count; i++) {
        if (!step_one_frame()) break;
        // A frame that could not be copied is not a short recording: the
        // GIF is dropped and the reply says how far it got.
        if (const char* why =
                frame_copy_refusal(kcpc_host_frame_copy(rgb, stamp))) {
          gif.abort();
          char buf[96];
          snprintf(buf, sizeof(buf), "ERR 503 %s frames=%d of %d\n", why,
                   recorded, frame_count);
          return {buf};
        }
        host_blit_rgb24_to_rgba32_nearest(
            rgb.data(), subcycle::kFbWidth, subcycle::kFbWidth * 3, 0,
            subcycle::kFbHeight, rgba.data(), gif_w, gif_h, gif_w * 4);
        if (!gif.add_frame(rgba.data(), gif_w * 4)) {
          gif.abort();
          return "ERR 500 gif-frame-failed frames=" + std::to_string(recorded) +
                 " of " + std::to_string(frame_count) + "\n";
        }
        ++recorded;
      }
      if (gif.end(pattern)) {
        char buf[64];
        snprintf(buf, sizeof(buf), "OK frames=%d\n", recorded);
        return {buf};
      }
      return "ERR 500 gif-write-failed\n";
    }

    // PNG series output
    int saved = 0;
    for (int i = 0; i < frame_count; i++) {
      if (!step_one_frame()) break;
      std::string fname = pattern;
      char number[16];
      snprintf(number, sizeof(number), "%04d", i);
      if (pattern.find('%') != std::string::npos) {
        // Safe replacement for common patterns
        size_t p;
        if ((p = fname.find("%04d")) != std::string::npos) {
          fname.replace(p, 4, number);
        } else if ((p = fname.find("%d")) != std::string::npos) {
          fname.replace(p, 2, std::to_string(i));
        } else {
          return "ERR 400 bad-format (only %d or %04d supported)\n";
        }
      } else {
        fname += std::string("_") + number + ".png";
      }
      // A frame that could not be copied or written ends the series, as
      // for the GIF: the files after it would fail the same way.
      kcpc::Status const status = dumpScreenTo(fname);
      if (status == kcpc::Status::kOk) {
        ++saved;
      } else if (status == kcpc::Status::kInternal) {
        return "ERR 500 write-failed saved=" + std::to_string(saved) + " of " +
               std::to_string(frame_count) + "\n";
      } else {
        char buf[96];
        snprintf(buf, sizeof(buf), "ERR 503 %s frames=%d of %d\n",
                 frame_copy_refusal(status), saved, frame_count);
        return {buf};
      }
    }
    char buf[64];
    snprintf(buf, sizeof(buf), "OK saved=%d\n", saved);
    return {buf};
  }
  return unknown_command(parts[0]);
}

// --- WAV audio recording ---
std::string cmd_record(const Words& parts, const std::string& /*line*/) {
  if (parts.size() < 2)
    return "ERR 400 usage: record (wav|ym|avi) (start|stop|status) [path]\n";
  if (parts[1] == "wav") {
    if (parts.size() < 3) return "ERR 400 missing-action (start|stop|status)\n";
    if (parts[2] == "start") {
      if (parts.size() < 4) return "ERR 400 missing-path\n";
      if (parts.size() > 4) return kSurplusWords;
      if (!is_safe_path(parts[3])) return "ERR 403 path-traversal-blocked\n";
      // Clamped like DevTools' Recording Controls: the index is a
      // config value.
      uint32_t const rate =
          SAMPLE_RATES[CPC.snd_playback_rate < SAMPLE_RATE_COUNT
                           ? CPC.snd_playback_rate
                           : 2];
      uint16_t const bits = CPC.snd_bits ? 16 : 8;
      uint16_t const channels = CPC.snd_stereo ? 2 : 1;
      auto err = g_wav_recorder.start(parts[3], rate, bits, channels);
      if (err.empty()) return "OK\n";
      return "ERR " + err + "\n";
    }
    if (parts[2] == "stop") {
      return record_stop_reply(g_wav_recorder.stop_and_report());
    }
    if (parts[2] == "status") {
      if (g_wav_recorder.is_recording()) {
        return "OK recording " + g_wav_recorder.current_path() + " " +
               std::to_string(g_wav_recorder.bytes_written()) +
               record_status_note(g_wav_recorder.truncated(),
                                  g_wav_recorder.error()) +
               "\n";
      }
      return "OK idle\n";
    }
    return "ERR 400 bad-wav-cmd (start|stop|status)\n";
  }
  if (parts[1] == "ym") {
    if (parts.size() < 3) return "ERR 400 missing-action (start|stop|status)\n";
    if (parts[2] == "start") {
      if (parts.size() < 4) return "ERR 400 missing-path\n";
      if (parts.size() > 4) return kSurplusWords;
      if (!is_safe_path(parts[3])) return "ERR 403 path-traversal-blocked\n";
      auto err = g_ym_recorder.start(parts[3]);
      if (err.empty()) return "OK\n";
      return "ERR " + err + "\n";
    }
    if (parts[2] == "stop") {
      return record_stop_reply(g_ym_recorder.stop_and_report());
    }
    if (parts[2] == "status") {
      if (g_ym_recorder.is_recording()) {
        return "OK recording " + g_ym_recorder.current_path() + " " +
               std::to_string(g_ym_recorder.frame_count()) + "\n";
      }
      return "OK idle\n";
    }
    return "ERR 400 bad-ym-cmd (start|stop|status)\n";
  }
  if (parts[1] == "avi") {
    if (parts.size() < 3) return "ERR 400 missing-action (start|stop|status)\n";
    if (parts[2] == "start") {
      if (parts.size() < 4) return "ERR 400 missing-path\n";
      if (parts.size() > 5) return kSurplusWords;
      int quality = 85;
      if (parts.size() == 5) {
        try {
          quality = parse_int(parts[4]);
        } catch (const std::exception&) {
          return kSurplusWords;  // most likely the rest of a path
        }
        if (quality < 1 || quality > 100)
          return "ERR 400 quality must be 1-100\n";
      }
      if (!is_safe_path(parts[3])) return "ERR 403 path-traversal-blocked\n";
      // Clamped like DevTools' Recording Controls: the index is a
      // config value.
      uint32_t const rate =
          SAMPLE_RATES[CPC.snd_playback_rate < SAMPLE_RATE_COUNT
                           ? CPC.snd_playback_rate
                           : 2];
      uint16_t const bits = CPC.snd_bits ? 16 : 8;
      uint16_t const channels = CPC.snd_stereo ? 2 : 1;
      auto err = g_avi_recorder.start(parts[3], quality, rate, channels, bits);
      if (err.empty()) return "OK\n";
      return "ERR " + err + "\n";
    }
    if (parts[2] == "stop") {
      return record_stop_reply(g_avi_recorder.stop_and_report());
    }
    if (parts[2] == "status") {
      if (g_avi_recorder.is_recording()) {
        return "OK recording " + g_avi_recorder.current_path() +
               " frames=" + std::to_string(g_avi_recorder.frame_count()) +
               " bytes=" + std::to_string(g_avi_recorder.bytes_written()) +
               record_status_note(g_avi_recorder.truncated(),
                                  g_avi_recorder.error()) +
               "\n";
      }
      return "OK idle\n";
    }
    return "ERR 400 bad-avi-cmd (start|stop|status)\n";
  }
  return "ERR 400 bad-record-cmd (wav|ym|avi)\n";
}

}  // namespace

void register_media_commands() {
  register_command(
      "tape", "MEDIA",
      "tape play|stop|rewind|eject|status | tape seek <block> | "
      "tape volume [0-100] | tape linein on [left|right|mix] | tape linein off",
      "Cassette deck control",
      "play/stop drive the PLAY button (the firmware owns the motor relay). "
      "status reports deck state (sub-cycle engine adds block/pos/level). "
      "linein routes the microphone through the host Schmitt stage into the "
      "deck. A cassette plays in real time: ERR 409 speed-not-real-time "
      "while the machine is held to a system.speed other than 4, and a change "
      "to one stops it. 'tape lineout on [left|right] [rdata|wdata]' renders "
      "the deck "
      "(or the CPC's SAVE) + the 19 kHz motor-REMOTE carrier to the jack — "
      "opt-in, soft-ramped, auto-disarmed on device change (sub-cycle only).",
      cmd_tape);

  register_command(
      "cart", "MEDIA", "cart status", "Report the Plus cartridge in the port",
      "status: OK present=<0|1> block=<n> banks=<n> file=\"<path>\". block is "
      "the PicoGX .xpr block the cartridge banks index (0-2; always 0 for a "
      ".cpr or with no cartridge), banks the 16K pages the loaded image was "
      "allocated with (32 for a .cpr or a one-block .xpr, 96 for a larger one, "
      "0 when none; with no machine built, block/banks read 0). "
      "block/banks are read off the memory device under the same pause lease "
      "as present/file, which are what the host last put in the port. In the "
      "quoted file= field \\\" and \\\\ are backslash-escaped; bytes below "
      "0x20, and 0x7F itself, are \\xNN.",
      cmd_cart);

  register_command(
      "screenshot", "MEDIA", "screenshot [<path> | window <path>]",
      "Save the CPC's frame, or the window, as a PNG",
      "Saves the CPC's own picture (768x544) to <path>, or to the screenshot "
      "directory under a timestamped name. 'window' saves the picture the "
      "video style keeps, before the window scales it and without the menus.",
      cmd_screenshot, [](const Words& parts) {
        return parts.size() >= 2 && parts[1] == "window";
      });

  register_command(
      "snapshot", "MEDIA", "snapshot save <path> | snapshot load <path>",
      "Manage machine snapshots",
      "Saves or loads the entire state of the emulated CPC into a .SNA file.",
      cmd_snapshot);

  register_command(
      "record", "MEDIA",
      "record wav|ym start <path> | record avi start <path> [quality] | "
      "record wav|ym|avi stop|status",
      "Record audio or video",
      "Records the machine's output on any core (GUI, -H, UI-free).\n"
      "  wav:  the board's audio, every frame, to a WAV file.\n"
      "  ym:   the PSG registers once a frame, to a YM5 file (written at "
      "stop).\n"
      "  avi:  the machine's frame (768x544, rows doubled) as MJPEG at 50 fps "
      "with the audio; quality 1-100, default 85. Needs libjpeg.\n"
      "Replies: start -> OK | ERR <why>. stop -> OK <path> <bytes|frames>, "
      "with ' truncated=size-limit' added when the file ended at its 4 GB "
      "limit; ERR 500 write-failed: <why> (<path>) when it could not be "
      "written in full (the recording is stopped and the file left on disk "
      "either way); ERR not-recording. status -> OK idle | OK recording <path> "
      "<bytes|frames> (avi: frames=N bytes=N), with ' truncated=size-limit' "
      "or ' write-failed' once the file has stopped growing.",
      cmd_record);

  register_command(
      "frames", "MEDIA", "frames dump <pattern> <count>",
      "Dump series of frames",
      "Dumps a sequence of frames to an animated GIF (if pattern ends in .gif) "
      "or a series of PNG files. Pattern can include %d or %04d for frame "
      "numbering.",
      cmd_frames, [](const Words& parts) {
        return parts.size() >= 2 && parts[1] == "dump";
      });
}
}  // namespace ipc_commands
