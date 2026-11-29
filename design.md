# System Architecture Design Document: MobTurret

This document details the system architecture, component communication, data models, and network protocols for **MobTurret** — a robot-tank PvP game: drivable foam-dart tanks on a dual-core SoC, controlled from a mobile app, refereed by an edge arena server.

> **Direction 2026-11-28.** The arena game (`ARENA.md`) is the product;
> robots are **tanks** (differential/track drive + yaw/pitch turret),
> not fixed turrets. The real-time `aim` message carries `throttle` /
> `turn` besides the turret rates (`contracts/rtc/`). Standalone human
> detection is **not** a robot feature (corrected 2026-11-28): robot
> vision finds opponent tanks (markers) for the AI tank; a person in the
> arena is detected by the edge referee cameras (`ARENA.md` §8). In simulation,
> `arena_sim` (robot_sim repo) is the shared world and the stand-in for
> the referee cameras (`contracts/arena/`).

> **Revision 2026-11-27.** Robot ↔ server ↔ client communication was
> redesigned: robot uses MQTT from Phase 1 with desired/reported state
> (no command queue), the app no longer speaks MQTT, real-time
> control + video move to WebRTC, JWT moves to ES256, a controller
> lease defines who may drive a robot, and an **edge arena server**
> tier is added for multi-robot PvP (full design in
> [`ARENA.md`](./ARENA.md)).

---

## 1. System Architecture Overview

The MobTurret system is composed of four pillars:
1. **Edge Robot (FRDM-iMX93):** An asymmetric dual-core SoC running Linux on Cortex-A55 for heavy computing (vision, networking, video) and Zephyr RTOS on Cortex-M33 for real-time motor and actuator control.
2. **Cloud Infrastructure (AWS Serverless & IoT Core):** Accounts, robot ownership, robot control plane in standalone mode, lobby for online play, WebRTC signaling + STUN/TURN via Kinesis Video Streams WebRTC (interim), media storage, push notifications.
3. **Edge Arena Server (Phase 6):** A server on the arena LAN that 2–4 robots join for PvP matches. Game/referee authority, local MQTT broker, signaling, referee-camera hit detection. Runs with or without Internet. See [`ARENA.md`](./ARENA.md).
4. **Mobile Client (Flutter App):** Robot management, telemetry, manual control (WebRTC video + joystick), media gallery, push alerts, and joining arena rooms (`LAN` / `ONLINE` / `MIXED`).

### 1.0 Operating modes

| Mode | Robot's control-plane broker | Authority (lease issuer) |
|---|---|---|
| **Standalone** (Phases 1–5) | Cloud (Mosquitto in Phase 1 dev, AWS IoT Core from Phase 2) | Cloud, on behalf of the owner |
| **Arena** (Phase 6) | Edge arena server | Edge |

The robot keeps **one** control-plane connection at a time, and the
**topic schema is identical** in both modes (§3.2).

### 1.1 High-Level Architecture Diagram
```
 STANDALONE                                         ARENA (Phase 6, see ARENA.md)

 +------------------+   HTTPS/JWT (REST)            +------------------+
 |   Flutter App    |------------------+            |  Flutter App     |  ONLINE: via cloud lobby
 +------------------+                  v            |  (players)       |  LAN:    via edge WS
      ^      ^  push        +--------------------+  +------------------+
      |      |  (FCM/APNs)  |  AWS: API GW +     |        |  ^
      |      +--------------|  Lambda, DynamoDB, |<-------+  |   bridge (outbound mTLS,
      |                     |  S3, SNS, IoT Core,|-----------+   online mode only)
      |  WebRTC             |  signaling, TURN   |<-------------------+
      |  (video + data      +--------------------+                    |
      |   channel)                   ^  MQTT/mTLS          +----------+----------+
      |                              |  (desired/reported, | Edge Arena Server   |
      v                              |   telemetry, events)| broker · game/referee|
 +---------------------------------------------+           | signaling · NTP · GPU|
 |          EDGE ROBOT (FRDM-iMX93)            |           +---+-------+------+---+
 |  A55 Linux  ==RPMsg==  M33 Zephyr -> servos |          MQTT |  MQTT |      | cams
 +---------------------------------------------+           Robot A  Robot B  Referee
                                                                  (2–4 robots)  cameras
```

---

## 2. Component Specifications & Interfaces

### 2.1 Edge Robot Architecture (FRDM-iMX93)
The NXP i.MX93 utilizes heterogeneous asymmetric multiprocessing (AMP). The task separation guarantees safety and split-second responsiveness for hardware control while keeping heavy AI threads isolated.

