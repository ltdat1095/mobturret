import 'dart:convert';
import 'dart:typed_data';

import 'package:clock/clock.dart';
import 'package:dio/dio.dart';

/// In-process fake of contracts/http/openapi.yaml, plugged in as dio's
/// [HttpClientAdapter]. Responses follow the OpenAPI shapes and the
/// `Error` envelope; the robot side is driven by the test.
class FakeApi implements HttpClientAdapter {
  final users = <String, ({String userId, String password})>{};
  final tokens = <String, String>{}; // token -> user_id
  final robots = <String, FakeRobot>{};
  final requests = <String>[]; // "METHOD /path"
  final rooms = <String, FakeRoom>{};

  /// Called for every `GET /rooms/{id}` before responding.
  void Function(FakeRoom room)? onGetRoom;

  /// Called for every `GET /turrets/{id}` before responding; tests use it
  /// to let the robot "apply" desired state after N polls.
  void Function(FakeRobot robot)? onGetTurret;

  int _nextId = 1;

  FakeRobot provision(String robotId, String claimCode) =>
      robots[robotId] = FakeRobot(robotId, claimCode);

  /// A second account (for multi-player rooms); returns its user_id.
  String addUser(String email) {
    final taken = {for (final u in users.values) u.userId};
    var id = _uuid();
    while (taken.contains(id)) {
      id = _uuid();
    }
    users[email] = (userId: id, password: 'password1');
    return id;
  }

  /// Seeds a room directly (bypassing the API); [host] is a user_id.
  FakeRoom addRoom({
    required String host,
    String name = 'Arena',
    int maxPlayers = 4,
    int hpStart = 3,
    int durationS = 180,
  }) {
    final r = FakeRoom(_uuid(), name, host)
      ..maxPlayers = maxPlayers
      ..hpStart = hpStart
      ..durationS = durationS;
    return rooms[r.roomId] = r;
  }

