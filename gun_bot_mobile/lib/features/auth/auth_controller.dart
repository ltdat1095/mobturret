import 'package:flutter_riverpod/flutter_riverpod.dart';

import '../../core/token_storage.dart';
import 'auth_api.dart';

class AuthState {
  const AuthState({this.token, this.sessionExpired = false});

  /// The stored JWT; null when signed out.
  final String? token;

  /// True when the last session ended because the server answered 401.
  final bool sessionExpired;

  bool get isSignedIn => token != null;
}

/// Session state. `build` restores a previously stored token, so a
/// relaunched app stays signed in (PLAN.md M6).
class AuthNotifier extends AsyncNotifier<AuthState> {
  TokenStorage get _storage => ref.read(tokenStorageProvider);

  @override
  Future<AuthState> build() async => AuthState(token: await _storage.read());

  /// Throws `ApiException` on failure; state is unchanged in that case.
  Future<void> login(String email, String password) async {
    final token = await ref.read(authApiProvider).login(email, password);
    await _storage.write(token);
    state = AsyncData(AuthState(token: token));
  }

  /// Creates the account, then logs in with the same credentials.
  Future<void> signup(String email, String password) async {
    await ref.read(authApiProvider).signup(email, password);
    await login(email, password);
  }

  Future<void> logout() async {
    await _storage.clear();
    state = const AsyncData(AuthState());
  }

  /// Auto-logout: the server rejected [token] with 401.
  Future<void> onUnauthorized(String token) async {
    if (state.valueOrNull?.token != token) return;
    await _storage.clear();
    state = const AsyncData(AuthState(sessionExpired: true));
  }
}

final authProvider = AsyncNotifierProvider<AuthNotifier, AuthState>(
  AuthNotifier.new,
);
