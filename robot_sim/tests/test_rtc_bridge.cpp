// RtcBridge against a fake RtcSession and a fake lease verifier
// (contracts/rtc: lease/lease_ack and fire/fire_result on `fire`,
// aim/status on `control`).
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <fstream>
#include <sstream>

#include "mobturret/robot.hpp"
#include "mobturret/rtc_bridge.hpp"
#include "mobturret/sim/sim_turret.hpp"

using nlohmann::json;
using namespace mobturret;

namespace {

const std::string kRobot = "3f2b8c1e-9a4d-4c6b-8e2f-1a2b3c4d5e6f";
const std::string kUser = "user:7c9e6679-7425-40de-944b-e07fc1f90ae7";

class FakeSession : public RtcSession {
 public:
  std::vector<std::pair<std::string, json>> sent;
  bool up = true;
  void set_message_handler(MessageHandler) override {}
  void set_signal_out(SignalOut) override {}
  void start() override {}
  void on_signal(const std::string&) override {}
  void poll() override {}
  bool send(const std::string& ch, const std::string& p) override {
    sent.emplace_back(ch, json::parse(p));
    return true;
  }
  bool connected() const override { return up; }
  void close() override {}
};

// Fake token: "<robot_id>|<seq>|<exp_ms>" or "bad".
bool fake_verify(const std::string& jwt, LeaseVerifier::Lease& out, std::string& err) {
  if (jwt == "bad") {
    err = "bad signature";
    return false;
  }
  std::stringstream ss(jwt);
  std::string robot, seq, exp;
  std::getline(ss, robot, '|');
  std::getline(ss, seq, '|');
  std::getline(ss, exp, '|');
  out.robot_id = robot;
  out.controller = kUser;
  out.issuer = "cloud";
  out.seq = std::stoll(seq);
  out.exp_ms = std::stoll(exp);
  return true;
}

class RtcBridgeTest : public ::testing::Test {
 protected:
  int64_t now = 1'795'737'600'000;  // unix ms, like the real clock
  std::vector<std::string> published;
  sim::SimTurret turret{sim::SimConfig{}, [this] { return now; }};
  Robot robot{RobotConfig{"robot_sim-test", 2.0, 5}, turret,
              [this](const std::string& t, const std::string&, int, bool) {
                published.push_back(t);
                return true;
              },
              [this] { return now; }};
  FakeSession* session = nullptr;
  std::unique_ptr<RtcBridge> bridge;

  void SetUp() override {
    auto s = std::make_unique<FakeSession>();
    session = s.get();
    bridge = std::make_unique<RtcBridge>(robot, kRobot, std::move(s), fake_verify,
                                         [](const std::string&, const std::string&, int, bool) { return true; },
                                         [this] { return now; });
    bridge->start();
    robot.on_desired(R"({"v":1,"version":2,"issued_at_ms":1,"mode":"MANUAL","armed":true})");
  }

  void msg(const std::string& ch, const json& j) { bridge->on_message(ch, j.dump()); }
  void lease(int64_t seq, int64_t exp_ms) {
    msg("fire", {{"v", 1}, {"type", "lease"}, {"lease", kRobot + "|" + std::to_string(seq) + "|" + std::to_string(exp_ms)}});
  }
  int64_t aim_seq = 0;
  void aim(double yaw, double pitch) {
    msg("control", {{"v", 1}, {"type", "aim"}, {"seq", ++aim_seq}, {"ts_ms", now}, {"yaw", yaw}, {"pitch", pitch}});
  }
  void run_ms(int ms, bool keep_aiming = false, double yaw = 0, double pitch = 0) {
    for (int t = 0; t < ms; t += 50) {
      now += 50;
      if (keep_aiming) aim(yaw, pitch);
      bridge->tick();
      robot.tick();
    }
  }
  std::vector<json> of(const std::string& ch, const std::string& type) const {
    std::vector<json> out;
    for (const auto& [c, j] : session->sent)
      if (c == ch && j.value("type", "") == type) out.push_back(j);
    return out;
  }
};

}  // namespace

TEST_F(RtcBridgeTest, LeaseAckOnFireChannel) {
  lease(10, now + 8000);
  bridge->tick();
  auto acks = of("fire", "lease_ack");
  ASSERT_EQ(acks.size(), 1u);
  EXPECT_EQ(acks[0], (json{{"v", 1}, {"type", "lease_ack"}, {"ok", true}, {"lease_exp_ms", now + 8000}}));
  EXPECT_TRUE(bridge->lease_valid());

  lease(9, now + 9000);  // stale seq
  msg("fire", {{"v", 1}, {"type", "lease"}, {"lease", "bad"}});
  msg("fire", {{"v", 1}, {"type", "lease"}, {"lease", "9a1b2c3d-4e5f-4a6b-8c7d-0e1f2a3b4c5d|11|" + std::to_string(now + 9000)}});
  bridge->tick();
  acks = of("fire", "lease_ack");
  ASSERT_EQ(acks.size(), 4u);
  EXPECT_EQ(acks[1]["reason"], "STALE_SEQ");
  EXPECT_EQ(acks[2]["reason"], "BAD_SIGNATURE");
  EXPECT_EQ(acks[3]["reason"], "WRONG_ROBOT");
  EXPECT_TRUE(bridge->lease_valid());  // rejections keep the valid lease
}

TEST_F(RtcBridgeTest, LeaseOnControlChannelIsIgnored) {
  msg("control", {{"v", 1}, {"type", "lease"}, {"lease", kRobot + "|1|" + std::to_string(now + 8000)}});
  bridge->tick();
  EXPECT_FALSE(bridge->lease_valid());
}

