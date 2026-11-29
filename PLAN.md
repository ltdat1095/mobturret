# PLAN.md — MobTurret development plan

MobTurret is built in phases. Each phase is self-contained: at the
end of a phase, you can run the system end-to-end (locally or with
real hardware), even if later features are stubbed.

| Phase | Theme | Status |
|---|---|---|
| **1** | Local development — server + DynamoDB Local + ROS2 on A55 + Flutter | **In progress** |
| 2 | AWS wiring — replace local stubs with real AWS services | **In progress** |
| 3 | Real-time manual mode — WebRTC video + data channels, controller lease, virtual joystick | Planned |
| 4 | Game vision + AI tank — opponent-tank detection (markers), AI driver/gunner (`controller: "ai"`), aim assist | Planned |
| 5 | Production hardening — security, multi-region, observability, OTA | Planned |
| 6 | Arena — edge server, 2–4 robot PvP, `LAN`/`ONLINE`/`MIXED` rooms, referee cameras | Planned |

> **Design revision 2026-11-27.** Robot ↔ server ↔ client was
> redesigned (see `design.md` §3 and [`ARENA.md`](./ARENA.md)):
> robot uses **MQTT from Phase 1** with desired/reported state (no
> `Commands` table, no HTTP polling), the app does **not** speak
> MQTT, JWT is **ES256**, real-time control + video use **WebRTC**,
> and a **controller lease** decides who may drive a robot. The
> milestones below already reflect this.

The authoritative architecture spec is [`design.md`](./design.md).
The A55 ↔ M33 wire contract is [`IPC.md`](./IPC.md). This file is
the **execution plan** — what we build, in what order.

---

## Phase 1 — Local development

**Goal:** a self-contained MobTurret stack that runs without AWS.
Used to develop and verify every user-facing flow (signup, login,
robot registration, state view, mode toggle) before we wire in real
cloud services.

### Hardware / runtime layout

> **Real-robot bring-up resumed 2026-11-28** (it was deferred on
> 2026-11-27): the M33 RPMsg link works, the board runs the
> `imx93-gunbot` image with ROS2, and the A55 can jog the servo over IPC
> (2026-11-29). Phase 1 still runs against **`robot_sim/`** — a C++
> software robot that speaks exactly the robot contract. Real-robot work
> is tracked as **R0–R2** at the end of Phase 1.

| Component | Where it runs | Notes |
|---|---|---|
| Server (Go HTTP) | Dev machine (laptop) | `server/cmd/server` — Gin, plain HTTP for dev; same handlers re-wrap as Lambdas in Phase 2 and become the edge arena server in Phase 6 |
| DynamoDB Local | Dev machine (Docker) | Single container; matches AWS DynamoDB API |
| Mosquitto (MQTT broker) | Dev machine (Docker) | Stand-in for AWS IoT Core; robot's control plane. Server subscribes/publishes as the authority |
| Mobile app | Dev machine (Flutter desktop / Android emulator) | `gun_bot_mobile/` |
| **`robot_sim`** | Dev machine (Docker, or native Linux/WSL2) | C++; `core/` control plane (reused by the real `cloud_bridge` later) + `SimTurret` virtual hardware. See [`robot_sim/CLAUDE.md`](./robot_sim/CLAUDE.md) |

### Phase 1 runtime graph

```
  local console (target / fire / estop / faults)
            │
            ▼
  ┌──────────────────────────────┐
  │ robot_sim (C++)              │
  │  core/: ControlPlane,        │
  │         DesiredState, Rules  │
  │  sim/:  SimTurret            │
  └──────────────┬───────────────┘
                 │ MQTT  turret/{id}/state/{desired,reported}
                 │       turret/{id}/telemetry, status (LWT), evt/*
                 ▼
  ┌──────────────────────────────┐
  │ Mosquitto (Docker)           │
  └──────────────┬───────────────┘
                 │ MQTT (server = authority)
                 ▼
  ┌──────────────────────────────┐
  │ server (Go HTTP)             │ ──▶ DynamoDB Local
  └──────────────┬───────────────┘
                 │ REST
                 ▼
  ┌──────────────────────────────┐
  │ Flutter app                  │
  └──────────────────────────────┘
```

`robot_sim` never receives fire/target over MQTT — those only exist
on the Phase 3 WebRTC real-time plane, for the current lease holder
(`design.md` §3.1). In Phase 1 they come from the sim's local
console.

### Milestones

Each milestone ends with something runnable. Mark the box only when
the milestone is verified end-to-end, not when the code is written.

