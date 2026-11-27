#include "mobturret/telemetry_pub.hpp"

#include <algorithm>

namespace mobturret {

void TelemetryPub::set_hz(double hz) {
  hz_ = std::clamp(hz, 0.2, 10.0);
  next_ms_ = 0;  // publish at the new rate right away
}

bool TelemetryPub::due(int64_t now_ms) {
  if (now_ms < next_ms_) return false;
  const auto period = static_cast<int64_t>(1000.0 / hz_);
  // Keep the cadence (no drift from tick jitter); resync after a long gap.
  next_ms_ = now_ms - next_ms_ > period ? now_ms + period : next_ms_ + period;
  return true;
}

nlohmann::json TelemetryPub::build(const TurretReading& r, int64_t ts_ms) {
  nlohmann::json servos = nlohmann::json::array();
  for (const auto& s : r.servos)
    servos.push_back({{"id", s.id}, {"pos", s.pos}, {"load", s.load}, {"temp_c", s.temp_c}});
  nlohmann::json j = {
      {"v", 1},
      {"ts_ms", ts_ms},
      {"yaw_cdeg", r.yaw_cdeg},
      {"pitch_cdeg", r.pitch_cdeg},
      {"batt_mv", r.batt_mv},
      {"temp_c", r.temp_c},
      {"fault_flags", r.fault_flags},
  };
  if (!servos.empty()) j["servos"] = servos;
  return j;
}

}  // namespace mobturret