#### 2.1.1 Cortex-A55 Core (Linux OS)
* **Responsibilities:**
  * Ingest RGB-D USB Camera stream.
  * Run object detection. Standalone: **YOLOv8** human detection. Arena: opponent robots via **ArUco/AprilTag markers** (humans are never targets in Arena mode — `ARENA.md` §8).
  * Extrapolate bounding box coordinates and cross-reference with the **Depth Map** array to compute precise 3D spatial vectors ($x, y, z$) relative to the turret muzzle.
  * Maintain the single MQTT control-plane connection to the current broker (§3.2) and apply desired state.
  * Verify controller leases and enforce rules (armed, cooldown, ammo) before forwarding to the M33 (§3.3).
  * Serve the WebRTC real-time session (video + control data channel) to the current lease holder (§3.4).
* **AI Engine & Frame Rate:** The i.MX93 NPU is an **Arm Ethos-U65 (~0.5 TOPS)**, programmed via TFLite + Vela (TensorRT is NVIDIA-only and does not apply). YOLOv8n INT8 at 640×640 / 30 FPS is at the edge of the NPU's theoretical budget; the target is to be **validated by an early benchmark spike** (`PLAN.md` Phase 4) — fall back to lower input resolution (e.g. 320×320), ~15 FPS, or marker-based detection.

#### 2.1.2 Cortex-M33 Core (Zephyr RTOS)
* **Responsibilities:**
  * Consume real-time kinematics and angular target data.
  * Control **SC15 Serial Bus Servos** via `UART3` interface.
  * Control peripheral firing mechanisms (Relay/MOSFET switching for Nerf flywheel acceleration and pusher actuation).
  * Maintain strict deterministic real-time loops for safe hardware acceleration limits.
  * Enforce the **last-line safety limits** (fire cooldown, slew rate, heartbeat watchdog → SAFE) independently of the A55.

#### 2.1.3 Inter-Core Communication (IPC)
* **Protocol:** **RPMsg (Remote Processor Messaging)** over OpenAMP framework.
* **Mechanism:** Shared memory ring buffers with hardware mailbox interrupts.
  * *A55 to M33 Payload:* Target pitch angle, target yaw angle, fire command bit, system operating state (Auto/Manual/Safe).
  * *M33 to A55 Payload:* Current servo position feedback, thermal telemetry, low-voltage battery status flag.
* Wire contract: [`IPC.md`](./IPC.md). The arena design adds **no** IPC messages (hits are judged by referee cameras).

```
+-----------------------+                     +-----------------------+
|  Cortex-A55 (Linux)   |    Shared Memory    |  Cortex-M33 (Zephyr)  |
|  - Vision Inference   |======[ RPMsg ]=====>|  - SC15 Servo Drivers |
|  - Depth Vector Calc  |<===== Buffer ======='  - Trigger Actuator   |
+-----------------------+                     +-----------------------+
```

### 2.2 Edge Arena Server (Phase 6)
Same Go codebase as the Phase 1 local server (`server/`), with a SQLite repository, room/game service, signaling, local MQTT broker, NTP, and a GPU referee-vision process. **Hardware: NVIDIA Jetson Orin Nano Super** (Yocto image + SDK: `ARENA.md` §13). Full specification: [`ARENA.md`](./ARENA.md).

---

## 3. Communication Protocols & Networking

### 3.1 Three planes

| Plane | Carries | Transport | Path |
|---|---|---|---|
| **Control** (state, slow) | mode, armed, lease, rules, config; reported state; telemetry; events; online/offline | **MQTT/TLS** | Robot ⇄ broker (cloud or edge). The app never speaks MQTT. |
| **Real-time** (fast, never stored) | joystick, fire, live video | **WebRTC** (media + data channels) | App ⇄ robot directly (LAN) or via STUN/TURN (online) |
| **App API** | auth, robots, media, lobby, signaling | **HTTPS REST + WSS** | App ⇄ cloud (or edge in LAN arena rooms) |

Hard rule: **fire and target commands never travel through a stored
queue or the cloud control plane.** They exist only on the real-time
plane, only for the current lease holder, only while `armed=true`.

### 3.2 Control plane — MQTT

* **Broker:** Phase 1 = Mosquitto (docker-compose); Phase 2+ = AWS IoT Core; Arena = edge broker (bridged to IoT Core when online). The robot's topic set is the same everywhere.
* **Authentication:** Robot uses mTLS with a per-robot X.509 certificate from the project CA (`robot_id` is a provisioned UUID, not a MAC address). Phase 1 dev may use per-robot username/password on Mosquitto, but the identity model is the same.

