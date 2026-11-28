#include "mobturret/sim/arena_types.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace mobturret::sim {
namespace {

using json = nlohmann::json;
constexpr double kPi = 3.14159265358979323846;
double rad(double cdeg) { return cdeg / 100.0 * kPi / 180.0; }

ArenaLayout make_default() {
  ArenaLayout a;
  a.name = kLayoutName;
  a.half_size_m = 5.0;  // 10 m x 10 m
  a.wall_height_m = 1.0;
  // Cover: a centre block, four crates, two low walls. min.y = 0.
  a.boxes = {
      {{-0.6, 0.0, -0.6}, {0.6, 0.8, 0.6}, {130, 130, 135}},    // centre block
      {{-3.2, 0.0, 1.5}, {-2.4, 0.5, 2.3}, {150, 105, 60}},     // crate NW
      {{2.4, 0.0, -2.3}, {3.2, 0.5, -1.5}, {150, 105, 60}},     // crate SE
      {{1.8, 0.0, 2.6}, {2.6, 0.5, 3.4}, {120, 85, 50}},        // crate NE
      {{-2.6, 0.0, -3.4}, {-1.8, 0.5, -2.6}, {120, 85, 50}},    // crate SW
      {{-4.0, 0.0, -0.15}, {-2.6, 0.35, 0.15}, {90, 110, 80}},  // low wall W
      {{2.6, 0.0, -0.15}, {4.0, 0.35, 0.15}, {90, 110, 80}},    // low wall E
  };
  // Corners, facing the centre.
  a.spawns = {{-4.0, 0, -4.0}, {4.0, 0, 4.0}, {4.0, 0, -4.0}, {-4.0, 0, 4.0}};
  a.spawn_headings_cdeg = {4500, -13500, -4500, 13500};
  return a;
}

}  // namespace

const ArenaLayout& default_arena() {
  static const ArenaLayout a = make_default();
  return a;
}

const std::vector<Rgb>& tank_colours() {
  static const std::vector<Rgb> c = {
      {232, 116, 44}, {44, 168, 232}, {120, 200, 60}, {200, 70, 200}, {230, 200, 40}, {240, 240, 240}};
  return c;
}

std::string to_hex(Rgb c) {
  char buf[8];
  std::snprintf(buf, sizeof buf, "#%02x%02x%02x", c.r, c.g, c.b);
  return buf;
}

std::optional<Rgb> from_hex(const std::string& s) {
  if (s.size() != 7 || s[0] != '#') return std::nullopt;
  unsigned r, g, b;
  if (std::sscanf(s.c_str() + 1, "%2x%2x%2x", &r, &g, &b) != 3) return std::nullopt;
  return Rgb{static_cast<uint8_t>(r), static_cast<uint8_t>(g), static_cast<uint8_t>(b)};
}

const TankState* WorldSnapshot::find(const std::string& robot_id) const {
  for (const auto& r : robots)
    if (r.robot_id == robot_id) return &r;
  return nullptr;
}

int32_t wrap_cdeg(double cdeg) {
  double h = std::fmod(cdeg, 36000.0);
  if (h > 18000) h -= 36000;
  if (h < -18000) h += 36000;
  return static_cast<int32_t>(std::lround(h));
}

Vec3 aim_direction_world(int32_t heading_cdeg, int16_t yaw_cdeg, int16_t pitch_cdeg) {
  const double a = rad(static_cast<double>(heading_cdeg) + yaw_cdeg);
  const double p = rad(pitch_cdeg);
  return {std::sin(a) * std::cos(p), std::sin(p), std::cos(a) * std::cos(p)};
}

Vec3 pivot_position(const TankState& t) { return {t.x_m, TankShape::kPivotHeight, t.z_m}; }

// --- codecs ---------------------------------------------------------------

std::string encode(const SimInput& m) {
  return json{{"v", 1},         {"ts_ms", m.ts_ms},       {"throttle", m.throttle},
              {"turn", m.turn}, {"yaw_cdeg", m.yaw_cdeg}, {"pitch_cdeg", m.pitch_cdeg}}
      .dump();
}

std::string encode(const SimFire& m) {
  return json{{"v", 1}, {"ts_ms", m.ts_ms}, {"shot_seq", m.shot_seq}}.dump();
}

std::string encode(const WorldSnapshot& m) {
  json robots = json::array();
  for (const auto& r : m.robots) {
    json j{{"robot_id", r.robot_id}, {"x_m", r.x_m},           {"z_m", r.z_m},
           {"heading_cdeg", r.heading_cdeg}, {"yaw_cdeg", r.yaw_cdeg}, {"pitch_cdeg", r.pitch_cdeg},
           {"colour", to_hex(r.colour)}};
    if (r.hit_ms) j["hit_ms"] = *r.hit_ms;
    robots.push_back(std::move(j));
  }
  json darts = json::array();
  for (const auto& d : m.darts) darts.push_back({{"id", d.id}, {"x_m", d.x_m}, {"y_m", d.y_m}, {"z_m", d.z_m}});
  return json{{"v", 1}, {"ts_ms", m.ts_ms}, {"layout", m.layout}, {"robots", robots}, {"darts", darts}}.dump();
}

std::string encode(const RefereeHit& m) {
  return json{{"v", 1},
              {"ts_ms", m.ts_ms},
              {"shooter_robot_id", m.shooter_robot_id},
              {"target_robot_id", m.target_robot_id},
              {"shot_seq", m.shot_seq},
              {"zone", m.zone},
              {"confidence", 1.0}}
      .dump();
}

