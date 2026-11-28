// The robot's side of the simulated arena (contracts/arena): publishes
// sim/arena/{id}/input (applied drive + measured turret pose) at 30 Hz and
// sim/arena/{id}/fire for every shot that actually FIRED, and keeps the
// latest sim/arena/world snapshot for the turret camera and `status.pose`,
// plus the latest arena/match scoreboard (health bars over the other tanks).
//
// Transport-agnostic (publishes through a callback, payloads handed in), so
// it is unit tested without a broker. on_world() / latest() / own() / on_match() / match() are
// thread-safe (MQTT poll thread vs. video thread); tick() / on_fired() run
// on the main loop.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "mobturret/sim/arena_types.hpp"

namespace mobturret::sim {

struct ArenaLinkConfig {
  int64_t input_period_ms = 33;  // ~30 Hz
  int64_t stale_ms = 1000;       // no snapshot for this long → pose unknown
};

class ArenaLink {
 public:
  // (absolute topic, payload, qos, retain) -> true if handed to the broker.
  using Publish = std::function<bool(const std::string&, const std::string&, int, bool)>;
  using Clock = std::function<int64_t()>;  // Unix ms: ts_ms of the messages + staleness

  ArenaLink(std::string robot_id, Publish publish, Clock unix_now_ms, ArenaLinkConfig cfg = {});

  // A sim/arena/world payload. False (and ignored) when not decodable.
  bool on_world(const std::string& payload);

  // Latest snapshot (nullptr before the first one); `fresh` = received
  // within stale_ms.
  std::shared_ptr<const WorldSnapshot> latest(bool* fresh = nullptr) const;
  // An arena/match payload (edge game service, retained). False (and
  // ignored) when not decodable. Display only: nothing is enforced from it.
  bool on_match(const std::string& payload);
  // Latest match state (nullptr before the first one). Not aged out: the
  // edge republishes it (retained) on every change and at 1 Hz when live.
  std::shared_ptr<const MatchState> match() const;

  // This robot's entry in a fresh snapshot.
  std::optional<TankState> own() const;

  // Publishes sim/arena/{id}/input when input_period_ms has passed since the
  // last one. Returns true when one was sent.
  bool tick(double throttle, double turn, int16_t yaw_cdeg, int16_t pitch_cdeg);
  // A shot that actually went out: sim/arena/{id}/fire.
  bool on_fired(uint32_t shot_seq);

  const std::string& robot_id() const { return robot_id_; }

 private:
  std::string robot_id_;
  Publish publish_;
  Clock now_ms_;
  ArenaLinkConfig cfg_;
  int64_t last_input_ms_ = 0;

  mutable std::mutex m_;
  std::shared_ptr<const WorldSnapshot> world_;
  int64_t world_rx_ms_ = 0;
  std::shared_ptr<const MatchState> match_;
};

}  // namespace mobturret::sim