#### 3.2.1 Robot topic hierarchy

| Topic | Publisher → Subscriber | QoS / retained | Purpose |
| :--- | :--- | :--- | :--- |
| `turret/{robot_id}/state/desired` | Authority (server / edge) → Robot | 1, retained | `mode`, `armed`, `lease`, `rules`, `config` — what the robot *should* be |
| `turret/{robot_id}/state/reported` | Robot → Authority | 1, retained | What the robot *is* (applied desired version, mode, armed, controller, errors) |
| `turret/{robot_id}/telemetry` | Robot → Authority | 0 | Battery, temperature, servo positions. Latest value only is persisted. |
| `turret/{robot_id}/status` | Robot (LWT) → Authority | 1, retained | `ONLINE` on connect; broker publishes `OFFLINE` on disconnect |
| `turret/{robot_id}/evt/alert` | Robot → Authority | 1 | Robot fault / health alert (battery low, overtemp, stall, servo fault). Triggers the push pipeline (§4.2). |
| `turret/{robot_id}/evt/fire` | Robot → Authority | 1 | Shot fired (`shot_seq`, `ts_ms`, yaw, pitch, controller) — usage logs, arena attribution |
| `turret/{robot_id}/signal/in`, `signal/out` | Edge ⇄ Robot | 1 | WebRTC signaling for **offline LAN arena** only; online cases use KVS signaling (§3.4.1) |
| `turret/{robot_id}/req/{name}`, `resp/{name}` | Robot ⇄ Server | 1 | Request/response, e.g. `presign` for clip upload |

* **Desired/reported, not commands.** Desired state carries a monotonically increasing `version`; the robot reports the version it applied. Re-delivery is harmless (idempotent) and a robot that reconnects converges to the latest desired state. On AWS the **same topics** run on IoT Core with retained messages; the Device Shadow is deliberately **not** used (its `$aws/things/…/shadow` topics would differ from Mosquitto and the arena edge broker).
* **Online/offline** comes from the broker (LWT / IoT lifecycle events), not from the robot asserting `ONLINE`.

### 3.3 Controller lease
A robot accepts real-time input only from the holder of a valid **lease** — an ES256-signed token `{robot_id, controller, match_id?, iss, exp, seq}` issued by the current authority (cloud in standalone, edge in arena). The robot verifies the signature locally against its trusted issuer keys, so it works offline. Leases are short-lived (≈5 s) and renewed by heartbeat over the WebRTC data channel. Expired / revoked lease → SAFE (or AUTO when the lease policy says `fallback: ai`). Switching human ↔ AI = revoking one lease and issuing another. Details: [`ARENA.md`](./ARENA.md) §5.

### 3.4 Real-time plane — WebRTC (replaces RTSP + raw TCP)
* **One stack for every case:** LAN (host candidates, ~10–30 ms), remote (STUN P2P, TURN fallback, ~50–150 ms).
* **Video:** H.264 encoded by the A55 VPU (GStreamer pipeline → `appsink`) and fed into the robot's WebRTC peer.
* **Data channels:** `control` — unordered / unreliable, for joystick (stale packets dropped); `fire` — ordered / reliable.
* **Lease check:** the first data-channel message presents the lease; the robot drops the session if it is invalid.

#### 3.4.1 Signaling + STUN/TURN provider — **AWS Kinesis Video Streams WebRTC (interim)**
Decided 2026-11-27 as an **interim** choice; expected to be replaced later (coturn or a managed TURN + our own signaling). Everything provider-specific sits behind a `SignalingClient` interface on the robot and in the app, so the swap does not touch the media/data-channel code.

| Piece | Implementation |
|---|---|
| Robot WebRTC peer | **KVS WebRTC C SDK** (`amazon-kinesis-video-streams-webrtc-sdk-c`) — its PeerConnection API is independent of its signaling client |
| Signaling channel | One KVS signaling channel per robot, name = `robot_id`; robot is **master**, app is **viewer** |
| Robot AWS credentials | **IoT Core credentials provider**: robot's X.509 cert → temporary STS creds via a role alias; IAM policy scoped to its own channel (`${credentials-iot:ThingName}`) |
| App AWS credentials | **None.** The app calls `POST /turrets/{id}/rtc-session` (JWT); the backend checks / issues the lease, then returns a **pre-signed viewer WSS URL** + **ICE servers** (from `GetIceServerConfig`, incl. TURN creds) |
| Flutter side | `flutter_webrtc` + a small KVS signaling client over `web_socket_channel` (no official Flutter SDK) |

