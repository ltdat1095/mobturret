#include "mobturret/sim/sim_camera.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>

namespace mobturret::sim {
namespace {

constexpr double kPi = 3.14159265358979323846;

// ---- 5x7 bitmap font ------------------------------------------------------
// Rows top to bottom, '#' = set. Lower case is drawn as upper case;
// unknown characters as '?'.
struct GlyphDef {
  char c;
  const char* rows[7];
};
const GlyphDef kGlyphs[] = {
    {'0', {" ### ", "#   #", "#  ##", "# # #", "##  #", "#   #", " ### "}},
    {'1', {"  #  ", " ##  ", "  #  ", "  #  ", "  #  ", "  #  ", " ### "}},
    {'2', {" ### ", "#   #", "    #", "   # ", "  #  ", " #   ", "#####"}},
    {'3', {"#####", "   # ", "  #  ", "   # ", "    #", "#   #", " ### "}},
    {'4', {"   # ", "  ## ", " # # ", "#  # ", "#####", "   # ", "   # "}},
    {'5', {"#####", "#    ", "#### ", "    #", "    #", "#   #", " ### "}},
    {'6', {"  ## ", " #   ", "#    ", "#### ", "#   #", "#   #", " ### "}},
    {'7', {"#####", "    #", "   # ", "  #  ", " #   ", " #   ", " #   "}},
    {'8', {" ### ", "#   #", "#   #", " ### ", "#   #", "#   #", " ### "}},
    {'9', {" ### ", "#   #", "#   #", " ####", "    #", "   # ", " ##  "}},
    {'A', {" ### ", "#   #", "#   #", "#####", "#   #", "#   #", "#   #"}},
    {'B', {"#### ", "#   #", "#   #", "#### ", "#   #", "#   #", "#### "}},
    {'C', {" ### ", "#   #", "#    ", "#    ", "#    ", "#   #", " ### "}},
    {'D', {"#### ", "#   #", "#   #", "#   #", "#   #", "#   #", "#### "}},
    {'E', {"#####", "#    ", "#    ", "#### ", "#    ", "#    ", "#####"}},
    {'F', {"#####", "#    ", "#    ", "#### ", "#    ", "#    ", "#    "}},
    {'G', {" ### ", "#   #", "#    ", "# ###", "#   #", "#   #", " ####"}},
    {'H', {"#   #", "#   #", "#   #", "#####", "#   #", "#   #", "#   #"}},
    {'I', {" ### ", "  #  ", "  #  ", "  #  ", "  #  ", "  #  ", " ### "}},
    {'J', {"  ###", "   # ", "   # ", "   # ", "   # ", "#  # ", " ##  "}},
    {'K', {"#   #", "#  # ", "# #  ", "##   ", "# #  ", "#  # ", "#   #"}},
    {'L', {"#    ", "#    ", "#    ", "#    ", "#    ", "#    ", "#####"}},
    {'M', {"#   #", "## ##", "# # #", "# # #", "#   #", "#   #", "#   #"}},
    {'N', {"#   #", "#   #", "##  #", "# # #", "#  ##", "#   #", "#   #"}},
    {'O', {" ### ", "#   #", "#   #", "#   #", "#   #", "#   #", " ### "}},
    {'P', {"#### ", "#   #", "#   #", "#### ", "#    ", "#    ", "#    "}},
    {'Q', {" ### ", "#   #", "#   #", "#   #", "# # #", "#  # ", " ## #"}},
    {'R', {"#### ", "#   #", "#   #", "#### ", "# #  ", "#  # ", "#   #"}},
    {'S', {" ####", "#    ", "#    ", " ### ", "    #", "    #", "#### "}},
    {'T', {"#####", "  #  ", "  #  ", "  #  ", "  #  ", "  #  ", "  #  "}},
    {'U', {"#   #", "#   #", "#   #", "#   #", "#   #", "#   #", " ### "}},
    {'V', {"#   #", "#   #", "#   #", "#   #", "#   #", " # # ", "  #  "}},
    {'W', {"#   #", "#   #", "#   #", "# # #", "# # #", "# # #", " # # "}},
    {'X', {"#   #", "#   #", " # # ", "  #  ", " # # ", "#   #", "#   #"}},
    {'Y', {"#   #", "#   #", " # # ", "  #  ", "  #  ", "  #  ", "  #  "}},
    {'Z', {"#####", "    #", "   # ", "  #  ", " #   ", "#    ", "#####"}},
    {' ', {"     ", "     ", "     ", "     ", "     ", "     ", "     "}},
    {'+', {"     ", "  #  ", "  #  ", "#####", "  #  ", "  #  ", "     "}},
    {'-', {"     ", "     ", "     ", "#####", "     ", "     ", "     "}},
    {'.', {"     ", "     ", "     ", "     ", "     ", " ##  ", " ##  "}},
    {':', {"     ", " ##  ", " ##  ", "     ", " ##  ", " ##  ", "     "}},
    {'/', {"     ", "    #", "   # ", "  #  ", " #   ", "#    ", "     "}},
    {'%', {"##   ", "##  #", "   # ", "  #  ", " #   ", "#  ##", "   ##"}},
    {'=', {"     ", "     ", "#####", "     ", "#####", "     ", "     "}},
    {'|', {"  #  ", "  #  ", "  #  ", "  #  ", "  #  ", "  #  ", "  #  "}},
    {'*', {"  #  ", "  #  ", "#####", " ### ", " # # ", "#   #", "     "}},
    {'?', {" ### ", "#   #", "    #", "   # ", "  #  ", "     ", "  #  "}},
};

// Glyph rows as 5-bit masks (bit 4 = leftmost), indexed by ASCII.
const std::array<std::array<uint8_t, 7>, 128>& font() {
  static const auto table = [] {
    std::array<std::array<uint8_t, 7>, 128> t{};
    std::array<bool, 128> have{};
    for (const auto& g : kGlyphs) {
      for (int r = 0; r < 7; ++r) {
        uint8_t m = 0;
        for (int c = 0; c < 5; ++c)
          if (g.rows[r][c] == '#') m |= static_cast<uint8_t>(1u << (4 - c));
        t[static_cast<unsigned char>(g.c)][r] = m;
      }
      have[static_cast<unsigned char>(g.c)] = true;
    }
    for (int c = 0; c < 128; ++c) {
      if (have[c]) continue;
      if (c >= 'a' && c <= 'z') t[c] = t[c - 'a' + 'A'];
      else t[c] = t['?'];
    }
    return t;
  }();
  return table;
}

// ---- shading ----------------------------------------------------------------
const Vec3 kLight = normalize({0.45, 0.8, -0.35});
constexpr double kFogDensity = 0.018;  // per metre
const Rgb kHorizon{205, 222, 238};
const Rgb kZenith{70, 120, 200};
// Walls N, E, S, W: distinct hues so the view direction is obvious.
const Rgb kWallColors[4] = {{190, 55, 45}, {45, 85, 195}, {205, 180, 50}, {55, 160, 65}};
const Rgb kSkin{235, 190, 150};

inline Rgb scale(Rgb c, double s) {
  auto f = [s](uint8_t v) { return static_cast<uint8_t>(std::clamp(v * s, 0.0, 255.0)); };
  return {f(c.r), f(c.g), f(c.b)};
}
inline Rgb mix(Rgb a, Rgb b, double t) {  // t = weight of b
  auto f = [t](uint8_t x, uint8_t y) { return static_cast<uint8_t>(x + (y - x) * t); };
  return {f(a.r, b.r), f(a.g, b.g), f(a.b, b.b)};
}

Rgb sky(const Vec3& d) {
  const double t = std::clamp(d.y * 2.2, 0.0, 1.0);
  return mix(kHorizon, kZenith, std::sqrt(t));
}

Rgb shade(const RayHit& h, const Vec3& d, const std::vector<TargetPose>& poses,
          int64_t now_ms) {
  if (h.kind == HitKind::kSky) return sky(d);
  Rgb base;
  const Vec3& p = h.point;
  switch (h.kind) {
    case HitKind::kFloor: {
      // 1 m checker; the pattern makes rotation obvious.
      const bool odd = ((static_cast<int>(std::floor(p.x)) + static_cast<int>(std::floor(p.z))) & 1) != 0;
      base = odd ? Rgb{150, 150, 138} : Rgb{98, 104, 96};
      break;
    }
    case HitKind::kWall: {
      base = kWallColors[h.index];
      // Panel seams every 2 m and a rail at 1.5 m: depth / motion cues.
      const double u = (h.index == 0 || h.index == 2) ? p.x : p.z;
      const double fu = u / 2.0 - std::floor(u / 2.0);
      if (fu < 0.02 || std::fabs(p.y - 1.5) < 0.03 || p.y > World::kWallHeight - 0.15)
        base = scale(base, 0.55);
      break;
    }
    case HitKind::kBox:  // coloured by the caller (needs World::boxes())
      base = {140, 140, 140};
      break;
    case HitKind::kBody:
    case HitKind::kHead: {
      const TargetPose& tp = poses[h.index];
      if (h.kind == HitKind::kHead) base = kSkin;
      else if (p.y < 0.78) base = scale(tp.color, 0.45);  // trousers
      else base = tp.color;
      if (tp.flashing) base = ((now_ms / 100) & 1) ? Rgb{255, 255, 255} : Rgb{255, 30, 30};
      break;
    }
    case HitKind::kSky:
      break;
  }
  const double lam = 0.5 + 0.5 * std::max(0.0, dot(h.normal, kLight));
  const Rgb lit = scale(base, lam);
  const double fog = 1.0 - std::exp(-h.t * kFogDensity);
  return mix(lit, kHorizon, fog);
}

}  // namespace

SimCamera::SimCamera(World& world, std::function<TurretReading()> pose,
                     std::function<OverlayInfo()> hud, SimCameraConfig cfg)
    : world_(&world), pose_(std::move(pose)), hud_(std::move(hud)), cfg_(cfg) {
  cfg_.width = std::max(2, cfg_.width & ~1);
  cfg_.height = std::max(2, cfg_.height & ~1);
  rgb_.resize(static_cast<size_t>(cfg_.width) * cfg_.height * 3);
}

SimCamera::SimCamera(std::function<ArenaView()> arena, std::function<TurretReading()> pose,
                     std::function<OverlayInfo()> hud, SimCameraConfig cfg)
    : arena_(std::move(arena)), pose_(std::move(pose)), hud_(std::move(hud)), cfg_(cfg) {
  cfg_.width = std::max(2, cfg_.width & ~1);
  cfg_.height = std::max(2, cfg_.height & ~1);
  rgb_.resize(static_cast<size_t>(cfg_.width) * cfg_.height * 3);
}

void SimCamera::render(VideoFrame& out, int64_t now_ms) {
  const TurretReading pose = pose_ ? pose_() : TurretReading{};
  const OverlayInfo info = hud_ ? hud_() : OverlayInfo{};
  const char* banner = nullptr;
  if (world_) {
    world_->update(now_ms);
    render_scene(pose.yaw_cdeg, pose.pitch_cdeg, now_ms);
  } else {
    const ArenaView view = arena_ ? arena_() : ArenaView{};
    if (!render_arena(view, pose)) banner = view.world ? "NOT IN ARENA" : "WAITING FOR ARENA";
  }
  if (info.muzzle_flash) draw_muzzle_flash();
  draw_hud(pose, info, banner);
  if (out.width != cfg_.width || out.height != cfg_.height ||
      out.i420.size() != static_cast<size_t>(cfg_.width) * cfg_.height * 3 / 2)
    out.allocate(cfg_.width, cfg_.height);
  out.pts_ms = now_ms;
  to_i420(out);
}

void SimCamera::render_scene(double yaw_cdeg, double pitch_cdeg, int64_t now_ms) {
  world_->target_poses(now_ms, poses_);
  const int w = cfg_.width, h = cfg_.height;
  const double yaw = yaw_cdeg / 100.0 * kPi / 180.0;
  const double pitch = pitch_cdeg / 100.0 * kPi / 180.0;
  // Camera basis; forward is exactly World::aim_direction so the centre
  // pixel is the hit_test ray.
  const Vec3 f = World::aim_direction(yaw_cdeg, pitch_cdeg);
  const Vec3 r{std::cos(yaw), 0, -std::sin(yaw)};
  const Vec3 u{-std::sin(yaw) * std::sin(pitch), std::cos(pitch), -std::cos(yaw) * std::sin(pitch)};
  const double tx = std::tan(cfg_.hfov_deg * 0.5 * kPi / 180.0);
  const double ty = tx * h / w;
  const Vec3 o = world_->camera_position();
  const int n = static_cast<int>(poses_.size());

  const auto& boxes = world_->boxes();
  uint8_t* px = rgb_.data();
  for (int y = 0; y < h; ++y) {
    const double sy = (1.0 - (y + 0.5) * 2.0 / h) * ty;
    const Vec3 row = f + u * sy;
    for (int x = 0; x < w; ++x, px += 3) {
      const double sx = ((x + 0.5) * 2.0 / w - 1.0) * tx;
      const Vec3 d = normalize(row + r * sx);
      RayHit hit = world_->trace(o, d, poses_.data(), n);
      Rgb c;
      if (hit.kind == HitKind::kBox) {  // box colour by index; shade() only knows the kind
        const Rgb base = boxes[hit.index].color;
        const double lam = 0.5 + 0.5 * std::max(0.0, dot(hit.normal, kLight));
        const double fog = 1.0 - std::exp(-hit.t * kFogDensity);
        c = mix(scale(base, lam), kHorizon, fog);
      } else {
        c = shade(hit, d, poses_, now_ms);
      }
      px[0] = c.r;
      px[1] = c.g;
      px[2] = c.b;
    }
  }
}

namespace {

struct Canvas {
  uint8_t* rgb;
  int w, h;
  void put(int x, int y, Rgb c) {
    if (x < 0 || y < 0 || x >= w || y >= h) return;
    uint8_t* p = rgb + (static_cast<size_t>(y) * w + x) * 3;
    p[0] = c.r;
    p[1] = c.g;
    p[2] = c.b;
  }
  void rect(int x0, int y0, int x1, int y1, Rgb c) {
    for (int y = y0; y < y1; ++y)
      for (int x = x0; x < x1; ++x) put(x, y, c);
  }
  // Darken a rectangle (text backdrop) instead of hiding the scene.
  void dim(int x0, int y0, int x1, int y1, double s) {
    x0 = std::max(0, x0), y0 = std::max(0, y0), x1 = std::min(w, x1), y1 = std::min(h, y1);
    for (int y = y0; y < y1; ++y)
      for (int x = x0; x < x1; ++x) {
        uint8_t* p = rgb + (static_cast<size_t>(y) * w + x) * 3;
        for (int k = 0; k < 3; ++k) p[k] = static_cast<uint8_t>(p[k] * s);
      }
  }
  // Returns the x after the text.
  int text(int x, int y, const std::string& s, Rgb c, int scale) {
    const auto& f = font();
    for (char ch : s) {
      const auto& g = f[static_cast<unsigned char>(ch) & 0x7f];
      for (int r = 0; r < 7; ++r)
        for (int col = 0; col < 5; ++col)
          if (g[r] & (1u << (4 - col)))
            rect(x + col * scale, y + r * scale, x + (col + 1) * scale, y + (r + 1) * scale, c);
      x += 6 * scale;
    }
    return x;
  }
};

}  // namespace

// ---- arena scene ------------------------------------------------------------
namespace {

// Oriented box: centre, unit axes (right, up, forward), half extents.
struct Obb {
  Vec3 c;
  Vec3 ax[3];
  double h[3];
  Rgb color;
  bool emissive = false;
};

// Ray vs oriented box (slab test in the box frame). t of the entry point
// (> 0) or -1; `n` = outward normal of the entry face.
double obb_hit(const Vec3& o, const Vec3& d, const Obb& b, Vec3& n) {
  const Vec3 oc = o - b.c;
  double tn = -1e30, tf = 1e30;
  int axis = 0;
  double sign = 1;
  for (int k = 0; k < 3; ++k) {
    const double e = dot(b.ax[k], oc), f = dot(b.ax[k], d);
    if (std::fabs(f) < 1e-12) {
      if (std::fabs(e) > b.h[k]) return -1;
      continue;
    }
    double t0 = (-b.h[k] - e) / f, t1 = (b.h[k] - e) / f;
    double s = -1;  // entering through the -axis face
    if (t0 > t1) {
      std::swap(t0, t1);
      s = 1;
    }
    if (t0 > tn) {
      tn = t0;
      axis = k;
      sign = s;
    }
    if (t1 < tf) tf = t1;
    if (tn > tf || tf <= 0) return -1;
  }
  if (tn <= 0) return -1;  // inside (never for other tanks)
  n = b.ax[axis] * sign;
  return tn;
}

struct TankDraw {
  Vec3 centre;  // bounding sphere
  double r2;
  Obb parts[3];  // hull, turret, barrel
};

struct DartDraw {
  Vec3 c;
};

constexpr int kRenderThreads = 3;  // arena render bands (incl. the calling thread)
constexpr double kDartDrawRadius = 0.045;  // a little larger than the dart: visible at 10 m
const Rgb kDartColor{255, 235, 70};

double rad_of(double cdeg) { return cdeg / 100.0 * kPi / 180.0; }

void tank_parts(const TankState& t, int64_t snap_ts, bool dead, TankDraw& out) {
  using S = TankShape;
  const double hd = rad_of(t.heading_cdeg);
  const double a = rad_of(static_cast<double>(t.heading_cdeg) + t.yaw_cdeg);
  const double p = rad_of(t.pitch_cdeg);
  const Vec3 up{0, 1, 0};
  Rgb col = t.colour;
  // Hit feedback: hull + turret blink white / red, unlit, for 600 ms.
  const bool flash = t.hit_ms && snap_ts - *t.hit_ms >= 0 && snap_ts - *t.hit_ms < 600;
  if (flash) col = (((snap_ts - *t.hit_ms) / 100) & 1) ? Rgb{255, 40, 30} : Rgb{255, 255, 255};
  else if (dead) col = scale(col, 0.3);  // knocked out (arena/match alive = false)
  out.centre = {t.x_m, 0.25, t.z_m};
  out.r2 = 0.6 * 0.6;
  // Hull.
  Obb& hull = out.parts[0];
  hull.c = {t.x_m, S::kHullHeight / 2, t.z_m};
  hull.ax[0] = {std::cos(hd), 0, -std::sin(hd)};
  hull.ax[1] = up;
  hull.ax[2] = {std::sin(hd), 0, std::cos(hd)};
  hull.h[0] = S::kHullWidth / 2;
  hull.h[1] = S::kHullHeight / 2;
  hull.h[2] = S::kHullLength / 2;
  hull.color = flash ? col : scale(col, 0.7);
  hull.emissive = flash;
  // Turret (yawed).
  Obb& tur = out.parts[1];
  tur.c = {t.x_m, S::kHullHeight + S::kTurretHeight / 2, t.z_m};
  tur.ax[0] = {std::cos(a), 0, -std::sin(a)};
  tur.ax[1] = up;
  tur.ax[2] = {std::sin(a), 0, std::cos(a)};
  tur.h[0] = tur.h[2] = S::kTurretSize / 2;
  tur.h[1] = S::kTurretHeight / 2;
  tur.color = col;
  tur.emissive = flash;
  // Barrel (yawed + pitched), from the pivot along the aim.
  Obb& bar = out.parts[2];
  const Vec3 f = aim_direction_world(t.heading_cdeg, t.yaw_cdeg, t.pitch_cdeg);
  bar.c = pivot_position(t) + f * (S::kBarrelLength / 2);
  bar.ax[0] = {std::cos(a), 0, -std::sin(a)};
  bar.ax[1] = {-std::sin(a) * std::sin(p), std::cos(p), -std::cos(a) * std::sin(p)};
  bar.ax[2] = f;
  bar.h[0] = bar.h[1] = 0.025;
  bar.h[2] = S::kBarrelLength / 2;
  bar.color = dead ? Rgb{25, 25, 28} : Rgb{55, 55, 60};
}

// Health bar colour by fraction, as the app's HpBar (match_hud.dart).
Rgb hp_colour(double frac) {
  if (frac > 0.6) return {0, 230, 118};   // greenAccent.shade400
  if (frac > 0.3) return {255, 193, 7};   // amber
  return {255, 82, 82};                   // redAccent
}

constexpr int kMinVisiblePixels = 8;   // tank pixels in the frame for a health bar
constexpr double kBarAboveTurretM = 0.25;
constexpr double kBarWidthM = 0.5;

}  // namespace

bool SimCamera::render_arena(const ArenaView& view, const TurretReading& pose) {
  const ArenaLayout& L = default_arena();
  const WorldSnapshot* snap = view.world.get();
  const TankState* own = snap ? snap->find(view.own_id) : nullptr;
  TankState me;
  if (own) {
    me = *own;
  } else {  // until arena_sim places us: spawn 0
    me.x_m = L.spawns[0].x;
    me.z_m = L.spawns[0].z;
    me.heading_cdeg = static_cast<int32_t>(L.spawn_headings_cdeg[0]);
  }

  // Other tanks and darts, per frame.
  const MatchState* match = view.match.get();
  own_score_.reset();
  if (match)
    if (const MatchPlayer* mp = match->find(view.own_id)) own_score_ = mp->score;
  std::vector<TankDraw> tanks;
  std::vector<const TankState*> tank_src;
  std::vector<const MatchPlayer*> tank_player;  // nullptr = no scoreboard entry
  std::vector<DartDraw> darts;
  if (snap) {
    for (const auto& t : snap->robots) {
      if (t.robot_id == view.own_id) continue;
      const MatchPlayer* mp = match ? match->find(t.robot_id) : nullptr;
      tanks.emplace_back();
      tank_parts(t, snap->ts_ms, mp && !mp->alive, tanks.back());
      tank_src.push_back(&t);
      tank_player.push_back(mp);
    }
    for (const auto& d : snap->darts) darts.push_back({{d.x_m, d.y_m, d.z_m}});
  }

  const int w = cfg_.width, h = cfg_.height;
  const double a = rad_of(static_cast<double>(me.heading_cdeg) + pose.yaw_cdeg);
  const double p = rad_of(pose.pitch_cdeg);
  const Vec3 f = aim_direction_world(me.heading_cdeg, pose.yaw_cdeg, pose.pitch_cdeg);
  const Vec3 r{std::cos(a), 0, -std::sin(a)};
  const Vec3 u{-std::sin(a) * std::sin(p), std::cos(p), -std::cos(a) * std::sin(p)};
  const double tx = std::tan(cfg_.hfov_deg * 0.5 * kPi / 180.0);
  const double ty = tx * h / w;
  const Vec3 o = pivot_position(me);
  const double half = L.half_size_m, wall_h = L.wall_height_m;
  const int nb = static_cast<int>(L.boxes.size());

  // Pure per-pixel function of the frame inputs: rows are rendered in bands
  // on a few threads (same image, more headroom for 30 fps on a busy host).
  // Per band: pixels where each other tank is the nearest surface (= it is
  // visible, not hidden by cover): gates its health bar.
  const int nt = static_cast<int>(tanks.size());
  const int bands = std::clamp(static_cast<int>(std::thread::hardware_concurrency()), 1, kRenderThreads);
  std::vector<int> visible(static_cast<size_t>(bands) * std::max(1, nt), 0);
  auto rows = [&](int band, int y_begin, int y_end) {
    int* vis = visible.data() + static_cast<size_t>(band) * std::max(1, nt);
    uint8_t* px = rgb_.data() + static_cast<size_t>(y_begin) * w * 3;
    for (int y = y_begin; y < y_end; ++y) {
      const double sy = (1.0 - (y + 0.5) * 2.0 / h) * ty;
      const Vec3 row = f + u * sy;
      for (int x = 0; x < w; ++x, px += 3) {
        const double sx = ((x + 0.5) * 2.0 / w - 1.0) * tx;
        const Vec3 d = normalize(row + r * sx);
        double tb = 1e30;
        Vec3 n{0, 1, 0};
        Rgb base;
        bool hit = false, emissive = false, floor = false;
        int wall = -1;
        int who = -1;  // index into tanks when one is the nearest hit
        // Floor.
        if (d.y < -1e-9) {
          tb = -o.y / d.y;
          hit = floor = true;
        }
        // Walls (we are inside; at most one x and one z wall ahead).
        auto try_wall = [&](double t, int idx, Vec3 wn) {
          if (t <= 0 || t >= tb) return;
          const double wy = o.y + t * d.y;
          if (wy < 0 || wy > wall_h) return;
          tb = t;
          n = wn;
          hit = true;
          floor = false;
          wall = idx;
        };
        if (d.x > 1e-9) try_wall((half - o.x) / d.x, 1, {-1, 0, 0});
        if (d.x < -1e-9) try_wall((-half - o.x) / d.x, 3, {1, 0, 0});
        if (d.z > 1e-9) try_wall((half - o.z) / d.z, 0, {0, 0, -1});
        if (d.z < -1e-9) try_wall((-half - o.z) / d.z, 2, {0, 0, 1});
        // Static boxes (axis aligned slab test).
        const double inv[3] = {1.0 / d.x, 1.0 / d.y, 1.0 / d.z};
        const double org[3] = {o.x, o.y, o.z};
        for (int i = 0; i < nb; ++i) {
          const Box& bx = L.boxes[i];
          const double mn[3] = {bx.min.x, bx.min.y, bx.min.z};
          const double mx[3] = {bx.max.x, bx.max.y, bx.max.z};
          double tn = -1e30, tf = 1e30;
          int axis = 0;
          for (int k = 0; k < 3; ++k) {
            double t0 = (mn[k] - org[k]) * inv[k], t1 = (mx[k] - org[k]) * inv[k];
            if (t0 > t1) std::swap(t0, t1);
            if (t0 > tn) {
              tn = t0;
              axis = k;
            }
            tf = std::min(tf, t1);
          }
          if (tn > tf || tf <= 0 || tn <= 0 || tn >= tb) continue;
          tb = tn;
          const double dk = axis == 0 ? d.x : axis == 1 ? d.y : d.z;
          const double sg = dk > 0 ? -1.0 : 1.0;
          n = {axis == 0 ? sg : 0, axis == 1 ? sg : 0, axis == 2 ? sg : 0};
          base = bx.color;
          hit = true;
          emissive = false;
          floor = false;
          wall = -1;
        }
        // Other tanks: bounding sphere, then hull / turret / barrel.
        for (int ti = 0; ti < nt; ++ti) {
          const TankDraw& tk = tanks[ti];
          const Vec3 oc = o - tk.centre;
          const double bb = dot(oc, d);
          const double hh = bb * bb - (dot(oc, oc) - tk.r2);
          if (hh < 0 || -bb - std::sqrt(hh) >= tb) continue;
          for (const auto& part : tk.parts) {
            Vec3 pn;
            const double t = obb_hit(o, d, part, pn);
            if (t > 0 && t < tb) {
              tb = t;
              n = pn;
              base = part.color;
              hit = true;
              emissive = part.emissive;
              floor = false;
              wall = -1;
              who = ti;
            }
          }
        }
        // Darts: small bright spheres, unlit.
        for (const auto& dt : darts) {
          const Vec3 oc = o - dt.c;
          const double bb = dot(oc, d);
          const double hh = bb * bb - (dot(oc, oc) - kDartDrawRadius * kDartDrawRadius);
          if (hh < 0) continue;
          const double t = -bb - std::sqrt(hh);
          if (t > 0 && t < tb) {
            tb = t;
            base = kDartColor;
            hit = emissive = true;
            floor = false;
            wall = -1;
            who = -1;
          }
        }
        if (who >= 0) ++vis[who];

        Rgb c;
        if (!hit) {
          c = sky(d);
        } else if (emissive) {
          c = base;
        } else {
          const Vec3 pt = o + d * tb;
          if (floor) {
            const bool odd = ((static_cast<int>(std::floor(pt.x)) + static_cast<int>(std::floor(pt.z))) & 1) != 0;
            base = odd ? Rgb{150, 150, 138} : Rgb{98, 104, 96};
          } else if (wall >= 0) {
            base = kWallColors[wall];
            const double wu = (wall == 0 || wall == 2) ? pt.x : pt.z;
            const double fu = wu - std::floor(wu);  // seams every 1 m
            if (fu < 0.015 || pt.y > wall_h - 0.06) base = scale(base, 0.55);
          }
          const double lam = 0.5 + 0.5 * std::max(0.0, dot(n, kLight));
          const double fog = 1.0 - std::exp(-tb * kFogDensity);
          c = mix(scale(base, lam), kHorizon, fog);
        }
        px[0] = c.r;
        px[1] = c.g;
        px[2] = c.b;
      }
    }
  };
  std::vector<std::thread> helpers;
  for (int i = 1; i < bands; ++i) helpers.emplace_back(rows, i, h * i / bands, h * (i + 1) / bands);
  rows(0, 0, h / bands);
  for (auto& t : helpers) t.join();

  // Health bars: a screen-space billboard ~0.25 m above each visible other
  // tank's turret top, for the tanks that have a scoreboard entry.
  for (int ti = 0; ti < nt; ++ti) {
    if (!tank_player[ti]) continue;
    int px_count = 0;
    for (int b = 0; b < bands; ++b) px_count += visible[static_cast<size_t>(b) * nt + ti];
    if (px_count < kMinVisiblePixels) continue;  // off screen or behind cover
    const TankState& t = *tank_src[ti];
    const Vec3 anchor{t.x_m, TankShape::kHullHeight + TankShape::kTurretHeight + kBarAboveTurretM, t.z_m};
    const Vec3 v = anchor - o;
    const double zc = dot(v, f);
    if (zc < 0.2) continue;  // behind / at the camera
    // Inverse of the per-pixel ray: d = f + u * sy + r * sx.
    const double sx = (dot(v, r) / zc / tx + 1.0) * w / 2.0;
    const double sy = (1.0 - dot(v, u) / zc / ty) * h / 2.0;
    draw_health_bar(sx, sy, zc, *tank_player[ti]);
  }
  return own != nullptr;
}

void SimCamera::draw_health_bar(double sx, double sy, double dist_m, const MatchPlayer& p) {
  Canvas cv{rgb_.data(), cfg_.width, cfg_.height};
  const double tx = std::tan(cfg_.hfov_deg * 0.5 * kPi / 180.0);
  const int bw = std::clamp(static_cast<int>(std::lround(kBarWidthM / dist_m / tx * cfg_.width / 2.0)), 28, 96);
  const int bh = std::clamp(bw / 8, 5, 10);
  const int x0 = static_cast<int>(std::lround(sx)) - bw / 2;
  const int y1 = static_cast<int>(std::lround(sy));  // bar bottom at the anchor
  const int y0 = y1 - bh;
  if (x0 + bw < 0 || x0 >= cfg_.width || y1 < 0 || y0 - 12 >= cfg_.height) return;
  const Rgb black{0, 0, 0}, white{240, 240, 240};
  const int ns = bw >= 64 ? 2 : 1;  // name font scale (legible after H.264 when close)
  int label_y = y0 - 9 * ns;       // name sits above the bar (or above "OUT")
  if (!p.alive) {
    const int s = bw >= 60 ? 2 : 1;
    const std::string out = "OUT";
    const int tw = static_cast<int>(out.size()) * 6 * s - s;
    const int ty0 = y1 - 7 * s;
    cv.dim(x0 + bw / 2 - tw / 2 - 2, ty0 - 2, x0 + bw / 2 + tw / 2 + 2, y1 + 2, 0.35);
    cv.text(x0 + bw / 2 - tw / 2, ty0, out, Rgb{255, 82, 82}, s);
    label_y = ty0 - 2 - 9 * ns;
  } else {
    const int total = std::max(1, std::max(p.hp, p.hp_max));
    const double frac = std::clamp(static_cast<double>(p.hp) / total, 0.0, 1.0);
    const Rgb fill = hp_colour(frac);
    const Rgb empty{45, 45, 48};
    cv.rect(x0 - 1, y0 - 1, x0 + bw + 1, y1 + 1, black);  // dark outline
    if (total <= 12) {  // one segment per hp point, 1 px gaps
      const int inner = bw - (total - 1);
      for (int i = 0; i < total; ++i) {
        const int a = x0 + i + inner * i / total, b = x0 + i + inner * (i + 1) / total;
        cv.rect(a, y0, b, y1, i < p.hp ? fill : empty);
      }
    } else {
      const int split = x0 + static_cast<int>(std::lround(bw * frac));
      cv.rect(x0, y0, split, y1, fill);
      cv.rect(split, y0, x0 + bw, y1, empty);
    }
  }
  if (!p.name.empty()) {
    std::string name = p.name.substr(0, 12);
    const int tw = static_cast<int>(name.size()) * 6 * ns - ns;
    const int nx = x0 + bw / 2 - tw / 2;
    cv.text(nx + 1, label_y + 1, name, black, ns);  // shadow
    cv.text(nx, label_y, name, white, ns);
  }
}

void SimCamera::draw_hud(const TurretReading& pose, const OverlayInfo& info, const char* banner) {
  Canvas cv{rgb_.data(), cfg_.width, cfg_.height};
  const int w = cfg_.width, h = cfg_.height;
  const int s = h >= 300 ? 2 : 1;  // font scale: legible after H.264 at 360p

  // Crosshair: gap in the middle so the aim point stays visible; dark
  // outline for contrast on any background. Red when armed.
  const Rgb ch = info.armed ? Rgb{255, 50, 40} : Rgb{60, 255, 90};
  const Rgb outline{0, 0, 0};
  const int cx = w / 2, cy = h / 2, gap = 5, len = 16;
  auto arms = [&](int t, Rgb c) {
    cv.rect(cx - gap - len - t, cy - 1 - t, cx - gap + t, cy + 1 + t, c);
    cv.rect(cx + gap - t, cy - 1 - t, cx + gap + len + t, cy + 1 + t, c);
    cv.rect(cx - 1 - t, cy - gap - len - t, cx + 1 + t, cy - gap + t, c);
    cv.rect(cx - 1 - t, cy + gap - t, cx + 1 + t, cy + gap + len + t, c);
  };
  arms(1, outline);
  arms(0, ch);
  cv.rect(cx - 1, cy - 1, cx + 1, cy + 1, ch);

  // Two status lines, top left.
  char buf[64];
  std::snprintf(buf, sizeof buf, "YAW %+6.1f  PITCH %+5.1f", pose.yaw_cdeg / 100.0,
                pose.pitch_cdeg / 100.0);
  const std::string line1 = buf;
  const std::string ammo =
      info.ammo_left ? std::to_string(*info.ammo_left) : std::string("--");
  const int lh = 9 * s;
  const int pad = 4;
  const int line2_len = static_cast<int>(info.mode.size() + 40);
  // Third line (arena): HP and match phase, when the edge set them.
  std::string hp_txt, phase_txt;
  if (info.hp) hp_txt = "HP " + std::to_string(*info.hp) + "  ";
  if (info.match_phase) phase_txt = *info.match_phase;
  std::string score_txt;  // arena/match (display only)
  if (own_score_) score_txt = "  * " + std::to_string(*own_score_);
  const bool line3 = !hp_txt.empty() || !phase_txt.empty() || !score_txt.empty();
  const int lines = line3 ? 3 : 2;
  cv.dim(0, 0, std::max<int>(line1.size(), line2_len) * 6 * s + 2 * pad, lines * lh + 2 * pad, 0.4);

  const Rgb white{240, 240, 240}, grey{170, 170, 170};
  cv.text(pad, pad, line1, white, s);
  int x = pad;
  const int y2 = pad + lh;
  x = cv.text(x, y2, info.mode, info.mode == "SAFE" ? Rgb{255, 210, 60} : Rgb{90, 220, 255}, s);
  x = cv.text(x, y2, "  ", white, s);
  x = cv.text(x, y2, info.armed ? "ARMED" : "DISARMED", info.armed ? Rgb{255, 60, 50} : grey, s);
  x = cv.text(x, y2, "  AMMO " + ammo, white, s);
  x = cv.text(x, y2, "  LEASE ", white, s);
  cv.text(x, y2, info.has_lease ? "YES" : "NO", info.has_lease ? Rgb{80, 240, 100} : grey, s);
  if (line3) {
    const int y3 = pad + 2 * lh;
    x = cv.text(pad, y3, hp_txt, info.hp && *info.hp == 0 ? Rgb{255, 60, 50} : white, s);
    x = cv.text(x, y3, phase_txt, phase_txt == "LIVE" ? Rgb{80, 240, 100} : Rgb{255, 210, 60}, s);
    if (!score_txt.empty()) cv.text(x, y3, score_txt, Rgb{255, 215, 80}, s);
  }
  if (banner) {
    const std::string b = banner;
    const int bw = static_cast<int>(b.size()) * 6 * s;
    const int by = h - 9 * s - 2 * pad;
    cv.dim(w / 2 - bw / 2 - pad, by - pad, w / 2 + bw / 2 + pad, by + 7 * s + pad, 0.4);
    cv.text(w / 2 - bw / 2, by, b, Rgb{255, 210, 60}, s);
  }
}

void SimCamera::draw_muzzle_flash() {
  // Additive yellow-white starburst from the barrel (bottom centre), plus
  // a slight whole-frame brighten.
  const int w = cfg_.width, h = cfg_.height;
  const double cx = w / 2.0, cy = h * 0.95, rad = h * 0.45;
  uint8_t* p = rgb_.data();
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x, p += 3) {
      const double dx = x - cx, dy = y - cy;
      const double dist = std::sqrt(dx * dx + dy * dy) / rad;
      double k = 0.12;
      if (dist < 1.0) {
        const double star = 0.65 + 0.35 * std::cos(8.0 * std::atan2(dy, dx));
        k += (1.0 - dist) * (1.0 - dist) * star * 1.6;
      }
      p[0] = static_cast<uint8_t>(std::min(255.0, p[0] + 255 * k));
      p[1] = static_cast<uint8_t>(std::min(255.0, p[1] + 215 * k));
      p[2] = static_cast<uint8_t>(std::min(255.0, p[2] + 110 * k));
    }
  }
}

void SimCamera::to_i420(VideoFrame& out) const {
  // BT.601 limited range: what H.264 encoders / browsers assume by default.
  const int w = cfg_.width, h = cfg_.height;
  uint8_t* Y = out.y();
  uint8_t* U = out.u();
  uint8_t* V = out.v();
  const uint8_t* src = rgb_.data();
  for (int i = 0; i < w * h; ++i) {
    const int r = src[3 * i], g = src[3 * i + 1], b = src[3 * i + 2];
    Y[i] = static_cast<uint8_t>(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16);
  }
  const int cw = w / 2;
  for (int cy = 0; cy < h / 2; ++cy) {
    for (int cx = 0; cx < cw; ++cx) {
      int r = 0, g = 0, b = 0;
      for (int k = 0; k < 4; ++k) {
        const uint8_t* q = src + ((static_cast<size_t>(2 * cy + (k >> 1)) * w) + 2 * cx + (k & 1)) * 3;
        r += q[0];
        g += q[1];
        b += q[2];
      }
      r >>= 2, g >>= 2, b >>= 2;
      U[cy * cw + cx] = static_cast<uint8_t>(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128);
      V[cy * cw + cx] = static_cast<uint8_t>(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128);
    }
  }
}

}  // namespace mobturret::sim
