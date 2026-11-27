// turret/{id}/telemetry: rate keeping + payload from TurretBackend::read().
#pragma once

#include <cstdint>

#include <nlohmann/json.hpp>

#include "mobturret/turret_backend.hpp"

namespace mobturret {

class TelemetryPub {
 public:
  explicit TelemetryPub(double hz) { set_hz(hz); }

  void set_hz(double hz);  // clamped to the contract range 0.2..10
  double hz() const { return hz_; }

  // True when a sample is due at now_ms (monotonic); schedules the next one.
  bool due(int64_t now_ms);

  static nlohmann::json build(const TurretReading& r, int64_t ts_ms);

 private:
  double hz_ = 2.0;
  int64_t next_ms_ = 0;
};

}  // namespace mobturret