**Status 2026-11-27** (merged on `mobturret/design-revision-robot-sim`):

| Milestone | State | Evidence |
|---|---|---|
| M1 | ✅ verified, except `flutter run` on an emulator | compose up: DynamoDB `:8181`, Mosquitto `:1883`, server `/healthz` 200; Flutter scaffold builds (web, debug APK) |
| M2 | ✅ verified (CI pending → M8) | Go integration tests vs DynamoDB Local; e2e signup/login |
| M3 | ✅ verified | Go integration tests vs DynamoDB Local + Mosquitto (ACL, LWT, 24 concurrent PATCHes); e2e |
| M4 | ✅ verified with the real server | e2e: real server ⇄ Mosquitto ⇄ `robot_sim` — claim, desired v1→v4 applied (~0.6 s visible via API), kill → OFFLINE via LWT (~0.5 s), offline PATCH converges on restart |
| M5 | ✅ verified (`robot_sim/e2e`, broker-only) | console fire rules, faults, two instances; "different owners" not yet run through the server |
| M6, M7 | 🟡 implemented, verified only against an in-process fake API | 24 Flutter tests; not yet run on an emulator against the real server |
| M8 | 🟡 script + CI written; CI not yet run (nothing pushed) | `scripts/e2e.sh` 15/15 locally (incl. PATCH `mode=AUTO` → `reported.mode=AUTO`); `.github/workflows/ci.yml`; `docs/run-sheet.md` |

#### M1 — Local dev environment

- [x] `docker-compose.yml` at repo root: DynamoDB Local on **port 8181** (no admin UI)
      + **Mosquitto** on **port 1883** (dev; per-robot username/password,
      ACL restricting each robot to `turret/{its_id}/#`)
- [x] Go module under `server/cmd/server` — **Gin** HTTP framework,
      **Viper** for config (`.env`), **Zap** for logging, **Wire**
      for DI, **`gin-contrib/cors`** for CORS, **`google/uuid`** for
      user_id + request_id (full module layout + locked deps in
      `server/CLAUDE.md`)
- [x] `robot_sim/` CMake skeleton (`core/`, `sim/`, `apps/robot_sim/`,
      `tests/`) + Docker build image; `robot-sim` compose service
- [x] `contracts/`: JSON Schema for the robot MQTT payloads
      (`design.md` §3.2.1) + OpenAPI for the M2/M3 REST API — the
      shared contract server, `robot_sim` and app are tested against
- [x] `gun_bot_mobile/` initialized with `flutter create` and
      feature-first layout (`lib/features/{auth,dashboard,control,gallery}`)
- [x] Each subproject's `CLAUDE.md` updated with setup steps for
      Phase 1 (separate from the MobTurret-overview CLAUDE.md)

**Done when:** `docker compose up` brings up DynamoDB Local on
`:8181` and Mosquitto on `:1883`, the Go server starts on `localhost:8080` and serves
`/healthz` 200 OK, and `flutter run` builds the mobile app on the
emulator.

#### M2 — Local server: auth

- [x] `Users` DynamoDB table (schema per `design.md` §5.1.1)
- [x] `POST /auth/signup` — create user (bcrypt-hashed password)
- [x] `POST /auth/login` — issue **ES256** JWT (24 h TTL), private key
      from `JWT_PRIVATE_KEY_FILE`; public key served at
      `GET /.well-known/jwks.json` (edges/robots verify offline later —
      `design.md` §3.6)
- [x] `GET /auth/me` — verify middleware reads JWT
- [x] Unit tests against DynamoDB Local container

**Done when:** `curl POST /auth/signup` → 201, `curl POST /auth/login`
→ 200 + token, `curl GET /auth/me` with token → 200, without token →
401. All in CI.

#### M3 — Local server: robot state + registration

- [x] `Turrets` DynamoDB table (schema per `design.md` §5.1.2)
- [x] Provisioning script: create `robot_id` (UUID) + Mosquitto
      credentials + claim code (store only `claim_code_hash`)
- [x] `POST /turrets/claim {robot_id, claim_code}` — binds the robot
      to the calling user (knowing `robot_id` alone is not enough)
- [x] `GET /turrets` — list robots owned by the current user
- [x] `GET /turrets/{id}` — single-robot view (status from LWT,
      last_seen, desired, reported, last telemetry)
- [x] `PATCH /turrets/{id}/desired {mode?, armed?, config?}` — server
      bumps `version`, persists, publishes retained
      `turret/{id}/state/desired`
