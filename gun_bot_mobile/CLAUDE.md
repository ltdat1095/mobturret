# gun_bot_mobile — Flutter app subproject

**Status: planned.** This folder is a placeholder; nothing is built
yet.

The Flutter mobile app is the user-facing command center for the
turret: authentication, telemetry dashboard, manual control, media
gallery, and push alert reception.

## Responsibilities (per `design.md` §6)

- **Auth** — username / password, exchange for JWT via AWS API
  Gateway, store securely in Keychain / Keystore.
- **Dashboard** — list turrets owned by the current user, status +
  latest telemetry over REST (the app has no MQTT client); claim a
  robot by scanning its QR claim code.
- **Control Center (Manual mode)** — WebRTC video, dual-axis
  virtual joystick on the `control` data channel, fire on the `fire`
  data channel, gated by a controller lease (`../design.md` §3.3–3.4).
- **Play (Arena, Phase 6)** — join `LAN` / `ONLINE` / `MIXED` rooms
  (`../ARENA.md` §4).
- **Media Gallery** — list and play back saved alert videos from
  S3 (pre-signed download URLs).
- **Push alerts** — receive FCM (Android) / APNs (iOS) notifications
  when the cloud router fires.

## Planned layout (not yet committed)

**Feature-first layout** (`lib/features/<feature>/`), state via
**Riverpod 2.x**:

```
gun_bot_mobile/
├── lib/
│   ├── main.dart
│   ├── app.dart
│   ├── core/                 # shared: JWT storage, dio interceptor, FCM token, base URL config
│   ├── features/
│   │   ├── auth/             # login + signup screens, auth notifier, API client
│   │   ├── dashboard/        # robot list, telemetry widgets
│   │   ├── control/          # joystick + WebRTC video/data channels (Phase 3)
│   │   └── gallery/          # media list + playback (Phase 2)
│   └── shared/               # reusable widgets, theme, utilities
├── android/
├── ios/
└── pubspec.yaml
```

## Planned dependencies

- `dio` — REST client to API Gateway
- `flutter_webrtc` — video + data channels (Phase 3)
- `web_socket_channel` — signaling (KVS viewer protocol via pre-signed URL from the backend; edge WS when the arena is offline) / live room state (Phase 3, 6). No AWS SDK / credentials in the app
- `flutter_riverpod` (^2.x) — state management (locked)
- `flutter_secure_storage` — JWT / FCM token storage
- `firebase_messaging` — push notifications (Phase 2)

## Open questions still to settle

- Joystick library: roll-our-own vs `flutter_joystick` package —
  **Phase 3**.

## Build (target, not yet implemented)

```bash
flutter pub get
flutter run                       # debug on connected device / emulator
flutter build apk --release       # Android
flutter build ios --release       # iOS
```

**Base URL config (dev):** Android emulator reaches the host
machine at `http://10.0.2.2:8080`. iOS simulator and physical
devices use the laptop's LAN IP. Configurable via
`lib/core/config.dart` and overridable with `--dart-define`.

## Related docs

- [`../CLAUDE.md`](../CLAUDE.md) — MobTurret root
- [`../design.md`](../design.md) §6 (mobile architecture) —
  authoritative spec
