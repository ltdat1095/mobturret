import 'package:flutter/foundation.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';

/// `--dart-define=API_BASE_URL=http://192.168.1.10:8080` overrides the default.
const _apiBaseUrlDefine = String.fromEnvironment('API_BASE_URL');

/// Android emulator reaches the host's localhost at 10.0.2.2; everything
/// else (web, desktop, iOS simulator) uses localhost.
String defaultBaseUrl() {
  if (_apiBaseUrlDefine.isNotEmpty) return _apiBaseUrlDefine;
  if (!kIsWeb && defaultTargetPlatform == TargetPlatform.android) {
    return 'http://10.0.2.2:8080';
  }
  return 'http://localhost:8080';
}

final baseUrlProvider = Provider<String>((ref) => defaultBaseUrl());

/// Live-state refresh period while a robot screen is visible (design.md §3.5).
final pollIntervalProvider = Provider<Duration>(
  (ref) => const Duration(seconds: 1),
);
