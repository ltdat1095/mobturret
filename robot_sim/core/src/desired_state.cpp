#include "mobturret/desired_state.hpp"

#include <stdexcept>

#include <nlohmann/json.hpp>

namespace mobturret {
namespace {

using nlohmann::json;

// Throws std::invalid_argument with the reason on the first violation. Mirrors
// contracts/mqtt/state-desired.schema.json; unknown fields are ignored
// (consumers are tolerant), except fire/target which are refused outright.
Desired parse(const json& j, int64_t version) {
  Desired d;
  d.version = version;

  if (j.contains("fire") || j.contains("target"))
    throw std::invalid_argument("fire/target are not accepted on the control plane");

  if (!j.contains("v") || !j["v"].is_number_integer() || j["v"].get<int64_t>() != 1)
    throw std::invalid_argument("unsupported schema v (expected 1)");

  if (!j.contains("issued_at_ms") || !j["issued_at_ms"].is_number_integer() ||
      j["issued_at_ms"].get<int64_t>() < 0)
    throw std::invalid_argument("issued_at_ms missing or invalid");
  d.issued_at_ms = j["issued_at_ms"].get<int64_t>();

  if (!j.contains("mode") || !j["mode"].is_string()) throw std::invalid_argument("mode missing");
  auto mode = mode_from_string(j["mode"].get<std::string>());
  if (!mode) throw std::invalid_argument("unknown mode " + j["mode"].get<std::string>());
  d.mode = *mode;

  if (!j.contains("armed") || !j["armed"].is_boolean()) throw std::invalid_argument("armed missing or not boolean");
  d.armed = j["armed"].get<bool>();

  if (j.contains("lease") && !j["lease"].is_null() && !j["lease"].is_string())
    throw std::invalid_argument("lease must be string or null");
  // lease itself is Phase 3: not verified yet.

  if (j.contains("rules")) {
    const json& r = j["rules"];
    if (!r.is_object()) throw std::invalid_argument("rules must be an object");
    if (r.contains("fire_cooldown_ms")) {
      const json& c = r["fire_cooldown_ms"];
      if (!c.is_number_integer() || c.get<int64_t>() < 250 || c.get<int64_t>() > 60000)
        throw std::invalid_argument("rules.fire_cooldown_ms must be an integer in 250..60000");
      d.rules.fire_cooldown_ms = c.get<uint32_t>();
    }
    if (r.contains("ammo_left")) {
      const json& a = r["ammo_left"];
      d.rules.ammo_specified = true;
      if (a.is_null()) {
        d.rules.ammo_left = std::nullopt;
      } else if (a.is_number_integer() && a.get<int64_t>() >= 0 && a.get<int64_t>() <= UINT32_MAX) {
        d.rules.ammo_left = a.get<uint32_t>();
      } else {
        throw std::invalid_argument("rules.ammo_left must be a non-negative integer or null");
      }
    }
    if (r.contains("match_phase")) {
      const json& m = r["match_phase"];
      static const char* phases[] = {"LOBBY", "READY_CHECK", "COUNTDOWN", "LIVE", "PAUSED", "ENDED"};
      if (!m.is_null()) {
        bool ok = false;
        if (m.is_string())
          for (const char* p : phases) ok = ok || m.get<std::string>() == p;
        if (!ok) throw std::invalid_argument("rules.match_phase invalid");
        d.rules.match_phase = m.get<std::string>();
      }
    }
    if (r.contains("hp") && !r["hp"].is_null()) {
      const json& h = r["hp"];
      if (!(h.is_number_integer() && h.get<int64_t>() >= 0 && h.get<int64_t>() <= UINT32_MAX))
        throw std::invalid_argument("rules.hp must be a non-negative integer or null");
      d.rules.hp = h.get<uint32_t>();
    }
    if (r.contains("no_fire_on_human")) {
      if (!r["no_fire_on_human"].is_boolean()) throw std::invalid_argument("rules.no_fire_on_human must be boolean");
      d.rules.no_fire_on_human = r["no_fire_on_human"].get<bool>();
    }
  }

  if (j.contains("config")) {
    const json& c = j["config"];
    if (!c.is_object()) throw std::invalid_argument("config must be an object");
    if (c.contains("video_capture_enabled")) {
      if (!c["video_capture_enabled"].is_boolean())
        throw std::invalid_argument("config.video_capture_enabled must be boolean");
      d.config.video_capture_enabled = c["video_capture_enabled"].get<bool>();
    }
    if (c.contains("telemetry_hz")) {
      const json& hz = c["telemetry_hz"];
      if (!hz.is_number() || hz.get<double>() < 0.2 || hz.get<double>() > 10)
        throw std::invalid_argument("config.telemetry_hz must be a number in 0.2..10");
      d.config.telemetry_hz = hz.get<double>();
    }
  }
  return d;
}

}  // namespace

DesiredState::Result DesiredState::offer(const std::string& payload) {
  json j = json::parse(payload, nullptr, /*allow_exceptions=*/false);
  if (j.is_discarded() || !j.is_object()) {
    rejection_ = "version ?: payload is not a JSON object";
    rejected_version_.reset();
    return Result::REJECTED;
  }
  if (!j.contains("version") || !j["version"].is_number_integer() || j["version"].get<int64_t>() < 1) {
    rejection_ = "version ?: version missing or invalid";
    rejected_version_.reset();
    return Result::REJECTED;
  }
  const int64_t version = j["version"].get<int64_t>();
  if (version <= version_applied()) return Result::STALE;

  try {
    applied_ = parse(j, version);
  } catch (const std::invalid_argument& e) {
    rejection_ = "version " + std::to_string(version) + ": " + e.what();
    rejected_version_ = version;
    return Result::REJECTED;
  }
  rejection_.reset();
  rejected_version_.reset();
  return Result::APPLIED;
}

}  // namespace mobturret
