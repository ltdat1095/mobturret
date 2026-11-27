import 'dart:async';

import 'package:material_ui/material_ui.dart';

/// Calls [onTick] every [interval] while this widget's route is the top
/// route and the app is in the foreground ("while a screen is visible").
class PeriodicRefresh extends StatefulWidget {
  const PeriodicRefresh({
    super.key,
    required this.interval,
    required this.onTick,
    required this.child,
  });

  final Duration interval;
  final VoidCallback onTick;
  final Widget child;

  @override
  State<PeriodicRefresh> createState() => _PeriodicRefreshState();
}

class _PeriodicRefreshState extends State<PeriodicRefresh> {
  Timer? _timer;

  @override
  void initState() {
    super.initState();
    _timer = Timer.periodic(widget.interval, (_) {
      if (!mounted) return;
      if (ModalRoute.of(context)?.isCurrent == false) return;
      final life = WidgetsBinding.instance.lifecycleState;
      if (life != null && life != AppLifecycleState.resumed) return;
      widget.onTick();
    });
  }

  @override
  void dispose() {
    _timer?.cancel();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) => widget.child;
}

class StatusDot extends StatelessWidget {
  const StatusDot({super.key, required this.online});

  final bool online;

  @override
  Widget build(BuildContext context) => Semantics(
    label: online ? 'ONLINE' : 'OFFLINE',
    child: Container(
      width: 12,
      height: 12,
      decoration: BoxDecoration(
        shape: BoxShape.circle,
        color: online ? Colors.green : Colors.grey,
      ),
    ),
  );
}

/// Full-page message with an optional action; scrollable so it works
/// inside a [RefreshIndicator].
class MessageView extends StatelessWidget {
  const MessageView({
    super.key,
    required this.icon,
    required this.message,
    this.actionLabel,
    this.onAction,
  });

  final IconData icon;
  final String message;
  final String? actionLabel;
  final VoidCallback? onAction;

  @override
  Widget build(BuildContext context) => LayoutBuilder(
    builder: (context, constraints) => SingleChildScrollView(
      physics: const AlwaysScrollableScrollPhysics(),
      child: ConstrainedBox(
        constraints: BoxConstraints(minHeight: constraints.maxHeight),
        child: Center(
          child: Padding(
            padding: const EdgeInsets.all(24),
            child: Column(
              mainAxisSize: MainAxisSize.min,
              children: [
                Icon(icon, size: 48),
                const SizedBox(height: 12),
                Text(message, textAlign: TextAlign.center),
                if (actionLabel != null) ...[
                  const SizedBox(height: 12),
                  FilledButton(onPressed: onAction, child: Text(actionLabel!)),
                ],
              ],
            ),
          ),
        ),
      ),
    ),
  );
}

/// "never", "5 s ago", "3 min ago", "2 h ago", "4 d ago".
String formatAgo(int? tsMs, DateTime now) {
  if (tsMs == null) return 'never';
  final d = now.difference(DateTime.fromMillisecondsSinceEpoch(tsMs));
  if (d.inSeconds < 1) return 'just now';
  if (d.inMinutes < 1) return '${d.inSeconds} s ago';
  if (d.inHours < 1) return '${d.inMinutes} min ago';
  if (d.inDays < 1) return '${d.inHours} h ago';
  return '${d.inDays} d ago';
}

String formatVolts(int mv) => '${(mv / 1000).toStringAsFixed(2)} V';

/// Centi-degrees → degrees.
String formatDegrees(int cdeg) => '${(cdeg / 100).toStringAsFixed(2)}°';
