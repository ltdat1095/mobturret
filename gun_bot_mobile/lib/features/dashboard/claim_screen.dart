import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:material_ui/material_ui.dart';

import '../../core/api_error.dart';
import 'claim_code.dart';
import 'qr_scan_screen.dart';
import 'robot_detail_screen.dart';
import 'turrets_api.dart';

/// Claim a provisioned robot: scan its QR or type robot_id + claim code.
class ClaimScreen extends ConsumerStatefulWidget {
  const ClaimScreen({super.key});

  @override
  ConsumerState<ClaimScreen> createState() => _ClaimScreenState();
}

class _ClaimScreenState extends ConsumerState<ClaimScreen> {
  final _formKey = GlobalKey<FormState>();
  final _robotId = TextEditingController();
  final _claimCode = TextEditingController();
  bool _busy = false;
  String? _error;

  @override
  void dispose() {
    _robotId.dispose();
    _claimCode.dispose();
    super.dispose();
  }

  Future<void> _scan() async {
    final code = await Navigator.of(
      context,
    ).push<ClaimCode>(MaterialPageRoute(builder: (_) => const QrScanScreen()));
    if (code == null || !mounted) return;
    _robotId.text = code.robotId;
    _claimCode.text = code.claimCode;
    await _submit();
  }

  Future<void> _submit() async {
    if (!_formKey.currentState!.validate()) return;
    setState(() {
      _busy = true;
      _error = null;
    });
    try {
      final turret = await ref
          .read(turretsApiProvider)
          .claim(_robotId.text.trim(), _claimCode.text.trim());
      if (!mounted) return;
      Navigator.of(context).pushReplacement(
        MaterialPageRoute<void>(
          builder: (_) => RobotDetailScreen(robotId: turret.robotId),
        ),
      );
    } catch (e) {
      if (mounted) setState(() => _error = errorMessage(e));
    } finally {
      if (mounted) setState(() => _busy = false);
    }
  }

  @override
  Widget build(BuildContext context) => Scaffold(
    appBar: AppBar(title: const Text('Claim robot')),
    body: Center(
      child: SingleChildScrollView(
        padding: const EdgeInsets.all(24),
        child: ConstrainedBox(
          constraints: const BoxConstraints(maxWidth: 480),
          child: Form(
            key: _formKey,
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                if (qrScanSupported) ...[
                  FilledButton.icon(
                    onPressed: _busy ? null : _scan,
                    icon: const Icon(Icons.qr_code_scanner),
                    label: const Text('Scan QR code'),
                  ),
                  const SizedBox(height: 24),
                  const Text('Or enter the code printed on the robot:'),
                ] else
                  const Text('Enter the code printed on the robot:'),
                const SizedBox(height: 12),
                TextFormField(
                  key: const Key('robot_id'),
                  controller: _robotId,
                  decoration: const InputDecoration(labelText: 'Robot ID'),
                  validator: validateRobotId,
                ),
                const SizedBox(height: 12),
                TextFormField(
                  key: const Key('claim_code'),
                  controller: _claimCode,
                  decoration: const InputDecoration(labelText: 'Claim code'),
                  validator: validateClaimCode,
                  onFieldSubmitted: (_) => _busy ? null : _submit(),
                ),
                const SizedBox(height: 20),
                if (_error != null) ...[
                  Text(
                    _error!,
                    style: TextStyle(
                      color: Theme.of(context).colorScheme.error,
                    ),
                  ),
                  const SizedBox(height: 12),
                ],
                FilledButton(
                  key: const Key('claim-submit'),
                  onPressed: _busy ? null : _submit,
                  child: const Text('Claim'),
                ),
              ],
            ),
          ),
        ),
      ),
    ),
  );
}
