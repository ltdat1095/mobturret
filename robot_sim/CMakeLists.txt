cmake_minimum_required(VERSION 3.22)
project(robot_sim VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(CTest)

option(MOBTURRET_ENABLE_RTC "Build the real-time plane (WebRTC data channels + controller lease)" ON)
option(MOBTURRET_ENABLE_VIDEO "Build the H.264 video track (libx264); OFF or x264 missing = no video" ON)

find_package(Threads REQUIRED)
find_package(PahoMqttCpp REQUIRED)
find_package(nlohmann_json REQUIRED)
find_package(spdlog REQUIRED)
find_package(OpenSSL REQUIRED)

# CLI11 (header-only): system package if present (apt: libcli11-dev), else
# fetched -- the i.MX93 Yocto SDK does not ship it.
find_package(CLI11 QUIET)
if(NOT CLI11_FOUND)
  include(FetchContent)
  FetchContent_Declare(cli11
    GIT_REPOSITORY https://github.com/CLIUtils/CLI11.git
    GIT_TAG v2.4.2
    GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(cli11)
endif()

# Real turret backend (FRDM-iMX93): IPC.md over RPMsg to the M33. Linux only.
option(MOBTURRET_ENABLE_RPMSG "Build the RPMsg TurretBackend (gun_bot_controller/ipc)" ON)

if(MOBTURRET_ENABLE_VIDEO)
  find_package(PkgConfig)
  if(PkgConfig_FOUND)
    pkg_check_modules(X264 IMPORTED_TARGET x264)
  endif()
  if(NOT X264_FOUND)
    message(WARNING "libx264 not found (apt: libx264-dev): building without video")
    set(MOBTURRET_ENABLE_VIDEO OFF)
  endif()
endif()

# Real turret camera (UVC webcam via V4L2, MJPEG decoded with libjpeg). Linux only.
option(MOBTURRET_ENABLE_V4L2 "Build the V4L2/MJPEG camera VideoSource (needs libjpeg)" ON)
if(MOBTURRET_ENABLE_V4L2)
  find_package(PkgConfig)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND PkgConfig_FOUND)
    pkg_check_modules(JPEG IMPORTED_TARGET libjpeg)
  endif()
  if(NOT JPEG_FOUND)
    message(STATUS "libjpeg not found (apt: libjpeg-dev): building without the V4L2 camera")
    set(MOBTURRET_ENABLE_V4L2 OFF)
  endif()
endif()

if(MOBTURRET_ENABLE_RTC)
  # libdatachannel: a small, provider-agnostic WebRTC stack (MPL-2.0). Its
  # PeerConnection is independent of any signalling provider, so the
  # "SignalingClient" swap (design.md §3.4.2) does not touch this code.
  include(FetchContent)
  set(USE_NICE FALSE CACHE BOOL "" FORCE)
  set(USE_JUICE TRUE CACHE BOOL "" FORCE)
  set(USE_OPENSSL TRUE CACHE BOOL "" FORCE)
  set(NO_EXAMPLES TRUE CACHE BOOL "" FORCE)
  set(NO_TESTS TRUE CACHE BOOL "" FORCE)
  # libsrtp (a libdatachannel dependency) would add its own tests to ctest.
  set(TEST_APPS OFF CACHE BOOL "" FORCE)
  set(LIBSRTP_TEST_APPS OFF CACHE BOOL "" FORCE)
  if(DEFINED LIBDATACHANNEL_SOURCE_DIR)
    add_subdirectory(${LIBDATACHANNEL_SOURCE_DIR} ${CMAKE_BINARY_DIR}/libdatachannel)
  else()
    FetchContent_Declare(libdatachannel
      GIT_REPOSITORY https://github.com/paullouisageneau/libdatachannel.git
      GIT_TAG v0.24.8
      GIT_SHALLOW TRUE)
    FetchContent_MakeAvailable(libdatachannel)
  endif()
endif()

add_compile_options(-Wall -Wextra)

add_subdirectory(core)
if(MOBTURRET_ENABLE_RPMSG AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../gun_bot_controller/ipc ${CMAKE_BINARY_DIR}/rpmsg)
endif()
add_subdirectory(sim)
add_subdirectory(apps/robot_sim)
add_subdirectory(arena)
add_subdirectory(apps/arena_sim)

if(BUILD_TESTING)
  find_package(GTest REQUIRED)
  add_subdirectory(tests)
endif()
