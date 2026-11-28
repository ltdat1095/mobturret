import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:material_ui/material_ui.dart';

import '../../core/api_error.dart';
import 'room_models.dart';
import 'room_screen.dart';
import 'rooms_api.dart';

/// `POST /rooms`; on success replaces itself with the new room's screen.
class CreateRoomScreen extends ConsumerStatefulWidget {
  const CreateRoomScreen({super.key});

  @override
  ConsumerState<CreateRoomScreen> createState() => _CreateRoomScreenState();
}

class _CreateRoomScreenState extends ConsumerState<CreateRoomScreen> {
  final _name = TextEditingController();
  int _maxPlayers = 4;
  int _hp = 3;
  int _ammo = 20;
  int _durationS = 180;
  bool _busy = false;
  String? _error;

  static const _durations = [60, 120, 180, 300, 600];
  static const _ammoChoices = [10, 20, 50, 100];

  @override
  void dispose() {
    _name.dispose();
    super.dispose();
  }

  Future<void> _submit() async {
    setState(() {
      _busy = true;
      _error = null;
    });
    try {
      final room = await ref
          .read(roomsApiProvider)
          .create(
            RoomSettings(
              name: _name.text,
              maxPlayers: _maxPlayers,
              hpStart: _hp,
              ammoStart: _ammo,
              durationS: _durationS,
            ),
          );
      if (!mounted) return;
      await Navigator.of(context).pushReplacement(
        MaterialPageRoute<void>(
          builder: (_) => RoomScreen(roomId: room.roomId),
        ),
      );
    } catch (e) {
      if (mounted) setState(() => _error = errorMessage(e));
    } finally {
      if (mounted) setState(() => _busy = false);
    }
  }

  @override
  Widget build(BuildContext context) {
    final theme = Theme.of(context);
    return Scaffold(
      appBar: AppBar(title: const Text('Create room')),
      body: ListView(
        padding: const EdgeInsets.all(16),
        children: [
          TextField(
            key: const Key('room-name'),
            controller: _name,
            maxLength: 40,
            decoration: const InputDecoration(
              labelText: 'Room name (optional)',
              border: OutlineInputBorder(),
            ),
          ),
          const SizedBox(height: 8),
          Text('Players', style: theme.textTheme.titleSmall),
          const SizedBox(height: 8),
          SegmentedButton<int>(
            key: const Key('room-max-players'),
            segments: [
              for (final n in [2, 3, 4])
                ButtonSegment(value: n, label: Text('$n')),
            ],
            selected: {_maxPlayers},
            onSelectionChanged: (v) => setState(() => _maxPlayers = v.first),
          ),
          const SizedBox(height: 16),
          DropdownButtonFormField<int>(
            key: const Key('room-hp'),
            initialValue: _hp,
            decoration: const InputDecoration(
              labelText: 'Hit points per tank',
              border: OutlineInputBorder(),
            ),
            items: [
              for (var n = 1; n <= 10; n++)
                DropdownMenuItem(value: n, child: Text('$n')),
            ],
            onChanged: (v) => setState(() => _hp = v ?? _hp),
          ),
          const SizedBox(height: 16),
          DropdownButtonFormField<int>(
            key: const Key('room-ammo'),
            initialValue: _ammo,
            decoration: const InputDecoration(
              labelText: 'Darts per tank',
              border: OutlineInputBorder(),
            ),
            items: [
              for (final n in _ammoChoices)
                DropdownMenuItem(value: n, child: Text('$n')),
            ],
            onChanged: (v) => setState(() => _ammo = v ?? _ammo),
          ),
          const SizedBox(height: 16),
          DropdownButtonFormField<int>(
            key: const Key('room-duration'),
            initialValue: _durationS,
            decoration: const InputDecoration(
              labelText: 'Match length',
              border: OutlineInputBorder(),
            ),
            items: [
              for (final s in _durations)
                DropdownMenuItem(value: s, child: Text(formatClock(s * 1000))),
            ],
            onChanged: (v) => setState(() => _durationS = v ?? _durationS),
          ),
          if (_error != null) ...[
            const SizedBox(height: 12),
            Text(
              _error!,
              key: const Key('room-create-error'),
              style: TextStyle(color: theme.colorScheme.error),
            ),
          ],
          const SizedBox(height: 24),
          FilledButton.icon(
            key: const Key('room-create-submit'),
            icon: const Icon(Icons.add),
            label: const Text('Create'),
            onPressed: _busy ? null : _submit,
          ),
        ],
      ),
    );
  }
}
