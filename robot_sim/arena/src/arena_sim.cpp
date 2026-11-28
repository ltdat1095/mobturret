#include "mobturret/arena/arena_sim.hpp"

#include <algorithm>
#include <cmath>

#include <nlohmann/json.hpp>

namespace mobturret::arena {
namespace {

using sim::DartShape;
using sim::TankShape;
using sim::Vec3;

constexpr double kPi = 3.14159265358979323846;
constexpr int kCollisionPasses = 4;

double rad_cdeg(double cdeg) { return cdeg / 100.0 * kPi / 180.0; }

double wrap_heading(double cdeg) {
  double h = std::fmod(cdeg, 36000.0);
  if (h > 18000) h -= 36000;
  if (h <= -18000) h += 36000;
  return h;
}

// Segment a + t (b - a), t in [0, 1], against an AABB: the entry t (0 if
// the segment starts inside), or nullopt.
std::optional<double> segment_aabb(const Vec3& a, const Vec3& b, const Vec3& mn, const Vec3& mx) {
  const double A[3] = {a.x, a.y, a.z};
  const double D[3] = {b.x - a.x, b.y - a.y, b.z - a.z};
  const double MN[3] = {mn.x, mn.y, mn.z};
  const double MX[3] = {mx.x, mx.y, mx.z};
  double t0 = 0, t1 = 1;
  for (int i = 0; i < 3; ++i) {
    if (std::fabs(D[i]) < 1e-12) {
      if (A[i] < MN[i] || A[i] > MX[i]) return std::nullopt;
      continue;
    }
    double ta = (MN[i] - A[i]) / D[i];
    double tb = (MX[i] - A[i]) / D[i];
    if (ta > tb) std::swap(ta, tb);
    t0 = std::max(t0, ta);
    t1 = std::min(t1, tb);
    if (t0 > t1) return std::nullopt;
  }
  return t0;
}

// World point -> frame of a box centred at (cx, 0, cz) rotated by heading
// (x = right, y = up, z = forward). Linear, so segment parameters carry over.
Vec3 to_local(const Vec3& p, double cx, double cz, double heading_cdeg) {
  const double h = rad_cdeg(heading_cdeg);
  const double dx = p.x - cx, dz = p.z - cz;
  return {dx * std::cos(h) - dz * std::sin(h), p.y, dx * std::sin(h) + dz * std::cos(h)};
}

// First t in [0, 1] where coordinate a + t (b - a) leaves [-lim, lim].
std::optional<double> leave_t(double a, double b, double lim) {
  if (b > lim) return a >= lim ? 0.0 : (lim - a) / (b - a);
  if (b < -lim) return a <= -lim ? 0.0 : (-lim - a) / (b - a);
  return std::nullopt;
}

}  // namespace

ArenaSim::ArenaSim(const sim::ArenaLayout& layout, ArenaConfig cfg)
    : layout_(layout), cfg_(cfg), spawn_owner_(layout.spawns.size()) {
  if (cfg_.substep_hz <= 0) cfg_.substep_hz = 120;
}

void ArenaSim::ensure_clock(int64_t now_ms) {
  if (clock_started_) return;
  clock_started_ = true;
  base_ms_ = now_ms;
  ticks_ = 0;
}

int64_t ArenaSim::sim_ms() const { return base_ms_ + ticks_ * 1000 / cfg_.substep_hz; }

InputResult ArenaSim::on_input(const std::string& robot_id, const sim::SimInput& in, int64_t now_ms) {
  ensure_clock(now_ms);
  auto it = tanks_.find(robot_id);
  if (it != tanks_.end()) {
    it->second.input = in;
    it->second.last_input_ms = now_ms;
    return InputResult::kUpdated;
  }
  size_t slot = spawn_owner_.size();
  for (size_t i = 0; i < spawn_owner_.size(); ++i) {
    if (!spawn_owner_[i]) {
      slot = i;
      break;
    }
  }
  if (slot == spawn_owner_.size()) return InputResult::kArenaFull;
  spawn_owner_[slot] = robot_id;
  Tank t;
  t.id = robot_id;
  t.spawn = slot;
  t.x = layout_.spawns[slot].x;
  t.z = layout_.spawns[slot].z;
  t.heading_cdeg = slot < layout_.spawn_headings_cdeg.size() ? layout_.spawn_headings_cdeg[slot] : 0.0;
  t.input = in;
  t.last_input_ms = now_ms;
  const auto& colours = sim::tank_colours();
  t.colour = colours[slot % colours.size()];
  tanks_.emplace(robot_id, std::move(t));
  return InputResult::kJoined;
}

bool ArenaSim::on_fire(const std::string& robot_id, const sim::SimFire& fire, int64_t now_ms) {
  ensure_clock(now_ms);
  auto it = tanks_.find(robot_id);
  if (it == tanks_.end()) return false;
  const Tank& t = it->second;
  const Vec3 aim = sim::aim_direction_world(sim::wrap_cdeg(t.heading_cdeg), t.input.yaw_cdeg, t.input.pitch_cdeg);
  const Vec3 pivot{t.x, TankShape::kPivotHeight, t.z};
  Dart d;
  d.id = next_dart_id_++;
  if (next_dart_id_ == 0) next_dart_id_ = 1;  // ids are >= 1 (schema)
  d.shooter = robot_id;
  d.shot_seq = fire.shot_seq;
  d.pos = pivot + aim * TankShape::kBarrelLength;
  d.vel = aim * DartShape::kSpeedMps;
  if (cfg_.inherit_hull_velocity) {
    const double h = rad_cdeg(t.heading_cdeg);
    const double v = t.input.throttle * TankShape::kMaxSpeedMps;
    d.vel = d.vel + Vec3{std::sin(h) * v, 0, std::cos(h) * v};
  }
  d.born_tick = ticks_;
  // The barrel itself: a muzzle pushed into a box / wall / tank is blocked there.
  if (sweep(d, pivot, d.pos)) return true;
  if (darts_.size() >= cfg_.max_darts && !darts_.empty()) darts_.erase(darts_.begin());
  darts_.push_back(std::move(d));
  return true;
}

void ArenaSim::step(int64_t now_ms) {
  ensure_clock(now_ms);
  const int64_t hz = cfg_.substep_hz;
  const int64_t elapsed = now_ms - base_ms_;
  if (elapsed < 0) return;  // clock went back: wait for it
  const int64_t target = elapsed * hz / 1000;  // last tick at or before now_ms
  if (target - ticks_ > cfg_.max_catch_up_ms * hz / 1000) ticks_ = target - cfg_.max_catch_up_ms * hz / 1000;
  while (ticks_ < target) {
    ++ticks_;
    substep(1.0 / hz);
  }
  remove_timed_out(now_ms);
}

void ArenaSim::substep(double dt_s) {
  move_tanks(dt_s);
  resolve_collisions();

  std::vector<Dart> alive;
  alive.reserve(darts_.size());
  for (auto& d : darts_) {
    if ((ticks_ - d.born_tick) * 1000 > DartShape::kLifetimeMs * cfg_.substep_hz) continue;
    const Vec3 from = d.pos;
    d.vel.y -= DartShape::kGravity * dt_s;  // semi-implicit Euler
    d.pos = d.pos + d.vel * dt_s;
    if (sweep(d, from, d.pos)) continue;
    alive.push_back(std::move(d));
  }
  darts_.swap(alive);
}

void ArenaSim::move_tanks(double dt_s) {
  for (auto& [id, t] : tanks_) {
    const double turn = std::clamp(t.input.turn, -1.0, 1.0);
    const double throttle = std::clamp(t.input.throttle, -1.0, 1.0);
    t.heading_cdeg = wrap_heading(t.heading_cdeg + turn * TankShape::kMaxTurnDegS * 100.0 * dt_s);
    const double h = rad_cdeg(t.heading_cdeg);
    const double v = throttle * TankShape::kMaxSpeedMps;
    t.x += std::sin(h) * v * dt_s;
    t.z += std::cos(h) * v * dt_s;
  }
}

void ArenaSim::resolve_collisions() {
  const double r = TankShape::kCollisionRadius;
  const double lim = layout_.half_size_m - r;
  std::vector<Tank*> ts;
  for (auto& [id, t] : tanks_) ts.push_back(&t);

  for (int pass = 0; pass < kCollisionPasses; ++pass) {
    // Tank vs tank: push both apart equally.
    for (size_t i = 0; i < ts.size(); ++i) {
      for (size_t j = i + 1; j < ts.size(); ++j) {
        double dx = ts[j]->x - ts[i]->x, dz = ts[j]->z - ts[i]->z;
        double d = std::sqrt(dx * dx + dz * dz);
        if (d >= 2 * r) continue;
        if (d < 1e-9) {
          dx = 1;
          dz = 0;
          d = 0;
        } else {
          dx /= d;
          dz /= d;
        }
        const double push = (2 * r - d) / 2;
        ts[i]->x -= dx * push;
        ts[i]->z -= dz * push;
        ts[j]->x += dx * push;
        ts[j]->z += dz * push;
      }
    }
    // Tank vs layout boxes: circle vs the box footprint.
    for (Tank* t : ts) {
      for (const auto& b : layout_.boxes) {
        const double cx = std::clamp(t->x, b.min.x, b.max.x);
        const double cz = std::clamp(t->z, b.min.z, b.max.z);
        const double dx = t->x - cx, dz = t->z - cz;
        const double d2 = dx * dx + dz * dz;
        if (d2 >= r * r) continue;
        if (d2 > 1e-18) {
          const double d = std::sqrt(d2);
          t->x += dx / d * (r - d);
          t->z += dz / d * (r - d);
        } else {  // centre inside the footprint: out through the nearest side
          const double pen[4] = {t->x - b.min.x, b.max.x - t->x, t->z - b.min.z, b.max.z - t->z};
          const int k = static_cast<int>(std::min_element(pen, pen + 4) - pen);
          if (k == 0) t->x = b.min.x - r;
          if (k == 1) t->x = b.max.x + r;
          if (k == 2) t->z = b.min.z - r;
          if (k == 3) t->z = b.max.z + r;
        }
      }
    }
    // Arena walls last, so a tank always ends up inside.
    for (Tank* t : ts) {
      t->x = std::clamp(t->x, -lim, lim);
      t->z = std::clamp(t->z, -lim, lim);
    }
  }
}

bool ArenaSim::sweep(const Dart& d, const Vec3& from, const Vec3& to) {
  const double rr = DartShape::kRadius;
  double best = 2.0;  // > 1 = nothing
  const Tank* target = nullptr;
  const char* zone = "HULL";

  // Floor (dart centre reaches its radius above y = 0).
  if (to.y <= rr) best = from.y <= rr ? 0.0 : (from.y - rr) / (from.y - to.y);
  // Walls (or leaving over them: the dart is gone either way).
  const double lim = layout_.half_size_m - rr;
  if (auto t = leave_t(from.x, to.x, lim)) best = std::min(best, *t);
  if (auto t = leave_t(from.z, to.z, lim)) best = std::min(best, *t);
  // Layout boxes.
  for (const auto& b : layout_.boxes) {
    if (auto t = segment_aabb(from, to, b.min - Vec3{rr, rr, rr}, b.max + Vec3{rr, rr, rr}))
      best = std::min(best, *t);
  }
  // Tanks: hull box, turret box on top (rotated by the turret yaw). The
  // shooter's own tank is never hit (self-hits are not reported).
  for (const auto& [id, t] : tanks_) {
    if (id == d.shooter) continue;
    const Vec3 a = to_local(from, t.x, t.z, t.heading_cdeg);
    const Vec3 b = to_local(to, t.x, t.z, t.heading_cdeg);
    const double hw = TankShape::kHullWidth / 2 + rr, hl = TankShape::kHullLength / 2 + rr;
    if (auto th = segment_aabb(a, b, {-hw, -rr, -hl}, {hw, TankShape::kHullHeight + rr, hl}); th && *th < best) {
      best = *th;
      target = &t;
      zone = "HULL";
    }
    const double turret_heading = t.heading_cdeg + t.input.yaw_cdeg;
    const Vec3 ta = to_local(from, t.x, t.z, turret_heading);
    const Vec3 tb = to_local(to, t.x, t.z, turret_heading);
    const double hs = TankShape::kTurretSize / 2 + rr;
    if (auto tt = segment_aabb(ta, tb, {-hs, TankShape::kHullHeight, -hs},
                               {hs, TankShape::kHullHeight + TankShape::kTurretHeight + rr, hs});
        tt && *tt < best) {
      best = *tt;
      target = &t;
      zone = "TURRET";
    }
  }

  if (best > 1.0) return false;
  if (target) {
    sim::RefereeHit h;
    h.ts_ms = sim_ms();
    h.shooter_robot_id = d.shooter;
    h.target_robot_id = target->id;
    h.shot_seq = d.shot_seq;
    h.zone = zone;
    tanks_.at(target->id).hit_ms = h.ts_ms;
    hits_.push_back(std::move(h));
  }
  return true;
}

void ArenaSim::remove_timed_out(int64_t now_ms) {
  for (auto it = tanks_.begin(); it != tanks_.end();) {
    if (now_ms - it->second.last_input_ms > cfg_.input_timeout_ms) {
      spawn_owner_[it->second.spawn].reset();
      removed_.push_back(it->first);
      it = tanks_.erase(it);
    } else {
      ++it;
    }
  }
}

bool ArenaSim::place(const std::string& robot_id, double x_m, double z_m, double heading_cdeg) {
  auto it = tanks_.find(robot_id);
  if (it == tanks_.end()) return false;
  it->second.x = x_m;
  it->second.z = z_m;
  it->second.heading_cdeg = wrap_heading(heading_cdeg);
  return true;
}

sim::WorldSnapshot ArenaSim::snapshot(int64_t now_ms) const {
  sim::WorldSnapshot w;
  w.ts_ms = now_ms;
  w.layout = layout_.name;
  for (const auto& [id, t] : tanks_) {
    sim::TankState s;
    s.robot_id = id;
    s.x_m = t.x;
    s.z_m = t.z;
    s.heading_cdeg = sim::wrap_cdeg(t.heading_cdeg);
    s.yaw_cdeg = t.input.yaw_cdeg;
    s.pitch_cdeg = t.input.pitch_cdeg;
    s.colour = t.colour;
    s.hit_ms = t.hit_ms;
    w.robots.push_back(std::move(s));
  }
  for (const auto& d : darts_) w.darts.push_back({d.id, d.pos.x, d.pos.y, d.pos.z});
  return w;
}

std::vector<Pose> ArenaSim::poses() const {
  std::vector<Pose> out;
  for (const auto& [id, t] : tanks_) out.push_back({id, t.x, t.z, sim::wrap_cdeg(t.heading_cdeg)});
  return out;
}

std::vector<sim::RefereeHit> ArenaSim::take_hits() {
  std::vector<sim::RefereeHit> out;
  out.swap(hits_);
  return out;
}

std::vector<std::string> ArenaSim::take_removed() {
  std::vector<std::string> out;
  out.swap(removed_);
  return out;
}

bool is_robot_id(const std::string& s) {
  if (s.size() != 36) return false;
  for (size_t i = 0; i < s.size(); ++i) {
    const char c = s[i];
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (c != '-') return false;
    } else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
      return false;
    }
  }
  return true;
}

std::string encode_poses(int64_t ts_ms, const std::vector<Pose>& poses) {
  nlohmann::json robots = nlohmann::json::array();
  for (const auto& p : poses)
    robots.push_back({{"robot_id", p.robot_id}, {"x_m", p.x_m}, {"z_m", p.z_m}, {"heading_cdeg", p.heading_cdeg}});
  return nlohmann::json{{"v", 1}, {"ts_ms", ts_ms}, {"robots", robots}}.dump();
}

}  // namespace mobturret::arena
