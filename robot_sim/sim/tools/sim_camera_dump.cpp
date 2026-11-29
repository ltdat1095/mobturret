// Eyeball tool: renders the sim camera at a few yaw angles and writes
// each frame as a binary PPM (I420 -> RGB, BT.601 limited range).
//   sim_camera_dump <out_dir> [t_ms] [yaw_deg ...]   (default yaws -60 0 60)
//   sim_camera_dump <out_dir> arena                  (arena scenes + fps)
#include <algorithm>
#include <chrono>
#include <memory>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "mobturret/sim/sim_camera.hpp"

using namespace mobturret;
using namespace mobturret::sim;

static bool write_ppm(const std::string& path, VideoFrame& f) {
  FILE* fp = std::fopen(path.c_str(), "wb");
  if (!fp) return false;
  std::fprintf(fp, "P6\n%d %d\n255\n", f.width, f.height);
  std::vector<uint8_t> row(static_cast<size_t>(f.width) * 3);
  for (int y = 0; y < f.height; ++y) {
    for (int x = 0; x < f.width; ++x) {
      const double Y = 1.164 * (f.y()[y * f.width + x] - 16);
      const int ci = (y / 2) * (f.width / 2) + x / 2;
      const double U = f.u()[ci] - 128, V = f.v()[ci] - 128;
      auto c = [](double v) { return static_cast<uint8_t>(std::clamp(v, 0.0, 255.0)); };
      row[3 * x] = c(Y + 1.596 * V);
      row[3 * x + 1] = c(Y - 0.392 * U - 0.813 * V);
      row[3 * x + 2] = c(Y + 2.017 * U);
    }
    std::fwrite(row.data(), 1, row.size(), fp);
  }
  return std::fclose(fp) == 0;
}

