import 'package:dio/dio.dart';

/// A failed API call, normalised from the OpenAPI `Error` envelope
/// (`{"error": {"code", "message", "request_id"}}`) or a transport failure.
class ApiException implements Exception {
  const ApiException({this.code, this.status, this.serverMessage});

  /// Error envelope code (`EMAIL_TAKEN`, `INVALID_CLAIM`, ...); null for
  /// network failures or non-envelope responses.
  final String? code;

  /// HTTP status; null when the server was not reached.
  final int? status;
  final String? serverMessage;

  factory ApiException.fromDio(DioException e) {
    final response = e.response;
    if (response == null) return const ApiException();
    String? code;
    String? message;
    final data = response.data;
    if (data is Map && data['error'] is Map) {
      final err = data['error'] as Map;
      if (err['code'] is String) code = err['code'] as String;
      if (err['message'] is String) message = err['message'] as String;
    }
    return ApiException(
      code: code,
      status: response.statusCode,
      serverMessage: message,
    );
  }

  bool get isNetwork => status == null;

  /// Text shown to the user.
  String get userMessage {
    switch (code) {
      case 'VALIDATION_FAILED':
        return serverMessage == null || serverMessage!.isEmpty
            ? 'Some fields are invalid.'
            : 'Invalid input: $serverMessage';
      // Only reachable on login: a 401 on an authenticated call logs out.
      case 'UNAUTHORIZED':
        return 'Wrong email or password.';
      case 'NOT_FOUND':
        return 'Robot not found.';
      case 'EMAIL_TAKEN':
        return 'An account with this email already exists.';
      case 'INVALID_CLAIM':
        return 'Robot ID or claim code is wrong.';
      case 'ALREADY_CLAIMED':
        return 'This robot is already owned by another account.';
      case 'ROBOT_OFFLINE':
        return 'The robot is offline.';
      case 'LEASE_HELD':
        return 'Someone else is controlling this robot.';
      case 'INTERNAL':
        return 'Server error. Please try again.';
    }
    if (isNetwork) return 'Cannot reach the server.';
    if (status == 401) return 'Wrong email or password.';
    if (status != null && status! >= 500) {
      return 'Server error. Please try again.';
    }
    return 'Request failed (HTTP $status).';
  }

  @override
  String toString() => 'ApiException($status, $code, $serverMessage)';
}

/// Runs [call] and converts dio failures into [ApiException].
Future<T> apiCall<T>(Future<T> Function() call) async {
  try {
    return await call();
  } on DioException catch (e) {
    throw ApiException.fromDio(e);
  }
}

/// Human message for any error thrown by a provider / call.
String errorMessage(Object error) =>
    error is ApiException ? error.userMessage : 'Unexpected error: $error';
