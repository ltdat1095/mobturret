import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:material_ui/material_ui.dart';

import '../../core/api_error.dart';
import '../../core/config.dart';
import '../../shared/widgets.dart';
import '../auth/auth_api.dart';
import '../control/control_screen.dart';
import '../control/match_hud.dart';
import '../dashboard/turrets_api.dart';
import 'room_models.dart';
import 'rooms_api.dart';

/// One room, polled every second: LOBBY (join / leave / start), COUNTDOWN
/// and LIVE (scoreboard, clock, "Enter tank"), ENDED (winner + scores).
class RoomScreen extends ConsumerStatefulWidget {
  const RoomScreen({super.key, required this.roomId});

  final String roomId;

  @override
  ConsumerState<RoomScreen> createState() => _RoomScreenState();
}

class _RoomScreenState extends ConsumerState<RoomScreen> {
  bool _busy = false;
  String? _pickedRobot;

  String get _id => widget.roomId;

  Future<void> _act(Future<Room> Function(RoomsApi api) call) async {
    setState(() => _busy = true);
    try {
      await call(ref.read(roomsApiProvider));
      ref.invalidate(roomProvider(_id));
    } catch (e) {
      if (!mounted) return;
      ScaffoldMessenger.of(context)
        ..hideCurrentSnackBar()
        ..showSnackBar(SnackBar(content: Text(errorMessage(e))));
    } finally {
      if (mounted) setState(() => _busy = false);
    }
  }

  Future<void> _forfeit() async {
    final ok = await showDialog<bool>(
      context: context,
      builder: (context) => AlertDialog(
        title: const Text('Leave the match?'),
        content: const Text('Leaving now forfeits: your tank is out.'),
        actions: [
          TextButton(
            onPressed: () => Navigator.pop(context, false),
            child: const Text('Stay'),
          ),
          FilledButton(
            key: const Key('confirm-forfeit'),
            onPressed: () => Navigator.pop(context, true),
            child: const Text('Leave'),
          ),
        ],
      ),
    );
    if (ok == true) await _act((api) => api.leave(_id));
  }

  void _enterTank(RoomPlayer me) => Navigator.of(context).push(
    MaterialPageRoute<void>(
      builder: (_) => ControlScreen(robotId: me.robotId, roomId: _id),
    ),
  );

  @override
  Widget build(BuildContext context) {
    final room = ref.watch(roomProvider(_id));
    final me = ref.watch(meProvider).valueOrNull?.userId;
    final data = room.valueOrNull;
    return PeriodicRefresh(
      interval: ref.watch(pollIntervalProvider),
      onTick: () {
        if (!ref.read(roomProvider(_id)).isLoading) {
          ref.invalidate(roomProvider(_id));
        }
        // The robot picker shows ONLINE robots only.
        if (data?.phase == MatchPhase.lobby && data?.playerOf(me) == null) {
          ref.invalidate(turretListProvider);
        }
      },
      child: Scaffold(
        appBar: AppBar(title: Text(data?.name ?? 'Room')),
        body: RefreshIndicator(
          onRefresh: () => ref.refresh(roomProvider(_id).future),
          child: switch (room) {
            AsyncValue(:final valueOrNull?) => ListView(
              padding: const EdgeInsets.all(16),
              physics: const AlwaysScrollableScrollPhysics(),
              children: [
                if (room.hasError)
                  const MaterialBanner(
                    content: Text(
                      'Connection problem — showing last known state.',
                    ),
                    actions: [SizedBox.shrink()],
                  ),
                ..._body(context, valueOrNull, me),
              ],
            ),
            AsyncValue(:final error?) => MessageView(
              icon: Icons.cloud_off,
              message: errorMessage(error),
              actionLabel: 'Retry',
              onAction: () => ref.invalidate(roomProvider(_id)),
            ),
            _ => const Center(child: CircularProgressIndicator()),
          },
        ),
      ),
    );
  }

  List<Widget> _body(BuildContext context, Room r, String? me) =>
      switch (r.phase) {
        MatchPhase.lobby || MatchPhase.readyCheck => _lobby(context, r, me),
        MatchPhase.ended => _ended(context, r, me),
        _ => _match(context, r, me),
      };