TEST_F(RtcBridgeTest, LeaseExpiryUsesWallClockAndForcesSafe) {
  lease(1, now + 1000);
  run_ms(900);
  EXPECT_TRUE(bridge->lease_valid());
  run_ms(200);
  EXPECT_FALSE(bridge->lease_valid());
  EXPECT_EQ(robot.snapshot().mode, Mode::SAFE);
  EXPECT_FALSE(robot.snapshot().armed);
}

TEST_F(RtcBridgeTest, AimRateMovesTurretAndDeadmanStopsIt) {
  lease(1, now + 60000);
  const int16_t y0 = robot.snapshot().yaw_cdeg;
  run_ms(1000, true, 1.0, 0);  // full right for 1 s: ~30 deg at 3000 cdeg/s
  const int16_t y1 = robot.snapshot().yaw_cdeg;
  EXPECT_GT(y1 - y0, 2000);
  EXPECT_LE(y1 - y0, 3100);

  // Half stick → about half the speed.
  run_ms(1000, true, -0.5, 0);
  const int16_t y2 = robot.snapshot().yaw_cdeg;
  EXPECT_LT(y2, y1);
  EXPECT_GT(y1 - y2, 1000);
  EXPECT_LT(y1 - y2, 2000);

  // Aim stream stops (dead-man): turret stops within the lead distance.
  aim(1.0, 0);
  run_ms(100);
  run_ms(1000);  // no aim for 1 s
  const int16_t y3 = robot.snapshot().yaw_cdeg;
  run_ms(1000);
  EXPECT_EQ(robot.snapshot().yaw_cdeg, y3);
}

TEST_F(RtcBridgeTest, ReorderedAimIsDropped) {
  lease(1, now + 60000);
  msg("control", {{"v", 1}, {"type", "aim"}, {"seq", 5}, {"ts_ms", now}, {"yaw", 1.0}, {"pitch", 0}});
  msg("control", {{"v", 1}, {"type", "aim"}, {"seq", 4}, {"ts_ms", now}, {"yaw", -1.0}, {"pitch", 0}});
  const int16_t y0 = robot.snapshot().yaw_cdeg;
  run_ms(200);
  EXPECT_GT(robot.snapshot().yaw_cdeg, y0);  // the seq 4 (left) packet lost
}

TEST_F(RtcBridgeTest, AimWithoutLeaseDoesNothing) {
  const int16_t y0 = robot.snapshot().yaw_cdeg;
  run_ms(500, true, 1.0, 1.0);
  EXPECT_EQ(robot.snapshot().yaw_cdeg, y0);
}

TEST_F(RtcBridgeTest, FireResultPerRequest) {
  msg("fire", {{"v", 1}, {"type", "fire"}, {"seq", 1}, {"ts_ms", now}});
  bridge->tick();
  lease(1, now + 60000);
  msg("fire", {{"v", 1}, {"type", "fire"}, {"seq", 2}, {"ts_ms", now}});
  msg("fire", {{"v", 1}, {"type", "fire"}, {"seq", 3}, {"ts_ms", now}});  // inside cooldown
  bridge->tick();
  auto r = of("fire", "fire_result");
  ASSERT_EQ(r.size(), 3u);
  EXPECT_EQ(r[0]["result"], "REFUSED");
  EXPECT_EQ(r[0]["refuse_reason"], "NO_LEASE");
  EXPECT_EQ(r[1]["seq"], 2);
  EXPECT_EQ(r[1]["result"], "FIRED");
  EXPECT_FALSE(r[1].contains("refuse_reason"));
  EXPECT_EQ(r[1]["ammo_left"], 4);
  EXPECT_EQ(r[2]["refuse_reason"], "COOLDOWN");
  // Every request is also an evt/fire on MQTT.
  EXPECT_EQ(std::count(published.begin(), published.end(), "evt/fire"), 3);
}

TEST_F(RtcBridgeTest, StatusAt10Hz) {
  lease(1, now + 60000);
  run_ms(1000);
  auto st = of("control", "status");
  EXPECT_GE(st.size(), 9u);
  EXPECT_LE(st.size(), 11u);
  const json& s = st.back();
  EXPECT_EQ(s["mode"], "MANUAL");
  EXPECT_EQ(s["armed"], true);
  EXPECT_EQ(s["controller"], kUser);
  EXPECT_EQ(s["lease_exp_ms"], now - 1000 + 60000);
  EXPECT_EQ(s["ammo_left"], 5);
  for (const char* k : {"v", "ts_ms", "yaw_cdeg", "pitch_cdeg", "cooldown_remaining_ms"}) EXPECT_TRUE(s.contains(k)) << k;
}

// Every app → robot fixture is understood; robot → app output has the
// fixture's keys.
TEST_F(RtcBridgeTest, ContractFixtures) {
  const std::string dir = std::string(MOBTURRET_CONTRACTS_DIR) + "/rtc/examples/valid/";
  std::ifstream f(dir + "dc-control.status.json");
  if (!f) GTEST_SKIP() << "contracts not available";
  json fixture = json::parse(f);
  lease(1, now + 60000);
  run_ms(200);
  json s = of("control", "status").back();
  for (const auto& [k, _] : fixture.items()) EXPECT_TRUE(s.contains(k)) << k;
  for (const auto& [k, _] : s.items()) EXPECT_TRUE(fixture.contains(k)) << k;

  std::ifstream fa(dir + "dc-control.aim.json");
  json a = json::parse(fa);
  a["seq"] = 1000;
  msg("control", a);
  const int16_t y0 = robot.snapshot().yaw_cdeg;
  run_ms(200);
  EXPECT_GT(robot.snapshot().yaw_cdeg, y0);  // yaw 0.35 → moving right
}
