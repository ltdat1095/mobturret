import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:material_ui/material_ui.dart';
import 'package:mobturret/app.dart';
import 'package:mobturret/features/dashboard/mode_status.dart';
import 'package:mobturret/features/dashboard/models.dart';

import 'support/harness.dart';

Turret turret({
  required int desiredVersion,
  int? applied,
  Mode mode = Mode.safe,
  int? rejectedVersion,
}) => Turret.fromJson({
  'robot_id': robotA,
  'status': 'ONLINE',
  'desired': {
    'v': 1,
    'version': desiredVersion,
    'issued_at_ms': 0,
    'mode': 'AUTO',
    'armed': false,
  },
  if (applied != null)
    'reported': {
      'v': 1,
      'ts_ms': 0,
      'version_applied': applied,
      'mode': mode.wire,
      'armed': false,
      'controller': 'none',
      'errors': <Object>[
        if (rejectedVersion != null)
          {'code': 'DESIRED_REJECTED', 'version': rejectedVersion},
      ],
      'firmware_version': 'x',
    },
});

/// Lets in-flight fake API calls complete without advancing to the next poll
/// (pumpAndSettle would spin on the pending indicator's animation).
Future<void> flush(WidgetTester tester) async {
  for (var i = 0; i < 5; i++) {
    await tester.pump(const Duration(milliseconds: 1));
  }
}

void main() {
  group('modeStatus', () {
    test('robot rejected the pending version → not pending', () {
      final s = modeStatus(
        turret(desiredVersion: 4, applied: 3, rejectedVersion: 4),
        const PendingModeChange(Mode.manual, 4),
      );
      expect(s.isPending, isFalse);
    });
    test('in sync', () {
      final s = modeStatus(turret(desiredVersion: 3, applied: 3), null);
      expect(s.isPending, isFalse);
      expect(s.reported, Mode.safe);
    });
    test('local PATCH version ahead of reported → pending', () {
      final s = modeStatus(
        turret(desiredVersion: 3, applied: 3),
        const PendingModeChange(Mode.manual, 4),
      );
      expect(s.pendingMode, Mode.manual);
      expect(s.pendingVersion, 4);
    });
    test('applied once version_applied >= returned version', () {
      final s = modeStatus(
        turret(desiredVersion: 5, applied: 5, mode: Mode.manual),
        const PendingModeChange(Mode.manual, 4),
      );
      expect(s.isPending, isFalse);
      expect(s.reported, Mode.manual);
    });
    test(
      'desired not yet applied (e.g. set from another device) → pending',
      () {
        final s = modeStatus(turret(desiredVersion: 6, applied: 5), null);
        expect(s.pendingMode, Mode.auto);
        expect(s.pendingVersion, 6);
      },
    );
    test('never reported → pending desired', () {
      final s = modeStatus(turret(desiredVersion: 1), null);
      expect(s.reported, isNull);
      expect(s.pendingVersion, 1);
    });
  });

  testWidgets('mode toggle: pending until polling shows version_applied', (
    tester,
  ) async {
    final fake = FakeApi();
    fake.users['a@example.com'] = (userId: 'u1', password: 'password1');
    fake.tokens['jwt-pre'] = 'u1';
    final robot = fake.provision(robotA, claimA)
      ..ownerId = 'u1'
      ..applyDesired();
    resetSecureStorage({'auth_token': 'jwt-pre'});

    await tester.pumpWidget(
      ProviderScope(overrides: fakeApiOverrides(fake), child: const App()),
    );
    await tester.pumpAndSettle();
    await tester.tap(find.byKey(const Key('turret-$robotA')));
    await tester.pumpAndSettle();
    expect(find.text('Applied: SAFE'), findsOneWidget);

    // The robot applies the new desired version only when the 3rd GET after
    // the PATCH arrives (GET #1 is the refresh right after the PATCH).
    var gets = 0;
    fake.onGetTurret = (r) {
      if (r.desired['version'] == 2 && ++gets == 3) r.applyDesired();
    };

    await tester.tap(find.text('AUTO'));
    await flush(tester); // PATCH + immediate refresh (GET #1)
    expect(fake.requests, contains('PATCH /turrets/$robotA/desired'));
    expect(robot.desired['version'], 2);
    expect(gets, 1);
    expect(
      find.textContaining('Pending: AUTO (waiting for the robot to apply v2)'),
      findsOneWidget,
    );

    await tester.pump(const Duration(seconds: 1)); // poll → GET #2
    await flush(tester);
    expect(gets, 2);
    expect(find.byKey(const Key('mode-pending')), findsOneWidget);

    await tester.pump(const Duration(seconds: 1)); // poll → GET #3, applied
    await flush(tester);
    expect(gets, 3);
    expect(find.byKey(const Key('mode-pending')), findsNothing);
    expect(find.text('Applied: AUTO'), findsOneWidget);

    // Leave the screen so the polling timer is disposed.
    await tester.pageBack();
    await tester.pumpAndSettle();
  });
}
