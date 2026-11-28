import 'dart:async';
import 'dart:math' as math;

import 'package:clock/clock.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:material_ui/material_ui.dart';

import '../../core/api_error.dart';
import '../../core/config.dart';
import '../../shared/widgets.dart';
import '../dashboard/models.dart';
import '../dashboard/turrets_api.dart';
import '../play/room_models.dart';
import '../play/rooms_api.dart';
import '../play/rooms_screen.dart';
import 'control_controller.dart';
import 'joystick.dart';
import 'match_hud.dart';
import 'robot_link.dart';
import 'rtc_models.dart';

/// Control Center, manual mode (design.md §6.2): live video, dual
/// joystick (left = drive the tracks, right = aim the turret), fire button
/// by the right thumb, lease / armed / ammo HUD and — in a match — hp,
/// phase, clock, countdown and OUT overlays. Leaving the screen ends the
/// session and releases the lease.
class ControlScreen extends ConsumerStatefulWidget {
  const ControlScreen({super.key, required this.robotId, this.roomId});

  final String robotId;

  /// Opened from an arena room: also polls the room for timing / hp.
  final String? roomId;

  @override
  ConsumerState<ControlScreen> createState() => _ControlScreenState();
}

class _ControlScreenState extends ConsumerState<ControlScreen> {
  bool _patching = false;

  /// Phones / tablets: two thumbs on two sticks wants landscape. Restored
  /// on exit; nothing to do on web / desktop.
  static bool get _forceLandscape =>
      !kIsWeb &&
      (defaultTargetPlatform == TargetPlatform.android ||
          defaultTargetPlatform == TargetPlatform.iOS);

  @override
  void initState() {
    super.initState();
    if (_forceLandscape) {
      _orient(const [
        DeviceOrientation.landscapeLeft,
        DeviceOrientation.landscapeRight,
      ]);
    }
  }

  @override
  void dispose() {
    if (_forceLandscape) _orient(const []); // [] = app default (all)
    super.dispose();
  }

  static void _orient(List<DeviceOrientation> o) => unawaited(
    SystemChrome.setPreferredOrientations(o).catchError((Object _) {}),
  );

  ControlController get _ctl =>
      ref.read(controlProvider(widget.robotId).notifier);

  Future<void> _patch(Future<int> Function(TurretsApi api) call) async {
    setState(() => _patching = true);
    try {
      await call(ref.read(turretsApiProvider));
    } catch (e) {
      if (!mounted) return;
      ScaffoldMessenger.of(context)
          .showSnackBar(SnackBar(content: Text('Failed: ${errorMessage(e)}')));
    } finally {
      if (mounted) setState(() => _patching = false);
    }
  }

  @override
  Widget build(BuildContext context) {
    final s = ref.watch(controlProvider(widget.robotId));
    ref.listen(controlProvider(widget.robotId).select((s) => s.lastFire), (
      prev,
      next,
    ) {
      if (next == null || identical(prev, next) || next.fired) return;
      ScaffoldMessenger.of(context)
        ..hideCurrentSnackBar()
        ..showSnackBar(
          SnackBar(
            content: Text(
              'Shot refused: ${refuseReasonText(next.refuseReason)}',
            ),
            duration: const Duration(seconds: 2),
          ),
        );
    });

    // The match this robot plays in: the room we were opened from, else
    // found in the room list (opened from the robot screen).
    final roomId = widget.roomId;
    final Room? room = roomId != null
        ? ref.watch(roomProvider(roomId)).valueOrNull
        : _roomOf(ref.watch(roomListProvider).valueOrNull);
    ref.listen(
      roomId != null ? roomProvider(roomId) : roomListProvider,
      (prev, next) =>
          _announce(_asRoom(prev?.valueOrNull), _asRoom(next.valueOrNull)),
    );
    final scaffold = Scaffold(
      backgroundColor: Colors.black,
      appBar: AppBar(
        title: const Text('Control'),
        actions: [
          if (s.phase != ControlPhase.ended)
            IconButton(
              key: const Key('control-stop'),
              tooltip: 'End session',
              icon: const Icon(Icons.stop_circle_outlined),
              onPressed: () => _ctl.stop(),
            ),
        ],
      ),
      body: switch (s.phase) {
        ControlPhase.ended => ColoredBox(
          color: Theme.of(context).colorScheme.surface,
          child: MessageView(
            key: const Key('control-ended'),
            icon: Icons.link_off,
            message: s.endReason ?? 'Session ended.',
            actionLabel: 'Reconnect',
            onAction: () => ref.invalidate(controlProvider(widget.robotId)),
          ),
        ),
        _ => _live(
          context,
          s,
          MatchInfo.from(s.status, room, widget.robotId),
          room,
        ),
      },
    );
    return PeriodicRefresh(
      interval: ref.watch(pollIntervalProvider),
      onTick: () {
        if (roomId != null) {
          if (!ref.read(roomProvider(roomId)).isLoading) {
            ref.invalidate(roomProvider(roomId));
          }
        } else if (!ref.read(roomListProvider).isLoading) {
          ref.invalidate(roomListProvider);
        }
      },
      child: scaffold,
    );
  }

