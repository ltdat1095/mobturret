// arena_sim — the simulated arena + referee cameras (simulation only).
//
// Subscribes  sim/arena/+/input (QoS 0), sim/arena/+/fire (QoS 1)
// Publishes   sim/arena/world      (QoS 0, not retained, --world-hz)
//             arena/referee/hit    (QoS 1, one per hit)
//             arena/referee/poses  (QoS 0, ~5 Hz)
//
// MQTT callbacks only queue messages; the single-threaded main loop
// drains the queue into ArenaSim, steps it and publishes.
#include <atomic>
#include <chrono>
#include <csignal>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

#include <CLI/CLI.hpp>
#include <mqtt/async_client.h>
#include <spdlog/spdlog.h>

#include "mobturret/arena/arena_sim.hpp"

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
namespace arena = mobturret::arena;
namespace sim = mobturret::sim;

std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop = true; }

struct Options {
  std::string broker = "tcp://localhost:1883";
  std::string username;
  std::string password;
  std::string client_id = "arena_sim";
  double world_hz = 30;
  double poses_hz = 5;
  std::string log_level = "info";
};

struct Inbound {
  bool fire = false;
  std::string robot_id;
  std::string payload;
};

// "sim/arena/<id>/input" | "sim/arena/<id>/fire" -> (fire?, id). False otherwise.
bool parse_topic(const std::string& topic, Inbound& out) {
  static const std::string prefix = "sim/arena/";
  if (topic.rfind(prefix, 0) != 0) return false;
  const auto slash = topic.find('/', prefix.size());
  if (slash == std::string::npos) return false;
  const std::string kind = topic.substr(slash + 1);
  if (kind != "input" && kind != "fire") return false;
  out.fire = kind == "fire";
  out.robot_id = topic.substr(prefix.size(), slash - prefix.size());
  return arena::is_robot_id(out.robot_id);
}

class Mqtt {
 public:
  explicit Mqtt(const Options& o)
      : opt_(o), cli_(o.broker, o.client_id, mqtt::create_options(MQTTVERSION_5)) {
    cli_.set_connection_lost_handler([](const std::string& cause) {
      spdlog::warn("MQTT connection lost{}{}", cause.empty() ? "" : ": ", cause);
    });
    cli_.set_message_callback([this](mqtt::const_message_ptr msg) {
      Inbound in;
      if (!parse_topic(msg->get_topic(), in)) {
        spdlog::debug("ignored topic {}", msg->get_topic());
        return;
      }
      in.payload = msg->to_string();
      std::lock_guard<std::mutex> lk(m_);
      if (inbox_.size() < 4096) inbox_.push_back(std::move(in));
    });
  }

  std::deque<Inbound> drain() {
    std::deque<Inbound> out;
    std::lock_guard<std::mutex> lk(m_);
    out.swap(inbox_);
    return out;
  }

  void poll() {
    if (cli_.is_connected()) return;
    if (was_connected_) {
      was_connected_ = false;
      spdlog::warn("offline; reconnecting");
    }
    const auto now = Clock::now();
    if (now < next_attempt_) return;
    try {
      auto b = mqtt::connect_options_builder()
                   .mqtt_version(MQTTVERSION_5)
                   .clean_session(false)
                   .clean_start(true)
                   .keep_alive_interval(30s)
                   .connect_timeout(5s);
      if (!opt_.username.empty()) b.user_name(opt_.username);
      if (!opt_.password.empty()) b.password(opt_.password);
      cli_.connect(b.finalize())->wait();
      cli_.subscribe("sim/arena/+/input", 0)->wait_for(5s);
      cli_.subscribe("sim/arena/+/fire", 1)->wait_for(5s);
      was_connected_ = true;
      spdlog::info("connected to {} as {}", opt_.broker, opt_.client_id);
    } catch (const mqtt::exception& e) {
      spdlog::warn("connect to {} failed: {}", opt_.broker, e.what());
      if (cli_.is_connected()) {
        try { cli_.disconnect()->wait_for(2s); } catch (const mqtt::exception&) {}
      }
      next_attempt_ = Clock::now() + 2s;
    }
  }

  bool connected() const { return cli_.is_connected(); }

  bool publish(const char* topic, const std::string& payload, int qos) {
    if (!cli_.is_connected()) return false;
    try {
      cli_.publish(topic, payload.data(), payload.size(), qos, false);
      return true;
    } catch (const mqtt::exception& e) {
      spdlog::warn("publish {} failed: {}", topic, e.what());
      return false;
    }
  }

  void shutdown() {
    if (!cli_.is_connected()) return;
    try { cli_.disconnect()->wait_for(2s); } catch (const mqtt::exception& e) { spdlog::warn("shutdown: {}", e.what()); }
  }

 private:
  Options opt_;
  mqtt::async_client cli_;
  std::mutex m_;
  std::deque<Inbound> inbox_;
  Clock::time_point next_attempt_{};
  bool was_connected_ = false;
};

}  // namespace

