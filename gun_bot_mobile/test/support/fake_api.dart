import 'dart:convert';
import 'dart:typed_data';

import 'package:dio/dio.dart';

/// In-process fake of contracts/http/openapi.yaml, plugged in as dio's
/// [HttpClientAdapter]. Responses follow the OpenAPI shapes and the
/// `Error` envelope; the robot side is driven by the test.
class FakeApi implements HttpClientAdapter {
  final users = <String, ({String userId, String password})>{};
  final tokens = <String, String>{}; // token -> user_id
  final robots = <String, FakeRobot>{};
  final requests = <String>[]; // "METHOD /path"

  /// Called for every `GET /turrets/{id}` before responding; tests use it
  /// to let the robot "apply" desired state after N polls.
  void Function(FakeRobot robot)? onGetTurret;

  int _nextId = 1;

  FakeRobot provision(String robotId, String claimCode) =>
      robots[robotId] = FakeRobot(robotId, claimCode);

  /// Invalidates every issued token (server-side expiry).
  void expireTokens() => tokens.clear();

  @override
  Future<ResponseBody> fetch(
    RequestOptions options,
    Stream<Uint8List>? requestStream,
    Future<void>? cancelFuture,
  ) async {
    final method = options.method.toUpperCase();
    final path = options.uri.path;
    requests.add('$method $path');
    final body = options.data is Map
        ? Map<String, dynamic>.from(options.data as Map)
        : <String, dynamic>{};
    final (status, json) = _handle(method, path, body, options.headers);
    return ResponseBody.fromString(
      jsonEncode(json),
      status,
      headers: {
        Headers.contentTypeHeader: [Headers.jsonContentType],
      },
    );
  }

  (int, Object) _handle(
    String method,
    String path,
    Map<String, dynamic> body,
    Map<String, dynamic> headers,
  ) {
    if (method == 'POST' && path == '/auth/signup') {
      final email = body['email'], password = body['password'];
      if (email is! String || password is! String || password.length < 8) {
        return _err(400, 'VALIDATION_FAILED', 'password: too short');
      }
      if (users.containsKey(email)) {
        return _err(409, 'EMAIL_TAKEN', 'email already registered');
      }
      final id = _uuid();
      users[email] = (userId: id, password: password);
      return (201, {'user_id': id});
    }
    if (method == 'POST' && path == '/auth/login') {
      final u = users[body['email']];
      if (u == null || u.password != body['password']) {
        return _err(401, 'UNAUTHORIZED', 'wrong credentials');
      }
      final token = 'jwt-${_nextId++}';
      tokens[token] = u.userId;
      return (
        200,
        {'token': token, 'token_type': 'Bearer', 'expires_in': 86400},
      );
    }

    final auth = headers['Authorization'];
    final userId = auth is String && auth.startsWith('Bearer ')
        ? tokens[auth.substring(7)]
        : null;
    if (userId == null) return _err(401, 'UNAUTHORIZED', 'invalid token');

    if (method == 'GET' && path == '/auth/me') {
      final email = users.entries
          .firstWhere((e) => e.value.userId == userId)
          .key;
      return (
        200,
        {'user_id': userId, 'email': email, 'created_at_ms': 1795737600000},
      );
    }
    if (method == 'POST' && path == '/turrets/claim') {
      final r = robots[body['robot_id']];
      if (r == null || r.claimCode != body['claim_code']) {
        return _err(403, 'INVALID_CLAIM', 'invalid claim');
      }
      if (r.ownerId != null && r.ownerId != userId) {
        return _err(409, 'ALREADY_CLAIMED', 'owned by another user');
      }
      r.ownerId = userId;
      return (200, r.toTurret());
    }
    if (method == 'GET' && path == '/turrets') {
      return (
        200,
        {
          'items': [
            for (final r in robots.values)
              if (r.ownerId == userId) r.toSummary(),
          ],
        },
      );
    }
    final m = RegExp(r'^/turrets/([0-9a-f-]+)(/desired|/rtc-session|/lease)?$')
        .firstMatch(path);
    final r = m == null ? null : robots[m.group(1)];
    if (r == null || r.ownerId != userId) {
      return _err(404, 'NOT_FOUND', 'not found');
    }
    if (method == 'GET' && m!.group(2) == null) {
      onGetTurret?.call(r);
      return (200, r.toTurret());
    }
    final sub = m!.group(2);
    if (method == 'POST' && sub == '/rtc-session') {
      if (r.status != 'ONLINE') {
        return _err(409, 'ROBOT_OFFLINE', 'robot offline');
      }
      if (r.leaseHolder != null && r.leaseHolder != userId) {
        return _err(409, 'LEASE_HELD', 'lease held');
      }
      r.leaseHolder = userId;
      r.sessionId = _uuid();
      return (
        200,
        {
          'robot_id': r.robotId,
          'session_id': r.sessionId,
          ...r.nextLease(),
          'signaling': {
            'type': 'relay',
            'url': '/turrets/${r.robotId}/rtc-signal',
          },
          'ice_servers': [
            {
              'urls': ['stun:stun.example:3478'],
            },
          ],
        },
      );
    }
    if (method == 'POST' && sub == '/lease') {
      if (r.leaseHolder != userId || body['session_id'] != r.sessionId) {
        return _err(409, 'LEASE_HELD', 'lease revoked');
      }
      return (200, r.nextLease());
    }
    if (method == 'DELETE' && sub == '/lease') {
      if (r.leaseHolder == userId) r.leaseHolder = null;
      return (204, '');
    }
    if (method == 'PATCH' && sub == '/desired') {
      if (body['mode'] != null) r.desired['mode'] = body['mode'];
      if (body['armed'] != null) r.desired['armed'] = body['armed'];
      r.desired['version'] = (r.desired['version'] as int) + 1;
      return (202, {'version': r.desired['version']});
    }
    return _err(404, 'NOT_FOUND', 'no route');
  }

