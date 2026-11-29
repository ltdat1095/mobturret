#include "mobturret/rule_enforcer.hpp"

namespace mobturret {

void RuleEnforcer::apply(const Desired& d) {
  mode_ = d.mode;
  armed_ = d.armed;
  estopped_ = false;
  cooldown_ms_ = d.rules.fire_cooldown_ms;
  match_phase_ = d.rules.match_phase;
  hp_ = d.rules.hp;
  if (d.rules.ammo_specified) {
    if (!last_desired_ammo_ || *last_desired_ammo_ != d.rules.ammo_left) ammo_ = d.rules.ammo_left;
    last_desired_ammo_ = d.rules.ammo_left;
  } else {
    last_desired_ammo_.reset();
  }
}

std::optional<RefuseReason> RuleEnforcer::check_fire(int64_t now_ms) const {
  if (!lease_ok()) return RefuseReason::NO_LEASE;
  if (estopped_) return RefuseReason::ESTOP;
  if (mode_ != Mode::MANUAL) return RefuseReason::MODE;
  if (!armed_) return RefuseReason::NOT_ARMED;
  // hp = 0 (eliminated) has no code of its own in evt/fire: it is "not in
  // play" just like a non-LIVE phase, so it is reported as MATCH_PHASE.
  if (!in_play()) return RefuseReason::MATCH_PHASE;
  if (ammo_ && *ammo_ == 0) return RefuseReason::NO_AMMO;
  if (cooldown_remaining_ms(now_ms) > 0) return RefuseReason::COOLDOWN;
  return std::nullopt;
}

void RuleEnforcer::record_shot(int64_t now_ms) {
  last_shot_ms_ = now_ms;
  if (ammo_ && *ammo_ > 0) --*ammo_;
}

uint32_t RuleEnforcer::cooldown_remaining_ms(int64_t now_ms) const {
  if (!last_shot_ms_) return 0;
  const int64_t left = *last_shot_ms_ + cooldown_ms_ - now_ms;
  return left > 0 ? static_cast<uint32_t>(left) : 0;
}

}  // namespace mobturret
