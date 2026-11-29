// ArenaSim — the authoritative simulated tank arena (ARENA.md, simulation
// only). Stands in for the physical arena + referee cameras: owns every
// tank's pose, integrates differential drive with collisions, flies the
// darts and detects hits. Pure and single-threaded: no MQTT, no clock —
// every call takes the caller's `now_ms`, so a run is deterministic given
// the same inputs at the same times.
//
// Frames / units: see mobturret/sim/arena_types.hpp (x = east, y = up,
// z = north; heading 0 = +z, + = clockwise seen from above).
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "mobturret/sim/arena_types.hpp"

namespace mobturret::arena {

struct ArenaConfig {
  int substep_hz = 120;              // fixed physics step
  int64_t input_timeout_ms = 3000;   // no input for this long -> robot removed
  bool inherit_hull_velocity = true; // dart velocity += hull velocity at launch
  size_t max_darts = 64;             // sim-world.schema.json darts.maxItems; oldest dropped
  int64_t max_catch_up_ms = 1000;    // a longer gap between steps is skipped, not simulated
};

// One entry of arena/referee/poses.
struct Pose {
  std::string robot_id;
  double x_m = 0, z_m = 0;
  int32_t heading_cdeg = 0;
};

enum class InputResult { kJoined, kUpdated, kArenaFull };

class ArenaSim {
 public:
  explicit ArenaSim(const sim::ArenaLayout& layout = sim::default_arena(), ArenaConfig cfg = {});

  // Applied actuator state of one robot. An unknown robot joins at the next
  // free spawn (layout order; colour = tank_colours()[spawn index]).
  InputResult on_input(const std::string& robot_id, const sim::SimInput& in, int64_t now_ms);

  // A shot that left the barrel: launches a dart from the muzzle along the
  // current aim. False (ignored) for a robot that is not in the arena.
  bool on_fire(const std::string& robot_id, const sim::SimFire& fire, int64_t now_ms);

  // Advance physics to now_ms in fixed substeps; removes timed-out robots.
  void step(int64_t now_ms);

  sim::WorldSnapshot snapshot(int64_t now_ms) const;
  std::vector<Pose> poses() const;
  // Hits since the last call, in the order they happened.
  std::vector<sim::RefereeHit> take_hits();
  // Robots removed (input timeout) since the last call.
  std::vector<std::string> take_removed();

  size_t robot_count() const { return tanks_.size(); }
  size_t dart_count() const { return darts_.size(); }
  const sim::ArenaLayout& layout() const { return layout_; }

  // Test / tooling hook: move a robot that is already in the arena.
  bool place(const std::string& robot_id, double x_m, double z_m, double heading_cdeg);

 private:
  struct Tank {
    std::string id;
    size_t spawn = 0;
    double x = 0, z = 0;
    double heading_cdeg = 0;  // unwrapped internally, wrapped on output
    sim::SimInput input;
    int64_t last_input_ms = 0;
    std::optional<int64_t> hit_ms;
    sim::Rgb colour;
  };
  struct Dart {
    uint32_t id = 0;
    std::string shooter;
    uint32_t shot_seq = 0;
    sim::Vec3 pos, vel;
    int64_t born_tick = 0;
  };

  void ensure_clock(int64_t now_ms);
  void substep(double dt_s);
  void move_tanks(double dt_s);
  void resolve_collisions();
  // Sweeps a dart over [from, to]. True if the dart is consumed (hit
  // anything); a tank hit is recorded.
  bool sweep(const Dart& d, const sim::Vec3& from, const sim::Vec3& to);
  void remove_timed_out(int64_t now_ms);

  sim::ArenaLayout layout_;
  ArenaConfig cfg_;
  std::map<std::string, Tank> tanks_;            // ordered: deterministic iteration
  std::vector<std::optional<std::string>> spawn_owner_;
  std::vector<Dart> darts_;
  std::vector<sim::RefereeHit> hits_;
  std::vector<std::string> removed_;
  uint32_t next_dart_id_ = 1;
  bool clock_started_ = false;
  // Physics time = base_ms_ + ticks_ / substep_hz s (integer: exact at Unix-ms magnitudes).
  int64_t base_ms_ = 0;
  int64_t ticks_ = 0;
  int64_t sim_ms() const;
};

// UUID pattern of contracts/mqtt/common.schema.json robot_id (lowercase).
bool is_robot_id(const std::string& s);

// arena/referee/poses payload (contracts/arena/referee-poses.schema.json).
std::string encode_poses(int64_t ts_ms, const std::vector<Pose>& poses);

}  // namespace mobturret::arena
