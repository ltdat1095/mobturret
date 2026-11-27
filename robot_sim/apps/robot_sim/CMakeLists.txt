find_package(CLI11 REQUIRED)

add_executable(robot_sim main.cpp console.cpp)
target_compile_definitions(robot_sim PRIVATE
  ROBOT_SIM_VERSION="${PROJECT_VERSION}")
target_link_libraries(robot_sim PRIVATE
  mobturret_core mobturret_sim CLI11::CLI11 spdlog::spdlog Threads::Threads)
