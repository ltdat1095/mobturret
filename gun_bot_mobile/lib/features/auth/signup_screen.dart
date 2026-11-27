import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:material_ui/material_ui.dart';

import 'auth_controller.dart';
import 'credentials_form.dart';

/// On success the user is logged in; the app root then swaps to the
/// dashboard and pops this route.
class SignupScreen extends ConsumerWidget {
  const SignupScreen({super.key});

  @override
  Widget build(BuildContext context, WidgetRef ref) => Scaffold(
    appBar: AppBar(title: const Text('Create account')),
    body: Center(
      child: SingleChildScrollView(
        padding: const EdgeInsets.all(24),
        child: ConstrainedBox(
          constraints: const BoxConstraints(maxWidth: 400),
          child: CredentialsForm(
            submitLabel: 'Sign up',
            onSubmit: ref.read(authProvider.notifier).signup,
          ),
        ),
      ),
    ),
  );
}
