// Turret-mounted camera for the sim: ray-casts the scene from the
// current turret pose (camera view = turret yaw/pitch) and draws the HUD
// (crosshair, pose, mode, armed, ammo, lease, hp / match phase, muzzle
// flash) into an I420 frame. CPU only, standard library only.
//
// Two scenes:
// - standalone: the World yard with walking human targets, camera fixed;
// - arena: the default_arena() layout seen from this tank's hull pose (from
//   the arena_sim world snapshot), with the other tanks and darts in flight.
//   This tank itself is not drawn (the camera sits in its turret). With an
//   arena/match state: a floating health bar (or "OUT") above every other
//   tank that is visible in the frame.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "mobturret/sim/arena_types.hpp"
#include "mobturret/sim/world.hpp"
#include "mobturret/turret_backend.hpp"
#include "mobturret/video.hpp"

namespace mobturret::sim {

struct SimCameraConfig {
  int width = 640;   // even
  int height = 360;  // even
  double hfov_deg = 70.0;
};

// What the arena scene needs each frame.
struct ArenaView {
  std::shared_ptr<const WorldSnapshot> world;  // nullptr = no snapshot yet
  std::string own_id;                          // this robot (not drawn; camera pose)
  // arena/match scoreboard (nullptr = none): health bar / "OUT" over each
  // visible other tank that has a player entry, own score on the HUD.
  std::shared_ptr<const MatchState> match = nullptr;
};

class SimCamera : public mobturret::VideoSource {
 public:
  // `world` must outlive the camera; the integrator keeps using it for
  // hit_test / mark_hit. `pose` is typically [&] { return turret.read(); }.
  // `hud` may be empty (default OverlayInfo).
  SimCamera(World& world, std::function<TurretReading()> pose,
            std::function<OverlayInfo()> hud, SimCameraConfig cfg = {});
  // Arena scene. The hull pose comes from the own entry of the snapshot
  // (until there is one: spawn 0); turret yaw / pitch from `pose` (the
  // local, measured turret: fresher than the snapshot).
  SimCamera(std::function<ArenaView()> arena, std::function<TurretReading()> pose,
            std::function<OverlayInfo()> hud, SimCameraConfig cfg = {});

  void render(VideoFrame& out, int64_t now_ms) override;
  int width() const override { return cfg_.width; }
  int height() const override { return cfg_.height; }

  // The last rendered frame as packed RGB (width * height * 3, HUD
  // included): for tests and the dump tool.
  const std::vector<uint8_t>& rgb() const { return rgb_; }

 private:
  void render_scene(double yaw_cdeg, double pitch_cdeg, int64_t now_ms);
  // Returns false when the own tank is not in the snapshot.
  bool render_arena(const ArenaView& view, const TurretReading& pose);
  void draw_health_bar(double sx, double sy, double dist_m, const MatchPlayer& p);
  void draw_hud(const TurretReading& pose, const OverlayInfo& info, const char* banner);
  void draw_muzzle_flash();
  void to_i420(VideoFrame& out) const;

  World* world_ = nullptr;  // standalone scene
  std::function<ArenaView()> arena_;  // arena scene
  std::function<TurretReading()> pose_;
  std::function<OverlayInfo()> hud_;
  SimCameraConfig cfg_;
  std::vector<uint8_t> rgb_;        // width * height * 3, scratch
  std::vector<TargetPose> poses_;   // per-frame snapshot
  std::optional<int> own_score_;    // arena/match score of this robot (HUD)
};

}  // namespace mobturret::sim
