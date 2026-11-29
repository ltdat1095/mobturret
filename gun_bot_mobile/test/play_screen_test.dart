// Play flow through the real app against the FakeApi `/rooms` endpoints:
// dashboard → Play → create → LOBBY (join / start) → COUNTDOWN → LIVE
// (Enter tank → Control with match HUD) → ENDED. Robot played by FakeLink.
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:mobturret/features/control/match_hud.dart';
import 'package:material_ui/material_ui.dart';
import 'package:mobturret/app.dart';

import 'support/fake_link.dart';
import 'support/harness.dart';

const robotC = '5d6e7f80-1a2b-4c3d-8e4f-5a6b7c8d9e0f';

Future<void> flush(WidgetTester tester) async {
  for (var i = 0; i < 5; i++) {
    await tester.pump(const Duration(milliseconds: 1));
  }
}

Future<void> transition(WidgetTester tester) async {
  for (var i = 0; i < 10; i++) {
    await tester.pump(const Duration(milliseconds: 100));
  }
}

/// One poll period plus the response.
Future<void> poll(WidgetTester tester) async {
  await tester.pump(const Duration(seconds: 1));
  await flush(tester);
}

void main() {
  late FakeApi fake;
  late List<FakeLink> links;

  Future<void> start(WidgetTester tester) async {
    fake = FakeApi();
    signIn(fake);
    fake.provision(robotA, claimA)
      ..ownerId = testUserId
      ..applyDesired();
    links = [];
    await tester.pumpWidget(
      ProviderScope(
        overrides: [...fakeApiOverrides(fake), fakeLinkOverride(links)],
        child: const App(),
      ),
    );
    await flush(tester);
  }

  Future<void> openPlay(WidgetTester tester) async {
    await tester.tap(find.byKey(const Key('open-play')));
    await transition(tester);
  }

  /// A second account with an online robot, already in [room].
  void addOpponent(FakeRoom room) {
    final id = fake.addUser('b@example.com');
    fake.provision(robotC, 'CLAIM-CCCC-3333').ownerId = id;
    room.addPlayer(id, robotC);
  }

  Future<void> unmount(WidgetTester tester) async {
    await tester.pumpWidget(const SizedBox());
    await flush(tester);
  }

  String phaseText(WidgetTester tester) =>
      tester.widget<Text>(find.byKey(const Key('room-phase'))).data!;

  ButtonStyleButton button(WidgetTester tester, String key) =>
      tester.widget<ButtonStyleButton>(find.byKey(Key(key)));

  testWidgets('create → lobby → join → start → countdown → live → '
      'enter tank → ended', (tester) async {
    await start(tester);
    await openPlay(tester);
    expect(find.text('Play — rooms'), findsOneWidget);
    expect(find.textContaining('No rooms yet'), findsOneWidget);

    // Create.
    await tester.tap(find.byKey(const Key('create-room')));
    await transition(tester);
    await tester.enterText(find.byKey(const Key('room-name')), 'Duel');
    await tester.tap(find.text('2'));
    await tester.pump();
    await tester.tap(find.byKey(const Key('room-create-submit')));
    await flush(tester);
    await transition(tester);
    final room = fake.rooms.values.single;
    expect(
      (room.name, room.maxPlayers, room.hostUserId),
      ('Duel', 2, testUserId),
    );

    // LOBBY: host, nobody in yet, Start disabled.
    expect(phaseText(tester), 'Lobby');
    expect(find.text('Nobody has joined yet.'), findsOneWidget);
    expect(button(tester, 'room-start').onPressed, isNull);
    expect(find.byKey(const Key('room-start-hint')), findsOneWidget);

    // Join with my online robot (the only one → preselected).
    expect(find.byKey(const Key('pick-$robotA')), findsOneWidget);
    await tester.tap(find.byKey(const Key('room-join')));
    await flush(tester);
    expect(fake.requests, contains('POST /rooms/${room.roomId}/join'));
    expect(find.byKey(const Key('player-$testUserId')), findsOneWidget);
    expect(find.text('t@example.com (you)'), findsOneWidget);
    expect(find.byKey(const Key('room-leave')), findsOneWidget);
    expect(button(tester, 'room-start').onPressed, isNull);

    // An opponent joins (seen on the next poll) → Start enabled.
    addOpponent(room);
    await poll(tester);
    expect(find.text('b@example.com'), findsOneWidget);
    expect(button(tester, 'room-start').onPressed, isNotNull);
    await tester.tap(find.byKey(const Key('room-start')));
    await flush(tester);
    expect(room.phase, 'COUNTDOWN');

    // COUNTDOWN: scoreboard + time to start.
    expect(phaseText(tester), 'Get ready');
    expect(find.text('starts in 0:03'), findsOneWidget);
    expect(find.byKey(const Key('score-$testUserId')), findsOneWidget);
    expect(find.byKey(const Key('enter-tank')), findsOneWidget);

    // Enter the tank during the countdown: room timing drives 3-2-1.
    await tester.tap(find.byKey(const Key('enter-tank')));
    await transition(tester);
    final link = links.single;
    expect(link.session.robotId, robotA);
    link
      ..connect()
      ..ackLease()
      ..status(); // no arena fields: the room is the fallback
    await tester.pump(const Duration(milliseconds: 300));
    expect(find.byKey(const Key('countdown-overlay')), findsOneWidget);
    expect(find.text('2'), findsOneWidget); // ~1.7 s after start
    expect(find.text('COUNTDOWN'), findsOneWidget);

    // LIVE (room polled by the control screen).
    room.phase = 'LIVE';
    room.players.first.hp = 2;
    await poll(tester);
    expect(find.byKey(const Key('countdown-overlay')), findsNothing);
    expect(find.text('LIVE'), findsOneWidget);
    // Health bar: 2 of hp_start 3; scoreboard lists both players.
    final bar = tester.widget<HpBar>(find.byKey(const Key('hud-hp')));
    expect((bar.hp, bar.max), (2, 3));
    expect(find.text('2/3'), findsOneWidget);
    expect(find.byType(MatchScoreboard), findsOneWidget);
    expect(find.byKey(const Key('hud-match-clock')), findsOneWidget);

    // Robot status wins over the room when it carries match fields.
    link.status(matchPhase: 'LIVE', hp: 0);
    await tester.pump();
    expect(find.byKey(const Key('out-overlay')), findsOneWidget);

    // Back to the room: LIVE scoreboard.
    await tester.pageBack();
    await transition(tester);
    expect(link.closed, isTrue);
    await poll(tester);
    expect(phaseText(tester), 'Live');
    expect(find.textContaining('left'), findsOneWidget);

    // ENDED: winner and final scores, back to the list.
    room
      ..phase = 'ENDED'
      ..winnerUserId = testUserId;
    room.players.first.score = 3;
    await poll(tester);
    expect(phaseText(tester), 'Match over');
    expect(find.text('You win!'), findsOneWidget);
    expect(find.text('3 hits'), findsOneWidget);
    await tester.tap(find.byKey(const Key('room-back')));
    await transition(tester);
    await poll(tester);
    expect(find.byKey(Key('room-${room.roomId}')), findsOneWidget);
    expect(find.textContaining('ENDED'), findsOneWidget);
    await unmount(tester);
  });

  testWidgets('join refused → error snackbar; spectator in LIVE; '
      'other winner', (tester) async {
    await start(tester);
    final hostId = fake.addUser('host@example.com');
    final lobby = fake.addRoom(host: hostId, name: 'Open');
    await openPlay(tester);
    await tester.tap(find.byKey(Key('room-${lobby.roomId}')));
    await transition(tester);
    expect(phaseText(tester), 'Lobby');
    expect(find.byKey(const Key('room-start')), findsNothing); // not host

    // Match started meanwhile → 409 ROOM_NOT_JOINABLE.
    lobby.phase = 'LIVE';
    await tester.tap(find.byKey(const Key('room-join')));
    await flush(tester);
    await tester.pump(const Duration(milliseconds: 300));
    expect(find.text('The match has already started.'), findsOneWidget);

    // Next poll shows the LIVE view as a spectator.
    addOpponent(lobby);
    await poll(tester);
    expect(phaseText(tester), 'Live');
    expect(find.byKey(const Key('enter-tank')), findsNothing);
    expect(find.text('You are watching this match.'), findsOneWidget);

    lobby
      ..phase = 'ENDED'
      ..winnerUserId = lobby.players.single.userId;
    await poll(tester);
    expect(find.text('b@example.com wins'), findsOneWidget);
    await tester.pump(const Duration(seconds: 4)); // drain snackbar
    await unmount(tester);
  });

  testWidgets('offline robots cannot be picked; full room; forfeit', (
    tester,
  ) async {
    await start(tester);
    fake.robots[robotA]!.status = 'OFFLINE';
    final hostId = fake.addUser('host@example.com');
    final room = fake.addRoom(host: hostId, maxPlayers: 2);
    await openPlay(tester);
    await tester.tap(find.byKey(Key('room-${room.roomId}')));
    await transition(tester);
    await poll(tester); // the robot list refreshes with the room
    expect(find.byKey(const Key('room-no-robot')), findsOneWidget);

    fake.robots[robotA]!.status = 'ONLINE';
    await poll(tester);
    await poll(tester);
    expect(find.byKey(const Key('pick-$robotA')), findsOneWidget);

    room.addPlayer(hostId, 'host-robot');
    room.addPlayer('x', 'x-robot');
    await poll(tester);
    expect(find.byKey(const Key('room-full')), findsOneWidget);

    // In a LIVE match, leaving asks first and forfeits.
    room.players.removeLast();
    room.addPlayer(testUserId, robotA);
    room.phase = 'LIVE';
    await poll(tester);
    await tester.tap(find.byKey(const Key('room-forfeit')));
    await transition(tester);
    await tester.tap(find.byKey(const Key('confirm-forfeit')));
    await flush(tester);
    await transition(tester);
    expect(fake.requests, contains('POST /rooms/${room.roomId}/leave'));
    expect(room.playerOf(testUserId)!.alive, isFalse);
    expect(find.text('Watch from tank (out)'), findsOneWidget);
    await unmount(tester);
  });
}
