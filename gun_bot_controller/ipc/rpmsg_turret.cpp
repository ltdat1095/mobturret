#include "rpmsg_turret.hpp"

#include <fcntl.h>
#include <glob.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cmath>
#include <fstream>
#include <stdexcept>

#include <spdlog/spdlog.h>

#include "ipc_codec.hpp"

namespace mobturret {
namespace {

std::vector<std::string> glob_paths(const std::string& pattern) {
  std::vector<std::string> out;
  glob_t g{};
  if (glob(pattern.c_str(), 0, nullptr, &g) == 0)
    for (size_t i = 0; i < g.gl_pathc; i++) out.emplace_back(g.gl_pathv[i]);
  globfree(&g);
  return out;
}

bool write_file(const std::string& path, const std::string& value) {
  std::ofstream f(path);
  f << value;
  return static_cast<bool>(f);
}

std::string basename_of(const std::string& p) { return p.substr(p.find_last_of('/') + 1); }

uint8_t to_ipc(Mode m) {
  switch (m) {
    case Mode::MANUAL: return ipc::MODE_MANUAL;
    case Mode::AUTO: return ipc::MODE_AUTO;
    default: return ipc::MODE_SAFE;
  }
}

}  // namespace

RpmsgTurret::RpmsgTurret(RpmsgTurretConfig cfg) : cfg_(std::move(cfg)) {}

RpmsgTurret::~RpmsgTurret() {
  if (fd_ >= 0) {
    // Leave the turret stopped and in SAFE.
    const uint8_t zero[4] = {0, 0, 0, 0};
    send(ipc::SET_RATE, zero, 4);
    const uint8_t safe[4] = {ipc::MODE_SAFE, 0, 0, 0};
    send(ipc::MODE, safe, 4, ipc::kFlagAck);
  }
  stop_ = true;
  if (tx_.joinable()) tx_.join();
  if (rx_.joinable()) rx_.join();
  if (fd_ >= 0) ::close(fd_);
}

void RpmsgTurret::open() {
  const auto devs = glob_paths("/sys/bus/rpmsg/devices/*" + cfg_.channel + "*");
  if (devs.empty())
    throw std::runtime_error("no rpmsg channel '" + cfg_.channel + "' (is the M33 running? m33.sh deploy)");
  const std::string dev = devs.front();
  struct stat st{};
  if (::stat((dev + "/driver").c_str(), &st) != 0) {
    // rpmsg_char only auto-binds "rpmsg-raw"; bind it to our channel.
    (void)std::system("modprobe rpmsg_char 2>/dev/null");
    if (!write_file(dev + "/driver_override", "rpmsg_chrdev") ||
        !write_file("/sys/bus/rpmsg/drivers/rpmsg_chrdev/bind", basename_of(dev)))
      throw std::runtime_error("cannot bind rpmsg_chrdev to " + dev + " (run as root)");
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
  }
  std::string node;
  for (const auto& p : glob_paths(dev + "/rpmsg/rpmsg*")) node = "/dev/" + basename_of(p);
  if (node.empty())
    for (const auto& p : glob_paths("/dev/rpmsg[0-9]*")) node = p;  // newest is last
  if (node.empty()) throw std::runtime_error("rpmsg_char bound but no /dev/rpmsgN");
  fd_ = ::open(node.c_str(), O_RDWR | O_CLOEXEC);
  if (fd_ < 0) throw std::runtime_error("open " + node + " failed");
  // Drop whatever was queued while nobody was reading.
  uint8_t buf[512];
  pollfd p{fd_, POLLIN, 0};
  while (::poll(&p, 1, 0) > 0 && (p.revents & POLLIN)) {
    if (::read(fd_, buf, sizeof(buf)) <= 0) break;
  }
  spdlog::info("rpmsg turret: {} ({})", node, cfg_.channel);
  send(ipc::PING, nullptr, 0, ipc::kFlagAck);
  rx_ = std::thread([this] { rx_loop(); });
  tx_ = std::thread([this] { tx_loop(); });
}

void RpmsgTurret::send(uint16_t id, const uint8_t* payload, uint16_t len, uint8_t flags) {
  if (fd_ < 0) return;
  std::lock_guard<std::mutex> lk(tx_m_);
  const auto f = ipc::build(id, ++seq_, payload, len, flags);
  if (::write(fd_, f.data(), f.size()) != static_cast<ssize_t>(f.size()))
    spdlog::warn("rpmsg turret: write failed (msg 0x{:04x})", id);
}

void RpmsgTurret::set_mode(Mode m) {
  const uint8_t p[4] = {to_ipc(m), 0, 0, 0};
  {
    std::lock_guard<std::mutex> lk(m_);
    stall_latched_ = false;   // a new MODE clears the M33 rate fault
  }
  send(ipc::MODE, p, 4, ipc::kFlagAck);
}

void RpmsgTurret::set_target(int16_t, int16_t) {
  // Rate backend: the bridge calls set_rate() instead.
}

bool RpmsgTurret::fire(uint16_t) {
  spdlog::warn("rpmsg turret: fire requested, no trigger hardware yet (MSG_FIRE unsupported)");
  return false;
}

void RpmsgTurret::emergency_stop() {
  {
    std::lock_guard<std::mutex> lk(m_);
    yaw_ = pitch_ = 0;
    rate_dirty_ = true;
  }
  send(ipc::EMERGENCY_STOP, nullptr, 0, ipc::kFlagAck);
}

void RpmsgTurret::set_rate(double yaw, double pitch) {
  std::lock_guard<std::mutex> lk(m_);
  if (yaw != yaw_ || pitch != pitch_) rate_dirty_ = true;
  yaw_ = yaw;
  pitch_ = pitch;
}

TurretReading RpmsgTurret::read() {
  std::lock_guard<std::mutex> lk(m_);
  TurretReading r = reading_;
  if (stall_latched_) r.fault_flags |= fault::STALL;
  return r;
}

void RpmsgTurret::tx_loop() {
  using clock = std::chrono::steady_clock;
  const auto period = std::chrono::milliseconds(1000 / std::max(1, cfg_.rate_hz));
  auto next_hb = clock::now();
  while (!stop_) {
    double y, p;
    bool send_rate;
    {
      std::lock_guard<std::mutex> lk(m_);
      y = yaw_;
      p = pitch_;
      // non-zero: every period (dead-man refresh); zero: once on change
      send_rate = (y != 0 || p != 0) || rate_dirty_;
      rate_dirty_ = false;
    }
    if (send_rate) {
      uint8_t pl[4];
      const auto ys = static_cast<int16_t>(std::lround(std::clamp(y, -1.0, 1.0) * 1000));
      const auto ps = static_cast<int16_t>(std::lround(std::clamp(p, -1.0, 1.0) * 1000));
      ipc::put16(pl, static_cast<uint16_t>(ys));
      ipc::put16(pl + 2, static_cast<uint16_t>(ps));
      send(ipc::SET_RATE, pl, 4);
    }
    if (clock::now() >= next_hb) {
      send(ipc::HEARTBEAT);
      next_hb = clock::now() + std::chrono::milliseconds(cfg_.heartbeat_ms);
    }
    std::this_thread::sleep_for(period);
  }
}

void RpmsgTurret::rx_loop() {
  uint8_t buf[512];
  while (!stop_) {
    pollfd p{fd_, POLLIN, 0};
    if (::poll(&p, 1, 200) <= 0 || !(p.revents & POLLIN)) continue;
    const ssize_t n = ::read(fd_, buf, sizeof(buf));
    if (n <= 0) continue;
    const auto f = ipc::parse(buf, static_cast<size_t>(n));
    if (!f) {
      spdlog::warn("rpmsg turret: unparsable frame ({} bytes)", n);
      continue;
    }
    const auto& pl = f->payload;
    switch (f->id) {
      case ipc::SERVO_DIAG:
        if (pl.size() >= 8) {
          ServoReading s;
          s.id = pl[0];
          s.pos = ipc::get16(&pl[1]);
          s.load = static_cast<int16_t>(ipc::get16(&pl[3]));
          s.temp_c = static_cast<int8_t>(pl[7]);
          const uint16_t mv = ipc::get16(&pl[5]);
          std::lock_guard<std::mutex> lk(m_);
          bool found = false;
          for (auto& r : reading_.servos)
            if (r.id == s.id) { s.fault = r.fault; r = s; found = true; }
          if (!found) reading_.servos.push_back(s);
          reading_.temp_c = s.temp_c;
          reading_.batt_mv = mv;   // servo supply voltage (no battery sense yet)
        }
        break;
      case ipc::ALERT:
        if (pl.size() >= 6) {
          const uint16_t code = ipc::get16(&pl[0]);
          const uint32_t param = ipc::get32(&pl[2]);
          spdlog::warn("rpmsg turret: M33 ALERT code=0x{:04x} param=0x{:x}", code, param);
          if (code == ipc::ALERT_STALL) {
            std::lock_guard<std::mutex> lk(m_);
            stall_latched_ = true;
            for (auto& r : reading_.servos)
              if (r.id == (param & 0xFF)) r.fault = true;
          }
        }
        break;
      case ipc::ACK:
        if (pl.size() >= 5 && pl[2] != 0)
          spdlog::debug("rpmsg turret: ACK msg=0x{:04x} status={} detail={}", ipc::get16(&pl[0]), pl[2],
                        ipc::get16(&pl[3]));
        break;
      default:
        break;  // HEARTBEAT, PONG
    }
  }
}

}  // namespace mobturret
