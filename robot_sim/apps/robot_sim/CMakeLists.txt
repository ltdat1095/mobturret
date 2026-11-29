# CLI11 comes from the top-level CMakeLists (system or fetched).

# Flag / env resolution, shared with the unit tests.
add_library(robot_sim_config config.cpp)
target_include_directories(robot_sim_config PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(robot_sim_config PUBLIC mobturret_core CLI11::CLI11)

add_executable(robot_sim main.cpp console.cpp)
target_compile_definitions(robot_sim PRIVATE
  ROBOT_SIM_VERSION="${PROJECT_VERSION}")
target_link_libraries(robot_sim PRIVATE
  robot_sim_config mobturret_core mobturret_sim CLI11::CLI11 spdlog::spdlog Threads::Threads)

if(TARGET mobturret_rpmsg)
  target_link_libraries(robot_sim PRIVATE mobturret_rpmsg)
  target_compile_definitions(robot_sim PRIVATE MOBTURRET_HAVE_RPMSG=1)
endif()
