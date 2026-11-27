// Hand-written from contracts/http/openapi.yaml (TurretSummary, Turret) and
// the MQTT schemas it $refs (state-desired, state-reported, telemetry).
// Consumers are tolerant (contracts/README.md): unknown fields are ignored.
// Fields the app does not display yet (lease, rules) are not modelled.

enum Mode {
  manual('MANUAL'),
  auto('AUTO'),
  safe('SAFE');

  const Mode(this.wire);
  final String wire;

  static Mode fromWire(Object? value) => Mode.values.firstWhere(
    (m) => m.wire == value,
    orElse: () => throw FormatException('unknown mode: $value'),
  );
}

bool _isOnline(Object? status) => status == 'ONLINE';

class TurretSummary {
  const TurretSummary({
    required this.robotId,
    required this.online,
    this.lastSeenMs,
    this.mode,
    this.battMv,
  });

  factory TurretSummary.fromJson(Map<String, dynamic> json) => TurretSummary(
    robotId: json['robot_id'] as String,
    online: _isOnline(json['status']),
    lastSeenMs: json['last_seen_ms'] as int?,
    mode: json['mode'] == null ? null : Mode.fromWire(json['mode']),
    battMv: json['batt_mv'] as int?,
  );

  final String robotId;
  final bool online;
  final int? lastSeenMs;

  /// `reported.mode`, if the robot has reported at least once.
  final Mode? mode;
  final int? battMv;
}

class Turret {
  const Turret({
    required this.robotId,
    required this.online,
    required this.desired,
    this.lastSeenMs,
    this.firmwareVersion,
    this.reported,
    this.lastTelemetry,
  });

  factory Turret.fromJson(Map<String, dynamic> json) => Turret(
    robotId: json['robot_id'] as String,
    online: _isOnline(json['status']),
    lastSeenMs: json['last_seen_ms'] as int?,
    firmwareVersion: json['firmware_version'] as String?,
    desired: DesiredState.fromJson(json['desired'] as Map<String, dynamic>),
    reported: json['reported'] == null
        ? null
        : ReportedState.fromJson(json['reported'] as Map<String, dynamic>),
    lastTelemetry: json['last_telemetry'] == null
        ? null
        : Telemetry.fromJson(json['last_telemetry'] as Map<String, dynamic>),
  );

  final String robotId;
  final bool online;
  final int? lastSeenMs;
  final String? firmwareVersion;
  final DesiredState desired;

  /// Absent until the robot has reported once.
  final ReportedState? reported;
  final Telemetry? lastTelemetry;
}

/// `state-desired.schema.json`.
class DesiredState {
  const DesiredState({
    required this.version,
    required this.issuedAtMs,
    required this.mode,
    required this.armed,
  });

  factory DesiredState.fromJson(Map<String, dynamic> json) => DesiredState(
    version: json['version'] as int,
    issuedAtMs: json['issued_at_ms'] as int,
    mode: Mode.fromWire(json['mode']),
    armed: json['armed'] as bool,
  );

  final int version;
  final int issuedAtMs;
  final Mode mode;
  final bool armed;
}

/// `state-reported.schema.json`.
class ReportedState {
  const ReportedState({
    required this.tsMs,
    required this.versionApplied,
    required this.mode,
    required this.armed,
    required this.controller,
    required this.errors,
    required this.firmwareVersion,
    this.ammoLeft,
    this.cooldownRemainingMs,
  });

  factory ReportedState.fromJson(Map<String, dynamic> json) => ReportedState(
    tsMs: json['ts_ms'] as int,
    versionApplied: json['version_applied'] as int,
    mode: Mode.fromWire(json['mode']),
    armed: json['armed'] as bool,
    controller: json['controller'] as String,
    ammoLeft: json['ammo_left'] as int?,
    cooldownRemainingMs: json['cooldown_remaining_ms'] as int?,
    errors: [
      for (final e in json['errors'] as List)
        RobotError.fromJson(e as Map<String, dynamic>),
    ],
    firmwareVersion: json['firmware_version'] as String,
  );

  final int tsMs;
  final int versionApplied;
  final Mode mode;
  final bool armed;
  final String controller;

  /// null = unlimited.
  final int? ammoLeft;
  final int? cooldownRemainingMs;
  final List<RobotError> errors;
  final String firmwareVersion;
}

class RobotError {
  const RobotError({required this.code, this.detail, this.version});

  factory RobotError.fromJson(Map<String, dynamic> json) => RobotError(
    code: json['code'] as String,
    detail: json['detail'] as String?,
    version: json['version'] as int?,
  );

  /// `common.schema.json#/$defs/error_code`; kept as a string so a newer
  /// code still shows up instead of failing the whole response.
  final String code;
  final String? detail;

  /// `DESIRED_REJECTED` only: the desired version the robot rejected.
  final int? version;
}

/// `telemetry.schema.json`.
class Telemetry {
  const Telemetry({
    required this.tsMs,
    required this.yawCdeg,
    required this.pitchCdeg,
    required this.battMv,
    required this.tempC,
    required this.faultFlags,
    required this.servos,
  });

  factory Telemetry.fromJson(Map<String, dynamic> json) => Telemetry(
    tsMs: json['ts_ms'] as int,
    yawCdeg: json['yaw_cdeg'] as int,
    pitchCdeg: json['pitch_cdeg'] as int,
    battMv: json['batt_mv'] as int,
    tempC: json['temp_c'] as int,
    faultFlags: json['fault_flags'] as int,
    servos: [
      for (final s in (json['servos'] as List?) ?? const [])
        ServoReading.fromJson(s as Map<String, dynamic>),
    ],
  );

  final int tsMs;
  final int yawCdeg;
  final int pitchCdeg;
  final int battMv;
  final int tempC;
  final int faultFlags;
  final List<ServoReading> servos;
}

class ServoReading {
  const ServoReading({
    required this.id,
    required this.pos,
    this.load,
    this.tempC,
  });

  factory ServoReading.fromJson(Map<String, dynamic> json) => ServoReading(
    id: json['id'] as int,
    pos: json['pos'] as int,
    load: json['load'] as int?,
    tempC: json['temp_c'] as int?,
  );

  final int id;

  /// Raw SCSCL position units (0–4095).
  final int pos;
  final int? load;
  final int? tempC;
}
