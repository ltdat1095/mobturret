// Shared arena model: codecs round-trip and match contracts/arena fixtures.
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <fstream>

#include "mobturret/sim/arena_types.hpp"

using namespace mobturret::sim;
using nlohmann::json;

namespace {
std::string fixture(const std::string& name) {
  std::ifstream f(std::string(MOBTURRET_CONTRACTS_DIR) + "/arena/examples/valid/" + name);
  return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
}  // namespace

TEST(ArenaTypes, FixturesDecodeAndReencodeSameKeys) {
  const std::string w = fixture("sim-world.json");
  if (w.empty()) GTEST_SKIP() << "contracts not available";
  auto snap = decode_world(w);
  ASSERT_TRUE(snap);
  ASSERT_EQ(snap->robots.size(), 2u);
  EXPECT_EQ(snap->robots[1].heading_cdeg, -13500);
  EXPECT_EQ(to_hex(snap->robots[1].colour), "#2ca8e8");
  EXPECT_EQ(*snap->robots[1].hit_ms, 1795737600150);
  EXPECT_EQ(json::parse(encode(*snap)), json::parse(w));

  auto in = decode_sim_input(fixture("sim-input.json"));
  ASSERT_TRUE(in);
  EXPECT_DOUBLE_EQ(in->throttle, 0.8);
  EXPECT_EQ(json::parse(encode(*in)), json::parse(fixture("sim-input.json")));
  auto fire = decode_sim_fire(fixture("sim-fire.json"));
  ASSERT_TRUE(fire);
  EXPECT_EQ(json::parse(encode(*fire)), json::parse(fixture("sim-fire.json")));
  auto hit = decode_referee_hit(fixture("referee-hit.json"));
  ASSERT_TRUE(hit);
  EXPECT_EQ(json::parse(encode(*hit)), json::parse(fixture("referee-hit.json")));
}

TEST(ArenaTypes, TolerantDecode) {
  EXPECT_FALSE(decode_world("not json"));
  EXPECT_FALSE(decode_sim_input(R"({"v":1})"));
  auto in = decode_sim_input(R"({"v":1,"ts_ms":1,"throttle":5,"turn":-5,"yaw_cdeg":0,"pitch_cdeg":0,"x":1})");
  ASSERT_TRUE(in);
  EXPECT_EQ(in->throttle, 1);
  EXPECT_EQ(in->turn, -1);
}

TEST(ArenaTypes, AimDirectionAndWrap) {
  auto d = aim_direction_world(0, 0, 0);
  EXPECT_NEAR(d.z, 1, 1e-9);
  d = aim_direction_world(9000, 0, 0);  // heading east
  EXPECT_NEAR(d.x, 1, 1e-9);
  d = aim_direction_world(4500, 4500, 0);  // hull NE + turret 45 right = east
  EXPECT_NEAR(d.x, 1, 1e-9);
  EXPECT_EQ(wrap_cdeg(19000), -17000);
  EXPECT_EQ(wrap_cdeg(-27000), 9000);
}

TEST(ArenaTypes, DefaultLayoutSane) {
  const auto& a = default_arena();
  EXPECT_EQ(a.name, kLayoutName);
  EXPECT_EQ(a.spawns.size(), a.spawn_headings_cdeg.size());
  for (const auto& s : a.spawns) {
    EXPECT_LT(std::abs(s.x), a.half_size_m);
    EXPECT_LT(std::abs(s.z), a.half_size_m);
    for (const auto& b : a.boxes)  // spawns are clear of obstacles
      EXPECT_FALSE(s.x > b.min.x - 0.5 && s.x < b.max.x + 0.5 && s.z > b.min.z - 0.5 && s.z < b.max.z + 0.5);
  }
}
