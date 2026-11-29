// turret/{id}/state/desired: parse, validate, apply only a newer version.
#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "mobturret/types.hpp"

namespace mobturret {

struct Rules {
  uint32_t fire_cooldown_ms = 250;  // M33 hardware floor (IPC.md)
  bool ammo_specified = false;      // rules.ammo_left present in the document
  std::optional<uint32_t> ammo_left;  // nullopt = unlimited (when specified)
  std::optional<std::string> match_phase;  // nullopt = null / absent (standalone)
  std::optional<uint32_t> hp;              // nullopt = null / absent (no match)
  bool no_fire_on_human = false;
};

struct Config {
  std::optional<bool> video_capture_enabled;
  std::optional<double> telemetry_hz;
};

struct Desired {
  int64_t version = 0;
  int64_t issued_at_ms = 0;
  Mode mode = Mode::SAFE;
  bool armed = false;
  Rules rules;
  Config config;
};

class DesiredState {
 public:
  enum class Result { APPLIED, STALE, REJECTED };

  // Offer a raw desired payload. APPLIED: applied() now holds it.
  // STALE: version <= version_applied, ignored (idempotent redelivery).
  // REJECTED: version_applied unchanged, rejection() holds the reason.
  Result offer(const std::string& payload);

  int64_t version_applied() const { return applied_ ? applied_->version : 0; }
  const std::optional<Desired>& applied() const { return applied_; }
  // Latest unresolved rejection ("version N: reason"); cleared by the next apply.
  const std::optional<std::string>& rejection() const { return rejection_; }
  // Version of that rejected document, when it could be read.
  std::optional<int64_t> rejected_version() const { return rejected_version_; }

 private:
  std::optional<Desired> applied_;
  std::optional<std::string> rejection_;
  std::optional<int64_t> rejected_version_;
};

}  // namespace mobturret