const MatchPlayer* MatchState::find(const std::string& robot_id) const {
  for (const auto& p : players)
    if (p.robot_id == robot_id) return &p;
  return nullptr;
}

std::string encode(const MatchState& m) {
  json players = json::array();
  for (const auto& p : m.players) {
    json j{{"robot_id", p.robot_id}, {"hp", p.hp},       {"hp_max", p.hp_max},
           {"alive", p.alive},       {"score", p.score}};
    if (!p.name.empty()) j["name"] = p.name;
    if (p.colour) j["colour"] = to_hex(*p.colour);
    players.push_back(std::move(j));
  }
  json j{{"v", 1},
         {"ts_ms", m.ts_ms},
         {"room_id", m.room_id ? json(*m.room_id) : json(nullptr)},
         {"phase", m.phase ? json(*m.phase) : json(nullptr)},
         {"players", players}};
  if (m.ends_at_ms) j["ends_at_ms"] = *m.ends_at_ms;
  return j.dump();
}

namespace {
template <typename F>
auto tolerant(const std::string& s, F f) -> decltype(f(json{})) {
  try {
    const json j = json::parse(s);
    if (!j.is_object()) return std::nullopt;
    return f(j);
  } catch (const std::exception&) {
    return std::nullopt;
  }
}
double clamp1(double v) { return v < -1 ? -1 : (v > 1 ? 1 : v); }
}  // namespace

std::optional<SimInput> decode_sim_input(const std::string& s) {
  return tolerant(s, [](const json& j) -> std::optional<SimInput> {
    SimInput m;
    m.ts_ms = j.at("ts_ms").get<int64_t>();
    m.throttle = clamp1(j.at("throttle").get<double>());
    m.turn = clamp1(j.at("turn").get<double>());
    m.yaw_cdeg = j.at("yaw_cdeg").get<int16_t>();
    m.pitch_cdeg = j.at("pitch_cdeg").get<int16_t>();
    return m;
  });
}

std::optional<SimFire> decode_sim_fire(const std::string& s) {
  return tolerant(s, [](const json& j) -> std::optional<SimFire> {
    return SimFire{j.at("ts_ms").get<int64_t>(), j.at("shot_seq").get<uint32_t>()};
  });
}

std::optional<WorldSnapshot> decode_world(const std::string& s) {
  return tolerant(s, [](const json& j) -> std::optional<WorldSnapshot> {
    WorldSnapshot w;
    w.ts_ms = j.at("ts_ms").get<int64_t>();
    w.layout = j.value("layout", std::string());
    for (const auto& r : j.at("robots")) {
      TankState t;
      t.robot_id = r.at("robot_id").get<std::string>();
      t.x_m = r.at("x_m").get<double>();
      t.z_m = r.at("z_m").get<double>();
      t.heading_cdeg = r.at("heading_cdeg").get<int32_t>();
      t.yaw_cdeg = r.at("yaw_cdeg").get<int16_t>();
      t.pitch_cdeg = r.at("pitch_cdeg").get<int16_t>();
      if (r.contains("colour"))
        if (auto c = from_hex(r["colour"].get<std::string>())) t.colour = *c;
      if (r.contains("hit_ms")) t.hit_ms = r["hit_ms"].get<int64_t>();
      w.robots.push_back(std::move(t));
    }
    for (const auto& d : j.at("darts"))
      w.darts.push_back({d.at("id").get<uint32_t>(), d.at("x_m").get<double>(), d.at("y_m").get<double>(),
                         d.at("z_m").get<double>()});
    return w;
  });
}

std::optional<RefereeHit> decode_referee_hit(const std::string& s) {
  return tolerant(s, [](const json& j) -> std::optional<RefereeHit> {
    RefereeHit h;
    h.ts_ms = j.at("ts_ms").get<int64_t>();
    h.shooter_robot_id = j.at("shooter_robot_id").get<std::string>();
    h.target_robot_id = j.at("target_robot_id").get<std::string>();
    h.shot_seq = j.at("shot_seq").get<uint32_t>();
    h.zone = j.value("zone", std::string("HULL"));
    return h;
  });
}

std::optional<MatchState> decode_match_state(const std::string& s) {
  return tolerant(s, [](const json& j) -> std::optional<MatchState> {
    MatchState m;
    const auto& pl = j.at("players");
    if (!pl.is_array()) return std::nullopt;
    if (j.contains("ts_ms") && j["ts_ms"].is_number_integer()) m.ts_ms = j["ts_ms"].get<int64_t>();
    if (j.contains("room_id") && j["room_id"].is_string()) m.room_id = j["room_id"].get<std::string>();
    if (j.contains("phase") && j["phase"].is_string()) m.phase = j["phase"].get<std::string>();
    if (j.contains("ends_at_ms") && j["ends_at_ms"].is_number_integer())
      m.ends_at_ms = j["ends_at_ms"].get<int64_t>();
    for (const auto& p : pl) {
      try {
        MatchPlayer mp;
        mp.robot_id = p.at("robot_id").get<std::string>();
        mp.hp_max = std::max(1, p.value("hp_max", 1));
        mp.hp = std::clamp(p.value("hp", 0), 0, mp.hp_max);
        mp.alive = p.value("alive", mp.hp > 0);
        mp.score = std::max(0, p.value("score", 0));
        if (p.contains("name") && p["name"].is_string()) mp.name = p["name"].get<std::string>();
        if (p.contains("colour") && p["colour"].is_string()) mp.colour = from_hex(p["colour"].get<std::string>());
        m.players.push_back(std::move(mp));
      } catch (const std::exception&) {
        // skip a malformed entry, keep the rest
      }
    }
    return m;
  });
}

}  // namespace mobturret::sim
