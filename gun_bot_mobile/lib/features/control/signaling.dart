import 'dart:async';
import 'dart:convert';

import 'package:dio/dio.dart';
import 'package:web_socket_channel/web_socket_channel.dart';

import '../../core/api_error.dart';
import 'rtc_models.dart';

/// Provider-neutral signaling (design.md §3.4.1–3.4.2). Everything above
/// this interface speaks [SignalMessage] only; which implementation is used
/// depends solely on `RtcSession.signaling.type`.
abstract class SignalingClient {
  /// Opens the connection. Throws if it cannot be established.
  Future<void> connect();

  /// Messages from the robot. Completes when the connection closes.
  Stream<SignalMessage> get messages;

  void send(SignalMessage message);

  /// Negotiation is over (peer connected): a polling transport may slow
  /// down. Messages still flow (e.g. a robot `bye`).
  void setIdle(bool idle) {}

  Future<void> close();
}

typedef WebSocketConnector = WebSocketChannel Function(Uri url);

WebSocketChannel _defaultConnector(Uri url) => WebSocketChannel.connect(url);

/// [dio] is the authenticated API client (needed for `relay`).
SignalingClient signalingClientFor(
  SignalingInfo info, {
  required Dio dio,
  WebSocketConnector connector = _defaultConnector,
}) => switch (info.type) {
  SignalingType.relay => RelaySignalingClient(dio, info.url.toString()),
  SignalingType.ws => WsSignalingClient(info.url, connector: connector),
  SignalingType.kvs => KvsSignalingClient(info.url, connector: connector),
};

/// `relay`: the API relays canonical messages to the robot over MQTT
/// (`POST {path}` one message; `GET {path}?since=N` → `{items:[{seq,msg}],
/// next}`). Polls fast while negotiating, slowly once idle.
class RelaySignalingClient implements SignalingClient {
  RelaySignalingClient(
    this._dio,
    this.path, {
    this.fastPoll = const Duration(milliseconds: 200),
    this.slowPoll = const Duration(seconds: 2),
  });

  final Dio _dio;
  final String path;
  final Duration fastPoll;
  final Duration slowPoll;
  final _out = StreamController<SignalMessage>.broadcast();
  Timer? _timer;
  int _since = 0;
  bool _idle = false;
  bool _closed = false;
  bool _polling = false;

  @override
  Stream<SignalMessage> get messages => _out.stream;

  @override
  Future<void> connect() async => _schedule(Duration.zero);

  void _schedule(Duration d) {
    if (_closed) return;
    _timer?.cancel();
    _timer = Timer(d, _poll);
  }

  Future<void> _poll() async {
    if (_closed || _polling) return;
    _polling = true;
    try {
      final res = await apiCall(
        () => _dio.get<Map<String, dynamic>>(
          path,
          queryParameters: {'since': _since},
        ),
      );
      if (_closed) return;
      final data = res.data!;
      for (final item in data['items'] as List) {
        final msg = (item as Map<String, dynamic>)['msg'];
        if (msg is! Map<String, dynamic>) continue;
        try {
          final m = SignalMessage.fromJson(msg);
          if (m != null) _out.add(m);
        } on TypeError {
          // Tolerant consumer: skip malformed messages.
        }
      }
      _since = (data['next'] as int?) ?? _since;
    } on ApiException catch (e) {
      if (_closed) return;
      if (e.code == 'LEASE_HELD' || e.code == 'NOT_FOUND') {
        _out.addError(e);
        await close();
        return;
      }
      // Transient (network, 5xx): keep polling.
    } finally {
      _polling = false;
    }
    _schedule(_idle ? slowPoll : fastPoll);
  }

  @override
  void send(SignalMessage message) {
    if (_closed) return;
    apiCall(() => _dio.post<Map<String, dynamic>>(path, data: message.toJson()))
        .then<void>(
          (_) {},
          onError: (Object e) {
            if (!_out.isClosed) _out.addError(e);
          },
        );
  }

  @override
  void setIdle(bool idle) {
    final was = _idle;
    _idle = idle;
    if (was && !idle) _schedule(Duration.zero);
  }

  @override
  Future<void> close() async {
    _closed = true;
    _timer?.cancel();
    if (!_out.isClosed) await _out.close();
  }
}

/// Shared plumbing: one WebSocket, text frames, translate in/out.
abstract class _WebSocketSignaling with _NoIdle implements SignalingClient {
  _WebSocketSignaling(this.url, {required this.connector});

  final Uri url;
  final WebSocketConnector connector;
  WebSocketChannel? _channel;
  final _out = StreamController<SignalMessage>.broadcast();

  @override
  Stream<SignalMessage> get messages => _out.stream;

  /// Frame from the server → zero or more canonical messages.
  Iterable<SignalMessage> decode(String frame);

  /// Canonical message → frame, or null if it has no wire equivalent.
  String? encode(SignalMessage message);

