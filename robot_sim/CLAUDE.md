# robot_sim — software robot simulator (C++)

**Status: Phase 1 M4 + M5 implemented** (control plane, console,
fault injection, multi-instance), verified against a real Mosquitto
with `e2e/run.sh`. Server-side parts of the M4/M5 "Done when" lines
(`GET /turrets/{id}`, owners) are checked once the Go server joins
(M8). **P2-M3 (robot side):** TLS + client certificate for AWS IoT
Core, verified with `e2e/run.sh --tls` against an mTLS Mosquitto that
mirrors IoT Core's identity rules (not yet against real IoT Core — P2-M4).

Real-robot bring-up (`gun_bot_controller/` on the A55, RPMsg to the
M33) is **deferred** while the M33 RPMsg link is blocked. `robot_sim`
stands in for the whole robot so the server, the app, and later the
arena can be built end-to-end on a laptop.

For the system picture see [`../CLAUDE.md`](../CLAUDE.md) and
[`../design.md`](../design.md) §3.

---

## Ground rule: same contract as the real robot

`robot_sim` speaks **exactly** the interfaces the real robot will:

- MQTT control plane — topics in [`../design.md`](../design.md)
  §3.2.1, payloads in [`../contracts/mqtt/`](../contracts/mqtt/).
  Phase 1 uses `state/desired` (subscribe) and `state/reported`,
  `telemetry`, `status`, `evt/fire`, `evt/alert` (publish). Nothing
  else — the broker ACL allows nothing else.
- Phase 3: WebRTC peer + controller lease (`design.md` §3.3–3.4) —
  **built** (`--rtc true --lease-pubkey <server ES256 public PEM>`):
  `core/rtc_session` (libdatachannel, robot offers after `hello`, creates
  `control` + `fire`), `core/rtc_bridge` (lease on `fire` → `lease_ack`,
  `aim` rates with seq + 300 ms dead-man → targets at ≤ 3000 cdeg/s,
  `aim.throttle` / `aim.turn` (optional, missing = 0) → the applied
  track drive `RtcBridge::applied_drive()` (see *Tank drive* below),
  `fire` → `fire_result` + `evt/fire`, `status` at 10 Hz (+ `hp` /
  `match_phase` when the rules set them, `pose` when the arena knows
  it), wall-clock lease expiry → SAFE; data-channel messages are queued
  and handled on the main loop), `core/lease_verifier` (ES256). Video: a
  sendonly H.264 track in every offer (`core/h264_encoder` = libx264
  Constrained Baseline, behind `MOBTURRET_ENABLE_VIDEO`;
  `core/video_streamer` pumps `VideoSource` → encoder → track at
  `--video-fps`, idle without a viewer; `--video` / `VIDEO_ENABLED`,
  `--video-kbps`; test pattern until `sim::SimCamera`). Contract:
  `../contracts/rtc/README.md`. Tests: `tests/test_rtc_bridge.cpp`;
  e2e: `e2e/rtc/run.sh` (isolated stack on ports 18830 / 18181 / 18088,
  overridable via `MQ_PORT` / `DDB_PORT` / `API_PORT`, + aiortc client that
  also decodes >= 20 video frames; needs the `robot_sim-dev` image and a
  build in the `BUILD_VOLUME` volume, default `mt-build-video`).
- Phase 6: arena edge broker, multiple instances (`ARENA.md`).

Server and app must **not** be able to tell `robot_sim` from a real
robot. No sim-only topics, no sim-only fields on shared topics.

Same safety rule as the real robot: **fire / target are never
accepted from MQTT** (`design.md` §3.1). A desired document that
carries `fire` or `target` is rejected (`DESIRED_REJECTED`).

---

## Architecture — written to be reused by the real robot