  /// The active room containing this robot (else the latest ended one).
  Room? _roomOf(List<Room>? rooms) {
    if (rooms == null) return null;
    Room? ended;
    for (final r in rooms) {
      if (r.playerWithRobot(widget.robotId) == null) continue;
      if (r.phase != MatchPhase.ended) return r;
      ended ??= r;
    }
    return ended;
  }

  Room? _asRoom(Object? v) => switch (v) {
    final Room r => r,
    final List<Room> l => _roomOf(l),
    _ => null,
  };

  /// "Hit!" / "You were hit" feedback from score / hp changes.
  void _announce(Room? prev, Room? next) {
    final a = prev?.playerWithRobot(widget.robotId);
    final b = next?.playerWithRobot(widget.robotId);
    if (a == null || b == null || prev!.roomId != next!.roomId) return;
    String? msg;
    if (b.score > a.score) {
      msg = 'Hit! +${b.score - a.score}  (score ${b.score})';
    } else if (b.hp < a.hp) {
      msg = b.hp == 0 ? 'You are out!' : 'You were hit! HP ${b.hp}';
    } else if (prev.phase != next.phase && next.phase == MatchPhase.ended) {
      msg = next.winnerUserId == b.userId ? 'You win!' : 'Match over';
    }
    if (msg == null || !mounted) return;
    ScaffoldMessenger.of(context)
      ..hideCurrentSnackBar()
      ..showSnackBar(
        SnackBar(content: Text(msg), duration: const Duration(seconds: 2)),
      );
  }

