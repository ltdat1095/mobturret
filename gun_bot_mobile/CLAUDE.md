# gun_bot_mobile — Flutter app subproject

**Status: Phase 1 M6 (auth) + M7 (robot state) implemented**, tested
against an in-process fake of `../contracts/http/openapi.yaml`. Not yet
run against the real Go server.

The Flutter app is the user-facing command center for the turret:
authentication, robot dashboard, and (later) manual control, media
gallery and push alerts.

## Responsibilities (per `design.md` §6)

- **Auth** (M6, done) — email / password → ES256 JWT, stored with
  `flutter_secure_storage` (Keychain / Keystore). Auto-logout on 401.
- **Dashboard** (M7, done) — robots owned by the user, status + latest
  telemetry over REST (**the app has no MQTT client**); claim a robot by
  scanning its QR claim code or typing it.
- **Control Center (Manual mode)** — WebRTC video, joystick, fire —
  **Phase 3**. Phase 1 has deliberately no fire / target UI or call.
- **Play (Arena)** — Phase 6. **Media Gallery**, **push alerts** — Phase 2.

## Layout

Feature-first, state via **Riverpod 2.x** (`flutter_riverpod` 2.6.1,
locked). Material comes from the `material_ui` package (Flutter 3.50
template default).

```
gun_bot_mobile/
├── lib/
│   ├── main.dart                 # ProviderScope + App
│   ├── app.dart                  # MaterialApp; home = Login or Dashboard by auth state
│   ├── core/
│   │   ├── config.dart           # baseUrlProvider (API_BASE_URL), pollIntervalProvider (1 s)
│   │   ├── api_client.dart       # dioProvider + AuthInterceptor (Bearer JWT, 401 → logout)
│   │   ├── api_error.dart        # ApiException from the Error envelope; code → user message
│   │   └── token_storage.dart    # JWT in flutter_secure_storage
│   ├── features/
│   │   ├── auth/                 # AuthNotifier, AuthApi, login / signup / settings (logout) screens
│   │   ├── dashboard/            # models, TurretsApi + providers, dashboard, robot detail,
│   │   │                         # mode pending logic, claim (QR + manual)
│   │   ├── control/              # Phase 3 (empty)
│   │   └── gallery/              # Phase 2 (empty)
│   └── shared/widgets.dart       # PeriodicRefresh (polling), StatusDot, MessageView, formatters
└── test/
    ├── support/fake_api.dart     # in-process fake of the OpenAPI (dio HttpClientAdapter)
    ├── models_test.dart          # every contracts/mqtt/examples/valid fixture inside a Turret
    ├── auth_test.dart            # signup → login → stored → restart → 401 logout
    ├── claim_test.dart           # INVALID_CLAIM / ALREADY_CLAIMED / error mapping / QR parse
    ├── mode_toggle_test.dart     # pending → applied driven by polling
    └── app_flow_test.dart        # full UI flow against the fake API
```

## Behaviour notes

- **Models** (`features/dashboard/models.dart`) are hand-written from the
  OpenAPI + MQTT schemas and **ignore unknown fields** (contract rule).
  `rules` and `lease` are not modelled yet. An unknown `mode` value is
  a `FormatException` (it would be a breaking change, `v` bump).
- **Polling:** dashboard and robot detail refresh every 1 s while they
  are the top route and the app is in the foreground; pull-to-refresh
  too. A failed refresh keeps the last data and shows a banner.
- **Mode toggle:** `PATCH /turrets/{id}/desired {mode}` → 202
  `{version}`. The UI shows *pending* until
  `reported.version_applied >= version` (also when `desired.version` is
  ahead of `version_applied`, e.g. after reopening the screen). If the
  robot is offline the pending text says it applies on reconnect.
  A rejected change (`DESIRED_REJECTED`) stays pending; the error and
  its detail appear under *Active errors*.
- **Claim QR payload:** JSON `{"robot_id": "<uuid>", "claim_code": "<8–64 chars>"}`
  (not yet pinned in `contracts/`). QR scanning uses `mobile_scanner`
  (Android, iOS, web); on Windows only manual entry is offered.
- **Auth:** signup calls `/auth/signup` then `/auth/login`. A 401 on a
  request that carried a token clears it and returns to login with
  "session expired"; a 401 on `/auth/login` is "wrong email or password".

## Dependencies

| Package | Why |
|---|---|
| `flutter_riverpod` 2.6.1 | state (locked to 2.x) |
| `dio` | REST client |
| `flutter_secure_storage` | JWT storage |
| `mobile_scanner` | QR claim code scan |

Later phases: `flutter_webrtc`, `web_socket_channel` (Phase 3/6),
`firebase_messaging` (Phase 2). No MQTT client, no AWS SDK in the app.

## Build & run

Flutter 3.50.1 stable (Dart 3.14).

```bash
flutter pub get
flutter analyze
flutter test

# Run against the local Phase 1 server (default http://localhost:8080,
# Android emulator default http://10.0.2.2:8080):
flutter run -d chrome
flutter run -d windows
flutter run -d emulator-5554
# Physical device / other host:
flutter run --dart-define=API_BASE_URL=http://192.168.1.10:8080

flutter build web
flutter build windows
flutter build apk --debug
```

Environment gotchas (Windows host):

- `flutter build windows` / `run -d windows` needs **Windows Developer
  Mode** (plugin symlinks): `start ms-settings:developers`.
- Android builds need `flutter doctor --android-licenses` once.
- **Web** needs the server's CORS to allow the `Authorization` and
  `Content-Type` headers and `PATCH` (gin-contrib/cors' default
  `AllowHeaders` does not include `Authorization`).
- Android allows cleartext HTTP (`usesCleartextTraffic`) and iOS allows
  local-network HTTP (`NSAllowsLocalNetworking`) for the Phase 1 server;
  remove when the API moves to HTTPS (Phase 2).

## Open questions still to settle

- Joystick library: roll-our-own vs `flutter_joystick` — **Phase 3**.
- Claim QR payload format should be pinned in `../contracts/`.

## Related docs

- [`../CLAUDE.md`](../CLAUDE.md) — MobTurret root
- [`../design.md`](../design.md) §3.5–3.6, §6 — authoritative spec
- [`../contracts/http/openapi.yaml`](../contracts/http/openapi.yaml) — the API this app calls