  @override
  Future<void> connect() async {
    final ch = connector(url);
    _channel = ch;
    await ch.ready;
    ch.stream.listen(
      (frame) {
        if (frame is! String || frame.trim().isEmpty) return;
        try {
          for (final m in decode(frame)) {
            _out.add(m);
          }
        } on FormatException {
          // Tolerant consumer: skip frames we cannot parse.
        } on TypeError {
          // Wrong field types in an otherwise valid JSON frame — skip.
        }
      },
      onError: (Object e) {
        if (!_out.isClosed) _out.addError(e);
      },
      onDone: () {
        if (!_out.isClosed) _out.close();
      },
    );
  }

  @override
  void send(SignalMessage message) {
    final frame = encode(message);
    if (frame != null) _channel?.sink.add(frame);
  }

  @override
  Future<void> close() async {
    await _channel?.sink.close();
    if (!_out.isClosed) await _out.close();
  }
}

mixin _NoIdle {
  void setIdle(bool idle) {}
}

/// Our canonical protocol: one contracts/rtc/signal.schema.json message per
/// text frame. Used by robot_sim locally, the LAN arena edge, and the cloud
/// relay after the KVS exit (design.md §3.4.2).
class WsSignalingClient extends _WebSocketSignaling {
  WsSignalingClient(super.url, {required super.connector});

  @override
  Iterable<SignalMessage> decode(String frame) {
    final json = jsonDecode(frame);
    if (json is! Map<String, dynamic>) return const [];
    final m = SignalMessage.fromJson(json);
    return m == null ? const [] : [m];
  }

  @override
  String encode(SignalMessage message) => jsonEncode(message.toJson());
}

/// Adapter for the AWS KVS WebRTC signaling channel, app = viewer
/// (interim provider, design.md §3.4.1). KVS shapes stay in this class.
///
/// Outgoing: `{"action": "SDP_OFFER" | "ICE_CANDIDATE",
///             "messagePayload": base64(JSON RTCSessionDescriptionInit /
///             RTCIceCandidateInit)}` — no recipient: a viewer always talks
///             to the channel's master.
/// Incoming: `{"messageType": "SDP_ANSWER" | "ICE_CANDIDATE" |
///             "STATUS_RESPONSE" | "GO_AWAY" | ..., "messagePayload": base64}`.
class KvsSignalingClient extends _WebSocketSignaling {
  KvsSignalingClient(super.url, {required super.connector});

  static String _b64(Map<String, dynamic> json) =>
      base64.encode(utf8.encode(jsonEncode(json)));

  static Map<String, dynamic> _unb64(Object? payload) =>
      jsonDecode(utf8.decode(base64.decode(payload as String)))
          as Map<String, dynamic>;

  @override
  Iterable<SignalMessage> decode(String frame) {
    final json = jsonDecode(frame);
    if (json is! Map<String, dynamic>) return const [];
    switch (json['messageType']) {
      case 'SDP_ANSWER':
        final p = _unb64(json['messagePayload']);
        return [SignalAnswer(p['sdp'] as String)];
      case 'SDP_OFFER':
        final p = _unb64(json['messagePayload']);
        return [SignalOffer(p['sdp'] as String)];
      case 'ICE_CANDIDATE':
        final p = _unb64(json['messagePayload']);
        return [
          SignalCandidate(
            candidate: p['candidate'] as String,
            sdpMid: p['sdpMid'] as String?,
            sdpMLineIndex: p['sdpMLineIndex'] as int?,
          ),
        ];
      case 'GO_AWAY':
        return const [SignalBye('signaling: GO_AWAY')];
      case 'STATUS_RESPONSE':
        // statusResponse is a plain object, not base64.
        final p = json['statusResponse'];
        if (p is! Map) return const [];
        final code = p['statusCode']?.toString();
        if (code != null && code != '200') {
          return [SignalBye('signaling error $code: ${p['description']}')];
        }
    }
    return const [];
  }

  @override
  String? encode(SignalMessage message) => switch (message) {
    SignalOffer(:final sdp) => jsonEncode({
      'action': 'SDP_OFFER',
      'messagePayload': _b64({'type': 'offer', 'sdp': sdp}),
    }),
    SignalAnswer(:final sdp) => jsonEncode({
      'action': 'SDP_ANSWER',
      'messagePayload': _b64({'type': 'answer', 'sdp': sdp}),
    }),
    SignalCandidate(:final candidate, :final sdpMid, :final sdpMLineIndex) =>
      jsonEncode({
        'action': 'ICE_CANDIDATE',
        'messagePayload': _b64({
          'candidate': candidate,
          'sdpMid': sdpMid,
          'sdpMLineIndex': sdpMLineIndex,
        }),
      }),
    // KVS has no bye / hello: the socket itself is the session.
    // TODO(kvs): the canonical flow has the robot (master) offer after
    // `hello`; with KVS the viewer offers — settle before KVS lands.
    SignalBye() || SignalHello() => null,
  };
}
