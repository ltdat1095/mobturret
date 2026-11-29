#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>

#include "mobturret/sim/sim_camera.hpp"
#include "mobturret/sim/world.hpp"

using mobturret::OverlayInfo;
using mobturret::TurretReading;
using mobturret::VideoFrame;
using mobturret::sim::SimCamera;
using mobturret::sim::Vec3;
using mobturret::sim::World;

namespace {

class SimCameraTest : public ::testing::Test {
 protected:
  World world;
  TurretReading pose;
  OverlayInfo hud;
  SimCamera cam{world, [this] { return pose; }, [this] { return hud; }};

  VideoFrame shot(int yaw_cdeg, int pitch_cdeg = 0, int64_t t = 4000) {
    pose.yaw_cdeg = static_cast<int16_t>(yaw_cdeg);
    pose.pitch_cdeg = static_cast<int16_t>(pitch_cdeg);
    VideoFrame f;
    cam.render(f, t);
    return f;
  }
};

// Mean of a chroma plane over the middle third of a band just above the
// horizon (where the wall straight ahead is).
double band_mean(VideoFrame& f, bool v_plane) {
  const int cw = f.width / 2, ch = f.height / 2;
  const uint8_t* p = v_plane ? f.v() : f.u();
  double s = 0;
  int n = 0;
  for (int y = ch / 2 - 12; y < ch / 2 - 4; ++y)
    for (int x = cw / 3; x < 2 * cw / 3; ++x, ++n) s += p[y * cw + x];
  return s / n;
}

double mean_abs_diff(const VideoFrame& a, const VideoFrame& b) {
  double s = 0;
  for (int i = 0; i < a.width * a.height; ++i) s += std::abs(a.i420[i] - b.i420[i]);
  return s / (a.width * a.height);
}

double mean_y(const VideoFrame& f) {
  double s = 0;
  for (int i = 0; i < f.width * f.height; ++i) s += f.i420[i];
  return s / (f.width * f.height);
}

}  // namespace

TEST_F(SimCameraTest, AllocatesI420Frame) {
  VideoFrame f = shot(0);
  EXPECT_EQ(f.width, 640);
  EXPECT_EQ(f.height, 360);
  EXPECT_EQ(cam.width(), 640);
  EXPECT_EQ(cam.height(), 360);
  EXPECT_EQ(f.i420.size(), 640u * 360u * 3 / 2);
  EXPECT_EQ(f.pts_ms, 4000);
}

TEST_F(SimCameraTest, ViewFollowsYaw) {
  VideoFrame north = shot(0), east = shot(9000), west = shot(-9000);
  EXPECT_GT(mean_abs_diff(north, east), 10);
  EXPECT_GT(mean_abs_diff(north, west), 10);
  EXPECT_GT(mean_abs_diff(east, west), 10);
  // North wall is red (high V), east wall blue (high U), west green (both low).
  EXPECT_GT(band_mean(north, true), band_mean(east, true) + 8);
  EXPECT_GT(band_mean(east, false), band_mean(north, false) + 8);
  EXPECT_LT(band_mean(west, false), band_mean(east, false) - 8);
}

TEST_F(SimCameraTest, PitchShowsSkyOrFloor) {
  VideoFrame up = shot(0, 4500), down = shot(0, -1500);
  EXPECT_GT(mean_abs_diff(up, down), 10);
}

TEST(WorldTest, HitTestHitsTargetInFront) {
  World w;
  // Target 0 crosses x = 0 at t = 4 s.
  const Vec3 p = w.target_position(0, 4000);
  EXPECT_NEAR(p.x, 0.0, 1e-6);
  auto [yaw, pitch] = w.aim_at({p.x, 1.0, p.z});
  EXPECT_EQ(w.hit_test(yaw, pitch, 4000), 0);
  // Head shot too.
  auto [hy, hp] = w.aim_at({p.x, World::kHeadY, p.z});
  EXPECT_EQ(w.hit_test(hy, hp, 4000), 0);
  // Slightly to the side misses it.
  EXPECT_EQ(w.hit_test(yaw + 500, pitch, 4000), std::nullopt);
}

