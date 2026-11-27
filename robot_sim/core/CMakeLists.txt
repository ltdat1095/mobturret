# Reusable control-plane library. Must not depend on sim/ or CLI11:
# the real robot's cloud_bridge links this unchanged.
add_library(mobturret_core
  src/types.cpp
  src/desired_state.cpp
  src/rule_enforcer.cpp
  src/telemetry_pub.cpp
  src/payloads.cpp
  src/robot.cpp
  src/control_plane.cpp
)
target_include_directories(mobturret_core PUBLIC include)
target_link_libraries(mobturret_core
  PUBLIC nlohmann_json::nlohmann_json
  PRIVATE PahoMqttCpp::paho-mqttpp3 spdlog::spdlog Threads::Threads
)
