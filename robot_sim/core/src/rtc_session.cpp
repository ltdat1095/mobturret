#include "mobturret/rtc_session.hpp"

#ifdef MOBTURRET_ENABLE_RTC

#include <nlohmann/json.hpp>

#include <rtc/rtc.hpp>
#include <spdlog/spdlog.h>

#include <atomic>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <random>
#include <vector>

namespace mobturret {
namespace {

using json = nlohmann::json;

// The robot creates both channels: the app receives them (design.md §3.4 —
// `control` is unreliable/unordered, `fire` is ordered/reliable).
rtc::DataChannelInit control_init() {
  rtc::DataChannelInit init;
  init.reliability.unordered = true;
  init.reliability.maxRetransmits = 0;
  return init;
}

rtc::DataChannelInit fire_init() {
  rtc::DataChannelInit init;  // ordered + reliable (the defaults)
  return init;
}

// Video track (contracts/rtc/README.md): H.264 Constrained Baseline, what
// every browser decodes in hardware or software.
constexpr int kVideoPayloadType = 96;
constexpr const char* kH264Fmtp = "profile-level-id=42e01f;packetization-mode=1;level-asymmetry-allowed=1";
constexpr size_t kRtpMtu = 1200;  // payload fragment size: fits any path MTU with SRTP + TURN overhead
constexpr const char* kVideoCname = "robot";
constexpr const char* kVideoMsid = "robot-video";

class WebRtcSession final : public RtcSession {
 public:
  WebRtcSession() = default;
  ~WebRtcSession() override { close(); }

  void set_message_handler(MessageHandler h) override { on_message_ = std::move(h); }
  void set_signal_out(SignalOut s) override { on_signal_out_ = std::move(s); }
  void enable_video(bool on) override { video_enabled_ = on; }

  void start() override {
    // RTC_LOG=verbose|debug|info|warning: libdatachannel's own log (ICE / DTLS / SCTP), for bring-up.
    if (const char* lv = std::getenv("RTC_LOG")) {
      const std::string l = lv;
      rtc::InitLogger(l == "verbose" ? rtc::LogLevel::Verbose
                      : l == "debug" ? rtc::LogLevel::Debug
                      : l == "info"  ? rtc::LogLevel::Info
                                     : rtc::LogLevel::Warning);
    }
    peer_ = std::make_shared<rtc::PeerConnection>(rtc::Configuration{});
    peer_->onLocalDescription([this](rtc::Description d) {
      json m;
      m["v"] = 1;
      m["type"] = "offer";
      m["sdp"] = std::string(d);
      publish(m.dump());
    });
    peer_->onLocalCandidate([this](rtc::Candidate c) {
      // contracts/rtc/signal.schema.json: nested RTCIceCandidateInit.
      json m;
      m["v"] = 1;
      m["type"] = "candidate";
      m["candidate"] = {{"candidate", c.candidate()}, {"sdp_mid", c.mid()}, {"sdp_mline_index", nullptr}};
      publish(m.dump());
    });
    peer_->onStateChange([this](rtc::PeerConnection::State s) {
      spdlog::info("webrtc: state {}", static_cast<int>(s));
      if (s == rtc::PeerConnection::State::Failed || s == rtc::PeerConnection::State::Closed) {
        std::lock_guard<std::mutex> lk(dc_m_);
        dc_control_.reset();
        dc_fire_.reset();
        video_.reset();
      }
    });
    peer_->onDataChannel([this](std::shared_ptr<rtc::DataChannel> dc) {
      spdlog::info("webrtc: remote data channel {}", dc->label());
    });
  }

  void on_signal(const std::string& payload) override {
    json m;
    try {
      m = json::parse(payload);
    } catch (const std::exception& e) {
      spdlog::warn("webrtc: bad signalling message: {}", e.what());
      return;
    }
    const std::string type = m.value("type", "");
    if (type == "hello") {
      // Every hello is a new session (app reconnect): drop the old peer.
      reset();
      make_offer();
    } else if (type == "answer") {
      apply_answer(m);
    } else if (type == "candidate") {
      apply_candidate(m);
    } else if (type == "bye") {
      spdlog::info("webrtc: app ended the session");
      reset();
    }
  }

