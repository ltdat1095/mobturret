#include "mobturret/sim/sim_camera.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>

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
    : world_(world), pose_(std::move(pose)), hud_(std::move(hud)), cfg_(cfg) {
  cfg_.width = std::max(2, cfg_.width & ~1);
  cfg_.height = std::max(2, cfg_.height & ~1);
  rgb_.resize(static_cast<size_t>(cfg_.width) * cfg_.height * 3);
}

void SimCamera::render(VideoFrame& out, int64_t now_ms) {
  const TurretReading pose = pose_ ? pose_() : TurretReading{};
  const OverlayInfo info = hud_ ? hud_() : OverlayInfo{};
  world_.update(now_ms);
  render_scene(pose.yaw_cdeg, pose.pitch_cdeg, now_ms);
  if (info.muzzle_flash) draw_muzzle_flash();
  draw_hud(pose, info);
  if (out.width != cfg_.width || out.height != cfg_.height ||
      out.i420.size() != static_cast<size_t>(cfg_.width) * cfg_.height * 3 / 2)
    out.allocate(cfg_.width, cfg_.height);
  out.pts_ms = now_ms;
  to_i420(out);
}

void SimCamera::render_scene(double yaw_cdeg, double pitch_cdeg, int64_t now_ms) {
  world_.target_poses(now_ms, poses_);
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
  const Vec3 o = world_.camera_position();
  const int n = static_cast<int>(poses_.size());

  const auto& boxes = world_.boxes();
  uint8_t* px = rgb_.data();
  for (int y = 0; y < h; ++y) {
    const double sy = (1.0 - (y + 0.5) * 2.0 / h) * ty;
    const Vec3 row = f + u * sy;
    for (int x = 0; x < w; ++x, px += 3) {
      const double sx = ((x + 0.5) * 2.0 / w - 1.0) * tx;
      const Vec3 d = normalize(row + r * sx);
      RayHit hit = world_.trace(o, d, poses_.data(), n);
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

void SimCamera::draw_hud(const TurretReading& pose, const OverlayInfo& info) {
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
  cv.dim(0, 0, std::max<int>(line1.size(), line2_len) * 6 * s + 2 * pad, 2 * lh + 2 * pad, 0.4);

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
