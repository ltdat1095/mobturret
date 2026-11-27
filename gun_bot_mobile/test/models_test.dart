import 'dart:io';

import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:mobturret/features/auth/auth_controller.dart';
import 'package:mobturret/features/dashboard/models.dart';
import 'package:mobturret/features/dashboard/turrets_api.dart';

import 'support/harness.dart';

void main() {
  late FakeApi fake;
  late ProviderContainer c;
  late FakeRobot robot;

  setUp(() async {
    resetSecureStorage();
    fake = FakeApi();
    robot = fake.provision(robotA, claimA);
    c = ProviderContainer(overrides: fakeApiOverrides(fake));
    await c.read(authProvider.future);
    await c.read(authProvider.notifier).signup('a@example.com', 'password1');
    await c.read(turretsApiProvider).claim(robotA, claimA);
  });
  tearDown(() => c.dispose());

  Future<Turret> fetch() => c.read(turretsApiProvider).get(robotA);

  test(
    'every valid desired/reported/telemetry fixture parses inside a Turret',
    () async {
      final dir = Directory('../contracts/mqtt/examples/valid');
      final names = dir.listSync().map((f) => f.uri.pathSegments.last).toList();
      final desired = names
          .where((n) => n.startsWith('state-desired.'))
          .toList();
      final reported = names
          .where((n) => n.startsWith('state-reported'))
          .toList();
      final telemetry = names.where((n) => n.startsWith('telemetry')).toList();
      expect(desired, hasLength(greaterThanOrEqualTo(3)));
      expect(reported, hasLength(greaterThanOrEqualTo(2)));
      expect(telemetry, isNotEmpty);

      for (final d in desired) {
        for (final r in [null, ...reported]) {
          for (final t in [null, ...telemetry]) {
            robot.desired = contractFixture(d);
            robot.reported = r == null ? null : contractFixture(r);
            robot.telemetry = t == null ? null : contractFixture(t);
            final turret = await fetch();
            expect(turret.desired.version, robot.desired['version'], reason: d);
            expect(turret.desired.mode.wire, robot.desired['mode'], reason: d);
            expect(turret.reported == null, r == null, reason: '$r');
            expect(turret.lastTelemetry == null, t == null, reason: '$t');
          }
        }
      }
    },
  );

  test('fixture values map to typed fields', () async {
    robot.desired = contractFixture('state-desired.standalone.json');
    robot.reported = contractFixture('state-reported.faults.json');
    robot.telemetry = contractFixture('telemetry.json');
    final t = await fetch();

    expect(t.online, isTrue);
    expect(t.desired.version, 7);
    expect(t.desired.mode, Mode.manual);
    expect(t.desired.armed, isFalse);

    final r = t.reported!;
    expect(r.versionApplied, 7);
    expect(r.mode, Mode.safe);
    expect(r.controller, startsWith('user:'));
    expect(r.firmwareVersion, 'robot_sim-0.1.0');
    expect(r.errors.map((e) => e.code), ['BATTERY_LOW', 'DESIRED_REJECTED']);
    expect(r.errors.first.detail, '10500 mV');

    final tel = t.lastTelemetry!;
    expect(tel.yawCdeg, -1250);
    expect(tel.pitchCdeg, 300);
    expect(tel.battMv, 12340);
    expect(tel.tempC, 38);
    expect(tel.faultFlags, 0);
    expect(tel.servos.map((s) => (s.id, s.pos)), [(1, 2048), (2, 1980)]);
    expect(tel.servos[0].load, 12);
    expect(tel.servos[1].load, isNull);
  });

  test('state-reported.json: null ammo and optional fields', () async {
    robot.reported = contractFixture('state-reported.json');
    final r = (await fetch()).reported!;
    expect(r.ammoLeft, isNull);
    expect(r.cooldownRemainingMs, 0);
    expect(r.errors, isEmpty);
  });

  test('unknown fields are ignored at every level', () async {
    robot.desired = {
      ...contractFixture('state-desired.arena.json'),
      'future_field': {'x': 1},
    };
    robot.reported = {
      ...contractFixture('state-reported.faults.json'),
      'new_thing': 42,
      'errors': [
        {'code': 'BATTERY_LOW', 'detail': 'x', 'severity': 'WARN'},
      ],
    };
    final tel = contractFixture('telemetry.json');
    robot.telemetry = {
      ...tel,
      'humidity': 3,
      'servos': [
        {'id': 1, 'pos': 10, 'voltage_mv': 7400},
      ],
    };
    final t = Turret.fromJson({...robot.toTurret(), 'something_new': true});
    expect(t.desired.version, 42);
    expect(t.reported!.errors.single.code, 'BATTERY_LOW');
    expect(t.lastTelemetry!.servos.single.pos, 10);

    final s = TurretSummary.fromJson({...robot.toSummary(), 'extra': 'x'});
    expect(s.robotId, robotA);
  });

  test('TurretSummary from GET /turrets', () async {
    robot.reported = contractFixture('state-reported.json');
    robot.telemetry = contractFixture('telemetry.json');
    robot.status = 'OFFLINE';
    final list = await c.read(turretsApiProvider).list();
    expect(list.single.robotId, robotA);
    expect(list.single.online, isFalse);
    expect(list.single.mode, Mode.manual);
    expect(list.single.battMv, 12340);
  });
}
