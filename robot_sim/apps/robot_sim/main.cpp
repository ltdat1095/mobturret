// robot_sim: core/ control plane + sim/SimTurret + local console.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <iostream>
#include <regex>
#include <sstream>
#include <thread>

#include <CLI/CLI.hpp>
#include <spdlog/spdlog.h>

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
  std::string robot_id, broker = "tcp://localhost:1883", username, password, faults, log_level = "info";
  double telemetry_hz = 2.0;
  int32_t slew = 3000;
  int ammo = 12;
  app.add_option("--robot-id", robot_id, "Provisioned robot UUID")->envname("ROBOT_ID")->required();
  app.add_option("--broker", broker, "MQTT broker URL")->envname("BROKER_URL")->capture_default_str();
  app.add_option("--username", username, "MQTT username (default: robot id)")->envname("MQTT_USERNAME");
  app.add_option("--password", password, "MQTT password")->envname("MQTT_PASSWORD");
  app.add_option("--telemetry-hz", telemetry_hz, "Telemetry rate until desired config.telemetry_hz sets it")
      ->envname("TELEMETRY_HZ")->check(CLI::Range(0.2, 10.0))->capture_default_str();
  app.add_option("--slew-cdeg-s", slew, "Servo slew rate (cdeg/s)")
      ->envname("SLEW_CDEG_S")->check(CLI::Range(1, 36000))->capture_default_str();
  app.add_option("--ammo", ammo, "Initial ammo (-1 = unlimited) until desired rules.ammo_left sets it")
      ->check(CLI::Range(-1, 1000000))->capture_default_str();
  app.add_option("--faults", faults, "Faults at start, comma list: battery_low,overtemp,stall,servo_fault:<id>")
      ->envname("FAULTS");
  app.add_option("--log-level", log_level, "trace|debug|info|warn|error")->envname("LOG_LEVEL")->capture_default_str();
  CLI11_PARSE(app, argc, argv);

  spdlog::set_level(spdlog::level::from_str(log_level));
  static const std::regex uuid_re("^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$");
  if (!std::regex_match(robot_id, uuid_re)) {
    std::cerr << "--robot-id / ROBOT_ID must be a lowercase UUID, got '" << robot_id << "'\n";
    return 2;
  }
  if (username.empty()) username = robot_id;

  mobturret::sim::SimConfig sim_cfg;
  sim_cfg.slew_cdeg_s = slew;
  mobturret::sim::SimTurret turret(sim_cfg, steady_ms);

  mobturret::ControlPlane control({broker, robot_id, username, password});

  mobturret::RobotConfig robot_cfg;
  robot_cfg.firmware_version = std::string("robot_sim-") + ROBOT_SIM_VERSION;
  robot_cfg.telemetry_hz = telemetry_hz;
  if (ammo >= 0) robot_cfg.initial_ammo = static_cast<uint32_t>(ammo);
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
  std::istringstream fl(faults);
  for (std::string f; std::getline(fl, f, ',');) {
    if (f.empty()) continue;
    std::replace(f.begin(), f.end(), ':', ' ');
    spdlog::info("startup fault: {}", console.handle(f));
  }

  std::signal(SIGINT, on_signal);
  std::signal(SIGTERM, on_signal);

  spdlog::info("robot_sim {} robot_id={} broker={}", ROBOT_SIM_VERSION, robot_id, broker);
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
