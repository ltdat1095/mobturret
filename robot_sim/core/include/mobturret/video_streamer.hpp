// VideoStreamer: the robot's video pump (design.md §3.4). One thread at a
// fixed frame rate: VideoSource::render -> H264Encoder::encode ->
// RtcSession::send_video. Idle (no render, no encode) while no video track
// is open, so a robot without a viewer spends no CPU on video.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <thread>

#include "mobturret/rtc_session.hpp"
#include "mobturret/video.hpp"

namespace mobturret {

class VideoStreamer {
 public:
  struct Stats {
    uint64_t frames_sent = 0;
    uint64_t keyframes = 0;
    uint64_t bytes_sent = 0;
  };

  // `source` and `session` must outlive the streamer (stop() joins).
  VideoStreamer(VideoSource& source, std::unique_ptr<H264Encoder> encoder, RtcSession& session, int fps);
  ~VideoStreamer();

  VideoStreamer(const VideoStreamer&) = delete;
  VideoStreamer& operator=(const VideoStreamer&) = delete;

  void start();
  void stop();

  Stats stats() const;

 private:
  void run();

  VideoSource& source_;
  std::unique_ptr<H264Encoder> encoder_;
  RtcSession& session_;
  int fps_;
  std::atomic<bool> running_{false};
  std::thread thread_;
  std::atomic<uint64_t> frames_{0};
  std::atomic<uint64_t> keyframes_{0};
  std::atomic<uint64_t> bytes_{0};
};

// Built-in test pattern (moving colour bars + a frame counter), for tests
// and for running without the 3D renderer.
class TestPatternSource final : public VideoSource {
 public:
  TestPatternSource(int width = 640, int height = 360) : w_(width & ~1), h_(height & ~1) {}
  void render(VideoFrame& out, int64_t now_ms) override;
  int width() const override { return w_; }
  int height() const override { return h_; }

 private:
  int w_;
  int h_;
  uint64_t n_ = 0;
};

}  // namespace mobturret
