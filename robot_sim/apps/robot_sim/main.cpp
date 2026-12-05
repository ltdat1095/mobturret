// robot_sim: core/ control plane + sim/SimTurret + local console.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <thread>

#include <CLI/CLI.hpp>
#include <spdlog/spdlog.h>

#include "config.hpp"
#include "console.hpp"
#include "mobturret/control_plane.hpp"
#include "mobturret/lease_verifier.hpp"
#include "mobturret/robot.hpp"
#include "mobturret/rtc_bridge.hpp"
#include "mobturret/rtc_session.hpp"
#include "mobturret/v4l2_camera.hpp"
#include "mobturret/video.hpp"
#include "mobturret/video_streamer.hpp"
#include "mobturret/sim/arena_link.hpp"
#include "mobturret/sim/sim_camera.hpp"
#include "mobturret/sim/sim_turret.hpp"
#include "mobturret/sim/world.hpp"
#ifdef MOBTURRET_HAVE_RPMSG
#include "rpmsg_turret.hpp"
#endif

namespace {

std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop = true; }

int64_t steady_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

}  // namespace

int main(int argc, char** argv) {
  CLI::App app{"robot_sim — MobTurret software robot (" ROBOT_SIM_VERSION ")"};
  robot_sim::Options o;
  robot_sim::add_options(app, o);
  CLI11_PARSE(app, argc, argv);

  spdlog::set_level(spdlog::level::from_str(o.log_level));
  static const std::regex uuid_re("^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$");
  if (!std::regex_match(o.robot_id, uuid_re)) {
    std::cerr << "--robot-id / ROBOT_ID must be a lowercase UUID, got '" << o.robot_id << "'\n";
    return 2;
  }
  mobturret::ControlPlaneConfig cp_cfg;
  try {
    cp_cfg = robot_sim::control_plane_config(o);
  } catch (const std::invalid_argument& e) {
    std::cerr << e.what() << "\n";
    return 2;
  }
  // Arena mode: the hull lives in arena_sim's world (sim/arena/*).
  const bool arena = o.arena && o.rtc;
  if (o.arena && !o.rtc) spdlog::warn("--arena needs --rtc (the drive comes from the data channel); ignored");
  if (arena) {
    cp_cfg.extra_subscriptions.push_back(mobturret::sim::kSimWorldTopic);
    // Edge scoreboard (retained): health bars over the other tanks.
    cp_cfg.extra_subscriptions.push_back(mobturret::sim::kArenaMatchTopic);
  }
  if (!cp_cfg.cert_file.empty() && (!o.username.empty() || !o.password.empty()))
    spdlog::warn("client certificate given: MQTT_USERNAME / MQTT_PASSWORD are not sent");

  mobturret::sim::SimConfig sim_cfg;
  sim_cfg.slew_cdeg_s = o.slew;
  mobturret::sim::SimTurret turret(sim_cfg, steady_ms);

  // --backend rpmsg: the real turret (M33 over RPMsg). The SimTurret above
  // stays for the console's fault commands; the Robot drives the M33.
  mobturret::TurretBackend* backend = &turret;
#ifdef MOBTURRET_HAVE_RPMSG
  std::unique_ptr<mobturret::RpmsgTurret> hw;
#endif
  if (o.backend == "rpmsg") {
#ifdef MOBTURRET_HAVE_RPMSG
    mobturret::RpmsgTurretConfig hw_cfg;
    hw_cfg.channel = o.rpmsg_channel;
    hw = std::make_unique<mobturret::RpmsgTurret>(hw_cfg);
    try {
      hw->open();
    } catch (const std::exception& e) {
      spdlog::error("rpmsg backend: {}", e.what());
      return 1;
    }
    backend = hw.get();
    if (o.video && o.camera.empty()) {
      spdlog::warn("--backend rpmsg: no --camera, video off (the sim view would not match the real turret)");
      o.video = false;
    }
#else
    spdlog::error("--backend rpmsg: built without MOBTURRET_ENABLE_RPMSG");
    return 2;
#endif
  }

  mobturret::ControlPlane control(cp_cfg);

  mobturret::RobotConfig robot_cfg;
  robot_cfg.firmware_version = std::string("robot_sim-") + ROBOT_SIM_VERSION;
  robot_cfg.telemetry_hz = o.telemetry_hz;
  if (o.ammo >= 0) robot_cfg.initial_ammo = static_cast<uint32_t>(o.ammo);
  mobturret::Robot robot(
      robot_cfg, *backend,
      [&control](const std::string& sub, const std::string& payload, int qos, bool retain) {
        return control.publish(sub, payload, qos, retain);
      },
      steady_ms);

  std::unique_ptr<mobturret::sim::ArenaLink> link;
  if (arena) {
    link = std::make_unique<mobturret::sim::ArenaLink>(
        o.robot_id,
        [&control](const std::string& topic, const std::string& payload, int qos, bool retain) {
          return control.publish_topic(topic, payload, qos, retain);
        },
        [] { return mobturret::unix_ms(); });
    control.set_on_message([&link](const std::string& topic, const std::string& payload) {
      if (topic == mobturret::sim::kSimWorldTopic) {
        if (!link->on_world(payload)) spdlog::debug("arena: undecodable world snapshot");
      } else if (topic == mobturret::sim::kArenaMatchTopic) {
        if (!link->on_match(payload)) spdlog::debug("arena: undecodable arena/match");
      }
    });
  }

  control.set_on_connected([&robot] { robot.on_connected(); });
  control.set_on_desired([&robot](const std::string& p) { robot.on_desired(p); });

  // The simulated 3D world the turret camera looks at. Declared before the
  // video source / streamer so it outlives them.
  mobturret::sim::World world;
  // HUD state for the video overlay: written on the main loop, read on the
  // video thread.
  std::mutex hud_m;
  mobturret::OverlayInfo hud;
  std::atomic<int64_t> flash_until_ms{0};

  // Real-time plane: WebRTC data channels + controller lease (design.md §3.3).
  std::unique_ptr<mobturret::RtcBridge> bridge;
  std::unique_ptr<mobturret::VideoSource> video_source;
  std::unique_ptr<mobturret::VideoStreamer> streamer;
  if (o.rtc) {
    std::ifstream key_file(o.lease_pubkey, std::ios::binary);
    std::string pem((std::istreambuf_iterator<char>(key_file)), std::istreambuf_iterator<char>());
    auto session = mobturret::make_rtc_session();
    if (!session) {
      std::cerr << "--rtc: this build has no WebRTC support (MOBTURRET_ENABLE_RTC=OFF)\n";
      return 2;
    }
    // Video plane: offer a sendonly H.264 track; the streamer stays idle
    // until a viewer's track opens.
    if (o.video) {
      // The turret camera: the 3D world seen from the current servo pose
      // (arena mode: from this tank's hull pose in the arena snapshot).
      auto hud_fn = [&] {
        mobturret::OverlayInfo h;
        {
          std::lock_guard<std::mutex> lk(hud_m);
          h = hud;
        }
        h.muzzle_flash = steady_ms() < flash_until_ms.load();
        return h;
      };
      if (!o.camera.empty()) {
        std::string cam_err;
        mobturret::V4l2CameraConfig cc;
        cc.device = o.camera;
        cc.fps = 30;
        video_source = mobturret::make_v4l2_camera(cc, cam_err);
        if (!video_source) {
          spdlog::error("--camera: {}", cam_err);
          return 1;
        }
      } else if (link) {
        video_source = std::make_unique<mobturret::sim::SimCamera>(
            [&link, id = o.robot_id] { return mobturret::sim::ArenaView{link->latest(), id, link->match()}; },
            [&turret] { return turret.read(); }, hud_fn);
      } else {
        video_source =
            std::make_unique<mobturret::sim::SimCamera>(world, [&turret] { return turret.read(); }, hud_fn);
      }
      auto encoder = mobturret::make_h264_encoder(video_source->width(), video_source->height(), o.video_fps,
                                                  o.video_kbps);
      if (encoder) {
        session->enable_video(true);
        // The bridge owns the session; the streamer is stopped before the
        // bridge goes away (end of main).
        streamer = std::make_unique<mobturret::VideoStreamer>(*video_source, std::move(encoder), *session,
                                                              o.video_fps);
      } else {
        spdlog::warn("--video: this build has no H.264 encoder (MOBTURRET_ENABLE_VIDEO=OFF); no video track");
      }
    }
    // Unix clock: the lease `exp` is wall-clock time.
    auto verifier = std::make_shared<mobturret::LeaseVerifier>(pem);
    bridge = std::make_unique<mobturret::RtcBridge>(
        robot, o.robot_id, std::move(session),
        [verifier](const std::string& jwt, mobturret::LeaseVerifier::Lease& out, std::string& err) {
          return verifier->verify(jwt, out, err);
        },
        [&control](const std::string& sub, const std::string& payload, int qos, bool retain) {
          return control.publish(sub, payload, qos, retain);
        },
        [] { return mobturret::unix_ms(); });
    control.set_on_signal([&bridge](const std::string& p) { bridge->on_signal(p); });
    // Fired shot: muzzle flash on the video. Standalone: did the crosshair
    // hit a target? Arena: arena_sim flies the dart and decides.
    bridge->set_on_fire([&](bool fired, uint32_t shot_seq) {
      if (!fired) return;
      const int64_t now = steady_ms();
      flash_until_ms = now + 150;
      if (link) {
        if (!link->on_fired(shot_seq)) spdlog::warn("arena: fire shot_seq={} not sent (offline)", shot_seq);
        return;
      }
      const auto pose = turret.read();
      if (auto t = world.hit_test(pose.yaw_cdeg, pose.pitch_cdeg, now)) {
        world.mark_hit(*t, now);
        spdlog::info("shot hit target {}", *t);
      } else {
        spdlog::info("shot missed");
      }
    });
    if (link) {
      bridge->set_pose_source([&link]() -> std::optional<mobturret::Pose> {
        if (auto t = link->own()) return mobturret::Pose{t->x_m, t->z_m, t->heading_cdeg};
        return std::nullopt;
      });
    }
    bridge->start();
    if (streamer) streamer->start();
  }

  robot_sim::Console console(
      robot, turret, [&control](int sec) { control.drop_for(sec); }, [] { g_stop = true; });

  // FAULTS / --faults reuse the console commands ("servo_fault:2" -> "servo_fault 2").
  std::istringstream fl(o.faults);
  for (std::string f; std::getline(fl, f, ',');) {
    if (f.empty()) continue;
    std::replace(f.begin(), f.end(), ':', ' ');
    spdlog::info("startup fault: {}", console.handle(f));
  }

  std::signal(SIGINT, on_signal);
  std::signal(SIGTERM, on_signal);

  spdlog::info("robot_sim {} robot_id={} broker={}{}", ROBOT_SIM_VERSION, o.robot_id, cp_cfg.broker_url,
               cp_cfg.cert_file.empty() ? "" : " (client certificate)");
  std::cout << robot_sim::Console::help() << std::endl;

  // Detached: std::getline cannot be interrupted; the process exit ends it.
  std::thread([&console] {
    for (std::string line; !g_stop && std::getline(std::cin, line);) {
      const std::string out = console.handle(line);
      if (!out.empty()) std::cout << out << std::endl;
    }
    if (!g_stop) spdlog::info("stdin closed; console disabled (robot keeps running)");
  }).detach();

  if (link) spdlog::info("arena mode: {} + {} in, {} out", mobturret::sim::kSimWorldTopic, mobturret::sim::kArenaMatchTopic,
                         mobturret::sim::sim_input_topic(o.robot_id));
  // 10 ms in arena mode: sim/arena/{id}/input goes out at ~30 Hz.
  const auto period = std::chrono::milliseconds(link ? 10 : 50);
  while (!g_stop) {
    control.poll();
    if (bridge) bridge->tick();
    robot.tick();
    if (link) {
      const auto d = bridge->applied_drive();
      const auto r = turret.read();
      link->tick(d.throttle, d.turn, r.yaw_cdeg, r.pitch_cdeg);
    }
    if (streamer) {
      const auto snap = robot.snapshot();
      std::lock_guard<std::mutex> lk(hud_m);
      hud.mode = mobturret::to_string(snap.mode);
      hud.armed = snap.armed;
      hud.ammo_left = snap.ammo_left;
      hud.has_lease = bridge && bridge->lease_valid();
      hud.hp = snap.hp;
      hud.match_phase = snap.match_phase;
    }
    std::this_thread::sleep_for(period);
  }

  spdlog::info("shutting down");
  if (streamer) streamer->stop();
  control.shutdown();
  return 0;
}