int main(int argc, char** argv) {
  Options o;
  CLI::App app{"arena_sim — simulated tank arena + referee (sim/arena/*, arena/referee/*)"};
  app.add_option("--broker", o.broker, "MQTT broker URL (tcp://host:1883)")->envname("BROKER_URL")->capture_default_str();
  app.add_option("--username", o.username, "MQTT username")->envname("MQTT_USERNAME");
  app.add_option("--password", o.password, "MQTT password")->envname("MQTT_PASSWORD");
  app.add_option("--client-id", o.client_id, "MQTT client id")->envname("MQTT_CLIENT_ID")->capture_default_str();
  app.add_option("--world-hz", o.world_hz, "sim/arena/world publish rate")
      ->envname("WORLD_HZ")->check(CLI::Range(1.0, 120.0))->capture_default_str();
  app.add_option("--poses-hz", o.poses_hz, "arena/referee/poses publish rate")
      ->envname("POSES_HZ")->check(CLI::Range(0.5, 30.0))->capture_default_str();
  app.add_option("--log-level", o.log_level, "trace|debug|info|warn|error")->envname("LOG_LEVEL")->capture_default_str();
  CLI11_PARSE(app, argc, argv);
  spdlog::set_level(spdlog::level::from_str(o.log_level));
  if (o.broker.rfind("tcp://", 0) != 0) {
    spdlog::error("--broker must be tcp://host:port (TLS is not supported by arena_sim), got '{}'", o.broker);
    return 2;
  }

  std::signal(SIGINT, on_signal);
  std::signal(SIGTERM, on_signal);

  // Arena clock: Unix ms at start + monotonic elapsed (never jumps back).
  const auto t0 = Clock::now();
  const int64_t unix0 = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch()).count();
  auto now_ms = [&] {
    return unix0 + std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
  };

  arena::ArenaSim world;
  Mqtt mq(o);
  std::deque<sim::RefereeHit> pending_hits;  // kept across broker loss (QoS 1 events)
  const auto world_period = std::chrono::duration<double>(1.0 / o.world_hz);
  const auto poses_period = std::chrono::duration<double>(1.0 / o.poses_hz);
  auto next_world = Clock::now();
  auto next_poses = Clock::now();

  spdlog::info("arena_sim: layout {}, {} spawns, world {} Hz, poses {} Hz", world.layout().name,
               world.layout().spawns.size(), o.world_hz, o.poses_hz);

  while (!g_stop) {
    mq.poll();
    for (auto& in : mq.drain()) {
      const int64_t now = now_ms();
      if (in.fire) {
        auto f = sim::decode_sim_fire(in.payload);
        if (!f) { spdlog::debug("malformed fire from {}", in.robot_id); continue; }
        if (!world.on_fire(in.robot_id, *f, now)) spdlog::debug("fire from unknown robot {}", in.robot_id);
        else spdlog::info("{} fired shot {}", in.robot_id, f->shot_seq);
      } else {
        auto i = sim::decode_sim_input(in.payload);
        if (!i) { spdlog::debug("malformed input from {}", in.robot_id); continue; }
        switch (world.on_input(in.robot_id, *i, now)) {
          case arena::InputResult::kJoined: spdlog::info("{} joined ({} robots)", in.robot_id, world.robot_count()); break;
          case arena::InputResult::kArenaFull: spdlog::warn("arena full, ignoring {}", in.robot_id); break;
          case arena::InputResult::kUpdated: break;
        }
      }
    }

    const int64_t now = now_ms();
    world.step(now);
    for (const auto& id : world.take_removed()) spdlog::info("{} left (no input for 3 s)", id);
    for (auto& h : world.take_hits()) {
      spdlog::info("HIT {} -> {} shot {} {}", h.shooter_robot_id, h.target_robot_id, h.shot_seq, h.zone);
      pending_hits.push_back(std::move(h));
    }
    while (pending_hits.size() > 256) pending_hits.pop_front();
    while (!pending_hits.empty() && mq.publish(sim::kRefereeHitTopic, sim::encode(pending_hits.front()), 1))
      pending_hits.pop_front();

    const auto tnow = Clock::now();
    if (tnow >= next_world) {
      mq.publish(sim::kSimWorldTopic, sim::encode(world.snapshot(now)), 0);
      next_world += std::chrono::duration_cast<Clock::duration>(world_period);
      if (next_world < tnow) next_world = tnow;
    }
    if (tnow >= next_poses) {
      mq.publish(sim::kRefereePosesTopic, arena::encode_poses(now, world.poses()), 0);
      next_poses += std::chrono::duration_cast<Clock::duration>(poses_period);
      if (next_poses < tnow) next_poses = tnow;
    }
    std::this_thread::sleep_for(2ms);
  }
  mq.shutdown();
  spdlog::info("arena_sim stopped");
  return 0;
}