  (int, Object) _err(int status, String code, String message) => (
    status,
    {
      'error': {
        'code': code,
        'message': message,
        'request_id': '00000000-0000-4000-8000-000000000000',
      },
    },
  );

  String _uuid() =>
      '00000000-0000-4000-8000-${(_nextId++).toString().padLeft(12, '0')}';

  @override
  void close({bool force = false}) {}
}

class FakeRobot {
  FakeRobot(this.robotId, this.claimCode);

  final String robotId;
  final String claimCode;
  String? ownerId;
  String status = 'ONLINE';
  int lastSeenMs = DateTime.now().millisecondsSinceEpoch;
  Map<String, dynamic> desired = {
    'v': 1,
    'version': 1,
    'issued_at_ms': 1795737600000,
    'mode': 'SAFE',
    'armed': false,
  };
  Map<String, dynamic>? reported;
  Map<String, dynamic>? telemetry;

  /// user_id holding the controller lease, if any.
  String? leaseHolder;
  String? sessionId;
  int leaseSeq = 0;

  Map<String, dynamic> nextLease() {
    leaseSeq++;
    return {
      'lease': 'lease-$robotId-$leaseSeq',
      'lease_exp_ms': 1795737600000 + leaseSeq * 5000,
    };
  }

  /// Robot applies the current desired document and reports it.
  void applyDesired() {
    reported = {
      'v': 1,
      'ts_ms': DateTime.now().millisecondsSinceEpoch,
      'version_applied': desired['version'],
      'mode': desired['mode'],
      'armed': desired['armed'],
      'controller': 'none',
      'errors': <Object>[],
      'firmware_version': 'robot_sim-0.1.0',
    };
  }

  Map<String, dynamic> toSummary() => {
    'robot_id': robotId,
    'status': status,
    'last_seen_ms': lastSeenMs,
    if (reported != null) 'mode': reported!['mode'],
    if (telemetry != null) 'batt_mv': telemetry!['batt_mv'],
  };

  Map<String, dynamic> toTurret() => {
    'robot_id': robotId,
    'status': status,
    'last_seen_ms': lastSeenMs,
    'desired': desired,
    if (reported != null) 'reported': reported,
    if (reported != null) 'firmware_version': reported!['firmware_version'],
    if (telemetry != null) 'last_telemetry': telemetry,
  };
}
