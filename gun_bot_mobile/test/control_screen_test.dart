// Control screen through the real app: detail → Control → live HUD,
// joystick, fire, refusal, end of session. Robot played by FakeLink.
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:mobturret/features/control/match_hud.dart';
import 'package:material_ui/material_ui.dart';
import 'package:mobturret/app.dart';
import 'package:mobturret/features/control/robot_link.dart';
import 'package:mobturret/features/control/rtc_models.dart';

import 'support/fake_link.dart';
import 'support/harness.dart';

Future<void> flush(WidgetTester tester) async {
  for (var i = 0; i < 5; i++) {
    await tester.pump(const Duration(milliseconds: 1));
  }
}

/// Lets a route transition finish (pumpAndSettle would spin on the
/// connecting spinner).
Future<void> transition(WidgetTester tester) async {
  for (var i = 0; i < 15; i++) {
    await tester.pump(const Duration(milliseconds: 100));
  }
}

void main() {
  late FakeApi fake;
  late List<FakeLink> links;

  Future<FakeLink> openControl(WidgetTester tester) async {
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
    await tester.tap(find.byKey(const Key('turret-$robotA')));
    await transition(tester);
    await tester.tap(find.byKey(const Key('open-control')));
    await transition(tester);
    return links.single;
  }

  /// Pops back to the robot screen: ends the session.
  Future<void> leave(WidgetTester tester) async {
    await tester.pageBack();
    await transition(tester);
  }

  /// Unmounts the app so no poll timer outlives the test.
  Future<void> unmount(WidgetTester tester) async {
    await tester.pumpWidget(const SizedBox());
    await flush(tester);
  }

  FilledButton fireButton(WidgetTester tester) =>
      tester.widget<FilledButton>(find.byKey(const Key('fire-button')));

  testWidgets('connect → control → aim → fire → refused → leave', (
    tester,
  ) async {
    final link = await openControl(tester);
    expect(find.byKey(const Key('control-connecting')), findsOneWidget);
    expect(find.text('Connecting to the robot…'), findsOneWidget);

    link.connect();
    await tester.pump();
    expect(find.byKey(const Key('control-connecting')), findsNothing);
    expect(find.byKey(const Key('fake-video')), findsOneWidget);
    expect(find.text('No control yet'), findsOneWidget);
    expect(fireButton(tester).onPressed, isNull);

    // Robot accepts the lease but is SAFE and disarmed.
    link
      ..ackLease()
      ..status(mode: 'SAFE', armed: false);
    await tester.pump();
    expect(find.text('You have control'), findsOneWidget);
    expect(find.text('mode SAFE'), findsOneWidget);
    expect(find.text('not MANUAL'), findsOneWidget);
    expect(fireButton(tester).onPressed, isNull);

    // Locked: banner explains and unlocks in one tap (REST PATCH desired).
    expect(
      find.text('Robot is SAFE, not armed: aim and fire are locked.'),
      findsOneWidget,
    );
    expect(find.textContaining('channels control+fire'), findsOneWidget);
    expect(find.textContaining('lease ok'), findsOneWidget);
    await tester.tap(find.byKey(const Key('unlock-controls')));
    await flush(tester);
    expect(fake.robots[robotA]!.desired['mode'], 'MANUAL');
    expect(fake.robots[robotA]!.desired['armed'], true);

    link.status(mode: 'MANUAL', armed: true);
    await tester.pump();
    expect(find.text('ARMED'), findsOneWidget);
    expect(find.byKey(const Key('lock-banner')), findsNothing);
    expect(fireButton(tester).onPressed, isNotNull);

    // Joystick: drag right/up → positive yaw and pitch; release → zero.
    final stick = tester.getCenter(find.byKey(const Key('aim-joystick')));
    final g = await tester.startGesture(stick);
    await g.moveBy(const Offset(90, -90));
    await tester.pump(const Duration(milliseconds: 60));
    final aim = link.sentOfType('aim').last;
    expect(aim['yaw'] as double, greaterThan(0.3));
    expect(aim['pitch'] as double, greaterThan(0.3));
    await g.up();
    await tester.pump(const Duration(milliseconds: 60));
    final idle = link.sentOfType('aim').last;
    expect((idle['yaw'], idle['pitch']), (0, 0));

    // Fire → pending → refused → snackbar, button enabled again.
    await tester.tap(find.byKey(const Key('fire-button')));
    await tester.pump();
    expect(link.sentOfType('fire').single['seq'], 1);
    expect(fireButton(tester).onPressed, isNull);
    link.robotSays(RtcChannel.fire, {
      'v': 1,
      'type': 'fire_result',
      'seq': 1,
      'result': 'REFUSED',
      'refuse_reason': 'NO_AMMO',
    });
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 300));
    expect(find.text('Shot refused: out of ammo'), findsOneWidget);
    expect(fireButton(tester).onPressed, isNotNull);

    await leave(tester);
    expect(link.closed, isTrue);
    expect(fake.requests, contains('DELETE /turrets/$robotA/lease'));
    expect(find.byKey(const Key('open-control')), findsOneWidget);
    await tester.pump(const Duration(seconds: 3)); // drain snackbar
    await unmount(tester);
  });

  testWidgets('connection lost → message → Reconnect starts a new session', (
    tester,
  ) async {
    final link = await openControl(tester);
    link.connect();
    await tester.pump();
    link.emit(const LinkStateChanged(LinkState.failed, 'ICE failed'));
    await tester.pump();
    expect(find.text('Connection lost: ICE failed'), findsOneWidget);
    await flush(tester);

    await tester.tap(find.text('Reconnect'));
    await flush(tester);
    expect(links.length, 2);
    expect(
      fake.requests.where((r) => r == 'POST /turrets/$robotA/rtc-session'),
      hasLength(2),
    );
    expect(find.text('Connecting to the robot…'), findsOneWidget);
    await leave(tester);
    expect(links[1].closed, isTrue);
    await unmount(tester);
  });

  /// Connected, lease accepted, MANUAL + armed: sticks and fire unlocked.
  Future<FakeLink> openUnlocked(WidgetTester tester) async {
    final link = await openControl(tester);
    link
      ..connect()
      ..ackLease()
      ..status();
    await tester.pump();
    return link;
  }

  Map<String, dynamic> lastAim(FakeLink link) => link.sentOfType('aim').last;

  testWidgets('dual joystick: left drives (throttle / turn), right aims', (
    tester,
  ) async {
    final link = await openUnlocked(tester);
    final drive = tester.getCenter(find.byKey(const Key('drive-joystick')));
    final aim = tester.getCenter(find.byKey(const Key('aim-joystick')));
    expect(drive.dx, lessThan(aim.dx)); // drive on the left

    // Left stick straight up → forward, no turn, turret still.
    final g = await tester.startGesture(drive);
    await g.moveBy(const Offset(0, -90));
    await tester.pump(const Duration(milliseconds: 60));
    var m = lastAim(link);
    expect(m['throttle'] as double, greaterThan(0.5));
    expect(m['turn'], 0);
    expect((m['yaw'], m['pitch']), (0, 0));

    // Left stick to the right → turn right (+), and back down → reverse.
    await g.moveBy(const Offset(90, 90));
    await tester.pump(const Duration(milliseconds: 60));
    m = lastAim(link);
    expect(m['turn'] as double, greaterThan(0.5));
    expect((m['throttle'] as double).abs(), lessThan(0.05));
    await g.moveBy(const Offset(-90, 90));
    await tester.pump(const Duration(milliseconds: 60));
    expect(lastAim(link)['throttle'] as double, lessThan(-0.5));

    // Both thumbs at once: drive reverse + aim left / down.
    final h = await tester.startGesture(aim);
    await h.moveBy(const Offset(-90, 90));
    await tester.pump(const Duration(milliseconds: 60));
    m = lastAim(link);
    expect(m['throttle'] as double, lessThan(-0.5));
    expect(m['yaw'] as double, lessThan(-0.3));
    expect(m['pitch'] as double, lessThan(-0.3));

    // Release both: everything springs back to zero (dead-man stream).
    await g.up();
    await h.up();
    await tester.pump(const Duration(milliseconds: 60));
    m = lastAim(link);
    expect((m['yaw'], m['pitch'], m['throttle'], m['turn']), (0, 0, 0, 0));
    await tester.pump(const Duration(milliseconds: 200));
    expect(link.sentOfType('aim').length, greaterThan(5)); // still 20 Hz

    // Landscape: FIRE sits left of the aim stick, at thumb height.
    final fire = tester.getRect(find.byKey(const Key('fire-button')));
    final aimRect = tester.getRect(find.byKey(const Key('aim-joystick')));
    expect(fire.right, lessThanOrEqualTo(aimRect.left));
    expect(fire.top, lessThan(aimRect.center.dy));

    await leave(tester);
    await unmount(tester);
  });

  testWidgets('opened from the robot screen: finds its match, scoreboard; '
      'else a "join a match" shortcut', (tester) async {
    final link = await openControl(tester);
    link.connect();
    await tester.pump();
    expect(find.byKey(const Key('not-in-match')), findsOneWidget);
    expect(find.byType(MatchScoreboard), findsNothing);

    // The robot joins a LIVE match (made directly in the fake).
    final room = fake.addRoom(host: testUserId, name: 'Duel')..phase = 'LIVE';
    room.addPlayer(testUserId, robotA).hp = 2;
    room.addPlayer('00000000-0000-4000-8000-0000000000bb', robotB).score = 1;
    link.status(matchPhase: 'LIVE', hp: 2);
    await tester.pump(const Duration(milliseconds: 1100)); // room-list poll
    await flush(tester);
    expect(find.byKey(const Key('not-in-match')), findsNothing);
    expect(find.byType(MatchScoreboard), findsOneWidget);
    expect(find.byKey(const Key('score-$robotA')), findsOneWidget);
    expect(find.byKey(const Key('score-$robotB')), findsOneWidget);
    expect(find.text('You'), findsOneWidget);

    // A hit landed by us shows up as feedback.
    room.playerOf(testUserId)!.score = 1;
    await tester.pump(const Duration(milliseconds: 1100));
    await flush(tester);
    expect(find.textContaining('Hit! +1'), findsOneWidget);
    await leave(tester);
    await unmount(tester);
  });

  testWidgets('match HUD: phase, hp hearts, minimap, COUNTDOWN and OUT', (
    tester,
  ) async {
    final link = await openUnlocked(tester);
    expect(find.byKey(const Key('hud-match-phase')), findsNothing);
    expect(find.byKey(const Key('hud-hp')), findsNothing);

    link.status(matchPhase: 'COUNTDOWN', hp: 3);
    await tester.pump();
    expect(find.byKey(const Key('countdown-overlay')), findsOneWidget);
    expect(find.text('GET READY'), findsOneWidget); // no room → no start time
    expect(find.text('COUNTDOWN'), findsOneWidget);

    link.status(
      matchPhase: 'LIVE',
      hp: 2,
      pose: {'x_m': -2.5, 'z_m': -3.0, 'heading_cdeg': 4500},
    );
    await tester.pump();
    expect(find.byKey(const Key('countdown-overlay')), findsNothing);
    expect(find.text('LIVE'), findsOneWidget);
    expect(tester.widget<HpBar>(find.byKey(const Key('hud-hp'))).hp, 2);
    expect(find.byKey(const Key('minimap')), findsOneWidget);
    expect(find.byKey(const Key('out-overlay')), findsNothing);

    link.status(matchPhase: 'LIVE', hp: 0);
    await tester.pump();
    expect(find.byKey(const Key('out-overlay')), findsOneWidget);
    expect(find.text('OUT'), findsOneWidget);

    await leave(tester);
    await unmount(tester);
  });

  testWidgets(
    'portrait: sticks at the bottom corners, FIRE above the aim stick',
    (tester) async {
      tester.view
        ..physicalSize = const Size(1080, 2340)
        ..devicePixelRatio = 3; // 360 x 780 logical
      addTearDown(tester.view.reset);
      final link = await openUnlocked(tester);
      final drive = tester.getRect(find.byKey(const Key('drive-joystick')));
      final aim = tester.getRect(find.byKey(const Key('aim-joystick')));
      final fire = tester.getRect(find.byKey(const Key('fire-button')));
      expect(drive.right, lessThan(aim.left));
      expect(aim.right, lessThanOrEqualTo(360));
      expect(fire.bottom, lessThanOrEqualTo(aim.top));
      expect(fire.center.dx, greaterThan(180)); // right half
      // Still usable: the drive stick works.
      final g = await tester.startGesture(drive.center);
      await g.moveBy(const Offset(0, -80));
      await tester.pump(const Duration(milliseconds: 60));
      expect(lastAim(link)['throttle'] as double, greaterThan(0.5));
      await g.up();
      await leave(tester);
      await unmount(tester);
    },
  );

  testWidgets('offline robot: Control button disabled', (tester) async {
    fake = FakeApi();
    signIn(fake);
    fake.provision(robotA, claimA)
      ..ownerId = testUserId
      ..applyDesired()
      ..status = 'OFFLINE';
    await tester.pumpWidget(
      ProviderScope(overrides: fakeApiOverrides(fake), child: const App()),
    );
    await flush(tester);
    await tester.tap(find.byKey(const Key('turret-$robotA')));
    await transition(tester);
    final b = tester.widget(
      find.byKey(const Key('open-control')),
    ) as ButtonStyleButton;
    expect(b.onPressed, isNull);
    await unmount(tester);
  });
}
