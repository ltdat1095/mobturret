include(GoogleTest)

add_executable(robot_sim_tests
  test_desired_state.cpp
  test_rule_enforcer.cpp
  test_sim_turret.cpp
  test_sim_camera.cpp
  test_robot.cpp
  test_config.cpp
  test_rtc_bridge.cpp
  test_h264_encoder.cpp
)
# Contract fixtures (contracts/mqtt/examples). Outside the Docker build
# context, so tests that need them skip when the folder is absent.
target_compile_definitions(robot_sim_tests PRIVATE
  MOBTURRET_CONTRACTS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../contracts")
target_link_libraries(robot_sim_tests PRIVATE mobturret_core mobturret_sim robot_sim_config GTest::gtest_main)
gtest_discover_tests(robot_sim_tests)
