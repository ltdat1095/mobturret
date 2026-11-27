#include <filesystem>
#include <fstream>
#include <sstream>

#include <gtest/gtest.h>

#include "mobturret/desired_state.hpp"

using mobturret::DesiredState;
using mobturret::Mode;
using R = DesiredState::Result;
namespace fs = std::filesystem;

namespace {

std::string desired(int version, const char* mode = "MANUAL", bool armed = true, const std::string& extra = "") {
  return R"({"v":1,"version":)" + std::to_string(version) + R"(,"issued_at_ms":1795737600000,"mode":")" + mode +
         R"(","armed":)" + (armed ? "true" : "false") + extra + "}";
}

std::string slurp(const fs::path& p) {
  std::ifstream f(p);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

std::vector<fs::path> examples(const char* folder) {
  std::vector<fs::path> out;
  const fs::path dir = fs::path(MOBTURRET_CONTRACTS_DIR) / "mqtt" / "examples" / folder;
  if (!fs::exists(dir)) return out;
  for (const auto& e : fs::directory_iterator(dir))
    if (e.path().filename().string().rfind("state-desired.", 0) == 0) out.push_back(e.path());
  return out;
}

}  // namespace

TEST(DesiredState, StartsWithNothingApplied) {
  DesiredState s;
  EXPECT_EQ(s.version_applied(), 0);
  EXPECT_FALSE(s.applied());
  EXPECT_FALSE(s.rejection());
}

TEST(DesiredState, AppliesNewerVersion) {
  DesiredState s;
  EXPECT_EQ(s.offer(desired(3, "AUTO", false)), R::APPLIED);
  EXPECT_EQ(s.version_applied(), 3);
  EXPECT_EQ(s.applied()->mode, Mode::AUTO);
  EXPECT_FALSE(s.applied()->armed);
  EXPECT_EQ(s.offer(desired(4, "MANUAL", true)), R::APPLIED);
  EXPECT_EQ(s.version_applied(), 4);
  EXPECT_EQ(s.applied()->mode, Mode::MANUAL);
}

TEST(DesiredState, IgnoresEqualAndOlderVersions) {
  DesiredState s;
  ASSERT_EQ(s.offer(desired(5, "AUTO")), R::APPLIED);
  EXPECT_EQ(s.offer(desired(5, "SAFE")), R::STALE);
  EXPECT_EQ(s.offer(desired(2, "SAFE")), R::STALE);
  EXPECT_EQ(s.version_applied(), 5);
  EXPECT_EQ(s.applied()->mode, Mode::AUTO);
}

TEST(DesiredState, RejectsInvalidKeepingVersion) {
  DesiredState s;
  ASSERT_EQ(s.offer(desired(1)), R::APPLIED);
  const std::string bad[] = {
      desired(2, "TURBO"),
      desired(2, "MANUAL", true, R"(,"rules":{"fire_cooldown_ms":100})"),
      desired(2, "MANUAL", true, R"(,"fire":true)"),
      desired(2, "MANUAL", true, R"(,"config":{"telemetry_hz":50})"),
      desired(2, "MANUAL", true, R"(,"rules":{"ammo_left":-1})"),
      R"({"v":1,"version":2,"issued_at_ms":0,"mode":"SAFE"})",            // armed missing
      R"({"v":2,"version":2,"issued_at_ms":0,"mode":"SAFE","armed":false})",  // unknown schema v
      "not json",
  };
  for (const auto& p : bad) {
    EXPECT_EQ(s.offer(p), R::REJECTED) << p;
    EXPECT_EQ(s.version_applied(), 1) << p;
    ASSERT_TRUE(s.rejection()) << p;
  }
  EXPECT_NE(s.rejection()->find("version ?"), std::string::npos);
}

TEST(DesiredState, RejectionDetailNamesVersionAndClearsOnApply) {
  DesiredState s;
  EXPECT_EQ(s.offer(desired(8, "TURBO")), R::REJECTED);
  EXPECT_EQ(*s.rejection(), "version 8: unknown mode TURBO");
  EXPECT_EQ(s.rejected_version(), 8);
  EXPECT_EQ(s.offer(desired(8, "TURBO")), R::REJECTED);  // retained redelivery: same answer
  EXPECT_EQ(s.offer(desired(9, "SAFE", false)), R::APPLIED);
  EXPECT_FALSE(s.rejection());
}

TEST(DesiredState, ParsesRulesAndConfig) {
  DesiredState s;
  ASSERT_EQ(s.offer(desired(1, "MANUAL", true,
                            R"(,"lease":null,"rules":{"fire_cooldown_ms":500,"ammo_left":null,"match_phase":"LIVE"},)"
                            R"("config":{"telemetry_hz":5,"video_capture_enabled":true},"unknown_future_field":1)")),
            R::APPLIED);
  const auto& d = *s.applied();
  EXPECT_EQ(d.rules.fire_cooldown_ms, 500u);
  EXPECT_TRUE(d.rules.ammo_specified);
  EXPECT_FALSE(d.rules.ammo_left);
  EXPECT_EQ(*d.rules.match_phase, "LIVE");
  EXPECT_DOUBLE_EQ(*d.config.telemetry_hz, 5.0);
  EXPECT_TRUE(*d.config.video_capture_enabled);
}

TEST(DesiredState, DefaultsWithoutRules) {
  DesiredState s;
  ASSERT_EQ(s.offer(desired(1)), R::APPLIED);
  EXPECT_EQ(s.applied()->rules.fire_cooldown_ms, 250u);
  EXPECT_FALSE(s.applied()->rules.ammo_specified);
  EXPECT_FALSE(s.applied()->config.telemetry_hz);
}

TEST(DesiredStateContract, EveryValidExampleIsApplied) {
  const auto files = examples("valid");
  if (files.empty()) GTEST_SKIP() << "contracts/ not available";
  for (const auto& f : files) {
    DesiredState s;  // fresh robot: version_applied = 0
    EXPECT_EQ(s.offer(slurp(f)), R::APPLIED) << f << ": " << s.rejection().value_or("");
  }
}

TEST(DesiredStateContract, EveryInvalidExampleIsRejected) {
  const auto files = examples("invalid");
  if (files.empty()) GTEST_SKIP() << "contracts/ not available";
  for (const auto& f : files) {
    DesiredState s;
    EXPECT_EQ(s.offer(slurp(f)), R::REJECTED) << f;
    EXPECT_EQ(s.version_applied(), 0) << f;
  }
}
