import 'dart:convert';
import 'dart:io';

import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_secure_storage/flutter_secure_storage.dart';
import 'package:mobturret/core/api_client.dart';

import 'fake_api.dart';

export 'fake_api.dart';

/// Provider overrides wiring the real dio client (and auth interceptor) to
/// [fake]. Token storage is the real `flutter_secure_storage` API backed by
/// its in-memory test platform — call [resetSecureStorage] per test.
List<Override> fakeApiOverrides(FakeApi fake) => [
  dioProvider.overrideWith((ref) => createDio(ref)..httpClientAdapter = fake),
];

void resetSecureStorage([Map<String, String> values = const {}]) =>
    FlutterSecureStorage.setMockInitialValues(Map.of(values));

/// Reads a fixture from `contracts/mqtt/examples/valid/` (tests run with
/// the package root as cwd).
Map<String, dynamic> contractFixture(String name) => jsonDecode(
  File('../contracts/mqtt/examples/valid/$name').readAsStringSync(),
) as Map<String, dynamic>;

const robotA = '3f2b8c1e-9a4d-4c6b-8e2f-1a2b3c4d5e6f';
const robotB = '9a1b2c3d-4e5f-4a6b-8c7d-0e1f2a3b4c5d';
const claimA = 'CLAIM-AAAA-1111';
const claimB = 'CLAIM-BBBB-2222';

const testUserId = '00000000-0000-4000-8000-000000000001';
const testToken = 'jwt-test';

/// A signed-in user: the fake knows the token and secure storage holds it,
/// so `authProvider` restores the session on first read.
void signIn(FakeApi fake) {
  fake.users['t@example.com'] = (userId: testUserId, password: 'password1');
  fake.tokens[testToken] = testUserId;
  resetSecureStorage({'auth_token': testToken});
}
