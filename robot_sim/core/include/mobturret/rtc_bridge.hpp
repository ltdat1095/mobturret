// RtcBridge wires the real-time plane into the robot (design.md §3.3-§3.4,
// contracts/rtc/README.md): it verifies the controller lease, turns `aim`
// rates into turret targets and `throttle`/`turn` into the applied track
// drive, executes `fire`, reports `status`, and drops the robot to SAFE when
// the lease expires.
//
// The bridge owns no transport: signalling goes out through a callback
// (the MQTT connection publishes it on turret/{id}/signal/out) and messages
// come in from the RtcSession. Data-channel messages arrive on the WebRTC
// library's threads; they are queued and handled in tick() on the main loop.
#pragma once

#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

#include "mobturret/lease_verifier.hpp"
#include "mobturret/robot.hpp"
#include "mobturret/rtc_session.hpp"

namespace mobturret {

struct RtcBridgeConfig {
  // Full-stick aim rate. 3000 cdeg/s = 30 deg/s, inside the servo safety
  // envelope (gun_bot/SERVO_SETUP.md §0) and equal to the sim's slew limit.
  int32_t max_rate_cdeg_s = 3000;
  // No `aim` for this long → stop (dead-man).
  int64_t deadman_ms = 300;
  // `status` period on the control channel.
  int64_t status_period_ms = 100;
  // How far the target may lead the measured position (keeps the target
  // from running away past a mechanical limit).
  int32_t max_lead_cdeg = 300;
  uint16_t shot_ms = 100;
};

// Track drive actually applied to the hull, normalised -1..1 (+throttle =
// forward, +turn = right). Zero unless the lease is valid, `aim` is fresh
// (dead-man) and Robot::drive_allowed() (MANUAL, no e-stop, match rules).
struct Drive {
  double throttle = 0;
  double turn = 0;
  bool operator==(const Drive& o) const { return throttle == o.throttle && turn == o.turn; }
};

// Hull pose in the arena frame (contracts/arena/common.schema.json#pose).
struct Pose {
  double x_m = 0;
  double z_m = 0;
  int32_t heading_cdeg = 0;
};

class RtcBridge {
 public:
  // (subtopic under turret/{id}/, payload, qos, retain) -> true if sent.
  using Publish = std::function<bool(const std::string&, const std::string&, int, bool)>;
  using Clock = std::function<int64_t()>;  // Unix ms: compared with the lease `exp`
  using Verify = std::function<bool(const std::string& jwt, LeaseVerifier::Lease& out, std::string& error)>;

  RtcBridge(Robot& robot, std::string robot_id, std::unique_ptr<RtcSession> session, Verify verify,
            Publish publish, Clock unix_now_ms, RtcBridgeConfig cfg = {});

  // Starts the session and installs the robot's lease gate.
  void start();

  // A signalling message from the app (turret/{id}/signal/in).
  void on_signal(const std::string& payload);

  // A data-channel message; thread-safe (queued for tick()).
  void on_message(const std::string& channel, const std::string& payload);

  // Call every ~50 ms from the main loop: handles queued messages, applies
  // aim, sends status, expires the lease.
  void tick();

  bool lease_valid() const;
  std::string describe() const;

  // Called on the main loop after every `fire` request was executed
  // (fired = true when a shot actually went out; shot_seq = the evt/fire
  // shot_seq). The sim uses it for the muzzle flash, hit detection in the
  // standalone yard, and sim/arena/{id}/fire in arena mode.
  void set_on_fire(std::function<void(bool fired, uint32_t shot_seq)> cb) { on_fire_ = std::move(cb); }

  // The drive applied after the last tick(); thread-safe.
  Drive applied_drive() const;

  // Where the hull is, when known (arena mode); adds `pose` to `status`.
  // Called on the main loop.
  void set_pose_source(std::function<std::optional<Pose>()> src) { pose_src_ = std::move(src); }

 private:
  void handle(const std::string& channel, const std::string& payload);
  void handle_lease(const std::string& token);
  void handle_aim(int64_t seq, double yaw, double pitch, double throttle, double turn);
  void handle_fire(int64_t seq);
  void apply_aim(int64_t now);
  void apply_drive(int64_t now);
  void send_status(int64_t now);
  void send(const std::string& channel, const std::string& json);

  Robot& robot_;
  std::string robot_id_;
  std::unique_ptr<RtcSession> session_;
  Verify verify_;
  Publish publish_;
  Clock now_ms_;
  RtcBridgeConfig cfg_;
  std::function<void(bool, uint32_t)> on_fire_;
  std::function<std::optional<Pose>()> pose_src_;

  std::mutex inbox_m_;
  std::deque<std::pair<std::string, std::string>> inbox_;

  // Lease (main-loop only).
  bool lease_valid_ = false;
  int64_t lease_seq_ = 0;
  int64_t lease_exp_ms_ = 0;
  std::string lease_controller_;

  // Aim (main-loop only).
  int64_t aim_seq_ = 0;
  int64_t last_aim_ms_ = 0;
  double yaw_rate_ = 0, pitch_rate_ = 0;
  double throttle_ = 0, turn_ = 0;  // last accepted aim (requested, not yet gated)
  bool have_goal_ = false;
  double yaw_goal_ = 0, pitch_goal_ = 0;
  int64_t last_tick_ms_ = 0;
  int64_t last_status_ms_ = 0;

  mutable std::mutex drive_m_;
  Drive applied_;
};

}  // namespace mobturret
