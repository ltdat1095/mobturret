// The robot's single MQTT control-plane connection (Mosquitto in
// Phase 1, AWS IoT Core / arena edge later).
//
// - LWT turret/{id}/status = {"v":1,"state":"OFFLINE"} (QoS 1, retained)
// - ONLINE (retained) right after every connect, then subscribe state/desired
// - reconnects from poll(); clean shutdown publishes OFFLINE itself
//
// Only these topics are used: subscribe state/desired; publish
// state/reported, telemetry, status, evt/*.
#pragma once

#include <functional>
#include <memory>
#include <string>

namespace mobturret {

struct ControlPlaneConfig {
  std::string broker_url;  // tcp://host:1883
  std::string robot_id;    // also the MQTT client id
  std::string username;    // Phase 1: = robot_id
  std::string password;
  int keepalive_s = 10;
  int retry_s = 2;
};

class ControlPlane {
 public:
  explicit ControlPlane(ControlPlaneConfig cfg);
  ~ControlPlane();
  ControlPlane(const ControlPlane&) = delete;
  ControlPlane& operator=(const ControlPlane&) = delete;

  // Set before the first poll(). on_desired runs on the MQTT thread.
  void set_on_connected(std::function<void()> cb);
  void set_on_desired(std::function<void(const std::string& payload)> cb);

  // Drive (re)connection. Call periodically from one thread.
  void poll();

  // Fault injection: drop the connection so the broker publishes the LWT
  // (MQTT v5 "disconnect with will message"), stay offline for `seconds`,
  // then reconnect. Thread-safe; executed by the next poll().
  void drop_for(int seconds);

  // Publish under turret/{id}/<subtopic>. False if not connected.
  bool publish(const std::string& subtopic, const std::string& payload, int qos, bool retain);

  bool connected() const;

  // Publish OFFLINE (retained) and disconnect cleanly.
  void shutdown();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace mobturret
