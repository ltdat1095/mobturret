# RPMsg TurretBackend for the FRDM-iMX93 (IPC.md over /dev/rpmsgN).
# Built as part of robot_sim (robot_sim/CMakeLists.txt adds this directory)
# so the same robot core runs against the real M33.
add_library(mobturret_rpmsg rpmsg_turret.cpp)
target_include_directories(mobturret_rpmsg PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(mobturret_rpmsg PUBLIC mobturret_core PRIVATE spdlog::spdlog Threads::Threads)