  Widget _phaseHeader(BuildContext context, String text, {Widget? trailing}) =>
      Padding(
        padding: const EdgeInsets.only(bottom: 12),
        child: Row(
          children: [
            Expanded(
              child: Text(
                text,
                key: const Key('room-phase'),
                style: Theme.of(context).textTheme.headlineSmall,
              ),
            ),
            ?trailing,
          ],
        ),
      );

  String _settings(Room r) =>
      'Up to ${r.maxPlayers} tanks · ${r.hpStart} HP · '
      '${r.ammoStart} darts · ${formatClock(r.durationS * 1000)}';

  // ------------------------------------------------------------- LOBBY

  List<Widget> _lobby(BuildContext context, Room r, String? me) {
    final theme = Theme.of(context);
    final mine = r.playerOf(me);
    final isHost = r.hostUserId == me;
    final canStart = r.players.length >= 2;
    return [
      _phaseHeader(context, 'Lobby'),
      Text(_settings(r), style: theme.textTheme.bodyMedium),
      const SizedBox(height: 16),
      Text(
        'Players ${r.players.length}/${r.maxPlayers}',
        style: theme.textTheme.titleMedium,
      ),
      if (r.players.isEmpty)
        const Padding(
          padding: EdgeInsets.symmetric(vertical: 8),
          child: Text('Nobody has joined yet.'),
        ),
      for (final p in r.players)
        ListTile(
          key: Key('player-${p.userId}'),
          contentPadding: EdgeInsets.zero,
          leading: _ColourDot(colour: p.colour),
          title: Text(
            p.userId == me ? '${p.displayName} (you)' : p.displayName,
          ),
          subtitle: Text('tank ${p.robotId}', overflow: TextOverflow.ellipsis),
          trailing: p.userId == r.hostUserId
              ? const Chip(label: Text('host'))
              : null,
        ),
      const SizedBox(height: 12),
      if (mine != null)
        OutlinedButton.icon(
          key: const Key('room-leave'),
          icon: const Icon(Icons.logout),
          label: const Text('Leave room'),
          onPressed: _busy ? null : () => _act((api) => api.leave(_id)),
        )
      else if (r.isFull)
        const Text('This room is full.', key: Key('room-full'))
      else
        ..._joinPicker(context),
      if (isHost) ...[
        const Divider(height: 32),
        FilledButton.icon(
          key: const Key('room-start'),
          icon: const Icon(Icons.play_arrow),
          label: const Text('Start match'),
          onPressed: _busy || !canStart
              ? null
              : () => _act((api) => api.start(_id)),
        ),
        if (!canStart)
          Padding(
            padding: const EdgeInsets.only(top: 6),
            child: Text(
              'At least 2 players are needed to start.',
              key: const Key('room-start-hint'),
              style: theme.textTheme.bodySmall,
            ),
          ),
      ],
    ];
  }

  List<Widget> _joinPicker(BuildContext context) {
    final turrets = ref.watch(turretListProvider);
    final online = [
      for (final t in turrets.valueOrNull ?? const [])
        if (t.online) t,
    ];
    if (turrets.isLoading && !turrets.hasValue) {
      return const [Center(child: CircularProgressIndicator())];
    }
    if (online.isEmpty) {
      return const [
        Text(
          'None of your robots is online — switch one on to join.',
          key: Key('room-no-robot'),
        ),
      ];
    }
    final picked = online.any((t) => t.robotId == _pickedRobot)
        ? _pickedRobot!
        : online.first.robotId;
    return [
      Text('Join with', style: Theme.of(context).textTheme.titleSmall),
      const SizedBox(height: 4),
      Wrap(
        spacing: 8,
        runSpacing: 4,
        children: [
          for (final t in online)
            ChoiceChip(
              key: Key('pick-${t.robotId}'),
              label: Text(
                t.robotId.length > 13
                    ? '${t.robotId.substring(0, 13)}…'
                    : t.robotId,
              ),
              selected: t.robotId == picked,
              onSelected: (_) => setState(() => _pickedRobot = t.robotId),
            ),
        ],
      ),
      const SizedBox(height: 8),
      FilledButton.icon(
        key: const Key('room-join'),
        icon: const Icon(Icons.login),
        label: const Text('Join'),
        onPressed: _busy ? null : () => _act((api) => api.join(_id, picked)),
      ),
    ];
  }

