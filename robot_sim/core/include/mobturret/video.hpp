// Video plane of the robot (design.md §3.4): frames from a VideoSource
// (the sim's 3D world now; the A55 camera + VPU later) are encoded to H.264
// and sent on the WebRTC video track.
//
// Shared contract between sim/ (renderer, produces frames) and core/
// (encoder + RTP track, consumes them). Do not change without updating both.
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace mobturret {

// One raw frame, planar I420 (Y full size, U and V quarter size, no padding).
// width and height are even.
struct VideoFrame {
  int width = 0;
  int height = 0;
  int64_t pts_ms = 0;        // capture time, monotonic ms
  std::vector<uint8_t> i420; // size = width * height * 3 / 2

  uint8_t* y() { return i420.data(); }
  uint8_t* u() { return i420.data() + width * height; }
  uint8_t* v() { return i420.data() + width * height + (width / 2) * (height / 2); }
  void allocate(int w, int h) {
    width = w;
    height = h;
    i420.assign(static_cast<size_t>(w) * h * 3 / 2, 0);
  }
};

// What the HUD overlay shows (filled from Robot::snapshot + RtcBridge).
struct OverlayInfo {
  std::string mode = "SAFE";   // MANUAL | AUTO | SAFE
  bool armed = false;
  std::optional<uint32_t> ammo_left;  // nullopt = unlimited
  bool has_lease = false;
  bool muzzle_flash = false;   // draw a flash this frame (just fired)
  std::optional<uint32_t> hp;               // rules.hp (arena); nullopt = not shown
  std::optional<std::string> match_phase;   // rules.match_phase (arena); nullopt = not shown
};

// Produces frames on demand. render() is called from the video thread at
// the stream frame rate; it must be fast enough for 30 fps at 640x360 on
// one CPU core.
class VideoSource {
 public:
  virtual ~VideoSource() = default;
  // Renders the current view into `out` (allocating it if needed).
  virtual void render(VideoFrame& out, int64_t now_ms) = 0;
  virtual int width() const = 0;
  virtual int height() const = 0;
};

// Encodes I420 frames to H.264 Annex-B access units (start codes included),
// Constrained Baseline, no B-frames, low latency — what browsers decode.
class H264Encoder {
 public:
  virtual ~H264Encoder() = default;
  // Returns one access unit (may be empty if the encoder buffered).
  virtual std::vector<uint8_t> encode(const VideoFrame& frame, bool force_keyframe) = 0;
};

// nullptr when the build has no H.264 encoder (MOBTURRET_ENABLE_VIDEO=OFF).
std::unique_ptr<H264Encoder> make_h264_encoder(int width, int height, int fps, int bitrate_kbps);

}  // namespace mobturret
