// Turret-mounted camera for the sim: ray-casts the World from the
// current turret pose (camera view = turret yaw/pitch) and draws the HUD
// (crosshair, pose, mode, armed, ammo, lease, muzzle flash) into an I420
// frame. CPU only, standard library only.
#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "mobturret/sim/world.hpp"
#include "mobturret/turret_backend.hpp"
#include "mobturret/video.hpp"

namespace mobturret::sim {

struct SimCameraConfig {
  int width = 640;   // even
  int height = 360;  // even
  double hfov_deg = 70.0;
};

class SimCamera : public mobturret::VideoSource {
 public:
  // `world` must outlive the camera; the integrator keeps using it for
  // hit_test / mark_hit. `pose` is typically [&] { return turret.read(); }.
  // `hud` may be empty (default OverlayInfo).
  SimCamera(World& world, std::function<TurretReading()> pose,
            std::function<OverlayInfo()> hud, SimCameraConfig cfg = {});

  void render(VideoFrame& out, int64_t now_ms) override;
  int width() const override { return cfg_.width; }
  int height() const override { return cfg_.height; }

 private:
  void render_scene(double yaw_cdeg, double pitch_cdeg, int64_t now_ms);
  void draw_hud(const TurretReading& pose, const OverlayInfo& info);
  void draw_muzzle_flash();
  void to_i420(VideoFrame& out) const;

  World& world_;
  std::function<TurretReading()> pose_;
  std::function<OverlayInfo()> hud_;
  SimCameraConfig cfg_;
  std::vector<uint8_t> rgb_;        // width * height * 3, scratch
  std::vector<TargetPose> poses_;   // per-frame snapshot
};

}  // namespace mobturret::sim
