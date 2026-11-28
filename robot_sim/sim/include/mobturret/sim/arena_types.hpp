// Shared model of the simulated tank arena (contracts/arena/*.schema.json).
// Used by arena_sim (authoritative world: physics, darts, hits) and by every
// robot_sim (renders its turret camera from the world snapshot). The static
// layout and tank geometry are compiled into both sides; `kLayoutName`
// travels in every snapshot so a mismatch is visible.
//
// Arena frame: x = east, y = up, z = north, origin = arena centre, metres.
// heading_cdeg: 0 = +z (north), + = clockwise seen from above (turn right).
// Turret yaw is relative to the hull (+ = right), pitch + = up — same
// convention as SimTurret / the IPC.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "mobturret/sim/world.hpp"  // Vec3, Box, Rgb

namespace mobturret::sim {

inline constexpr const char* kLayoutName = "yard-10m-v1";

// Tank geometry (metres, hull frame: x = right, y = up, z = forward,
// origin = hull centre on the floor).
struct TankShape {
  static constexpr double kHullLength = 0.60;   // along z
  static constexpr double kHullWidth = 0.45;    // along x
  static constexpr double kHullHeight = 0.22;
  static constexpr double kTurretSize = 0.28;   // square turret box on top
  static constexpr double kTurretHeight = 0.14;
  static constexpr double kPivotHeight = 0.30;  // turret yaw/pitch pivot (and camera) height
  static constexpr double kBarrelLength = 0.30; // muzzle = pivot + aim * this
  static constexpr double kCollisionRadius = 0.38;  // hull footprint circle for collisions
  // Drive limits (also the robot's own caps for throttle / turn = ±1).
  static constexpr double kMaxSpeedMps = 0.5;
  static constexpr double kMaxTurnDegS = 90.0;
};

// Darts (foam): launched at the muzzle along the aim direction.
struct DartShape {
  static constexpr double kSpeedMps = 12.0;
  static constexpr double kGravity = 9.81;
  static constexpr double kRadius = 0.03;
  static constexpr int64_t kLifetimeMs = 2500;
};

struct ArenaLayout {
  std::string name;
  double half_size_m = 5.0;   // walls at x, z = ±half_size
  double wall_height_m = 1.0;
  std::vector<Box> boxes;     // static obstacles (min.y = 0)
  std::vector<Vec3> spawns;   // spawn points (y = 0), assigned in order
  std::vector<double> spawn_headings_cdeg;
};

// The one layout both sides use (kLayoutName).
const ArenaLayout& default_arena();

// Display colours handed out by arena_sim, in join order.
const std::vector<Rgb>& tank_colours();
std::string to_hex(Rgb c);
std::optional<Rgb> from_hex(const std::string& s);

// --- Messages (contracts/arena) -------------------------------------------

struct SimInput {           // sim/arena/{robot_id}/input
  int64_t ts_ms = 0;
  double throttle = 0;      // -1..1, applied (after the robot's rules)
  double turn = 0;          // -1..1, + = right
  int16_t yaw_cdeg = 0;     // turret, relative to hull
  int16_t pitch_cdeg = 0;
};

struct SimFire {            // sim/arena/{robot_id}/fire
  int64_t ts_ms = 0;
  uint32_t shot_seq = 0;
};

struct TankState {          // one entry of sim/arena/world
  std::string robot_id;
  double x_m = 0, z_m = 0;
  int32_t heading_cdeg = 0; // -18000..18000
  int16_t yaw_cdeg = 0, pitch_cdeg = 0;
  Rgb colour{200, 200, 200};
  std::optional<int64_t> hit_ms;
};

struct DartState {
  uint32_t id = 0;
  double x_m = 0, y_m = 0, z_m = 0;
};

struct WorldSnapshot {      // sim/arena/world
  int64_t ts_ms = 0;
  std::string layout = kLayoutName;
  std::vector<TankState> robots;
  std::vector<DartState> darts;
  const TankState* find(const std::string& robot_id) const;
};

struct RefereeHit {         // arena/referee/hit
  int64_t ts_ms = 0;
  std::string shooter_robot_id;
  std::string target_robot_id;
  uint32_t shot_seq = 0;
  std::string zone = "HULL"; // HULL | TURRET
};

struct MatchPlayer {        // one entry of arena/match `players`
  std::string robot_id;
  std::string name;         // "" when absent
  std::optional<Rgb> colour;
  int hp = 0;
  int hp_max = 1;
  bool alive = true;
  int score = 0;
};

struct MatchState {         // arena/match (edge game service, retained; display only)
  int64_t ts_ms = 0;
  std::optional<std::string> room_id;  // nullopt = no match
  std::optional<std::string> phase;    // LOBBY | COUNTDOWN | LIVE | ENDED
  std::optional<int64_t> ends_at_ms;
  std::vector<MatchPlayer> players;
  const MatchPlayer* find(const std::string& robot_id) const;
};

// JSON codecs. encode_* produce schema-valid payloads (v = 1); decode_*
// are tolerant (unknown fields ignored) and return nullopt on a payload
// that is not usable.
std::string encode(const SimInput& m);
std::string encode(const SimFire& m);
std::string encode(const WorldSnapshot& m);
std::string encode(const RefereeHit& m);
std::string encode(const MatchState& m);
std::optional<SimInput> decode_sim_input(const std::string& json);
std::optional<SimFire> decode_sim_fire(const std::string& json);
std::optional<WorldSnapshot> decode_world(const std::string& json);
std::optional<RefereeHit> decode_referee_hit(const std::string& json);
// Tolerant: unknown fields ignored, a malformed player entry is skipped,
// hp clamped to 0..hp_max (hp_max >= 1). nullopt only when the payload is
// not a JSON object with `players`.
std::optional<MatchState> decode_match_state(const std::string& json);

// Topics.
inline std::string sim_input_topic(const std::string& robot_id) { return "sim/arena/" + robot_id + "/input"; }
inline std::string sim_fire_topic(const std::string& robot_id) { return "sim/arena/" + robot_id + "/fire"; }
inline constexpr const char* kSimWorldTopic = "sim/arena/world";
inline constexpr const char* kRefereeHitTopic = "arena/referee/hit";
inline constexpr const char* kRefereePosesTopic = "arena/referee/poses";
inline constexpr const char* kArenaMatchTopic = "arena/match";  // QoS 1, retained

// Geometry helpers shared by physics and rendering.
// World-space direction of the turret aim (hull heading + turret yaw, pitch).
Vec3 aim_direction_world(int32_t heading_cdeg, int16_t yaw_cdeg, int16_t pitch_cdeg);
// Turret pivot (camera position) in world space.
Vec3 pivot_position(const TankState& t);
// Normalises a heading to -18000..18000.
int32_t wrap_cdeg(double cdeg);

}  // namespace mobturret::sim
