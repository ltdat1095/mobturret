// arena/match (edge scoreboard): MatchState codec vs contracts/arena
// fixtures + tolerance, ArenaLink storage, and the health bars SimCamera
// floats above the other tanks.
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <fstream>
#include <memory>

#include "mobturret/sim/arena_link.hpp"
#include "mobturret/sim/arena_types.hpp"
#include "mobturret/sim/sim_camera.hpp"

using namespace mobturret;
using namespace mobturret::sim;
using nlohmann::json;

namespace {

std::string fixture(const std::string& name) {
  std::ifstream f(std::string(MOBTURRET_CONTRACTS_DIR) + "/arena/examples/valid/" + name);
  return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

const std::string kMe = "3f2b8c1e-9a4d-4c6b-8e2f-1a2b3c4d5e6f";
const std::string kOther = "9a1b2c3d-4e5f-4a6b-8c7d-0e1f2a3b4c5d";
const Rgb kOrange{232, 116, 44};
const Rgb kMagenta{200, 70, 200};

TankState tank(const std::string& id, double x, double z, int32_t heading, Rgb c) {
  TankState t;
  t.robot_id = id;
  t.x_m = x;
  t.z_m = z;
  t.heading_cdeg = heading;
  t.colour = c;
  return t;
}

MatchPlayer player(const std::string& id, int hp, int hp_max, bool alive = true) {
  MatchPlayer p;
  p.robot_id = id;
  p.name = "p2";
  p.hp = hp;
  p.hp_max = hp_max;
  p.alive = alive;
  return p;
}

}  // namespace

// ---- codec -----------------------------------------------------------------

TEST(MatchState, FixturesDecodeAndReencode) {
  const std::string live = fixture("match-state.json");
  if (live.empty()) GTEST_SKIP() << "contracts not available";
  auto m = decode_match_state(live);
  ASSERT_TRUE(m);
  EXPECT_EQ(*m->room_id, "0b0e7a52-3f0c-4c8e-9d2a-7f1f6c1d2e3f");
  EXPECT_EQ(*m->phase, "LIVE");
  EXPECT_EQ(*m->ends_at_ms, 1795737780500);
  ASSERT_EQ(m->players.size(), 2u);
  const MatchPlayer* p1 = m->find(kMe);
  ASSERT_TRUE(p1);
  EXPECT_EQ(p1->name, "p1");
  EXPECT_EQ(p1->hp, 2);
  EXPECT_EQ(p1->hp_max, 3);
  EXPECT_TRUE(p1->alive);
  EXPECT_EQ(p1->score, 1);
  EXPECT_EQ(to_hex(*p1->colour), "#e53935");
  const MatchPlayer* p2 = m->find(kOther);
  ASSERT_TRUE(p2);
  EXPECT_FALSE(p2->alive);
  EXPECT_EQ(p2->hp, 0);
  EXPECT_EQ(m->find("nobody"), nullptr);
  EXPECT_EQ(json::parse(encode(*m)), json::parse(live));

  const std::string idle = fixture("match-state.idle.json");
  auto i = decode_match_state(idle);
  ASSERT_TRUE(i);
  EXPECT_FALSE(i->room_id);
  EXPECT_FALSE(i->phase);
  EXPECT_TRUE(i->players.empty());
  EXPECT_EQ(json::parse(encode(*i)), json::parse(idle));
}

TEST(MatchState, DecodeIsTolerant) {
  EXPECT_FALSE(decode_match_state("not json"));
  EXPECT_FALSE(decode_match_state("[1,2]"));
  EXPECT_FALSE(decode_match_state(R"({"v":1,"ts_ms":1})"));               // no players
  EXPECT_FALSE(decode_match_state(R"({"v":1,"ts_ms":1,"players":{}})"));  // not a list
  auto m = decode_match_state(R"({"v":2,"ts_ms":5,"room_id":null,"phase":"LIVE","extra":true,
    "players":[{"robot_id":"a","hp":7,"hp_max":3,"alive":true,"score":2,"future":1},
               {"hp":1,"hp_max":3},
               {"robot_id":"b","hp":-2,"hp_max":0,"alive":false,"score":0,"colour":"red"},
               {"robot_id":"c","hp":"x","hp_max":3,"alive":true,"score":0}]})");
  ASSERT_TRUE(m);
  EXPECT_EQ(m->ts_ms, 5);
  EXPECT_EQ(*m->phase, "LIVE");
  ASSERT_EQ(m->players.size(), 2u);  // no robot_id / bad hp type: skipped
  EXPECT_EQ(m->players[0].hp, 3);    // clamped to hp_max
  EXPECT_EQ(m->players[1].hp_max, 1);
  EXPECT_EQ(m->players[1].hp, 0);
  EXPECT_FALSE(m->players[1].colour);
}

TEST(MatchState, ArenaLinkKeepsLatest) {
  ArenaLink link(
      kMe, [](const std::string&, const std::string&, int, bool) { return true; }, [] { return int64_t{1000}; });
  EXPECT_EQ(link.match(), nullptr);
  MatchState m;
  m.ts_ms = 1;
  m.phase = "LIVE";
  m.players = {player(kOther, 2, 3)};
  EXPECT_TRUE(link.on_match(encode(m)));
  ASSERT_NE(link.match(), nullptr);
  EXPECT_EQ(link.match()->find(kOther)->hp, 2);
  EXPECT_FALSE(link.on_match("{garbage"));
  EXPECT_EQ(link.match()->find(kOther)->hp, 2);  // bad payload ignored
  EXPECT_EQ(std::string(kArenaMatchTopic), "arena/match");
}