```
            ┌──────────────── core/  (reused by real cloud_bridge) ───────────────┐
 MQTT  ◀──▶ │ ControlPlane   — one MQTT v5 connection, LWT, reconnect            │
            │ Robot          — wires the parts below; publishes via a callback   │
            │ DesiredState   — apply only newer `version`, report applied version│
            │ RuleEnforcer   — mode, armed, e-stop, match phase, ammo, cooldown  │
            │ TelemetryPub   — 0.2–10 Hz from backend readings                   │
            │ payloads       — builders for every robot-published payload        │
            │ LeaseVerifier / RtcSession — Phase 3                               │
            └──────────────────────────────┬──────────────────────────────────────┘
                                           │ TurretBackend (interface)
                       ┌───────────────────┴───────────────────┐
                 sim/SimTurret                      (later, real robot)
                 virtual kinematics,               RpmsgTurret → M33 via rpmsg_char
                 battery, temp, faults             or RosTurret → gun_controller
```

`core/` depends only on paho-mqttpp3, nlohmann_json, spdlog (C++17,
POSIX). It never includes `sim/` or CLI11. When the real robot comes
back, `cloud_bridge` = `core/` + a real `TurretBackend` + its own
`main()`.

| File | What |
|---|---|
| `core/include/mobturret/turret_backend.hpp` | `TurretBackend`, `TurretReading` (+ optional per-servo readings) |
| `core/include/mobturret/types.hpp` | `Mode`, `RefuseReason`, `fault::` bit layout |
| `core/.../desired_state.hpp` | Parse + validate desired, version gating, rejection detail |
| `core/.../rule_enforcer.hpp` | Fire / target decisions |
| `core/.../telemetry_pub.hpp` | Rate + telemetry payload |
| `core/.../payloads.hpp` | status / reported / evt-fire / evt-alert builders |
| `core/.../robot.hpp` | The coordinator; thread-safe; unit tested without a broker |
| `core/.../control_plane.hpp` | Paho MQTT client |
| `sim/.../sim_turret.hpp` | `SimTurret` + fault injection |
| `apps/robot_sim/` | `main()` (wiring, loop), `config` (flags/env → `ControlPlaneConfig`, unit tested), `Console` |

Threading: the main loop (50 ms; 10 ms with `--arena`) runs `ControlPlane::poll()` (reconnect,
deliver queued desired payloads) and `Robot::tick()`. The console runs
on its own thread. Incoming desired payloads are queued by the paho
callback and handled in `poll()` — calling into `Robot` from the paho
callback deadlocks against a publishing thread.

### Behaviour (decisions)

- **Before any desired:** `version_applied=0`, mode `SAFE`, disarmed.
- **Desired:** applied only if `version` > `version_applied`; equal or
  older is ignored silently (idempotent redelivery). Invalid (schema
  violation, `v≠1`, `fire`/`target` present) → `version_applied`
  unchanged, `errors` gets one `DESIRED_REJECTED` (`"version N:
  reason"`) until the next desired is applied. Unknown fields are
  ignored (tolerant consumer). `lease` is accepted but not verified
  (Phase 3).
- **Reconnect:** clean start, re-subscribe; the retained desired is
  re-delivered and applied if newer, so the sim converges.
- **Reported:** published (QoS 1, retained) on connect, on every
  desired, on change (version, mode, armed, ammo, error codes) and
  at 1 Hz.
- **Console fire/target (Phase 1 stand-in for the lease holder's
  data channel):** honoured only in **MANUAL**. In **AUTO** the AI is
  the driver, so human input is refused (`MODE`); in **SAFE** too.
  Refusal order: `ESTOP` → `MODE` → `NOT_ARMED` → `MATCH_PHASE`
  (when `rules.match_phase` is set and not `LIVE`, **or `rules.hp` is
  0** — eliminated; evt/fire has no code of its own for it) → `NO_AMMO` →
  `COOLDOWN` (`rules.fire_cooldown_ms`, default 250). A backend
  refusal (M33 hardware cooldown) is also reported as `COOLDOWN`.
  Every request emits exactly one `evt/fire`. `controller` is always
  `"none"` (no leases yet); `NO_LEASE` is never produced.
- **E-stop:** latches; robot reports `mode=SAFE`, `armed=false`,
  refuses fire (`ESTOP`) and target until the next desired version is
  applied (mirrors `MSG_EMERGENCY_STOP` → new `MSG_MODE`, `IPC.md`).
