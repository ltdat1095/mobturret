#include "mobturret/rtc_bridge.hpp"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>

namespace mobturret {
namespace {
using json = nlohmann::json;

std::string lease_reason(const std::string& error) {
  if (error.find("expir") != std::string::npos) return "EXPIRED";
  if (error.find("signature") != std::string::npos || error.find("key") != std::string::npos)
    return "BAD_SIGNATURE";
  return "MALFORMED";
}
}  // namespace

RtcBridge::RtcBridge(Robot& robot, std::string robot_id, std::unique_ptr<RtcSession> session, Verify verify,
                     Publish publish, Clock unix_now_ms, RtcBridgeConfig cfg)
    : robot_(robot),
      robot_id_(std::move(robot_id)),
      session_(std::move(session)),
      verify_(std::move(verify)),
      publish_(std::move(publish)),
      now_ms_(std::move(unix_now_ms)),
      cfg_(cfg) {}

void RtcBridge::start() {
  if (!session_) {
    spdlog::error("rtc: no session (built without WebRTC support?)");
    return;
  }
  session_->set_signal_out([this](const std::string& payload) {
    publish_("signal/out", payload, 1, false);
  });
  session_->set_message_handler([this](const std::string& channel, const std::string& payload) {
    on_message(channel, payload);
  });
  // The gate runs inside Robot (main loop); it reads main-loop state only.
  robot_.set_lease_gate([this] { return lease_valid(); });
  session_->start();
  spdlog::info("rtc: session started (waiting for the app to say hello)");
}

void RtcBridge::on_signal(const std::string& payload) {
  if (!session_) return;
  session_->on_signal(payload);
}

void RtcBridge::on_message(const std::string& channel, const std::string& payload) {
  std::lock_guard<std::mutex> lk(inbox_m_);
  inbox_.emplace_back(channel, payload);
}

void RtcBridge::tick() {
  std::deque<std::pair<std::string, std::string>> inbox;
  {
    std::lock_guard<std::mutex> lk(inbox_m_);
    inbox.swap(inbox_);
  }
  for (const auto& [channel, payload] : inbox) handle(channel, payload);

  const int64_t now = now_ms_();
  if (lease_valid_ && now >= lease_exp_ms_) {
    lease_valid_ = false;
    have_goal_ = false;
    robot_.force_safe("controller lease expired");
  }
  apply_aim(now);
  apply_drive(now);
  if (session_ && session_->connected() && now - last_status_ms_ >= cfg_.status_period_ms) send_status(now);
  last_tick_ms_ = now;
}

bool RtcBridge::lease_valid() const { return lease_valid_ && now_ms_() < lease_exp_ms_; }

std::string RtcBridge::describe() const {
  std::string s = "lease=";
  if (lease_seq_ == 0) s += "none";
  else if (!lease_valid()) s += "invalid";
  else s += "valid controller=" + lease_controller_ + " seq=" + std::to_string(lease_seq_);
  return s;
}

void RtcBridge::handle(const std::string& channel, const std::string& payload) {
  json m;
  try {
    m = json::parse(payload);
  } catch (const std::exception& e) {
    spdlog::warn("rtc: bad {} message: {}", channel, e.what());
    return;
  }
  if (!m.is_object()) return;
  const std::string type = m.value("type", "");
  try {
    if (channel == "fire" && type == "lease") {
      handle_lease(m.value("lease", ""));
    } else if (channel == "fire" && type == "fire") {
      handle_fire(m.at("seq").get<int64_t>());
    } else if (channel == "control" && type == "aim") {
      // throttle / turn are optional (turret-only clients): missing = 0.
      handle_aim(m.at("seq").get<int64_t>(), m.at("yaw").get<double>(), m.at("pitch").get<double>(),
                 m.value("throttle", 0.0), m.value("turn", 0.0));
    } else {
      spdlog::debug("rtc: ignored '{}' on {}", type, channel);  // tolerant consumer
    }
  } catch (const json::exception& e) {
    spdlog::warn("rtc: malformed {} on {}: {}", type, channel, e.what());
  }
}

void RtcBridge::handle_lease(const std::string& token) {
  LeaseVerifier::Lease lease;
  std::string error;
  auto nack = [this](const std::string& reason) {
    send("fire", json{{"v", 1}, {"type", "lease_ack"}, {"ok", false},
                      {"lease_exp_ms", lease_valid() ? lease_exp_ms_ : 0}, {"reason", reason}}
                     .dump());
  };
  if (!verify_(token, lease, error)) {
    spdlog::error("rtc: lease rejected: {}", error);
    nack(lease_reason(error));
    return;
  }
  if (lease.robot_id != robot_id_) {
    spdlog::error("rtc: lease is for another robot ({})", lease.robot_id);
    nack("WRONG_ROBOT");
    return;
  }
  if (lease.seq <= lease_seq_) {
    spdlog::debug("rtc: stale lease (seq {} <= {})", lease.seq, lease_seq_);
    nack("STALE_SEQ");
    return;
  }
  if (lease.exp_ms <= now_ms_()) {
    nack("EXPIRED");
    return;
  }
  const bool fresh = !lease_valid();
  lease_seq_ = lease.seq;
  lease_exp_ms_ = lease.exp_ms;
  lease_controller_ = lease.controller;
  lease_valid_ = true;
  if (fresh) spdlog::info("rtc: lease accepted (controller={} seq={})", lease.controller, lease.seq);
  send("fire", json{{"v", 1}, {"type", "lease_ack"}, {"ok", true}, {"lease_exp_ms", lease_exp_ms_}}.dump());
}

void RtcBridge::handle_aim(int64_t seq, double yaw, double pitch, double throttle, double turn) {
  if (seq <= aim_seq_) return;  // reordered on the unordered channel
  auto bad = [](double v) { return !std::isfinite(v) || std::abs(v) > 1; };
  if (bad(yaw) || bad(pitch) || bad(throttle) || bad(turn)) return;  // whole message dropped
  aim_seq_ = seq;
  last_aim_ms_ = now_ms_();
  yaw_rate_ = yaw;
  pitch_rate_ = pitch;
  throttle_ = throttle;
  turn_ = turn;
}

void RtcBridge::apply_drive(int64_t now) {
  // Same gates as aim (lease, dead-man), plus Robot::drive_allowed (MANUAL,
  // no e-stop, hp > 0, match_phase absent or LIVE).
  Drive d;
  const bool alive = last_aim_ms_ > 0 && now - last_aim_ms_ <= cfg_.deadman_ms;
  if (lease_valid() && alive && robot_.drive_allowed()) d = {throttle_, turn_};
  std::lock_guard<std::mutex> lk(drive_m_);
  applied_ = d;
}

Drive RtcBridge::applied_drive() const {
  std::lock_guard<std::mutex> lk(drive_m_);
  return applied_;
}

void RtcBridge::apply_aim(int64_t now) {
  if (robot_.rate_capable()) {
    // Real turret (wheel-mode servo): pass the rates straight through,
    // zero unless the lease is valid and `aim` is fresh (dead-man).
    const bool alive = lease_valid() && last_aim_ms_ > 0 && now - last_aim_ms_ <= cfg_.deadman_ms;
    robot_.rate(alive ? yaw_rate_ : 0, alive ? pitch_rate_ : 0);
    return;
  }
  if (!lease_valid()) {
    have_goal_ = false;
    return;
  }
  const bool alive = last_aim_ms_ > 0 && now - last_aim_ms_ <= cfg_.deadman_ms;
  const double yr = alive ? yaw_rate_ : 0, pr = alive ? pitch_rate_ : 0;
  const auto snap = robot_.snapshot();
  if (!alive || (yr == 0 && pr == 0)) {
    if (have_goal_ && !alive) {
      // Dead-man: hold where we are now.
      robot_.target(snap.yaw_cdeg, snap.pitch_cdeg);
      have_goal_ = false;
    }
    return;
  }
  if (!have_goal_) {
    yaw_goal_ = snap.yaw_cdeg;
    pitch_goal_ = snap.pitch_cdeg;
    have_goal_ = true;
  }
  const double dt = std::clamp<double>(static_cast<double>(now - last_tick_ms_) / 1000.0, 0.0, 0.2);
  const double lead = cfg_.max_lead_cdeg;
  yaw_goal_ = std::clamp(yaw_goal_ + yr * cfg_.max_rate_cdeg_s * dt, snap.yaw_cdeg - lead, snap.yaw_cdeg + lead);
  pitch_goal_ =
      std::clamp(pitch_goal_ + pr * cfg_.max_rate_cdeg_s * dt, snap.pitch_cdeg - lead, snap.pitch_cdeg + lead);
  const auto y = static_cast<int16_t>(std::clamp(std::lround(yaw_goal_), -32768L, 32767L));
  const auto p = static_cast<int16_t>(std::clamp(std::lround(pitch_goal_), -32768L, 32767L));
  if (!robot_.target(y, p)) have_goal_ = false;  // not MANUAL / e-stop
}

void RtcBridge::handle_fire(int64_t seq) {
  // Robot::fire applies every rule (lease gate → NO_LEASE, armed, mode,
  // cooldown, ammo) and emits evt/fire.
  const auto r = robot_.fire(cfg_.shot_ms);
  if (on_fire_) on_fire_(!r.refused, r.shot_seq);
  const auto snap = robot_.snapshot();
  json out{{"v", 1}, {"type", "fire_result"}, {"seq", seq}, {"result", r.refused ? "REFUSED" : "FIRED"},
           {"shot_seq", r.shot_seq}};
  if (r.refused) out["refuse_reason"] = to_string(*r.refused);
  out["ammo_left"] = snap.ammo_left ? json(*snap.ammo_left) : json(nullptr);
  send("fire", out.dump());
}

void RtcBridge::send_status(int64_t now) {
  last_status_ms_ = now;
  const auto snap = robot_.snapshot();
  const bool valid = lease_valid();
  json m{{"v", 1},
         {"type", "status"},
         {"ts_ms", now},
         {"mode", to_string(snap.mode)},
         {"armed", snap.armed},
         {"controller", valid ? lease_controller_ : std::string("none")},
         {"lease_exp_ms", valid ? lease_exp_ms_ : 0},
         {"yaw_cdeg", snap.yaw_cdeg},
         {"pitch_cdeg", snap.pitch_cdeg},
         {"ammo_left", snap.ammo_left ? json(*snap.ammo_left) : json(nullptr)},
         {"cooldown_remaining_ms", snap.cooldown_remaining_ms}};
  // Arena fields only when known (a standalone status stays unchanged).
  if (snap.hp) m["hp"] = *snap.hp;
  if (snap.match_phase) m["match_phase"] = *snap.match_phase;
  if (pose_src_)
    if (auto p = pose_src_())
      m["pose"] = {{"x_m", p->x_m}, {"z_m", p->z_m}, {"heading_cdeg", p->heading_cdeg}};
  send("control", m.dump());
}

void RtcBridge::send(const std::string& channel, const std::string& payload) {
  if (session_) session_->send(channel, payload);
}

}  // namespace mobturret
