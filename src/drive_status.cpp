#include "drive_status.h"

#include <filesystem>
#include <sstream>
#include <string>

#include "flux_save.h"
#include "host_state.h"
#include "hw/fdc.h"
#include "hw_views.h"
#include "koncepcja.h"
#include "slotshandler.h"
#include "subcycle_bridge.h"

extern t_CPC CPC;
extern t_FDC FDC;
extern t_drive driveA;
extern t_drive driveB;

// Extract just the filename from the slot file path
namespace {
std::string image_basename(const std::string& path) {
  if (path.empty()) return "";
  return std::filesystem::path(path).filename().string();
}
}  // namespace

DriveMedium drive_medium_from(const FluxSaveCaps& caps, unsigned sector_tracks,
                              unsigned last_side, int flux_ntracks) {
  DriveMedium m;
  if (!caps.present) return m;  // empty drive: t_drive may hold stale geometry

  m.present = true;
  m.flux = caps.can_scp;  // .scp/.hfe export ⇔ the medium is flux-backed
  if (m.flux && sector_tracks == 0) {
    // Flux with no sector view: the cylinder count comes from the flux medium,
    // and the FDC captures side 0 only, so the disc is single-sided here.
    m.tracks = flux_ntracks > 0 ? static_cast<unsigned>(flux_ntracks) : 0;
    m.sides = 1;
  } else {
    m.tracks = sector_tracks;
    m.sides = last_side + 1;
  }
  return m;
}

DriveMedium drive_medium(int unit) {
  const t_drive& d = (unit & 1) != 0 ? driveB : driveA;
  int ntracks = 0;
  if (const Device* fdc = subcycle_bridge_fdc()) {
    if (!drive_takes_image(unit)) {
      DriveMedium external;
      external.present = fdc_media_present_unit(fdc, unit) != 0;
      return external;
    }
    fdc_media_track_dirty(fdc, ntracks, unit & 1);
  }
  return drive_medium_from(flux_save_caps(unit), d.tracks, d.sides, ntracks);
}

std::string emulator_status_summary() {
  std::ostringstream oss;
  oss << "paused=" << (cpc_announced_stopped() ? 1 : 0)
      << " model=" << CPC.model << " speed=" << CPC.speed;
  return oss.str();
}

void HostStatusView::capture_drives() {
  drives[0] = {drive_medium(0).present, driveA.current_track};
  drives[1] = {drive_medium(1).present, driveB.current_track};
}

DriveViews drive_views() {
  DriveViews views;
  for (int unit = 0; unit < 2; ++unit) {
    const t_drive& d = unit == 0 ? driveA : driveB;
    DriveView& v = views[unit];
    v.medium = drive_medium(unit);
    v.motor = FDC.motor;
    v.track = d.current_track;
    v.side = d.current_side;
    v.write_protected = d.write_protected;
    if (!drive_takes_image(unit)) {
      const auto* fdc = subcycle_bridge_fdc();
      v.write_protected = !fdc || !fdc_media_writable_unit(fdc, unit);
    }
    v.altered = d.altered;
  }
  return views;
}

std::string drive_status_summary(const DriveViews& views) {
  std::ostringstream oss;
  for (int unit = 0; unit < 2; ++unit) {
    const DriveView& v = views[unit];
    oss << (unit == 0 ? "driveA:" : "\ndriveB:") << " motor=" << v.motor
        << " track=" << v.track << " side=" << v.side
        << " image=" << image_basename(v.path) << " wp=" << v.write_protected;
  }
  return oss.str();
}

std::string drive_status_detailed(const DriveViews& views) {
  std::ostringstream oss;
  for (int unit = 0; unit < 2; ++unit) {
    const DriveView& v = views[unit];
    // Geometry comes from the medium: a flux-backed disc has no sector view,
    // so reading driveX.tracks here reports an empty drive for a mounted disc.
    oss << (unit == 0 ? "drive=A" : "\ndrive=B") << " motor=" << v.motor
        << " track=" << v.track << " side=" << v.side
        << " present=" << (v.medium.present ? 1 : 0)
        << " flux=" << (v.medium.flux ? 1 : 0) << " tracks=" << v.medium.tracks
        << " sides=" << v.medium.sides << " image=" << image_basename(v.path)
        << " write_protected=" << v.write_protected
        << " altered=" << (v.altered ? 1 : 0);
  }
  return oss.str();
}
