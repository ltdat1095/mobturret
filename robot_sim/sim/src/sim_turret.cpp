#include "mobturret/sim/sim_turret.hpp"

#include <algorithm>
#include <cmath>

namespace mobturret::sim {
namespace {

double step_toward(double cur, double goal, double max_step) {
  const double d = goal - cur;
  if (std::fabs(d) <= max_step) return goal;
  return cur + (d > 0 ? max_step : -max_step);
}

// centi-degrees -> raw SCSCL position (4096 units per turn, 2048 = centre).
uint16_t to_pos(double cdeg) {
  const double pos = 2048.0 + cdeg * 4096.0 / 36000.0;
  return static_cast<uint16_t>(std::clamp(std::lround(pos), 0L, 4095L));
}

}  // namespace

SimTurret::SimTurret(SimConfig cfg, std::function<int64_t()> now_ms)
    : cfg_(cfg), now_ms_(std::move(now_ms)), last_ms_(now_ms_()),
      batt_mv_(cfg.batt_full_mv), temp_c_(cfg.ambient_c + cfg.idle_rise_c) {}

void SimTurret::advance_locked() {
  const int64_t now = now_ms_();
  const double dt = std::max<int64_t>(0, now - last_ms_) / 1000.0;
  last_ms_ = now;
  if (dt == 0) return;

  const double max_step = cfg_.slew_cdeg_s * dt;
  const bool yaw_free = !stall_ && !servo_faults_.count(kYawServo);
  const bool pitch_free = !stall_ && !servo_faults_.count(kPitchServo);
  const double y0 = yaw_, p0 = pitch_;
  if (yaw_free) yaw_ = step_toward(yaw_, yaw_goal_, max_step);
  if (pitch_free) pitch_ = step_toward(pitch_, pitch_goal_, max_step);
  moving_ = yaw_ != y0 || pitch_ != p0;

  batt_mv_ = std::max<double>(cfg_.batt_empty_mv, batt_mv_ - cfg_.drain_mv_per_s * dt);

  const double target_c = cfg_.ambient_c + (moving_ ? cfg_.moving_rise_c : cfg_.idle_rise_c);
  temp_c_ += (target_c - temp_c_) * (1.0 - std::exp(-dt / cfg_.thermal_tau_s));
}

void SimTurret::home_locked() {
  yaw_goal_ = std::clamp<double>(0, cfg_.yaw_min, cfg_.yaw_max);
  pitch_goal_ = std::clamp<double>(0, cfg_.pitch_min, cfg_.pitch_max);
}

void SimTurret::set_mode(Mode m) {
  std::lock_guard<std::mutex> lk(m_);
  advance_locked();
  estopped_ = false;  // a new mode clears e-stop (IPC.md)
  if (m == Mode::SAFE) home_locked();
}

void SimTurret::set_target(int16_t yaw_cdeg, int16_t pitch_cdeg) {
  std::lock_guard<std::mutex> lk(m_);
  advance_locked();
  if (estopped_) return;
  yaw_goal_ = std::clamp<int16_t>(yaw_cdeg, cfg_.yaw_min, cfg_.yaw_max);
  pitch_goal_ = std::clamp<int16_t>(pitch_cdeg, cfg_.pitch_min, cfg_.pitch_max);
}

bool SimTurret::fire(uint16_t /*duration_ms*/) {
  std::lock_guard<std::mutex> lk(m_);
  advance_locked();
  const int64_t now = now_ms_();
  if (estopped_) return false;
  if (last_fire_ms_ && now - *last_fire_ms_ < static_cast<int64_t>(cfg_.hw_cooldown_ms)) return false;
  last_fire_ms_ = now;
  ++shots_;
  return true;
}

void SimTurret::emergency_stop() {
  std::lock_guard<std::mutex> lk(m_);
  advance_locked();
  estopped_ = true;
  home_locked();
}

TurretReading SimTurret::read() {
  std::lock_guard<std::mutex> lk(m_);
  advance_locked();
  TurretReading r;
  r.yaw_cdeg = static_cast<int16_t>(std::lround(yaw_));
  r.pitch_cdeg = static_cast<int16_t>(std::lround(pitch_));
  r.batt_mv = static_cast<uint16_t>(std::lround(batt_mv_));
  if (battery_low_) r.batt_mv = std::min(r.batt_mv, cfg_.batt_low_inject_mv);
  r.temp_c = static_cast<int8_t>(std::lround(temp_c_));
  if (overtemp_) r.temp_c = std::max(r.temp_c, cfg_.overtemp_inject_c);

  if (r.batt_mv < cfg_.batt_low_mv) r.fault_flags |= fault::BATTERY_LOW;
  if (r.temp_c >= cfg_.overtemp_c) r.fault_flags |= fault::OVERTEMP;
  if (!servo_faults_.empty()) r.fault_flags |= fault::SERVO_FAULT;
  if (stall_) r.fault_flags |= fault::STALL;

  const int16_t load = moving_ ? 120 : 10;
  r.servos.push_back({kYawServo, to_pos(yaw_), load, r.temp_c, servo_faults_.count(kYawServo) > 0});
  r.servos.push_back({kPitchServo, to_pos(pitch_), load, r.temp_c, servo_faults_.count(kPitchServo) > 0});
  for (uint8_t id : servo_faults_)
    if (id != kYawServo && id != kPitchServo) r.servos.push_back({id, 2048, 0, r.temp_c, true});
  return r;
}

void SimTurret::inject_battery_low(bool on) { std::lock_guard<std::mutex> lk(m_); battery_low_ = on; }
void SimTurret::inject_overtemp(bool on) { std::lock_guard<std::mutex> lk(m_); overtemp_ = on; }
void SimTurret::inject_stall(bool on) {
  std::lock_guard<std::mutex> lk(m_);
  advance_locked();
  stall_ = on;
}
void SimTurret::inject_servo_fault(uint8_t id, bool on) {
  std::lock_guard<std::mutex> lk(m_);
  advance_locked();
  if (on) servo_faults_.insert(id); else servo_faults_.erase(id);
}
void SimTurret::clear_faults() {
  std::lock_guard<std::mutex> lk(m_);
  advance_locked();
  battery_low_ = overtemp_ = stall_ = false;
  servo_faults_.clear();
}

uint32_t SimTurret::shots_fired() const { std::lock_guard<std::mutex> lk(m_); return shots_; }

}  // namespace mobturret::sim
