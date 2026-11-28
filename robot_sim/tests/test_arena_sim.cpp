// ArenaSim: spawn, differential drive, collisions, darts, hits, timeouts,
// and payloads that match the contracts/arena fixtures.
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <cmath>
#include <fstream>
#include <map>
#include <set>

#include "mobturret/arena/arena_sim.hpp"

using namespace mobturret::arena;
using namespace mobturret::sim;
using nlohmann::json;

namespace {

const std::string A = "3f2b8c1e-9a4d-4c6b-8e2f-1a2b3c4d5e6f";
const std::string B = "9a1b2c3d-4e5f-4a6b-8c7d-0e1f2a3b4c5d";
const std::string C = "11111111-2222-4333-8444-555555555555";
const std::string D = "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee";
const std::string E = "00000000-0000-4000-8000-000000000000";

SimInput input(double throttle = 0, double turn = 0, int16_t yaw = 0, int16_t pitch = 0) {
  SimInput s;
  s.throttle = throttle;
  s.turn = turn;
  s.yaw_cdeg = yaw;
  s.pitch_cdeg = pitch;
  return s;
}

// Drives an ArenaSim like the app does: inputs from every robot at 100 Hz.
struct Harness {
  ArenaSim a;
  int64_t t = 1'795'737'600'000;
  std::map<std::string, SimInput> in;

