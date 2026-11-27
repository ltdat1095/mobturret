#include <gtest/gtest.h>

#include "mobturret/rule_enforcer.hpp"

using mobturret::Desired;
using mobturret::Mode;
using mobturret::RefuseReason;
using mobturret::RuleEnforcer;

namespace {
Desired make(Mode mode, bool armed) {
  Desired d;
  d.version = 1;
  d.mode = mode;
  d.armed = armed;
  return d;
}
}  // namespace

TEST(RuleEnforcer, SafeAndDisarmedBeforeAnyDesired) {
  RuleEnforcer r(12);
  EXPECT_EQ(r.mode(), Mode::SAFE);
  EXPECT_FALSE(r.armed());
  EXPECT_EQ(r.check_fire(0), RefuseReason::MODE);
  EXPECT_FALSE(r.target_allowed());
}

TEST(RuleEnforcer, RefusesUnlessArmedInManual) {
  RuleEnforcer r(12);
  r.apply(make(Mode::MANUAL, false));
  EXPECT_EQ(r.check_fire(0), RefuseReason::NOT_ARMED);
  EXPECT_TRUE(r.target_allowed());
  r.apply(make(Mode::AUTO, true));
  EXPECT_EQ(r.check_fire(0), RefuseReason::MODE);
  EXPECT_FALSE(r.target_allowed());
  r.apply(make(Mode::SAFE, true));
  EXPECT_EQ(r.check_fire(0), RefuseReason::MODE);
  r.apply(make(Mode::MANUAL, true));
  EXPECT_EQ(r.check_fire(0), std::nullopt);
}

TEST(RuleEnforcer, DefaultCooldownIs250ms) {
  RuleEnforcer r(std::nullopt);
  r.apply(make(Mode::MANUAL, true));
  ASSERT_EQ(r.check_fire(1000), std::nullopt);
  r.record_shot(1000);
  EXPECT_EQ(r.check_fire(1100), RefuseReason::COOLDOWN);
  EXPECT_EQ(r.cooldown_remaining_ms(1100), 150u);
  EXPECT_EQ(r.check_fire(1249), RefuseReason::COOLDOWN);
  EXPECT_EQ(r.check_fire(1250), std::nullopt);
  EXPECT_EQ(r.cooldown_remaining_ms(1250), 0u);
}

TEST(RuleEnforcer, CustomCooldownFromRules) {
  RuleEnforcer r(std::nullopt);
  Desired d = make(Mode::MANUAL, true);
  d.rules.fire_cooldown_ms = 500;
  r.apply(d);
  r.record_shot(0);
  EXPECT_EQ(r.check_fire(400), RefuseReason::COOLDOWN);
  EXPECT_EQ(r.check_fire(500), std::nullopt);
}

TEST(RuleEnforcer, AmmoRunsOut) {
  RuleEnforcer r(2);
  r.apply(make(Mode::MANUAL, true));
  r.record_shot(0);
  r.record_shot(1000);
  EXPECT_EQ(r.ammo_left(), 0u);
  EXPECT_EQ(r.check_fire(5000), RefuseReason::NO_AMMO);
}

TEST(RuleEnforcer, UnlimitedAmmo) {
  RuleEnforcer r(std::nullopt);
  r.apply(make(Mode::MANUAL, true));
  for (int i = 0; i < 100; ++i) r.record_shot(i * 1000);
  EXPECT_FALSE(r.ammo_left());
  EXPECT_EQ(r.check_fire(1000000), std::nullopt);
}

TEST(RuleEnforcer, DesiredAmmoReloadsOnlyWhenItChanges) {
  RuleEnforcer r(12);
  Desired d = make(Mode::MANUAL, true);
  d.rules.ammo_specified = true;
  d.rules.ammo_left = 3;
  r.apply(d);
  EXPECT_EQ(r.ammo_left(), 3u);
  r.record_shot(0);
  EXPECT_EQ(r.ammo_left(), 2u);
  d.version = 2;  // e.g. only `armed` toggled; same ammo_left
  r.apply(d);
  EXPECT_EQ(r.ammo_left(), 2u);
  d.version = 3;
  d.rules.ammo_left = std::nullopt;  // authority switches to unlimited
  r.apply(d);
  EXPECT_FALSE(r.ammo_left());
}

TEST(RuleEnforcer, NoAmmoRulesKeepsRobotAmmo) {
  RuleEnforcer r(12);
  r.apply(make(Mode::MANUAL, true));
  EXPECT_EQ(r.ammo_left(), 12u);
}

TEST(RuleEnforcer, EstopLatchesUntilNextDesired) {
  RuleEnforcer r(12);
  r.apply(make(Mode::MANUAL, true));
  r.estop();
  EXPECT_EQ(r.check_fire(0), RefuseReason::ESTOP);
  EXPECT_EQ(r.mode(), Mode::SAFE);
  EXPECT_FALSE(r.armed());
  EXPECT_FALSE(r.target_allowed());
  r.apply(make(Mode::MANUAL, true));
  EXPECT_FALSE(r.estopped());
  EXPECT_EQ(r.check_fire(0), std::nullopt);
}

TEST(RuleEnforcer, MatchPhaseMustBeLive) {
  RuleEnforcer r(12);
  Desired d = make(Mode::MANUAL, true);
  d.rules.match_phase = "PAUSED";
  r.apply(d);
  EXPECT_EQ(r.check_fire(0), RefuseReason::MATCH_PHASE);
  d.rules.match_phase = "LIVE";
  r.apply(d);
  EXPECT_EQ(r.check_fire(0), std::nullopt);
}

TEST(RuleEnforcer, RefusalPriority) {
  RuleEnforcer r(0);  // empty magazine
  r.apply(make(Mode::MANUAL, false));
  EXPECT_EQ(r.check_fire(0), RefuseReason::NOT_ARMED);  // armed checked before ammo
  r.apply(make(Mode::MANUAL, true));
  EXPECT_EQ(r.check_fire(0), RefuseReason::NO_AMMO);
}