- **Ammo:** starts at `--ammo` (12). `rules.ammo_left` reloads it
  (`null` = unlimited) only when its value differs from the previous
  desired document's, so e.g. toggling `armed` does not refill.
- **Telemetry:** QoS 0 at `config.telemetry_hz` when present, else
  `--telemetry-hz`. Includes `servos` (id 1 = yaw, 2 = pitch).
- **Faults:** surface as `telemetry.fault_flags`, `reported.errors`
  and one `evt/alert` when the condition starts (re-alerted if it
  clears and starts again; an alert that could not be sent while
  offline is sent after reconnect).
- **Offline:** telemetry / events produced while disconnected are
  dropped (no offline buffering).
- **Match rules (tank):** `rules.hp` and `rules.match_phase` are
  applied with every desired (null / absent = standalone, no limit).
  While `hp == 0` or `match_phase` is set and not `LIVE`: no fire
  (`MATCH_PHASE`) and **no drive**; the turret may still be aimed (look
  around while eliminated, line up during `COUNTDOWN`). Drive is not
  tied to `armed` (armed = the blaster). `Robot::snapshot()` carries
  `hp`, `match_phase`, `drive_allowed`.
- Not implemented (later phases): `no_fire_on_human` (needs CV).

### `fault_flags` bits (until `IPC.md` defines the M33 flags)

| Bit | Code | Alert severity |
|---|---|---|
| 0 | `BATTERY_LOW` (< 10800 mV) | WARN |
| 1 | `OVERTEMP` (≥ 70 °C) | CRITICAL |
| 2 | `SERVO_FAULT` | CRITICAL |
| 3 | `STALL` | CRITICAL |

---

## Virtual turret model (`sim/`)

| Parameter | Default | Source / flag |
|---|---|---|
| Slew rate | 3000 cdeg/s (30°/s) | Below the measured safe envelope (~37°/s, `../gun_bot/SERVO_SETUP.md` §0); `--slew-cdeg-s` |
| Yaw / pitch range | ±9000 / −1500…+4500 cdeg | Placeholder until the mechanism is final (target is clamped) |
| Fire cooldown | 250 ms | `../IPC.md` (M33 hardware cooldown) |
| Ammo | 12 | Placeholder; `--ammo` (-1 = unlimited); desired `rules.ammo_left` overrides |
| Battery | 12600 mV, −1 mV/s | Placeholder (3S pack) |
| Temperature | 25 °C ambient, +5 °C holding / +20 °C slewing, τ = 60 s | Placeholder |
| SAFE pose | slew to 0 / 0 | On `SAFE` and on e-stop |

### Fault injection (flags or console)

`disconnect <sec>` (publishes the LWT's exact payload
`{"v":1,"state":"OFFLINE"}` retained, drops the connection, reconnects
after `<sec>` and re-converges from the retained desired; MQTT v5
"disconnect with will" would be cleaner but paho-mqttpp3 1.2.0 never
sends the reason code — the real broker LWT is exercised by killing
the process), `battery_low` (reading
forced to 10500 mV), `overtemp` (75 °C), `servo_fault <id>` (freezes
that axis for ids 1/2), `stall` (freezes both axes), `clear [...]`.

### Local console (Phase 1 only)

Stdin; local only, never exposed over MQTT.

```
target <yaw_cdeg> <pitch_cdeg>   aim (MANUAL only)
fire [ms]                        fire request, default 100 ms -> evt/fire
estop                            emergency stop (cleared by the next applied desired)
disconnect <sec>                 drop MQTT (LWT -> OFFLINE), reconnect after <sec>
battery_low | overtemp | stall   inject fault
servo_fault <id>                 inject servo fault (1 = yaw, 2 = pitch)
clear [battery_low|overtemp|stall|servo_fault <id>]   clear one fault, or all
status | help | quit
```

---

## Layout

```
robot_sim/
├── CMakeLists.txt, CMakePresets.json   # debug / release (Ninja)
├── core/                    # reusable control-plane library
├── sim/                     # SimTurret + fault injection
├── apps/robot_sim/          # main(), Console
├── tests/                   # GoogleTest: DesiredState (+ contracts/ examples), RuleEnforcer, SimTurret, Robot, config
├── e2e/                     # test brokers (password + mTLS, same ACL) + run.sh scenario + capture validator
└── docker/Dockerfile        # Ubuntu 22.04: dev / build (+ ctest) / runtime stages
```

