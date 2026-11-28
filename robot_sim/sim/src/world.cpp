#include "mobturret/sim/world.hpp"

#include <algorithm>
#include <limits>

namespace mobturret::sim {
namespace {

constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr double kEps = 1e-6;
constexpr double kPi = 3.14159265358979323846;

double cdeg_to_rad(double cdeg) { return cdeg / 100.0 * kPi / 180.0; }

// Ray vs capsule (segment pa-pb, radius r), unit ray. Returns t or -1.
// Closed form after Inigo Quilez; general axis so a target could tilt.
double capsule_hit(Vec3 ro, Vec3 rd, Vec3 pa, Vec3 pb, double r) {
  const Vec3 ba = pb - pa, oa = ro - pa;
  const double baba = dot(ba, ba), bard = dot(ba, rd), baoa = dot(ba, oa);
  const double rdoa = dot(rd, oa), oaoa = dot(oa, oa);
  const double a = baba - bard * bard;
  double b = baba * rdoa - baoa * bard;
  double c = baba * oaoa - baoa * baoa - r * r * baba;
  double h = b * b - a * c;
  if (h < 0) return -1;
  if (a > kEps) {
    const double t = (-b - std::sqrt(h)) / a;
    const double y = baoa + t * bard;
    if (y > 0 && y < baba) return t > 0 ? t : -1;
  }
  // End caps.
  const double y = baoa + ((a > kEps) ? (-b - std::sqrt(h)) / a : 0) * bard;
  const Vec3 oc = (y <= 0) ? oa : ro - pb;
  b = dot(rd, oc);
  c = dot(oc, oc) - r * r;
  h = b * b - c;
  if (h <= 0) return -1;
  const double t = -b - std::sqrt(h);
  return t > 0 ? t : -1;
}

double sphere_hit(Vec3 ro, Vec3 rd, Vec3 c, double r) {
  const Vec3 oc = ro - c;
  const double b = dot(oc, rd);
  const double h = b * b - (dot(oc, oc) - r * r);
  if (h < 0) return -1;
  const double t = -b - std::sqrt(h);
  return t > 0 ? t : -1;
}

}  // namespace

World::World() {
  // Static props: crates and pillars, placed so some targets pass
  // behind them (occlusion matters for hit_test).
  boxes_ = {
      {{-3.5, 0.0, 4.5}, {-2.5, 1.0, 5.5}, {150, 105, 60}},   // crate, near left
      {{2.7, 0.0, 9.7}, {3.3, 3.0, 10.3}, {130, 130, 135}},   // pillar
      {{-8.0, 0.0, 11.5}, {-6.8, 1.3, 13.5}, {120, 85, 50}},  // long crate, left
      {{6.0, 0.0, 16.5}, {8.0, 2.0, 18.0}, {90, 110, 80}},    // container, far right
      {{-1.5, 0.0, 17.0}, {-0.9, 2.5, 17.6}, {140, 140, 150}},// far pillar
  };
  // Targets: {a, b, speed, phase, colour}. Target 0 crosses straight
  // ahead (x = 0 at t = 4 s), 2 passes behind the pillar, 3 walks the
  // right flank close to the camera.
  auto add = [this](Vec3 a, Vec3 b, double v, double ph, Rgb c) {
    Target t;
    t.a = a;
    t.b = b;
    t.speed_mps = v;
    t.phase_s = ph;
    t.color = c;
    targets_.push_back(t);
  };
  add({-4, 0, 8}, {4, 0, 8}, 1.0, 0.0, {240, 120, 20});   // orange
  add({-6, 0, 6}, {-6, 0, 16}, 0.8, 0.0, {220, 40, 180});  // magenta
  add({2, 0, 14}, {8, 0, 14}, 1.2, 0.0, {30, 200, 220});   // cyan
  add({6.5, 0, 3}, {6.5, 0, 10}, 0.7, 0.0, {130, 60, 220}); // purple
}

void World::finalize(Target& tg, int64_t now_ms) {
  if (tg.frozen && now_ms >= tg.frozen_until) {
    tg.paused_ms += tg.frozen_until - tg.frozen_since;
    tg.frozen = false;
  }
}

// Walking clock: wall time minus time spent frozen by hits.
double World::walk_ms(const Target& tg, int64_t now_ms) {
  int64_t paused = tg.paused_ms;
  if (tg.frozen) {
    if (now_ms < tg.frozen_until) return static_cast<double>(tg.frozen_since - paused);
    paused += tg.frozen_until - tg.frozen_since;
  }
  return static_cast<double>(now_ms - paused);
}

Vec3 World::path_position(const Target& tg, double t_ms) {
  const Vec3 ab = tg.b - tg.a;
  const double len = std::sqrt(dot(ab, ab));
  if (len <= 0) return tg.a;
  const double s = std::fmod((t_ms / 1000.0 + tg.phase_s) * tg.speed_mps, 2 * len);
  const double u = (s < 0 ? s + 2 * len : s);
  const double along = u < len ? u : 2 * len - u;  // ping-pong
  return tg.a + ab * (along / len);
}

bool World::flashing_locked(int i, int64_t now_ms) const {
  const Target& tg = targets_[i];
  return tg.frozen && now_ms < tg.frozen_until;
}

void World::update(int64_t now_ms) {
  std::lock_guard<std::mutex> lk(m_);
  for (auto& tg : targets_) finalize(tg, now_ms);
}

void World::mark_hit(int target, int64_t now_ms) {
  std::lock_guard<std::mutex> lk(m_);
  if (target < 0 || target >= static_cast<int>(targets_.size())) return;
  Target& tg = targets_[target];
  finalize(tg, now_ms);
  if (!tg.frozen) {
    tg.frozen = true;
    tg.frozen_since = now_ms;
  }
  tg.frozen_until = now_ms + kHitFeedbackMs;
}

Vec3 World::target_position(int target, int64_t now_ms) const {
  std::lock_guard<std::mutex> lk(m_);
  if (target < 0 || target >= static_cast<int>(targets_.size())) return {};
  const Target& tg = targets_[target];
  return path_position(tg, walk_ms(tg, now_ms));
}

bool World::target_hit_active(int target, int64_t now_ms) const {
  std::lock_guard<std::mutex> lk(m_);
  if (target < 0 || target >= static_cast<int>(targets_.size())) return false;
  return flashing_locked(target, now_ms);
}

void World::target_poses(int64_t now_ms, std::vector<TargetPose>& out) const {
  std::lock_guard<std::mutex> lk(m_);
  out.resize(targets_.size());
  for (size_t i = 0; i < targets_.size(); ++i) {
    const Target& tg = targets_[i];
    out[i].base = path_position(tg, walk_ms(tg, now_ms));
    out[i].color = tg.color;
    out[i].flashing = flashing_locked(static_cast<int>(i), now_ms);
  }
}

Vec3 World::aim_direction(double yaw_cdeg, double pitch_cdeg) {
  const double y = cdeg_to_rad(yaw_cdeg), p = cdeg_to_rad(pitch_cdeg);
  return {std::sin(y) * std::cos(p), std::sin(p), std::cos(y) * std::cos(p)};
}

std::pair<double, double> World::aim_at(Vec3 p) const {
  const Vec3 v = p - camera_;
  const double yaw = std::atan2(v.x, v.z);
  const double pitch = std::atan2(v.y, std::hypot(v.x, v.z));
  return {yaw * 180.0 / kPi * 100.0, pitch * 180.0 / kPi * 100.0};
}

std::optional<int> World::hit_test(double yaw_cdeg, double pitch_cdeg, int64_t now_ms) const {
  std::vector<TargetPose> poses;
  target_poses(now_ms, poses);
  const RayHit h = trace(camera_, aim_direction(yaw_cdeg, pitch_cdeg), poses.data(),
                         static_cast<int>(poses.size()));
  if (h.kind == HitKind::kBody || h.kind == HitKind::kHead) return h.index;
  return std::nullopt;
}

RayHit World::trace(Vec3 o, Vec3 d, const TargetPose* targets, int n_targets) const {
  RayHit best;
  double tbest = kInf;

  // Floor (y = 0).
  if (d.y < -kEps) {
    const double t = -o.y / d.y;
    if (t > 0 && t < tbest) {
      tbest = t;
      best.kind = HitKind::kFloor;
      best.normal = {0, 1, 0};
    }
  }
  // Walls: we are inside the room, so at most one x wall and one z wall
  // can be in front; walls stop at kWallHeight (sky above).
  auto wall = [&](double t, int idx, Vec3 n) {
    if (t <= 0 || t >= tbest) return;
    const double y = o.y + t * d.y;
    if (y < 0 || y > kWallHeight) return;
    tbest = t;
    best.kind = HitKind::kWall;
    best.index = idx;
    best.normal = n;
  };
  if (d.x > kEps) wall((kHalfSize - o.x) / d.x, 1, {-1, 0, 0});
  if (d.x < -kEps) wall((-kHalfSize - o.x) / d.x, 3, {1, 0, 0});
  if (d.z > kEps) wall((kRoomDepth - o.z) / d.z, 0, {0, 0, -1});
  if (d.z < -kEps) wall((0.0 - o.z) / d.z, 2, {0, 0, 1});

  // Boxes (slab test; we are never inside one).
  const double inv[3] = {1.0 / d.x, 1.0 / d.y, 1.0 / d.z};
  const double org[3] = {o.x, o.y, o.z};
  for (size_t i = 0; i < boxes_.size(); ++i) {
    const Box& bx = boxes_[i];
    const double mn[3] = {bx.min.x, bx.min.y, bx.min.z};
    const double mx[3] = {bx.max.x, bx.max.y, bx.max.z};
    double tn = -kInf, tf = kInf;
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
    if (tn > tf || tf <= 0 || tn <= 0 || tn >= tbest) continue;
    tbest = tn;
    best.kind = HitKind::kBox;
    best.index = static_cast<int>(i);
    const double dk = axis == 0 ? d.x : axis == 1 ? d.y : d.z;
    const double s = dk > 0 ? -1.0 : 1.0;
    best.normal = {axis == 0 ? s : 0, axis == 1 ? s : 0, axis == 2 ? s : 0};
  }

  // Targets: bounding-sphere reject first (cheap), then head + body.
  for (int i = 0; i < n_targets; ++i) {
    const Vec3 b = targets[i].base;
    const Vec3 centre{b.x, 0.9, b.z};
    const Vec3 oc = o - centre;
    const double bb = dot(oc, d);
    const double hh = bb * bb - (dot(oc, oc) - 0.95 * 0.95);
    if (hh < 0 || -bb - std::sqrt(hh) >= tbest) continue;

    const Vec3 head{b.x, kHeadY, b.z};
    double t = sphere_hit(o, d, head, kHeadRadius);
    if (t > 0 && t < tbest) {
      tbest = t;
      best.kind = HitKind::kHead;
      best.index = i;
      best.normal = normalize((o + d * t) - head);
    }
    const Vec3 pa{b.x, kBodyBottom, b.z}, pb{b.x, kBodyTop, b.z};
    t = capsule_hit(o, d, pa, pb, kBodyRadius);
    if (t > 0 && t < tbest) {
      tbest = t;
      best.kind = HitKind::kBody;
      best.index = i;
      const Vec3 p = o + d * t;
      const double y = std::clamp(p.y, kBodyBottom, kBodyTop);
      best.normal = normalize(p - Vec3{b.x, y, b.z});
    }
  }

  if (best.kind == HitKind::kSky) {
    best.t = kInf;
    return best;
  }
  best.t = tbest;
  best.point = o + d * tbest;
  return best;
}

}  // namespace mobturret::sim
