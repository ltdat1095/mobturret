#include "mobturret/video_streamer.hpp"

#include <spdlog/spdlog.h>

#include <chrono>
#include <cstring>
#include <string>

namespace mobturret {

namespace {
int64_t steady_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}
}  // namespace

VideoStreamer::VideoStreamer(VideoSource& source, std::unique_ptr<H264Encoder> encoder, RtcSession& session,
                             int fps)
    : source_(source), encoder_(std::move(encoder)), session_(session), fps_(fps > 0 ? fps : 30) {}

VideoStreamer::~VideoStreamer() { stop(); }

void VideoStreamer::start() {
  if (running_.exchange(true)) return;
  thread_ = std::thread([this] { run(); });
}

void VideoStreamer::stop() {
  running_ = false;
  if (thread_.joinable()) thread_.join();
}

VideoStreamer::Stats VideoStreamer::stats() const { return {frames_.load(), keyframes_.load(), bytes_.load()}; }

void VideoStreamer::run() {
  using clock = std::chrono::steady_clock;
  const auto period = std::chrono::microseconds(1000000 / fps_);
  VideoFrame frame;
  bool was_open = false;
  int64_t stream_t0 = 0;
  auto next = clock::now();
  while (running_) {
    if (!session_.video_open()) {
      if (was_open) spdlog::info("video: viewer gone after {} frames", frames_.load());
      was_open = false;
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      next = clock::now();
      continue;
    }
    const int64_t now = steady_ms();
    bool key = session_.take_keyframe_request();
    if (!was_open) {
      // New viewer: start the RTP clock at 0 and open with an IDR.
      was_open = true;
      stream_t0 = now;
      key = true;
      spdlog::info("video: streaming {}x{} @ {} fps", source_.width(), source_.height(), fps_);
    }
    source_.render(frame, now);
    std::vector<uint8_t> au = encoder_ ? encoder_->encode(frame, key) : std::vector<uint8_t>{};
    // RTP video clock is 90 kHz; wraps after ~13 h, which RTP expects.
    const auto ts = static_cast<uint32_t>((now - stream_t0) * 90);
    if (!au.empty() && session_.send_video(au, ts)) {
      ++frames_;
      if (key) ++keyframes_;
      bytes_ += au.size();
    }
    next += period;
    const auto t = clock::now();
    if (next < t) next = t;  // fell behind (slow render): don't burst to catch up
    std::this_thread::sleep_until(next);
  }
}

// --- TestPatternSource ------------------------------------------------------

namespace {

// 3x5 digit glyphs, one row per 3-bit value (MSB = left).
constexpr uint8_t kDigits[10][5] = {
    {7, 5, 5, 5, 7}, {2, 6, 2, 2, 7}, {7, 1, 7, 4, 7}, {7, 1, 7, 1, 7}, {5, 5, 7, 1, 1},
    {7, 4, 7, 1, 7}, {7, 4, 7, 5, 7}, {7, 1, 1, 1, 1}, {7, 5, 7, 5, 7}, {7, 5, 7, 1, 7},
};

struct Yuv {
  uint8_t y, u, v;
};

// SMPTE-ish bars: white, yellow, cyan, green, magenta, red, blue, black (BT.601).
constexpr Yuv kBars[8] = {{235, 128, 128}, {210, 16, 146}, {170, 166, 16}, {145, 54, 34},
                          {106, 202, 222}, {81, 90, 240},  {41, 240, 110}, {16, 128, 128}};

}  // namespace

void TestPatternSource::render(VideoFrame& out, int64_t now_ms) {
  if (out.width != w_ || out.height != h_ || out.i420.size() != static_cast<size_t>(w_) * h_ * 3 / 2)
    out.allocate(w_, h_);
  out.pts_ms = now_ms;
  const int shift = static_cast<int>((n_ * 4) % static_cast<uint64_t>(w_));  // bars scroll 4 px/frame
  const int bar_w = (w_ + 7) / 8;
  uint8_t* Y = out.y();
  uint8_t* U = out.u();
  uint8_t* V = out.v();
  const int cw = w_ / 2;
  for (int x = 0; x < w_; ++x) {
    const Yuv& c = kBars[((x + shift) % w_) / bar_w % 8];
    for (int y = 0; y < h_; ++y) Y[y * w_ + x] = c.y;
    if ((x & 1) == 0) {
      for (int y = 0; y < h_ / 2; ++y) {
        U[y * cw + x / 2] = c.u;
        V[y * cw + x / 2] = c.v;
      }
    }
  }
  // Frame counter: black box, white digits (scale 6 px per glyph dot).
  const std::string s = std::to_string(n_);
  const int scale = 6;
  const int x0 = 16, y0 = 16;
  const int box_w = static_cast<int>(s.size()) * 4 * scale + scale, box_h = 7 * scale;
  for (int y = y0; y < y0 + box_h && y < h_; ++y)
    for (int x = x0; x < x0 + box_w && x < w_; ++x) {
      Y[y * w_ + x] = 16;
      U[(y / 2) * cw + x / 2] = 128;
      V[(y / 2) * cw + x / 2] = 128;
    }
  for (size_t i = 0; i < s.size(); ++i) {
    const auto& g = kDigits[s[i] - '0'];
    for (int r = 0; r < 5; ++r)
      for (int c = 0; c < 3; ++c) {
        if (!(g[r] & (4 >> c))) continue;
        const int px = x0 + scale + static_cast<int>(i) * 4 * scale + c * scale;
        const int py = y0 + scale + r * scale;
        for (int dy = 0; dy < scale; ++dy)
          for (int dx = 0; dx < scale; ++dx)
            if (py + dy < h_ && px + dx < w_) Y[(py + dy) * w_ + px + dx] = 235;
      }
  }
  ++n_;
}

}  // namespace mobturret
