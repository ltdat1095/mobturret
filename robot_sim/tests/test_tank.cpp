// Tank additions: track drive in RtcBridge (aim.throttle / aim.turn, same
// seq + dead-man + lease gates as yaw/pitch), match rules (rules.hp,
// rules.match_phase) in RuleEnforcer / Robot / status, and the ArenaLink
// encoders (sim/arena/{id}/input, /fire) and world snapshot handling.
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <fstream>
#include <sstream>

#include "mobturret/robot.hpp"
#include "mobturret/rtc_bridge.hpp"
#include "mobturret/rule_enforcer.hpp"
#include "mobturret/sim/arena_link.hpp"
#include "mobturret/sim/sim_turret.hpp"

using nlohmann::json;
using namespace mobturret;

namespace {

const std::string kRobot = "3f2b8c1e-9a4d-4c6b-8e2f-1a2b3c4d5e6f";
const std::string kOther = "9a1b2c3d-4e5f-4a6b-8c7d-0e1f2a3b4c5d";

class FakeSession : public RtcSession {
 public:
  std::vector<std::pair<std::string, json>> sent;
  void set_message_handler(MessageHandler) override {}
  void set_signal_out(SignalOut) override {}
  void start() override {}
  void on_signal(const std::string&) override {}
  void poll() override {}
  bool send(const std::string& ch, const std::string& p) override {
    sent.emplace_back(ch, json::parse(p));
    return true;
  }
  bool connected() const override { return true; }
  void close() override {}
};

// Fake token: "<robot_id>|<seq>|<exp_ms>".
bool fake_verify(const std::string& jwt, LeaseVerifier::Lease& out, std::string&) {
  std::stringstream ss(jwt);
  std::string robot, seq, exp;
  std::getline(ss, robot, '|');
  std::getline(ss, seq, '|');
  std::getline(ss, exp, '|');
  out.robot_id = robot;
  out.controller = "user:7c9e6679-7425-40de-944b-e07fc1f90ae7";
  out.issuer = "cloud";
  out.seq = std::stoll(seq);
  out.exp_ms = std::stoll(exp);
  return true;
}

class TankBridgeTest : public ::testing::Test {
 protected:
  int64_t now = 1'795'737'600'000;
  int64_t version = 1;
  sim::SimTurret turret{sim::SimConfig{}, [this] { return now; }};
  std::vector<json> fire_events;
  Robot robot{RobotConfig{"robot_sim-test", 2.0, 5}, turret,
              [this](const std::string& t, const std::string& p, int, bool) {
                if (t == "evt/fire") fire_events.push_back(json::parse(p));
                return true;
              },
              [this] { return now; }};
  FakeSession* session = nullptr;
  std::unique_ptr<RtcBridge> bridge;
  std::vector<std::pair<bool, uint32_t>> fired;

  void SetUp() override {
    auto s = std::make_unique<FakeSession>();
    session = s.get();
    bridge = std::make_unique<RtcBridge>(robot, kRobot, std::move(s), fake_verify,
                                         [](const std::string&, const std::string&, int, bool) { return true; },
                                         [this] { return now; });
    bridge->set_on_fire([this](bool f, uint32_t seq) { fired.emplace_back(f, seq); });
    bridge->start();
    desired("MANUAL", true);
  }

  void desired(const std::string& mode, bool armed, json rules = json::object()) {
    json d{{"v", 1}, {"version", ++version}, {"issued_at_ms", 1}, {"mode", mode}, {"armed", armed}};
    if (!rules.empty()) d["rules"] = rules;
    robot.on_desired(d.dump());
  }
  void msg(const std::string& ch, const json& j) { bridge->on_message(ch, j.dump()); }
  void lease(int64_t seq, int64_t exp_ms) {
    msg("fire", {{"v", 1}, {"type", "lease"}, {"lease", kRobot + "|" + std::to_string(seq) + "|" + std::to_string(exp_ms)}});
  }
  int64_t aim_seq = 0;
  void aim(double throttle, double turn, double yaw = 0, double pitch = 0) {
    msg("control", {{"v", 1}, {"type", "aim"}, {"seq", ++aim_seq}, {"ts_ms", now}, {"yaw", yaw}, {"pitch", pitch},
                    {"throttle", throttle}, {"turn", turn}});
  }
  void step(int ms = 50) {
    now += ms;
    bridge->tick();
    robot.tick();
  }
  json last_status() const {
    json out;
    for (const auto& [c, j] : session->sent)
      if (c == "control" && j.value("type", "") == "status") out = j;
    return out;
  }
};

}  // namespace