// Arena scenes: this tank at spawn 0 (SW corner, facing NE) with two other
// tanks in view, one of them hit, and a dart in flight.
static int dump_arena(const std::string& dir) {
  const std::string me = "3f2b8c1e-9a4d-4c6b-8e2f-1a2b3c4d5e6f";
  auto snap = std::make_shared<WorldSnapshot>();
  snap->ts_ms = 10000;
  auto tank = [](std::string id, double x, double z, int32_t h, int16_t yaw, int16_t pitch, Rgb c) {
    TankState t;
    t.robot_id = std::move(id);
    t.x_m = x;
    t.z_m = z;
    t.heading_cdeg = h;
    t.yaw_cdeg = yaw;
    t.pitch_cdeg = pitch;
    t.colour = c;
    return t;
  };
  const auto& col = tank_colours();
  snap->robots = {tank(me, -4.0, -4.0, 4500, 0, 0, col[0]),
                  tank("b", -2.2, -1.4, -12000, 2500, 800, col[1]),
                  tank("c", -3.6, -0.9, 16000, -3000, 0, col[2]),
                  tank("d", 4.0, 4.0, -13500, 0, 0, col[3])};
  snap->darts = {{1, -3.1, 0.40, -2.7}, {2, -2.7, 0.37, -2.1}};
  TurretReading pose;
  OverlayInfo hud;
  hud.mode = "MANUAL";
  hud.armed = true;
  hud.ammo_left = 9;
  hud.has_lease = true;
  hud.hp = 3;
  hud.match_phase = "LIVE";
  // arena/match: health bars over b (full), c (1 hp); d is out.
  auto match = std::make_shared<MatchState>();
  match->phase = "LIVE";
  auto player = [](std::string id, std::string name, int hp, bool alive, int score) {
    MatchPlayer p;
    p.robot_id = std::move(id);
    p.name = std::move(name);
    p.hp = hp;
    p.hp_max = 3;
    p.alive = alive;
    p.score = score;
    return p;
  };
  match->players = {player(me, "p1", 3, true, 2), player("b", "p2", 3, true, 0), player("c", "p3", 1, true, 1),
                    player("d", "p4", 0, false, 0)};
  SimCamera cam([&] { return ArenaView{snap, me, match}; }, [&] { return pose; }, [&] { return hud; });
  VideoFrame f;
  struct Shot {
    const char* name;
    int16_t yaw, pitch;
    std::optional<int64_t> hit_b;
  };
  const Shot shots[] = {{"arena_ahead", 0, 0, std::nullopt},
                        {"arena_left", -2500, 0, std::nullopt},
                        {"arena_hit", 0, 0, 10000},
                        {"arena_down", 1000, -800, std::nullopt}};
  for (const auto& s : shots) {
    pose.yaw_cdeg = s.yaw;
    pose.pitch_cdeg = s.pitch;
    snap->robots[1].hit_ms = s.hit_b;
    cam.render(f, 1000);
    const std::string path = dir + "/" + s.name + ".ppm";
    if (!write_ppm(path, f)) return 1;
    std::printf("wrote %s\n", path.c_str());
  }
  snap->robots[1].hit_ms.reset();
  // Health bars close up: b alone, ~2.2 m ahead, at full hp then at 1 hp.
  {
    auto solo = std::make_shared<WorldSnapshot>(*snap);
    solo->robots = {tank(me, -4.0, -4.0, 4500, 0, 0, col[0]), tank("b", -3.2, -2.0, -12000, 2500, 0, col[1])};
    solo->darts.clear();
    std::swap(*snap, *solo);
    pose = {};
    pose.yaw_cdeg = -2300;  // b is 23 deg left of our hull heading
    for (int hp : {3, 1}) {
      match->players[1].hp = hp;
      cam.render(f, 1000);
      const std::string path = dir + "/arena_hp" + std::to_string(hp) + ".ppm";
      if (!write_ppm(path, f)) return 1;
      std::printf("wrote %s\n", path.c_str());
    }
    std::swap(*snap, *solo);
    match->players[1].hp = 3;
  }
  const int frames = 90;
  const auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < frames; ++i) {
    pose.yaw_cdeg = static_cast<int16_t>(-4500 + i * 100);
    cam.render(f, i * 33);
  }
  const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  std::printf("arena render: %.1f fps (%.2f ms/frame) at %dx%d\n", frames / sec, 1000 * sec / frames, f.width,
              f.height);
  return 0;
}

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: %s <out_dir> [t_ms] [yaw_deg ...] | <out_dir> arena\n", argv[0]);
    return 2;
  }
  const std::string dir = argv[1];
  if (argc > 2 && std::string(argv[2]) == "arena") return dump_arena(dir);
  const int64_t t_ms = argc > 2 ? std::atoll(argv[2]) : 4000;
  std::vector<double> yaws;
  for (int i = 3; i < argc; ++i) yaws.push_back(std::atof(argv[i]));
  if (yaws.empty()) yaws = {-60, 0, 60};

  World world;
  TurretReading pose;
  OverlayInfo hud;
  hud.mode = "MANUAL";
  hud.armed = true;
  hud.ammo_left = 12;
  hud.has_lease = true;
  SimCamera cam(world, [&] { return pose; }, [&] { return hud; });
  VideoFrame f;
  for (double yaw : yaws) {
    pose.yaw_cdeg = static_cast<int16_t>(yaw * 100);
    cam.render(f, t_ms);
    char name[64];
    std::snprintf(name, sizeof name, "/yaw_%+04d.ppm", static_cast<int>(yaw));
    if (!write_ppm(dir + name, f)) {
      std::fprintf(stderr, "cannot write %s%s\n", dir.c_str(), name);
      return 1;
    }
    std::printf("wrote %s%s\n", dir.c_str(), name);
  }
  // One muzzle-flash frame, straight ahead.
  pose.yaw_cdeg = 0;
  hud.muzzle_flash = true;
  cam.render(f, t_ms);
  write_ppm(dir + "/flash.ppm", f);
  return 0;
}
