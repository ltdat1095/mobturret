#include "mobturret/control_plane.hpp"

#include <atomic>
#include <chrono>

#include <mqtt/async_client.h>
#include <spdlog/spdlog.h>

#include "mobturret/payloads.hpp"
#include "mobturret/types.hpp"

namespace mobturret {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

struct ControlPlane::Impl {
  ControlPlaneConfig cfg;
  std::string prefix;  // turret/{id}/
  mqtt::async_client cli;
  std::function<void()> on_connected;
  std::function<void(const std::string&)> on_desired;
  std::atomic<int> drop_request{-1};
  Clock::time_point next_attempt{};
  bool was_connected = false;

  explicit Impl(ControlPlaneConfig c)
      : cfg(std::move(c)),
        prefix("turret/" + cfg.robot_id + "/"),
        cli(cfg.broker_url, cfg.robot_id, mqtt::create_options(MQTTVERSION_5)) {}

  mqtt::connect_options connect_options() const {
    auto lwt = mqtt::message(prefix + "status", status_payload(false, std::nullopt).dump(), 1, true);
    auto b = mqtt::connect_options_builder()
                 .mqtt_version(MQTTVERSION_5)
                 .clean_session(false)  // v3 flag; must be off for v5
                 .clean_start(true)     // state is re-derived from retained desired
                 .keep_alive_interval(std::chrono::seconds(cfg.keepalive_s))
                 .connect_timeout(5s)
                 .will(std::move(lwt));
    if (!cfg.username.empty()) b.user_name(cfg.username);
    if (!cfg.password.empty()) b.password(cfg.password);
    return b.finalize();
  }

  bool try_connect() {
    try {
      cli.connect(connect_options())->wait();
      cli.publish(prefix + "status", status_payload(true, unix_ms()).dump(), 1, true)->wait_for(5s);
      cli.subscribe(prefix + "state/desired", 1)->wait_for(5s);
      spdlog::info("connected to {} as {}", cfg.broker_url, cfg.robot_id);
      was_connected = true;
      if (on_connected) on_connected();
      return true;
    } catch (const mqtt::exception& e) {
      spdlog::warn("connect to {} failed: {}", cfg.broker_url, e.what());
      if (cli.is_connected()) {
        try { cli.disconnect()->wait_for(2s); } catch (const mqtt::exception&) {}
      }
      return false;
    }
  }
};

ControlPlane::ControlPlane(ControlPlaneConfig cfg) : impl_(std::make_unique<Impl>(std::move(cfg))) {
  impl_->cli.set_connection_lost_handler([](const std::string& cause) {
    spdlog::warn("MQTT connection lost{}{}", cause.empty() ? "" : ": ", cause);
  });
  impl_->cli.set_message_callback([this](mqtt::const_message_ptr msg) {
    if (msg->get_topic() == impl_->prefix + "state/desired" && impl_->on_desired)
      impl_->on_desired(msg->to_string());
  });
}

ControlPlane::~ControlPlane() = default;

void ControlPlane::set_on_connected(std::function<void()> cb) { impl_->on_connected = std::move(cb); }
void ControlPlane::set_on_desired(std::function<void(const std::string&)> cb) {
  impl_->on_desired = std::move(cb);
}

void ControlPlane::poll() {
  Impl& p = *impl_;
  const auto now = Clock::now();

  const int drop = p.drop_request.exchange(-1);
  if (drop >= 0) {
    if (p.cli.is_connected()) {
      try {
        auto opts = mqtt::disconnect_options_builder()
                        .reason_code(mqtt::ReasonCode::DISCONNECT_WITH_WILL_MESSAGE)
                        .finalize();
        p.cli.disconnect(opts)->wait_for(2s);
      } catch (const mqtt::exception& e) {
        spdlog::warn("drop: {}", e.what());
      }
    }
    p.next_attempt = now + std::chrono::seconds(drop);
    spdlog::warn("fault injection: MQTT dropped for {} s", drop);
    return;
  }

  if (p.cli.is_connected()) return;
  if (p.was_connected) {
    p.was_connected = false;
    spdlog::warn("offline; reconnecting");
  }
  if (now < p.next_attempt) return;
  if (!p.try_connect()) p.next_attempt = Clock::now() + std::chrono::seconds(p.cfg.retry_s);
}

void ControlPlane::drop_for(int seconds) { impl_->drop_request = seconds < 0 ? 0 : seconds; }

bool ControlPlane::publish(const std::string& subtopic, const std::string& payload, int qos, bool retain) {
  if (!impl_->cli.is_connected()) return false;
  try {
    impl_->cli.publish(impl_->prefix + subtopic, payload.data(), payload.size(), qos, retain);
    return true;
  } catch (const mqtt::exception& e) {
    spdlog::warn("publish {} failed: {}", subtopic, e.what());
    return false;
  }
}

bool ControlPlane::connected() const { return impl_->cli.is_connected(); }

void ControlPlane::shutdown() {
  Impl& p = *impl_;
  if (!p.cli.is_connected()) return;
  try {
    p.cli.publish(p.prefix + "status", status_payload(false, unix_ms()).dump(), 1, true)->wait_for(2s);
    p.cli.disconnect()->wait_for(2s);
    spdlog::info("published OFFLINE and disconnected");
  } catch (const mqtt::exception& e) {
    spdlog::warn("shutdown: {}", e.what());
  }
}

}  // namespace mobturret
