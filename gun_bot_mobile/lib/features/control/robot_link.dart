import 'dart:async';
import 'dart:convert';

import 'package:flutter/foundation.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_webrtc/flutter_webrtc.dart';
import 'package:material_ui/material_ui.dart';

import '../../core/api_client.dart';
import '../../core/api_error.dart';
import 'rtc_models.dart';
import 'signaling.dart';

enum LinkState { connecting, connected, reconnecting, failed, closed }

sealed class LinkEvent {
  const LinkEvent();
}

class LinkStateChanged extends LinkEvent {
  const LinkStateChanged(this.state, [this.reason]);
  final LinkState state;
  final String? reason;
}

class ChannelOpened extends LinkEvent {
  const ChannelOpened(this.channel);
  final RtcChannel channel;
}

class ChannelMessage extends LinkEvent {
  const ChannelMessage(this.channel, this.message);
  final RtcChannel channel;
  final RobotMessage message;
}

/// The real-time plane to one robot: video in, two data channels
/// (design.md §3.4). The control logic only sees this interface, so it is
/// tested with a fake and never touches flutter_webrtc.
abstract class RobotLink {
  Stream<LinkEvent> get events;

  /// Negotiates the connection. Progress and failures arrive as [events].
  Future<void> open();

  /// Sends one JSON message; dropped silently if [channel] is not open.
  void send(RtcChannel channel, Map<String, dynamic> message);

  /// The robot's video, or a placeholder until the track arrives.
  Widget buildVideo(BuildContext context);

  /// Whether the video track has arrived.
  ValueListenable<bool> get hasVideo;

  Future<void> close();
}

typedef RobotLinkFactory = RobotLink Function(RtcSession session);

final robotLinkFactoryProvider = Provider<RobotLinkFactory>((ref) {
  final dio = ref.watch(dioProvider);
  return (session) =>
      WebRtcRobotLink(session, signalingClientFor(session.signaling, dio: dio));
});

/// flutter_webrtc implementation (contracts/rtc/README.md). The app sends
/// `hello`; the robot creates the data channels (`control` unordered / no
/// retransmits, `fire` ordered / reliable) and the video track, and offers;
/// the app answers.
class WebRtcRobotLink implements RobotLink {
  WebRtcRobotLink(this.session, this.signaling);

  final RtcSession session;
  final SignalingClient signaling;

  final _events = StreamController<LinkEvent>.broadcast();
  final _renderer = RTCVideoRenderer();
  final _hasVideo = ValueNotifier(false);
  final _channels = <RtcChannel, RTCDataChannel>{};
  final _pendingCandidates = <RTCIceCandidate>[];
  RTCPeerConnection? _pc;
  StreamSubscription<SignalMessage>? _signalSub;
  bool _remoteSet = false;
  bool _closed = false;

  @override
  Stream<LinkEvent> get events => _events.stream;

  void _emit(LinkEvent e) {
    // Browser console / logcat: the first thing to look at in the field.
    switch (e) {
      case LinkStateChanged(:final state, :final reason):
        debugPrint(
          '[rtc] link ${state.name}${reason == null ? '' : ': $reason'}',
        );
      case ChannelOpened(:final channel):
        debugPrint('[rtc] channel ${channel.name} open');
      case ChannelMessage(message: LeaseAck(:final ok, :final reason)):
        debugPrint('[rtc] lease_ack ok=$ok${reason == null ? '' : ' $reason'}');
      case ChannelMessage(
        message: FireResult(:final seq, :final fired, :final refuseReason),
      ):
        debugPrint(
          '[rtc] fire_result seq=$seq ${fired ? 'FIRED' : 'REFUSED $refuseReason'}',
        );
      case ChannelMessage():
        break;
    }
    if (!_events.isClosed) _events.add(e);
  }

  void _fail(String reason) {
    if (_closed) return;
    _emit(LinkStateChanged(LinkState.failed, reason));
  }

  @override
  Future<void> open() async {
    _emit(const LinkStateChanged(LinkState.connecting));
    try {
      await _renderer.initialize();
      final pc = await createPeerConnection({
        'iceServers': [for (final s in session.iceServers) s.toRtcConfig()],
        'sdpSemantics': 'unified-plan',
      });
      _pc = pc;
      pc.onConnectionState = _onConnectionState;
      pc.onIceCandidate = (c) {
        signaling.send(
          SignalCandidate(
            candidate: c.candidate ?? '',
            sdpMid: c.sdpMid,
            sdpMLineIndex: c.sdpMLineIndex,
          ),
        );
      };
      pc.onTrack = (e) async {
        debugPrint(
          '[rtc] track ${e.track.kind} (streams: ${e.streams.length})',
        );
        if (e.track.kind != 'video') return;
        // Some stacks deliver the track without a stream: wrap it.
        final stream = e.streams.isNotEmpty
            ? e.streams.first
            : (await createLocalMediaStream('robot-video')
                ..addTrack(e.track));
        _renderer.srcObject = stream;
        _hasVideo.value = true;
      };
      pc.onDataChannel = _adoptChannel;

      await signaling.connect();
      _signalSub = signaling.messages.listen(
        _onSignal,
        onError: (Object e) => _fail('signaling error: ${errorMessage(e)}'),
        onDone: () {
          // Signaling may end once connected (KVS idle timeout); only
          // fatal while still negotiating.
          if (!_remoteSet) _fail('signaling closed');
        },
      );
      signaling.send(const SignalHello());
    } catch (e) {
      _fail('could not start WebRTC: $e');
    }
  }