TEST(WorldTest, HitTestMissesSkyWallAndFloor) {
  World w;
  EXPECT_EQ(w.hit_test(0, 4500, 4000), std::nullopt);      // sky
  EXPECT_EQ(w.hit_test(-9000, 0, 4000), std::nullopt);     // west wall
  EXPECT_EQ(w.hit_test(0, -1500, 4000), std::nullopt);     // floor
}

TEST(WorldTest, BoxesOccludeTargets) {
  // Target 2 walks behind the pillar: aiming at its chest is sometimes a
  // hit and sometimes blocked.
  World w;
  bool hit = false, blocked = false;
  for (int64_t t = 0; t < 10000; t += 50) {
    const Vec3 p = w.target_position(2, t);
    auto [yaw, pitch] = w.aim_at({p.x, 1.0, p.z});
    auto r = w.hit_test(yaw, pitch, t);
    if (r == 2) hit = true;
    if (!r) blocked = true;
  }
  EXPECT_TRUE(hit);
  EXPECT_TRUE(blocked);
}

TEST(WorldTest, TargetsMoveDeterministically) {
  World a, b;
  for (int i = 0; i < a.target_count(); ++i) {
    const Vec3 p0 = a.target_position(i, 0), p1 = a.target_position(i, 2000);
    EXPECT_GT(std::hypot(p1.x - p0.x, p1.z - p0.z), 0.5) << "target " << i;
    const Vec3 q1 = b.target_position(i, 2000);
    EXPECT_DOUBLE_EQ(p1.x, q1.x);
    EXPECT_DOUBLE_EQ(p1.z, q1.z);
  }
  EXPECT_GE(a.target_count(), 3);
}

TEST(WorldTest, MarkHitFreezesAndFlashesForOneSecond) {
  World w;
  w.mark_hit(0, 4000);
  const Vec3 p = w.target_position(0, 4000);
  EXPECT_TRUE(w.target_hit_active(0, 4500));
  const Vec3 mid = w.target_position(0, 4900);
  EXPECT_DOUBLE_EQ(mid.x, p.x);
  EXPECT_FALSE(w.target_hit_active(0, 5000));
  // Resumes walking where it stopped (no jump).
  const Vec3 after = w.target_position(0, 5000);
  EXPECT_NEAR(after.x, p.x, 1e-9);
  EXPECT_GT(std::fabs(w.target_position(0, 6000).x - p.x), 0.5);
  w.update(7000);
  EXPECT_FALSE(w.target_hit_active(0, 7000));
  w.mark_hit(99, 7000);  // ignored
}

TEST_F(SimCameraTest, HitFlashVisible) {
  VideoFrame before = shot(0, 0, 4000);
  world.mark_hit(0, 4000);
  VideoFrame flash = shot(0, 0, 4050);
  EXPECT_GT(mean_abs_diff(before, flash), 0.2);
}

TEST_F(SimCameraTest, MuzzleFlashBrightens) {
  VideoFrame normal = shot(0);
  hud.muzzle_flash = true;
  VideoFrame flash = shot(0);
  EXPECT_GT(mean_y(flash), mean_y(normal) + 10);
}

TEST_F(SimCameraTest, HudChangesWithState) {
  VideoFrame a = shot(0);
  hud.mode = "MANUAL";
  hud.armed = true;
  hud.has_lease = true;
  hud.ammo_left = 7;
  VideoFrame b = shot(0);
  EXPECT_GT(mean_abs_diff(a, b), 0.05);
}

TEST_F(SimCameraTest, RenderSpeed) {
  VideoFrame f;
  cam.render(f, 0);  // warm-up
  const int frames = 60;
  const auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < frames; ++i) {
    pose.yaw_cdeg = static_cast<int16_t>(-6000 + i * 200);
    cam.render(f, i * 33);
  }
  const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  const double fps = frames / s;
  std::printf("[ sim_camera ] 640x360: %.1f fps (%.2f ms/frame)\n", fps, 1000.0 * s / frames);
#ifdef NDEBUG
  EXPECT_GE(fps, 30.0);
#endif
}
