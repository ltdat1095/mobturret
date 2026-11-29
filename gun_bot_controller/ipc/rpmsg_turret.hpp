// TurretBackend for the real FRDM-iMX93 turret: talks IPC.md frames to the
// M33 over the RPMsg "turret-ctrl" channel (/dev/rpmsgN via rpmsg_char).
//
// Rate-driven (wheel-mode servo, no absolute angle): the RTC bridge calls
// set_rate() with the joystick aim; we forward it as MSG_SET_RATE at 20 Hz
// while non-zero (the M33 dead-man stops after 150 ms without one).
// Heartbeats at 2 Hz keep the M33 watchdog fed; losing the A55 process
// drops the M33 to SAFE within 3 s.
#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "mobturret/turret_backend.hpp"

namespace mobturret {

struct RpmsgTurretConfig {
  std::string channel = "turret-ctrl";  // rpmsg channel name announced by the M33
  int rate_hz = 20;
  int heartbeat_ms = 500;
};

class RpmsgTurret : public TurretBackend {
 public:
  explicit RpmsgTurret(RpmsgTurretConfig cfg = {});
  ~RpmsgTurret() override;
  RpmsgTurret(const RpmsgTurret&) = delete;
  RpmsgTurret& operator=(const RpmsgTurret&) = delete;

  // Binds rpmsg_char to the channel if needed and opens /dev/rpmsgN.
  // Throws std::runtime_error on failure.
  void open();

  void set_mode(Mode m) override;
  void set_target(int16_t yaw_cdeg, int16_t pitch_cdeg) override;  // not used (rate backend)
  bool fire(uint16_t duration_ms) override;                         // no trigger hardware yet
  void emergency_stop() override;
  TurretReading read() override;

  bool supports_rate() const override { return true; }
  void set_rate(double yaw, double pitch) override;

 private:
  void send(uint16_t id, const uint8_t* payload = nullptr, uint16_t len = 0, uint8_t flags = 0);
  void rx_loop();
  void tx_loop();

  RpmsgTurretConfig cfg_;
  int fd_ = -1;
  std::atomic<bool> stop_{false};
  std::thread rx_, tx_;
  std::mutex tx_m_;
  uint32_t seq_ = 0;

  std::mutex m_;               // guards the fields below
  double yaw_ = 0, pitch_ = 0;
  bool rate_dirty_ = false;    // a zero rate still has to be sent once
  TurretReading reading_;
  bool stall_latched_ = false;
};

}  // namespace mobturret
