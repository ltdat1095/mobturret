# gun_bot_mobile — Flutter app subproject

**Status: Phase 1 M6 (auth) + M7 (robot state) implemented**, tested
against an in-process fake of `../contracts/http/openapi.yaml`. Not yet
run against the real Go server. **Phase 3 Control screen (WebRTC video,
joystick, fire, lease) implemented against `../contracts/rtc/`** and
tested with a fake link. The same contract runs end to end between the
server, `robot_sim` and an aiortc client (`robot_sim/e2e/rtc/run.sh`);
the Flutter app itself has not yet been run against a live robot_sim.
**Robot-tank PvP (Phase 6 draft): dual joystick (drive + aim), match
HUD and the Play / rooms flow** against the `/rooms` draft in the
OpenAPI, tested with an in-process fake; not yet run against the real
game service.

The Flutter app is the user-facing command center for the turret:
authentication, robot dashboard, manual control (tank: drive + aim +
fire), arena rooms, and (later) media gallery and push alerts.

## Responsibilities (per `design.md` §6)

- **Auth** (M6, done) — email / password → ES256 JWT, stored with
  `flutter_secure_storage` (Keychain / Keystore). Auto-logout on 401.
- **Dashboard** (M7, done) — robots owned by the user, status + latest
  telemetry over REST (**the app has no MQTT client**); claim a robot by
  scanning its QR claim code or typing it.
- **Control Center (Manual mode)** (Phase 3, draft contract) — WebRTC
  video, dual joystick (left = drive the tracks, right = aim the
  turret), fire button by the right thumb, lease / armed / ammo HUD and,
  in a match, hp / phase / clock / COUNTDOWN / OUT. Opened from the robot
  detail screen ("Control (live video)", online robots only) or from a
  room ("Enter tank"). Fire exists only here, on the `fire` data channel.
- **Play (Arena)** (Phase 6 draft, `/rooms`) — rooms list, create, room
  screen (LOBBY → COUNTDOWN → LIVE → ENDED). Entry: "Play" in the
  dashboard app bar.
- **Media Gallery**, **push alerts** — Phase 2.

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
│   │   ├── dashboard/            # models, TurretsApi + providers, dashboard (+ Play entry),
│   │   │                         # robot detail, mode pending logic, claim (QR + manual)
│   │   ├── control/              # Phase 3: rtc_models (contracts/rtc), rtc_api (rtc-session,
│   │   │                         # lease), signaling (SignalingClient: ws + KVS adapter),
│   │   │                         # robot_link (RobotLink / flutter_webrtc), control_controller
│   │   │                         # (lease renew, 20 Hz aim + drive, fire), joystick,
│   │   │                         # match_hud (MatchInfo, hearts, countdown / OUT, minimap),
│   │   │                         # control_screen (dual stick layout)
│   │   ├── play/                 # Phase 6 draft: room_models (Room, MatchPhase), rooms_api
│   │   │                         # (RoomsApi + list / room providers), rooms_screen,
│   │   │                         # create_room_screen, room_screen (lobby / match / ended)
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
    ├── control_controller_test.dart # lease first, 20 Hz aim + drive, renew, LEASE_HELD, fire, dispose
    ├── control_screen_test.dart  # detail → Control → HUD / arm / dual joystick / fire / reconnect,
    │                             # match HUD (hp, COUNTDOWN, OUT, minimap), portrait layout
    ├── play_api_test.dart        # /rooms create / join / leave / start, every room error code, Room parsing
    └── play_screen_test.dart     # dashboard → Play → create → lobby → start → countdown → live →
                                  # Enter tank (match HUD) → ended; refusals, spectator, forfeit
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
  before sending. Two of them: **left = drive** (stick y → `throttle`,
  +forward; x → `turn`, +right), **right = aim** (x → `yaw`, y →
  `pitch`). `aim` always carries all four (0 when idle), so the tracks
  ride the same 20 Hz dead-man stream as the turret; the final neutral
  `aim` zeroes the drive too. Both sticks are enabled only with control
  + MANUAL (same gate as before).
- **Control layout:** sticks in the bottom corners (size 40 % of the
  short side, 110–180 px). Landscape: FIRE left of the aim stick at its
  top edge (right thumb slides over); portrait: FIRE above the aim stick.
  Lock banner centred, HUD on top, minimap (when `status.pose` is
  present) bottom-centre in landscape / above the drive stick in
  portrait. On Android / iOS the screen requests landscape and restores
  the app default on exit (no-op on web / desktop).
- **Match HUD** (`MatchInfo`): `status.match_phase` / `hp` / `pose` win;
  when opened from a room the control screen also polls `GET
  /rooms/{id}` (1 s) for phase / hp fallback, `hp_start` (empty
  hearts), `starts_at_ms` (3-2-1, else "GET READY") and `ends_at_ms`
  (clock). OUT overlay when hp == 0 (or the room says not alive).
  Minimap assumes ±5 m around the arena centre (arena size is not in
  the contract yet).
- **Play / rooms:** `RoomsApi` (`/rooms`, `/rooms/{id}`, `join`,
  `leave`, `start`) through `apiCall(..., notFound: 'Room')` so a 404
  reads "Room not found."; room 409 codes (`ROOM_FULL`,
  `ROOM_NOT_JOINABLE`, `ROBOT_BUSY`, `NOT_HOST`, `NOT_ENOUGH_PLAYERS`)
  have messages in `core/api_error.dart` and show as snackbars. List
  and room poll every 1 s (`PeriodicRefresh`) plus pull-to-refresh.
  `Room` parsing is tolerant (defaults for missing fields, malformed
  `colour` ignored); an unknown `phase` is a `FormatException`. "Me" is
  `GET /auth/me` (`meProvider`). LOBBY: players with colours, pick one
  of my ONLINE robots (chips) + Join, Leave, host-only Start (enabled
  with ≥ 2 players). COUNTDOWN / LIVE: clock, scoreboard (hp hearts /
  hits / alive, ranked hp then score), "Enter tank" → `ControlScreen(
  robotId, roomId)`, forfeit with confirm. ENDED: winner ("You win!" /
  "<name> wins" / draw), final scores, back to the list.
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
  dead-man stops motion; the lease expires on its own), iOS/Android
  build of `flutter_webrtc` not yet tried (landscape lock likewise only
  exercised in tests).
- Arena: arena extent for the minimap, READY_CHECK / PAUSED in the REST
  `Room` (the app renders them but the OpenAPI enum has only LOBBY /
  COUNTDOWN / LIVE / ENDED), who may join a room (owner of the robot
  only, today), room types (`LAN` / `ONLINE` / `MIXED`) not modelled.
- Claim QR payload format should be pinned in `../contracts/`.

## Related docs

- [`../CLAUDE.md`](../CLAUDE.md) — MobTurret root
- [`../design.md`](../design.md) §3.5–3.6, §6 — authoritative spec
- [`../contracts/http/openapi.yaml`](../contracts/http/openapi.yaml) — the API this app calls
- [`../ARENA.md`](../ARENA.md) — the PvP game the Play feature drives
