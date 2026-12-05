// The real turret camera: a UVC webcam (V4L2, MJPEG) as a VideoSource.
// MJPEG frames are decoded with libjpeg(-turbo) to planar I420 and handed to
// the H.264 encoder like the sim camera's frames (video.hpp contract).
#pragma once

#include <memory>
#include <string>

#include "mobturret/video.hpp"

namespace mobturret {

struct V4l2CameraConfig {
  std::string device = "/dev/video0";
  int width = 1280;   // 720p is the standard (the Astra Pro HD tops out here)
  int height = 720;
  int fps = 30;       // camera capture rate; the streamer may take fewer frames
};

// nullptr + `err` when the device cannot be opened / does not do MJPEG at the
// requested size, or when this build has no V4L2 camera
// (MOBTURRET_ENABLE_V4L2=OFF).
std::unique_ptr<VideoSource> make_v4l2_camera(const V4l2CameraConfig& cfg, std::string& err);

}  // namespace mobturret