  Widget _live(
    BuildContext context,
    ControlState s,
    MatchInfo match,
    Room? room,
  ) {
    final link = ref.read(controlProvider(widget.robotId).notifier).link;
    return LayoutBuilder(
      builder: (context, c) {
        final landscape = c.maxWidth > c.maxHeight;
        final stick = (math.min(c.maxWidth, c.maxHeight) * 0.4)
            .clamp(110.0, 180.0)
            .toDouble();
        final fireSize = landscape ? 88.0 : 76.0;
        final aimStick = Joystick(
          key: const Key('aim-joystick'),
          size: stick,
          caption: 'AIM',
          semanticLabel: 'Aim joystick',
          enabled: s.controlsUnlocked,
          onChanged: (x, y) => _ctl.setAim(aimCurve(x), aimCurve(y)),
        );
        final fire = _fireButton(s, fireSize);
        final pose = match.pose;
        return Stack(
          fit: StackFit.expand,
          children: [
            if (link != null) link.buildVideo(context),
            if (!s.isLive)
              Center(
                key: const Key('control-connecting'),
                child: Column(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    const CircularProgressIndicator(),
                    const SizedBox(height: 12),
                    Text(
                      s.phase == ControlPhase.starting
                          ? 'Requesting control…'
                          : 'Connecting to the robot…',
                      style: const TextStyle(color: Colors.white),
                    ),
                  ],
                ),
              ),
            if (s.isLive && match.isOut)
              const OutOverlay(key: Key('out-overlay'))
            else if (s.isLive && match.phase == MatchPhase.countdown)
              CountdownOverlay(
                key: const Key('countdown-overlay'),
                startsAtMs: match.startsAtMs,
              ),
            Positioned(
              top: 8,
              left: 8,
              right: 8,
              child: _hud(context, s, match),
            ),
            if (s.isLive)
              Align(
                alignment: Alignment(0, landscape ? 0.05 : 0.1),
                child: ConstrainedBox(
                  constraints: const BoxConstraints(maxWidth: 440),
                  child: _lockBanner(s),
                ),
              ),
            if (s.isLive && room != null && room.phase != MatchPhase.lobby)
              Positioned(
                top: 92,
                right: 8,
                child: MatchScoreboard(room: room, myRobotId: widget.robotId),
              )
            else if (s.isLive && !match.inMatch)
              Positioned(
                top: 92,
                right: 8,
                child: FilledButton.tonalIcon(
                  key: const Key('not-in-match'),
                  icon: const Icon(Icons.sports_esports),
                  label: const Text('Free drive · join a match'),
                  onPressed: () => Navigator.of(context).push(
                    MaterialPageRoute<void>(
                      builder: (_) => const RoomsScreen(),
                    ),
                  ),
                ),
              ),
            if (pose != null)
              Positioned(
                key: const Key('minimap'),
                left: landscape ? (c.maxWidth - 88) / 2 : 24,
                bottom: landscape ? 24 : 24 + stick + 16,
                child: Minimap(pose: pose),
              ),
            // Left thumb: drive. Stick up = forward, sideways = turn.
            Positioned(
              left: 24,
              bottom: 24,
              child: Joystick(
                key: const Key('drive-joystick'),
                size: stick,
                caption: 'DRIVE',
                semanticLabel: 'Drive joystick',
                color: Colors.teal,
                enabled: s.controlsUnlocked,
                onChanged: (x, y) => _ctl.setDrive(aimCurve(y), aimCurve(x)),
              ),
            ),
            // Right thumb: aim, with FIRE just inside / above the stick.
            Positioned(
              right: 24,
              bottom: 24,
              child: landscape
                  ? Row(
                      crossAxisAlignment: CrossAxisAlignment.start,
                      children: [fire, const SizedBox(width: 8), aimStick],
                    )
                  : Column(
                      crossAxisAlignment: CrossAxisAlignment.end,
                      children: [fire, const SizedBox(height: 8), aimStick],
                    ),
            ),
          ],
        );
      },
    );
  }

  Widget _fireButton(ControlState s, double size) {
    final st = s.status;
    final blocked = switch (st) {
      _ when !s.hasControl => 'no control',
      null => 'waiting for robot',
      RobotStatus(mode: final m) when m != Mode.manual => 'not MANUAL',
      RobotStatus(armed: false) => 'not armed',
      RobotStatus(ammoLeft: 0) => 'no ammo',
      _ => null,
    };
    final cooling = (st?.cooldownRemainingMs ?? 0) > 0;
    final pending = s.pendingFireSeq != null;
    return Column(
      mainAxisSize: MainAxisSize.min,
      children: [
        SizedBox.square(
          dimension: size,
          child: FilledButton(
            key: const Key('fire-button'),
            style: FilledButton.styleFrom(
              shape: const CircleBorder(),
              backgroundColor: Colors.red.shade700,
              disabledBackgroundColor: Colors.grey.shade800,
            ),
            onPressed: blocked == null && !pending && !cooling
                ? _ctl.fire
                : null,
            child: pending
                ? const SizedBox.square(
                    dimension: 24,
                    child: CircularProgressIndicator(
                      strokeWidth: 2,
                      color: Colors.white,
                    ),
                  )
                : const Text('FIRE', style: TextStyle(fontSize: 18)),
          ),
        ),
        const SizedBox(height: 4),
        SizedBox(
          width: size + 32,
          child: Text(
            blocked ??
                (cooling ? 'cooldown' : (s.fireTimedOut ? 'no answer' : '')),
            key: const Key('fire-blocked'),
            textAlign: TextAlign.center,
            maxLines: 2,
            style: const TextStyle(color: Colors.white70, fontSize: 12),
          ),
        ),
      ],
    );
  }

  /// Why aim / fire are locked, with the one action that unlocks them.
  Widget _lockBanner(ControlState s) {
    final st = s.status;
    final String text;
    Widget? action;
    if (!s.hasControl) {
      text = s.leaseAccepted == false
          ? 'The robot rejected the control lease.'
          : 'Waiting for the robot to accept control…';
    } else if (st == null) {
      text = 'Waiting for robot status…';
    } else if (st.mode != Mode.manual || !st.armed) {
      text =
          'Robot is ${st.mode.wire}${st.armed ? '' : ', not armed'}: '
          'aim and fire are locked.';
      action = FilledButton.icon(
        key: const Key('unlock-controls'),
        icon: const Icon(Icons.lock_open),
        label: Text(st.mode == Mode.manual ? 'Arm' : 'Switch to MANUAL & arm'),
        onPressed: _patching
            ? null
            : () => _patch((api) async {
                var v = 0;
                if (st.mode != Mode.manual) {
                  v = await api.setMode(widget.robotId, Mode.manual);
                }
                if (!st.armed) v = await api.setArmed(widget.robotId, true);
                return v;
              }),
      );
    } else {
      return const SizedBox.shrink();
    }
    return Container(
      key: const Key('lock-banner'),
      margin: const EdgeInsets.symmetric(horizontal: 16),
      padding: const EdgeInsets.all(12),
      decoration: BoxDecoration(
        color: Colors.amber.shade800.withValues(alpha: 0.92),
        borderRadius: BorderRadius.circular(10),
      ),
      child: Column(
        mainAxisSize: MainAxisSize.min,
        children: [
          Text(
            text,
            textAlign: TextAlign.center,
            style: const TextStyle(color: Colors.white, fontSize: 15),
          ),
          if (action != null) ...[const SizedBox(height: 8), action],
        ],
      ),
    );
  }

  String _diagnostics(ControlState s, int now) {
    final dc = s.openChannels.isEmpty
        ? 'none'
        : s.openChannels.map((c) => c.name).join('+');
    final lease = switch (s.leaseAccepted) {
      true => 'ok',
      false => 'rejected',
      null => 'pending',
    };
    final age = s.statusAtMs == null
        ? 'never'
        : '${((now - s.statusAtMs!) / 1000).toStringAsFixed(1)}s ago';
    return 'link ${s.linkState?.name ?? '-'} · channels $dc · '
        'lease $lease · status $age';
  }

  Widget _hud(BuildContext context, ControlState s, MatchInfo match) {
    final st = s.status;
    final style = const TextStyle(color: Colors.white);
    final now = clock.now().millisecondsSinceEpoch;
    final leaseLeft = s.leaseExpMs == null
        ? null
        : ((s.leaseExpMs! - now) / 1000).clamp(0, 999).toStringAsFixed(0);
    return DefaultTextStyle(
      style: style,
      child: Container(
        padding: const EdgeInsets.all(8),
        decoration: BoxDecoration(
          color: Colors.black54,
          borderRadius: BorderRadius.circular(8),
        ),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: [
            Wrap(
              spacing: 16,
              runSpacing: 4,
              crossAxisAlignment: WrapCrossAlignment.center,
              children: [
                Text(
                  key: const Key('hud-control'),
                  s.hasControl
                      ? 'You have control'
                      : s.leaseAccepted == false
                      ? 'Lease rejected'
                      : 'No control yet',
                ),
                if (match.inMatch)
                  Text(
                    match.phase!.wire,
                    key: const Key('hud-match-phase'),
                    style: const TextStyle(
                      color: Colors.amberAccent,
                      fontWeight: FontWeight.bold,
                    ),
                  ),
                if (match.hp != null)
                  HpBar(
                    key: const Key('hud-hp'),
                    hp: match.hp!,
                    max: match.hpMax,
                  ),
                if (match.phase == MatchPhase.live && match.endsAtMs != null)
                  Text(
                    formatClock(match.endsAtMs! - now),
                    key: const Key('hud-match-clock'),
                  ),
                if (s.linkState == LinkState.reconnecting)
                  const Text('Reconnecting…'),
                if (leaseLeft != null) Text('lease ${leaseLeft}s'),
                if (st != null) ...[
                  Text('mode ${st.mode.wire}', key: const Key('hud-mode')),
                  Text(
                    st.armed ? 'ARMED' : 'safe',
                    key: const Key('hud-armed'),
                  ),
                  Text('ammo ${st.ammoLeft ?? '∞'}'),
                  Text(
                    'yaw ${formatDegrees(st.yawCdeg)}  '
                    'pitch ${formatDegrees(st.pitchCdeg)}',
                  ),
                ],
              ],
            ),
            ValueListenableBuilder<bool>(
              valueListenable:
                  ref
                      .read(controlProvider(widget.robotId).notifier)
                      .link
                      ?.hasVideo ??
                  ValueNotifier(false),
              builder: (context, video, _) => Text(
                '${_diagnostics(s, now)} · video ${video ? 'on' : 'none'}',
                key: const Key('hud-diag'),
                style: const TextStyle(color: Colors.white54, fontSize: 11),
              ),
            ),
            if (s.leaseProblem != null)
              Text(
                s.leaseProblem!,
                key: const Key('hud-lease-problem'),
                style: const TextStyle(color: Colors.amber),
              ),
            if (st != null && st.mode == Mode.manual && st.armed)
              Padding(
                padding: const EdgeInsets.only(top: 4),
                child: OutlinedButton(
                  key: const Key('hud-disarm'),
                  onPressed: _patching
                      ? null
                      : () => _patch(
                          (api) => api.setArmed(widget.robotId, false),
                        ),
                  child: const Text('Disarm'),
                ),
              ),
          ],
        ),
      ),
    );
  }
}
