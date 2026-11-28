import 'dart:math' as math;

import 'package:material_ui/material_ui.dart';

/// Dual-axis virtual joystick. Reports the knob position normalised to the
/// unit circle: x -1 (left) … +1 (right), y -1 (down) … +1 (up). Springs
/// back to (0, 0) on release. Small offsets inside [deadZone] report 0.
class Joystick extends StatefulWidget {
  const Joystick({
    super.key,
    required this.onChanged,
    this.size = 180,
    this.deadZone = 0.08,
    this.enabled = true,
  });

  final void Function(double x, double y) onChanged;
  final double size;
  final double deadZone;
  final bool enabled;

  @override
  State<Joystick> createState() => _JoystickState();
}

class _JoystickState extends State<Joystick> {
  Offset _knob = Offset.zero; // in unit-circle coordinates, y down

  double get _radius => widget.size / 2;

  void _update(Offset local) {
    if (!widget.enabled) return;
    var v = (local - Offset(_radius, _radius)) / _radius;
    if (v.distance > 1) v = v / v.distance;
    setState(() => _knob = v);
    final dz = v.distance < widget.deadZone;
    widget.onChanged(dz ? 0 : v.dx, dz ? 0 : -v.dy);
  }

  void _release() {
    setState(() => _knob = Offset.zero);
    widget.onChanged(0, 0);
  }

  @override
  void didUpdateWidget(Joystick old) {
    super.didUpdateWidget(old);
    if (old.enabled && !widget.enabled && _knob != Offset.zero) _release();
  }

  @override
  Widget build(BuildContext context) {
    final scheme = Theme.of(context).colorScheme;
    final knobSize = widget.size * 0.38;
    final travel = _radius - knobSize / 2;
    return Semantics(
      label: 'Aim joystick',
      child: GestureDetector(
        onPanStart: (d) => _update(d.localPosition),
        onPanUpdate: (d) => _update(d.localPosition),
        onPanEnd: (_) => _release(),
        onPanCancel: _release,
        child: Opacity(
          opacity: widget.enabled ? 1 : 0.4,
          child: Container(
            width: widget.size,
            height: widget.size,
            decoration: BoxDecoration(
              shape: BoxShape.circle,
              color: Colors.black.withValues(alpha: 0.35),
              border: Border.all(color: Colors.white54, width: 2),
            ),
            child: Center(
              child: Transform.translate(
                offset: _knob * travel,
                child: Container(
                  width: knobSize,
                  height: knobSize,
                  decoration: BoxDecoration(
                    shape: BoxShape.circle,
                    color: scheme.primary.withValues(alpha: 0.85),
                  ),
                ),
              ),
            ),
          ),
        ),
      ),
    );
  }
}

/// Response curve: finer control near the centre, full speed at the edge.
double aimCurve(double v) => v.sign * math.pow(v.abs(), 1.6).toDouble();
