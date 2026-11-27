#include <gtest/gtest.h>

#include "mobturret/sim/sim_turret.hpp"

using mobturret::Mode;
using mobturret::sim::SimConfig;
using mobturret::sim::SimTurret;
namespace fault = mobturret::fault;

class SimTurretTest : public ::testing::Test {
 protected:
  int64_t now = 0;
  SimTurret t{SimConfig{}, [this] { return now; }};
};

TEST_F(SimTurretTest, SlewIsRateLimited) {
  t.set_mode(Mode::MANUAL);
  t.set_target(9000, 3000);
  now += 1000;  // 1 s at 3000 cdeg/s
  auto r = t.read();
  EXPECT_EQ(r.yaw_cdeg, 3000);
  EXPECT_EQ(r.pitch_cdeg, 3000);  // reached
  now += 1000;
  EXPECT_EQ(t.read().yaw_cdeg, 6000);
  now += 5000;
  EXPECT_EQ(t.read().yaw_cdeg, 9000);
}

TEST_F(SimTurretTest, TargetClampedToRange) {
  t.set_target(30000, -30000);
  now += 60000;
  auto r = t.read();
  EXPECT_EQ(r.yaw_cdeg, 9000);
  EXPECT_EQ(r.pitch_cdeg, -1500);
}

TEST_F(SimTurretTest, HardwareCooldown250ms) {
  EXPECT_TRUE(t.fire(100));
  now += 249;
  EXPECT_FALSE(t.fire(100));
  now += 1;
  EXPECT_TRUE(t.fire(100));
  EXPECT_EQ(t.shots_fired(), 2u);
}

TEST_F(SimTurretTest, SafeModeReturnsHome) {
  t.set_target(5000, 2000);
  now += 10000;
  t.set_mode(Mode::SAFE);
  now += 10000;
  auto r = t.read();
  EXPECT_EQ(r.yaw_cdeg, 0);
  EXPECT_EQ(r.pitch_cdeg, 0);
}

TEST_F(SimTurretTest, EstopRefusesFireAndTargetUntilModeChange) {
  t.emergency_stop();
  EXPECT_FALSE(t.fire(100));
  t.set_target(5000, 0);
  now += 5000;
  EXPECT_EQ(t.read().yaw_cdeg, 0);
  t.set_mode(Mode::MANUAL);
  EXPECT_TRUE(t.fire(100));
  t.set_target(5000, 0);
  now += 5000;
  EXPECT_EQ(t.read().yaw_cdeg, 5000);
}

TEST_F(SimTurretTest, BatteryDrainsAndFlagsLow) {
  auto r = t.read();
  EXPECT_EQ(r.batt_mv, 12600);
  EXPECT_EQ(r.fault_flags, 0u);
  now += 100 * 1000;  // 1 mV/s
  EXPECT_EQ(t.read().batt_mv, 12500);
  now += 2000 * 1000;
  r = t.read();
  EXPECT_LT(r.batt_mv, 10800);
  EXPECT_TRUE(r.fault_flags & fault::BATTERY_LOW);
}

TEST_F(SimTurretTest, TemperatureRisesWhileMoving) {
  const int idle = t.read().temp_c;  // ambient 25 + idle rise 5
  EXPECT_EQ(idle, 30);
  for (int i = 0; i < 3000; ++i) {  // 300 s sweeping end to end
    if (i % 60 == 0) t.set_target((i / 60) % 2 ? -9000 : 9000, 0);
    now += 100;
    t.read();
  }
  const auto r = t.read();
  EXPECT_GT(r.temp_c, idle + 5);
  EXPECT_EQ(r.fault_flags & fault::OVERTEMP, 0u);  // load alone stays below 70 C
}

TEST_F(SimTurretTest, InjectedFaultsSetFlags) {
  t.inject_battery_low(true);
  t.inject_overtemp(true);
  t.inject_servo_fault(2, true);
  t.inject_stall(true);
  auto r = t.read();
  EXPECT_EQ(r.fault_flags, fault::BATTERY_LOW | fault::OVERTEMP | fault::SERVO_FAULT | fault::STALL);
  EXPECT_EQ(r.batt_mv, 10500);
  EXPECT_EQ(r.temp_c, 75);
  EXPECT_TRUE(r.servos[1].fault);
  t.clear_faults();
  EXPECT_EQ(t.read().fault_flags, 0u);
}

TEST_F(SimTurretTest, StallFreezesMotion) {
  t.set_target(3000, 3000);
  t.inject_stall(true);
  now += 5000;
  auto r = t.read();
  EXPECT_EQ(r.yaw_cdeg, 0);
  EXPECT_EQ(r.pitch_cdeg, 0);
  t.inject_stall(false);
  now += 5000;
  EXPECT_EQ(t.read().yaw_cdeg, 3000);
}

TEST_F(SimTurretTest, ServoFaultFreezesItsAxis) {
  t.inject_servo_fault(SimTurret::kPitchServo, true);
  t.set_target(3000, 3000);
  now += 5000;
  auto r = t.read();
  EXPECT_EQ(r.yaw_cdeg, 3000);
  EXPECT_EQ(r.pitch_cdeg, 0);
}

TEST_F(SimTurretTest, ServoPositionsInScsclUnits) {
  auto r = t.read();
  ASSERT_EQ(r.servos.size(), 2u);
  EXPECT_EQ(r.servos[0].id, 1);
  EXPECT_EQ(r.servos[0].pos, 2048);
  t.set_target(9000, 0);  // +90 deg = +1024 units
  now += 10000;
  EXPECT_EQ(t.read().servos[0].pos, 3072);
}
