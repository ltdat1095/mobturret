// H264Encoder on libx264: Constrained Baseline, zero latency, Annex-B —
// what browsers (and aiortc) decode without negotiation surprises.
#include "mobturret/video.hpp"

#ifdef MOBTURRET_ENABLE_VIDEO

#include <spdlog/spdlog.h>

#include <cstring>
#include <stdexcept>

extern "C" {
#include <x264.h>
}

namespace mobturret {
namespace {

class X264Encoder final : public H264Encoder {
 public:
  X264Encoder(int width, int height, int fps, int bitrate_kbps) : width_(width), height_(height) {
    x264_param_t p;
    if (x264_param_default_preset(&p, "ultrafast", "zerolatency") < 0)
      throw std::runtime_error("x264: bad preset");
    p.i_width = width;
    p.i_height = height;
    p.i_csp = X264_CSP_I420;
    p.i_fps_num = static_cast<uint32_t>(fps);
    p.i_fps_den = 1;
    p.i_timebase_num = 1;
    p.i_timebase_den = static_cast<uint32_t>(fps);  // pts = frame index
    p.b_vfr_input = 0;        // rate control by fps, not pts gaps
    // Single-thread frame encoding: sliced threads would split a frame into
    // several slices per NAL (fine, but more packets); frame threads add
    // latency. 640x360 ultrafast is ~1-3 ms on one core anyway.
    p.i_threads = 1;
    p.b_sliced_threads = 0;
    p.i_bframe = 0;
    p.i_keyint_max = fps * 2;  // ~2 s GOP: a late joiner waits <= 2 s
    p.i_keyint_min = fps;
    p.b_intra_refresh = 0;
    p.b_repeat_headers = 1;  // SPS/PPS before every IDR (stateless receivers)
    p.b_annexb = 1;
    p.rc.i_rc_method = X264_RC_ABR;
    p.rc.i_bitrate = bitrate_kbps;
    p.rc.i_vbv_max_bitrate = bitrate_kbps;
    p.rc.i_vbv_buffer_size = bitrate_kbps / 2;  // ~0.5 s VBV: CBR-ish, small bursts
    p.i_log_level = X264_LOG_WARNING;
    if (x264_param_apply_profile(&p, "baseline") < 0) throw std::runtime_error("x264: baseline profile");
    enc_ = x264_encoder_open(&p);
    if (!enc_) throw std::runtime_error("x264: encoder_open failed");
    x264_picture_init(&pic_);
    pic_.img.i_csp = X264_CSP_I420;
    pic_.img.i_plane = 3;
  }

  ~X264Encoder() override {
    if (enc_) x264_encoder_close(enc_);
  }

  std::vector<uint8_t> encode(const VideoFrame& f, bool force_keyframe) override {
    std::vector<uint8_t> out;
    if (f.width != width_ || f.height != height_ ||
        f.i420.size() < static_cast<size_t>(width_) * height_ * 3 / 2) {
      spdlog::warn("x264: frame {}x{} does not match encoder {}x{}", f.width, f.height, width_, height_);
      return out;
    }
    auto* base = const_cast<uint8_t*>(f.i420.data());  // x264 does not write the input
    pic_.img.plane[0] = base;
    pic_.img.plane[1] = base + width_ * height_;
    pic_.img.plane[2] = base + width_ * height_ + (width_ / 2) * (height_ / 2);
    pic_.img.i_stride[0] = width_;
    pic_.img.i_stride[1] = width_ / 2;
    pic_.img.i_stride[2] = width_ / 2;
    pic_.i_pts = next_pts_++;
    pic_.i_type = force_keyframe ? X264_TYPE_IDR : X264_TYPE_AUTO;

    x264_nal_t* nals = nullptr;
    int n = 0;
    x264_picture_t pic_out;
    const int size = x264_encoder_encode(enc_, &nals, &n, &pic_, &pic_out);
    if (size < 0) {
      spdlog::warn("x264: encode failed");
      return out;
    }
    if (size > 0) {
      // NAL payloads are contiguous in x264's buffer, start codes included.
      out.assign(nals[0].p_payload, nals[0].p_payload + size);
    }
    return out;
  }

 private:
  int width_;
  int height_;
  x264_t* enc_ = nullptr;
  x264_picture_t pic_;
  int64_t next_pts_ = 0;
};

}  // namespace

std::unique_ptr<H264Encoder> make_h264_encoder(int width, int height, int fps, int bitrate_kbps) {
  try {
    return std::make_unique<X264Encoder>(width, height, fps, bitrate_kbps);
  } catch (const std::exception& e) {
    spdlog::error("{}", e.what());
    return nullptr;
  }
}

}  // namespace mobturret

#else  // !MOBTURRET_ENABLE_VIDEO

namespace mobturret {

std::unique_ptr<H264Encoder> make_h264_encoder(int, int, int, int) { return nullptr; }

}  // namespace mobturret

#endif