  void poll() override {
    // libdatachannel drives ICE in its own threads; nothing to do here but
    // keep the peer alive.
  }

  bool send(const std::string& channel, const std::string& payload) override {
    std::shared_ptr<rtc::DataChannel> dc;
    {
      std::lock_guard<std::mutex> lk(dc_m_);
      dc = (channel == "fire") ? dc_fire_ : dc_control_;
    }
    if (!dc || !dc->isOpen()) return false;
    try {
      return dc->send(payload);
    } catch (const std::exception& e) {
      spdlog::warn("webrtc: send on {} failed: {}", channel, e.what());
      return false;
    }
  }

  bool video_open() const override {
    std::lock_guard<std::mutex> lk(dc_m_);
    return video_ && video_->isOpen();
  }

  bool send_video(const std::vector<uint8_t>& annexb, uint32_t rtp_timestamp_90khz) override {
    std::shared_ptr<rtc::Track> track;
    uint32_t start = 0;
    {
      std::lock_guard<std::mutex> lk(dc_m_);
      track = video_;
      start = video_start_ts_;
    }
    if (!track || !track->isOpen() || annexb.empty()) return false;
    try {
      // FrameInfo(uint32_t) is the absolute RTP timestamp.
      track->sendFrame(reinterpret_cast<const rtc::byte*>(annexb.data()), annexb.size(),
                       rtc::FrameInfo(start + rtp_timestamp_90khz));
      return true;
    } catch (const std::exception& e) {
      spdlog::warn("webrtc: video send failed: {}", e.what());
      return false;
    }
  }

  bool take_keyframe_request() override { return keyframe_requested_.exchange(false); }

  bool connected() const override {
    return peer_ && peer_->state() == rtc::PeerConnection::State::Connected;
  }

  void close() override {
    {
      // Not held across peer_->close(): it may call onStateChange inline.
      std::lock_guard<std::mutex> lk(dc_m_);
      dc_control_.reset();
      dc_fire_.reset();
      video_.reset();
    }
    if (peer_) {
      peer_->close();
      peer_.reset();
    }
  }

 private:
  void publish(const std::string& json_payload) {
    if (on_signal_out_) on_signal_out_(json_payload);
  }

  void reset() {
    close();
    have_remote_ = false;
    pending_candidates_.clear();
  }

  void make_offer() {
    if (!peer_) start();

    // Media first: the track has to exist before setLocalDescription so it
    // is in the offer.
    if (video_enabled_) add_video_track();

    // (Re)create the channels for the new session.
    auto control = peer_->createDataChannel("control", control_init());
    auto fire = peer_->createDataChannel("fire", fire_init());
    control->onOpen([this]() { spdlog::info("webrtc: control channel open"); });
    control->onMessage([this](std::variant<rtc::binary, std::string> msg) {
      if (std::holds_alternative<std::string>(msg)) deliver("control", std::get<std::string>(msg));
    });
    fire->onOpen([this]() { spdlog::info("webrtc: fire channel open"); });
    fire->onMessage([this](std::variant<rtc::binary, std::string> msg) {
      if (std::holds_alternative<std::string>(msg)) deliver("fire", std::get<std::string>(msg));
    });
    {
      std::lock_guard<std::mutex> lk(dc_m_);
      dc_control_ = control;
      dc_fire_ = fire;
    }

    peer_->setLocalDescription(rtc::Description::Type::Offer);
    spdlog::info("webrtc: offer created");
  }