- [x] Server MQTT client (authority): subscribes
      `turret/+/state/reported`, `turret/+/telemetry`,
      `turret/+/status`; updates `Turrets` (latest value only)

**Done when:** provisioning + claim works; a test MQTT client acting
as the robot receives `desired` after `PATCH`, publishes `reported`
with the same `version`, and `GET /turrets/{id}` shows it; killing
the test client flips `status` to `OFFLINE` via LWT.

#### M4 — `robot_sim`: control plane

- [x] `core/ControlPlane`: Paho MQTT C++, one connection, LWT
      `turret/{id}/status=OFFLINE`, publishes `ONLINE` (retained) on
      connect, auto-reconnect
- [x] `core/DesiredState`: subscribe `state/desired`; apply only a
      newer `version`; publish `state/reported` (on change + 1 Hz)
      with the applied `version`
- [x] `core/RuleEnforcer`: mode, `armed`, cooldown, ammo; refuses
      fire unless `armed` and mode allows; never takes fire/target
      from MQTT
- [x] `core/TelemetryPub`: `turret/{id}/telemetry` at
      `TELEMETRY_HZ` from `TurretBackend::read()`
- [x] `sim/SimTurret`: slew-limited yaw/pitch, battery drain,
      temperature, 250 ms fire cooldown (defaults in
      `robot_sim/CLAUDE.md`)
- [x] Payloads validated against `contracts/` in unit tests
- [x] Config via flags/env: `robot_id`, `broker_url`, credentials

**Done when:** with broker + server up,
`PATCH /turrets/{id}/desired {mode: SAFE}` is applied by `robot_sim`
and `reported` comes back with the new `version`; telemetry shows up
in `GET /turrets/{id}`; killing the sim flips `status` to `OFFLINE`
via LWT; restarting it converges to the latest desired state.

#### M5 — `robot_sim`: console, faults, multi-instance

- [x] Local console: `target`, `fire`, `estop` (stand-in for the
      Phase 3 data channel); `evt/fire` published on each shot
- [x] Fault injection: `disconnect <sec>`, `battery_low`, `overtemp`,
      `servo_fault <id>`, `stall` → telemetry flags, `evt/alert`,
      `reported.errors`
- [x] Multiple instances (`robot-sim-1..4` compose services, distinct
      `robot_id`s) — groundwork for Phase 6
- [x] GoogleTest coverage for DesiredState, RuleEnforcer, SimTurret

**Done when:** `fire` while `armed=false` is refused and while
`armed=true` respects cooldown/ammo; `disconnect 10` shows
`OFFLINE` → `ONLINE` in the API with no lost desired state; two sim
robots run side by side under different owners.

#### M6 — Mobile app: auth

- [ ] Login screen (`email` + `password`)
- [ ] Signup screen
- [ ] `dio` HTTP client + auth interceptor (attach JWT)
- [ ] JWT stored in `flutter_secure_storage`
- [ ] **Riverpod 2.x** providers for auth state, API client,
      base URL (overridable via `--dart-define`)
