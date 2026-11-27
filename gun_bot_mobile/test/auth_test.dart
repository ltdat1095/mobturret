import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_secure_storage/flutter_secure_storage.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:mobturret/core/api_error.dart';
import 'package:mobturret/features/auth/auth_api.dart';
import 'package:mobturret/features/auth/auth_controller.dart';
import 'package:mobturret/features/dashboard/turrets_api.dart';

import 'support/harness.dart';

void main() {
  late FakeApi fake;

  setUp(() {
    resetSecureStorage();
    fake = FakeApi();
  });

  ProviderContainer boot() {
    final c = ProviderContainer(overrides: fakeApiOverrides(fake));
    addTearDown(c.dispose);
    return c;
  }

  Future<String?> storedToken() =>
      const FlutterSecureStorage().read(key: 'auth_token');

  test('signup → login → stored → restart restores → 401 logs out', () async {
    final c1 = boot();
    expect((await c1.read(authProvider.future)).isSignedIn, isFalse);

    await c1.read(authProvider.notifier).signup('a@example.com', 'password1');
    expect(fake.requests, ['POST /auth/signup', 'POST /auth/login']);
    final token = c1.read(authProvider).requireValue.token;
    expect(token, isNotNull);
    expect(await storedToken(), token);

    // Authenticated call carries the bearer token.
    expect((await c1.read(authApiProvider).me()).email, 'a@example.com');

    // "Kill and relaunch": fresh container, same secure storage.
    c1.dispose();
    final c2 = boot();
    final restored = await c2.read(authProvider.future);
    expect(restored.token, token);
    expect(await c2.read(turretsApiProvider).list(), isEmpty);

    // Server stops accepting the token → next call logs out.
    fake.expireTokens();
    await expectLater(
      c2.read(turretsApiProvider).list(),
      throwsA(isA<ApiException>().having((e) => e.status, 'status', 401)),
    );
    await pumpEventQueue();
    final after = c2.read(authProvider).requireValue;
    expect(after.isSignedIn, isFalse);
    expect(after.sessionExpired, isTrue);
    expect(await storedToken(), isNull);
  });

  test('wrong password does not touch the session', () async {
    final c = boot();
    await c.read(authProvider.future);
    await c.read(authProvider.notifier).signup('a@example.com', 'password1');
    await c.read(authProvider.notifier).logout();

    await expectLater(
      c.read(authProvider.notifier).login('a@example.com', 'wrongpass'),
      throwsA(
        isA<ApiException>().having(
          (e) => e.userMessage,
          'msg',
          'Wrong email or password.',
        ),
      ),
    );
    expect(c.read(authProvider).requireValue.isSignedIn, isFalse);
    expect(c.read(authProvider).requireValue.sessionExpired, isFalse);
  });

  test('a late 401 for an old token does not log out a new session', () async {
    final c = boot();
    await c.read(authProvider.future);
    await c.read(authProvider.notifier).signup('a@example.com', 'password1');
    final old = c.read(authProvider).requireValue.token!;
    await c.read(authProvider.notifier).login('a@example.com', 'password1');
    await c.read(authProvider.notifier).onUnauthorized(old);
    expect(c.read(authProvider).requireValue.isSignedIn, isTrue);
  });

  test('manual logout clears the stored token', () async {
    final c = boot();
    await c.read(authProvider.future);
    await c.read(authProvider.notifier).signup('a@example.com', 'password1');
    await c.read(authProvider.notifier).logout();
    expect(c.read(authProvider).requireValue.isSignedIn, isFalse);
    expect(await storedToken(), isNull);
  });

  test('EMAIL_TAKEN and VALIDATION_FAILED map to messages', () async {
    final c = boot();
    await c.read(authProvider.future);
    await c.read(authProvider.notifier).signup('a@example.com', 'password1');
    await c.read(authProvider.notifier).logout();

    await expectLater(
      c.read(authProvider.notifier).signup('a@example.com', 'password1'),
      throwsA(
        isA<ApiException>()
            .having((e) => e.code, 'code', 'EMAIL_TAKEN')
            .having(
              (e) => e.userMessage,
              'msg',
              'An account with this email already exists.',
            ),
      ),
    );
    await expectLater(
      c.read(authApiProvider).signup('b@example.com', 'short'),
      throwsA(
        isA<ApiException>().having(
          (e) => e.userMessage,
          'msg',
          'Invalid input: password: too short',
        ),
      ),
    );
  });
}
