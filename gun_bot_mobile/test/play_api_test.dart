// RoomsApi + Room model against the in-process fake of the `/rooms`
// endpoints (contracts/http/openapi.yaml, Phase 6 draft).
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:material_ui/material_ui.dart';
import 'package:mobturret/core/api_error.dart';
import 'package:mobturret/features/auth/auth_controller.dart';
import 'package:mobturret/features/play/room_models.dart';
import 'package:mobturret/features/play/rooms_api.dart';

import 'support/harness.dart';

const robotC = '5d6e7f80-1a2b-4c3d-8e4f-5a6b7c8d9e0f';

void main() {
  late FakeApi fake;
  late ProviderContainer c;
  late String me;

  setUp(() async {
    resetSecureStorage();
    fake = FakeApi();
    c = ProviderContainer(overrides: fakeApiOverrides(fake));
    await c.read(authProvider.future);
    await c.read(authProvider.notifier).signup('a@example.com', 'password1');
    me = fake.users['a@example.com']!.userId;
    fake.provision(robotA, claimA).ownerId = me;
    fake.provision(robotB, claimB).ownerId = me;
  });
  tearDown(() => c.dispose());

  RoomsApi api() => c.read(roomsApiProvider);

  Matcher apiError(String code, String message) => throwsA(
    isA<ApiException>()
        .having((e) => e.code, 'code', code)
        .having((e) => e.userMessage, 'userMessage', message),
  );

  /// Another account with its own online robot sitting in [room].
  String otherPlayer(FakeRoom room, String email, String robotId) {
    final id = fake.addUser(email);
    fake.provision(robotId, 'CLAIM-$email').ownerId = id;
    room.addPlayer(id, robotId);
    return id;
  }

  test('create → list → get; caller hosts; defaults and settings', () async {
    final room = await api().create(
      const RoomSettings(
        name: '  Friday ',
        maxPlayers: 2,
        hpStart: 5,
        durationS: 300,
      ),
    );
    expect(room.name, 'Friday');
    expect(room.hostUserId, me);
    expect(room.phase, MatchPhase.lobby);
    expect(
      (room.maxPlayers, room.hpStart, room.ammoStart, room.durationS),
      (2, 5, 20, 300),
    );
    expect(room.players, isEmpty);
    expect(fake.requests, contains('POST /rooms'));

    final list = await api().list();
    expect(list.single.roomId, room.roomId);
    expect((await api().get(room.roomId)).name, 'Friday');
  });

  test('create with out-of-range settings → VALIDATION_FAILED', () async {
    await expectLater(
      api().create(const RoomSettings(maxPlayers: 5)),
      throwsA(
        isA<ApiException>().having((e) => e.code, 'code', 'VALIDATION_FAILED'),
      ),
    );
  });

  test(
    'join → leave in LOBBY; joining twice with the same robot is idempotent',
    () async {
      final room = await api().create(const RoomSettings());
      var r = await api().join(room.roomId, robotA);
      expect(r.players.single.robotId, robotA);
      expect(r.players.single.email, 'a@example.com');
      expect(r.players.single.colour, const Color(0xffe53935));
      expect(r.players.single.hp, 3);
      r = await api().join(room.roomId, robotA);
      expect(r.players, hasLength(1));
      r = await api().leave(room.roomId);
      expect(r.players, isEmpty);
    },
  );

  test('join errors: ROBOT_BUSY, ROOM_FULL, ROBOT_OFFLINE, '
      'ROOM_NOT_JOINABLE, NOT_FOUND', () async {
    final room = await api().create(const RoomSettings(maxPlayers: 2));
    await api().join(room.roomId, robotA);
    // One robot per player: joining again with another robot swaps it
    // (server behaviour), then back.
    final swapped = await api().join(room.roomId, robotB);
    expect(swapped.players.single.robotId, robotB);
    await api().join(room.roomId, robotA);
    // One room per robot.
    final other = await api().create(const RoomSettings());
    await expectLater(
      api().join(other.roomId, robotA),
      apiError('ROBOT_BUSY', 'This robot is already in a room.'),
    );

    otherPlayer(fake.rooms[room.roomId]!, 'b@example.com', robotC);
    await api().leave(room.roomId);
    final full = fake.rooms[room.roomId]!..addPlayer('x', 'robot-x');
    expect(full.players, hasLength(2));
    await expectLater(
      api().join(room.roomId, robotB),
      apiError('ROOM_FULL', 'This room is full.'),
    );

    fake.robots[robotB]!.status = 'OFFLINE';
    await expectLater(
      api().join(other.roomId, robotB),
      apiError('ROBOT_OFFLINE', 'The robot is offline.'),
    );
    fake.robots[robotB]!.status = 'ONLINE';

    fake.rooms[other.roomId]!.phase = 'LIVE';
    await expectLater(
      api().join(other.roomId, robotB),
      apiError('ROOM_NOT_JOINABLE', 'The match has already started.'),
    );

    await expectLater(
      api().get('00000000-0000-4000-8000-000000000999'),
      apiError('NOT_FOUND', 'Room not found.'),
    );
  });

  test(
    'start: NOT_ENOUGH_PLAYERS, NOT_HOST, then COUNTDOWN with timing',
    () async {
      final room = await api().create(const RoomSettings(durationS: 60));
      await api().join(room.roomId, robotA);
      await expectLater(
        api().start(room.roomId),
        apiError(
          'NOT_ENOUGH_PLAYERS',
          'At least 2 players are needed to start.',
        ),
      );

      final hostId = fake.addUser('host@example.com');
      final foreign = fake.addRoom(host: hostId);
      await expectLater(
        api().start(foreign.roomId),
        apiError('NOT_HOST', 'Only the host can start the match.'),
      );

      otherPlayer(fake.rooms[room.roomId]!, 'b@example.com', robotC);
      final started = await api().start(room.roomId);
      expect(started.phase, MatchPhase.countdown);
      expect(started.endsAtMs! - started.startsAtMs!, 60000);
      await expectLater(
        api().start(room.roomId),
        apiError('ROOM_NOT_JOINABLE', 'The match has already started.'),
      );
    },
  );

  test('leave during LIVE forfeits (hp 0, not alive)', () async {
    final room = await api().create(const RoomSettings());
    await api().join(room.roomId, robotA);
    otherPlayer(fake.rooms[room.roomId]!, 'b@example.com', robotC);
    fake.rooms[room.roomId]!.phase = 'LIVE';
    final r = await api().leave(room.roomId);
    final mine = r.playerOf(me)!;
    expect((mine.hp, mine.alive), (0, false));
    expect(r.players, hasLength(2));
  });

  test('Room parsing is tolerant; ranking is hp then score', () {
    final r = Room.fromJson({
      'room_id': 'r1',
      'name': 'X',
      'host_user_id': 'u1',
      'phase': 'ENDED',
      'max_players': 3,
      'hp_start': 3,
      'ammo_start': 20,
      'duration_s': 180,
      'winner_user_id': 'u2',
      'future_field': {'a': 1},
      'players': [
        {'user_id': 'u1', 'robot_id': 'a', 'hp': 1, 'score': 5, 'alive': true},
        {
          'user_id': 'u2',
          'robot_id': 'b',
          'hp': 2,
          'score': 0,
          'alive': true,
          'colour': '#1e88e5',
          'extra': true,
        },
        {
          'user_id': 'u3',
          'robot_id': 'c',
          'hp': 1,
          'score': 7,
          'alive': false,
          'colour': 'blue',
        },
      ],
    });
    expect(r.phase, MatchPhase.ended);
    expect(r.startsAtMs, isNull);
    expect([for (final p in r.ranking) p.userId], ['u2', 'u3', 'u1']);
    expect(r.players[1].colour, const Color(0xff1e88e5));
    expect(r.players[2].colour, isNull); // malformed → no colour
    expect(r.playerWithRobot('b')!.userId, 'u2');
    expect(
      () => Room.fromJson({'room_id': 'r', 'phase': 'WARMUP'}),
      throwsFormatException,
    );
    // Missing optional fields default.
    final min = Room.fromJson({'room_id': 'r', 'phase': 'LOBBY'});
    expect(min.maxPlayers, 4);
    expect(min.players, isEmpty);
    expect(formatClock(125000), '2:05');
    expect(formatClock(-5), '0:00');
  });

  test('room error codes map to messages', () {
    String msg(String code) =>
        ApiException(code: code, status: 409).userMessage;
    expect(msg('ROOM_FULL'), 'This room is full.');
    expect(msg('ROOM_NOT_JOINABLE'), 'The match has already started.');
    expect(msg('ROBOT_BUSY'), 'This robot is already in a room.');
    expect(msg('NOT_HOST'), 'Only the host can start the match.');
    expect(
      msg('NOT_ENOUGH_PLAYERS'),
      'At least 2 players are needed to start.',
    );
    expect(
      const ApiException(code: 'NOT_FOUND', status: 404).userMessage,
      'Robot not found.',
    );
  });
}
