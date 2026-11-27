import 'package:dio/dio.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

import '../features/auth/auth_controller.dart';
import 'config.dart';

/// Attaches `Authorization: Bearer <jwt>` and reports a 401 on an
/// authenticated request (expired / revoked token) via [onUnauthorized].
class AuthInterceptor extends Interceptor {
  AuthInterceptor({required this.token, required this.onUnauthorized});

  final String? Function() token;

  /// Called with the token the rejected request carried, so a late 401 for
  /// an old session cannot log out a newer one.
  final void Function(String token) onUnauthorized;

  @override
  void onRequest(RequestOptions options, RequestInterceptorHandler handler) {
    final t = token();
    if (t != null && !options.headers.containsKey('Authorization')) {
      options.headers['Authorization'] = 'Bearer $t';
    }
    handler.next(options);
  }

  @override
  void onError(DioException err, ErrorInterceptorHandler handler) {
    final sent = err.requestOptions.headers['Authorization'];
    if (err.response?.statusCode == 401 &&
        sent is String &&
        sent.startsWith('Bearer ')) {
      onUnauthorized(sent.substring('Bearer '.length));
    }
    handler.next(err);
  }
}

Dio createDio(Ref ref) {
  final dio = Dio(
    BaseOptions(
      baseUrl: ref.watch(baseUrlProvider),
      connectTimeout: const Duration(seconds: 5),
      receiveTimeout: const Duration(seconds: 10),
      contentType: Headers.jsonContentType,
      responseType: ResponseType.json,
    ),
  );
  dio.interceptors.add(
    AuthInterceptor(
      token: () => ref.read(authProvider).valueOrNull?.token,
      onUnauthorized: (t) => ref.read(authProvider.notifier).onUnauthorized(t),
    ),
  );
  return dio;
}

final dioProvider = Provider<Dio>(createDio);
