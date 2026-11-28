import 'dart:async';

import 'package:clock/clock.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

import '../../core/api_error.dart';
import '../dashboard/models.dart';
import 'robot_link.dart';
import 'rtc_api.dart';
import 'rtc_models.dart';

/// Timing of the real-time session (contracts/rtc/README.md).
class ControlTiming {
  const ControlTiming({
    this.aimPeriod = const Duration(milliseconds: 50),
    this.leaseRenewPeriod = const Duration(seconds: 2),
    this.fireTimeout = const Duration(seconds: 2),
  });

  /// `aim` rate (20 Hz). Sent even when idle: it is the dead-man heartbeat.
  final Duration aimPeriod;

  /// Lease TTL is ≈5 s; renewing every 2 s survives one lost renewal.
  final Duration leaseRenewPeriod;

  /// Give up waiting for a `fire_result`.
  final Duration fireTimeout;
}

final controlTimingProvider = Provider<ControlTiming>(
  (ref) => const ControlTiming(),
);

enum ControlPhase {
  /// Asking the API for a session / lease.
  starting,

  /// Signaling + ICE in progress.
  connecting,

  /// Peer connection up.
  live,

  /// Over; [ControlState.endReason] says why.
  ended,
}

class ControlState {
  const ControlState({
    this.phase = ControlPhase.starting,
    this.linkState,
    this.endReason,
    this.leaseExpMs,
    this.leaseAccepted,
    this.leaseProblem,
    this.status,
    this.pendingFireSeq,
    this.lastFire,
    this.fireTimedOut = false,
    this.openChannels = const {},
    this.statusAtMs,
  });

  final ControlPhase phase;
  final LinkState? linkState;
  final String? endReason;

  /// Expiry of the newest lease the authority gave us.
  final int? leaseExpMs;

  /// Robot's answer to the last `lease` message; null = not answered yet.
  final bool? leaseAccepted;

  /// Lease rejected by the robot or a renewal failing; shown as a warning.
  final String? leaseProblem;

  /// Latest `status` from the robot.
  final RobotStatus? status;
  final int? pendingFireSeq;
  final FireResult? lastFire;
  final bool fireTimedOut;

  /// Data channels the robot has opened (diagnostics).
  final Set<RtcChannel> openChannels;

  /// Local time the last `status` arrived (diagnostics).
  final int? statusAtMs;

  /// The robot accepts aim / fire only in MANUAL and fire only when armed.
  bool get controlsUnlocked => hasControl && status?.mode == Mode.manual;

  bool get isLive => phase == ControlPhase.live;

  /// True when the robot currently accepts our input.
  bool get hasControl =>
      isLive &&
      leaseAccepted == true &&
      (status == null || status!.leaseExpMs > 0);

  ControlState copyWith({
    ControlPhase? phase,
    LinkState? linkState,
    String? endReason,
    int? leaseExpMs,
    bool? leaseAccepted,
    String? Function()? leaseProblem,
    RobotStatus? status,
    int? Function()? pendingFireSeq,
    FireResult? lastFire,
    bool? fireTimedOut,
    Set<RtcChannel>? openChannels,
    int? statusAtMs,
  }) => ControlState(
    phase: phase ?? this.phase,
    linkState: linkState ?? this.linkState,
    endReason: endReason ?? this.endReason,
    leaseExpMs: leaseExpMs ?? this.leaseExpMs,
    leaseAccepted: leaseAccepted ?? this.leaseAccepted,
    leaseProblem: leaseProblem != null ? leaseProblem() : this.leaseProblem,
    status: status ?? this.status,
    pendingFireSeq: pendingFireSeq != null
        ? pendingFireSeq()
        : this.pendingFireSeq,
    lastFire: lastFire ?? this.lastFire,
    fireTimedOut: fireTimedOut ?? this.fireTimedOut,
    openChannels: openChannels ?? this.openChannels,
    statusAtMs: statusAtMs ?? this.statusAtMs,
  );
}

/// Per-build session resources. Riverpod re-runs `build` on the same
/// notifier after `invalidate` (Reconnect), so everything that belongs to
/// one attempt lives here and callbacks check they still own [_run].
class _Run {
  _Run(this.api);