TEST_F(TankBridgeTest, DriveParsedAndApplied) {
  lease(1, now + 60000);
  aim(0.8, -0.5);
  step();
  const Drive d = bridge->applied_drive();
  EXPECT_DOUBLE_EQ(d.throttle, 0.8);
  EXPECT_DOUBLE_EQ(d.turn, -0.5);
}

TEST_F(TankBridgeTest, TurretOnlyAimMeansNoDrive) {
  lease(1, now + 60000);
  aim(1, 1);
  step();
  ASSERT_DOUBLE_EQ(bridge->applied_drive().throttle, 1);
  // A turret-only client (no throttle / turn keys) → drive 0, turret moves.
  msg("control", {{"v", 1}, {"type", "aim"}, {"seq", ++aim_seq}, {"ts_ms", now}, {"yaw", 1.0}, {"pitch", 0.0}});
  const int16_t y0 = robot.snapshot().yaw_cdeg;
  for (int i = 0; i < 6; ++i) {
    msg("control", {{"v", 1}, {"type", "aim"}, {"seq", ++aim_seq}, {"ts_ms", now}, {"yaw", 1.0}, {"pitch", 0.0}});
    step();
  }
  EXPECT_EQ(bridge->applied_drive(), Drive{});
  EXPECT_GT(robot.snapshot().yaw_cdeg, y0 + 500);
}

TEST_F(TankBridgeTest, OutOfRangeOrStaleAimDropped) {
  lease(1, now + 60000);
  aim(0.5, 0);
  step();
  aim(1.5, 0);  // out of range: whole message dropped
  step();
  EXPECT_DOUBLE_EQ(bridge->applied_drive().throttle, 0.5);
  // Reordered (lower seq) aim is ignored.
  msg("control", {{"v", 1}, {"type", "aim"}, {"seq", 1}, {"ts_ms", now}, {"yaw", 0}, {"pitch", 0}, {"throttle", -1}});
  step();
  EXPECT_DOUBLE_EQ(bridge->applied_drive().throttle, 0.5);
}

TEST_F(TankBridgeTest, DeadmanStopsDrive) {
  lease(1, now + 60000);
  aim(1, 0.3);
  step();
  EXPECT_DOUBLE_EQ(bridge->applied_drive().throttle, 1);
  for (int i = 0; i < 5; ++i) step();  // 250 ms: still inside the 300 ms window
  EXPECT_DOUBLE_EQ(bridge->applied_drive().throttle, 1);
  step(100);  // 350 ms since the last aim
  EXPECT_EQ(bridge->applied_drive(), Drive{});
  aim(0.2, 0);  // fresh aim resumes
  step();
  EXPECT_DOUBLE_EQ(bridge->applied_drive().throttle, 0.2);
}

TEST_F(TankBridgeTest, NoLeaseNoDrive) {
  aim(1, 0);
  step();
  EXPECT_EQ(bridge->applied_drive(), Drive{});
  lease(1, now + 1000);
  aim(1, 0);
  step();
  EXPECT_DOUBLE_EQ(bridge->applied_drive().throttle, 1);
  // Lease expires while driving → stop (and SAFE).
  for (int i = 0; i < 25; ++i) {
    aim(1, 0);
    step();
  }
  EXPECT_EQ(bridge->applied_drive(), Drive{});
  EXPECT_EQ(robot.snapshot().mode, Mode::SAFE);
}

TEST_F(TankBridgeTest, ModeAndEstopGateDrive) {
  lease(1, now + 60000);
  desired("AUTO", true);
  aim(1, 0);
  step();
  EXPECT_EQ(bridge->applied_drive(), Drive{});
  desired("MANUAL", false);  // disarmed: the blaster only; driving is fine
  aim(1, 0);
  step();
  EXPECT_DOUBLE_EQ(bridge->applied_drive().throttle, 1);
  robot.estop();
  aim(1, 0);
  step();
  EXPECT_EQ(bridge->applied_drive(), Drive{});
}