- [ ] Auto-logout on 401; manual logout in settings
- [ ] Base URL configurable (defaults to `http://10.0.2.2:8080` on
      Android emulator for dev — points to host's localhost)

**Done when:** signup on the emulator → app stores token → killing
the app and relaunching shows the user still logged in.

#### M7 — Mobile app: robot state

- [ ] Dashboard: list owned robots (live status dot + last seen)
- [ ] Robot detail page: state, mode, telemetry (battery, temp,
      servo positions)
- [ ] Mode toggle (`MANUAL` / `AUTO` / `SAFE`) — `PATCH
      /turrets/{id}/desired`; UI shows "pending" until `reported`
      catches up to the desired `version`
- [ ] Claim robot by scanning its QR claim code
- [ ] Pull-to-refresh + 1 s background polling for live state (REST;
      the app has no MQTT client)
- [ ] Empty / loading / error states

**Done when:** on the emulator, see the simulated robot appear on the
dashboard within 1 s of `robot_sim` starting, mode toggle takes
effect at the robot within ~200 ms (MQTT push; dominated by the
app's 1 s refresh for *seeing* the result).

#### M8 — End-to-end local integration

- [x] `docker-compose.yml` runs: DynamoDB Local, Mosquitto, server,
      and `robot_sim`
- [x] `scripts/e2e.sh` (no `make` on the Windows dev box):
  1. `docker compose up -d dynamodb mosquitto server`
  2. seed a user, provision + claim a robot
  3. start `robot_sim` with the provisioned credentials
  4. `curl PATCH /turrets/{id}/desired` to set mode = `AUTO`
  5. verify `robot_sim` reported the new `version`
  6. verify `GET /turrets/{id}` shows `reported.mode=AUTO`
- [ ] CI runs the e2e script on every PR — `.github/workflows/ci.yml`
      written (contracts, server, robot_sim, mobile, e2e + integration);
      green once it has run on GitHub
- [x] Manual run sheet in `docs/run-sheet.md`: exact steps to bring
      the full stack up on a fresh laptop

**Done when:** `scripts/e2e.sh` is green on CI and the run sheet works
on a colleague's laptop.

### Real-robot bring-up (R0–R2)

**Status 2026-11-29: the app drives the real servo.** The board runs
the `robot_sim` core with an RPMsg backend (`robot_sim --backend
rpmsg`, `gun_bot_controller/ipc/`); the M33 runs IPC v1 with a stepped
joystick rate mode. Current state, resume checklist and open items:
**[`docs/robot-bringup.md`](./docs/robot-bringup.md)**. Server, app and
contracts didn't change: the real robot speaks the same contract as
`robot_sim`.

- [x] **R-RT — app → real turret** (not in the original plan; replaces
      R1/R2 as the first real-robot path): `MSG_SET_RATE` on the M33,
      `TurretBackend::supports_rate` + `RpmsgTurret` on the A55,
      verified with the app's joystick on servo ID 2 (2026-11-29)
- [ ] NTP + systemd service for the robot on the board; fire hardware;
      pitch servo; calibrated continuous motion (`SERVO_SETUP.md` §0.6)

R1/R2 below (ROS2 nodes) are now optional — pick them up only if a ROS2
graph is wanted on the board (packages via `meta-planer` recipes +
`devtool`; the SDK cannot build ament packages).

#### R0 — A55 toolchain

- [x] Generate the **Yocto SDK** (`bitbake … -c populate_sdk`) and
      install it — `~/sdk/imx93-gunbot`, 2026-11-29; plain C++
      (paho/nlohmann/spdlog) cross-compiles; ROS2 packages go through
      Yocto recipes + `devtool` (SDK lacks ament/rosidl tools; fix later) (see [`gun_bot_controller/CLAUDE.md`](./gun_bot_controller/CLAUDE.md)
      § Yocto project — paths, image contents, what's on the board)
- [x] Verify the `imx93-gunbot` image ships **ROS2 Humble** — yes,
      `meta-ros2-humble` (rclcpp, ros2cli, CycloneDDS + FastDDS). ROS2
      is kept (decision 2026-11-28)
- [x] Recipes for `paho-mqtt-cpp`, `nlohmann-json`, `spdlog` exist in
      `meta-oe`; added to `imx93-gunbot.bb` 2026-11-28, in the image since 2026-11-29
- [x] Flash the `imx93-gunbot` image — on the **SD card** (2026-11-29;
      eMMC keeps the stock NXP image as recovery, SW1 `1100` = SD);
      ROS2 Humble runs on the board; RPMsg + IPC selftest pass with the gunbot DTB
- [ ] Empty ROS2 workspace at `gun_bot_controller/ros2_ws/` with
      package skeletons `gun_controller`, `cloud_bridge`

#### Real-robot ROS2 graph (for R1/R2)

```
                                          ┌─────────────────────┐
   /gun/target  ───────────────────────▶  │                     │
   /gun/fire    ───────────────────────▶  │  gun_controller     │  RPMsg  ▶ M33 (Zephyr)
   /gun/mode    ───────────────────────▶  │  (C++)              │  ◀ RPMsg
                                          │                     │
                                          └──────────┬──────────┘
                                                     │ /gun/state, /gun/telemetry
                                                     ▼
                                          ┌─────────────────────┐
                                          │  cloud_bridge       │
                                          │  (C++)              │
                                          └──────────┬──────────┘
                                                     │ MQTT  turret/{id}/state/{desired,reported}
                                                     │       turret/{id}/telemetry, status (LWT)
                                                     ▼
                                          ┌─────────────────────┐
                                          │  Mosquitto (Docker) │
                                          └──────────┬──────────┘
                                                     │ MQTT (server = authority)
                                                     ▼
                                          ┌─────────────────────┐
                                          │  server (Go HTTP)   │  ──▶ DynamoDB Local
                                          │  laptop             │
                                          └──────────┬──────────┘
                                                     │ REST
                                                     ▼
                                          ┌─────────────────────┐
                                          │  Flutter app        │
                                          │  (mobile / emulator)│
                                          └─────────────────────┘
```

Topic contract (initial; refined as we go):

| Topic | Type | Direction | Notes |
|---|---|---|---|
| `/gun/target` | `gun_msgs/Target` (yaw, pitch centi-deg) | → `gun_controller` | Rate-limited by `gun_controller` to the slew rate |
| `/gun/fire` | `std_msgs/Bool` (edge-triggered) | → `gun_controller` | `gun_controller` enforces 250 ms hardware cooldown |
| `/gun/mode` | `gun_msgs/Mode` (`MANUAL`/`AUTO`/`SAFE`) | → `gun_controller` | `SAFE` zeroes servo torque |
| `/gun/state` | `gun_msgs/State` (mode, last cmd, error flags) | ← `gun_controller` | 1 Hz |
| `/gun/telemetry` | `gun_msgs/Telemetry` (servo pos, batt_mv, temp_c) | ← `gun_controller` | 10 Hz |

`cloud_bridge` relays `/gun/state` + `/gun/telemetry` to MQTT
(`state/reported`, `telemetry`) and applies `state/desired`
(mode, armed, config) by publishing on `/gun/mode`. It **never**
receives fire/target from the cloud — those only exist on the
Phase 3 WebRTC real-time plane, for the current lease holder
(`design.md` §3.1). In Phase 1, `/gun/target` and `/gun/fire` are
driven locally with `ros2 topic pub` for testing.


#### R1 — `gun_controller` ROS2 node

- [ ] ROS2 package `gun_controller` under `ros2_ws/src/`
      (**Humble Hawksbill**, C++)
- [ ] Build as a **Yocto recipe in `meta-planer`** (`devtool modify` →
      `devtool build` → `devtool deploy-target root@<board>`); see
      `gun_bot_controller/CLAUDE.md` § ROS2 packages
- [ ] RPMsg client via **kernel `rpmsg_char`** driver (not
      `libopenamp`); see `gun_bot_controller/CLAUDE.md`
- [ ] Wire up `IPC.md` `MSG_SET_TARGET` / `MSG_FIRE` / `MSG_MODE`
      / `MSG_TELEMETRY` / `MSG_ALERT`
- [ ] `gun_msgs` package already drafted at
      `gun_bot_controller/ros2_ws/src/gun_msgs/msg/` — finish
      `package.xml` + `CMakeLists.txt` via `ros2 pkg create` when
      the workspace is initialised
- [ ] ROS2 topic ↔ RPMsg bridge:
  - `/gun/target` (`gun_msgs/Target`) → `MSG_SET_TARGET`
  - `/gun/fire` (`gun_msgs/Fire`, edge-detected) → `MSG_FIRE`
  - `/gun/mode` (`gun_msgs/Mode`) → `MSG_MODE`
  - `MSG_TELEMETRY` + `MSG_SERVO_DIAG` → `/gun/telemetry`
    (`gun_msgs/Telemetry`)
  - `MSG_ACK` + `MSG_ALERT` → `/gun/state` (`gun_msgs/State`)
- [ ] M33 Zephyr firmware extended with an RPMsg endpoint
      (`src/rpmsg.c`, SYS_INIT hook, IPC thread) — see
      `gun_bot/IPC.md`
- [ ] Verify on FRDM-iMX93: `ros2 topic echo /gun/telemetry` shows
      live values from the M33

**Done when:** `ros2 topic pub /gun/target …` makes the turret
slew, `ros2 topic pub /gun/fire std_msgs/Bool "data: true"` fires,
and `/gun/telemetry` shows changing servo positions.

#### R2 — `cloud_bridge` ROS2 node

- [ ] ROS2 package `cloud_bridge` under `ros2_ws/src/`
- [ ] Subscribes to `/gun/state` + `/gun/telemetry`
- [ ] Reuse `robot_sim/core/` (ControlPlane, DesiredState,
      RuleEnforcer) with a real `TurretBackend` that talks to
      `gun_controller`; no new MQTT code
- [ ] Publishes `state/reported` on change (+ 1 Hz) and `telemetry`
      at 1–10 Hz
- [ ] Subscribes `state/desired`; applies only if `version` is newer;
      maps `mode` → `/gun/mode`, keeps `armed`/`config` for local
      enforcement; reports the applied `version`
- [ ] Does **not** forward fire/target from MQTT (design rule,
      `design.md` §3.1)
- [ ] `robot_id`, `broker_url`, credentials from ROS2 params / launch
      file — swapping broker (laptop → IoT Core → arena edge) is
      config only
- [ ] Local config: `ros2_ws/launch/cloud_bridge.launch.py` with
      defaults

**Done when:** start both nodes + broker + server;
`PATCH /turrets/{id}/desired {mode: SAFE}` reaches the M33 as
`MSG_MODE`, `reported` comes back with the new `version`; unplugging
the FRDM network shows `OFFLINE` within the keep-alive window, and
on reconnect the robot converges to the latest desired state.

---

## Phase 2 — AWS wiring (in progress)

Same system as Phase 1, on AWS: DynamoDB, Lambda behind API Gateway,
**AWS IoT Core** instead of Mosquitto. The robot and the app change
only their endpoint/credentials; topics and REST contract stay
(`contracts/`). Everything except P2-M4 is built and tested **without
an AWS account** (cfn-lint, unit tests, TLS Mosquitto); P2-M4 is the
first real deploy.

### Decisions (2026-11-27)

| Topic | Decision | Why |
|---|---|---|
| Desired/reported on AWS | **Same `turret/{id}/…` topics, IoT Core retained messages — no Device Shadow** | One topic set for Mosquitto, IoT Core and the arena edge broker; robot code unchanged |
| Online/offline | Robot `status` + LWT as in Phase 1, plus IoT lifecycle `disconnected` event as a backstop | IoT Core LWT works, but lifecycle events also catch keep-alive timeouts |
| REST on Lambda | **One `api` Lambda running the existing Gin engine** (`aws-lambda-go-api-proxy`), HTTP API `$default` route | "Same code, two runtimes"; per-route Lambdas buy nothing at this size |
| Auth | Keep the custom **ES256 issuer**, verified in the Gin middleware (no API Gateway authorizer, no Cognito) | Already built and contract-tested; robots/edges verify offline via JWKS |
| JWT signing key | SSM Parameter Store **SecureString** (`/mobturret/<env>/jwt_es256_pem`), created by the deploy script | Free tier; CloudFormation cannot create SecureStrings |
| Authority → robot | IoT Data Plane `Publish` (QoS 1, `retain=true`); after each publish re-read the item and republish if a newer version exists | Lambdas run concurrently; the last publish must always carry the newest version |
| Robot → authority | IoT topic rules → `ingest` Lambda, event `{topic, payload_b64, rx_ms}` → existing ingest logic | Reuses `internal/turrets` ingest; payload passed untouched |
| Robot identity | Per-robot **thing + X.509 cert** (`cmd/provision --iot`), client ID = thing name = `robot_id`, policy scoped with `${iot:Connection.Thing.ThingName}` | `design.md` §3.6 |
| IaC | Raw CloudFormation (`server/aws/CLAUDE.md`), Lambdas `provided.al2023` arm64 | No SAM/CDK, as already decided |
| Region / cost | `ap-southeast-1`; on-demand DynamoDB, HTTP API, no KMS CMK, no NAT | Dev cost ≈ $0 at idle |

### P2-M1 — Server runs on Lambda (no AWS needed to test)

- [x] `Publisher` interface: Mosquitto (paho) and IoT Data Plane implementations, selected by config
- [x] Republish-if-newer after every desired publish (concurrent PATCHes on different Lambda instances)
- [x] `cmd/lambda-api`: Gin engine via `aws-lambda-go-api-proxy` (HTTP API payload v2)
- [x] `cmd/lambda-ingest`: IoT rule event `{topic, payload_b64, rx_ms}` + lifecycle `disconnected` events → existing ingest
- [x] JWT key from SSM SecureString when `JWT_PRIVATE_KEY_SSM_PARAM` is set
- [x] Local Phase 1 path unchanged: `scripts/e2e.sh` (15/15) and integration tests still green after the merge

**Done when:** unit tests drive both Lambda entry points with recorded API Gateway / IoT rule events, and the Phase 1 e2e is unchanged.

### P2-M2 — CloudFormation + deploy scripts

- [x] `server/aws/templates/`: deploy bucket; DynamoDB `Users` (GSI `email-index`) + `Turrets` (GSI `owner-index`); IoT robot policy, topic rules, rule → Lambda permissions; HTTP API + `api`/`ingest` Lambdas + least-privilege roles + log groups
- [x] `scripts/package-lambdas.sh` (arm64 `bootstrap` zips → S3), `scripts/deploy.sh <env>` (cfn-lint → deploy stacks in order → SSM key if absent)
- [x] `cfn-lint` clean, no `*` actions; CI runs cfn-lint

**Done when:** `cfn-lint` is clean in CI and the templates match the server's table/env contract.

### P2-M3 — Robot on IoT Core (mTLS)

- [x] `cmd/provision --iot`: thing + `CreateKeysAndCertificate` + attach policy; writes cert/key to `server/secrets/` (gitignored), prints `BROKER_URL=ssl://<ats-endpoint>:8883`
- [x] `robot_sim`: TLS + client cert (`--ca/--cert/--key`, env `MQTT_CA_FILE`/`MQTT_CERT_FILE`/`MQTT_KEY_FILE`), no username/password when a cert is given
- [x] `robot_sim/e2e`: a TLS Mosquitto (`require_certificate`, `use_identity_as_username`) mirrors IoT Core's identity rules

**Done when:** the sim e2e passes over mTLS against the TLS test broker.

### P2-M4 — First deploy (needs an AWS account)

> **On hold (2026-11-27): no deploy until the owner explicitly allows it.**
> Everything before this milestone is built and verified offline only.

- [ ] Deploy `dev` to `ap-southeast-1`; provision one robot with `--iot`
- [ ] `API=https://<api-id>.execute-api… scripts/e2e.sh --remote` (same checks, sim pointed at IoT Core)
- [ ] App with `--dart-define=API_BASE_URL=<api url>`

**Done when:** the e2e checks pass against AWS and the app shows the sim robot.

### P2-M5 — Push + match clips (needs a Firebase project)

- [ ] Push: robot fault alerts (`evt/alert`: battery low, overtemp, stall, servo fault) and game notifications (invited to a room, match starting, match result) → SNS → FCM/APNs; `Users.push_tokens`
- [ ] Match clips: `req/presign` → `presign` Lambda → `resp/presign`; the robot uploads a short clip of its turret-camera video (e.g. the last seconds before a hit / the end of a match); `SavedMedia`; `GET /media` with pre-signed GETs
- [ ] `robot_sim` fault alert + fake clip; app: FCM token registration, notifications, match-clip gallery
- [ ] Contracts for `evt/alert` routing, `req|resp/presign`, `/media`, push-token endpoint

## Phase 3 — Real-time manual mode (planned)

> Everything robot-side below is built **first in `robot_sim`** (`core/RtcSession`, GStreamer
> `videotestsrc` with a crosshair overlay instead of the camera +
> VPU). The A55 then reuses `core/`.

- **WebRTC** on the A55 — **KVS WebRTC C SDK** peer, VPU H.264 from a
  GStreamer `appsink`:
  video track + `control` (unreliable) and `fire` (reliable) data
  channels — replaces RTSP + raw TCP (`design.md` §3.4)
- **Controller lease** (`design.md` §3.3): authority issues ES256
  lease; robot verifies locally, renews by heartbeat, drops to SAFE
  on expiry; fire accepted only with valid lease + `armed=true`
- Signaling + STUN/TURN: **AWS Kinesis Video Streams WebRTC
  (interim, to be replaced later)** — one signaling channel per
  robot (robot = master, app = viewer); robot gets AWS creds from
  its X.509 cert via the IoT credentials provider; `POST
  /turrets/{id}/rtc-session` returns lease + pre-signed viewer URL
  + ICE servers (`design.md` §3.4.1). Keep it behind a
  `SignalingClient` interface on robot and app
- Flutter app: `flutter_webrtc` video + virtual dual-axis joystick —
  **app side implemented 2026-11-27 against the draft
  `contracts/rtc/`** (Control screen, lease renew, `ws` + KVS signaling,
  fake-link tests); waiting for the `robot_sim` peer and the
  `rtc-session` / `lease` server endpoints
- Targets sub-50 ms control latency on the LAN

## Phase 4 — Game vision + AI tank (planned)

> **Corrected 2026-11-28:** the robot does **not** detect people. The
> old plan (YOLOv8 human detection → auto-fire → alerts) does not fit
> the product, a tank PvP game. Robot vision serves the game only: find
> **opponent tanks**. Arena safety (a person inside the arena → hold
> fire / e-stop) belongs to the edge referee cameras (`ARENA.md` §8),
> not to the robots.

- **Opponent-tank detection on the turret camera:** each tank carries
  ArUco/AprilTag markers (sides + back, ID = robot); detection gives
  the opponent's id, bearing and distance (marker size → range; RGB-D
  depth if the camera has it). CPU (OpenCV aruco) on the A55 first;
  a small learned tank detector on the **Ethos-U65** NPU only if markers
  are not robust enough (spike: aruco fps at 640×360 on the A55, and
  optionally a tiny detector via TFLite + Vela)
- **AI tank** (lease `controller: "ai"`, `ARENA.md` §5): drive (patrol,
  take cover, keep distance), aim (bearing/range → yaw/pitch incl. dart
  drop), fire when on target, `armed` and rules allow it. Used as a bot
  opponent, as fallback when a player disconnects (`on_disconnect: AI`)
  and for hybrid human ↔ AI switching
- **Simulation first:** in `robot_sim` the AI uses markers drawn on the
  tanks in the rendered frame (same detector as on hardware), with the
  `arena_sim` snapshot as ground truth for tests; app/rooms: "add bot"
  to a room
- Optional **aim assist** for human players (lead/drop indicator on the
  HUD from the detected opponent's range)

## Phase 5 — Production hardening (planned)

- mTLS for all device-to-cloud links, key rotation
- JWT rotation + refresh tokens
- Multi-region active/active for the API layer
- Structured logs + tracing (CloudWatch + X-Ray)
- OTA firmware updates for the M33 (mcuboot + image swap)
- Observability dashboards + alerting
- Penetration test + threat model

## Phase 6 — Arena (in progress, simulation first — the product's core)

Full design: [`ARENA.md`](./ARENA.md). Direction 2026-11-28: robots are
**tanks** (track drive + turret); the arena game is the product.

### A1 — Contracts ✅ (2026-11-28)
- [x] `aim` + `throttle`/`turn`; `status` + `pose`/`hp`/`match_phase` (`contracts/rtc/`)
- [x] `contracts/arena/`: sim input / fire / world, referee hit / poses
- [x] `/rooms` REST + `Room` schema + error codes (`openapi.yaml`)
- [x] Shared C++ model `robot_sim/sim/arena_types.*` (layout, tank geometry, codecs)

### A2 — Tanks in a shared simulated arena ✅ (2026-11-28)
- [x] `arena_sim`: hull physics + collisions, darts, hits → `arena/referee/hit`
- [x] `robot_sim --arena`: drive, rules (hp / match_phase), arena render of other tanks
- [x] App: dual joystick, HUD hp / phase

### A3 — Matches ✅ in simulation (2026-11-28)
- [x] Edge game service (`server/internal/game`): rooms, lifecycle, HP/score, rules → robots
- [x] App Play: rooms, lobby, scoreboard, results

**Done when:** two players on two app windows join a room, drive their
tanks, see each other in the video, and the match ends with a winner.
Verified by `robot_sim/e2e/rtc/match.py` on `dev-stack.sh` (PLAYERS=2):
join → COUNTDOWN (fire refused) → LIVE (rules hp 3 / armed / MANUAL) →
3 referee hits from arena_sim → ENDED, p1 wins, p2 out (13/13). Two
humans in two browser windows: not yet tried.

### Later (hardware / production)

- Edge arena server (same Go codebase as `server/`, SQLite repo,
  local broker, signaling, NTP, room/game service)
- Robot ↔ edge pairing (mDNS discovery, owner approval) and broker
  switch — config only, same topics
- Rooms `LAN` / `ONLINE` / `MIXED`; cloud lobby + KVS signaling
  for online players, edge signaling for offline LAN; offline operation with store-and-forward of
  match results
- Hybrid control: human ↔ AI lease switching, AI fallback on
  disconnect
- Referee camera system on the edge GPU: robot pose (markers), dart
  tracking, hit attribution (dart colour + `evt/fire` correlation)
- Arena e-stop, human-in-arena hold-fire (detected by the **referee
  cameras on the edge**, pushed as `rules.no_fire_on_human`), heartbeat chain
- **Spikes before committing hardware:** referee camera fps /
  impact detection; edge GPU sizing; arena uplink bandwidth

---

## Conventions for this plan

- Each milestone is independently shippable — if a phase slips, the
  milestones already shipped still work.
- "Done" means end-to-end verified, not "code merged". M2 isn't
  done until the curl round-trip works against a real DynamoDB Local.
- Open questions live in each subproject's `CLAUDE.md`, not here.
  This file tracks *what* and *in what order*; subproject docs
  track *how*.
- When priorities change, edit this file. Don't let the plan drift
  from what we're actually building.
