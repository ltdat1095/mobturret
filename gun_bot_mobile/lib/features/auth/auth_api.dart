import 'package:dio/dio.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

import '../../core/api_client.dart';
import '../../core/api_error.dart';

/// `GET /auth/me` response (OpenAPI `User`). Unknown fields are ignored.
class User {
  const User({
    required this.userId,
    required this.email,
    required this.createdAtMs,
  });

  factory User.fromJson(Map<String, dynamic> json) => User(
    userId: json['user_id'] as String,
    email: json['email'] as String,
    createdAtMs: json['created_at_ms'] as int,
  );

  final String userId;
  final String email;
  final int createdAtMs;
}

class AuthApi {
  AuthApi(this._dio);

  final Dio _dio;

  /// `POST /auth/signup` → 201 `{user_id}`.
  Future<String> signup(String email, String password) => apiCall(() async {
    final res = await _dio.post<Map<String, dynamic>>(
      '/auth/signup',
      data: {'email': email, 'password': password},
    );
    return res.data!['user_id'] as String;
  });

  /// `POST /auth/login` → 200 `Token`; returns the compact JWS.
  Future<String> login(String email, String password) => apiCall(() async {
    final res = await _dio.post<Map<String, dynamic>>(
      '/auth/login',
      data: {'email': email, 'password': password},
    );
    return res.data!['token'] as String;
  });

  Future<User> me() => apiCall(() async {
    final res = await _dio.get<Map<String, dynamic>>('/auth/me');
    return User.fromJson(res.data!);
  });
}

final authApiProvider = Provider<AuthApi>(
  (ref) => AuthApi(ref.watch(dioProvider)),
);

final meProvider = FutureProvider.autoDispose<User>(
  (ref) => ref.watch(authApiProvider).me(),
);
