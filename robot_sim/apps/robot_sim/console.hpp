// Local stdin console (Phase 1 only): stand-in for the Phase 3 WebRTC
// data channel + fault injection. Never reachable over MQTT.
#pragma once

#include <functional>
#include <string>

#include "mobturret/robot.hpp"
#include "mobturret/sim/sim_turret.hpp"

namespace robot_sim {

class Console {
 public:
  Console(mobturret::Robot& robot, mobturret::sim::SimTurret& turret,
          std::function<void(int)> disconnect_for, std::function<void()> quit)
      : robot_(robot), turret_(turret), disconnect_for_(std::move(disconnect_for)), quit_(std::move(quit)) {}

  // Execute one command line; returns the text to print.
  std::string handle(const std::string& line);

  static const char* help();

 private:
  mobturret::Robot& robot_;
  mobturret::sim::SimTurret& turret_;
  std::function<void(int)> disconnect_for_;
  std::function<void()> quit_;
};

}  // namespace robot_sim
