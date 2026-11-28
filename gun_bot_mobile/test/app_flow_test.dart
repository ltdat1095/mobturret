// Main flows end-to-end through the real widgets, providers and dio client,
// against the in-process FakeApi (contracts/http/openapi.yaml).
import 'package:flutter/foundation.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:material_ui/material_ui.dart';
import 'package:mobturret/app.dart';
import 'package:mobturret/core/config.dart';

import 'support/harness.dart';

void main() {
  testWidgets('signup → claim → detail → logout → 401 auto-logout', (
    tester,
  ) async {
    resetSecureStorage();
    final fake = FakeApi();
    fake.provision(robotA, claimA)
      ..applyDesired()
      ..telemetry = contractFixture('telemetry.json');

    await tester.pumpWidget(
      ProviderScope(overrides: fakeApiOverrides(fake), child: const App()),
    );
    await tester.pumpAndSettle();

    // Signup (auto-logs in).
    await tester.tap(find.text('No account? Sign up'));
    await tester.pumpAndSettle();
    await tester.enterText(find.byKey(const Key('email')), 'a@example.com');
    await tester.enterText(find.byKey(const Key('password')), 'password1');
    await tester.tap(find.widgetWithText(FilledButton, 'Sign up'));
    await tester.pumpAndSettle();

    // Empty dashboard.
    expect(find.text('My robots'), findsOneWidget);
    expect(find.textContaining('No robots yet'), findsOneWidget);

    // Claim: wrong code first, then the right one.
    await tester.tap(find.byType(FloatingActionButton));
    await tester.pumpAndSettle();
    await tester.enterText(find.byKey(const Key('robot_id')), robotA);
    await tester.enterText(find.byKey(const Key('claim_code')), 'WRONG-CODE-0');
    await tester.tap(find.byKey(const Key('claim-submit')));
    await tester.pumpAndSettle();
    expect(find.text('Robot ID or claim code is wrong.'), findsOneWidget);

    await tester.enterText(find.byKey(const Key('claim_code')), claimA);
    await tester.tap(find.byKey(const Key('claim-submit')));
    await tester.pumpAndSettle();

    // Robot detail with telemetry from the contract fixture.
    expect(find.text('Applied: SAFE'), findsOneWidget);
    expect(find.text('12.34 V'), findsOneWidget);
    expect(find.text('38 °C'), findsOneWidget);
    await tester.scrollUntilVisible(
      find.text('-12.50°'),
      200,
      scrollable: find.byType(Scrollable).first,
    );
    expect(find.text('-12.50°'), findsOneWidget);
    await tester.scrollUntilVisible(
      find.text('pos 2048 · load 12 · 36 °C'),
      200,
      scrollable: find.byType(Scrollable).first,
    );
    expect(find.text('pos 1980'), findsOneWidget);
    // Fire / target never appear on the state screen: they live only on
    // the real-time Control screen (design.md §3.1).
    expect(
      find.textContaining(RegExp('fire|target', caseSensitive: false)),
      findsNothing,
    );

    // Back to the dashboard: robot listed with its status.
    await tester.pageBack();
    await tester.pumpAndSettle();
    expect(find.byKey(const Key('turret-$robotA')), findsOneWidget);
    expect(find.textContaining('ONLINE'), findsOneWidget);

    // Polling picks up the robot going offline.
    fake.robots[robotA]!.status = 'OFFLINE';
    await tester.pump(const Duration(seconds: 1));
    await tester.pumpAndSettle();
    expect(find.textContaining('OFFLINE'), findsOneWidget);

    // Manual logout from settings.
    await tester.tap(find.byTooltip('Settings'));
    await tester.pumpAndSettle();
    expect(find.text('a@example.com'), findsOneWidget);
    await tester.tap(find.byKey(const Key('logout')));
    await tester.pumpAndSettle();
    expect(find.text('MobTurret — Log in'), findsOneWidget);

    // Log in again, then the server revokes the token → auto-logout on poll.
    await tester.enterText(find.byKey(const Key('email')), 'a@example.com');
    await tester.enterText(find.byKey(const Key('password')), 'password1');
    await tester.tap(find.widgetWithText(FilledButton, 'Log in'));
    await tester.pumpAndSettle();
    expect(find.text('My robots'), findsOneWidget);

    fake.expireTokens();
    await tester.pump(const Duration(seconds: 1));
    await tester.pumpAndSettle();
    expect(find.text('MobTurret — Log in'), findsOneWidget);
    expect(find.textContaining('session has expired'), findsOneWidget);
  });

  test('default base URL: 10.0.2.2 on Android, localhost elsewhere', () {
    debugDefaultTargetPlatformOverride = TargetPlatform.android;
    expect(defaultBaseUrl(), 'http://10.0.2.2:8080');
    debugDefaultTargetPlatformOverride = TargetPlatform.windows;
    expect(defaultBaseUrl(), 'http://localhost:8080');
    debugDefaultTargetPlatformOverride = null;
  });
}