**Where KVS is used vs not:**

| Case | Signaling | TURN |
|---|---|---|
| Standalone, owner remote | KVS | KVS |
| Standalone, owner on the same LAN | KVS (connection itself is direct via host candidates) | not needed |
| Arena `ONLINE` / `MIXED` (arena online) | KVS (backend issues the viewer URL after the edge grants the lease) | KVS |
| Arena `LAN`, **arena offline** | **Edge** signaling: app ⇄ edge WS ⇄ `turret/{id}/signal/{in,out}` (MQTT) | not needed |

KVS limits to respect: one master per channel, ≤ 10 viewers per channel (fine — one controller per robot; spectators go through a separate path). Billing is per active channel, per signaling message, and per TURN streaming minute.

#### 3.4.2 Exit plan — KVS → self-hosted
Target replacement: **our own signaling** (the same WS ⇄ MQTT `turret/{id}/signal/*` path the edge already uses, hosted in the cloud) + **coturn**. To keep that swap small, these rules apply from day one:

1. **Generic session contract.** `rtc-session` returns `{ lease, signaling: { type: "kvs" | "ws", url }, ice_servers }`. App and robot choose the `SignalingClient` by `type`; nothing else branches on the provider.
2. **Own signaling message format** (offer / answer / candidate JSON) is the canonical one; the KVS client is an adapter that translates. KVS message shapes never leak past the adapter.
3. **ICE servers always come from the backend** — never hard-coded on robot or app.
4. **Authorization is ours, not IAM's:** the lease check on the data channel is what gates control. KVS IAM scoping is an extra layer, not the only one.
5. **Use only signaling + STUN/TURN from KVS.** No KVS ingestion/storage (WebRTC → Kinesis video stream recording); clips stay on the S3 path (§4.2).
6. **Robot WebRTC peer stays** after the swap — the KVS C SDK's PeerConnection is open source and does not depend on AWS.

What the swap then costs: robot/app — config + deleting the KVS adapter; backend — a cloud signaling relay (reusing the edge protocol) and coturn with time-limited credentials (`use-auth-secret`) issued by `rtc-session`; ops — running coturn (public IP, UDP 3478 / TLS 5349, relay port range, monitoring, region close to users). The bulk of the effort is **operating TURN**, not code.
* **Latency target:** < 50 ms control on the LAN (as before). Video glass-to-glass latency is the practical bound for aiming; RTSP players (VLC) typically add 0.5–1 s, which is why RTSP was dropped.

### 3.5 App ⇄ backend
* REST over HTTPS for everything stateful (auth, robots, desired-state changes, media, lobby).
* Live robot state: polling `GET /turrets/{id}` (1 s) in Phase 1; may move to a server WSS push later. The app does **not** use MQTT.
* Push notifications via FCM/APNs.

### 3.6 Authentication & ownership
* **User JWT: ES256** (asymmetric). The cloud signs with a private key; edges and robots verify with the public key (JWKS, cached for offline). HS256 is rejected because verifying it would require copying the signing secret to every edge.
* **Robot provisioning:** at flash time each robot gets `robot_id` (UUID), a device certificate, and a **claim code** (QR on the robot). Only the hash of the claim code is stored server-side.
* **Robot claim:** `POST /turrets/claim {robot_id, claim_code}` binds the robot to the calling user. Knowing a `robot_id` alone is not enough.

---

## 4. Cloud Infrastructure & Serverless Backend

### 4.1 Cloud Infrastructure Diagram
```
 Flutter App ──HTTPS/JWT──▶ API Gateway (REST) ──▶ Lambda ──▶ DynamoDB, S3
             │                                   └─ rtc_session: lease + pre-signed
             │                                      KVS viewer URL + ICE servers
             ──WSS (viewer)──▶ KVS WebRTC signaling channel ◀──WSS (master)── Robot
             ◀═WebRTC═ STUN/TURN (KVS-managed, interim) ═▶ Robot
             ◀─push──────── SNS ──▶ FCM / APNs

 Robot ──X.509──▶ IoT credentials provider ──▶ temporary STS creds (KVS channel only)
 Robot / Edge ──MQTT mTLS──▶ AWS IoT Core ──▶ retained turret/{id}/state/desired|reported (same topics as Mosquitto)
                                         ──▶ Lifecycle events (online/offline)
                                         ──▶ IoT Rules ──▶ Lambda: telemetry_ingest,
                                                                  alert_router,
                                                                  presign (req/resp),
                                                                  match_ingest (Phase 6)
```