  InputResult join(const std::string& id, SimInput s = {}) {
    in[id] = s;
    return a.on_input(id, s, t);
  }
  void set(const std::string& id, SimInput s) {
    in[id] = s;
    a.on_input(id, s, t);
  }
  void run(int64_t ms) {
    for (int64_t e = 0; e < ms; e += 10) {
      t += 10;
      for (auto& [id, s] : in) a.on_input(id, s, t);
      a.step(t);
    }
  }
  const TankState& tank(const std::string& id) {
    snap = a.snapshot(t);
    const TankState* s = snap.find(id);
    EXPECT_NE(s, nullptr) << id;
    return *s;
  }
  bool fire(const std::string& id, uint32_t seq) { return a.on_fire(id, SimFire{t, seq}, t); }
  WorldSnapshot snap;
};

std::string fixture(const std::string& name) {
  std::ifstream f(std::string(MOBTURRET_CONTRACTS_DIR) + "/arena/examples/valid/" + name);
  return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

std::set<std::string> keys(const json& j) {
  std::set<std::string> k;
  for (auto it = j.begin(); it != j.end(); ++it) k.insert(it.key());
  return k;
}

}  // namespace

TEST(ArenaSim, SpawnsInLayoutOrderWithColours) {
  Harness h;
  const auto& lay = default_arena();
  const std::string ids[] = {A, B, C, D};
  for (const auto& id : ids) EXPECT_EQ(h.join(id), InputResult::kJoined);
  EXPECT_EQ(h.join(A), InputResult::kUpdated);
  EXPECT_EQ(h.a.on_input(E, input(), h.t), InputResult::kArenaFull);
  EXPECT_EQ(h.a.robot_count(), 4u);
  for (size_t i = 0; i < 4; ++i) {
    const TankState& s = h.tank(ids[i]);
    EXPECT_DOUBLE_EQ(s.x_m, lay.spawns[i].x);
    EXPECT_DOUBLE_EQ(s.z_m, lay.spawns[i].z);
    EXPECT_EQ(s.heading_cdeg, static_cast<int32_t>(lay.spawn_headings_cdeg[i]));
    EXPECT_EQ(to_hex(s.colour), to_hex(tank_colours()[i]));
    EXPECT_FALSE(s.hit_ms);
  }
}

TEST(ArenaSim, DrivesStraightAlongHeading) {
  Harness h;
  h.join(A, input(1.0));
  h.join(B, input(1.0));
  h.a.place(A, 0, -4, 0);        // heading 0 -> +z
  h.a.place(B, -1.5, -4.2, 9000);  // heading 9000 -> +x
  h.run(1000);
  EXPECT_NEAR(h.tank(A).x_m, 0.0, 1e-9);
  EXPECT_NEAR(h.tank(A).z_m, -3.5, 0.01);
  EXPECT_NEAR(h.tank(B).x_m, -1.0, 0.01);
  EXPECT_NEAR(h.tank(B).z_m, -4.2, 1e-9);
  h.set(B, input());      // park B, out of the way
  h.set(A, input(-0.5));  // reverse at half speed
  h.run(1000);
  EXPECT_NEAR(h.tank(A).z_m, -3.75, 0.01);
}

TEST(ArenaSim, TurnRate) {
  Harness h;
  h.join(A, input(0, 1.0));
  h.a.place(A, 0, -4, 0);
  h.run(1000);
  EXPECT_NEAR(h.tank(A).heading_cdeg, 9000, 20);  // + = clockwise (right)
  h.set(A, input(0, -0.5));
  h.run(2000);
  EXPECT_NEAR(h.tank(A).heading_cdeg, 0, 20);
  h.set(A, input(0, 1.0));
  h.run(2500);  // 225 deg -> wraps to -135
  EXPECT_NEAR(h.tank(A).heading_cdeg, -13500, 30);
  EXPECT_NEAR(h.tank(A).x_m, 0.0, 1e-9);  // turning in place
}

TEST(ArenaSim, WallsKeepTanksInside) {
  Harness h;
  h.join(A, input(1.0));
  h.a.place(A, 0, -4.4, 18000);  // facing south, at the wall
  h.join(B, input(1.0));
  h.a.place(B, 4.5, 2.0, 4500);  // into the east wall at 45 deg: slides north
  h.run(2000);
  const double lim = default_arena().half_size_m - TankShape::kCollisionRadius;
  EXPECT_NEAR(h.tank(A).z_m, -lim, 1e-9);
  EXPECT_NEAR(h.tank(B).x_m, lim, 1e-9);
  EXPECT_GT(h.tank(B).z_m, 2.5);  // slid along the wall
}

TEST(ArenaSim, BoxesBlockTanks) {
  Harness h;
  h.join(A, input(1.0));
  h.a.place(A, 0, -2.0, 0);  // straight at the centre block (z >= -0.6)
  h.run(4000);
  EXPECT_LE(h.tank(A).z_m, -0.6 - TankShape::kCollisionRadius + 1e-6);
  EXPECT_NEAR(h.tank(A).x_m, 0.0, 1e-6);
  // Against a corner: pushed out radially, not through.
  h.a.place(A, -1.3, -1.3, 4500);
  h.run(3000);
  const auto& s = h.tank(A);
  const double cx = std::clamp(s.x_m, -0.6, 0.6), cz = std::clamp(s.z_m, -0.6, 0.6);
  EXPECT_GE(std::hypot(s.x_m - cx, s.z_m - cz), TankShape::kCollisionRadius - 1e-6);
}

TEST(ArenaSim, TanksDoNotOverlap) {
  Harness h;
  h.join(A, input(1.0));
  h.join(B, input(1.0));
  h.a.place(A, 0, -4.0, 0);
  h.a.place(B, 0.1, -3.0, 18000);  // head-on, slightly offset
  h.run(3000);
  const auto a = h.tank(A), b = h.tank(B);
  EXPECT_GE(std::hypot(a.x_m - b.x_m, a.z_m - b.z_m), 2 * TankShape::kCollisionRadius - 1e-6);
  const double lim = default_arena().half_size_m - TankShape::kCollisionRadius;
  for (const auto* s : {&a, &b}) {
    EXPECT_LE(std::fabs(s->x_m), lim + 1e-9);
    EXPECT_LE(std::fabs(s->z_m), lim + 1e-9);
  }
}

TEST(ArenaSim, DartHitsTankInFrontHull) {
  Harness h;
  h.join(A, input(0, 0, 0, -500));  // aim 5 deg down: hull at 1.5 m
  h.join(B);
  h.a.place(A, 0, -4.0, 0);
  h.a.place(B, 0, -2.5, 18000);
  ASSERT_TRUE(h.fire(A, 1));
  EXPECT_EQ(h.a.dart_count(), 1u);
  h.run(500);
  auto hits = h.a.take_hits();
  ASSERT_EQ(hits.size(), 1u);
  EXPECT_EQ(hits[0].shooter_robot_id, A);
  EXPECT_EQ(hits[0].target_robot_id, B);
  EXPECT_EQ(hits[0].shot_seq, 1u);
  EXPECT_EQ(hits[0].zone, "HULL");
  EXPECT_EQ(h.a.dart_count(), 0u);
  ASSERT_TRUE(h.tank(B).hit_ms);
  EXPECT_EQ(*h.tank(B).hit_ms, hits[0].ts_ms);
  EXPECT_FALSE(h.tank(A).hit_ms);
  EXPECT_TRUE(h.a.take_hits().empty());
}

TEST(ArenaSim, LevelShotAtCloseRangeHitsTurret) {
  Harness h;
  h.join(A);
  h.join(B, input(0, 0, 4500));  // target turret turned; box rotates with it
  h.a.place(A, 0, -4.0, 0);
  h.a.place(B, 0, -3.0, 0);
  h.fire(A, 7);
  h.run(300);
  auto hits = h.a.take_hits();
  ASSERT_EQ(hits.size(), 1u);
  EXPECT_EQ(hits[0].zone, "TURRET");
  EXPECT_EQ(hits[0].shot_seq, 7u);
}

TEST(ArenaSim, ShotOverTheTankMisses) {
  Harness h;
  h.join(A, input(0, 0, 0, 1500));
  h.join(B);
  h.a.place(A, 0, -4.0, 0);
  h.a.place(B, 0, -2.5, 0);
  h.fire(A, 1);
  h.run(3000);
  EXPECT_TRUE(h.a.take_hits().empty());
  EXPECT_EQ(h.a.dart_count(), 0u);
}

TEST(ArenaSim, BoxBlocksShot) {
  Harness h;
  h.join(A);
  h.join(B);
  h.a.place(A, 0, -2.5, 0);
  h.a.place(B, 0, 2.5, 18000);  // centre block (0.8 m high) in between
  h.fire(A, 1);
  h.run(1000);
  EXPECT_TRUE(h.a.take_hits().empty());
  EXPECT_EQ(h.a.dart_count(), 0u);
  // Same shot with a clear line (B moved beside the block) hits.
  h.a.place(B, 2.0, 2.5, 18000);
  h.set(A, input(0, 0, 2180, 900));  // atan2(2, 5) ~ 21.8 deg right, 9 deg up (5.4 m lob)
  h.fire(A, 2);
  h.run(1000);
  EXPECT_EQ(h.a.take_hits().size(), 1u);
}

TEST(ArenaSim, NoSelfHit) {
  Harness h;
  h.join(A, input(0, 0, 0, 9000));  // straight up: falls back onto itself
  h.a.place(A, 0, -4.0, 0);
  h.fire(A, 1);
  h.run(3000);
  EXPECT_TRUE(h.a.take_hits().empty());
  EXPECT_EQ(h.a.dart_count(), 0u);
  EXPECT_FALSE(h.tank(A).hit_ms);
}

TEST(ArenaSim, DartIsBallisticAndExpires) {
  Harness h;
  h.join(A, input(0, 0, 0, 9000));
  h.a.place(A, 0, -4.0, 0);
  h.fire(A, 1);
  h.run(500);
  auto w = h.a.snapshot(h.t);
  ASSERT_EQ(w.darts.size(), 1u);
  EXPECT_EQ(w.darts[0].id, 1u);
  const double y0 = TankShape::kPivotHeight + TankShape::kBarrelLength;
  const double t = 0.5;
  EXPECT_NEAR(w.darts[0].y_m, y0 + DartShape::kSpeedMps * t - 0.5 * DartShape::kGravity * t * t, 0.05);
  EXPECT_NEAR(w.darts[0].x_m, 0.0, 1e-6);
  h.run(1500);  // 2.0 s: still airborne (apex ~1.22 s)
  EXPECT_EQ(h.a.dart_count(), 1u);
  h.run(600);   // 2.6 s: landed / past kLifetimeMs
  EXPECT_EQ(h.a.dart_count(), 0u);
}

TEST(ArenaSim, FireFromUnknownRobotIgnored) {
  Harness h;
  EXPECT_FALSE(h.fire(A, 1));
  EXPECT_EQ(h.a.dart_count(), 0u);
}

TEST(ArenaSim, SilentRobotRemovedAndSpawnFreed) {
  Harness h;
  h.join(A);
  h.join(B);
  h.in.erase(B);  // B stops sending input
  h.run(2900);
  EXPECT_EQ(h.a.robot_count(), 2u);
  h.run(200);
  EXPECT_EQ(h.a.robot_count(), 1u);
  EXPECT_EQ(h.a.take_removed(), std::vector<std::string>{B});
  EXPECT_EQ(h.a.snapshot(h.t).find(B), nullptr);
  EXPECT_EQ(h.join(C), InputResult::kJoined);  // takes B's spawn and colour
  EXPECT_DOUBLE_EQ(h.tank(C).x_m, default_arena().spawns[1].x);
  EXPECT_EQ(to_hex(h.tank(C).colour), to_hex(tank_colours()[1]));
}

TEST(ArenaSim, Deterministic) {
  auto scenario = [] {
    Harness h;
    h.join(A, input(0.7, 0.3, 200, -300));
    h.join(B, input(1.0, -0.2));
    h.join(C, input(-0.4, 1.0, -1000, 500));
    h.run(700);
    h.fire(A, 1);
    h.fire(C, 1);
    h.run(1300);
    return encode(h.a.snapshot(h.t)) + encode_poses(h.t, h.a.poses());
  };
  EXPECT_EQ(scenario(), scenario());
}

TEST(ArenaSim, RobotIdValidation) {
  EXPECT_TRUE(is_robot_id(A));
  EXPECT_FALSE(is_robot_id("3F2B8C1E-9A4D-4C6B-8E2F-1A2B3C4D5E6F"));
  EXPECT_FALSE(is_robot_id("not-a-uuid"));
  EXPECT_FALSE(is_robot_id("3f2b8c1e-9a4d-4c6b-8e2f-1a2b3c4d5e6"));
  EXPECT_FALSE(is_robot_id("+"));
}

TEST(ArenaSim, PayloadsMatchContractKeys) {
  const std::string world_fx = fixture("sim-world.json");
  if (world_fx.empty()) GTEST_SKIP() << "contracts not available";
  Harness h;
  h.join(A, input(0, 0, 0, -500));
  h.join(B);
  h.a.place(A, 0, -4.0, 0);
  h.a.place(B, 0, -2.5, 0);
  h.fire(A, 3);
  h.run(500);
  auto hits = h.a.take_hits();
  ASSERT_EQ(hits.size(), 1u);
  h.set(A, input(0, 0, 0, 3000));
  h.fire(A, 4);  // airborne dart in the snapshot
  h.run(50);

  const json fx = json::parse(world_fx);
  const json got = json::parse(encode(h.a.snapshot(h.t)));
  EXPECT_EQ(keys(got), keys(fx));
  EXPECT_EQ(got["v"], 1);
  EXPECT_EQ(got["layout"], fx["layout"]);
  ASSERT_EQ(got["robots"].size(), 2u);
  for (const auto& r : got["robots"]) {
    const json& ref = r.contains("hit_ms") ? fx["robots"][1] : fx["robots"][0];
    EXPECT_EQ(keys(r), keys(ref)) << r.dump();
    EXPECT_TRUE(r["heading_cdeg"].is_number_integer());
  }
  ASSERT_EQ(got["darts"].size(), 1u);
  EXPECT_EQ(keys(got["darts"][0]), keys(fx["darts"][0]));

  const json hit_fx = json::parse(fixture("referee-hit.json"));
  EXPECT_EQ(keys(json::parse(encode(hits[0]))), keys(hit_fx));

  const json poses_fx = json::parse(fixture("referee-poses.json"));
  const json poses = json::parse(encode_poses(h.t, h.a.poses()));
  EXPECT_EQ(keys(poses), keys(poses_fx));
  ASSERT_EQ(poses["robots"].size(), 2u);
  EXPECT_EQ(keys(poses["robots"][0]), keys(poses_fx["robots"][0]));
}
