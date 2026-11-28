// Decides whether a real-time fire / target request may go to the
// hardware: mode, armed, e-stop, match phase, ammo, cooldown.
// Fire / target only ever arrive from the real-time plane (Phase 1:
// the local console); never from MQTT.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>

#include "mobturret/desired_state.hpp"
#include "mobturret/types.hpp"

namespace mobturret {

class RuleEnforcer {
 public:
  // initial_ammo: what the robot holds before any desired sets
  // rules.ammo_left (nullopt = unlimited / unknown).
  explicit RuleEnforcer(std::optional<uint32_t> initial_ammo) : ammo_(initial_ammo) {}

  // Apply a newly accepted desired state. Clears a latched e-stop (like
  // a new MSG_MODE after MSG_EMERGENCY_STOP, IPC.md). rules.ammo_left
  // reloads the magazine only when its value changes between desired
  // documents, so an unrelated desired change does not refill ammo.
  void apply(const Desired& d);

  void estop() { estopped_ = true; }
  bool estopped() const { return estopped_; }

  // The controller lease gate (design.md §3.3): while a gate is set, fire
  // and target are refused with NO_LEASE unless it returns true. Phase 1
  // (console only) has no gate.
  void set_lease_gate(std::function<bool()> gate) { lease_gate_ = std::move(gate); }
  bool lease_ok() const { return !lease_gate_ || lease_gate_(); }

  // Lease lost or expired: drop to SAFE and disarm until the next desired
  // document (ARENA.md §5).
  void force_safe() {
    mode_ = Mode::SAFE;
    armed_ = false;
  }

  // Effective state as reported: e-stop forces SAFE / disarmed.
  Mode mode() const { return estopped_ ? Mode::SAFE : mode_; }
  bool armed() const { return !estopped_ && armed_; }

  // Phase 1 console = the human lease holder's data channel stand-in,
  // so fire and target are only honoured in MANUAL (AUTO = AI drives).
  std::optional<RefuseReason> check_fire(int64_t now_ms) const;
  void record_shot(int64_t now_ms);
  bool target_allowed() const { return lease_ok() && !estopped_ && mode_ == Mode::MANUAL; }

  std::optional<uint32_t> ammo_left() const { return ammo_; }
  uint32_t cooldown_remaining_ms(int64_t now_ms) const;

 private:
  Mode mode_ = Mode::SAFE;  // safe until the first desired is applied
  bool armed_ = false;
  bool estopped_ = false;
  uint32_t cooldown_ms_ = 250;
  std::optional<std::string> match_phase_;
  std::optional<uint32_t> ammo_;
  std::optional<std::optional<uint32_t>> last_desired_ammo_;  // outer nullopt = not specified
  std::optional<int64_t> last_shot_ms_;
  std::function<bool()> lease_gate_;
};

}  // namespace mobturret
