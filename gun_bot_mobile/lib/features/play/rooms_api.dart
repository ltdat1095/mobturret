import 'package:dio/dio.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

import '../../core/api_client.dart';
import '../../core/api_error.dart';
import 'room_models.dart';

/// Arena rooms (contracts/http/openapi.yaml `/rooms`, Phase 6 draft).
/// 409 codes ROOM_FULL / ROOM_NOT_JOINABLE / ROBOT_BUSY / ROBOT_OFFLINE /
/// NOT_HOST / NOT_ENOUGH_PLAYERS surface as [ApiException].
class RoomsApi {
  RoomsApi(this._dio);

  final Dio _dio;

  /// A 404 here is about the room, not a robot.
  Future<T> _call<T>(Future<T> Function() call) =>
      apiCall(call, notFound: 'Room');

  Future<List<Room>> list() => _call(() async {
    final res = await _dio.get<Map<String, dynamic>>('/rooms');
    return [
      for (final item in res.data!['items'] as List)
        Room.fromJson(item as Map<String, dynamic>),
    ];
  });

  Future<Room> get(String roomId) => _call(() async {
    final res = await _dio.get<Map<String, dynamic>>('/rooms/$roomId');
    return Room.fromJson(res.data!);
  });

  /// The caller becomes the host (not yet a player).
  Future<Room> create(RoomSettings settings) => _call(() async {
    final res = await _dio.post<Map<String, dynamic>>(
      '/rooms',
      data: settings.toJson(),
    );
    return Room.fromJson(res.data!);
  });

  /// LOBBY only; [robotId] must be one of the caller's ONLINE robots.
  Future<Room> join(String roomId, String robotId) => _call(() async {
    final res = await _dio.post<Map<String, dynamic>>(
      '/rooms/$roomId/join',
      data: {'robot_id': robotId},
    );
    return Room.fromJson(res.data!);
  });

  /// In LIVE this forfeits (the robot is out).
  Future<Room> leave(String roomId) => _call(() async {
    final res = await _dio.post<Map<String, dynamic>>(
      '/rooms/$roomId/leave',
      data: <String, dynamic>{},
    );
    return Room.fromJson(res.data!);
  });

  /// Host only, ≥ 2 players: COUNTDOWN (3 s) → LIVE.
  Future<Room> start(String roomId) => _call(() async {
    final res = await _dio.post<Map<String, dynamic>>(
      '/rooms/$roomId/start',
      data: <String, dynamic>{},
    );
    return Room.fromJson(res.data!);
  });
}

final roomsApiProvider = Provider<RoomsApi>(
  (ref) => RoomsApi(ref.watch(dioProvider)),
);

final roomListProvider = FutureProvider.autoDispose<List<Room>>(
  (ref) => ref.watch(roomsApiProvider).list(),
);

final roomProvider = FutureProvider.autoDispose.family<Room, String>(
  (ref, roomId) => ref.watch(roomsApiProvider).get(roomId),
);
