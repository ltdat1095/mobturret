#include "console.hpp"

#include <sstream>

namespace robot_sim {
namespace {

bool parse_long(std::istringstream& in, long min, long max, long& out) {
  std::string tok;
  if (!(in >> tok)) return false;
  try {
    size_t used = 0;
    out = std::stol(tok, &used);
    return used == tok.size() && out >= min && out <= max;
  } catch (const std::exception&) {
    return false;
  }
}

}  // namespace

const char* Console::help() {
  return "commands:\n"
         "  target <yaw_cdeg> <pitch_cdeg>   aim (MANUAL only)\n"
         "  fire [ms]                        fire request, default 100 ms -> evt/fire\n"
         "  estop                            emergency stop (cleared by the next applied desired)\n"
         "  disconnect <sec>                 drop MQTT (LWT -> OFFLINE), reconnect after <sec>\n"
         "  battery_low | overtemp | stall   inject fault\n"
         "  servo_fault <id>                 inject servo fault (1 = yaw, 2 = pitch)\n"
         "  clear [battery_low|overtemp|stall|servo_fault <id>]   clear one fault, or all\n"
         "  status | help | quit";
}

std::string Console::handle(const std::string& line) {
  std::istringstream in(line);
  std::string cmd;
  if (!(in >> cmd)) return "";
  long a = 0, b = 0;

  if (cmd == "help") return help();
  if (cmd == "status") return robot_.describe();
  if (cmd == "quit" || cmd == "exit") {
    quit_();
    return "bye";
  }
  if (cmd == "target") {
    if (!parse_long(in, -32768, 32767, a) || !parse_long(in, -32768, 32767, b))
      return "usage: target <yaw_cdeg> <pitch_cdeg>";
    return robot_.target(static_cast<int16_t>(a), static_cast<int16_t>(b))
               ? "target set (clamped to the mechanical range)"
               : "target ignored: only accepted in MANUAL without e-stop";
  }
  if (cmd == "fire") {
    a = 100;
    if (in >> std::ws && in.peek() != EOF && !parse_long(in, 1, 65535, a)) return "usage: fire [1..65535 ms]";
    const auto r = robot_.fire(static_cast<uint16_t>(a));
    return "shot_seq " + std::to_string(r.shot_seq) + ": " +
           (r.refused ? std::string("REFUSED ") + mobturret::to_string(*r.refused) : std::string("FIRED"));
  }
  if (cmd == "estop") {
    robot_.estop();
    return "e-stop latched";
  }
  if (cmd == "disconnect") {
    if (!parse_long(in, 0, 3600, a)) return "usage: disconnect <0..3600 sec>";
    disconnect_for_(static_cast<int>(a));
    return "dropping MQTT for " + std::to_string(a) + " s";
  }
  if (cmd == "battery_low") { turret_.inject_battery_low(true); return "fault battery_low on"; }
  if (cmd == "overtemp") { turret_.inject_overtemp(true); return "fault overtemp on"; }
  if (cmd == "stall") { turret_.inject_stall(true); return "fault stall on"; }
  if (cmd == "servo_fault") {
    if (!parse_long(in, 0, 253, a)) return "usage: servo_fault <0..253>";
    turret_.inject_servo_fault(static_cast<uint8_t>(a), true);
    return "fault servo_fault " + std::to_string(a) + " on";
  }
  if (cmd == "clear") {
    std::string what;
    if (!(in >> what) || what == "all") { turret_.clear_faults(); return "all faults cleared"; }
    if (what == "battery_low") turret_.inject_battery_low(false);
    else if (what == "overtemp") turret_.inject_overtemp(false);
    else if (what == "stall") turret_.inject_stall(false);
    else if (what == "servo_fault") {
      if (!parse_long(in, 0, 253, a)) return "usage: clear servo_fault <id>";
      turret_.inject_servo_fault(static_cast<uint8_t>(a), false);
    } else {
      return "unknown fault " + what;
    }
    return "cleared " + what;
  }
  return "unknown command '" + cmd + "' (try help)";
}

}  // namespace robot_sim
