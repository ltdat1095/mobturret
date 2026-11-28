# gun_bot_mobile — Flutter app subproject

**Status: Phase 1 M6 (auth) + M7 (robot state) implemented**, tested
against an in-process fake of `../contracts/http/openapi.yaml`. Not yet
run against the real Go server. **Phase 3 Control screen (WebRTC video,
joystick, fire, lease) implemented against `../contracts/rtc/`** and
tested with a fake link. The same contract runs end to end between the
server, `robot_sim` and an aiortc client (`robot_sim/e2e/rtc/run.sh`);
the Flutter app itself has not yet been run against a live robot_sim.

The Flutter app is the user-facing command center for the turret:
authentication, robot dashboard, and (later) manual control, media
gallery and push alerts.

## Responsibilities (per `design.md` §6)

- **Auth** (M6, done) — email / password → ES256 JWT, stored with
  `flutter_secure_storage` (Keychain / Keystore). Auto-logout on 401.
- **Dashboard** (M7, done) — robots owned by the user, status + latest
  telemetry over REST (**the app has no MQTT client**); claim a robot by
  scanning its QR claim code or typing it.
- **Control Center (Manual mode)** (Phase 3, draft contract) — WebRTC
  video, aim joystick, fire button, lease / armed / ammo HUD. Opened from
  the robot detail screen ("Control (live video)", online robots only).
  Fire exists only here, on the `fire` data channel.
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
│   │   ├── control/              # Phase 3: rtc_models (contracts/rtc), rtc_api (rtc-session,
│   │   │                         # lease), signaling (SignalingClient: ws + KVS adapter),
│   │   │                         # robot_link (RobotLink / flutter_webrtc), control_controller
│   │   │                         # (lease renew, 20 Hz aim, fire), joystick, control_screen
│   │   └── gallery/              # Phase 2 (empty)
│   └── shared/widgets.dart       # PeriodicRefresh (polling), StatusDot, MessageView, formatters
└── test/
    ├── support/fake_api.dart     # in-process fake of the OpenAPI (dio HttpClientAdapter)
    ├── models_test.dart          # every contracts/mqtt/examples/valid fixture inside a Turret
    ├── auth_test.dart            # signup → login → stored → restart → 401 logout
    ├── claim_test.dart           # INVALID_CLAIM / ALREADY_CLAIMED / error mapping / QR parse
    ├── mode_toggle_test.dart     # pending → applied driven by polling
    ├── app_flow_test.dart        # full UI flow against the fake API
    ├── support/fake_link.dart    # in-memory RobotLink playing the robot
    ├── rtc_contract_test.dart    # contracts/rtc fixtures ⇄ models / encoders
    ├── signaling_test.dart       # ws + KVS adapter over a fake WebSocketChannel
    ├── control_controller_test.dart # lease first, 20 Hz aim, renew, LEASE_HELD, fire, dispose
    └── control_screen_test.dart  # detail → Control → HUD / arm / joystick / fire / reconnect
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
- **Control session** (`contracts/rtc/README.md` has the full flow):
  `POST /turrets/{id}/rtc-session` → `RobotLink.open()` sends `hello`;
  the robot creates the `control` / `fire` data channels and offers,
  the app answers (adopts channels by label in `onDataChannel`) →
  `lease` as the first `fire` message → `aim` at 20 Hz
  for the whole session (zero vector when idle = dead-man heartbeat)
  → `POST /lease` every 2 s, forwarded on `fire`. 409 `LEASE_HELD` on
  renew ends the session. Leaving the screen sends a neutral aim,
  closes the link and `DELETE`s the lease. One `fire` in flight at a
  time (2 s timeout). Mode / armed are changed via `PATCH desired`
  from the HUD, never over the data channel.
- **Signaling** is chosen only by `signaling.type`: `relay` = POST /
  poll `rtc-signal` on the API with the user JWT (200 ms while
  negotiating, 2 s once connected; 409 ends it) — what the local server
  returns today; `ws` = canonical `signal.schema.json` per text frame;
  `kvs` = KVS viewer adapter (`SDP_OFFER` / `ICE_CANDIDATE`, base64
  payloads; offer direction still open, see `contracts/rtc/README.md`).
  KVS shapes stay in `signaling.dart`.
- **Joystick** is our own widget (`joystick.dart`, no package): unit
  circle, dead zone 0.08, springs back; a 1.6 power curve is applied
  before sending.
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
| `flutter_webrtc` | Phase 3 video + data channels |
| `web_socket_channel` | signaling (`ws` and KVS) |
| `clock` | testable timestamps in data-channel messages |

Later phases: `firebase_messaging` (Phase 2). No MQTT client, no AWS
SDK in the app (KVS is reached through a pre-signed URL from the API).

## Build & run

Flutter 3.50.1 stable (Dart 3.14). On the Linux dev box the SDK is a
git checkout at `~/flutter` (`export PATH=$HOME/flutter/bin:$PATH`).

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
- **Web** needs the server's CORS to allow the `Authorization` and
  `Content-Type` headers and `PATCH` (gin-contrib/cors' default
  `AllowHeaders` does not include `Authorization`).
- Android allows cleartext HTTP (`usesCleartextTraffic`) and iOS allows
  local-network HTTP (`NSAllowsLocalNetworking`) for the Phase 1 server;
  remove when the API moves to HTTPS (Phase 2).

## Open questions still to settle

- Joystick library — settled: own widget (`joystick.dart`).
- `contracts/rtc/` is a draft: see its "Open points" (lease claims /
  issuer key, local `ws` signaling endpoint, second-session semantics).
- Not handled yet: app backgrounding during a session (the robot's
  dead-man stops motion; the lease expires on its own), forcing
  landscape, iOS/Android build of `flutter_webrtc` not yet tried.
- Claim QR payload format should be pinned in `../contracts/`.

## Related docs

- [`../CLAUDE.md`](../CLAUDE.md) — MobTurret root
- [`../design.md`](../design.md) §3.5–3.6, §6 — authoritative spec
- [`../contracts/http/openapi.yaml`](../contracts/http/openapi.yaml) — the API this app calls
