// RtcSession is the robot's half of the real-time plane (design.md §3.4):
// a WebRTC peer with two data channels and a signalling channel.
//
// The robot is the master: the app asks for a session ("hello"), the robot
// answers with an offer. Signalling messages are provider-specific JSON
// (contracts/rtc/signal.schema.json); this build uses the "ws" flavour —
// the messages travel over the robot's MQTT connection
// (turret/{id}/signal/{in,out}) and the server relays them for the app.
//
// The interface hides the WebRTC library, so the rest of core/ (and the
// real robot's cloud_bridge) does not depend on it.
#pragma once

#include <functional>
#include <memory>
#include <cstdint>
#include <string>
#include <vector>

namespace mobturret {

class RtcSession {
 public:
  // A message received on a data channel ("control" or "fire").
  using MessageHandler = std::function<void(const std::string& channel, const std::string& payload)>;
  // A signalling message to publish to the robot's signalling topic.
  using SignalOut = std::function<void(const std::string& json)>;

  virtual ~RtcSession() = default;

  // Handlers must be set before start().
  virtual void set_message_handler(MessageHandler h) = 0;
  virtual void set_signal_out(SignalOut s) = 0;

  // start() prepares the peer; the offer is sent when the app says hello.
  virtual void start() = 0;

  // Handles one signalling message from the app.
  virtual void on_signal(const std::string& json) = 0;

  // Drive the ICE state machine. Call from the main loop.
  virtual void poll() = 0;

  // Send on a data channel; false if the channel is not open.
  virtual bool send(const std::string& channel, const std::string& payload) = 0;

  virtual bool connected() const = 0;
  virtual void close() = 0;

  // --- Video (design.md §3.4). Optional: the defaults mean "no video". ---
  // Offer a sendonly H.264 track in every new session. Call before start().
  virtual void enable_video(bool /*on*/) {}
  // True while the current session's video track is open (a viewer exists).
  virtual bool video_open() const { return false; }
  // Sends one Annex-B access unit; rtp_timestamp_90khz is relative to the
  // stream start (the session adds its random RTP offset). Thread-safe.
  virtual bool send_video(const std::vector<uint8_t>& /*annexb*/, uint32_t /*rtp_timestamp_90khz*/) {
    return false;
  }
  // True once after the receiver asked for a keyframe (PLI/FIR) or a new
  // track opened. Thread-safe.
  virtual bool take_keyframe_request() { return false; }
};

// Creates the WebRTC session. Returns nullptr when the build has no WebRTC
// support (MOBTURRET_ENABLE_RTC=OFF).
std::unique_ptr<RtcSession> make_rtc_session();

}  // namespace mobturret
