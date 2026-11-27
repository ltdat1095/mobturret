// Robot = DesiredState + RuleEnforcer + TelemetryPub + backend, observed
// through what it publishes.
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "mobturret/robot.hpp"
#include "mobturret/sim/sim_turret.hpp"

using nlohmann::json;
using mobturret::Robot;
using mobturret::RobotConfig;
using mobturret::sim::SimConfig;
using mobturret::sim::SimTurret;

namespace {

struct Msg {
  std::string topic;
  json payload;
  int qos;
  bool retain;
};

std::string desired(int version, const char* mode, bool armed, const std::string& extra = "") {
  return R"({"v":1,"version":)" + std::to_string(version) + R"(,"issued_at_ms":1,"mode":")" + mode +
         R"(","armed":)" + (armed ? "true" : "false") + extra + "}";
}

class RobotTest : public ::testing::Test {
 protected:
  int64_t now = 0;
  bool online = true;
  std::vector<Msg> sent;
  SimTurret turret{SimConfig{}, [this] { return now; }};
  Robot robot{RobotConfig{"robot_sim-test", 2.0, 12}, turret,
              [this](const std::string& t, const std::string& p, int q, bool r) {
                if (!online) return false;
                sent.push_back({t, json::parse(p), q, r});
                return true;
              },
              [this] { return now; }};

  std::vector<Msg> on(const std::string& topic) const {
    std::vector<Msg> out;
    for (const auto& m : sent)
      if (m.topic == topic) out.push_back(m);
    return out;
  }
  json last(const std::string& topic) const {
    auto v = on(topic);
    return v.empty() ? json() : v.back().payload;
  }
  void run_ms(int ms) {
    for (int t = 0; t < ms; t += 50) {
      now += 50;
      robot.tick();
    }
  }
};

}  // namespace

TEST_F(RobotTest, ReportsInitialStateOnConnect) {
  robot.on_connected();
  auto r = last("state/reported");
  EXPECT_EQ(r["v"], 1);
  EXPECT_EQ(r["version_applied"], 0);
  EXPECT_EQ(r["mode"], "SAFE");
  EXPECT_EQ(r["armed"], false);
  EXPECT_EQ(r["controller"], "none");
  EXPECT_EQ(r["ammo_left"], 12);
  EXPECT_EQ(r["errors"], json::array());
  EXPECT_EQ(r["firmware_version"], "robot_sim-test");
  EXPECT_EQ(on("state/reported").back().qos, 1);
  EXPECT_TRUE(on("state/reported").back().retain);
}

TEST_F(RobotTest, AppliedDesiredIsReportedImmediately) {
  robot.on_desired(desired(5, "MANUAL", true));
  auto r = last("state/reported");
  EXPECT_EQ(r["version_applied"], 5);
  EXPECT_EQ(r["mode"], "MANUAL");
  EXPECT_EQ(r["armed"], true);
}

TEST_F(RobotTest, RejectedDesiredKeepsVersionAndAddsError) {
  robot.on_desired(desired(5, "MANUAL", false));
  robot.on_desired(desired(6, "MANUAL", true, R"(,"fire":true)"));
  auto r = last("state/reported");
  EXPECT_EQ(r["version_applied"], 5);
  EXPECT_EQ(r["armed"], false);
  ASSERT_EQ(r["errors"].size(), 1u);
  EXPECT_EQ(r["errors"][0]["code"], "DESIRED_REJECTED");
  EXPECT_EQ(r["errors"][0]["detail"], "version 6: fire/target are not accepted on the control plane");
  EXPECT_EQ(r["errors"][0]["version"], 6);
  EXPECT_TRUE(on("evt/fire").empty());
  EXPECT_EQ(turret.shots_fired(), 0u);
}

TEST_F(RobotTest, ReportedRepublishedAt1HzAndOnChange) {
  robot.on_connected();
  sent.clear();
  run_ms(2000);
  EXPECT_EQ(on("state/reported").size(), 2u);
  sent.clear();
  turret.inject_stall(true);
  run_ms(50);
  ASSERT_EQ(on("state/reported").size(), 1u);  // fault change -> immediate
  EXPECT_EQ(last("state/reported")["errors"][0]["code"], "STALL");
}

TEST_F(RobotTest, FireRefusedWhenNotArmed) {
  robot.on_desired(desired(1, "MANUAL", false));
  auto res = robot.fire(100);
  EXPECT_EQ(res.refused, mobturret::RefuseReason::NOT_ARMED);
  auto e = last("evt/fire");
  EXPECT_EQ(e["result"], "REFUSED");
  EXPECT_EQ(e["refuse_reason"], "NOT_ARMED");
  EXPECT_EQ(e["shot_seq"], 1);
  EXPECT_EQ(e["controller"], "none");
  EXPECT_EQ(on("evt/fire").back().qos, 1);
  EXPECT_FALSE(on("evt/fire").back().retain);
  EXPECT_EQ(turret.shots_fired(), 0u);
}

