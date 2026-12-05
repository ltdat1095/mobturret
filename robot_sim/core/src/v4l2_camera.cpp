#include "mobturret/v4l2_camera.hpp"

#ifdef MOBTURRET_ENABLE_V4L2

#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <jpeglib.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csetjmp>
#include <cstring>
#include <vector>

namespace mobturret {

namespace {

int xioctl(int fd, unsigned long req, void* arg) {
  int r;
  do {
    r = ioctl(fd, req, arg);
  } while (r == -1 && errno == EINTR);
  return r;
}

struct JpegErr {
  jpeg_error_mgr mgr;
  std::jmp_buf jump;
};

// Decodes one MJPEG frame to I420 of exactly w x h. false = corrupt frame
// (UVC drops bytes now and then: skip it, the stream goes on).
bool decode_mjpeg(const uint8_t* data, size_t size, VideoFrame& out, int w, int h) {
  jpeg_decompress_struct cinfo;
  JpegErr err;
  cinfo.err = jpeg_std_error(&err.mgr);
  err.mgr.error_exit = [](j_common_ptr c) { std::longjmp(reinterpret_cast<JpegErr*>(c->err)->jump, 1); };
  err.mgr.emit_message = [](j_common_ptr, int) {};
  if (setjmp(err.jump)) {
    jpeg_destroy_decompress(&cinfo);
    return false;
  }
  jpeg_create_decompress(&cinfo);
  jpeg_mem_src(&cinfo, data, size);
  jpeg_read_header(&cinfo, TRUE);
  if (static_cast<int>(cinfo.image_width) != w || static_cast<int>(cinfo.image_height) != h) {
    jpeg_destroy_decompress(&cinfo);
    return false;
  }
  cinfo.out_color_space = JCS_YCbCr;
  cinfo.dct_method = JDCT_IFAST;
  cinfo.do_fancy_upsampling = FALSE;
  jpeg_start_decompress(&cinfo);
  std::vector<uint8_t> row(static_cast<size_t>(w) * 3);
  uint8_t* Y = out.y();
  uint8_t* U = out.u();
  uint8_t* V = out.v();
  const int cw = w / 2;
  while (cinfo.output_scanline < cinfo.output_height) {
    const int y = static_cast<int>(cinfo.output_scanline);
    uint8_t* rp = row.data();
    jpeg_read_scanlines(&cinfo, &rp, 1);
    uint8_t* yd = Y + static_cast<size_t>(y) * w;
    for (int x = 0; x < w; ++x) yd[x] = row[3 * x];
    if ((y & 1) == 0) {  // chroma from the even rows only (cheap 4:2:0)
      uint8_t* ud = U + static_cast<size_t>(y / 2) * cw;
      uint8_t* vd = V + static_cast<size_t>(y / 2) * cw;
      for (int x = 0; x < cw; ++x) {
        ud[x] = row[6 * x + 1];
        vd[x] = row[6 * x + 2];
      }
    }
  }
  jpeg_finish_decompress(&cinfo);
  jpeg_destroy_decompress(&cinfo);
  return true;
}

class V4l2Camera : public VideoSource {
 public:
  ~V4l2Camera() override { close_all(); }

