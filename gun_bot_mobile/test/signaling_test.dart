// Signaling clients: canonical `ws` protocol and the KVS viewer adapter,
// over an in-memory WebSocketChannel.
import 'dart:async';
import 'dart:convert';

import 'dart:typed_data';

import 'package:dio/dio.dart';
import 'package:fake_async/fake_async.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:mobturret/core/api_error.dart';
import 'package:mobturret/features/control/rtc_models.dart';
import 'package:mobturret/features/control/signaling.dart';
import 'package:stream_channel/stream_channel.dart';
import 'package:web_socket_channel/web_socket_channel.dart';

class FakeWsChannel extends StreamChannelMixin<dynamic>
    implements WebSocketChannel {
  final server = StreamController<dynamic>();
  final sent = <String>[];
  bool closed = false;

  @override
  Stream<dynamic> get stream => server.stream;

  @override
  late final WebSocketSink sink = _FakeSink(this);

  @override
  Future<void> get ready => Future.value();

  @override
  String? get protocol => null;

  @override
  int? get closeCode => null;

  @override
  String? get closeReason => null;
}

class _FakeSink implements WebSocketSink {
  _FakeSink(this.ch);
  final FakeWsChannel ch;

  @override
  void add(dynamic data) => ch.sent.add(data as String);

  @override
  void addError(Object error, [StackTrace? stackTrace]) {}

  @override
  Future<void> addStream(Stream<dynamic> stream) => stream.forEach(add);

  @override
  Future<void> close([int? closeCode, String? closeReason]) async =>
      ch.closed = true;

  @override
  Future<void> get done => Future.value();
}

String b64(Map<String, dynamic> json) =>
    base64.encode(utf8.encode(jsonEncode(json)));

Map<String, dynamic> unb64(String s) =>
    jsonDecode(utf8.decode(base64.decode(s))) as Map<String, dynamic>;

/// Fake relay endpoint: POST records, GET serves [robot] after `since`.
class FakeRelay implements HttpClientAdapter {
  final posted = <Map<String, dynamic>>[];
  final robot = <Map<String, dynamic>>[]; // messages, seq = index + 1
  final sinces = <int>[];
  int? failWith; // HTTP status for the next GET
  String failCode = 'LEASE_HELD';

  @override
  Future<ResponseBody> fetch(
    RequestOptions o,
    Stream<Uint8List>? _,
    Future<void>? _,
  ) async {
    ResponseBody json(int status, Object body) => ResponseBody.fromString(
      jsonEncode(body),
      status,
      headers: {
        Headers.contentTypeHeader: [Headers.jsonContentType],
      },
    );
    if (o.method == 'POST') {
      posted.add(Map<String, dynamic>.from(o.data as Map));
      return json(202, {'ok': true});
    }
    if (failWith != null) {
      final st = failWith!;
      failWith = null;
      return json(st, {
        'error': {
          'code': failCode,
          'message': 'x',
          'request_id': '00000000-0000-4000-8000-000000000000',
        },
      });
    }
    final since = int.parse(o.uri.queryParameters['since'] ?? '0');
    sinces.add(since);
    final items = [
      for (var i = since; i < robot.length; i++)
        {'seq': i + 1, 'msg': robot[i]},
    ];
    return json(200, {'items': items, 'next': robot.length});
  }

  @override
  void close({bool force = false}) {}
}

