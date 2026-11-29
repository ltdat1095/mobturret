// Hand-written from contracts/http/openapi.yaml (RtcSession, Lease) and
// contracts/rtc/*.schema.json (signaling + data-channel messages).
// Producers are strict (we only send what the schemas allow); consumers
// are tolerant (unknown fields ignored, unknown message types skipped).

import '../dashboard/models.dart';
import '../play/room_models.dart';

const rtcSchemaV = 1;

// ---------------------------------------------------------------- REST

/// `relay` = this API relays canonical messages (POST / poll
/// `rtc-signal`); `ws` = canonical messages over a WebSocket; `kvs` = AWS
/// KVS viewer (interim, design.md §3.4.1).
enum SignalingType { relay, kvs, ws }

class IceServer {
  const IceServer({required this.urls, this.username, this.credential});

  factory IceServer.fromJson(Map<String, dynamic> json) => IceServer(
    urls: [for (final u in json['urls'] as List) u as String],
    username: json['username'] as String?,
    credential: json['credential'] as String?,
  );

  final List<String> urls;
  final String? username;
  final String? credential;

  /// RTCIceServer dictionary for `createPeerConnection`.
  Map<String, dynamic> toRtcConfig() => {
    'urls': urls,
    if (username != null) 'username': username,
    if (credential != null) 'credential': credential,
  };
}

class SignalingInfo {
  const SignalingInfo({required this.type, required this.url, this.clientId});

  factory SignalingInfo.fromJson(Map<String, dynamic> json) => SignalingInfo(
    type: SignalingType.values.firstWhere(
      (t) => t.name == json['type'],
      orElse: () =>
          throw FormatException('unknown signaling type: ${json['type']}'),
    ),
    url: Uri.parse(json['url'] as String),
    clientId: json['client_id'] as String?,
  );

  final SignalingType type;

  /// `relay`: path relative to the API base URL. `kvs` / `ws`: wss:// URL.
  final Uri url;

  /// KVS only: the viewer client id the URL was signed for.
  final String? clientId;
}

/// A controller lease as returned by the API. The JWS itself is opaque to
/// the app; it is only forwarded to the robot on the `fire` channel.
class LeaseGrant {
  const LeaseGrant({required this.lease, required this.expMs});

  factory LeaseGrant.fromJson(Map<String, dynamic> json) => LeaseGrant(
    lease: json['lease'] as String,
    expMs: json['lease_exp_ms'] as int,
  );

  final String lease;
  final int expMs;
}

/// `POST /turrets/{id}/rtc-session` response.
class RtcSession {
  const RtcSession({
    required this.robotId,
    required this.sessionId,
    required this.lease,
    required this.signaling,
    required this.iceServers,
  });

  factory RtcSession.fromJson(Map<String, dynamic> json) => RtcSession(
    robotId: json['robot_id'] as String,
    sessionId: json['session_id'] as String,
    lease: LeaseGrant.fromJson(json),
    signaling: SignalingInfo.fromJson(
      json['signaling'] as Map<String, dynamic>,
    ),
    iceServers: [
      for (final s in json['ice_servers'] as List)
        IceServer.fromJson(s as Map<String, dynamic>),
    ],
  );

  final String robotId;
  final String sessionId;
  final LeaseGrant lease;
  final SignalingInfo signaling;
  final List<IceServer> iceServers;
}

// ----------------------------------------------------------- signaling

/// Canonical signaling message (contracts/rtc/signal.schema.json).
sealed class SignalMessage {
  const SignalMessage();

  /// Returns null for messages this client does not understand.
  static SignalMessage? fromJson(Map<String, dynamic> json) {
    switch (json['type']) {
      case 'hello':
        return const SignalHello();
      case 'offer':
        return SignalOffer(json['sdp'] as String);
      case 'answer':
        return SignalAnswer(json['sdp'] as String);
      case 'candidate':
        final c = json['candidate'] as Map<String, dynamic>;
        return SignalCandidate(
          candidate: c['candidate'] as String,
          sdpMid: c['sdp_mid'] as String?,
          sdpMLineIndex: c['sdp_mline_index'] as int?,
        );
      case 'bye':
        return SignalBye(json['reason'] as String?);
    }
    return null;
  }

  Map<String, dynamic> toJson();
}

/// App → robot: start a session; the robot answers with an offer.
class SignalHello extends SignalMessage {
  const SignalHello();

  @override
  Map<String, dynamic> toJson() => {'v': rtcSchemaV, 'type': 'hello'};
}

class SignalOffer extends SignalMessage {
  const SignalOffer(this.sdp);
  final String sdp;

  @override
  Map<String, dynamic> toJson() => {
    'v': rtcSchemaV,
    'type': 'offer',
    'sdp': sdp,
  };
}

class SignalAnswer extends SignalMessage {
  const SignalAnswer(this.sdp);
  final String sdp;

  @override
  Map<String, dynamic> toJson() => {
    'v': rtcSchemaV,
    'type': 'answer',
    'sdp': sdp,
  };
}

class SignalCandidate extends SignalMessage {
  const SignalCandidate({
    required this.candidate,
    this.sdpMid,
    this.sdpMLineIndex,
  });

  /// Empty = end of candidates.
  final String candidate;
  final String? sdpMid;
  final int? sdpMLineIndex;

  @override
  Map<String, dynamic> toJson() => {
    'v': rtcSchemaV,
    'type': 'candidate',
    'candidate': {
      'candidate': candidate,
      'sdp_mid': sdpMid,
      'sdp_mline_index': sdpMLineIndex,
    },
  };
}

class SignalBye extends SignalMessage {
  const SignalBye([this.reason]);
  final String? reason;