  final RtcApi api;
  RtcSession? session;
  RobotLink? link;
  StreamSubscription<LinkEvent>? linkSub;
  Timer? aimTimer;
  Timer? renewTimer;
  Timer? fireTimer;
  bool dead = false;
  bool renewing = false;
  int aimSeq = 0;
  int fireSeq = 0;
  double yaw = 0;
  double pitch = 0;
  double throttle = 0;
  double turn = 0;
}

/// One real-time session with one robot: takes the lease, opens the
/// [RobotLink], streams `aim` (turret + drive), renews the lease, sends `fire`. Disposed
/// (and the lease released) when the control screen goes away.
class ControlController
    extends AutoDisposeFamilyNotifier<ControlState, String> {
  late String _robotId;
  _Run? _run;

  /// The open link (for the video view); null before / after the session.
  RobotLink? get link => _run?.link;

  ControlTiming get _timing => ref.read(controlTimingProvider);

  bool _owns(_Run r) => identical(r, _run) && !r.dead;

  @override
  ControlState build(String robotId) {
    _robotId = robotId;
    // The API is captured: the lease release runs from dispose.
    final r = _run = _Run(ref.read(rtcApiProvider));
    ref.onDispose(() {
      r.dead = true;
      _shutdown(r);
    });
    scheduleMicrotask(() => _start(r));
    return const ControlState();
  }

  /// Joystick position, normalised to -1..1 (+yaw right, +pitch up).
  void setAim(double yaw, double pitch) {
    final r = _run;
    if (r == null) return;
    r.yaw = yaw.clamp(-1.0, 1.0);
    r.pitch = pitch.clamp(-1.0, 1.0);
  }

  /// Drive stick, normalised to -1..1 (+throttle forward, +turn right).
  void setDrive(double throttle, double turn) {
    final r = _run;
    if (r == null) return;
    r.throttle = throttle.clamp(-1.0, 1.0);
    r.turn = turn.clamp(-1.0, 1.0);
  }

  /// Sends one `fire` request; ignored while one is still unanswered.
  void fire() {
    final r = _run;
    if (r == null || !_owns(r)) return;
    if (!state.isLive || state.pendingFireSeq != null) return;
    final seq = ++r.fireSeq;
    r.link?.send(
      RtcChannel.fire,
      fireMessage(seq: seq, tsMs: clock.now().millisecondsSinceEpoch),
    );
    state = state.copyWith(pendingFireSeq: () => seq, fireTimedOut: false);
    r.fireTimer?.cancel();
    r.fireTimer = Timer(_timing.fireTimeout, () {
      if (!_owns(r) || state.pendingFireSeq != seq) return;
      state = state.copyWith(pendingFireSeq: () => null, fireTimedOut: true);
    });
  }

  /// Ends the session (user pressed stop).
  Future<void> stop() async {
    final r = _run;
    if (r != null) await _end(r, 'Session ended.');
  }

  Future<void> _start(_Run r) async {
    if (!_owns(r)) return;
    final RtcSession session;
    try {
      session = await r.api.startSession(_robotId);
    } catch (e) {
      if (_owns(r)) {
        state = state.copyWith(
          phase: ControlPhase.ended,
          endReason: errorMessage(e),
        );
      }
      return;
    }
    r.session = session;
    if (!_owns(r)) {
      _release(r);
      return;
    }
    state = state.copyWith(
      phase: ControlPhase.connecting,
      leaseExpMs: session.lease.expMs,
    );
    final link = ref.read(robotLinkFactoryProvider)(session);
    r.link = link;
    r.linkSub = link.events.listen((e) => _onEvent(r, e));
    r.renewTimer = Timer.periodic(_timing.leaseRenewPeriod, (_) => _renew(r));
    await link.open();
  }

  void _onEvent(_Run r, LinkEvent e) {
    if (!_owns(r) || state.phase == ControlPhase.ended) return;
    if (e is ChannelOpened) {
      state = state.copyWith(openChannels: {...state.openChannels, e.channel});
    }
    switch (e) {
      case LinkStateChanged(state: LinkState.connected):
        state = state.copyWith(
          phase: ControlPhase.live,
          linkState: LinkState.connected,
        );
      case LinkStateChanged(
        state: LinkState.failed || LinkState.closed,
        :final reason,
      ):
        _end(
          r,
          reason == null ? 'Connection lost.' : 'Connection lost: $reason',
        );
      case LinkStateChanged(state: final s):
        state = state.copyWith(linkState: s);
      case ChannelOpened(channel: RtcChannel.fire):
        // First message of every session: present the lease (§3.4).
        r.link?.send(RtcChannel.fire, leaseMessage(r.session!.lease.lease));
      case ChannelOpened(channel: RtcChannel.control):
        r.aimTimer?.cancel();
        r.aimTimer = Timer.periodic(_timing.aimPeriod, (_) => _sendAim(r));
      case ChannelMessage(message: final RobotStatus s):
        state = state.copyWith(
          status: s,
          statusAtMs: clock.now().millisecondsSinceEpoch,
        );
      case ChannelMessage(message: final LeaseAck a):
        state = state.copyWith(
          leaseAccepted: a.ok,
          leaseProblem: () =>
              a.ok ? null : 'Robot rejected the lease (${a.reason}).',
        );
      case ChannelMessage(message: final FireResult res):
        final answered = res.seq == state.pendingFireSeq;
        if (answered) r.fireTimer?.cancel();
        state = state.copyWith(
          lastFire: res,
          pendingFireSeq: answered ? () => null : null,
          fireTimedOut: false,
        );
    }
  }

  void _sendAim(_Run r, {bool neutral = false}) {
    r.link?.send(
      RtcChannel.control,
      aimMessage(
        seq: ++r.aimSeq,
        tsMs: clock.now().millisecondsSinceEpoch,
        yaw: neutral ? 0 : r.yaw,
        pitch: neutral ? 0 : r.pitch,
        throttle: neutral ? 0 : r.throttle,
        turn: neutral ? 0 : r.turn,
      ),
    );
  }

  Future<void> _renew(_Run r) async {
    final session = r.session;
    if (session == null || r.renewing || !_owns(r)) return;
    if (state.phase == ControlPhase.ended) return;
    r.renewing = true;
    try {
      final grant = await r.api.renewLease(_robotId, session.sessionId);
      if (!_owns(r) || state.phase == ControlPhase.ended) return;
      r.session = RtcSession(
        robotId: session.robotId,
        sessionId: session.sessionId,
        lease: grant,
        signaling: session.signaling,
        iceServers: session.iceServers,
      );
      r.link?.send(RtcChannel.fire, leaseMessage(grant.lease));
      state = state.copyWith(
        leaseExpMs: grant.expMs,
        // A renewal failure warning clears; a robot rejection stays until
        // the robot acks a lease.
        leaseProblem: state.leaseAccepted == false ? null : () => null,
      );
    } on ApiException catch (e) {
      if (!_owns(r)) return;
      if (e.code == 'LEASE_HELD' || e.code == 'NOT_FOUND') {
        await _end(
          r,
          e.code == 'LEASE_HELD'
              ? 'Control was taken over or revoked.'
              : e.userMessage,
        );
      } else {
        // Transient: keep the session; the robot drops to SAFE by itself
        // if the lease really runs out.
        state = state.copyWith(
          leaseProblem: () => 'Lease renewal failing: ${e.userMessage}',
        );
      }
    } finally {
      r.renewing = false;
    }
  }

  Future<void> _end(_Run r, String reason) async {
    if (!_owns(r) || state.phase == ControlPhase.ended) return;
    state = state.copyWith(
      phase: ControlPhase.ended,
      endReason: reason,
      pendingFireSeq: () => null,
    );
    await _shutdown(r);
  }

  /// Stops everything. Nothing here waits before the neutral aim, the
  /// lease release and the link close, so it also completes from dispose.
  Future<void> _shutdown(_Run r) async {
    r.aimTimer?.cancel();
    r.renewTimer?.cancel();
    r.fireTimer?.cancel();
    final sub = r.linkSub;
    r.linkSub = null;
    final link = r.link;
    if (link != null) {
      // One last neutral aim so the turret stops even before the robot's
      // dead-man timeout notices.
      _sendAim(r, neutral: true);
    }
    _release(r);
    unawaited(sub?.cancel());
    await link?.close();
  }

  void _release(_Run r) {
    final s = r.session;
    if (s == null) return;
    r.session = null;
    // Best effort; the lease expires on its own anyway.
    r.api.releaseLease(_robotId, s.sessionId).catchError((_) {});
  }
}

final controlProvider = NotifierProvider.autoDispose
    .family<ControlController, ControlState, String>(ControlController.new);
