// A small 3D yard the sim camera looks at: a 20 m x 20 m walled floor
// under an open sky, a few crates / pillars, and human-like targets
// walking fixed back-and-forth paths. Everything is a pure function of
// the monotonic clock (deterministic), so tests and the renderer agree.
//
// Frame: x = right (east), y = up, z = forward (north). The turret
// camera stands near the south wall looking north at yaw 0, pitch 0;
// +yaw turns right (towards +x), +pitch looks up — same as SimTurret.
#pragma once

#include <cmath>
#include <cstdint>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace mobturret::sim {

struct Vec3 {
  double x = 0, y = 0, z = 0;
};
inline Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator*(Vec3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
inline double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 normalize(Vec3 a) {
  const double l = std::sqrt(dot(a, a));
  return l > 0 ? a * (1.0 / l) : a;
}

struct Rgb {
  uint8_t r = 0, g = 0, b = 0;
};

struct Box {
  Vec3 min, max;
  Rgb color;
};

// One target at an instant (what the renderer and the ray tests need).
struct TargetPose {
  Vec3 base;            // feet, y = 0
  Rgb color;            // shirt colour
  bool flashing = false; // inside the hit-feedback window
};

// What a ray hit first.
enum class HitKind { kSky, kFloor, kWall, kBox, kBody, kHead };

struct RayHit {
  HitKind kind = HitKind::kSky;
  int index = -1;   // wall 0..3 (N, E, S, W), box index, or target index
  double t = 0;     // distance along the (unit) ray, metres
  Vec3 point;
  Vec3 normal;
};

class World {
 public:
  static constexpr double kHalfSize = 10.0;     // room x in [-10, 10], z in [0, 20]
  static constexpr double kRoomDepth = 20.0;
  static constexpr double kWallHeight = 3.0;
  static constexpr int64_t kHitFeedbackMs = 1000;
  // Human-ish target: capsule body + sphere head.
  static constexpr double kBodyRadius = 0.22, kBodyBottom = 0.22, kBodyTop = 1.28;
  static constexpr double kHeadRadius = 0.15, kHeadY = 1.58;

  World();

  // Finalises expired hit-feedback windows. Poses are already a pure
  // function of now_ms, so calling this is optional (render() does it).
  void update(int64_t now_ms);

  // Ray from the camera centre along (yaw, pitch): the target index if
  // a target is hit before any wall / box / floor, else nullopt (sky,
  // wall, box, floor).
  std::optional<int> hit_test(double yaw_cdeg, double pitch_cdeg, int64_t now_ms) const;

  // Hit feedback: the target freezes and flashes for kHitFeedbackMs
  // (a new hit while flashing extends the window). Bad index: ignored.
  void mark_hit(int target, int64_t now_ms);

  int target_count() const { return static_cast<int>(targets_.size()); }
  Vec3 target_position(int target, int64_t now_ms) const;  // feet (y = 0)
  bool target_hit_active(int target, int64_t now_ms) const;
  void target_poses(int64_t now_ms, std::vector<TargetPose>& out) const;

  Vec3 camera_position() const { return camera_; }
  // Unit aim direction for a turret pose.
  static Vec3 aim_direction(double yaw_cdeg, double pitch_cdeg);
  // (yaw, pitch) in cdeg that points the camera centre at p.
  std::pair<double, double> aim_at(Vec3 p) const;

  const std::vector<Box>& boxes() const { return boxes_; }

  // Nearest hit along a unit ray. Static geometry is immutable, so this
  // is thread-safe; targets come from a target_poses() snapshot.
  RayHit trace(Vec3 o, Vec3 d, const TargetPose* targets, int n_targets) const;

 private:
  struct Target {
    Vec3 a, b;           // walks a -> b -> a ...
    double speed_mps;
    double phase_s;
    Rgb color;
    bool frozen = false;
    int64_t frozen_since = 0, frozen_until = 0;
    int64_t paused_ms = 0;  // total time spent frozen (completed windows)
  };
  static void finalize(Target& tg, int64_t now_ms);
  static double walk_ms(const Target& tg, int64_t now_ms);
  static Vec3 path_position(const Target& tg, double t_ms);
  bool flashing_locked(int i, int64_t now_ms) const;

  Vec3 camera_{0.0, 1.2, 1.0};
  std::vector<Box> boxes_;
  mutable std::mutex m_;
  std::vector<Target> targets_;
};

}  // namespace mobturret::sim
