import 'dart:async';
import 'dart:math' as math;

import 'package:clock/clock.dart';
import 'package:material_ui/material_ui.dart';

import '../play/room_models.dart';
import 'rtc_models.dart';

/// What the control screen knows about the match: the robot's `status`
/// (authoritative for what it enforces) first, the polled REST `Room`
/// (when the screen was opened from a room) as fallback and for timing.
class MatchInfo {
  const MatchInfo({
    this.phase,
    this.hp,
    this.hpMax,
    this.startsAtMs,
    this.endsAtMs,
    this.alive,
    this.pose,
  });

  factory MatchInfo.from(RobotStatus? status, Room? room, String robotId) {
    final me = room?.playerWithRobot(robotId);
    return MatchInfo(
      phase: status?.matchPhase ?? room?.phase,
      hp: status?.hp ?? me?.hp,
      hpMax: room?.hpStart,
      startsAtMs: room?.startsAtMs,
      endsAtMs: room?.endsAtMs,
      alive: me?.alive,
      pose: status?.pose,
    );
  }

  final MatchPhase? phase;
  final int? hp;
  final int? hpMax;
  final int? startsAtMs;
  final int? endsAtMs;
  final bool? alive;
  final Pose? pose;

  bool get inMatch => phase != null;

  /// Knocked out: hp 0 (robot or room), or the room says not alive.
  bool get isOut => hp == 0 || (alive == false && (phase?.inPlay ?? false));
}

/// Hearts for the remaining hp; empty hearts up to [max] when known.
class HpHearts extends StatelessWidget {
  const HpHearts({super.key, required this.hp, this.max});

  final int hp;
  final int? max;

  @override
  Widget build(BuildContext context) {
    final total = math.max(hp, max ?? hp).clamp(0, 10);
    return Semantics(
      label: 'HP $hp',
      child: Row(
        mainAxisSize: MainAxisSize.min,
        children: [
          for (var i = 0; i < total; i++)
            Icon(
              i < hp ? Icons.favorite : Icons.favorite_border,
              size: 18,
              color: Colors.redAccent,
            ),
          if (total == 0)
            const Icon(Icons.heart_broken, size: 18, color: Colors.redAccent),
        ],
      ),
    );
  }
}

/// Rebuilds every [period] (countdowns / match clock).
class Ticker extends StatefulWidget {
  const Ticker({
    super.key,
    this.period = const Duration(milliseconds: 200),
    required this.builder,
  });

  final Duration period;
  final Widget Function(BuildContext context, int nowMs) builder;

  @override
  State<Ticker> createState() => _TickerState();
}

class _TickerState extends State<Ticker> {
  late final Timer _timer;

  @override
  void initState() {
    super.initState();
    _timer = Timer.periodic(widget.period, (_) {
      if (mounted) setState(() {});
    });
  }

  @override
  void dispose() {
    _timer.cancel();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) =>
      widget.builder(context, clock.now().millisecondsSinceEpoch);
}

/// Big 3-2-1 until [startsAtMs]; "GET READY" when the start time is not
/// known (status only), "GO!" once it has passed.
class CountdownOverlay extends StatelessWidget {
  const CountdownOverlay({super.key, this.startsAtMs});

  final int? startsAtMs;

  @override
  Widget build(BuildContext context) => IgnorePointer(
    child: Center(
      child: Ticker(
        builder: (context, now) {
          final String text;
          if (startsAtMs == null) {
            text = 'GET READY';
          } else {
            final n = ((startsAtMs! - now) / 1000).ceil();
            text = n <= 0 ? 'GO!' : '$n';
          }
          return Text(
            text,
            key: const Key('countdown-text'),
            textAlign: TextAlign.center,
            style: TextStyle(
              color: Colors.white,
              fontSize: text.length <= 3 ? 120 : 56,
              fontWeight: FontWeight.w900,
              shadows: const [Shadow(blurRadius: 12, color: Colors.black)],
            ),
          );
        },
      ),
    ),
  );
}

/// Shown when the tank is knocked out (hp 0).
class OutOverlay extends StatelessWidget {
  const OutOverlay({super.key});

  @override
  Widget build(BuildContext context) => IgnorePointer(
    child: ColoredBox(
      color: Colors.black.withValues(alpha: 0.45),
      child: const Center(
        child: Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            Text(
              'OUT',
              style: TextStyle(
                color: Colors.redAccent,
                fontSize: 96,
                fontWeight: FontWeight.w900,
                shadows: [Shadow(blurRadius: 12, color: Colors.black)],
              ),
            ),
            Text(
              'Your tank has been knocked out.',
              style: TextStyle(color: Colors.white, fontSize: 16),
            ),
          ],
        ),
      ),
    ),
  );
}

/// Own pose on a square map of ±[halfExtentM] metres around the arena
/// centre (north up). The arena size is not in the contract yet, so the
/// extent is a display assumption; poses outside are pinned to the edge.
class Minimap extends StatelessWidget {
  const Minimap({
    super.key,
    required this.pose,
    this.size = 88,
    this.halfExtentM = 5,
  });

  final Pose pose;
  final double size;
  final double halfExtentM;

  @override
  Widget build(BuildContext context) => Semantics(
    label:
        'Position x ${pose.xM.toStringAsFixed(1)} m, '
        'z ${pose.zM.toStringAsFixed(1)} m',
    child: CustomPaint(
      size: Size.square(size),
      painter: _MinimapPainter(
        pose,
        halfExtentM,
        Theme.of(context).colorScheme.primary,
      ),
    ),
  );
}

class _MinimapPainter extends CustomPainter {
  _MinimapPainter(this.pose, this.halfExtentM, this.colour);