TEST_F(TankBridgeTest, HpZeroBlocksDriveAndFireButNotTurret) {
  lease(1, now + 60000);
  desired("MANUAL", true, {{"hp", 0}, {"match_phase", "LIVE"}});
  aim(1, 0, 1, 0);
  step();
  EXPECT_EQ(bridge->applied_drive(), Drive{});
  const int16_t y0 = robot.snapshot().yaw_cdeg;
  for (int i = 0; i < 6; ++i) {
    aim(1, 0, 1, 0);
    step();
  }
  EXPECT_GT(robot.snapshot().yaw_cdeg, y0 + 500);  // turret still aims
  msg("fire", {{"v", 1}, {"type", "fire"}, {"seq", 1}, {"ts_ms", now}});
  step();
  ASSERT_FALSE(fire_events.empty());
  EXPECT_EQ(fire_events.back()["refuse_reason"], "MATCH_PHASE");
  ASSERT_EQ(fired.size(), 1u);
  EXPECT_FALSE(fired[0].first);
  // Back in play.
  desired("MANUAL", true, {{"hp", 3}, {"match_phase", "LIVE"}});
  aim(1, 0);
  step();
  EXPECT_DOUBLE_EQ(bridge->applied_drive().throttle, 1);
}

TEST_F(TankBridgeTest, MatchPhaseGatesDriveAndFire) {
  lease(1, now + 60000);
  for (const char* phase : {"LOBBY", "READY_CHECK", "COUNTDOWN", "PAUSED", "ENDED"}) {
    desired("MANUAL", true, {{"match_phase", phase}, {"hp", 3}});
    aim(1, 0);
    step();
    EXPECT_EQ(bridge->applied_drive(), Drive{}) << phase;
    EXPECT_EQ(robot.fire(100).refused, RefuseReason::MATCH_PHASE) << phase;
  }
  desired("MANUAL", true, {{"match_phase", "LIVE"}, {"hp", 3}});
  aim(-1, 1);
  step();
  EXPECT_EQ(bridge->applied_drive(), (Drive{-1, 1}));
  EXPECT_EQ(robot.fire(100).refused, std::nullopt);
  // Null phase = standalone: allowed.
  desired("MANUAL", true, {{"match_phase", nullptr}, {"hp", nullptr}});
  aim(0.5, 0);
  step();
  EXPECT_DOUBLE_EQ(bridge->applied_drive().throttle, 0.5);
}

TEST_F(TankBridgeTest, OnFireCarriesShotSeq) {
  lease(1, now + 60000);
  msg("fire", {{"v", 1}, {"type", "fire"}, {"seq", 7}, {"ts_ms", now}});
  step();
  ASSERT_EQ(fired.size(), 1u);
  EXPECT_TRUE(fired[0].first);
  ASSERT_FALSE(fire_events.empty());
  EXPECT_EQ(fired[0].second, fire_events.back()["shot_seq"].get<uint32_t>());
}

TEST_F(TankBridgeTest, StatusCarriesArenaFieldsWhenKnown) {
  lease(1, now + 60000);
  for (int i = 0; i < 3; ++i) step();
  json s = last_status();
  ASSERT_FALSE(s.is_null());
  EXPECT_FALSE(s.contains("hp"));
  EXPECT_FALSE(s.contains("match_phase"));
  EXPECT_FALSE(s.contains("pose"));

  desired("MANUAL", true, {{"hp", 2}, {"match_phase", "LIVE"}});
  bridge->set_pose_source([] { return std::optional<Pose>(Pose{-2.5, -3.0, 4500}); });
  for (int i = 0; i < 3; ++i) step();
  s = last_status();
  EXPECT_EQ(s["hp"], 2);
  EXPECT_EQ(s["match_phase"], "LIVE");
  EXPECT_EQ(s["pose"], (json{{"x_m", -2.5}, {"z_m", -3.0}, {"heading_cdeg", 4500}}));

  // Keys match the arena status fixture.
  const std::string path = std::string(MOBTURRET_CONTRACTS_DIR) + "/rtc/examples/valid/dc-control.status-arena.json";
  std::ifstream f(path);
  if (!f) GTEST_SKIP() << "contracts not available";
  const json fixture = json::parse(f);
  for (const auto& [k, _] : fixture.items()) EXPECT_TRUE(s.contains(k)) << k;
  for (const auto& [k, _] : s.items()) EXPECT_TRUE(fixture.contains(k)) << k;
}

