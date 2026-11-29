// H264Encoder (libx264) + TestPatternSource: Annex-B output that browsers
// accept — SPS/PPS/IDR on the first and forced keyframes, P slices between.
#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <cstdio>
#include <set>
#include <vector>

#include "mobturret/video.hpp"
#include "mobturret/video_streamer.hpp"

using namespace mobturret;

namespace {

// NAL unit types found after each 00 00 01 start code (covers 00 00 00 01).
std::vector<int> nal_types(const std::vector<uint8_t>& au) {
  std::vector<int> t;
  for (size_t i = 0; i + 3 < au.size(); ++i)
    if (au[i] == 0 && au[i + 1] == 0 && au[i + 2] == 1) {
      t.push_back(au[i + 3] & 0x1f);
      i += 2;
    }
  return t;
}

bool has(const std::vector<int>& v, int x) { return std::find(v.begin(), v.end(), x) != v.end(); }

}  // namespace

TEST(TestPattern, FillsI420) {
  TestPatternSource src(640, 360);
  VideoFrame f;
  src.render(f, 1);
  EXPECT_EQ(f.width, 640);
  EXPECT_EQ(f.height, 360);
  EXPECT_EQ(f.i420.size(), 640u * 360 * 3 / 2);
  VideoFrame g;
  src.render(g, 2);
  EXPECT_NE(f.i420, g.i420);  // it moves
}

TEST(H264Encoder, AnnexBKeyframesAndDeltas) {
  auto enc = make_h264_encoder(640, 360, 30, 1500);
#ifndef MOBTURRET_ENABLE_VIDEO
  EXPECT_EQ(enc, nullptr);
  GTEST_SKIP() << "built without video (MOBTURRET_ENABLE_VIDEO=OFF)";
#endif
  ASSERT_NE(enc, nullptr);
  TestPatternSource src(640, 360);
  VideoFrame f;

  src.render(f, 0);
  auto au = enc->encode(f, true);
  ASSERT_GE(au.size(), 4u);
  EXPECT_TRUE(au[0] == 0 && au[1] == 0 && (au[2] == 1 || (au[2] == 0 && au[3] == 1))) << "starts with a start code";
  auto t = nal_types(au);
  EXPECT_TRUE(has(t, 7) && has(t, 8) && has(t, 5)) << "first AU: SPS + PPS + IDR";

  // SPS profile_idc 66 (Baseline) with constraint_set1 (Constrained Baseline).
  for (size_t i = 0; i + 6 < au.size(); ++i)
    if (au[i] == 0 && au[i + 1] == 0 && au[i + 2] == 1 && (au[i + 3] & 0x1f) == 7) {
      EXPECT_EQ(au[i + 4], 66);
      EXPECT_TRUE(au[i + 5] & 0x40) << "constraint_set1_flag";
      break;
    }

  using clk = std::chrono::steady_clock;
  double total_ms = 0;
  size_t delta_bytes = 0;
  const int n = 30;
  for (int i = 1; i <= n; ++i) {
    src.render(f, i * 33);
    const auto t0 = clk::now();
    auto d = enc->encode(f, false);
    total_ms += std::chrono::duration<double, std::milli>(clk::now() - t0).count();
    ASSERT_FALSE(d.empty());
    auto dt = nal_types(d);
    EXPECT_TRUE(has(dt, 1)) << "frame " << i << " is a non-IDR slice";
    EXPECT_FALSE(has(dt, 5));
    delta_bytes += d.size();
  }
  // ~1500 kbps at 30 fps = ~6 KB/frame; allow a wide band.
  EXPECT_LT(delta_bytes / n, 60000u);
  std::printf("[ info ] x264 640x360: %.2f ms/frame, avg delta %zu B, key %zu B\n", total_ms / n, delta_bytes / n,
              au.size());

  src.render(f, 2000);
  auto k = enc->encode(f, true);
  auto kt = nal_types(k);
  EXPECT_TRUE(has(kt, 7) && has(kt, 8) && has(kt, 5)) << "forced keyframe repeats SPS/PPS";
}

TEST(H264Encoder, RejectsWrongFrameSize) {
  auto enc = make_h264_encoder(640, 360, 30, 1500);
  if (!enc) GTEST_SKIP() << "built without video";
  VideoFrame f;
  f.allocate(320, 180);
  EXPECT_TRUE(enc->encode(f, true).empty());
}

namespace {

class VideoFakeSession : public RtcSession {
 public:
  std::atomic<bool> open{false};
  std::atomic<bool> key_req{false};
  std::mutex m;
  std::vector<std::pair<std::vector<uint8_t>, uint32_t>> sent;

  void set_message_handler(MessageHandler) override {}
  void set_signal_out(SignalOut) override {}
  void start() override {}
  void on_signal(const std::string&) override {}
  void poll() override {}
  bool send(const std::string&, const std::string&) override { return false; }
  bool connected() const override { return open; }
  void close() override {}
  bool video_open() const override { return open; }
  bool send_video(const std::vector<uint8_t>& au, uint32_t ts) override {
    std::lock_guard<std::mutex> lk(m);
    sent.emplace_back(au, ts);
    return true;
  }
  bool take_keyframe_request() override { return key_req.exchange(false); }
};

}  // namespace

TEST(VideoStreamer, IdleWithoutViewerThenKeyframeFirst) {
  auto enc = make_h264_encoder(640, 360, 30, 1500);
  if (!enc) GTEST_SKIP() << "built without video";
  TestPatternSource src(640, 360);
  VideoFakeSession s;
  VideoStreamer vs(src, std::move(enc), s, 30);
  vs.start();
  std::this_thread::sleep_for(std::chrono::milliseconds(250));
  {
    std::lock_guard<std::mutex> lk(s.m);
    EXPECT_TRUE(s.sent.empty()) << "no viewer: nothing encoded";
  }
  s.open = true;
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  s.key_req = true;  // PLI
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  vs.stop();
  std::lock_guard<std::mutex> lk(s.m);
  ASSERT_GE(s.sent.size(), 10u);
  EXPECT_TRUE(has(nal_types(s.sent[0].first), 5)) << "first frame for a new viewer is an IDR";
  EXPECT_EQ(s.sent[0].second, 0u) << "RTP clock starts at 0";
  for (size_t i = 1; i < s.sent.size(); ++i) EXPECT_GT(s.sent[i].second, s.sent[i - 1].second);
  EXPECT_GE(vs.stats().keyframes, 2u) << "PLI forced another keyframe";
}