### 4.2 Push Notification & Video Storage Workflow
1. **Robot alerts:** the robot publishes `turret/{robot_id}/evt/alert` for faults (battery low, overtemp, stall, servo fault); the IoT Rule Engine invokes `alert_router`, which records it and pushes via **AWS SNS** → **FCM** (Android) / **APNs** (iOS) to the owner.
2. **Game notifications:** room invites, match start and match result are pushed by the game/lobby service through the same SNS path.
3. **Match clips:** the robot already knows `config.video_capture_enabled` from its desired state, so **the robot decides**. On a hit (taken or landed) or at the end of a match it cuts the last ~10 s from its H.264 ring buffer, requests an upload URL on `turret/{robot_id}/req/presign`, receives a pre-signed S3 PUT URL on `resp/presign`, uploads the `.mp4`, and publishes the S3 key; the cloud records it in `SavedMedia` (the app's clip gallery).

---

## 5. Database Architecture (Amazon DynamoDB)

A single-table or optimized multi-table schema layout is used to maximize query throughput with serverless indexing patterns. All data access goes through a repository interface so the edge server can use a SQLite implementation (`ARENA.md` §13).

### 5.1 DynamoDB Tables

#### 5.1.1 `Users` Table
* **Primary Key:** `user_id` (String - UUID)
* **Attributes:** `email` (String), `password_hash` (String), `created_at` (Timestamp), `push_tokens` (String Set — one per device).

#### 5.1.2 `Turrets` Table
* **Primary Key:** `robot_id` (String - provisioned UUID)
* **Attributes:** `owner_id` (String - Reference to `user_id`, empty until claimed), `claim_code_hash` (String), `hw_serial` (String), `status` (String: `ONLINE`, `OFFLINE` — from broker lifecycle), `last_seen` (Timestamp), `desired` / `reported` (Map — authority's copy of the retained MQTT documents), `last_telemetry` (Map), `firmware_version` (String).

#### 5.1.3 `UsageLogs` Table
* **Partition Key (PK):** `robot_id` (String)
* **Sort Key (SK):** `session_start` (Timestamp)
* **Attributes:** `session_end` (Timestamp), `total_duration_sec` (Number), `shots_fired` (Number), `mode_used` (String: `AUTO`, `MANUAL`), `controller` (String).

#### 5.1.4 `SavedMedia` Table
* **Partition Key (PK):** `user_id` (String)
* **Sort Key (SK):** `timestamp` (Timestamp)
* **Attributes:** `robot_id` (String), `s3_uri` (String), `media_type` (String: `SHORT_VIDEO`), `file_size_bytes` (Number).

#### 5.1.5 Arena tables (Phase 6)
`Arenas`, `Matches`, `PlayerStats` — see [`ARENA.md`](./ARENA.md) §12.

---

## 6. Mobile Application Architecture (Flutter)

The mobile application acts as the command center for the physical turret system.

### 6.1 State Management & Architecture Pattern
* **Pattern:** Riverpod 2.x for predictable, immutable state transitions across async events.
* **Network Drivers:**
  * `dio` for REST (API Gateway, or the edge in LAN arena rooms).
  * `web_socket_channel` for signaling (KVS viewer protocol, or edge WS offline) / live room state.
  * `flutter_webrtc` for video + control data channels.
  * `firebase_messaging` for push.
  * No MQTT client in the app.
* **Session transport abstraction:** one "connect to robot session" layer with two backends — cloud (lobby/signaling via cloud) and local (mDNS-discovered edge) — so the control UI is the same for standalone, `LAN`, `ONLINE` and `MIXED`.

### 6.2 Key UI Workflows & Views
* **Authentication View:** Email/password → ES256 JWT, stored in Keychain/Keystore. LAN arena guests get an edge-issued guest token instead.
* **Dashboard:** Robots owned by the user, status from broker lifecycle, latest telemetry. **Claim robot** by scanning the robot's QR claim code.
* **Control Center (Manual Mode):**
  * WebRTC live video.
  * Dual-axis virtual joystick → `control` data channel; fire button → `fire` data channel.
  * Shows lease state (who controls the robot, armed, ammo / cooldown).
* **Play (Arena, Phase 6):** discover LAN arenas (mDNS) or browse online arenas (lobby); create/join rooms of type `LAN` / `ONLINE` / `MIXED`; match HUD (HP, score, ammo, controller human/AI toggle if allowed).
* **Media Gallery View:** Queries `SavedMedia` via API Gateway and plays back alert videos from S3 using pre-signed download URLs.
