// Control screen through the real app: detail → Control → live HUD,
// joystick, fire, refusal, end of session. Robot played by FakeLink.
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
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
