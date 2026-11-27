// Shared vocabulary of the robot control plane (contracts/mqtt/common.schema.json).
#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace mobturret {

// Maps 1:1 to IPC.md MODE_MANUAL / MODE_AUTO / MODE_SAFE.
enum class Mode { MANUAL, AUTO, SAFE };

const char* to_string(Mode m);
std::optional<Mode> mode_from_string(const std::string& s);

// evt/fire refuse_reason.
enum class RefuseReason { NOT_ARMED, MODE, COOLDOWN, NO_AMMO, NO_LEASE, ESTOP, MATCH_PHASE };

const char* to_string(RefuseReason r);

// telemetry.fault_flags bit layout. IPC.md does not define the M33
// flag bits yet; this is the robot-side layout until it does (bits
// 0-7 fit the u8 `flags` of MSG_TELEMETRY).
namespace fault {
constexpr uint32_t BATTERY_LOW = 1u << 0;
constexpr uint32_t OVERTEMP = 1u << 1;
constexpr uint32_t SERVO_FAULT = 1u << 2;
constexpr uint32_t STALL = 1u << 3;
}  // namespace fault

// Unix time in milliseconds (contract `ts_ms`).
int64_t unix_ms();

}  // namespace mobturret
