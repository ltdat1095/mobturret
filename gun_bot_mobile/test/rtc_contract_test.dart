// The app's RTC models against contracts/rtc/examples and the OpenAPI
// RtcSession shape.
import 'dart:convert';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:mobturret/features/control/rtc_models.dart';
import 'package:mobturret/features/dashboard/models.dart';

Map<String, dynamic> rtcFixture(String name) =>
    jsonDecode(File('../contracts/rtc/examples/valid/$name').readAsStringSync())
        as Map<String, dynamic>;

void main() {
  test('every valid robot → app data-channel fixture parses', () {
    final status = RobotMessage.fromJson(
      rtcFixture('dc-control.status.json'),
    ) as RobotStatus;
    expect(status.mode, Mode.manual);
    expect(status.armed, isTrue);
    expect(status.yawCdeg, 1250);
    expect(status.ammoLeft, 11);
    expect(status.leaseExpMs, 1795737605000);

    final ack =
        RobotMessage.fromJson(rtcFixture('dc-fire.lease-ack.json')) as LeaseAck;
    expect(ack.ok, isTrue);
    final nack = RobotMessage.fromJson(
      rtcFixture('dc-fire.lease-ack-rejected.json'),
    ) as LeaseAck;
    expect((nack.ok, nack.reason), (false, 'BAD_SIGNATURE'));

    final fired =
        RobotMessage.fromJson(rtcFixture('dc-fire.fired.json')) as FireResult;
    expect((fired.fired, fired.seq, fired.ammoLeft), (true, 3, 10));
    final refused =
        RobotMessage.fromJson(rtcFixture('dc-fire.refused.json')) as FireResult;
    expect((refused.fired, refused.refuseReason), (false, 'COOLDOWN'));
  });

  test('app → robot messages match the fixtures key for key', () {
    expect(
      aimMessage(seq: 42, tsMs: 1795737600123, yaw: 0.35, pitch: -1),
      rtcFixture('dc-control.aim.json'),
    );
    expect(
      fireMessage(seq: 3, tsMs: 1795737600300),
      rtcFixture('dc-fire.fire.json'),
    );
    expect(
      leaseMessage(rtcFixture('dc-fire.lease.json')['lease'] as String),
      rtcFixture('dc-fire.lease.json'),
    );
    // Clamped into the schema range.
    expect(aimMessage(seq: 1, tsMs: 0, yaw: 3, pitch: -3)['yaw'], 1.0);
  });

  test('signal fixtures round-trip through the canonical model', () {
    for (final name in [
      'signal.hello.json',
      'signal.offer.json',
      'signal.answer.json',
      'signal.candidate.json',
      'signal.bye.json',
    ]) {
      final json = rtcFixture(name);
      expect(SignalMessage.fromJson(json)!.toJson(), json, reason: name);
    }
  });

  test('unknown robot message types are skipped (tolerant consumer)', () {
    expect(RobotMessage.fromJson({'v': 1, 'type': 'telemetry_burst'}), isNull);
  });

  test('RtcSession parses the OpenAPI shape', () {
    final s = RtcSession.fromJson({
      'robot_id': '3f2b8c1e-9a4d-4c6b-8e2f-1a2b3c4d5e6f',
      'session_id': '00000000-0000-4000-8000-000000000009',
      'lease': 'a.b.c',
      'lease_exp_ms': 1795737605000,
      'signaling': {
        'type': 'kvs',
        'url': 'wss://v-1234.kinesisvideo.ap-southeast-1.amazonaws.com/?X-Amz-Signature=x',
        'client_id': 'viewer-1',
      },
      'ice_servers': [
        {
          'urls': ['stun:stun.kinesisvideo.ap-southeast-1.amazonaws.com:443'],
        },
        {
          'urls': [
            'turns:1-2-3-4.t-1.kinesisvideo.ap-southeast-1.amazonaws.com:443',
          ],
          'username': 'u',
          'credential': 'p',
        },
      ],
    });
    expect(s.signaling.type, SignalingType.kvs);
    expect(s.signaling.clientId, 'viewer-1');
    expect(s.lease.expMs, 1795737605000);
    expect(s.iceServers[1].toRtcConfig(), {
      'urls': [
        'turns:1-2-3-4.t-1.kinesisvideo.ap-southeast-1.amazonaws.com:443',
      ],
      'username': 'u',
      'credential': 'p',
    });
    expect(
      () => SignalingInfo.fromJson({'type': 'mqtt', 'url': 'wss://x'}),
      throwsFormatException,
    );
  });
}
