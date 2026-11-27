import 'models.dart';

/// A mode change the app sent: `PATCH` returned [version].
class PendingModeChange {
  const PendingModeChange(this.mode, this.version);

  final Mode mode;
  final int version;
}

/// What the mode control shows.
class ModeStatus {
  const ModeStatus({this.reported, this.pendingMode, this.pendingVersion});

  /// `reported.mode`; null until the robot has reported.
  final Mode? reported;

  /// Mode the robot has not applied yet; null when in sync.
  final Mode? pendingMode;
  final int? pendingVersion;

  bool get isPending => pendingVersion != null;
}

/// Pending until `reported.version_applied >= version` (design.md §3.2.1),
/// or until the robot reports that it rejected that version (or a newer one).
///
/// [local] covers the gap between the PATCH response and the next GET; the
/// turret's own `desired.version` covers changes made before this screen
/// opened (or from another device).
ModeStatus modeStatus(Turret turret, PendingModeChange? local) {
  final reported = turret.reported?.mode;
  var applied = turret.reported?.versionApplied ?? 0;
  for (final e in turret.reported?.errors ?? const <RobotError>[]) {
    final v = e.version;
    if (e.code == 'DESIRED_REJECTED' && v != null && v > applied) applied = v;
  }
  if (local != null && applied < local.version) {
    return ModeStatus(
      reported: reported,
      pendingMode: local.mode,
      pendingVersion: local.version,
    );
  }
  if (applied < turret.desired.version) {
    return ModeStatus(
      reported: reported,
      pendingMode: turret.desired.mode,
      pendingVersion: turret.desired.version,
    );
  }
  return ModeStatus(reported: reported);
}
