// Hand-written from contracts/http/openapi.yaml (`Room`, Phase 6 draft) and
// contracts/arena/common.schema.json (`match_phase`). Consumers are
// tolerant: unknown fields are ignored, missing optional fields default.

import 'package:material_ui/material_ui.dart';

/// Match lifecycle (ARENA.md §4). The REST `Room` uses LOBBY / COUNTDOWN /
/// LIVE / ENDED; the robot's `status.match_phase` may also carry
/// READY_CHECK and PAUSED.
enum MatchPhase {
  lobby('LOBBY'),
  readyCheck('READY_CHECK'),
  countdown('COUNTDOWN'),
  live('LIVE'),
  paused('PAUSED'),
  ended('ENDED');

  const MatchPhase(this.wire);
  final String wire;

  /// null for null / unknown values (tolerant consumer).
  static MatchPhase? tryParse(Object? value) {
    for (final p in values) {
      if (p.wire == value) return p;
    }
    return null;
  }

  /// A match is running (the robot enforces match rules).
  bool get inPlay => this == countdown || this == live || this == paused;
}

int _int(Object? v, int fallback) => v is num ? v.toInt() : fallback;
int? _intOrNull(Object? v) => v is num ? v.toInt() : null;

/// `#rrggbb` → [Color]; null when absent or malformed.
Color? parseColour(Object? v) {
  if (v is! String || !RegExp(r'^#[0-9a-fA-F]{6}$').hasMatch(v)) return null;
  return Color(0xff000000 | int.parse(v.substring(1), radix: 16));
}

class RoomPlayer {
  const RoomPlayer({
    required this.userId,
    required this.robotId,
    required this.hp,
    required this.score,
    required this.alive,
    this.email,
    this.colour,
  });

  factory RoomPlayer.fromJson(Map<String, dynamic> json) => RoomPlayer(
    userId: json['user_id'] as String,
    robotId: json['robot_id'] as String,
    email: json['email'] as String?,
    colour: parseColour(json['colour']),
    hp: _int(json['hp'], 0),
    score: _int(json['score'], 0),
    alive: json['alive'] as bool? ?? true,
  );

  final String userId;
  final String robotId;
  final String? email;
  final Color? colour;
  final int hp;

  /// Hits landed.
  final int score;
  final bool alive;

  /// Email if the server shares it, else a short user id.
  String get displayName =>
      email ??
      (userId.length > 8 ? 'player ${userId.substring(0, 8)}' : userId);
}

class Room {
  const Room({
    required this.roomId,
    required this.name,
    required this.hostUserId,
    required this.phase,
    required this.maxPlayers,
    required this.hpStart,
    required this.ammoStart,
    required this.durationS,
    required this.players,
    this.startsAtMs,
    this.endsAtMs,
    this.winnerUserId,
  });

  /// An unknown `phase` is a [FormatException] (a breaking contract
  /// change, like an unknown robot mode).
  factory Room.fromJson(Map<String, dynamic> json) => Room(
    roomId: json['room_id'] as String,
    name: json['name'] as String? ?? 'Room',
    hostUserId: json['host_user_id'] as String? ?? '',
    phase:
        MatchPhase.tryParse(json['phase']) ??
        (throw FormatException('unknown room phase: ${json['phase']}')),
    maxPlayers: _int(json['max_players'], 4),
    hpStart: _int(json['hp_start'], 3),
    ammoStart: _int(json['ammo_start'], 20),
    durationS: _int(json['duration_s'], 180),
    startsAtMs: _intOrNull(json['starts_at_ms']),
    endsAtMs: _intOrNull(json['ends_at_ms']),
    winnerUserId: json['winner_user_id'] as String?,
    players: [
      for (final p in json['players'] as List? ?? const [])
        RoomPlayer.fromJson(p as Map<String, dynamic>),
    ],
  );

  final String roomId;
  final String name;
  final String hostUserId;
  final MatchPhase phase;
  final int maxPlayers;
  final int hpStart;
  final int ammoStart;
  final int durationS;

  /// LIVE begins (set at start).
  final int? startsAtMs;

  /// LIVE ends at the latest.
  final int? endsAtMs;
  final String? winnerUserId;
  final List<RoomPlayer> players;

  bool get isFull => players.length >= maxPlayers;

  RoomPlayer? playerOf(String? userId) {
    for (final p in players) {
      if (p.userId == userId) return p;
    }
    return null;
  }

  RoomPlayer? playerWithRobot(String robotId) {
    for (final p in players) {
      if (p.robotId == robotId) return p;
    }
    return null;
  }

  /// Players by most hp, then most score (the winner rule of the contract).
  List<RoomPlayer> get ranking => [...players]
    ..sort((a, b) {
      final hp = b.hp.compareTo(a.hp);
      return hp != 0 ? hp : b.score.compareTo(a.score);
    });
}

/// `POST /rooms` body; defaults are the OpenAPI defaults.
class RoomSettings {
  const RoomSettings({
    this.name,
    this.maxPlayers = 4,
    this.hpStart = 3,
    this.ammoStart = 20,
    this.durationS = 180,
  });

  final String? name;
  final int maxPlayers;
  final int hpStart;
  final int ammoStart;
  final int durationS;

  Map<String, dynamic> toJson() => {
    if (name != null && name!.trim().isNotEmpty) 'name': name!.trim(),
    'max_players': maxPlayers,
    'hp_start': hpStart,
    'ammo_start': ammoStart,
    'duration_s': durationS,
  };
}

/// "2:05" from milliseconds (never negative).
String formatClock(int ms) {
  final s = (ms / 1000).ceil().clamp(0, 359999);
  return '${s ~/ 60}:${(s % 60).toString().padLeft(2, '0')}';
}