void main() {
  group('relay (HTTP poll)', () {
    test('POSTs messages, polls with since=next, fast then slow', () {
      fakeAsync((async) {
        final relay = FakeRelay();
        final dio = Dio(BaseOptions(baseUrl: 'http://api'))
          ..httpClientAdapter = relay;
        final c = signalingClientFor(
          SignalingInfo(
            type: SignalingType.relay,
            url: Uri.parse('/turrets/r1/rtc-signal'),
          ),
          dio: dio,
        );
        final got = <SignalMessage>[];
        c.messages.listen(got.add);
        c.connect();
        c.send(const SignalHello());
        async.elapse(const Duration(milliseconds: 10));
        expect(relay.posted, [
          {'v': 1, 'type': 'hello'},
        ]);

        relay.robot
          ..add({'v': 1, 'type': 'offer', 'sdp': 'v=0 offer'})
          ..add({
            'v': 1,
            'type': 'candidate',
            'candidate': {'candidate': 'candidate:9', 'sdp_mid': '0'},
          })
          ..add({'v': 1, 'type': 'future_thing'});
        async.elapse(const Duration(milliseconds: 250));
        expect(got.length, 2);
        expect((got[0] as SignalOffer).sdp, 'v=0 offer');
        expect((got[1] as SignalCandidate).sdpMid, '0');

        // Fast polling (200 ms) with the cursor advanced.
        final before = relay.sinces.length;
        async.elapse(const Duration(seconds: 1));
        expect(relay.sinces.length - before, inInclusiveRange(4, 6));
        expect(relay.sinces.last, 3);

        // Idle: every 2 s.
        c.setIdle(true);
        async.elapse(const Duration(milliseconds: 300));
        final idleStart = relay.sinces.length;
        async.elapse(const Duration(seconds: 4));
        expect(relay.sinces.length - idleStart, inInclusiveRange(1, 3));

        c.close();
        final n = relay.sinces.length;
        async.elapse(const Duration(seconds: 5));
        expect(relay.sinces.length, n);
      });
    });

    test('409 LEASE_HELD while polling → error and stop', () {
      fakeAsync((async) {
        final relay = FakeRelay()..failWith = 409;
        final dio = Dio(BaseOptions(baseUrl: 'http://api'))
          ..httpClientAdapter = relay;
        final c = RelaySignalingClient(dio, '/turrets/r1/rtc-signal');
        Object? err;
        var done = false;
        c.messages.listen(
          (_) {},
          onError: (Object e) => err = e,
          onDone: () => done = true,
        );
        c.connect();
        async.elapse(const Duration(milliseconds: 50));
        expect((err as ApiException).code, 'LEASE_HELD');
        expect(done, isTrue);
        async.elapse(const Duration(seconds: 2));
        expect(relay.sinces, isEmpty);
      });
    });

    test('transient 5xx keeps polling', () {
      fakeAsync((async) {
        final relay = FakeRelay()
          ..failWith = 503
          ..failCode = 'INTERNAL';
        final dio = Dio(BaseOptions(baseUrl: 'http://api'))
          ..httpClientAdapter = relay;
        final c = RelaySignalingClient(dio, '/turrets/r1/rtc-signal');
        c.connect();
        async.elapse(const Duration(milliseconds: 500));
        expect(relay.sinces, isNotEmpty);
        c.close();
      });
    });
  });

  late FakeWsChannel ws;
  late Uri connectedTo;

  SignalingClient client(SignalingType type) {
    ws = FakeWsChannel();
    return signalingClientFor(
      SignalingInfo(type: type, url: Uri.parse('wss://sig.example/x?t=1')),
      dio: Dio(),
      connector: (url) {
        connectedTo = url;
        return ws;
      },
    );
  }

  group('ws (canonical)', () {
    test('one schema message per text frame, both ways', () async {
      final c = client(SignalingType.ws);
      await c.connect();
      expect(connectedTo.toString(), 'wss://sig.example/x?t=1');
      final got = <SignalMessage>[];
      c.messages.listen(got.add);

      c.send(const SignalOffer('v=0 offer'));
      c.send(
        const SignalCandidate(
          candidate: 'candidate:1',
          sdpMid: '0',
          sdpMLineIndex: 0,
        ),
      );
      expect(ws.sent.map(jsonDecode), [
        {'v': 1, 'type': 'offer', 'sdp': 'v=0 offer'},
        {
          'v': 1,
          'type': 'candidate',
          'candidate': {
            'candidate': 'candidate:1',
            'sdp_mid': '0',
            'sdp_mline_index': 0,
          },
        },
      ]);

      ws.server
        ..add('{"v":1,"type":"answer","sdp":"v=0 answer","extra":true}')
        ..add('not json')
        ..add('{"v":1,"type":"something_new"}')
        ..add('')
        ..add('{"v":1,"type":"bye","reason":"robot shutting down"}');
      await pumpEventQueue();
      expect(got.length, 2);
      expect((got[0] as SignalAnswer).sdp, 'v=0 answer');
      expect((got[1] as SignalBye).reason, 'robot shutting down');

      await c.close();
      expect(ws.closed, isTrue);
    });
  });

  group('kvs adapter', () {
    test('outgoing: SDP_OFFER / ICE_CANDIDATE with base64 payloads', () async {
      final c = client(SignalingType.kvs);
      await c.connect();
      c.send(const SignalOffer('v=0 offer'));
      c.send(
        const SignalCandidate(
          candidate: 'candidate:2',
          sdpMid: '1',
          sdpMLineIndex: 1,
        ),
      );
      c.send(const SignalBye()); // no KVS equivalent
      expect(ws.sent.length, 2);
      final offer = jsonDecode(ws.sent[0]) as Map<String, dynamic>;
      expect(offer['action'], 'SDP_OFFER');
      expect(offer.containsKey('recipientClientId'), isFalse);
      expect(unb64(offer['messagePayload'] as String), {
        'type': 'offer',
        'sdp': 'v=0 offer',
      });
      final cand = jsonDecode(ws.sent[1]) as Map<String, dynamic>;
      expect(cand['action'], 'ICE_CANDIDATE');
      expect(unb64(cand['messagePayload'] as String), {
        'candidate': 'candidate:2',
        'sdpMid': '1',
        'sdpMLineIndex': 1,
      });
    });

    test('incoming: answer, candidate, errors → canonical messages', () async {
      final c = client(SignalingType.kvs);
      await c.connect();
      final got = <SignalMessage>[];
      c.messages.listen(got.add);
      ws.server
        ..add(
          jsonEncode({
            'messageType': 'SDP_ANSWER',
            'senderClientId': '',
            'messagePayload': b64({'type': 'answer', 'sdp': 'v=0 answer'}),
          }),
        )
        ..add(
          jsonEncode({
            'messageType': 'ICE_CANDIDATE',
            'messagePayload': b64({
              'candidate': 'candidate:3',
              'sdpMid': '0',
              'sdpMLineIndex': 0,
            }),
          }),
        )
        ..add(
          jsonEncode({
            'messageType': 'STATUS_RESPONSE',
            'messagePayload': '',
            'statusResponse': {'statusCode': '200'},
          }),
        )
        ..add(
          jsonEncode({
            'messageType': 'STATUS_RESPONSE',
            'messagePayload': '',
            'statusResponse': {'statusCode': '400', 'description': 'bad offer'},
          }),
        )
        ..add(jsonEncode({'messageType': 'SDP_ANSWER', 'messagePayload': '%%'}))
        ..add(jsonEncode({'messageType': 'GO_AWAY'}));
      await pumpEventQueue();
      expect(got.length, 4);
      expect((got[0] as SignalAnswer).sdp, 'v=0 answer');
      final cand = got[1] as SignalCandidate;
      expect(
        (cand.candidate, cand.sdpMid, cand.sdpMLineIndex),
        ('candidate:3', '0', 0),
      );
      expect((got[2] as SignalBye).reason, 'signaling error 400: bad offer');
      expect((got[3] as SignalBye).reason, 'signaling: GO_AWAY');
    });
  });
}