  String? emailOf(String userId) {
    for (final e in users.entries) {
      if (e.value.userId == userId) return e.key;
    }
    return null;
  }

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
    if (path == '/rooms' || path.startsWith('/rooms/')) {
      return _rooms(method, path, body, userId);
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

  /// `/rooms*` per contracts/http/openapi.yaml (Phase 6 draft).
  (int, Object) _rooms(
    String method,
    String path,
    Map<String, dynamic> body,
    String userId,
  ) {
    if (path == '/rooms' && method == 'GET') {
      return (
        200,
        {
          'items': [for (final r in rooms.values) r.toJson(this)],
        },
      );
    }
    if (path == '/rooms' && method == 'POST') {
      bool bad(String k, int lo, int hi) {
        final v = body[k];
        return v != null && (v is! int || v < lo || v > hi);
      }

      final name = body['name'];
      if ((name != null &&
              (name is! String || name.isEmpty || name.length > 40)) ||
          bad('max_players', 2, 4) ||
          bad('hp_start', 1, 10) ||
          bad('ammo_start', 1, 100) ||
          bad('duration_s', 30, 1800)) {
        return _err(400, 'VALIDATION_FAILED', 'room settings out of range');
      }
      final r =
          FakeRoom(
              _uuid(),
              name as String? ?? 'Room ${rooms.length + 1}',
              userId,
            )
            ..maxPlayers = body['max_players'] as int? ?? 4
            ..hpStart = body['hp_start'] as int? ?? 3
            ..ammoStart = body['ammo_start'] as int? ?? 20
            ..durationS = body['duration_s'] as int? ?? 180;
      rooms[r.roomId] = r;
      return (201, r.toJson(this));
    }
    final m = RegExp(r'^/rooms/([0-9a-f-]+)(/join|/leave|/start)?$')
        .firstMatch(path);
    final room = m == null ? null : rooms[m.group(1)];
    if (room == null) return _err(404, 'NOT_FOUND', 'room not found');
    final sub = m!.group(2);
    if (method == 'GET' && sub == null) {
      onGetRoom?.call(room);
      return (200, room.toJson(this));
    }
    if (method != 'POST') return _err(404, 'NOT_FOUND', 'no route');
    switch (sub) {
      case '/join':
        final robotId = body['robot_id'];
        if (robotId is! String) {
          return _err(400, 'VALIDATION_FAILED', 'robot_id: required');
        }
        final robot = robots[robotId];
        if (robot == null || robot.ownerId != userId) {
          return _err(404, 'NOT_FOUND', 'robot not found');
        }
        if (room.phase != 'LOBBY') {
          return _err(409, 'ROOM_NOT_JOINABLE', 'room is ${room.phase}');
        }
        final existing = room.playerOf(userId);
        if (existing != null && existing.robotId == robotId) {
          return (200, room.toJson(this));
        }
        final busy = rooms.values.any(
          (r) =>
              r.players.any((p) => p.robotId == robotId) && r.phase != 'ENDED',
        );
        if (busy) {
          return _err(409, 'ROBOT_BUSY', 'robot already in a room');
        }
        // Same player, another robot: the server swaps it (one robot per
        // player), keeping the seat.
        if (existing == null && room.players.length >= room.maxPlayers) {
          return _err(409, 'ROOM_FULL', 'room full');
        }
        if (robot.status != 'ONLINE') {
          return _err(409, 'ROBOT_OFFLINE', 'robot offline');
        }
        if (existing != null) room.players.remove(existing);
        room.addPlayer(userId, robotId);
        return (200, room.toJson(this));
      case '/leave':
        final p = room.playerOf(userId);
        if (p != null) {
          if (room.phase == 'LOBBY') {
            room.players.remove(p);
          } else if (room.phase != 'ENDED') {
            p
              ..hp = 0
              ..alive = false; // forfeit
          }
        }
        return (200, room.toJson(this));
      case '/start':
        if (room.hostUserId != userId) {
          return _err(409, 'NOT_HOST', 'only the host can start');
        }
        if (room.phase != 'LOBBY') {
          return _err(409, 'ROOM_NOT_JOINABLE', 'room is ${room.phase}');
        }
        if (room.players.length < 2) {
          return _err(409, 'NOT_ENOUGH_PLAYERS', 'need 2 players');
        }
        final now = clock.now().millisecondsSinceEpoch;
        room
          ..phase = 'COUNTDOWN'
          ..startsAtMs = now + 3000
          ..endsAtMs = now + 3000 + room.durationS * 1000;
        return (200, room.toJson(this));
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

class FakePlayer {
  FakePlayer(this.userId, this.robotId, this.colour, this.hp);

  final String userId;
  final String robotId;
  final String colour;
  int hp;
  int score = 0;
  bool alive = true;
}

class FakeRoom {
  FakeRoom(this.roomId, this.name, this.hostUserId);

  static const palette = ['#e53935', '#1e88e5', '#43a047', '#fdd835'];

  final String roomId;
  final String name;
  final String hostUserId;
  String phase = 'LOBBY';
  int maxPlayers = 4;
  int hpStart = 3;
  int ammoStart = 20;
  int durationS = 180;
  int? startsAtMs;
  int? endsAtMs;
  String? winnerUserId;
  final players = <FakePlayer>[];

  FakePlayer? playerOf(String userId) {
    for (final p in players) {
      if (p.userId == userId) return p;
    }
    return null;
  }

  FakePlayer addPlayer(String userId, String robotId) {
    final used = {for (final p in players) p.colour};
    final colour = palette.firstWhere((c) => !used.contains(c));
    final p = FakePlayer(userId, robotId, colour, hpStart);
    players.add(p);
    return p;
  }

  Map<String, dynamic> toJson(FakeApi api) => {
    'room_id': roomId,
    'name': name,
    'host_user_id': hostUserId,
    'phase': phase,
    'max_players': maxPlayers,
    'hp_start': hpStart,
    'ammo_start': ammoStart,
    'duration_s': durationS,
    'starts_at_ms': ?startsAtMs,
    'ends_at_ms': ?endsAtMs,
    if (phase == 'ENDED') 'winner_user_id': winnerUserId,
    'players': [
      for (final p in players)
        {
          'user_id': p.userId,
          'email': ?api.emailOf(p.userId),
          'robot_id': p.robotId,
          'colour': p.colour,
          'hp': p.hp,
          'score': p.score,
          'alive': p.alive,
        },
    ],
  };
}