// ---- health bars -----------------------------------------------------------

namespace {

class HealthBarTest : public ::testing::Test {
 protected:
  std::shared_ptr<WorldSnapshot> snap = std::make_shared<WorldSnapshot>();
  std::shared_ptr<MatchState> match = std::make_shared<MatchState>();
  TurretReading pose;
  OverlayInfo hud;
  SimCamera cam{[this] { return ArenaView{snap, kMe, match}; }, [this] { return pose; }, [this] { return hud; }};
  VideoFrame frame;

  void SetUp() override {
    // Facing north from (0, -4); the other tank 2 m ahead, broadside.
    snap->robots = {tank(kMe, 0, -4, 0, kMagenta), tank(kOther, 0, -2, 9000, kOrange)};
    match->phase = "LIVE";
  }
  void render() { cam.render(frame, 1000); }
  Rgb px(int x, int y) const {
    const auto& p = cam.rgb();
    const size_t i = (static_cast<size_t>(y) * cam.width() + x) * 3;
    return {p[i], p[i + 1], p[i + 2]};
  }
  // Pixels in the band above the tank where the bar floats (projected anchor
  // 0.25 m above the turret top: y ~109 at 640x360, tank top at y ~166).
  int count_above(bool (*pred)(Rgb)) const {
    int n = 0;
    for (int y = 80; y < 140; ++y)
      for (int x = 240; x < 400; ++x) n += pred(px(x, y)) ? 1 : 0;
    return n;
  }
  static bool low_hp(Rgb c) { return c.r > 200 && c.b < 100 && c.g < 210; }   // amber / red
  static bool full_hp(Rgb c) { return c.g > 200 && c.r < 60 && c.b < 150; }  // green
  static bool out_red(Rgb c) { return c.r > 230 && c.g > 60 && c.g < 110 && c.b > 60 && c.b < 110; }
  static bool orangeish(Rgb c) { return c.r > c.g + 40 && c.r > c.b + 80; }
};

}  // namespace

TEST_F(HealthBarTest, LowHpBarAboveVisibleTank) {
  match->players = {player(kOther, 1, 3)};
  render();
  const int warm = count_above(low_hp);
  EXPECT_GT(warm, 150);  // one of three segments of a ~96x10 bar
  EXPECT_EQ(count_above(full_hp), 0);
  // The filled segment is on the left of the bar, the empty ones dark.
  int left = 0, right = 0;
  for (int y = 80; y < 140; ++y) {
    for (int x = 240; x < 320; ++x) left += low_hp(px(x, y));
    for (int x = 320; x < 400; ++x) right += low_hp(px(x, y));
  }
  EXPECT_GT(left, 150);
  EXPECT_EQ(right, 0);
  // Above the tank, not on it: no bar pixels on the tank's rows.
  int on_tank = 0;
  for (int y = 170; y < 220; ++y)
    for (int x = 240; x < 400; ++x) on_tank += low_hp(px(x, y)) && !orangeish(px(x, y));
  EXPECT_EQ(on_tank, 0);
}

TEST_F(HealthBarTest, FullHpGreen) {
  match->players = {player(kOther, 3, 3)};
  render();
  EXPECT_GT(count_above(full_hp), 500);
  EXPECT_EQ(count_above(low_hp), 0);
}

TEST_F(HealthBarTest, NoBarWithoutPlayerEntry) {
  match->players = {player("someone-else", 1, 3)};
  render();
  EXPECT_EQ(count_above(low_hp), 0);
  const auto with_other = cam.rgb();
  match.reset();
  render();
  EXPECT_EQ(cam.rgb(), with_other);  // nothing drawn for an unknown robot
}

TEST_F(HealthBarTest, NoBarWhenHiddenOrBehind) {
  match->players = {player(kOther, 1, 3)};
  // Behind the centre block (0.8 m tall) from (0, -4): fully hidden.
  snap->robots[1] = tank(kOther, 0, 2, 9000, kOrange);
  render();
  const auto hidden = cam.rgb();
  match->players.clear();
  render();
  EXPECT_EQ(cam.rgb(), hidden);
  // Behind the camera.
  match->players = {player(kOther, 1, 3)};
  snap->robots[1] = tank(kOther, 0, -4.8, 9000, kOrange);
  render();
  const auto behind = cam.rgb();
  match->players.clear();
  render();
  EXPECT_EQ(cam.rgb(), behind);
}

TEST_F(HealthBarTest, DeadTankShowsOutAndIsDarkened) {
  match->players = {player(kOther, 0, 3, /*alive=*/false)};
  render();
  EXPECT_GT(count_above(out_red), 30);   // "OUT"
  EXPECT_EQ(count_above(full_hp), 0);
  const int cx = cam.width() / 2, cy = cam.height() / 2;
  EXPECT_FALSE(orangeish(px(cx + 3, cy + 3)));  // hull drawn dark
  match->players = {player(kOther, 3, 3)};
  render();
  EXPECT_TRUE(orangeish(px(cx + 3, cy + 3)));
}

TEST_F(HealthBarTest, OwnScoreOnHud) {
  render();
  const auto before = cam.rgb();
  match->players = {player(kMe, 3, 3)};
  match->players[0].score = 4;
  render();
  int diff = 0;
  for (size_t i = 0; i < before.size(); ++i) diff += before[i] != cam.rgb()[i];
  EXPECT_GT(diff, 50);  // "* 4" on HUD line 3 (own tank gets no bar)
}
