// Builders for the robot-published payloads in contracts/mqtt/.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "mobturret/types.hpp"

namespace mobturret {

struct ErrorEntry {
  std::string code;  // common.schema.json error_code
  std::string detail;
  std::optional<int64_t> version;  // DESIRED_REJECTED: rejected desired version
};

// status: ONLINE (with ts) or OFFLINE. The LWT is OFFLINE without ts.
nlohmann::json status_payload(bool online, std::optional<int64_t> ts_ms);

struct ReportedFields {
  int64_t version_applied = 0;
  Mode mode = Mode::SAFE;
  bool armed = false;
  std::string controller = "none";
  std::optional<uint32_t> ammo_left;  // nullopt -> null (unlimited)
  uint32_t cooldown_remaining_ms = 0;
  std::vector<ErrorEntry> errors;
  std::string firmware_version;
};
nlohmann::json reported_payload(const ReportedFields& f, int64_t ts_ms);

struct FireEvent {
  uint32_t shot_seq = 0;
  std::optional<RefuseReason> refused;  // nullopt = FIRED
  std::string controller = "none";
  int16_t yaw_cdeg = 0;
  int16_t pitch_cdeg = 0;
  uint16_t duration_ms = 0;
  std::optional<uint32_t> ammo_left;
};
nlohmann::json fire_payload(const FireEvent& e, int64_t ts_ms);

nlohmann::json alert_payload(const std::string& kind, const std::string& severity,
                             const std::string& detail, int64_t ts_ms);

// Random (v4) UUID, lowercase.
std::string uuid_v4();

}  // namespace mobturret
