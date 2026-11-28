import 'package:dio/dio.dart';

/// A failed API call, normalised from the OpenAPI `Error` envelope
/// (`{"error": {"code", "message", "request_id"}}`) or a transport failure.
class ApiException implements Exception {
  const ApiException({
    this.code,
    this.status,
    this.serverMessage,
    this.resource,
  });

  /// Error envelope code (`EMAIL_TAKEN`, `INVALID_CLAIM`, ...); null for
  /// network failures or non-envelope responses.
  final String? code;

  /// HTTP status; null when the server was not reached.
  final int? status;
  final String? serverMessage;

  /// What a `NOT_FOUND` refers to ("Room"); null = a robot.
  final String? resource;

  factory ApiException.fromDio(DioException e, {String? resource}) {
    final response = e.response;
    if (response == null) return ApiException(resource: resource);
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
      resource: resource,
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
        return '${resource ?? 'Robot'} not found.';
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
      case 'ROOM_FULL':
        return 'This room is full.';
      case 'ROOM_NOT_JOINABLE':
        return 'The match has already started.';
      case 'ROBOT_BUSY':
        return 'This robot is already in a room.';
      case 'NOT_HOST':
        return 'Only the host can start the match.';
      case 'NOT_ENOUGH_PLAYERS':
        return 'At least 2 players are needed to start.';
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

/// Runs [call] and converts dio failures into [ApiException]. [notFound]
/// names what a 404 refers to (default: the robot).
Future<T> apiCall<T>(Future<T> Function() call, {String? notFound}) async {
  try {
    return await call();
  } on DioException catch (e) {
    throw ApiException.fromDio(e, resource: notFound);
  }
}

/// Human message for any error thrown by a provider / call.
String errorMessage(Object error) =>
    error is ApiException ? error.userMessage : 'Unexpected error: $error';
