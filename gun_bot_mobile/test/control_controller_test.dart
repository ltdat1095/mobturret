// ControlController against the FakeApi (rtc-session / lease routes) and a
// FakeLink playing the robot, on a fake clock.
import 'package:fake_async/fake_async.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:mobturret/features/auth/auth_controller.dart';
import 'package:mobturret/features/control/control_controller.dart';
import 'package:mobturret/features/control/robot_link.dart';
import 'package:mobturret/features/control/rtc_models.dart';

import 'support/fake_link.dart';
import 'support/harness.dart';

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();

  late FakeApi fake;
  late List<FakeLink> links;
  late ProviderContainer c;
  late ProviderSubscription<ControlState> listener;

  /// Restores the session first (the auth interceptor needs the token),
  /// then opens the control session.
  void startControl(FakeAsync async) {
    links = [];
    c = ProviderContainer(
      overrides: [...fakeApiOverrides(fake), fakeLinkOverride(links)],
    );
    c.read(authProvider);
    async.elapse(const Duration(milliseconds: 1));
    listener = c.listen(controlProvider(robotA), (_, _) {});
    async.elapse(const Duration(milliseconds: 10));
  }

  void setUpWorld(FakeAsync async) {
    fake = FakeApi();
    signIn(fake);
    fake.provision(robotA, claimA).ownerId = testUserId;
    startControl(async);
  }

  ControlState state() => c.read(controlProvider(robotA));
  ControlController ctl() => c.read(controlProvider(robotA).notifier);

  test('lease first on `fire`, then 20 Hz aim carrying the stick', () {
    fakeAsync((async) {
      setUpWorld(async);
      expect(fake.requests, contains('POST /turrets/$robotA/rtc-session'));
      expect(state().phase, ControlPhase.connecting);
      final link = links.single;
      expect(link.opened, isTrue);
      expect(link.session.signaling.type, SignalingType.relay);

      link.connect();
      expect(state().phase, ControlPhase.live);
      expect(link.sent.first.$1, RtcChannel.fire);
      expect(link.sent.first.$2, {
        'v': 1,
        'type': 'lease',
        'lease': 'lease-$robotA-1',
      });
      expect(state().hasControl, isFalse);
      link.ackLease();
      expect(state().hasControl, isTrue);

      async.elapse(const Duration(milliseconds: 500));
      final idle = link.sentOfType('aim').toList();
      expect(idle.length, 10); // 20 Hz
      expect(
        idle.every(
          (m) =>
              m['yaw'] == 0 &&
              m['pitch'] == 0 &&
              m['throttle'] == 0 &&
              m['turn'] == 0,
        ),
        isTrue,
      );
      expect([for (final m in idle) m['seq']], List.generate(10, (i) => i + 1));
      expect(
        link.sent.where((e) => e.$2['type'] == 'aim').map((e) => e.$1),
        everyElement(RtcChannel.control),
      );

      ctl().setAim(0.5, -2); // clamped
      async.elapse(const Duration(milliseconds: 50));
      final last = link.sentOfType('aim').last;
      expect(last['yaw'], 0.5);
      expect(last['pitch'], -1.0);
      expect((last['throttle'], last['turn']), (0, 0));

      // Drive rides on the same 20 Hz message, independent of aim.
      ctl().setDrive(0.75, -3); // clamped
      async.elapse(const Duration(milliseconds: 50));
      final drive = link.sentOfType('aim').last;
      expect(
        (drive['yaw'], drive['pitch'], drive['throttle'], drive['turn']),
        (0.5, -1.0, 0.75, -1.0),
      );
      ctl().setDrive(0, 0);
      async.elapse(const Duration(milliseconds: 50));
      expect(link.sentOfType('aim').last['throttle'], 0);
      c.dispose();
    });
  });

  test('renews the lease every 2 s and forwards it to the robot', () {
    fakeAsync((async) {
      setUpWorld(async);
      final link = links.single..connect();
      async.elapse(const Duration(seconds: 2, milliseconds: 10));
      expect(fake.requests, contains('POST /turrets/$robotA/lease'));
      expect(link.sentOfType('lease').map((m) => m['lease']), [
        'lease-$robotA-1',
        'lease-$robotA-2',
      ]);
      expect(state().leaseExpMs, 1795737600000 + 2 * 5000);
      c.dispose();
    });
  });

  test('renewal refused (LEASE_HELD) ends the session and closes the link', () {
    fakeAsync((async) {
      setUpWorld(async);
      final link = links.single..connect();
      fake.robots[robotA]!.leaseHolder = 'someone-else';
      async.elapse(const Duration(seconds: 2, milliseconds: 10));
      expect(state().phase, ControlPhase.ended);
      expect(state().endReason, 'Control was taken over or revoked.');
      expect(link.closed, isTrue);
      // Final neutral aim before closing.
      final aim = link.sentOfType('aim').last;
      expect(
        (aim['yaw'], aim['pitch'], aim['throttle'], aim['turn']),
        (0, 0, 0, 0),
      );
      c.dispose();
    });
  });

  test('robot offline / lease held at start → ended, no link', () {
    fakeAsync((async) {
      fake = FakeApi();
      signIn(fake);
      fake.provision(robotA, claimA)
        ..ownerId = testUserId
        ..status = 'OFFLINE';
      startControl(async);
      expect(state().phase, ControlPhase.ended);
      expect(state().endReason, 'The robot is offline.');
      expect(links, isEmpty);

      fake.robots[robotA]!
        ..status = 'ONLINE'
        ..leaseHolder = 'someone-else';
      c.invalidate(controlProvider(robotA)); // Reconnect
      async.elapse(const Duration(milliseconds: 10));
      expect(state().endReason, 'Someone else is controlling this robot.');
      c.dispose();
    });
  });

  test('fire: one request in flight, result clears it, timeout too', () {
    fakeAsync((async) {
      setUpWorld(async);
      final link = links.single..connect();
      link.ackLease();
      ctl().fire();
      ctl().fire(); // ignored while pending
      expect(link.sentOfType('fire').length, 1);
      final f = link.sentOfType('fire').single;
      expect(f['seq'], 1);
      expect(state().pendingFireSeq, 1);
      expect(
        link.sent.firstWhere((e) => e.$2['type'] == 'fire').$1,
        RtcChannel.fire,
      );

      link.robotSays(RtcChannel.fire, {
        'v': 1,
        'type': 'fire_result',
        'seq': 1,
        'result': 'REFUSED',
        'refuse_reason': 'COOLDOWN',
      });
      expect(state().pendingFireSeq, isNull);
      expect(state().lastFire!.refuseReason, 'COOLDOWN');

      ctl().fire();
      expect(state().pendingFireSeq, 2);
      async.elapse(const Duration(seconds: 2));
      expect(state().pendingFireSeq, isNull);
      expect(state().fireTimedOut, isTrue);
      c.dispose();
    });
  });

  test('link failure ends the session; dispose releases the lease', () {
    fakeAsync((async) {
      setUpWorld(async);
      final link = links.single..connect();
      link.emit(const LinkStateChanged(LinkState.failed, 'ICE failed'));
      expect(state().phase, ControlPhase.ended);
      expect(state().endReason, 'Connection lost: ICE failed');
      async.elapse(const Duration(milliseconds: 10));
      expect(fake.requests, contains('DELETE /turrets/$robotA/lease'));
      expect(fake.robots[robotA]!.leaseHolder, isNull);
      c.dispose();
    });
  });

  test('leaving the screen (autoDispose) closes the link and releases', () {
    fakeAsync((async) {
      setUpWorld(async);
      final link = links.single..connect();
      listener.close();
      async.elapse(const Duration(milliseconds: 10));
      expect(link.closed, isTrue);
      expect(fake.requests.last, 'DELETE /turrets/$robotA/lease');
      expect(fake.robots[robotA]!.leaseHolder, isNull);
      c.dispose();
    });
  });
}
