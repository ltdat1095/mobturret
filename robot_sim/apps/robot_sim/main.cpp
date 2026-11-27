// robot_sim: core/ control plane + sim/SimTurret + local console.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <iostream>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <thread>

#include <CLI/CLI.hpp>
#include <spdlog/spdlog.h>

#include "config.hpp"
#include "console.hpp"
#include "mobturret/control_plane.hpp"
#include "mobturret/robot.hpp"
#include "mobturret/sim/sim_turret.hpp"

namespace {

std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop = true; }

int64_t steady_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

}  // namespace

int main(int argc, char** argv) {
  CLI::App app{"robot_sim — MobTurret software robot (" ROBOT_SIM_VERSION ")"};
  robot_sim::Options o;
  robot_sim::add_options(app, o);
  CLI11_PARSE(app, argc, argv);

  spdlog::set_level(spdlog::level::from_str(o.log_level));
  static const std::regex uuid_re("^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$");
  if (!std::regex_match(o.robot_id, uuid_re)) {
    std::cerr << "--robot-id / ROBOT_ID must be a lowercase UUID, got '" << o.robot_id << "'\n";
    return 2;
  }
  mobturret::ControlPlaneConfig cp_cfg;
  try {
    cp_cfg = robot_sim::control_plane_config(o);
  } catch (const std::invalid_argument& e) {
    std::cerr << e.what() << "\n";
    return 2;
  }
  if (!cp_cfg.cert_file.empty() && (!o.username.empty() || !o.password.empty()))
    spdlog::warn("client certificate given: MQTT_USERNAME / MQTT_PASSWORD are not sent");

  mobturret::sim::SimConfig sim_cfg;
  sim_cfg.slew_cdeg_s = o.slew;
  mobturret::sim::SimTurret turret(sim_cfg, steady_ms);

  mobturret::ControlPlane control(cp_cfg);

  mobturret::RobotConfig robot_cfg;
  robot_cfg.firmware_version = std::string("robot_sim-") + ROBOT_SIM_VERSION;
  robot_cfg.telemetry_hz = o.telemetry_hz;
  if (o.ammo >= 0) robot_cfg.initial_ammo = static_cast<uint32_t>(o.ammo);
  mobturret::Robot robot(
      robot_cfg, turret,
      [&control](const std::string& sub, const std::string& payload, int qos, bool retain) {
        return control.publish(sub, payload, qos, retain);
      },
      steady_ms);

  control.set_on_connected([&robot] { robot.on_connected(); });
  control.set_on_desired([&robot](const std::string& p) { robot.on_desired(p); });

  robot_sim::Console console(
      robot, turret, [&control](int sec) { control.drop_for(sec); }, [] { g_stop = true; });

  // FAULTS / --faults reuse the console commands ("servo_fault:2" -> "servo_fault 2").
  std::istringstream fl(o.faults);
  for (std::string f; std::getline(fl, f, ',');) {
    if (f.empty()) continue;
    std::replace(f.begin(), f.end(), ':', ' ');
    spdlog::info("startup fault: {}", console.handle(f));
  }

  std::signal(SIGINT, on_signal);
  std::signal(SIGTERM, on_signal);

  spdlog::info("robot_sim {} robot_id={} broker={}{}", ROBOT_SIM_VERSION, o.robot_id, cp_cfg.broker_url,
               cp_cfg.cert_file.empty() ? "" : " (client certificate)");
  std::cout << robot_sim::Console::help() << std::endl;

  // Detached: std::getline cannot be interrupted; the process exit ends it.
  std::thread([&console] {
    for (std::string line; !g_stop && std::getline(std::cin, line);) {
      const std::string out = console.handle(line);
      if (!out.empty()) std::cout << out << std::endl;
    }
    if (!g_stop) spdlog::info("stdin closed; console disabled (robot keeps running)");
  }).detach();

  while (!g_stop) {
    control.poll();
    robot.tick();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }

  spdlog::info("shutting down");
  control.shutdown();
  return 0;
}
