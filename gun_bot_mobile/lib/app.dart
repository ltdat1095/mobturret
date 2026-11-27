import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:material_ui/material_ui.dart';

import 'core/api_error.dart';
import 'features/auth/auth_controller.dart';
import 'features/auth/login_screen.dart';
import 'features/dashboard/dashboard_screen.dart';

class App extends ConsumerStatefulWidget {
  const App({super.key});

  @override
  ConsumerState<App> createState() => _AppState();
}

class _AppState extends ConsumerState<App> {
  final _navigatorKey = GlobalKey<NavigatorState>();

  @override
  Widget build(BuildContext context) {
    // Signing in or out swaps the home screen; drop any routes above it.
    ref.listen(authProvider.select((s) => s.valueOrNull?.isSignedIn), (
      prev,
      next,
    ) {
      if (prev != next) {
        _navigatorKey.currentState?.popUntil((r) => r.isFirst);
      }
    });
    final auth = ref.watch(authProvider);
    return MaterialApp(
      title: 'MobTurret',
      navigatorKey: _navigatorKey,
      theme: ThemeData(
        colorScheme: ColorScheme.fromSeed(seedColor: Colors.deepOrange),
      ),
      home: switch (auth) {
        AsyncData(:final value) when value.isSignedIn =>
          const DashboardScreen(),
        AsyncData() => const LoginScreen(),
        AsyncError(:final error) => Scaffold(
          body: Center(child: Text(errorMessage(error))),
        ),
        _ => const Scaffold(body: Center(child: CircularProgressIndicator())),
      },
    );
  }
}
