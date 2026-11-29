# Authoritative simulated tank arena (physics, darts, hits). Pure: no MQTT.
add_library(mobturret_arena src/arena_sim.cpp)
target_include_directories(mobturret_arena PUBLIC include)
target_link_libraries(mobturret_arena PUBLIC mobturret_sim nlohmann_json::nlohmann_json)