  bool open(const V4l2CameraConfig& cfg, std::string& err) {
    w_ = cfg.width;
    h_ = cfg.height;
    fd_ = ::open(cfg.device.c_str(), O_RDWR | O_NONBLOCK);
    if (fd_ < 0) {
      err = cfg.device + ": " + std::strerror(errno);
      return false;
    }
    v4l2_capability cap{};
    if (xioctl(fd_, VIDIOC_QUERYCAP, &cap) < 0 || !(cap.device_caps & V4L2_CAP_VIDEO_CAPTURE) ||
        !(cap.device_caps & V4L2_CAP_STREAMING)) {
      err = cfg.device + ": not a streaming capture device (UVC metadata node?)";
      return false;
    }
    v4l2_format fmt{};
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width = static_cast<uint32_t>(w_);
    fmt.fmt.pix.height = static_cast<uint32_t>(h_);
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_MJPEG;
    fmt.fmt.pix.field = V4L2_FIELD_NONE;
    if (xioctl(fd_, VIDIOC_S_FMT, &fmt) < 0 || fmt.fmt.pix.pixelformat != V4L2_PIX_FMT_MJPEG ||
        static_cast<int>(fmt.fmt.pix.width) != w_ || static_cast<int>(fmt.fmt.pix.height) != h_) {
      err = cfg.device + ": no MJPEG " + std::to_string(w_) + "x" + std::to_string(h_);
      return false;
    }
    v4l2_streamparm parm{};
    parm.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    parm.parm.capture.timeperframe = {1, static_cast<uint32_t>(cfg.fps)};
    xioctl(fd_, VIDIOC_S_PARM, &parm);  // best effort: the driver picks the nearest rate

    v4l2_requestbuffers req{};
    req.count = 4;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;
    if (xioctl(fd_, VIDIOC_REQBUFS, &req) < 0 || req.count < 2) {
      err = cfg.device + ": REQBUFS failed";
      return false;
    }
    for (uint32_t i = 0; i < req.count; ++i) {
      v4l2_buffer b{};
      b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
      b.memory = V4L2_MEMORY_MMAP;
      b.index = i;
      if (xioctl(fd_, VIDIOC_QUERYBUF, &b) < 0) {
        err = cfg.device + ": QUERYBUF failed";
        return false;
      }
      void* p = mmap(nullptr, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, b.m.offset);
      if (p == MAP_FAILED) {
        err = cfg.device + ": mmap failed";
        return false;
      }
      bufs_.push_back({static_cast<uint8_t*>(p), b.length});
      if (xioctl(fd_, VIDIOC_QBUF, &b) < 0) {
        err = cfg.device + ": QBUF failed";
        return false;
      }
    }
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(fd_, VIDIOC_STREAMON, &type) < 0) {
      err = cfg.device + ": STREAMON failed";
      return false;
    }
    streaming_ = true;
    spdlog::info("camera: {} MJPEG {}x{} @ {} fps", cfg.device, w_, h_, cfg.fps);
    return true;
  }

  // Waits for the next camera frame (<= 500 ms) and decodes the newest one;
  // older queued frames are dropped so latency stays at one frame.
  void render(VideoFrame& out, int64_t now_ms) override {
    if (out.width != w_ || out.height != h_ || out.i420.size() != static_cast<size_t>(w_) * h_ * 3 / 2)
      out.allocate(w_, h_);
    out.pts_ms = now_ms;
    pollfd pfd{fd_, POLLIN, 0};
    if (poll(&pfd, 1, 500) <= 0) return;  // no frame: the previous picture is resent
    v4l2_buffer b{};
    bool have = false;
    uint32_t keep = 0;
    size_t used = 0;
    for (;;) {  // drain: keep the newest dequeued buffer
      v4l2_buffer n{};
      n.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
      n.memory = V4L2_MEMORY_MMAP;
      if (xioctl(fd_, VIDIOC_DQBUF, &n) < 0) break;
      if (have) xioctl(fd_, VIDIOC_QBUF, &b);  // requeue the older one
      b = n;
      keep = n.index;
      used = n.bytesused;
      have = true;
    }
    if (!have) return;
    if (!decode_mjpeg(bufs_[keep].p, used, out, w_, h_)) {
      if (++bad_ % 30 == 1) spdlog::warn("camera: dropped corrupt MJPEG frame ({} so far)", bad_);
    }
    xioctl(fd_, VIDIOC_QBUF, &b);
  }

  int width() const override { return w_; }
  int height() const override { return h_; }

 private:
  struct Buf {
    uint8_t* p;
    size_t len;
  };
  void close_all() {
    if (streaming_) {
      int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
      xioctl(fd_, VIDIOC_STREAMOFF, &type);
    }
    for (auto& b : bufs_) munmap(b.p, b.len);
    bufs_.clear();
    if (fd_ >= 0) ::close(fd_);
  }
  int fd_ = -1, w_ = 0, h_ = 0;
  bool streaming_ = false;
  uint64_t bad_ = 0;
  std::vector<Buf> bufs_;
};

}  // namespace

std::unique_ptr<VideoSource> make_v4l2_camera(const V4l2CameraConfig& cfg, std::string& err) {
  auto cam = std::make_unique<V4l2Camera>();
  if (!cam->open(cfg, err)) return nullptr;
  return cam;
}

}  // namespace mobturret

#else  // no V4L2 / libjpeg in this build

namespace mobturret {
std::unique_ptr<VideoSource> make_v4l2_camera(const V4l2CameraConfig&, std::string& err) {
  err = "this build has no V4L2 camera (MOBTURRET_ENABLE_V4L2=OFF)";
  return nullptr;
}
}  // namespace mobturret

#endif
