// The robot's single MQTT control-plane connection (Mosquitto in
// Phase 1, AWS IoT Core / arena edge later).
//
// - LWT turret/{id}/status = {"v":1,"state":"OFFLINE"} (QoS 1, retained)
// - ONLINE (retained) right after every connect, then subscribe state/desired
// - reconnects from poll(); clean shutdown publishes OFFLINE itself
//
// Only these topics are used: subscribe state/desired; publish
// state/reported, telemetry, status, evt/*. Extra subscriptions (absolute
// topics, e.g. the simulated arena's sim/arena/world) and publish_topic()
// are opt-in for the integrator.
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace mobturret {

struct ControlPlaneConfig {
  std::string broker_url;  // tcp://host:1883, or ssl://host:8883 (TLS, server cert + host name verified)
  std::string robot_id;    // also the MQTT client id (IoT Core: = thing name)
  std::string username;    // Phase 1: = robot_id; empty with a client cert
  std::string password;
  std::string ca_file;     // ssl:// only; empty = system trust store
  std::string cert_file;   // ssl:// only; client cert + key (mTLS), both or neither
  std::string key_file;
  int keepalive_s = 30;    // AWS IoT Core minimum (it treats 1..29 as 30)
  int retry_s = 2;
  // Subscribe to turret/{id}/signal/in (the WebRTC signalling channel of
  // the real-time plane, design.md §3.4). Off unless the RTC session is on.
  bool signal_in = false;
  // Extra absolute topics to subscribe on every connect (QoS 0); messages
  // go to set_on_message(). Empty = none.
  std::vector<std::string> extra_subscriptions;
};

class ControlPlane {
 public:
  explicit ControlPlane(ControlPlaneConfig cfg);
  ~ControlPlane();
  ControlPlane(const ControlPlane&) = delete;
  ControlPlane& operator=(const ControlPlane&) = delete;

  // Set before the first poll(). Both run inside poll(), on its thread.
  void set_on_connected(std::function<void()> cb);
  void set_on_desired(std::function<void(const std::string& payload)> cb);
  // Signalling messages from the app (turret/{id}/signal/in). Only delivered
  // when ControlPlaneConfig::signal_in is set.
  void set_on_signal(std::function<void(const std::string& payload)> cb);
  // Messages on ControlPlaneConfig::extra_subscriptions (exact topics; no
  // wildcards). Like the others: queued by the paho callback, delivered in
  // poll().
  void set_on_message(std::function<void(const std::string& topic, const std::string& payload)> cb);

  // Drive (re)connection. Call periodically from one thread.
  void poll();

  // Fault injection: publish the LWT payload (retained OFFLINE), drop the
  // connection, stay offline for `seconds`, then reconnect. Thread-safe;
  // executed by the next poll().
  void drop_for(int seconds);

  // Publish under turret/{id}/<subtopic>. False if not connected.
  bool publish(const std::string& subtopic, const std::string& payload, int qos, bool retain);
  // Publish under an absolute topic (e.g. sim/arena/{id}/input). False if not connected.
  bool publish_topic(const std::string& topic, const std::string& payload, int qos, bool retain);

  bool connected() const;

  // Publish OFFLINE (retained) and disconnect cleanly.
  void shutdown();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace mobturret
