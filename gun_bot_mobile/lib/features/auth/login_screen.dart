import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:material_ui/material_ui.dart';

import '../../core/config.dart';
import 'auth_controller.dart';
import 'credentials_form.dart';
import 'signup_screen.dart';

class LoginScreen extends ConsumerWidget {
  const LoginScreen({super.key});

  @override
  Widget build(BuildContext context, WidgetRef ref) {
    final expired =
        ref.watch(authProvider).valueOrNull?.sessionExpired ?? false;
    return Scaffold(
      appBar: AppBar(title: const Text('MobTurret — Log in')),
      body: Center(
        child: SingleChildScrollView(
          padding: const EdgeInsets.all(24),
          child: ConstrainedBox(
            constraints: const BoxConstraints(maxWidth: 400),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                if (expired) ...[
                  const Text('Your session has expired. Please log in again.'),
                  const SizedBox(height: 16),
                ],
                CredentialsForm(
                  submitLabel: 'Log in',
                  onSubmit: ref.read(authProvider.notifier).login,
                ),
                const SizedBox(height: 12),
                TextButton(
                  onPressed: () => Navigator.of(context).push(
                    MaterialPageRoute<void>(
                      builder: (_) => const SignupScreen(),
                    ),
                  ),
                  child: const Text('No account? Sign up'),
                ),
                const SizedBox(height: 24),
                Text(
                  'Server: ${ref.watch(baseUrlProvider)}',
                  textAlign: TextAlign.center,
                  style: Theme.of(context).textTheme.bodySmall,
                ),
              ],
            ),
          ),
        ),
      ),
    );
  }
}
