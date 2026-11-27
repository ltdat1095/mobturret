import 'package:dio/dio.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:mobturret/core/api_error.dart';
import 'package:mobturret/features/auth/auth_controller.dart';
import 'package:mobturret/features/dashboard/claim_code.dart';
import 'package:mobturret/features/dashboard/turrets_api.dart';

import 'support/harness.dart';

void main() {
  late FakeApi fake;
  late ProviderContainer c;

  setUp(() async {
    resetSecureStorage();
    fake = FakeApi()
      ..provision(robotA, claimA)
      ..provision(robotB, claimB).ownerId = 'someone-else';
    c = ProviderContainer(overrides: fakeApiOverrides(fake));
    await c.read(authProvider.future);
    await c.read(authProvider.notifier).signup('a@example.com', 'password1');
  });
  tearDown(() => c.dispose());

  Matcher apiError(String code, String message) => throwsA(
    isA<ApiException>()
        .having((e) => e.code, 'code', code)
        .having((e) => e.userMessage, 'userMessage', message),
  );

  test('claim succeeds and is idempotent', () async {
    final api = c.read(turretsApiProvider);
    expect((await api.claim(robotA, claimA)).robotId, robotA);
    expect((await api.claim(robotA, claimA)).robotId, robotA);
    expect((await api.list()).single.robotId, robotA);
  });

  test('wrong code / unknown robot → INVALID_CLAIM', () async {
    final api = c.read(turretsApiProvider);
    await expectLater(
      api.claim(robotA, 'WRONG-CODE-0000'),
      apiError('INVALID_CLAIM', 'Robot ID or claim code is wrong.'),
    );
    await expectLater(
      api.claim('00000000-0000-4000-8000-000000000999', claimA),
      apiError('INVALID_CLAIM', 'Robot ID or claim code is wrong.'),
    );
  });

  test('owned by another user → ALREADY_CLAIMED', () async {
    await expectLater(
      c.read(turretsApiProvider).claim(robotB, claimB),
      apiError(
        'ALREADY_CLAIMED',
        'This robot is already owned by another account.',
      ),
    );
  });

  test('error code mapping covers the whole OpenAPI enum + fallbacks', () {
    String msg(String? code, [int? status = 400]) =>
        ApiException(code: code, status: status).userMessage;
    expect(msg('NOT_FOUND', 404), 'Robot not found.');
    expect(msg('INTERNAL', 500), 'Server error. Please try again.');
    expect(msg('VALIDATION_FAILED'), 'Some fields are invalid.');
    expect(msg('UNAUTHORIZED', 401), 'Wrong email or password.');
    expect(msg(null, null), 'Cannot reach the server.');
    expect(msg('SOME_NEW_CODE', 503), 'Server error. Please try again.');
    expect(msg(null, 418), 'Request failed (HTTP 418).');

    final fromDio = ApiException.fromDio(
      DioException(
        requestOptions: RequestOptions(),
        response: Response(
          requestOptions: RequestOptions(),
          statusCode: 409,
          data: {
            'error': {
              'code': 'ALREADY_CLAIMED',
              'message': 'x',
              'request_id': 'r',
            },
          },
        ),
      ),
    );
    expect(fromDio.code, 'ALREADY_CLAIMED');
    expect(fromDio.status, 409);
  });

  group('QR payload', () {
    test('JSON {robot_id, claim_code}', () {
      final c = ClaimCode.parseQr(
        '{"robot_id":"$robotA","claim_code":"$claimA"}',
      );
      expect(c?.robotId, robotA);
      expect(c?.claimCode, claimA);
    });
    test('rejects non-claim content', () {
      expect(ClaimCode.parseQr('https://example.com'), isNull);
      expect(
        ClaimCode.parseQr('{"robot_id":"nope","claim_code":"$claimA"}'),
        isNull,
      );
      expect(
        ClaimCode.parseQr('{"robot_id":"$robotA","claim_code":"short"}'),
        isNull,
      );
      expect(ClaimCode.parseQr('[1,2]'), isNull);
    });
  });
}
