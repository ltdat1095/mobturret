# MobTurret

A **robot-tank PvP game**: 2–4 drivable foam-dart tanks (track drive +
yaw/pitch turret) fight in an arena, each driven from a Flutter app over
WebRTC (live turret-camera video + dual joystick). Each tank is a
FRDM-iMX93 — Linux on the A55 (networking, video, vision), Zephyr on the
M33 (motors, servos, blaster). An edge arena server runs rooms, HP and
score (`ARENA.md`); an AWS serverless backend handles accounts, robot
ownership and online play. Until the hardware is ready everything runs
in simulation: `robot_sim` (the tank) + `arena_sim` (the shared world).

> **Direction 2026-11-28:** the arena game is the product. The robot
> does **not** detect people (the old YOLOv8 human-detection plan was
> wrong): robot vision finds opponent tanks (markers) for the AI tank.
> A person inside the arena is detected by the edge referee cameras,
> which hold fire (`ARENA.md` §8).

`design.md` is the authoritative architecture document. This file is
the entry point — read it first, then dive into the relevant
subproject.

> **What to read first:**
> - `PLAN.md` — phases & milestones (what we're building, in what order)
> - `INFRASTRUCTURE.md` — runtime topology (where everything runs, what protocols connect them)
> - `design.md` — architecture (what the system is)
> - `ARENA.md` — multi-robot arena design (why Phase 1 already uses MQTT, leases, ES256)
> - `IPC.md` — A55 ↔ M33 wire contract (how the cores talk)
> - `docs/robot-bringup.md` — **real-robot state + resume checklist** (board, M33, app → servo)
> - Subproject `CLAUDE.md` — build & run for the part you're touching

---

## Architecture

Four pillars — robot (A55 + M33), cloud, edge arena server, mobile (see `design.md` §1 for the full diagram):

| Pillar | Hardware / Stack | Responsibilities |
|---|---|---|
| **Edge robot — A55 (Linux)** | `gun_bot_controller/` (planned) | Vision on the Ethos-U65 NPU, RGB-D ingest, 3D vector calc, MQTT control plane (desired/reported), controller-lease enforcement, WebRTC video + control |
| **Edge robot — M33 (Zephyr)** | `gun_bot/` | Real-time servo + actuator control; consumes A55 commands over RPMsg; last-line safety limits |
| **Cloud** | `server/` | CloudFormation (`server/aws/`) + Go server / Lambdas (`server/cmd/`) + IoT Core + DynamoDB + S3 + SNS/FCM/APNs; lobby for online play; WebRTC signaling + TURN via Kinesis Video Streams WebRTC (interim) |
| **Edge arena server** | Jetson Orin Nano Super (Phase 6, not yet a folder) | 2–4 robot PvP: game/referee authority, local broker, signaling, referee-camera hit detection; online or offline — see `ARENA.md` |
| **Mobile** | `gun_bot_mobile/` (planned) | Flutter app: auth, telemetry dashboard, manual control (WebRTC + dual virtual joystick), media gallery, push alerts, arena rooms (`LAN`/`ONLINE`/`MIXED`) |

Inter-core communication between A55 and M33 uses **RPMsg over
OpenAMP** — see `IPC.md` for the canonical payload contract.

External communication (three planes — `design.md` §3):
- **Control plane — MQTT/TLS**, robot ⇄ broker only (Mosquitto in
  Phase 1, AWS IoT Core from Phase 2, edge broker in Arena). Same
  topics everywhere: `state/desired`, `state/reported`, telemetry,
  events, LWT status (`design.md` §3.2.1). The app never speaks MQTT.
- **Real-time plane — WebRTC**, app ⇄ robot: VPU H.264 video +
  data channels for joystick / fire, gated by a signed **controller
  lease** (`design.md` §3.3–3.4). Fire/target never go through the
  cloud control plane.
- **App API — HTTPS REST + WSS** to the cloud (or the edge in LAN
  arena rooms); JWT is **ES256**.

---

## Subprojects

Each subproject has its own `CLAUDE.md` with build, deploy, and
implementation details. **Read the relevant one before touching code.**
`server/` has a top-level `CLAUDE.md` plus per-subfolder docs
(`server/aws/CLAUDE.md` for CloudFormation, `server/gun_bot_server/CLAUDE.md`
for the Go handlers).

| Folder | Status | Role |
|---|---|---|
| `gun_bot/` | **Active** | M33 Zephyr firmware — blaster mechanism (servos + trigger + pusher + lock) |
| `gun_bot_controller/` | **Active** (R0 done) | A55 Linux userland. Today: `ipc/` (RPMsg `TurretBackend`) + `tools/` — the board runs `robot_sim --backend rpmsg` and the app's joystick drives the real servo (2026-11-29, `docs/robot-bringup.md`). Vision, video, ROS2 nodes: planned |
| `robot_sim/` | **Active** (Phase 1 M4–M5, P2-M3 mTLS) | **C++ software robot** — same MQTT / WebRTC contract as the real robot; `core/` is reused by the real `cloud_bridge` later |
| `server/aws/` | **Built, not deployed** (P2-M2) | CloudFormation templates — every AWS resource declared here |
| `server/gun_bot_server/` | Placeholder | Superseded for now: the Lambdas are `server/cmd/lambda-api` + `lambda-ingest` in the `server/` module (P2-M1) |
| `gun_bot_mobile/` | **Active** (Phase 1 M6–M7) | Flutter app (Riverpod, dio, flutter_webrtc, firebase_messaging) |

Buildable: `gun_bot/`, `server/`, `robot_sim/`, `gun_bot_mobile/`
(local stack: `docs/run-sheet.md`, check with `scripts/e2e.sh`).
`gun_bot_controller/ipc` builds as part of `robot_sim` (Linux);
`server/gun_bot_server/` is a placeholder.
Nothing is deployed to AWS.

---

## Build & run

### M33 firmware (`gun_bot/`)

The only thing currently buildable end-to-end.

```bash
cd gun_bot/m33_firmware/gun_controller
cmake --preset=debug
cmake --build --preset=debug

# Deploy to FRDM-iMX93 via Linux remoteproc on the A55:
# (full workflow in gun_bot/CLAUDE.md)

# ...or one command — build, upload, restart the M33, capture the
# console, crash-check the A55, probe the RPMsg link:
gun_bot/tools/m33.sh deploy
```

Prereqs: Zephyr SDK 0.17.4, toolchain venv at
`~/.mcuxpressotools/.mcux-venv-3.12/bin`. See `gun_bot/CLAUDE.md` for
the full environment and deploy steps, and
[`gun_bot/HOW_TO_DEBUG.md`](./gun_bot/HOW_TO_DEBUG.md) §11 for the
automated deploy loop.

### Other pillars

Local stack (server + DynamoDB Local + Mosquitto + `robot_sim`) and
the app: `docs/run-sheet.md`; one-shot check: `scripts/e2e.sh`.
Per-subproject build/test: `server/CLAUDE.md`, `robot_sim/CLAUDE.md`,
`gun_bot_mobile/CLAUDE.md`, `server/aws/CLAUDE.md` (lint only — no
deploy without the owner's explicit OK).

---

## Inter-core communication

The RPMsg contract between A55 (`gun_bot_controller/`) and M33
(`gun_bot/`) is defined canonically in [`IPC.md`](./IPC.md).
`gun_bot/IPC.md` and `gun_bot_controller/IPC.md` mirror that spec and
add per-side implementation notes.

Do not redefine the wire format in a subproject. Change the canonical
`IPC.md` and bump the protocol `ver` field.

---

## Other docs

- `PLAN.md` — phases & milestones. The execution plan; what we're
  building and in what order. **Check this before starting any new
  milestone.**
- `INFRASTRUCTURE.md` — runtime topology diagrams (Phase 1 + Phase 2
  preview + happy-path sequence). Where every process runs, what
  protocol each link uses.
- `design.md` — full system architecture (MQTT topics, DynamoDB schema,
  mobile workflows). **The source of truth for what MobTurret is.**
- `ARENA.md` — multi-robot PvP arena (edge server, room types,
  controller lease, referee-camera hit detection). Phase 6, but it
  constrains Phase 1–3 design choices.
- `IPC.md` — A55 ↔ M33 RPMsg wire contract.
- **External build trees (outside this repo):** robot A55 Yocto at
  `~/Desktop/autonomous_explorer/imx93-frdm-yocto` (see
  `gun_bot_controller/CLAUDE.md` § Yocto project); edge-server Jetson
  Yocto at `~/Desktop/autonomous_explorer/jetson_orin_nano_perception`,
  SDK `/opt/jetson-perception-sdk` (see `ARENA.md` §13).
- `contracts/` — robot MQTT payload schemas + REST OpenAPI; the
  shared contract that server, `robot_sim` and app are tested
  against. Validate with `contracts/tools/validate.py` (see its
  README).
- `gun_bot/CLAUDE.md`, `gun_bot/IPC.md` — M33 firmware deep-dive.
- `gun_bot/HOW_TO_DEBUG.md` — **the operational playbook for
  deploying and testing M33 firmware on real hardware** (build →
  scp → remoteproc → crash check → console → recovery). Read this
  before you touch the board.
- `gun_bot/SERVO_SETUP.md` — SC15 servo bus bring-up record, SCSCL
  protocol notes, and the **§0 motion safety envelope** (hard caps
  on speed/duration — servos have already been damaged twice).
- `gun_bot/INIT_SOURCE_PROBLEM.md` — root-cause archaeology for the
  LPUART3 baud / SoC-crash / printk problems and their fixes.

---

## Conventions

- **Endianness:** little-endian on the wire (i.MX93 is LE-native).
- **Units:** angles in centi-degrees (`i16`, range ±327.67°), time
  in ms (`u16` or `u32`), temperature in °C (`i8`), battery in mV
  (`u16`), servo position in raw SCSCL units (`u16`, 0–4095).
- **Versions:** protocol changes bump the `ver` byte in the IPC
  header; never silently change payload layouts.
- **Secrets:** device certs, AWS keys, and FCM tokens never go in
  this repo.