  void add_video_track() {
    static std::mt19937 rng{std::random_device{}()};
    const uint32_t ssrc = rng() | 1u;  // never 0

    rtc::Description::Video media("video", rtc::Description::Direction::SendOnly);
    media.addH264Codec(kVideoPayloadType, std::string(kH264Fmtp));
    media.addSSRC(ssrc, std::string(kVideoCname), std::string(kVideoMsid), std::string("video"));
    auto track = peer_->addTrack(media);

    // RtpPacketizationConfig picks a random start timestamp/sequence.
    auto cfg = std::make_shared<rtc::RtpPacketizationConfig>(ssrc, kVideoCname, kVideoPayloadType,
                                                             rtc::H264RtpPacketizer::ClockRate);
    auto packetizer =
        std::make_shared<rtc::H264RtpPacketizer>(rtc::NalUnit::Separator::StartSequence, cfg, kRtpMtu);
    packetizer->addToChain(std::make_shared<rtc::RtcpSrReporter>(cfg));
    packetizer->addToChain(std::make_shared<rtc::RtcpNackResponder>());
    packetizer->addToChain(std::make_shared<rtc::PliHandler>([this]() {
      spdlog::debug("webrtc: keyframe requested (PLI/FIR)");
      keyframe_requested_ = true;
    }));
    track->setMediaHandler(packetizer);
    track->onOpen([this]() {
      spdlog::info("webrtc: video track open");
      keyframe_requested_ = true;  // the new viewer needs SPS/PPS + IDR now
    });
    track->onClosed([]() { spdlog::info("webrtc: video track closed"); });

    std::lock_guard<std::mutex> lk(dc_m_);
    video_ = track;
    video_start_ts_ = cfg->startTimestamp;
  }

  void apply_answer(const json& m) {
    if (!peer_) return;
    try {
      peer_->setRemoteDescription(rtc::Description(m.value("sdp", ""), rtc::Description::Type::Answer));
      have_remote_ = true;
      // Candidates that arrived before the answer.
      for (const auto& c : pending_candidates_) peer_->addRemoteCandidate(c);
      pending_candidates_.clear();
      spdlog::info("webrtc: answer applied");
    } catch (const std::exception& e) {
      spdlog::warn("webrtc: bad answer: {}", e.what());
    }
  }

  void apply_candidate(const json& m) {
    if (!m.contains("candidate") || !m["candidate"].is_object()) return;
    const auto& ci = m["candidate"];
    const std::string cand = ci.value("candidate", "");
    const std::string mid = ci.contains("sdp_mid") && ci["sdp_mid"].is_string() ? ci["sdp_mid"].get<std::string>() : "0";
    if (cand.empty() || !peer_) return;
    rtc::Candidate c(cand, mid);
    if (!have_remote_) {
      pending_candidates_.push_back(c);
      return;
    }
    try {
      peer_->addRemoteCandidate(c);
    } catch (const std::exception& e) {
      spdlog::warn("webrtc: bad candidate: {}", e.what());
    }
  }

  void deliver(const std::string& channel, const std::string& payload) {
    if (on_message_) on_message_(channel, payload);
  }

  std::shared_ptr<rtc::PeerConnection> peer_;
  mutable std::mutex dc_m_;  // dc_* / video_ are reset from libdatachannel's threads
  std::shared_ptr<rtc::DataChannel> dc_control_;
  std::shared_ptr<rtc::DataChannel> dc_fire_;
  std::shared_ptr<rtc::Track> video_;
  uint32_t video_start_ts_ = 0;
  bool video_enabled_ = false;
  std::atomic<bool> keyframe_requested_{false};
  std::vector<rtc::Candidate> pending_candidates_;
  bool have_remote_ = false;
  MessageHandler on_message_;
  SignalOut on_signal_out_;
};

}  // namespace

std::unique_ptr<RtcSession> make_rtc_session() { return std::make_unique<WebRtcSession>(); }

}  // namespace mobturret

#else  // !MOBTURRET_ENABLE_RTC

namespace mobturret {

std::unique_ptr<RtcSession> make_rtc_session() { return nullptr; }

}  // namespace mobturret

#endif