  // ------------------------------------------------- COUNTDOWN / LIVE

  List<Widget> _match(BuildContext context, Room r, String? me) {
    final mine = r.playerOf(me);
    return [
      _phaseHeader(
        context,
        switch (r.phase) {
          MatchPhase.countdown => 'Get ready',
          MatchPhase.paused => 'Paused',
          _ => 'Live',
        },
        trailing: Ticker(
          builder: (context, now) => Text(
            switch (r.phase) {
              MatchPhase.countdown when r.startsAtMs != null =>
                'starts in ${formatClock(r.startsAtMs! - now)}',
              _ when r.endsAtMs != null =>
                '${formatClock(r.endsAtMs! - now)} left',
              _ => '',
            },
            key: const Key('room-clock'),
            style: Theme.of(context).textTheme.titleMedium,
          ),
        ),
      ),
      _Scoreboard(room: r, me: me),
      const SizedBox(height: 20),
      if (mine != null) ...[
        SizedBox(
          height: 64,
          child: FilledButton.icon(
            key: const Key('enter-tank'),
            icon: const Icon(Icons.sports_esports, size: 28),
            label: Text(
              mine.alive ? 'Enter tank' : 'Watch from tank (out)',
              style: const TextStyle(fontSize: 20),
            ),
            onPressed: () => _enterTank(mine),
          ),
        ),
        const SizedBox(height: 12),
        if (mine.alive)
          TextButton.icon(
            key: const Key('room-forfeit'),
            icon: const Icon(Icons.flag_outlined),
            label: const Text('Leave match (forfeit)'),
            onPressed: _busy ? null : _forfeit,
          ),
      ] else
        const Text('You are watching this match.'),
    ];
  }

  // ------------------------------------------------------------ ENDED

  List<Widget> _ended(BuildContext context, Room r, String? me) {
    final winner = r.playerOf(r.winnerUserId);
    final text = winner == null
        ? 'Draw — no winner'
        : winner.userId == me
        ? 'You win!'
        : '${winner.displayName} wins';
    return [
      _phaseHeader(context, 'Match over'),
      Card(
        child: ListTile(
          leading: const Icon(
            Icons.emoji_events,
            color: Colors.amber,
            size: 36,
          ),
          title: Text(
            text,
            key: const Key('room-winner'),
            style: Theme.of(context).textTheme.titleLarge,
          ),
        ),
      ),
      const SizedBox(height: 12),
      _Scoreboard(room: r, me: me),
      const SizedBox(height: 20),
      FilledButton(
        key: const Key('room-back'),
        onPressed: () => Navigator.of(context).pop(),
        child: const Text('Back to rooms'),
      ),
    ];
  }
}

class _ColourDot extends StatelessWidget {
  const _ColourDot({required this.colour});

  final Color? colour;

  @override
  Widget build(BuildContext context) => Container(
    width: 20,
    height: 20,
    decoration: BoxDecoration(
      shape: BoxShape.circle,
      color: colour ?? Colors.grey,
      border: Border.all(color: Colors.black26),
    ),
  );
}

/// hp / score / alive per player, best first.
class _Scoreboard extends StatelessWidget {
  const _Scoreboard({required this.room, required this.me});

  final Room room;
  final String? me;

  @override
  Widget build(BuildContext context) => Card(
    child: Column(
      children: [
        for (final p in room.ranking)
          ListTile(
            key: Key('score-${p.userId}'),
            leading: _ColourDot(colour: p.colour),
            title: Text(
              p.userId == me ? '${p.displayName} (you)' : p.displayName,
              style: p.alive
                  ? null
                  : const TextStyle(decoration: TextDecoration.lineThrough),
            ),
            subtitle: Row(
              children: [
                HpHearts(hp: p.hp, max: room.hpStart),
                const SizedBox(width: 12),
                Text('${p.score} hits'),
              ],
            ),
            trailing: p.alive
                ? const Text('alive')
                : const Text('OUT', style: TextStyle(color: Colors.red)),
          ),
      ],
    ),
  );
}
