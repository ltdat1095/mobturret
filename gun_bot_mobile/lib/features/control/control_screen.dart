import 'package:clock/clock.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:material_ui/material_ui.dart';

import '../../core/api_error.dart';
import '../../shared/widgets.dart';
import '../dashboard/models.dart';
import '../dashboard/turrets_api.dart';
import 'control_controller.dart';
import 'joystick.dart';
import 'robot_link.dart';
import 'rtc_models.dart';

/// Control Center, manual mode (design.md §6.2): live video, aim joystick,
/// fire button, lease / armed / ammo HUD. Leaving the screen ends the
/// session and releases the lease.
class ControlScreen extends ConsumerStatefulWidget {
  const ControlScreen({super.key, required this.robotId});

  final String robotId;

  @override
  ConsumerState<ControlScreen> createState() => _ControlScreenState();
}

class _ControlScreenState extends ConsumerState<ControlScreen> {
  bool _patching = false;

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

    return Scaffold(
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
        _ => _live(context, s),
      },
    );
  }

  Widget _live(BuildContext context, ControlState s) {
    final link = ref.read(controlProvider(widget.robotId).notifier).link;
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
        Positioned(top: 8, left: 8, right: 8, child: _hud(context, s)),
        if (s.isLive)
          Positioned(
            left: 0,
            right: 0,
            bottom: 230,
            child: Center(child: _lockBanner(s)),
          ),
        Positioned(
          left: 24,
          bottom: 24,
          child: Joystick(
            key: const Key('aim-joystick'),
            enabled: s.controlsUnlocked,
            onChanged: (x, y) => _ctl.setAim(aimCurve(x), aimCurve(y)),
          ),
        ),
        Positioned(right: 24, bottom: 40, child: _fireButton(s)),
      ],
    );
  }

  Widget _fireButton(ControlState s) {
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
          dimension: 96,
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
        const SizedBox(height: 6),
        Text(
          blocked ??
              (cooling ? 'cooldown' : (s.fireTimedOut ? 'no answer' : '')),
          key: const Key('fire-blocked'),
          style: const TextStyle(color: Colors.white70),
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

  Widget _hud(BuildContext context, ControlState s) {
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