TEST_F(TankBridgeTest, DriveFixtureUnderstood) {
  const std::string path = std::string(MOBTURRET_CONTRACTS_DIR) + "/rtc/examples/valid/dc-control.aim-drive.json";
  std::ifstream f(path);
  if (!f) GTEST_SKIP() << "contracts not available";
  json a = json::parse(f);
  lease(1, now + 60000);
  msg("control", a);
  step();
  EXPECT_DOUBLE_EQ(bridge->applied_drive().throttle, a["throttle"].get<double>());
  EXPECT_DOUBLE_EQ(bridge->applied_drive().turn, a["turn"].get<double>());
}

// --- RuleEnforcer ----------------------------------------------------------

TEST(TankRules, HpAndPhase) {
  RuleEnforcer r(12);
  Desired d;
  d.version = 1;
  d.mode = Mode::MANUAL;
  d.armed = true;
  r.apply(d);
  EXPECT_TRUE(r.in_play());
  EXPECT_TRUE(r.drive_allowed());
  EXPECT_EQ(r.hp(), std::nullopt);

  d.rules.hp = 0;
  r.apply(d);
  EXPECT_FALSE(r.in_play());
  EXPECT_FALSE(r.drive_allowed());
  EXPECT_TRUE(r.target_allowed());
  EXPECT_EQ(r.check_fire(0), RefuseReason::MATCH_PHASE);

  d.rules.hp = 1;
  d.rules.match_phase = "COUNTDOWN";
  r.apply(d);
  EXPECT_FALSE(r.drive_allowed());
  EXPECT_EQ(r.check_fire(0), RefuseReason::MATCH_PHASE);
  d.rules.match_phase = "LIVE";
  r.apply(d);
  EXPECT_TRUE(r.drive_allowed());
  EXPECT_EQ(r.check_fire(0), std::nullopt);
  // Refusal order: NOT_ARMED comes before the match rules.
  d.armed = false;
  d.rules.hp = 0;
  r.apply(d);
  EXPECT_EQ(r.check_fire(0), RefuseReason::NOT_ARMED);
  EXPECT_FALSE(r.drive_allowed());
}

TEST(TankRules, DesiredParsesHp) {
  DesiredState s;
  ASSERT_EQ(s.offer(R"({"v":1,"version":1,"issued_at_ms":1,"mode":"MANUAL","armed":true,"rules":{"hp":3}})"),
            DesiredState::Result::APPLIED);
  EXPECT_EQ(s.applied()->rules.hp, 3u);
  ASSERT_EQ(s.offer(R"({"v":1,"version":2,"issued_at_ms":1,"mode":"MANUAL","armed":true,"rules":{"hp":null}})"),
            DesiredState::Result::APPLIED);
  EXPECT_EQ(s.applied()->rules.hp, std::nullopt);
  EXPECT_EQ(s.offer(R"({"v":1,"version":3,"issued_at_ms":1,"mode":"MANUAL","armed":true,"rules":{"hp":-1}})"),
            DesiredState::Result::REJECTED);
}

TEST(TankRules, SnapshotCarriesHpAndPhase) {
  int64_t now = 1000;
  sim::SimTurret turret{sim::SimConfig{}, [&] { return now; }};
  Robot robot{RobotConfig{"t", 2.0, 5}, turret, [](const std::string&, const std::string&, int, bool) { return true; },
              [&] { return now; }};
  auto s = robot.snapshot();
  EXPECT_EQ(s.hp, std::nullopt);
  EXPECT_EQ(s.match_phase, std::nullopt);
  EXPECT_FALSE(s.drive_allowed);  // SAFE before any desired
  robot.on_desired(
      R"({"v":1,"version":1,"issued_at_ms":1,"mode":"MANUAL","armed":true,"rules":{"hp":2,"match_phase":"LIVE"}})");
  s = robot.snapshot();
  EXPECT_EQ(s.hp, 2u);
  EXPECT_EQ(s.match_phase, "LIVE");
  EXPECT_TRUE(s.drive_allowed);
  EXPECT_NE(robot.describe().find("hp=2 phase=LIVE"), std::string::npos);
}

// --- ArenaLink -------------------------------------------------------------

namespace {
struct Pub {
  std::string topic;
  json payload;
  int qos;
  bool retain;
};
}  // namespace

