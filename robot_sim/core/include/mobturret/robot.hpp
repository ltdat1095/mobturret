// Robot = the control-plane logic of one turret: desired -> rules ->
// backend, and backend readings -> reported / telemetry / events.
// Transport-agnostic (publishes through a callback) so it is unit
// testable and reusable by the real cloud_bridge. Thread-safe.
#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>

#include "mobturret/desired_state.hpp"
#include "mobturret/payloads.hpp"
#include "mobturret/rule_enforcer.hpp"
#include "mobturret/telemetry_pub.hpp"
#include "mobturret/turret_backend.hpp"

namespace mobturret {

struct RobotConfig {
  std::string firmware_version;          // e.g. "robot_sim-0.1.0"
  double telemetry_hz = 2.0;             // used while desired.config.telemetry_hz is absent
  std::optional<uint32_t> initial_ammo;  // nullopt = unlimited
};

class Robot {
 public:
  // (subtopic under turret/{id}/, payload, qos, retain) -> true if handed to the broker.
  using Publish = std::function<bool(const std::string&, const std::string&, int, bool)>;
  using Clock = std::function<int64_t()>;  // monotonic milliseconds

  Robot(RobotConfig cfg, TurretBackend& backend, Publish publish, Clock now_ms);

  // Control plane (from MQTT).
  void on_connected();  // publishes reported right away
  void on_desired(const std::string& payload);

  // Real-time plane (Phase 1: local console). Each fire() call emits one evt/fire.
  struct FireResult {
    uint32_t shot_seq;
    std::optional<RefuseReason> refused;  // nullopt = FIRED
  };
  FireResult fire(uint16_t duration_ms);
  bool target(int16_t yaw_cdeg, int16_t pitch_cdeg);  // false = ignored (mode / e-stop)
  void estop();

  // The controller lease gate (design.md §3.3). While a gate is set, fire
  // and target are refused with NO_LEASE unless it returns true.
  void set_lease_gate(std::function<bool()> gate);

  // Lease lost or expired: drop to SAFE and disarm (ARENA.md §5).
  void force_safe(const std::string& why);

  // Live state for the real-time plane's `status` message.
  struct Snapshot {
    Mode mode;
    bool armed;
    std::optional<uint32_t> ammo_left;
    uint32_t cooldown_remaining_ms;
    int16_t yaw_cdeg;
    int16_t pitch_cdeg;
    std::optional<uint32_t> hp;               // rules.hp; nullopt = null / absent
    std::optional<std::string> match_phase;   // rules.match_phase; nullopt = standalone
    bool drive_allowed = false;               // see drive_allowed()
  };
  Snapshot snapshot();

  // Track drive gate (tank hull): lease, MANUAL, no e-stop, and the match
  // rules (hp > 0, match_phase absent or LIVE). The drive itself does not go
  // through the TurretBackend: the bridge applies it (sim: arena_sim
  // integrates it; real robot: the track controller).
  bool drive_allowed();

  // Rate aim for rate-driven backends (TurretBackend::supports_rate):
  // forwards (yaw, pitch) when target_allowed (MANUAL, no e-stop), else
  // sends (0, 0) — stopping is always allowed. Returns whether it was
  // allowed.
  bool rate(double yaw, double pitch);
  bool rate_capable() const;

  // Call periodically (e.g. every 50 ms): fault alerts, telemetry, 1 Hz reported.
  void tick();

  std::string describe();  // one-line state summary for the console

 private:
  std::vector<ErrorEntry> errors_locked() const;
  void publish_reported_locked(bool force);

  std::mutex m_;
  RobotConfig cfg_;
  TurretBackend& backend_;
  Publish publish_;
  Clock now_ms_;

  DesiredState desired_;
  RuleEnforcer rules_;
  TelemetryPub telemetry_;
  TurretReading reading_;
  uint32_t alerted_flags_ = 0;  // fault bits whose start was already alerted
  uint32_t shot_seq_ = 0;
  std::string reported_key_;    // last published reported, minus ts / cooldown
  std::optional<int64_t> reported_ms_;
};

}  // namespace mobturret
