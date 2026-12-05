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
  src/lease_verifier.cpp
  src/rtc_session.cpp
  src/rtc_bridge.cpp
  src/h264_encoder.cpp
  src/video_streamer.cpp
  src/v4l2_camera.cpp
)
target_include_directories(mobturret_core PUBLIC include)
target_link_libraries(mobturret_core
  PUBLIC nlohmann_json::nlohmann_json
  PRIVATE PahoMqttCpp::paho-mqttpp3 spdlog::spdlog Threads::Threads
          OpenSSL::Crypto
)

if(MOBTURRET_ENABLE_RTC)
  target_compile_definitions(mobturret_core PUBLIC MOBTURRET_ENABLE_RTC)
  target_link_libraries(mobturret_core PRIVATE datachannel)
endif()

if(MOBTURRET_ENABLE_VIDEO)
  target_compile_definitions(mobturret_core PUBLIC MOBTURRET_ENABLE_VIDEO)
  target_link_libraries(mobturret_core PRIVATE PkgConfig::X264)
endif()

if(MOBTURRET_ENABLE_V4L2)
  target_compile_definitions(mobturret_core PUBLIC MOBTURRET_ENABLE_V4L2)
  target_link_libraries(mobturret_core PRIVATE PkgConfig::JPEG)
endif()