## Dependencies

All from Ubuntu 22.04 apt: CMake 3.22, `libpaho-mqttpp-dev` 1.2.0
(+ `libpaho-mqtt-dev` 1.3.9, `libssl-dev`), `nlohmann-json3-dev`,
`libspdlog-dev`, `libcli11-dev` (apps only), `libgtest-dev`.

## Build & run

Primary path is **Docker** (the dev machine is Windows).

```bash
# unit tests (repo mounted so the contracts/ fixture tests run too)
docker build --target dev -t robot_sim-dev -f robot_sim/docker/Dockerfile robot_sim
MSYS_NO_PATHCONV=1 docker run --rm -v "$(pwd -W):/repo" -w /repo/robot_sim robot_sim-dev \
  sh -c "cmake --preset=debug && cmake --build --preset=debug && ctest --preset=debug"

# full M4/M5 scenario + ACL check + contract validation of captured payloads
bash robot_sim/e2e/run.sh            # SKIP_BUILD=1 to reuse the image, --keep to leave it up
# same over mutual TLS (P2-M3) + negative TLS cases
bash robot_sim/e2e/run.sh --tls      # IMAGE=<tag> to use another image tag than robot_sim:dev
```

Root compose (service `robot-sim`, context `./robot_sim`,
`docker/Dockerfile`, entrypoint = `robot_sim`, env `ROBOT_ID`,
`BROKER_URL` (default `tcp://mosquitto:1883`), `MQTT_USERNAME`,
`MQTT_PASSWORD`, `MQTT_CA_FILE`, `MQTT_CERT_FILE`, `MQTT_KEY_FILE`;
flags override env):

```bash
docker compose up -d dynamodb mosquitto server
docker compose run --rm robot-sim                       # creds from env
docker compose run --rm robot-sim --faults battery_low  # extra flags

# AWS IoT Core (cert/key from `cmd/provision --iot`, in server/secrets/;
# MSYS_NO_PATHCONV stops Git Bash rewriting the /secrets paths)
MSYS_NO_PATHCONV=1 BROKER_URL=ssl://<ats-endpoint>:8883 \
  MQTT_CERT_FILE=/secrets/<id>.crt MQTT_KEY_FILE=/secrets/<id>.key \
  docker compose --profile sim run --rm -v "$(pwd -W)/server/secrets:/secrets:ro" robot-sim
```

### TLS / AWS IoT Core

- `--broker ssl://host:8883` (or `mqtts://`, rewritten to `ssl://`
  for paho) turns TLS on. The broker certificate chain **and host
  name** are verified; SNI is sent (paho sets it; IoT Core needs it).
  CA bundle: `--ca`, else the system trust store (`ca-certificates`
  in the runtime image — contains Amazon Root CA 1, which IoT Core
  ATS endpoints chain to). Minimum TLS 1.2: paho 1.3.9 on OpenSSL 3
  ignores its `ssl_version` option, so the floor is OpenSSL's default
  on Ubuntu 22.04 (TLS 1.2; the TLS e2e checks a TLS 1.1-only server
  is refused).
- `--cert` + `--key` (PEM, both or neither) = mutual TLS. Then **no
  username / password is sent** (a warning is logged if they are set);
  identity is the certificate. Without a cert, `ssl://` works with
  username / password (server-authenticated TLS).
- MQTT client id is always `robot_id` — IoT Core's policy requires
  client id = thing name = `robot_id`.
- Startup errors (exit 2): `--cert` without `--key` or vice versa;
  `--ca/--cert/--key` with a `tcp://` URL; a given file missing,
  unreadable or empty. A cert/key that does not match, or a broker
  that fails verification, is a connect failure (logged as `TLS: …`,
  retried every 2 s).

IoT Core compatibility (checked against the AWS docs, 2026-11):

