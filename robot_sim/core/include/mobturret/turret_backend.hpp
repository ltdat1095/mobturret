// The hardware boundary. core/ talks only to this interface;
// sim/SimTurret implements it now, an RPMsg / ROS backend later.
#pragma once

#include <cstdint>
#include <vector>

#include "mobturret/types.hpp"

namespace mobturret {

struct ServoReading {
  uint8_t id = 0;
  uint16_t pos = 0;   // raw SCSCL units, 0-4095
  int16_t load = 0;
  int8_t temp_c = 0;
  bool fault = false; // not on the wire; used for alert / error detail
};

struct TurretReading {
  int16_t yaw_cdeg = 0;
  int16_t pitch_cdeg = 0;
  uint16_t batt_mv = 0;
  int8_t temp_c = 0;
  uint32_t fault_flags = 0;  // mobturret::fault bits
  std::vector<ServoReading> servos;
};

class TurretBackend {
 public:
  virtual ~TurretBackend() = default;
  virtual void set_mode(Mode m) = 0;
  virtual void set_target(int16_t yaw_cdeg, int16_t pitch_cdeg) = 0;
  virtual bool fire(uint16_t duration_ms) = 0;  // false if the hardware refused
  virtual void emergency_stop() = 0;
  virtual TurretReading read() = 0;

  // Rate-driven hardware (a wheel-mode servo has no absolute angle): when
  // supports_rate() is true the RTC bridge sends the joystick `aim` rates
  // (-1..1, +yaw = right) here instead of integrating them into
  // set_target() goals. Gated like set_target (Robot::rate). The backend
  // must stop on its own if calls stop arriving (dead-man).
  virtual bool supports_rate() const { return false; }
  virtual void set_rate(double /*yaw*/, double /*pitch*/) {}
};

}  // namespace mobturret
