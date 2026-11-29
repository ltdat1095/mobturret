import 'dart:async';

import 'package:flutter/foundation.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:material_ui/material_ui.dart';
import 'package:mobturret/features/control/robot_link.dart';
import 'package:mobturret/features/control/rtc_models.dart';

/// In-memory [RobotLink]: records what the app sends, lets the test play
/// the robot by emitting events.
class FakeLink implements RobotLink {
  FakeLink(this.session);

  final RtcSession session;
  final _events = StreamController<LinkEvent>.broadcast(sync: true);
  final sent = <(RtcChannel, Map<String, dynamic>)>[];
  final open_ = <RtcChannel>{};
  bool opened = false;
  bool closed = false;

  @override
  Stream<LinkEvent> get events => _events.stream;

  @override
  Future<void> open() async => opened = true;

  @override
  void send(RtcChannel channel, Map<String, dynamic> message) {
    if (open_.contains(channel) && !closed) sent.add((channel, message));
  }

  final video = ValueNotifier(false);

  @override
  ValueListenable<bool> get hasVideo => video;

  @override
  Widget buildVideo(BuildContext context) =>
      const ColoredBox(key: Key('fake-video'), color: Colors.black);

  @override
  Future<void> close() async {
    closed = true;
    // Not inline: close() may run from inside an event handler.
    scheduleMicrotask(_events.close);
  }

  // ---- robot side

  void emit(LinkEvent e) => _events.add(e);

  /// Peer connected and both channels open.
  void connect() {
    emit(const LinkStateChanged(LinkState.connected));
    for (final c in RtcChannel.values) {
      open_.add(c);
      emit(ChannelOpened(c));
    }
  }

  void robotSays(RtcChannel channel, Map<String, dynamic> json) =>
      emit(ChannelMessage(channel, RobotMessage.fromJson(json)!));

  void ackLease({int expMs = 1795737605000}) => robotSays(RtcChannel.fire, {
    'v': 1,
    'type': 'lease_ack',
    'ok': true,
    'lease_exp_ms': expMs,
  });

  void status({
    String mode = 'MANUAL',
    bool armed = true,
    int leaseExpMs = 1795737605000,
    int? ammoLeft = 10,
    int cooldownMs = 0,
    int? hp,
    String? matchPhase,
    Map<String, dynamic>? pose,
  }) => robotSays(RtcChannel.control, {
    'v': 1,
    'type': 'status',
    'ts_ms': 1795737600000,
    'mode': mode,
    'armed': armed,
    'controller': 'user:00000000-0000-4000-8000-000000000001',
    'lease_exp_ms': leaseExpMs,
    'yaw_cdeg': 1250,
    'pitch_cdeg': -300,
    'ammo_left': ammoLeft,
    'cooldown_remaining_ms': cooldownMs,
    'hp': ?hp,
    'match_phase': ?matchPhase,
    'pose': ?pose,
  });

  Iterable<Map<String, dynamic>> sentOfType(String type) =>
      sent.map((e) => e.$2).where((m) => m['type'] == type);
}

/// Overrides the link factory; created links land in [links].
Override fakeLinkOverride(List<FakeLink> links) =>
    robotLinkFactoryProvider.overrideWithValue((session) {
      final l = FakeLink(session);
      links.add(l);
      return l;
    });
