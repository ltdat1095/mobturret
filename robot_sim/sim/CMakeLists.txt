add_library(mobturret_sim src/sim_turret.cpp src/arena_types.cpp src/arena_link.cpp src/world.cpp src/sim_camera.cpp)
target_include_directories(mobturret_sim PUBLIC include)
target_link_libraries(mobturret_sim PUBLIC mobturret_core Threads::Threads)

# Dumps a few rendered frames as PPM to eyeball the 3D world.
add_executable(sim_camera_dump tools/sim_camera_dump.cpp)
target_link_libraries(sim_camera_dump PRIVATE mobturret_sim)
