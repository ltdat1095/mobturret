import 'package:dio/dio.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

import '../../core/api_client.dart';
import '../../core/api_error.dart';
import 'models.dart';

class TurretsApi {
  TurretsApi(this._dio);

  final Dio _dio;

  Future<List<TurretSummary>> list() => apiCall(() async {
    final res = await _dio.get<Map<String, dynamic>>('/turrets');
    return [
      for (final item in res.data!['items'] as List)
        TurretSummary.fromJson(item as Map<String, dynamic>),
    ];
  });

  Future<Turret> get(String robotId) => apiCall(() async {
    final res = await _dio.get<Map<String, dynamic>>('/turrets/$robotId');
    return Turret.fromJson(res.data!);
  });

  Future<Turret> claim(String robotId, String claimCode) => apiCall(() async {
    final res = await _dio.post<Map<String, dynamic>>(
      '/turrets/claim',
      data: {'robot_id': robotId, 'claim_code': claimCode},
    );
    return Turret.fromJson(res.data!);
  });

  /// `PATCH /turrets/{id}/desired {mode}` → 202; returns the new desired
  /// `version`. The change is applied once `reported.version_applied`
  /// reaches it.
  Future<int> setMode(String robotId, Mode mode) => apiCall(() async {
    final res = await _dio.patch<Map<String, dynamic>>(
      '/turrets/$robotId/desired',
      data: {'mode': mode.wire},
    );
    return res.data!['version'] as int;
  });

  /// `PATCH /turrets/{id}/desired {armed}` → new desired `version`.
  Future<int> setArmed(String robotId, bool armed) => apiCall(() async {
    final res = await _dio.patch<Map<String, dynamic>>(
      '/turrets/$robotId/desired',
      data: {'armed': armed},
    );
    return res.data!['version'] as int;
  });
}

final turretsApiProvider = Provider<TurretsApi>(
  (ref) => TurretsApi(ref.watch(dioProvider)),
);

final turretListProvider = FutureProvider.autoDispose<List<TurretSummary>>(
  (ref) => ref.watch(turretsApiProvider).list(),
);

final turretProvider = FutureProvider.autoDispose.family<Turret, String>(
  (ref, robotId) => ref.watch(turretsApiProvider).get(robotId),
);
