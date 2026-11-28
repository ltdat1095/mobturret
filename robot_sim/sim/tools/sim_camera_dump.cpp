// Eyeball tool: renders the sim camera at a few yaw angles and writes
// each frame as a binary PPM (I420 -> RGB, BT.601 limited range).
//   sim_camera_dump <out_dir> [t_ms] [yaw_deg ...]   (default yaws -60 0 60)
#include <algorithm>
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

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: %s <out_dir> [t_ms] [yaw_deg ...]\n", argv[0]);
    return 2;
  }
  const std::string dir = argv[1];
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
