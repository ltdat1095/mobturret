import 'package:dio/dio.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

import '../../core/api_client.dart';
import '../../core/api_error.dart';
import 'rtc_models.dart';

/// Real-time session endpoints (contracts/http/openapi.yaml, Phase 3 draft).
class RtcApi {
  RtcApi(this._dio);

  final Dio _dio;

  /// Takes the controller lease and returns signaling + ICE servers.
  /// 409 `ROBOT_OFFLINE` / `LEASE_HELD` surface as [ApiException].
  Future<RtcSession> startSession(String robotId) => apiCall(() async {
    final res = await _dio.post<Map<String, dynamic>>(
      '/turrets/$robotId/rtc-session',
      data: <String, dynamic>{},
    );
    return RtcSession.fromJson(res.data!);
  });

  Future<LeaseGrant> renewLease(String robotId, String sessionId) =>
      apiCall(() async {
        final res = await _dio.post<Map<String, dynamic>>(
          '/turrets/$robotId/lease',
          data: {'session_id': sessionId},
        );
        return LeaseGrant.fromJson(res.data!);
      });

  Future<void> releaseLease(String robotId, String sessionId) =>
      apiCall(() async {
        await _dio.delete<void>(
          '/turrets/$robotId/lease',
          queryParameters: {'session_id': sessionId},
        );
      });
}

final rtcApiProvider = Provider<RtcApi>(
  (ref) => RtcApi(ref.watch(dioProvider)),
);