| Topic | IoT Core | robot_sim |
|---|---|---|
| MQTT version | 3.1.1 and 5 | MQTT 5 (unchanged); v5 gives PUBACK reason codes instead of IoT's MQTT 3 disconnect-on-error |
| QoS | 0 and 1 only | 0 / 1 only |
| Keep-alive | 30–1200 s; 1–29 treated as 30 | **30 s** (was 10 s; same for Mosquitto) |
| Retained messages | supported; needs `iot:RetainPublish` on the topic; **at most 1 retained publish/s per topic** (not adjustable) | `reported` is retained at 1 Hz *plus on change*, so bursts (desired + periodic in the same second, fire) can be throttled; the next 1 Hz refresh carries the latest state (≤ ~1 s lag) |
| Retained on subscribe | only for an **exact** topic filter, never via wildcards | robot subscribes the exact `turret/{id}/state/desired` |
| LWT | supported, **Will Retain honoured**; needs `iot:Publish` + `iot:RetainPublish` on the will topic | retained LWT kept as is; server's lifecycle `disconnected` event is the backstop (LWT order is not guaranteed on reconnect) |
| Client id | = thing name (policy); a 2nd connection with the same id kicks the first; max 1 CONNECT/s per client id | client id = `robot_id`; reconnect retry is 2 s |
| Clean start / session | supported | clean start, no session (state re-derived from retained desired) |

Run the TLS e2e: `bash robot_sim/e2e/run.sh --tls`. It uses
`e2e/docker-compose.tls.yml` (project `rse2etls`, host port 18883):
`certgen` writes a throw-away CA, broker cert and one client cert per
identity (CN = robot id, or `server` for the authority) into a compose
volume, removed on teardown — nothing on the host or in git. The
Mosquitto listener (`e2e/mosquitto/mosquitto-tls.conf`) has
`require_certificate true` + `use_identity_as_username true` and the
same ACL file as the password broker. On top of the full M4/M5
scenario it checks: no client cert → refused; CN=`server` cert from
another CA → refused; sim with the wrong CA rejects the broker and
never comes ONLINE; TLS 1.1-only server refused; startup errors. Not
mirrored: IoT Core rejects a CONNECT whose client id ≠ thing name;
Mosquitto only applies the ACL by CN.

Native Linux / WSL2:

```bash
cmake --preset=debug && cmake --build --preset=debug && ctest --preset=debug
./build/debug/apps/robot_sim/robot_sim --robot-id <uuid> --broker tcp://localhost:1883 --password <pw>
```

Multiple robots: run several instances with different `--robot-id`.

## Config

| Flag | Env | Default |
|---|---|---|
| `--robot-id` | `ROBOT_ID` | required, lowercase UUID |
| `--broker` | `BROKER_URL` | `tcp://localhost:1883`; `ssl://` / `mqtts://` = TLS |
| `--username` | `MQTT_USERNAME` | robot id; not sent with `--cert` |
| `--password` | `MQTT_PASSWORD` | none; not sent with `--cert` |
| `--ca` | `MQTT_CA_FILE` | system trust store (TLS only) |
| `--cert` | `MQTT_CERT_FILE` | none (TLS only, needs `--key`) |
| `--key` | `MQTT_KEY_FILE` | none (TLS only, needs `--cert`) |
| `--telemetry-hz` | `TELEMETRY_HZ` | 2 (desired `config.telemetry_hz` wins) |
| `--slew-cdeg-s` | `SLEW_CDEG_S` | 3000 |
| `--faults` | `FAULTS` | none; e.g. `battery_low,servo_fault:2` |
| `--ammo` | — | 12 (-1 = unlimited) |
| `--log-level` | `LOG_LEVEL` | info |
| `--rtc` | `RTC_ENABLED` | false (WebRTC data channels + lease) |
| `--lease-pubkey` | `LEASE_PUBKEY_FILE` | required with `--rtc` |
| `--video` / `--video-fps` / `--video-kbps` | `VIDEO_ENABLED` / `VIDEO_FPS` / `VIDEO_KBPS` | true / 30 / 1500 |
| `--arena` | `ARENA_ENABLED` | false; with `--rtc`: join `arena_sim` (drive, arena camera, `sim/arena/*`) |

