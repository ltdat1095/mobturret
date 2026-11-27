// Virtual turret: slew-limited yaw/pitch, 250 ms hardware fire
// cooldown, battery drain, temperature, injectable faults.
// State advances lazily from an injected monotonic clock.
#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <set>

#include "mobturret/turret_backend.hpp"

namespace mobturret::sim {

struct SimConfig {
  int32_t slew_cdeg_s = 3000;  // 30 deg/s, below the ~37 deg/s safe envelope (SERVO_SETUP.md §0)
  int16_t yaw_min = -9000, yaw_max = 9000;
  int16_t pitch_min = -1500, pitch_max = 4500;
  uint32_t hw_cooldown_ms = 250;  // M33 hardware cooldown (IPC.md)
  uint16_t batt_full_mv = 12600;  // 3S pack
  uint16_t batt_empty_mv = 9900;
  double drain_mv_per_s = 1.0;
  uint16_t batt_low_mv = 10800;   // BATTERY_LOW below this
  uint16_t batt_low_inject_mv = 10500;
  double ambient_c = 25.0;
  double idle_rise_c = 5.0;       // steady-state rise above ambient when holding
  double moving_rise_c = 20.0;    // ... when slewing
  double thermal_tau_s = 60.0;
  int8_t overtemp_c = 70;         // OVERTEMP at or above this
  int8_t overtemp_inject_c = 75;
};

class SimTurret : public TurretBackend {
 public:
  static constexpr uint8_t kYawServo = 1;
  static constexpr uint8_t kPitchServo = 2;

  SimTurret(SimConfig cfg, std::function<int64_t()> now_ms);

  void set_mode(Mode m) override;
  void set_target(int16_t yaw_cdeg, int16_t pitch_cdeg) override;
  bool fire(uint16_t duration_ms) override;
  void emergency_stop() override;
  TurretReading read() override;

  // Fault injection. A servo fault freezes that servo's axis (ids 1 = yaw,
  // 2 = pitch); stall freezes both. Battery / temperature faults pull the
  // reading past the alarm threshold.
  void inject_battery_low(bool on);
  void inject_overtemp(bool on);
  void inject_servo_fault(uint8_t id, bool on);
  void inject_stall(bool on);
  void clear_faults();

  uint32_t shots_fired() const;

 private:
  void advance_locked();
  void home_locked();

  mutable std::mutex m_;
  SimConfig cfg_;
  std::function<int64_t()> now_ms_;
  int64_t last_ms_;
  double yaw_ = 0, pitch_ = 0;      // cdeg
  double yaw_goal_ = 0, pitch_goal_ = 0;
  bool moving_ = false;
  double batt_mv_;
  double temp_c_;
  bool estopped_ = false;
  std::optional<int64_t> last_fire_ms_;
  uint32_t shots_ = 0;
  bool battery_low_ = false, overtemp_ = false, stall_ = false;
  std::set<uint8_t> servo_faults_;
};

}  // namespace mobturret::sim
