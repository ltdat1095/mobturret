import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:material_ui/material_ui.dart';

import '../../core/api_error.dart';
import '../../core/config.dart';
import '../../shared/widgets.dart';
import '../control/control_screen.dart';
import 'mode_status.dart';
import 'models.dart';
import 'turrets_api.dart';

class RobotDetailScreen extends ConsumerStatefulWidget {
  const RobotDetailScreen({super.key, required this.robotId});

  final String robotId;

  @override
  ConsumerState<RobotDetailScreen> createState() => _RobotDetailScreenState();
}

class _RobotDetailScreenState extends ConsumerState<RobotDetailScreen> {
  PendingModeChange? _pending;
  bool _sending = false;

  AutoDisposeFutureProvider<Turret> get _provider =>
      turretProvider(widget.robotId);

  Future<void> _setMode(Mode mode) async {
    setState(() => _sending = true);
    try {
      final version = await ref
          .read(turretsApiProvider)
          .setMode(widget.robotId, mode);
      if (!mounted) return;
      setState(() => _pending = PendingModeChange(mode, version));
      ref.invalidate(_provider);
    } catch (e) {
      if (!mounted) return;
      ScaffoldMessenger.of(context).showSnackBar(
        SnackBar(content: Text('Mode change failed: ${errorMessage(e)}')),
      );
    } finally {
      if (mounted) setState(() => _sending = false);
    }
  }

  @override
  Widget build(BuildContext context) {
    final turret = ref.watch(_provider);
    return PeriodicRefresh(
      interval: ref.watch(pollIntervalProvider),
      onTick: () {
        if (!ref.read(_provider).isLoading) ref.invalidate(_provider);
      },
      child: Scaffold(
        appBar: AppBar(title: const Text('Robot')),
        body: RefreshIndicator(
          onRefresh: () => ref.refresh(_provider.future),
          child: switch (turret) {
            AsyncValue(:final valueOrNull?) => _details(
              valueOrNull,
              stale: turret.hasError,
            ),
            AsyncValue(:final error?) => MessageView(
              icon: Icons.cloud_off,
              message: errorMessage(error),
              actionLabel: 'Retry',
              onAction: () => ref.invalidate(_provider),
            ),
            _ => const Center(child: CircularProgressIndicator()),
          },
        ),
      ),
    );
  }

  Widget _details(Turret t, {required bool stale}) {
    final status = modeStatus(t, _pending);
    final r = t.reported;
    final tel = t.lastTelemetry;
    final theme = Theme.of(context);
    return ListView(
      padding: const EdgeInsets.all(16),
      physics: const AlwaysScrollableScrollPhysics(),
      children: [
        if (stale)
          const Padding(
            padding: EdgeInsets.only(bottom: 8),
            child: Text('Connection problem — showing last known state.'),
          ),
        Row(
          children: [
            StatusDot(online: t.online),
            const SizedBox(width: 8),
            Text(
              t.online ? 'ONLINE' : 'OFFLINE',
              style: theme.textTheme.titleMedium,
            ),
            const SizedBox(width: 12),
            Expanded(
              child: Text(
                'last seen ${formatAgo(t.lastSeenMs, DateTime.now())}',
                textAlign: TextAlign.end,
              ),
            ),
          ],
        ),
        const SizedBox(height: 4),
        SelectableText(t.robotId, style: theme.textTheme.bodySmall),
        if ((r?.firmwareVersion ?? t.firmwareVersion) != null)
          Text(
            'Firmware ${r?.firmwareVersion ?? t.firmwareVersion}',
            style: theme.textTheme.bodySmall,
          ),
        const SizedBox(height: 16),
        FilledButton.icon(
          key: const Key('open-control'),
          icon: const Icon(Icons.sports_esports),
          label: const Text('Control (live video)'),
          onPressed: t.online
              ? () => Navigator.of(context).push(
                  MaterialPageRoute<void>(
                    builder: (_) => ControlScreen(robotId: t.robotId),
                  ),
                )
              : null,
        ),
        const Divider(height: 32),
        Text('Mode', style: theme.textTheme.titleMedium),
        const SizedBox(height: 8),
        SegmentedButton<Mode>(
          key: const Key('mode-toggle'),
          segments: [
            for (final m in Mode.values)
              ButtonSegment(value: m, label: Text(m.wire)),
          ],
          selected: {
            if ((status.pendingMode ?? status.reported) != null)
              status.pendingMode ?? status.reported!,
          },
          emptySelectionAllowed: true,
          onSelectionChanged: _sending
              ? null
              : (s) {
                  if (s.isNotEmpty) _setMode(s.first);
                },
        ),
        const SizedBox(height: 8),
        if (status.isPending)
          Row(
            key: const Key('mode-pending'),
            children: [
              const SizedBox.square(
                dimension: 14,
                child: CircularProgressIndicator(strokeWidth: 2),
              ),
              const SizedBox(width: 8),
              Expanded(
                child: Text(
                  'Pending: ${status.pendingMode!.wire} '
                  '(waiting for the robot to apply v${status.pendingVersion})'
                  '${t.online ? '' : ' — robot is offline, applies on reconnect'}',
                ),
              ),
            ],
          )
        else if (status.reported != null)
          Text(
            'Applied: ${status.reported!.wire}',
            key: const Key('mode-applied'),
          )
        else
          const Text('The robot has not reported yet.'),
        const Divider(height: 32),
        Text('State', style: theme.textTheme.titleMedium),
        _row('Armed', r == null ? '—' : (r.armed ? 'yes' : 'no')),
        _row('Controller', r?.controller ?? '—'),
        const SizedBox(height: 8),
        Text('Active errors', style: theme.textTheme.titleSmall),
        if (r == null || r.errors.isEmpty)
          const Text('None')
        else
          for (final e in r.errors)
            ListTile(
              dense: true,
              contentPadding: EdgeInsets.zero,
              leading: Icon(
                Icons.warning_amber,
                color: theme.colorScheme.error,
              ),
              title: Text(e.code),
              subtitle: e.detail == null ? null : Text(e.detail!),
            ),
        const Divider(height: 32),
        Text('Telemetry', style: theme.textTheme.titleMedium),
        if (tel == null)
          const Text('No telemetry yet.')
        else ...[
          _row('Battery', formatVolts(tel.battMv)),
          _row('Temperature', '${tel.tempC} °C'),
          _row('Yaw', formatDegrees(tel.yawCdeg)),
          _row('Pitch', formatDegrees(tel.pitchCdeg)),
          if (tel.faultFlags != 0)
            _row('Fault flags', '0x${tel.faultFlags.toRadixString(16)}'),
          _row('Updated', formatAgo(tel.tsMs, DateTime.now())),
          const SizedBox(height: 8),
          Text('Servos', style: theme.textTheme.titleSmall),
          if (tel.servos.isEmpty) const Text('No servo data.'),
          for (final s in tel.servos)
            _row(
              'Servo ${s.id}',
              [
                'pos ${s.pos}',
                if (s.load != null) 'load ${s.load}',
                if (s.tempC != null) '${s.tempC} °C',
              ].join(' · '),
            ),
        ],
      ],
    );
  }

  Widget _row(String label, String value) => Padding(
    padding: const EdgeInsets.symmetric(vertical: 2),
    child: Row(
      children: [
        SizedBox(width: 120, child: Text(label)),
        Expanded(child: Text(value)),
      ],
    ),
  );
}
