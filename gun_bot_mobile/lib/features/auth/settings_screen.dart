import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:material_ui/material_ui.dart';

import '../../core/api_error.dart';
import '../../core/config.dart';
import 'auth_api.dart';
import 'auth_controller.dart';

class SettingsScreen extends ConsumerWidget {
  const SettingsScreen({super.key});

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final me = ref.watch(meProvider);
    return Scaffold(
      appBar: AppBar(title: const Text('Settings')),
      body: ListView(
        children: [
          ListTile(
            leading: const Icon(Icons.person),
            title: Text(
              me.when(
                data: (u) => u.email,
                loading: () => 'Loading…',
                error: (e, _) => errorMessage(e),
              ),
            ),
            subtitle: const Text('Account'),
          ),
          ListTile(
            leading: const Icon(Icons.dns),
            title: Text(ref.watch(baseUrlProvider)),
            subtitle: const Text('Server (--dart-define=API_BASE_URL)'),
          ),
          ListTile(
            key: const Key('logout'),
            leading: const Icon(Icons.logout),
            title: const Text('Log out'),
            onTap: () => ref.read(authProvider.notifier).logout(),
          ),
        ],
      ),
    );
  }
}