  @override
  Map<String, dynamic> toJson() => {
    'v': rtcSchemaV,
    'type': 'bye',
    if (reason != null) 'reason': reason,
  };
}

// -------------------------------------------------------- data channels

/// The two data channels of design.md §3.4.
enum RtcChannel {
  /// Unordered, maxRetransmits 0: `aim` up, `status` down.
  control,

  /// Ordered, reliable: `lease` / `fire` up, `lease_ack` / `fire_result` down.
  fire,
}

/// Turret rates (yaw / pitch) and track drive (throttle / turn), all
/// normalised to -1..1. Drive is always sent (0 when idle), so the robot
/// stops the tracks on the same dead-man stream as the turret.
Map<String, dynamic> aimMessage({
  required int seq,
  required int tsMs,
  required double yaw,
  required double pitch,
  double throttle = 0,
  double turn = 0,
}) => {
  'v': rtcSchemaV,
  'type': 'aim',
  'seq': seq,
  'ts_ms': tsMs,
  'yaw': yaw.clamp(-1.0, 1.0),
  'pitch': pitch.clamp(-1.0, 1.0),
  'throttle': throttle.clamp(-1.0, 1.0),
  'turn': turn.clamp(-1.0, 1.0),
};

Map<String, dynamic> leaseMessage(String lease) => {
  'v': rtcSchemaV,
  'type': 'lease',
  'lease': lease,
};

Map<String, dynamic> fireMessage({required int seq, required int tsMs}) => {
  'v': rtcSchemaV,
  'type': 'fire',
  'seq': seq,
  'ts_ms': tsMs,
};

/// A message from the robot on either data channel.
sealed class RobotMessage {
  const RobotMessage();

  /// Returns null for unknown message types (tolerant consumer).
  static RobotMessage? fromJson(Map<String, dynamic> json) {
    switch (json['type']) {
      case 'status':
        return RobotStatus.fromJson(json);
      case 'lease_ack':
        return LeaseAck(
          ok: json['ok'] as bool,
          expMs: json['lease_exp_ms'] as int,
          reason: json['reason'] as String?,
        );
      case 'fire_result':
        return FireResult(
          seq: json['seq'] as int,
          fired: json['result'] == 'FIRED',
          refuseReason: json['refuse_reason'] as String?,
          ammoLeft: json['ammo_left'] as int?,
        );
    }
    return null;
  }
}

/// `status` on the `control` channel, ~10 Hz.
class RobotStatus extends RobotMessage {
  const RobotStatus({
    required this.tsMs,
    required this.mode,
    required this.armed,
    required this.controller,
    required this.leaseExpMs,
    required this.yawCdeg,
    required this.pitchCdeg,
    this.ammoLeft,
    this.cooldownRemainingMs,
    this.pose,
    this.hp,
    this.matchPhase,
  });

  factory RobotStatus.fromJson(Map<String, dynamic> json) => RobotStatus(
    tsMs: json['ts_ms'] as int,
    mode: Mode.fromWire(json['mode']),
    armed: json['armed'] as bool,
    controller: json['controller'] as String,
    leaseExpMs: json['lease_exp_ms'] as int,
    yawCdeg: json['yaw_cdeg'] as int,
    pitchCdeg: json['pitch_cdeg'] as int,
    ammoLeft: json['ammo_left'] as int?,
    cooldownRemainingMs: json['cooldown_remaining_ms'] as int?,
    pose: json['pose'] is Map
        ? Pose.fromJson(Map<String, dynamic>.from(json['pose'] as Map))
        : null,
    hp: (json['hp'] as num?)?.toInt(),
    matchPhase: MatchPhase.tryParse(json['match_phase']),
  );

  final int tsMs;
  final Mode mode;
  final bool armed;
  final String controller;

  /// 0 = the robot holds no lease from this peer (aim is ignored).
  final int leaseExpMs;
  final int yawCdeg;
  final int pitchCdeg;

  /// null = unlimited.
  final int? ammoLeft;
  final int? cooldownRemainingMs;

  /// Hull pose in the arena frame, when the robot knows it.
  final Pose? pose;

  /// Match hp the robot enforces; null outside a match.
  final int? hp;

  /// Match phase the robot enforces; null outside a match (or unknown).
  final MatchPhase? matchPhase;
}

/// contracts/arena/common.schema.json `pose`: x = east, z = north (metres,
/// origin = arena centre); heading 0 = north, + = clockwise.
class Pose {
  const Pose({required this.xM, required this.zM, required this.headingCdeg});

  factory Pose.fromJson(Map<String, dynamic> json) => Pose(
    xM: (json['x_m'] as num).toDouble(),
    zM: (json['z_m'] as num).toDouble(),
    headingCdeg: (json['heading_cdeg'] as num).toInt(),
  );

  final double xM;
  final double zM;
  final int headingCdeg;
}

class LeaseAck extends RobotMessage {
  const LeaseAck({required this.ok, required this.expMs, this.reason});
  final bool ok;
  final int expMs;
  final String? reason;
}

class FireResult extends RobotMessage {
  const FireResult({
    required this.seq,
    required this.fired,
    this.refuseReason,
    this.ammoLeft,
  });
  final int seq;
  final bool fired;
  final String? refuseReason;
  final int? ammoLeft;
}

/// User-facing text for an `evt/fire` / `fire_result` refuse reason.
String refuseReasonText(String? reason) => switch (reason) {
  'NOT_ARMED' => 'not armed',
  'MODE' => 'robot is not in MANUAL',
  'COOLDOWN' => 'cooling down',
  'NO_AMMO' => 'out of ammo',
  'NO_LEASE' => 'no control lease',
  'ESTOP' => 'emergency stop',
  'MATCH_PHASE' => 'not allowed in this match phase',
  _ => reason ?? 'refused',
};
