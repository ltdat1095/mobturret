#include "mobturret/types.hpp"

#include <chrono>

namespace mobturret {

const char* to_string(Mode m) {
  switch (m) {
    case Mode::MANUAL: return "MANUAL";
    case Mode::AUTO: return "AUTO";
    case Mode::SAFE: return "SAFE";
  }
  return "SAFE";
}

std::optional<Mode> mode_from_string(const std::string& s) {
  if (s == "MANUAL") return Mode::MANUAL;
  if (s == "AUTO") return Mode::AUTO;
  if (s == "SAFE") return Mode::SAFE;
  return std::nullopt;
}

const char* to_string(RefuseReason r) {
  switch (r) {
    case RefuseReason::NOT_ARMED: return "NOT_ARMED";
    case RefuseReason::MODE: return "MODE";
    case RefuseReason::COOLDOWN: return "COOLDOWN";
    case RefuseReason::NO_AMMO: return "NO_AMMO";
    case RefuseReason::NO_LEASE: return "NO_LEASE";
    case RefuseReason::ESTOP: return "ESTOP";
    case RefuseReason::MATCH_PHASE: return "MATCH_PHASE";
  }
  return "MODE";
}

int64_t unix_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

}  // namespace mobturret