`firmware_version` = `robot_sim-<project version>`. Credentials come
from the M3 provisioning script (certificates: `cmd/provision --iot`)
and are **never committed** (the e2e brokers generate throwaway
passwords / certificates per run, in-container).

## Tank drive and arena mode (`--arena`)

The robot is a tank: track drive + turret + blaster (`../ARENA.md`).

- **Drive in the bridge:** `aim.throttle` / `aim.turn` (−1..1, + =
  forward / right; missing = 0, out of range → the whole `aim` is
  dropped) ride on the same `seq` + 300 ms dead-man as yaw / pitch.
  `RtcBridge::applied_drive()` (thread-safe, updated every `tick()`) is
  the request when the lease is valid, `aim` is fresh and
  `Robot::drive_allowed()` (MANUAL, no e-stop, match rules above), else
  0. The drive does not go through `TurretBackend`: in the sim
  `arena_sim` integrates it (0.5 m/s, 90 °/s at ±1); on hardware a
  track controller will. Standalone (no `--arena`) the drive is computed
  but goes nowhere.
- **Arena link** (`--arena true` / `ARENA_ENABLED`, needs `--rtc`;
  `sim/arena_link`): subscribes `sim/arena/world` (via
  `ControlPlaneConfig::extra_subscriptions` + `set_on_message`, same
  inbox pattern), publishes `sim/arena/{id}/input` (QoS 0, ~30 Hz:
  applied drive + measured turret yaw / pitch from `SimTurret`) and
  `sim/arena/{id}/fire` (QoS 1, `shot_seq`) for every shot that actually
  FIRED (`RtcBridge::set_on_fire(fired, shot_seq)`). Keeps the latest
  snapshot (`shared_ptr`, thread-safe for the video thread); own entry
  < 1 s old → `status.pose`. Hits come from arena_sim / the edge (the
  local `World::hit_test` is standalone only).
- **Arena camera:** `SimCamera(ArenaView ...)` renders the
  `default_arena()` layout (checker floor, 1 m walls in N/E/S/W hues,
  cover boxes) from the own hull pose (`pivot_position`, heading +
  local turret yaw, pitch), the other tanks (hull + yawed turret +
  pitched barrel in their colour, blinking white / red for 600 ms
  after `hit_ms`, snapshot clock) and darts (bright spheres). Own tank
  not drawn. Before the first snapshot: spawn 0 + banner `WAITING FOR
  ARENA` (`NOT IN ARENA` if the snapshot lacks us). Rows are split over
  3 threads: ~65 fps at 640×360 Release on the dev box (≥ 30 fps
  asserted by `ArenaCameraTest.RenderSpeed`). HUD line 3: `HP n` +
  match phase when the rules set them, `* n` = own score from
  `arena/match`. Screenshots: `sim_camera_dump <dir> arena` (PPM +
  fps; `arena_hp3` / `arena_hp1` = health bar close-ups).
- **Scoreboard + health bars:** in arena mode the robot also subscribes
  `arena/match` (`kArenaMatchTopic`; edge game service, retained, so
  the latest arrives on connect; `contracts/arena/match-state.schema.json`).
  `decode_match_state()` (tolerant: bad player entries skipped, hp
  clamped) → `ArenaLink::on_match()` / `match()` (thread-safe, not aged
  out) → `ArenaView::match`. **Display only** — nothing is enforced from
  it; the own `rules` stay authoritative. For every other tank that has
  a player entry and ≥ 8 visible pixels in the frame (the ray tracer
  counts per tank where it is the nearest hit, so tanks behind cover or
  off screen get none), a billboard is drawn at the projection of the
  point 0.25 m above the turret top: width 0.5 m at that distance,
  clamped 28–96 px; one segment per `hp_max` (continuous above 12),
  filled = `hp`, green > 0.6 / amber > 0.3 / red like the app's
  `HpBar`; dark outline; `name` above. `alive = false`: tank drawn
  darkened and `OUT` instead of the bar. Tests: `tests/test_match_state.cpp`.
