# CLI11 comes from the top-level CMakeLists (system or fetched).

add_executable(arena_sim main.cpp)
target_link_libraries(arena_sim PRIVATE
  mobturret_arena PahoMqttCpp::paho-mqttpp3 CLI11::CLI11 spdlog::spdlog Threads::Threads)
