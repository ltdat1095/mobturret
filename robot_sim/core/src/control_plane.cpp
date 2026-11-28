#include "mobturret/control_plane.hpp"

#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>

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
  std::function<void(const std::string&)> on_signal;
  std::function<void(const std::string&, const std::string&)> on_message;
  std::atomic<int> drop_request{-1};
  Clock::time_point next_attempt{};
  bool was_connected = false;
  // Desired payloads from the MQTT thread, handed over in poll(). Calling
  // the handler directly from the paho callback deadlocks: paho holds its
  // own mutex there while the handler may wait for a lock whose holder
  // is publishing (and so waiting for paho's mutex).
  std::mutex inbox_m;
  // kind: 0 = desired state, 1 = signalling message, 2 = extra subscription.
  struct Item {
    int kind;
    std::string topic;
    std::string payload;
  };
  std::deque<Item> inbox;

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
    if (cfg.broker_url.rfind("ssl://", 0) == 0) {
      // TLS version: paho 1.3.9 built against OpenSSL >= 1.1 ignores
      // ssl_version; the floor is OpenSSL's default (TLS 1.2 on Ubuntu 22.04).
      auto ssl = mqtt::ssl_options_builder()
                     .enable_server_cert_auth(true)  // verify the broker's chain
                     .verify(true)                   // and that it matches the host name
                     .error_handler([](const std::string& msg) { spdlog::warn("TLS: {}", msg); });
      if (!cfg.ca_file.empty()) ssl.trust_store(cfg.ca_file);  // else the system store
      if (!cfg.cert_file.empty()) ssl.key_store(cfg.cert_file).private_key(cfg.key_file);
      b.ssl(ssl.finalize());
    }
    return b.finalize();
  }

  bool try_connect() {
    try {
      cli.connect(connect_options())->wait();
      cli.publish(prefix + "status", status_payload(true, unix_ms()).dump(), 1, true)->wait_for(5s);
      cli.subscribe(prefix + "state/desired", 1)->wait_for(5s);
      if (cfg.signal_in) cli.subscribe(prefix + "signal/in", 1)->wait_for(5s);
      for (const auto& t : cfg.extra_subscriptions) cli.subscribe(t, 0)->wait_for(5s);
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
    int kind = -1;
    const std::string& topic = msg->get_topic();
    if (topic == impl_->prefix + "state/desired") kind = 0;
    else if (topic == impl_->prefix + "signal/in") kind = 1;
    else
      for (const auto& t : impl_->cfg.extra_subscriptions)
        if (topic == t) kind = 2;
    if (kind < 0) return;
    std::lock_guard<std::mutex> lk(impl_->inbox_m);
    impl_->inbox.push_back({kind, topic, msg->to_string()});
  });
}

ControlPlane::~ControlPlane() = default;

void ControlPlane::set_on_connected(std::function<void()> cb) { impl_->on_connected = std::move(cb); }
void ControlPlane::set_on_desired(std::function<void(const std::string&)> cb) {
  impl_->on_desired = std::move(cb);
}

void ControlPlane::set_on_signal(std::function<void(const std::string&)> cb) {
  impl_->on_signal = std::move(cb);
}

void ControlPlane::set_on_message(std::function<void(const std::string&, const std::string&)> cb) {
  impl_->on_message = std::move(cb);
}

void ControlPlane::poll() {
  Impl& p = *impl_;
  const auto now = Clock::now();

  std::deque<Impl::Item> inbox;
  {
    std::lock_guard<std::mutex> lk(p.inbox_m);
    inbox.swap(p.inbox);
  }
  for (const auto& item : inbox) {
    if (item.kind == 0) {
      if (p.on_desired) p.on_desired(item.payload);
    } else if (item.kind == 1) {
      if (p.on_signal) p.on_signal(item.payload);
    } else if (p.on_message) {
      p.on_message(item.topic, item.payload);
    }
  }

  const int drop = p.drop_request.exchange(-1);
  if (drop >= 0) {
    if (p.cli.is_connected()) {
      // Ideally MQTT v5 DISCONNECT 0x04 (with will), but paho-mqttpp3 1.2.0
      // never sends the reason code (v3 disconnect struct). Publish the
      // LWT's exact payload instead; consumers see the same retained OFFLINE.
      try {
        p.cli.publish(p.prefix + "status", status_payload(false, std::nullopt).dump(), 1, true)->wait_for(2s);
        p.cli.disconnect()->wait_for(2s);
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

bool ControlPlane::publish_topic(const std::string& topic, const std::string& payload, int qos, bool retain) {
  if (!impl_->cli.is_connected()) return false;
  try {
    impl_->cli.publish(topic, payload.data(), payload.size(), qos, retain);
    return true;
  } catch (const mqtt::exception& e) {
    spdlog::warn("publish {} failed: {}", topic, e.what());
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
