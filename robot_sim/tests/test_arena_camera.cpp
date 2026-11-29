// SimCamera arena scene: default_arena() layout seen from this tank's hull
// pose in the arena_sim snapshot, other tanks + darts drawn, own tank not.
#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <memory>

#include "mobturret/sim/arena_types.hpp"
#include "mobturret/sim/sim_camera.hpp"

using namespace mobturret;
using namespace mobturret::sim;

namespace {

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

class ArenaCameraTest : public ::testing::Test {
 protected:
  std::shared_ptr<WorldSnapshot> snap = std::make_shared<WorldSnapshot>();
  TurretReading pose;
  OverlayInfo hud;
  SimCamera cam{[this] { return ArenaView{snap, kMe}; }, [this] { return pose; }, [this] { return hud; }};
  VideoFrame frame;

  void render() { cam.render(frame, 1000); }
  Rgb px(int x, int y) const {
    const auto& p = cam.rgb();
    const size_t i = (static_cast<size_t>(y) * cam.width() + x) * 3;
    return {p[i], p[i + 1], p[i + 2]};
  }
  // Pixels just off the centre, diagonally (the crosshair arms are on the axes).
  std::vector<Rgb> near_centre() const {
    const int cx = cam.width() / 2, cy = cam.height() / 2;
    return {px(cx + 3, cy + 3), px(cx - 4, cy - 4), px(cx + 4, cy - 3), px(cx - 3, cy + 4)};
  }
  static bool orangeish(Rgb c) { return c.r > c.g + 40 && c.r > c.b + 80; }
  int count(bool (*pred)(Rgb)) const {
    int n = 0;
    for (int y = 0; y < cam.height(); ++y)
      for (int x = 0; x < cam.width(); ++x) n += pred(px(x, y)) ? 1 : 0;
    return n;
  }
};

}  // namespace

TEST_F(ArenaCameraTest, OtherTankInFrontIsDrawnAtCentre) {
  snap->robots = {tank(kMe, 0, -4, 0, kMagenta), tank(kOther, 0, -2, 9000, kOrange)};
  render();
  for (const Rgb c : near_centre()) EXPECT_TRUE(orangeish(c)) << int(c.r) << "," << int(c.g) << "," << int(c.b);
  EXPECT_GT(count(orangeish), 2000);
}

TEST_F(ArenaCameraTest, OwnTankNotDrawn) {
  snap->robots = {tank(kMe, 0, -4, 0, kMagenta)};
  pose.pitch_cdeg = -1500;  // looking down at where our own hull is
  render();
  EXPECT_EQ(count([](Rgb c) { return c.r > 150 && c.b > 150 && c.g < 110; }), 0);
}

TEST_F(ArenaCameraTest, ViewFollowsOwnHeadingAndTurretYaw) {
  // Facing east: the tank to the north is out of the centre ...
  snap->robots = {tank(kMe, 0, -4, 9000, kMagenta), tank(kOther, 0, -2, 0, kOrange)};
  render();
  for (const Rgb c : near_centre()) EXPECT_FALSE(orangeish(c));
  // ... and the one to the east is in it.
  snap->robots[1] = tank(kOther, 2, -4, 0, kOrange);
  render();
  for (const Rgb c : near_centre()) EXPECT_TRUE(orangeish(c));
  // Turret yaw -90 (relative to the hull) brings the northern one back.
  snap->robots[1] = tank(kOther, 0, -2, 0, kOrange);
  pose.yaw_cdeg = -9000;
  render();
  for (const Rgb c : near_centre()) EXPECT_TRUE(orangeish(c));
}

TEST_F(ArenaCameraTest, HitFlashAndDarts) {
  snap->ts_ms = 5000;
  snap->robots = {tank(kMe, 0, -4, 0, kMagenta), tank(kOther, 0, -2, 0, kOrange)};
  snap->robots[1].hit_ms = 5000;  // flashing white
  render();
  for (const Rgb c : near_centre()) EXPECT_FALSE(orangeish(c));
  snap->robots[1].hit_ms = 3000;  // long ago
  render();
  for (const Rgb c : near_centre()) EXPECT_TRUE(orangeish(c));
  // A dart right in front of the camera: bright yellow.
  snap->darts = {{1, 0.0, TankShape::kPivotHeight, -3.0}};
  render();
  for (const Rgb c : near_centre()) EXPECT_TRUE(c.r > 230 && c.g > 210 && c.b < 120);
}

TEST_F(ArenaCameraTest, WaitsForSnapshotAndShowsMatchHud) {
  snap.reset();
  render();  // no snapshot yet: renders from spawn 0 with a banner
  const auto a = cam.rgb();
  snap = std::make_shared<WorldSnapshot>();
  snap->robots = {tank(kMe, -4, -4, 4500, kMagenta)};
  render();
  const auto b = cam.rgb();
  hud.hp = 0;
  hud.match_phase = "LIVE";
  render();
  const auto c = cam.rgb();
  int ab = 0, bc = 0;
  for (size_t i = 0; i < a.size(); ++i) {
    ab += a[i] != b[i];
    bc += b[i] != c[i];
  }
  EXPECT_GT(ab, 100);  // banner gone
  EXPECT_GT(bc, 100);  // HP / phase line
}

TEST_F(ArenaCameraTest, RenderSpeed) {
  snap->robots = {tank(kMe, -4, -4, 4500, kMagenta), tank(kOther, -2, -2, -13500, kOrange),
                  tank("c", 4, 4, -13500, {44, 168, 232}), tank("d", 3, -4, -4500, {120, 200, 60})};
  snap->darts = {{1, -3, 0.4, -3}, {2, 0, 0.5, 0}};
  render();  // warm-up
  const int frames = 60;
  const auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < frames; ++i) {
    pose.yaw_cdeg = static_cast<int16_t>(-6000 + i * 200);
    cam.render(frame, i * 33);
  }
  const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  const double fps = frames / s;
  std::printf("[ arena_camera ] 640x360: %.1f fps (%.2f ms/frame)\n", fps, 1000.0 * s / frames);
#ifdef NDEBUG
  EXPECT_GE(fps, 30.0);
#endif
}
