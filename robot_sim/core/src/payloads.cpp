#include "mobturret/payloads.hpp"

#include <cstdio>
#include <random>

namespace mobturret {

using nlohmann::json;

namespace {
json nullable(const std::optional<uint32_t>& v) { return v ? json(*v) : json(nullptr); }
}  // namespace

json status_payload(bool online, std::optional<int64_t> ts_ms) {
  json j = {{"v", 1}, {"state", online ? "ONLINE" : "OFFLINE"}};
  if (ts_ms) j["ts_ms"] = *ts_ms;
  return j;
}

json reported_payload(const ReportedFields& f, int64_t ts_ms) {
  json errors = json::array();
  for (const auto& e : f.errors) {
    json item = {{"code", e.code}};
    if (!e.detail.empty()) item["detail"] = e.detail.substr(0, 256);
    if (e.version) item["version"] = *e.version;
    errors.push_back(item);
  }
  return {
      {"v", 1},
      {"ts_ms", ts_ms},
      {"version_applied", f.version_applied},
      {"mode", to_string(f.mode)},
      {"armed", f.armed},
      {"controller", f.controller},
      {"ammo_left", nullable(f.ammo_left)},
      {"cooldown_remaining_ms", f.cooldown_remaining_ms},
      {"errors", errors},
      {"firmware_version", f.firmware_version},
  };
}

json fire_payload(const FireEvent& e, int64_t ts_ms) {
  json j = {
      {"v", 1},
      {"shot_seq", e.shot_seq},
      {"ts_ms", ts_ms},
      {"result", e.refused ? "REFUSED" : "FIRED"},
      {"controller", e.controller},
      {"yaw_cdeg", e.yaw_cdeg},
      {"pitch_cdeg", e.pitch_cdeg},
      {"duration_ms", e.duration_ms},
      {"ammo_left", nullable(e.ammo_left)},
  };
  if (e.refused) j["refuse_reason"] = to_string(*e.refused);
  return j;
}

json alert_payload(const std::string& kind, const std::string& severity,
                   const std::string& detail, int64_t ts_ms) {
  json j = {{"v", 1}, {"alert_id", uuid_v4()}, {"ts_ms", ts_ms}, {"kind", kind}, {"severity", severity}};
  if (!detail.empty()) j["detail"] = detail.substr(0, 256);
  return j;
}

std::string uuid_v4() {
  static thread_local std::mt19937_64 rng{std::random_device{}()};
  uint64_t hi = rng(), lo = rng();
  hi = (hi & 0xffffffffffff0fffULL) | 0x0000000000004000ULL;  // version 4
  lo = (lo & 0x3fffffffffffffffULL) | 0x8000000000000000ULL;  // RFC 4122 variant
  char buf[37];
  std::snprintf(buf, sizeof buf, "%08x-%04x-%04x-%04x-%012llx",
                static_cast<unsigned>(hi >> 32), static_cast<unsigned>((hi >> 16) & 0xffff),
                static_cast<unsigned>(hi & 0xffff), static_cast<unsigned>(lo >> 48),
                static_cast<unsigned long long>(lo & 0xffffffffffffULL));
  return buf;
}

}  // namespace mobturret