  /// A data channel the robot created; unknown labels are ignored.
  void _adoptChannel(RTCDataChannel dc) {
    final channel = RtcChannel.values
        .where((c) => c.name == dc.label)
        .firstOrNull;
    if (channel == null) return;
    _channels[channel] = dc;
    dc.onDataChannelState = (s) {
      if (s == RTCDataChannelState.RTCDataChannelOpen) {
        _emit(ChannelOpened(channel));
      }
    };
    dc.onMessage = (m) {
      if (m.isBinary) return;
      try {
        final json = jsonDecode(m.text);
        if (json is! Map<String, dynamic>) return;
        final msg = RobotMessage.fromJson(json);
        if (msg != null) _emit(ChannelMessage(channel, msg));
      } on FormatException {
        // Tolerant consumer: skip malformed messages.
      } on TypeError {
        // Wrong field types — skip.
      }
    };
    // Announced already open (some platforms): report it now.
    if (dc.state == RTCDataChannelState.RTCDataChannelOpen) {
      _emit(ChannelOpened(channel));
    }
  }

  Future<void> _onSignal(SignalMessage m) async {
    final pc = _pc;
    if (pc == null) return;
    try {
      switch (m) {
        case SignalOffer(:final sdp):
          if (_remoteSet) return; // one negotiation per session
          await pc.setRemoteDescription(RTCSessionDescription(sdp, 'offer'));
          _remoteSet = true;
          final answer = await pc.createAnswer();
          await pc.setLocalDescription(answer);
          signaling.send(SignalAnswer(answer.sdp!));
          for (final c in _pendingCandidates) {
            await pc.addCandidate(c);
          }
          _pendingCandidates.clear();
        case SignalCandidate(
          :final candidate,
          :final sdpMid,
          :final sdpMLineIndex,
        ):
          if (candidate.isEmpty) return; // end of candidates
          final c = RTCIceCandidate(candidate, sdpMid, sdpMLineIndex);
          if (_remoteSet) {
            await pc.addCandidate(c);
          } else {
            _pendingCandidates.add(c);
          }
        case SignalBye(:final reason):
          _fail(reason ?? 'robot ended the session');
        case SignalAnswer() || SignalHello():
          break; // the robot is the offerer
      }
    } catch (e) {
      _fail('negotiation failed: $e');
    }
  }

  void _onConnectionState(RTCPeerConnectionState s) {
    switch (s) {
      case RTCPeerConnectionState.RTCPeerConnectionStateConnected:
        signaling.setIdle(true);
        _emit(const LinkStateChanged(LinkState.connected));
      case RTCPeerConnectionState.RTCPeerConnectionStateDisconnected:
        _emit(const LinkStateChanged(LinkState.reconnecting));
      case RTCPeerConnectionState.RTCPeerConnectionStateFailed:
        _fail('connection failed');
      case RTCPeerConnectionState.RTCPeerConnectionStateClosed:
        if (!_closed) _emit(const LinkStateChanged(LinkState.closed));
      default:
        break;
    }
  }

  @override
  void send(RtcChannel channel, Map<String, dynamic> message) {
    final dc = _channels[channel];
    if (dc == null || dc.state != RTCDataChannelState.RTCDataChannelOpen) {
      return;
    }
    dc.send(RTCDataChannelMessage(jsonEncode(message)));
  }

  /// True once the robot's video track is attached (diagnostics).
  @override
  ValueListenable<bool> get hasVideo => _hasVideo;

  @override
  Widget buildVideo(BuildContext context) => ValueListenableBuilder<bool>(
    valueListenable: _hasVideo,
    builder: (context, has, _) => has
        ? RTCVideoView(
            _renderer,
            objectFit: RTCVideoViewObjectFit.RTCVideoViewObjectFitContain,
          )
        : const Center(
            child: Text(
              'Waiting for video…',
              style: TextStyle(color: Colors.white70),
            ),
          ),
  );

  @override
  Future<void> close() async {
    if (_closed) return;
    _closed = true;
    // Swap the view to the placeholder before the renderer goes away; the
    // notifier itself is not disposed because a view may still listen.
    _hasVideo.value = false;
    signaling.send(const SignalBye('viewer closed'));
    unawaited(_signalSub?.cancel());
    await signaling.close();
    for (final dc in _channels.values) {
      await dc.close();
    }
    await _pc?.close();
    _renderer.srcObject = null;
    await _renderer.dispose();
    await _events.close();
  }
}
