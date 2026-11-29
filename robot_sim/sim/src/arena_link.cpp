#include "mobturret/sim/arena_link.hpp"

#include <algorithm>
#include <cmath>

namespace mobturret::sim {

ArenaLink::ArenaLink(std::string robot_id, Publish publish, Clock unix_now_ms, ArenaLinkConfig cfg)
    : robot_id_(std::move(robot_id)), publish_(std::move(publish)), now_ms_(std::move(unix_now_ms)), cfg_(cfg) {}

bool ArenaLink::on_world(const std::string& payload) {
  auto w = decode_world(payload);
  if (!w) return false;
  auto snap = std::make_shared<const WorldSnapshot>(std::move(*w));
  std::lock_guard<std::mutex> lk(m_);
  world_ = std::move(snap);
  world_rx_ms_ = now_ms_();
  return true;
}

bool ArenaLink::on_match(const std::string& payload) {
  auto m = decode_match_state(payload);
  if (!m) return false;
  auto snap = std::make_shared<const MatchState>(std::move(*m));
  std::lock_guard<std::mutex> lk(m_);
  match_ = std::move(snap);
  return true;
}

std::shared_ptr<const MatchState> ArenaLink::match() const {
  std::lock_guard<std::mutex> lk(m_);
  return match_;
}

std::shared_ptr<const WorldSnapshot> ArenaLink::latest(bool* fresh) const {
  std::lock_guard<std::mutex> lk(m_);
  if (fresh) *fresh = world_ && now_ms_() - world_rx_ms_ <= cfg_.stale_ms;
  return world_;
}

std::optional<TankState> ArenaLink::own() const {
  bool fresh = false;
  auto w = latest(&fresh);
  if (!w || !fresh) return std::nullopt;
  if (const TankState* t = w->find(robot_id_)) return *t;
  return std::nullopt;
}

bool ArenaLink::tick(double throttle, double turn, int16_t yaw_cdeg, int16_t pitch_cdeg) {
  const int64_t now = now_ms_();
  if (last_input_ms_ != 0 && now - last_input_ms_ < cfg_.input_period_ms) return false;
  auto clamp1 = [](double v) { return std::isfinite(v) ? std::clamp(v, -1.0, 1.0) : 0.0; };
  SimInput in;
  in.ts_ms = now;
  in.throttle = clamp1(throttle);
  in.turn = clamp1(turn);
  in.yaw_cdeg = yaw_cdeg;
  in.pitch_cdeg = pitch_cdeg;
  last_input_ms_ = now;
  // QoS 0: a lost input is superseded 33 ms later.
  return publish_(sim_input_topic(robot_id_), encode(in), 0, false);
}

bool ArenaLink::on_fired(uint32_t shot_seq) {
  SimFire f;
  f.ts_ms = now_ms_();
  f.shot_seq = shot_seq;
  return publish_(sim_fire_topic(robot_id_), encode(f), 1, false);
}

}  // namespace mobturret::sim