TEST_F(RobotTest, ArmedFireRespectsCooldownAndAmmo) {
  robot.on_desired(desired(1, "MANUAL", true, R"(,"rules":{"ammo_left":2})"));
  EXPECT_FALSE(robot.fire(120).refused);
  auto e = last("evt/fire");
  EXPECT_EQ(e["result"], "FIRED");
  EXPECT_FALSE(e.contains("refuse_reason"));
  EXPECT_EQ(e["duration_ms"], 120);
  EXPECT_EQ(e["ammo_left"], 1);

  now += 100;
  EXPECT_EQ(robot.fire(120).refused, mobturret::RefuseReason::COOLDOWN);
  now += 150;
  EXPECT_FALSE(robot.fire(120).refused);
  EXPECT_EQ(last("state/reported")["ammo_left"], 0);
  now += 1000;
  EXPECT_EQ(robot.fire(120).refused, mobturret::RefuseReason::NO_AMMO);
  EXPECT_EQ(last("evt/fire")["shot_seq"], 4);
  EXPECT_EQ(turret.shots_fired(), 2u);
}

TEST_F(RobotTest, FireRefusedInAutoAndSafe) {
  robot.on_desired(desired(1, "AUTO", true));
  EXPECT_EQ(robot.fire(100).refused, mobturret::RefuseReason::MODE);
  robot.on_desired(desired(2, "SAFE", true));
  EXPECT_EQ(robot.fire(100).refused, mobturret::RefuseReason::MODE);
}

TEST_F(RobotTest, EstopRefusesAndReportsSafeUntilNextDesired) {
  robot.on_desired(desired(1, "MANUAL", true));
  robot.estop();
  EXPECT_EQ(last("state/reported")["mode"], "SAFE");
  EXPECT_EQ(last("state/reported")["armed"], false);
  EXPECT_EQ(robot.fire(100).refused, mobturret::RefuseReason::ESTOP);
  EXPECT_FALSE(robot.target(1000, 0));
  robot.on_desired(desired(2, "MANUAL", true));
  EXPECT_FALSE(robot.fire(100).refused);
}

TEST_F(RobotTest, FaultAlertOnceWhenConditionStarts) {
  turret.inject_overtemp(true);
  run_ms(500);
  auto alerts = on("evt/alert");
  ASSERT_EQ(alerts.size(), 1u);
  EXPECT_EQ(alerts[0].payload["kind"], "OVERTEMP");
  EXPECT_EQ(alerts[0].payload["severity"], "CRITICAL");
  EXPECT_EQ(alerts[0].payload["detail"], "75 C");
  EXPECT_EQ(alerts[0].payload["alert_id"].get<std::string>().size(), 36u);
  EXPECT_EQ(last("telemetry")["fault_flags"], mobturret::fault::OVERTEMP);
  EXPECT_EQ(last("state/reported")["errors"][0]["code"], "OVERTEMP");

  turret.inject_overtemp(false);
  run_ms(100);
  turret.inject_overtemp(true);  // new occurrence -> new alert
  run_ms(100);
  EXPECT_EQ(on("evt/alert").size(), 2u);
}

TEST_F(RobotTest, FaultStartedOfflineIsAlertedAfterReconnect) {
  online = false;
  turret.inject_servo_fault(2, true);
  run_ms(200);
  online = true;
  run_ms(100);
  auto alerts = on("evt/alert");
  ASSERT_EQ(alerts.size(), 1u);
  EXPECT_EQ(alerts[0].payload["kind"], "SERVO_FAULT");
  EXPECT_EQ(alerts[0].payload["detail"], "servo 2");
}

TEST_F(RobotTest, TelemetryRateFollowsDesiredConfig) {
  run_ms(2000);
  EXPECT_EQ(on("telemetry").size(), 5u);  // default 2 Hz: t = 50, 500, 1000, 1500, 2000 ms
  EXPECT_EQ(on("telemetry").back().qos, 0);
  robot.on_desired(desired(1, "SAFE", false, R"(,"config":{"telemetry_hz":10})"));
  sent.clear();
  run_ms(1000);
  EXPECT_EQ(on("telemetry").size(), 10u);
  auto t = last("telemetry");
  for (const char* k : {"v", "ts_ms", "yaw_cdeg", "pitch_cdeg", "batt_mv", "temp_c", "fault_flags", "servos"})
    EXPECT_TRUE(t.contains(k)) << k;
}

TEST_F(RobotTest, TargetOnlyInManual) {
  EXPECT_FALSE(robot.target(1000, 0));  // SAFE before any desired
  robot.on_desired(desired(1, "AUTO", false));
  EXPECT_FALSE(robot.target(1000, 0));
  robot.on_desired(desired(2, "MANUAL", false));
  EXPECT_TRUE(robot.target(1000, 0));
  run_ms(1000);
  EXPECT_EQ(last("telemetry")["yaw_cdeg"], 1000);
}
