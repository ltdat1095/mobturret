import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:material_ui/material_ui.dart';

import '../../core/api_error.dart';
import '../../core/config.dart';
import '../../shared/widgets.dart';
import '../auth/auth_api.dart';
import 'create_room_screen.dart';
import 'room_models.dart';
import 'room_screen.dart';
import 'rooms_api.dart';

/// Play: arena rooms (ARENA.md). Polled every second like the dashboard.
class RoomsScreen extends ConsumerWidget {
  const RoomsScreen({super.key});

  Future<void> _create(BuildContext context, WidgetRef ref) async {
    await Navigator.of(
      context,
    ).push(MaterialPageRoute<void>(builder: (_) => const CreateRoomScreen()));
    ref.invalidate(roomListProvider);
  }

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final rooms = ref.watch(roomListProvider);
    final me = ref.watch(meProvider).valueOrNull?.userId;
    return PeriodicRefresh(
      interval: ref.watch(pollIntervalProvider),
      onTick: () {
        if (!ref.read(roomListProvider).isLoading) {
          ref.invalidate(roomListProvider);
        }
      },
      child: Scaffold(
        appBar: AppBar(title: const Text('Play — rooms')),
        floatingActionButton: FloatingActionButton.extended(
          key: const Key('create-room'),
          onPressed: () => _create(context, ref),
          icon: const Icon(Icons.add),
          label: const Text('Create room'),
        ),
        body: RefreshIndicator(
          onRefresh: () => ref.refresh(roomListProvider.future),
          child: switch (rooms) {
            AsyncValue(:final valueOrNull?) when valueOrNull.isEmpty =>
              MessageView(
                icon: Icons.meeting_room_outlined,
                message: 'No rooms yet. Create one and invite your friends.',
                actionLabel: 'Create room',
                onAction: () => _create(context, ref),
              ),
            AsyncValue(:final valueOrNull?) => ListView(
              physics: const AlwaysScrollableScrollPhysics(),
              children: [
                if (rooms.hasError)
                  const MaterialBanner(
                    content: Text(
                      'Connection problem — showing last known state.',
                    ),
                    actions: [SizedBox.shrink()],
                  ),
                for (final r in valueOrNull) _RoomTile(room: r, me: me),
              ],
            ),
            AsyncValue(:final error?) => MessageView(
              icon: Icons.cloud_off,
              message: errorMessage(error),
              actionLabel: 'Retry',
              onAction: () => ref.invalidate(roomListProvider),
            ),
            _ => const Center(child: CircularProgressIndicator()),
          },
        ),
      ),
    );
  }
}

class _RoomTile extends StatelessWidget {
  const _RoomTile({required this.room, required this.me});

  final Room room;
  final String? me;

  @override
  Widget build(BuildContext context) {
    final joined = room.playerOf(me) != null;
    return ListTile(
      key: Key('room-${room.roomId}'),
      leading: Icon(switch (room.phase) {
        MatchPhase.lobby || MatchPhase.readyCheck => Icons.groups,
        MatchPhase.ended => Icons.emoji_events_outlined,
        _ => Icons.local_fire_department,
      }),
      title: Text(room.name, overflow: TextOverflow.ellipsis),
      subtitle: Text(
        [
          room.phase.wire,
          '${room.players.length}/${room.maxPlayers} players',
          if (room.hostUserId == me) 'you host',
          if (joined) 'joined',
        ].join(' · '),
      ),
      trailing: const Icon(Icons.chevron_right),
      onTap: () => Navigator.of(context).push(
        MaterialPageRoute<void>(
          builder: (_) => RoomScreen(roomId: room.roomId),
        ),
      ),
    );
  }
}
