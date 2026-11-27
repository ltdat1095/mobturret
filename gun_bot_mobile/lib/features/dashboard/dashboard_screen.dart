import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:material_ui/material_ui.dart';

import '../../core/api_error.dart';
import '../../core/config.dart';
import '../../shared/widgets.dart';
import '../auth/settings_screen.dart';
import 'claim_screen.dart';
import 'models.dart';
import 'robot_detail_screen.dart';
import 'turrets_api.dart';

class DashboardScreen extends ConsumerWidget {
  const DashboardScreen({super.key});

  Future<void> _claim(BuildContext context, WidgetRef ref) async {
    await Navigator.of(context)
        .push(MaterialPageRoute<void>(builder: (_) => const ClaimScreen()));
    ref.invalidate(turretListProvider);
  }

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final turrets = ref.watch(turretListProvider);
    return PeriodicRefresh(
      interval: ref.watch(pollIntervalProvider),
      onTick: () {
        if (!ref.read(turretListProvider).isLoading) {
          ref.invalidate(turretListProvider);
        }
      },
      child: Scaffold(
        appBar: AppBar(
          title: const Text('My robots'),
          actions: [
            IconButton(
              tooltip: 'Settings',
              icon: const Icon(Icons.settings),
              onPressed: () => Navigator.of(context).push(
                MaterialPageRoute<void>(builder: (_) => const SettingsScreen()),
              ),
            ),
          ],
        ),
        floatingActionButton: FloatingActionButton.extended(
          onPressed: () => _claim(context, ref),
          icon: const Icon(Icons.qr_code_scanner),
          label: const Text('Claim robot'),
        ),
        body: RefreshIndicator(
          onRefresh: () => ref.refresh(turretListProvider.future),
          child: switch (turrets) {
            AsyncValue(:final valueOrNull?) when valueOrNull.isEmpty =>
              MessageView(
                icon: Icons.smart_toy_outlined,
                message: 'No robots yet. Claim one with its QR claim code.',
                actionLabel: 'Claim robot',
                onAction: () => _claim(context, ref),
              ),
            AsyncValue(:final valueOrNull?) => _TurretList(
              turrets: valueOrNull,
              stale: turrets.hasError,
            ),
            AsyncValue(:final error?) => MessageView(
              icon: Icons.cloud_off,
              message: errorMessage(error),
              actionLabel: 'Retry',
              onAction: () => ref.invalidate(turretListProvider),
            ),
            _ => const Center(child: CircularProgressIndicator()),
          },
        ),
      ),
    );
  }
}

class _TurretList extends StatelessWidget {
  const _TurretList({required this.turrets, required this.stale});

  final List<TurretSummary> turrets;

  /// The last refresh failed; showing the previous list.
  final bool stale;

  @override
  Widget build(BuildContext context) {
    final now = DateTime.now();
    return ListView(
      physics: const AlwaysScrollableScrollPhysics(),
      children: [
        if (stale)
          const MaterialBanner(
            content: Text('Connection problem — showing last known state.'),
            actions: [SizedBox.shrink()],
          ),
        for (final t in turrets)
          ListTile(
            key: Key('turret-${t.robotId}'),
            leading: StatusDot(online: t.online),
            title: Text(t.robotId, overflow: TextOverflow.ellipsis),
            subtitle: Text(
              [
                t.online ? 'ONLINE' : 'OFFLINE',
                'last seen ${formatAgo(t.lastSeenMs, now)}',
                if (t.mode != null) t.mode!.wire,
                if (t.battMv != null) formatVolts(t.battMv!),
              ].join(' · '),
            ),
            trailing: const Icon(Icons.chevron_right),
            onTap: () => Navigator.of(context).push(
              MaterialPageRoute<void>(
                builder: (_) => RobotDetailScreen(robotId: t.robotId),
              ),
            ),
          ),
      ],
    );
  }
}