TEST(ArenaLink, PublishesInputAt30HzAndFire) {
  int64_t now = 1'795'737'600'000;
  std::vector<Pub> out;
  sim::ArenaLink link(
      kRobot,
      [&](const std::string& t, const std::string& p, int q, bool r) {
        out.push_back({t, json::parse(p), q, r});
        return true;
      },
      [&] { return now; });
  EXPECT_TRUE(link.tick(0.5, -2.0, 1200, -300));
  ASSERT_EQ(out.size(), 1u);
  EXPECT_EQ(out[0].topic, "sim/arena/" + kRobot + "/input");
  EXPECT_EQ(out[0].payload, (json{{"v", 1}, {"ts_ms", now}, {"throttle", 0.5}, {"turn", -1.0},
                                  {"yaw_cdeg", 1200}, {"pitch_cdeg", -300}}));
  EXPECT_EQ(out[0].qos, 0);
  EXPECT_FALSE(out[0].retain);
  // Rate: one per 33 ms.
  now += 10;
  EXPECT_FALSE(link.tick(0, 0, 0, 0));
  now += 23;
  EXPECT_TRUE(link.tick(0, 0, 0, 0));
  int sent = 0;
  for (int i = 0; i < 100; ++i) {  // 1 s in 10 ms steps
    now += 10;
    sent += link.tick(0, 0, 0, 0) ? 1 : 0;
  }
  EXPECT_GE(sent, 24);
  EXPECT_LE(sent, 31);
  // The decoder on the other side reads it back.
  auto in = sim::decode_sim_input(out[0].payload.dump());
  ASSERT_TRUE(in);
  EXPECT_DOUBLE_EQ(in->turn, -1.0);

  out.clear();
  EXPECT_TRUE(link.on_fired(42));
  ASSERT_EQ(out.size(), 1u);
  EXPECT_EQ(out[0].topic, "sim/arena/" + kRobot + "/fire");
  EXPECT_EQ(out[0].payload, (json{{"v", 1}, {"ts_ms", now}, {"shot_seq", 42}}));
  EXPECT_EQ(out[0].qos, 1);
}

TEST(ArenaLink, KeepsLatestWorldAndOwnPose) {
  int64_t now = 1'795'737'600'000;
  sim::ArenaLink link(kRobot, [](const std::string&, const std::string&, int, bool) { return true; },
                      [&] { return now; });
  bool fresh = true;
  EXPECT_EQ(link.latest(&fresh), nullptr);
  EXPECT_FALSE(fresh);
  EXPECT_EQ(link.own(), std::nullopt);
  EXPECT_FALSE(link.on_world("not json"));

  sim::WorldSnapshot w;
  w.ts_ms = now;
  sim::TankState me, other;
  me.robot_id = kRobot;
  me.x_m = -2.5;
  me.z_m = -3;
  me.heading_cdeg = 4500;
  other.robot_id = kOther;
  w.robots = {other, me};
  ASSERT_TRUE(link.on_world(sim::encode(w)));
  auto own = link.own();
  ASSERT_TRUE(own);
  EXPECT_DOUBLE_EQ(own->x_m, -2.5);
  EXPECT_EQ(own->heading_cdeg, 4500);
  EXPECT_EQ(link.latest()->robots.size(), 2u);

  now += 1500;  // arena_sim gone quiet: pose unknown, last snapshot kept for the renderer
  EXPECT_EQ(link.own(), std::nullopt);
  EXPECT_NE(link.latest(&fresh), nullptr);
  EXPECT_FALSE(fresh);

  // A snapshot without us: no pose.
  w.robots = {other};
  ASSERT_TRUE(link.on_world(sim::encode(w)));
  EXPECT_EQ(link.own(), std::nullopt);
}

TEST(ArenaLink, WorldFixtureDecodes) {
  const std::string path = std::string(MOBTURRET_CONTRACTS_DIR) + "/arena/examples/valid/sim-world.json";
  std::ifstream f(path);
  if (!f) GTEST_SKIP() << "contracts not available";
  std::stringstream ss;
  ss << f.rdbuf();
  int64_t now = 0;
  sim::ArenaLink link(kRobot, [](const std::string&, const std::string&, int, bool) { return true; },
                      [&] { return now; });
  EXPECT_TRUE(link.on_world(ss.str()));
  EXPECT_FALSE(link.latest()->robots.empty());
}