  final Pose pose;
  final double halfExtentM;
  final Color colour;

  @override
  void paint(Canvas canvas, Size size) {
    final r = Offset.zero & size;
    canvas.drawRRect(
      RRect.fromRectAndRadius(r, const Radius.circular(6)),
      Paint()..color = Colors.black54,
    );
    canvas.drawRRect(
      RRect.fromRectAndRadius(r.deflate(1), const Radius.circular(6)),
      Paint()
        ..color = Colors.white38
        ..style = PaintingStyle.stroke,
    );
    final c = r.center;
    final scale = (size.width / 2 - 6) / halfExtentM;
    final p = Offset(
      c.dx + pose.xM.clamp(-halfExtentM, halfExtentM) * scale,
      c.dy - pose.zM.clamp(-halfExtentM, halfExtentM) * scale,
    );
    final h = pose.headingCdeg / 100 * math.pi / 180;
    final dir = Offset(math.sin(h), -math.cos(h));
    canvas.drawLine(
      p,
      p + dir * 12,
      Paint()
        ..color = Colors.white
        ..strokeWidth = 2,
    );
    canvas.drawCircle(p, 5, Paint()..color = colour);
  }

  @override
  bool shouldRepaint(_MinimapPainter old) =>
      old.pose.xM != pose.xM ||
      old.pose.zM != pose.zM ||
      old.pose.headingCdeg != pose.headingCdeg ||
      old.colour != colour;
}

/// Health bar: one segment per hp point, green → amber → red as it drops.
class HpBar extends StatelessWidget {
  const HpBar({
    super.key,
    required this.hp,
    this.max,
    this.width = 120,
    this.height = 12,
    this.showLabel = true,
  });

  final int hp;
  final int? max;
  final double width;
  final double height;
  final bool showLabel;

  @override
  Widget build(BuildContext context) {
    final total = math.max(1, math.max(hp, max ?? hp));
    final frac = (hp / total).clamp(0.0, 1.0);
    final colour = frac > 0.6
        ? Colors.greenAccent.shade400
        : frac > 0.3
        ? Colors.amber
        : Colors.redAccent;
    return Semantics(
      label: 'HP $hp of $total',
      child: Row(
        mainAxisSize: MainAxisSize.min,
        children: [
          Icon(
            hp > 0 ? Icons.favorite : Icons.heart_broken,
            size: height + 4,
            color: Colors.redAccent,
          ),
          const SizedBox(width: 4),
          SizedBox(
            width: width,
            height: height,
            child: Row(
              // Segments have no child: stretch them to the bar height.
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                for (var i = 0; i < total; i++) ...[
                  if (i > 0) const SizedBox(width: 2),
                  Expanded(
                    child: DecoratedBox(
                      decoration: BoxDecoration(
                        color: i < hp ? colour : Colors.white12,
                        borderRadius: BorderRadius.circular(2),
                        border: Border.all(color: Colors.white30, width: 0.5),
                      ),
                    ),
                  ),
                ],
              ],
            ),
          ),
          if (showLabel) ...[
            const SizedBox(width: 6),
            Text(
              '$hp/$total',
              style: const TextStyle(
                color: Colors.white,
                fontWeight: FontWeight.bold,
              ),
            ),
          ],
        ],
      ),
    );
  }
}

/// Every player of the match: colour, name, health bar, hits (score).
class MatchScoreboard extends StatelessWidget {
  const MatchScoreboard({
    super.key,
    required this.room,
    required this.myRobotId,
  });

  final Room room;
  final String myRobotId;

  @override
  Widget build(BuildContext context) {
    return Container(
      padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 6),
      decoration: BoxDecoration(
        color: Colors.black54,
        borderRadius: BorderRadius.circular(8),
      ),
      child: DefaultTextStyle(
        style: const TextStyle(color: Colors.white, fontSize: 12),
        child: Column(
          mainAxisSize: MainAxisSize.min,
          crossAxisAlignment: CrossAxisAlignment.start,
          children: [
            Text(
              '${room.name} · ${room.phase.wire}',
              style: const TextStyle(
                color: Colors.amberAccent,
                fontWeight: FontWeight.bold,
              ),
            ),
            const SizedBox(height: 4),
            for (final p in room.ranking)
              Padding(
                key: Key('score-${p.robotId}'),
                padding: const EdgeInsets.symmetric(vertical: 2),
                child: Row(
                  mainAxisSize: MainAxisSize.min,
                  children: [
                    Container(
                      width: 10,
                      height: 10,
                      decoration: BoxDecoration(
                        color: p.colour ?? Colors.grey,
                        shape: BoxShape.circle,
                      ),
                    ),
                    const SizedBox(width: 6),
                    SizedBox(
                      width: 72,
                      child: Text(
                        p.robotId == myRobotId
                            ? 'You'
                            : (p.email?.split('@').first ?? 'Player'),
                        overflow: TextOverflow.ellipsis,
                        style: TextStyle(
                          fontWeight: p.robotId == myRobotId
                              ? FontWeight.bold
                              : FontWeight.normal,
                          decoration: p.alive
                              ? null
                              : TextDecoration.lineThrough,
                        ),
                      ),
                    ),
                    HpBar(
                      hp: p.hp,
                      max: room.hpStart,
                      width: 60,
                      height: 8,
                      showLabel: false,
                    ),
                    const SizedBox(width: 8),
                    const Icon(Icons.star, size: 14, color: Colors.amber),
                    Text(' ${p.score}'),
                  ],
                ),
              ),
          ],
        ),
      ),
    );
  }
}
