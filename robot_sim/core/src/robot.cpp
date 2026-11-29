#include "mobturret/robot.hpp"

#include <spdlog/spdlog.h>

namespace mobturret {
namespace {

struct FaultInfo {
  uint32_t bit;
  const char* code;
  const char* severity;
};
constexpr FaultInfo kFaults[] = {
    {fault::BATTERY_LOW, "BATTERY_LOW", "WARN"},
    {fault::OVERTEMP, "OVERTEMP", "CRITICAL"},
    {fault::SERVO_FAULT, "SERVO_FAULT", "CRITICAL"},
    {fault::STALL, "STALL", "CRITICAL"},
};

std::string fault_detail(uint32_t bit, const TurretReading& r) {
  if (bit == fault::BATTERY_LOW) return std::to_string(r.batt_mv) + " mV";
  if (bit == fault::OVERTEMP) return std::to_string(r.temp_c) + " C";
  if (bit == fault::SERVO_FAULT) {
    std::string ids;
    for (const auto& s : r.servos)
      if (s.fault) ids += (ids.empty() ? "" : ",") + std::to_string(s.id);
    return ids.empty() ? "servo fault" : "servo " + ids;
  }
  if (bit == fault::STALL) return "motion stalled";
  return "";
}

}  // namespace

Robot::Robot(RobotConfig cfg, TurretBackend& backend, Publish publish, Clock now_ms)
    : cfg_(std::move(cfg)),
      backend_(backend),
      publish_(std::move(publish)),
      now_ms_(std::move(now_ms)),
      rules_(cfg_.initial_ammo),
      telemetry_(cfg_.telemetry_hz) {
  backend_.set_mode(rules_.mode());
  reading_ = backend_.read();
}

void Robot::on_connected() {
  std::lock_guard<std::mutex> lk(m_);
  publish_reported_locked(true);
}

void Robot::on_desired(const std::string& payload) {
  std::lock_guard<std::mutex> lk(m_);
  switch (desired_.offer(payload)) {
    case DesiredState::Result::STALE:
      spdlog::debug("desired ignored: version <= {}", desired_.version_applied());
      return;
    case DesiredState::Result::REJECTED:
      spdlog::warn("desired rejected: {}", *desired_.rejection());
      break;
    case DesiredState::Result::APPLIED: {
      const Desired& d = *desired_.applied();
      rules_.apply(d);
      backend_.set_mode(rules_.mode());
      const double hz = d.config.telemetry_hz.value_or(cfg_.telemetry_hz);
      if (hz != telemetry_.hz()) telemetry_.set_hz(hz);
      spdlog::info("desired v{} applied: mode={} armed={}", d.version, to_string(d.mode), d.armed);
      break;
    }
  }
  publish_reported_locked(true);
}

Robot::FireResult Robot::fire(uint16_t duration_ms) {
  std::lock_guard<std::mutex> lk(m_);
  const int64_t now = now_ms_();
  FireEvent e;
  e.shot_seq = ++shot_seq_;
  e.refused = rules_.check_fire(now);
  if (!e.refused) {
    if (backend_.fire(duration_ms))
      rules_.record_shot(now);
    else
      e.refused = RefuseReason::COOLDOWN;  // hardware (M33) cooldown is the only backend refusal
  }
  reading_ = backend_.read();
  e.yaw_cdeg = reading_.yaw_cdeg;
  e.pitch_cdeg = reading_.pitch_cdeg;
  e.duration_ms = duration_ms;
  e.ammo_left = rules_.ammo_left();
  if (!publish_("evt/fire", fire_payload(e, unix_ms()).dump(), 1, false))
    spdlog::warn("evt/fire shot_seq={} not sent (offline)", e.shot_seq);
  publish_reported_locked(false);
  return {e.shot_seq, e.refused};
}

bool Robot::target(int16_t yaw_cdeg, int16_t pitch_cdeg) {
  std::lock_guard<std::mutex> lk(m_);
  if (!rules_.target_allowed()) return false;
  backend_.set_target(yaw_cdeg, pitch_cdeg);
  return true;
}

Robot::Snapshot Robot::snapshot() {
  std::lock_guard<std::mutex> lk(m_);
  reading_ = backend_.read();
  return {rules_.mode(),
          rules_.armed(),
          rules_.ammo_left(),
          rules_.cooldown_remaining_ms(now_ms_()),
          reading_.yaw_cdeg,
          reading_.pitch_cdeg,
          rules_.hp(),
          rules_.match_phase(),
          rules_.drive_allowed()};
}

bool Robot::rate(double yaw, double pitch) {
  std::lock_guard<std::mutex> lk(m_);
  if (!rules_.target_allowed()) {
    backend_.set_rate(0, 0);
    return false;
  }
  backend_.set_rate(yaw, pitch);
  return true;
}

bool Robot::rate_capable() const { return backend_.supports_rate(); }

bool Robot::drive_allowed() {
  std::lock_guard<std::mutex> lk(m_);
  return rules_.drive_allowed();
}

void Robot::set_lease_gate(std::function<bool()> gate) {
  std::lock_guard<std::mutex> lk(m_);
  rules_.set_lease_gate(std::move(gate));
}

void Robot::force_safe(const std::string& why) {
  std::lock_guard<std::mutex> lk(m_);
  rules_.force_safe();
  backend_.set_mode(rules_.mode());
  spdlog::warn("SAFE forced: {}", why);
  publish_reported_locked(true);
}

void Robot::estop() {
  std::lock_guard<std::mutex> lk(m_);
  rules_.estop();
  backend_.emergency_stop();
  spdlog::warn("EMERGENCY STOP latched (cleared by the next applied desired version)");
  publish_reported_locked(false);
}

void Robot::tick() {
  std::lock_guard<std::mutex> lk(m_);
  const int64_t now = now_ms_();
  reading_ = backend_.read();

  // evt/alert once when a fault starts. A bit is marked alerted only once
  // the alert reached the broker, so a fault that starts offline is still
  // alerted after reconnect.
  alerted_flags_ &= reading_.fault_flags;
  for (const auto& f : kFaults) {
    if (!(reading_.fault_flags & f.bit) || (alerted_flags_ & f.bit)) continue;
    const auto j = alert_payload(f.code, f.severity, fault_detail(f.bit, reading_), unix_ms());
    if (publish_("evt/alert", j.dump(), 1, false)) {
      alerted_flags_ |= f.bit;
      spdlog::warn("alert {}: {}", f.code, fault_detail(f.bit, reading_));
    }
  }

  if (telemetry_.due(now)) publish_("telemetry", TelemetryPub::build(reading_, unix_ms()).dump(), 0, false);

  publish_reported_locked(false);
}

std::vector<ErrorEntry> Robot::errors_locked() const {
  std::vector<ErrorEntry> out;
  for (const auto& f : kFaults)
    if (reading_.fault_flags & f.bit) out.push_back({f.code, fault_detail(f.bit, reading_), std::nullopt});
  if (desired_.rejection())
    out.push_back({"DESIRED_REJECTED", *desired_.rejection(), desired_.rejected_version()});
  return out;
}

void Robot::publish_reported_locked(bool force) {
  const int64_t now = now_ms_();
  ReportedFields f;
  f.version_applied = desired_.version_applied();
  f.mode = rules_.mode();
  f.armed = rules_.armed();
  f.ammo_left = rules_.ammo_left();
  f.cooldown_remaining_ms = rules_.cooldown_remaining_ms(now);
  f.errors = errors_locked();
  f.firmware_version = cfg_.firmware_version;

  // "On change" ignores ts, cooldown countdown and fault details (battery mV
  // etc.); those still go out with the 1 Hz refresh.
  std::string key = std::to_string(f.version_applied) + to_string(f.mode) + (f.armed ? "1" : "0") +
                    (f.ammo_left ? std::to_string(*f.ammo_left) : "inf");
  for (const auto& e : f.errors) key += "|" + e.code + (e.code == "DESIRED_REJECTED" ? e.detail : "");

  const bool periodic = !reported_ms_ || now - *reported_ms_ >= 1000;
  if (!force && !periodic && key == reported_key_) return;
  if (publish_("state/reported", reported_payload(f, unix_ms()).dump(), 1, true)) {
    reported_key_ = key;
    reported_ms_ = now;
  }
}

std::string Robot::describe() {
  std::lock_guard<std::mutex> lk(m_);
  const auto r = reading_;
  std::string s = "version_applied=" + std::to_string(desired_.version_applied()) +
                  " mode=" + to_string(rules_.mode()) + " armed=" + (rules_.armed() ? "true" : "false") +
                  (rules_.estopped() ? " ESTOP" : "") + " ammo=" +
                  (rules_.ammo_left() ? std::to_string(*rules_.ammo_left()) : "unlimited") +
                  (rules_.hp() ? " hp=" + std::to_string(*rules_.hp()) : std::string()) +
                  (rules_.match_phase() ? " phase=" + *rules_.match_phase() : std::string()) +
                  " yaw=" + std::to_string(r.yaw_cdeg) + " pitch=" + std::to_string(r.pitch_cdeg) +
                  " batt=" + std::to_string(r.batt_mv) + "mV temp=" + std::to_string(r.temp_c) +
                  "C fault_flags=" + std::to_string(r.fault_flags) +
                  " telemetry_hz=" + std::to_string(telemetry_.hz());
  for (const auto& e : errors_locked()) s += "\n  error " + e.code + ": " + e.detail;
  return s;
}

}  // namespace mobturret
