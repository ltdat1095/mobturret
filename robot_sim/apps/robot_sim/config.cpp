#include "config.hpp"

#include <fstream>
#include <stdexcept>

namespace robot_sim {
namespace {

bool starts_with(const std::string& s, const char* prefix) { return s.rfind(prefix, 0) == 0; }

void require_readable(const std::string& path, const char* what) {
  if (path.empty()) return;
  std::ifstream f(path, std::ios::binary);
  if (!f || f.peek() == std::ifstream::traits_type::eof())
    throw std::invalid_argument(std::string(what) + " '" + path + "' is missing, unreadable or empty");
}

}  // namespace

void add_options(CLI::App& app, Options& o) {
  app.add_option("--robot-id", o.robot_id, "Provisioned robot UUID (also the MQTT client id)")
      ->envname("ROBOT_ID")->required();
  app.add_option("--broker", o.broker, "MQTT broker URL: tcp://host:1883, or ssl:// / mqtts://host:8883 for TLS")
      ->envname("BROKER_URL")->capture_default_str();
  app.add_option("--username", o.username, "MQTT username (default: robot id; not sent with --cert)")
      ->envname("MQTT_USERNAME");
  app.add_option("--password", o.password, "MQTT password (not sent with --cert)")->envname("MQTT_PASSWORD");
  app.add_option("--ca", o.ca_file, "TLS: CA bundle (PEM) for the broker (default: system trust store)")
      ->envname("MQTT_CA_FILE");
  app.add_option("--cert", o.cert_file, "TLS: client certificate (PEM); needs --key")->envname("MQTT_CERT_FILE");
  app.add_option("--key", o.key_file, "TLS: client private key (PEM); needs --cert")->envname("MQTT_KEY_FILE");
  app.add_option("--telemetry-hz", o.telemetry_hz, "Telemetry rate until desired config.telemetry_hz sets it")
      ->envname("TELEMETRY_HZ")->check(CLI::Range(0.2, 10.0))->capture_default_str();
  app.add_option("--slew-cdeg-s", o.slew, "Servo slew rate (cdeg/s)")
      ->envname("SLEW_CDEG_S")->check(CLI::Range(1, 36000))->capture_default_str();
  app.add_option("--ammo", o.ammo, "Initial ammo (-1 = unlimited) until desired rules.ammo_left sets it")
      ->check(CLI::Range(-1, 1000000))->capture_default_str();
  app.add_option("--faults", o.faults, "Faults at start, comma list: battery_low,overtemp,stall,servo_fault:<id>")
      ->envname("FAULTS");
  app.add_option("--log-level", o.log_level, "trace|debug|info|warn|error")->envname("LOG_LEVEL")->capture_default_str();
  app.add_option("--rtc", o.rtc, "Run the real-time plane: WebRTC data channels + controller lease")
      ->envname("RTC_ENABLED");
  app.add_option("--lease-pubkey", o.lease_pubkey,
                 "Issuer public key (PEM) used to verify the controller lease; required with --rtc")
      ->envname("LEASE_PUBKEY_FILE");
  app.add_option("--video", o.video, "With --rtc: send an H.264 video track to the viewer")
      ->envname("VIDEO_ENABLED")->capture_default_str();
  app.add_option("--video-fps", o.video_fps, "Video frame rate")
      ->envname("VIDEO_FPS")->check(CLI::Range(1, 60))->capture_default_str();
  app.add_option("--video-kbps", o.video_kbps, "Video bitrate (kbit/s)")
      ->envname("VIDEO_KBPS")->check(CLI::Range(100, 20000))->capture_default_str();
  app.add_option("--camera", o.camera,
                 "Real turret camera (V4L2 UVC device, 1280x720 MJPEG), e.g. /dev/video0; default = sim view")
      ->envname("CAMERA_DEVICE");
  app.add_option("--backend", o.backend,
                 "Turret hardware: sim (SimTurret) or rpmsg (real FRDM-iMX93 M33 over RPMsg, run as root)")
      ->check(CLI::IsMember({"sim", "rpmsg"}))->envname("TURRET_BACKEND")->capture_default_str();
  app.add_option("--rpmsg-channel", o.rpmsg_channel, "RPMsg channel announced by the M33")
      ->envname("RPMSG_CHANNEL")->capture_default_str();
  app.add_option("--arena", o.arena,
                 "With --rtc: join the simulated tank arena (arena_sim): drive, arena camera, sim/arena/* topics")
      ->envname("ARENA_ENABLED")->capture_default_str();
}

bool is_tls_url(const std::string& url) { return starts_with(url, "ssl://") || starts_with(url, "mqtts://"); }

mobturret::ControlPlaneConfig control_plane_config(const Options& o) {
  mobturret::ControlPlaneConfig c;
  c.robot_id = o.robot_id;
  c.signal_in = o.rtc;
  if (o.rtc) {
    require_readable(o.lease_pubkey, "--lease-pubkey / LEASE_PUBKEY_FILE");
  }
  c.broker_url = starts_with(o.broker, "mqtts://") ? "ssl://" + o.broker.substr(8) : o.broker;

  if (!is_tls_url(o.broker)) {
    if (!o.ca_file.empty() || !o.cert_file.empty() || !o.key_file.empty())
      throw std::invalid_argument("--ca / --cert / --key (MQTT_CA_FILE / MQTT_CERT_FILE / MQTT_KEY_FILE) need an "
                                  "ssl:// or mqtts:// broker URL, got '" + o.broker + "'");
    c.username = o.username.empty() ? o.robot_id : o.username;
    c.password = o.password;
    return c;
  }

  if (o.cert_file.empty() != o.key_file.empty())
    throw std::invalid_argument("--cert / MQTT_CERT_FILE and --key / MQTT_KEY_FILE must be given together");
  require_readable(o.ca_file, "--ca / MQTT_CA_FILE");
  require_readable(o.cert_file, "--cert / MQTT_CERT_FILE");
  require_readable(o.key_file, "--key / MQTT_KEY_FILE");
  c.ca_file = o.ca_file;
  c.cert_file = o.cert_file;
  c.key_file = o.key_file;
  if (c.cert_file.empty()) {  // server-authenticated TLS + password
    c.username = o.username.empty() ? o.robot_id : o.username;
    c.password = o.password;
  }
  return c;
}

}  // namespace robot_sim