- Tests: `tests/test_tank.cpp` (drive parsing, dead-man, lease / mode /
  e-stop / hp / phase gating, status fields vs fixtures, rules, ArenaLink
  encode / snapshot), `tests/test_arena_camera.cpp`,
  `tests/test_match_state.cpp` (arena/match codec + health bars).
- E2E: `e2e/rtc/run.sh` sends `throttle` in every `aim`;
  `ARENA=1 e2e/rtc/run.sh` also starts `arena_sim` from the same build
  and checks `status.pose` appears, moves while driving and holds after
  the dead-man.

## arena_sim (simulated tank arena, simulation only)

Stands in for the physical arena + referee cameras (`../ARENA.md`):
owns every tank's pose, drives the hulls, flies the darts, detects
hits and reports them on the same topics a real referee would.
`arena/` = library `mobturret_arena` (`ArenaSim`: pure,
single-threaded, clock injected, deterministic; no MQTT);
`apps/arena_sim/` = the MQTT wrapper. Contracts:
`../contracts/arena/`; shared model: `sim/.../arena_types.hpp`.

```bash
./build/debug/apps/arena_sim/arena_sim --broker tcp://localhost:1883 [--username u --password p]
docker run --rm --network host --entrypoint arena_sim robot_sim:dev --broker tcp://localhost:1883
```

| Flag | Env | Default |
|---|---|---|
| `--broker` | `BROKER_URL` | `tcp://localhost:1883` (tcp only) |
| `--username` / `--password` | `MQTT_USERNAME` / `MQTT_PASSWORD` | none |
| `--client-id` | `MQTT_CLIENT_ID` | `arena_sim` |
| `--world-hz` / `--poses-hz` | `WORLD_HZ` / `POSES_HZ` | 30 / 5 |
| `--log-level` | `LOG_LEVEL` | info |

Topics: subscribes `sim/arena/+/input` (QoS 0) and `sim/arena/+/fire`
(QoS 1), robot id from the topic (lowercase UUID, else ignored;
malformed payloads ignored). Publishes `sim/arena/world` (QoS 0, not
retained, `--world-hz`), `arena/referee/hit` (QoS 1, one per hit,
queued across broker loss) and `arena/referee/poses` (QoS 0). MQTT
callbacks only queue; the main loop (2 ms) drains, steps, publishes,
reconnects every 2 s. Clock = Unix ms at start + monotonic elapsed.

Physics (`TankShape` / `DartShape` in `arena_types.hpp`):
- First input spawns a robot at the next free layout spawn (4 corners,
  facing the centre), colour = `tank_colours()[spawn]`; a 5th robot is
  ignored. No input for 3 s → removed, spawn freed.
- Fixed 120 Hz substeps (integer tick clock; gaps > 1 s are skipped).
  Hull: `throttle × 0.5 m/s` along heading, `turn × 90 °/s` (+ = right).
  Collision circle r = 0.38 m vs walls (±5 m), layout box footprints
  (any height) and other tanks (pushed apart equally), 4 relaxation passes.
- Darts: muzzle = pivot (0.30 m) + aim × 0.30 m, 12 m/s along the aim
  + hull velocity, gravity 9.81, semi-implicit Euler; each substep is a
  swept segment (dart radius 0.03 m inflates targets) vs floor, walls,
  boxes and tanks; earliest contact wins. Tank = hull OBB
  (0.45 × 0.22 × 0.60 m, zone `HULL`) + turret box (0.28 × 0.14 m on
  top, rotated by the turret yaw, zone `TURRET`). The shooter's own tank
  is never hit. Removed on any contact or after 2.5 s; max 64 airborne
  (oldest dropped). A hit sets the target's `hit_ms`.
- Tests: `tests/test_arena_sim.cpp`.

## Related docs

- [`../design.md`](../design.md) §3 — communication model
- [`../PLAN.md`](../PLAN.md) — M4 / M5 (this sim), R1 / R2 (deferred real robot)
- [`../gun_bot_controller/CLAUDE.md`](../gun_bot_controller/CLAUDE.md) — real A55 side that will reuse `core/`
