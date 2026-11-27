include(GoogleTest)

add_executable(robot_sim_tests
  test_desired_state.cpp
  test_rule_enforcer.cpp
  test_sim_turret.cpp
  test_robot.cpp
)
# Contract fixtures (contracts/mqtt/examples). Outside the Docker build
# context, so tests that need them skip when the folder is absent.
target_compile_definitions(robot_sim_tests PRIVATE
  MOBTURRET_CONTRACTS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../contracts")
target_link_libraries(robot_sim_tests PRIVATE mobturret_core mobturret_sim GTest::gtest_main)
gtest_discover_tests(robot_sim_tests)
