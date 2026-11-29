# ARENA.md — Multi-robot PvP arena design

**Status: the product's core.** Being built in simulation first
(2026-11-28): `arena_sim` = shared world + stand-in referee,
`robot_sim --arena` = tanks, `server/internal/game` = rooms / HP /
score, app Play screens. Contracts: `contracts/arena/` (sim world,
referee hits) and `/rooms` in `contracts/http/openapi.yaml`. Real
hardware (track motors, referee cameras) follows.

Companion docs: [`design.md`](./design.md) (system architecture —
§3 is the shared communication model this file builds on),
[`PLAN.md`](./PLAN.md) (Phase 6), [`IPC.md`](./IPC.md) (A55 ↔ M33).

---

## 1. Scope & locked requirements

| Requirement | Decision |
|---|---|
| Game type | **PvP** — MobTurret **tanks** (track drive + yaw/pitch turret) shoot each other |
| Driving | App: left stick = throttle/turn, right stick = turret; `aim` message on the `control` channel, one dead-man for both |
| Match size | **2–4 robots** |
| Who controls a robot | **Hybrid** — a human player (app) *or* the robot's own AI; can switch mid-match |
| Topology | Robots + edge server on the **same LAN** at the arena |
| Internet | Arena runs in **online** *or* **offline** mode |
| Room types | Player chooses when creating a room: **`LAN`**, **`ONLINE`**, **`MIXED`** |
| Hit detection | **Referee camera system** — fixed cameras, CV on the edge server |

---

### Simulation (before hardware)

```
robot_sim A ─┐  sim/arena/{id}/input (applied drive + turret), /fire   ┌─ arena_sim: hull physics, collisions,
robot_sim B ─┼──────────────────────────────────────────────────────▶ │  darts, hit detection (stand-in for the
             │ ◀────────────── sim/arena/world @ 30 Hz ──────────────── │  arena + referee cameras)
             │                                                         └─▶ arena/referee/hit, /poses
             │ ◀── state/desired rules (hp, match_phase, ammo) ── Edge game service ◀┘ (RefereeSource)
             └── WebRTC video (rendered from own pose) + data channels ──▶ app of each player
```

The edge game service consumes hits only through `RefereeSource`, so the
same code runs against arena_sim and, later, the referee cameras. Each
robot renders its own camera (the camera is a robot sensor); arena_sim
never streams video.

## 2. Operating modes of a robot

| Mode | Robot's broker / authority | Used for |
|---|---|---|
| **Standalone** | AWS IoT Core / cloud | One owner, one robot (Phases 1–5) |
| **Arena** | Edge server (local Mosquitto/EMQX) | Matches at an arena (Phase 6) |

The robot has **exactly one control-plane connection at a time**, and
the **topic schema is identical** in both modes (`design.md` §3.2).
Switching mode = switching broker endpoint + trusted issuer keys.
Robot code paths do not fork.

---

## 3. Topology

```
                         ┌──────────────────── CLOUD (AWS) ─────────────────────┐
 App (ONLINE player) ───▶│ Auth (ES256 JWT) · Lobby API · rtc_session           │
                         │ KVS WebRTC: signaling + STUN/TURN (interim)          │
                         │ Arenas / Matches / PlayerStats tables                │
                         └───────────────┬──────────────────────────────────────┘
                                         │ edge keeps ONE outbound mTLS link
                                         │ (MQTT bridge) — no inbound ports
                         ┌───────────────▼──────────── EDGE SERVER ─────────────┐
 App (LAN player) ──WS──▶│ Room/Game service (referee authority, lease issuer)  │
                         │ MQTT broker · Signaling · NTP/chrony · SQLite        │
                         │ Referee vision (GPU) · Arena e-stop · Replay buffer  │
                         └──┬───────────┬───────────┬───────────┬───────────────┘
                     MQTT   │           │           │           │  PoE / USB
                         Robot A     Robot B     Robot C     Referee cams ×2–4

 Real-time (video + control): WebRTC, app ↔ robot
   LAN player    → host candidates, direct on the LAN   (~10–30 ms)
   ONLINE player → STUN P2P, else TURN in the cloud     (~50–150 ms)
```

---

## 4. Room types

| Type | Who can join | Join path | Needs arena Internet? |
|---|---|---|---|
| `LAN` | Players physically at the arena | mDNS discovery → edge WS | No |
| `ONLINE` | Remote players only | Cloud lobby → cloud signaling relay → edge | **Yes** |
| `MIXED` | Both | Either path | **Yes** (for the remote players) |

- Room type is chosen by the player creating the room and is
  **shown on the match record** (latency advantage of LAN players is
  disclosed, not compensated).
- **Rules are identical across room types** (cooldown, ammo, hit
  points) and are enforced **on the robot**, so a modified app cannot
  bypass them.
- If the arena loses Internet during an `ONLINE`/`MIXED` match:
  remote players' leases expire → **AI takes over** their robots
  (or the match pauses — per room rule `on_disconnect: AI | PAUSE`).
  LAN players continue. Results are queued and uploaded later.

### Room / match lifecycle (edge-authoritative)

```
LOBBY → READY_CHECK → COUNTDOWN → LIVE ⇄ PAUSED → ENDED → (SYNCED)
```

`SYNCED` = result accepted by the cloud (idempotent on `match_id`
UUID). An offline arena stays at `ENDED` until it reconnects.

---

## 5. Control authority — the controller lease

The core concept. It is introduced in **Phase 1** (single robot) so
the arena only adds a second issuer.

- A robot has **one authority** at a time: the cloud (standalone) or
  the paired edge (arena).
- The authority issues a **lease** to exactly one controller:
  ```
  { robot_id, controller: "user:<id>" | "guest:<id>" | "ai",
    match_id?, iss: "cloud" | "edge:<edge_id>", exp, seq }
  ```
  signed **ES256**. TTL is short (≈5 s) and renewed by heartbeat
  over the WebRTC data channel (≈1 s).
- The robot **verifies the signature locally** against its trusted
  issuer keys (cloud key + keys of paired edges). No round-trip →
  works offline.
- **Human ↔ AI switch** = the authority revokes one lease and issues
  another (`controller: "ai"` → robot runs AUTO).
- Lease lost (expired, revoked, link down) → robot goes **SAFE**, or
  **AUTO** if the current lease policy says `fallback: ai`.

---

## 6. Rules: edge decides, robot enforces

Real-time control **does not pass through the edge** (latency). The
edge pushes **constraints** into the robot's desired state; the robot
enforces them and reports events.

`turret/{robot_id}/state/desired` (written by the authority):

```json
{
  "mode": "MANUAL | AUTO | SAFE",
  "armed": true,
  "lease": "<signed lease>",
  "rules": { "match_phase": "LIVE", "ammo_left": 12,
             "fire_cooldown_ms": 500, "hp": 3,
             "no_fire_on_human": true },
  "config": { "video_capture_enabled": false }
}
```

The robot does **not** know game logic (teams, scoring). It knows
only: who may control it, whether it may fire, how often, how many
times. Scoring lives on the edge.

Robot → edge events: `turret/{id}/evt/fire`
`{ shot_seq, ts_ms (edge-synced clock), yaw_cdeg, pitch_cdeg, controller }`.

---

## 7. Hit detection — referee camera system

Decided: hits are judged by **computer vision on the edge**, from
fixed referee cameras. No hit sensors on the robots (so **no IPC
change** for hits).

### Inputs

| Input | Source |
|---|---|
| Referee video | 2–4 fixed cameras around the arena, calibrated to an arena frame |
| Robot poses | **ArUco / AprilTag** markers on each robot (several faces) |
| Shooter identity | **Per-robot dart colour** + `evt/fire` timestamps and muzzle pose |
| Clock | All robots + cameras synced to the edge's NTP/chrony (or PTP) |

### Pipeline (edge, GPU)

1. Track robot poses from markers (also gives the AI and spectators
   a ground-truth arena map).
2. Detect and track darts (colour + motion).
3. **Hit** = dart track intersects a robot's hit-zone volume.
4. **Attribution** = dart colour → shooter; cross-checked against
   `evt/fire` (time window + back-projected trajectory to the
   shooter's muzzle pose). Output carries a confidence score.
5. Low-confidence hits → **referee review** (replay clip in the
   operator UI) or discard, per room rule.
6. Edge updates `rules.hp` / score, publishes room events.

### Constraints to verify (spike before Phase 6)

- A Nerf dart moves ~20–30 m/s → ~0.3–0.5 m per frame at 60 fps.
  Likely needs **≥120 fps** global-shutter cameras, or impact
  detection (dart contact/stop) instead of full flight tracking.
- Edge needs a **GPU** — **chosen: Jetson Orin Nano Super** (§13).
  Sizing (camera count × fps) still to be spiked on it.
- Optional later: an M33-side `MSG_FIRE_DONE` with the actual
  pusher-actuation time, for tighter attribution. Adding a message
  ID needs no `ver` bump (see `IPC.md` §Versioning).

### Safety use of the referee cameras

Referee vision also detects **people inside the arena boundary** →
edge sets `armed=false` on all robots (global hold-fire) until clear.

---

## 8. Safety (non-negotiable)

1. **AI never targets humans.** AUTO targets opponent robots
   (markers) only — robots have no person detection at all; the
   referee cameras detect people and the edge sets `no_fire_on_human`
   to hold fire if a person is in
   the robot's line of fire.
2. **Arena e-stop**: `arena/{arena_id}/estop` (retained, QoS 1) →
   every robot SAFE immediately. Physical e-stop button on the edge.
3. **Heartbeat chain**: robot → SAFE if it loses the edge for >1 s;
   M33 → SAFE if it loses the A55 heartbeat (`MSG_HEARTBEAT`,
   `IPC.md`).
4. Final rate/cooldown limits are enforced on the **M33**, not only
   on the A55.

---

## 9. Identity, pairing, trust (works offline)

| Party | Credential | Verified by |
|---|---|---|
| Robot | X.509 cert from the project CA (provisioned per robot, `robot_id` = UUID, not MAC) | Cloud (IoT Core), edge (CA cert cached) |
| Edge server | X.509 cert from the project CA, issued when the arena is **registered online once** | Cloud, robots |
| Online player | Cloud ES256 JWT | Edge (cloud JWKS cached) |
| LAN guest | Edge-issued guest token (QR on the edge screen) | Edge, robot (via lease) |

- **Robot joins an arena**: discovers `_mobturret-arena._tcp` via
  mDNS → owner approves in the app (online) or by a physical
  pairing action on the robot (offline) → robot adds the edge's key
  to its trusted issuers and switches broker.
- First-time arena registration requires Internet; afterwards the
  arena can run fully offline.

---

## 10. Topics added by the arena

Robot-scoped topics are unchanged (`design.md` §3.2). The arena adds:

| Topic | Publisher → Subscriber | QoS / retained | Purpose |
|---|---|---|---|
| `arena/{arena_id}/estop` | Edge → robots | 1, retained | Global stop |
| `arena/{arena_id}/rooms/{room_id}/state` | Edge → apps, cloud | 1, retained | Type, slots, players, phase, rules, score |
| `arena/{arena_id}/rooms/{room_id}/events` | Edge → apps, cloud | 1 | Hits, kills, disconnects, controller switches |
| `arena/{arena_id}/status` | Edge → cloud | 1, LWT | Arena online/offline |

Apps don't speak MQTT: LAN apps get room state over the edge's
WebSocket; online apps through the cloud lobby/signaling WebSocket.

---

## 11. Online-player join flow

Signaling + STUN/TURN use **AWS Kinesis Video Streams WebRTC** as an
**interim** provider (`design.md` §3.4.1) — one KVS signaling
channel per robot, robot = master, app = viewer.

```
App ──POST /arenas/{a}/rooms/{r}/join (JWT)──▶ Cloud lobby
Cloud ──MQTT arena/{a}/req──▶ Edge: check room type/slots, assign robot,
                                     issue lease (controller=user:<id>)
Edge ──reply──▶ Cloud: GetIceServerConfig + pre-sign KVS viewer URL
Cloud ──200 {robot_id, lease, signaling:{type:"kvs", url}, ice_servers}──▶ App
App ⇄ KVS signaling channel (robot_id) ⇄ Robot (master, IoT-cert creds)
App ⇄════════ WebRTC (STUN / KVS TURN) video + data channels ════════⇄ Robot
```

**Offline LAN** rooms can't reach KVS, so the edge provides
signaling itself: app ⇄ edge WS ⇄ `turret/{id}/signal/{in,out}`
(MQTT) ⇄ robot; no TURN needed on the LAN. The robot therefore runs
two `SignalingClient` implementations (KVS, edge) over one WebRTC
peer. While the arena is online, LAN players may use either path;
the default is **KVS for every player when online** (one code path),
**edge only when offline**.

---

## 12. Cloud additions (Phase 6)

- Tables: `Arenas` (arena_id, owner_id, edge cert id, status,
  robot_ids), `Matches` (match_id, arena_id, room_type, players,
  result, synced_at), `PlayerStats`.
- APIs: arena registration, lobby (list arenas/rooms, join),
  match-result ingest (IoT rule on the bridged result topic).
- `rtc_session` endpoint: verifies lease, calls `GetIceServerConfig`,
  returns a pre-signed KVS viewer URL (already needed in Phase 3).
- Signaling + TURN: **KVS WebRTC (interim)**; one channel per robot.
- Optional spectator SFU (don't fan out from the robots).

**Uplink budget:** each remote player's video ≈1.5–3 Mbps →
4 online players ≈ **12 Mbps upload** from the arena, before
spectators.

---

## 13. Edge server software

**Hardware: NVIDIA Jetson Orin Nano Super** (decided 2026-11-28). Its
Linux image is a separate Yocto project on the dev machine:

| What | Where |
|---|---|
| Yocto tree (`meta-tegra`, `meta-ros`, `meta-perception`) | `~/Desktop/autonomous_explorer/jetson_orin_nano_perception/` |
| Build | `…/build` (MACHINE=`jetson-orin-super`, DISTRO=`nano-perception`, image `jetson-orin-perception`) |
| Installed SDK | `/opt/jetson-perception-sdk` (aarch64, gcc 13.4, glibc 2.39, ROS2 Humble FastDDS, CUDA) |

Do not use this SDK for the i.MX93 robot — see
`gun_bot_controller/CLAUDE.md` § Yocto project.

Built from the same Go codebase as the Phase 1 local server
(`server/`): same handlers, a **SQLite** repository implementation
next to the DynamoDB one behind the same interface, plus the
room/game service, signaling, and the referee-vision process.

---

## 14. Open questions

- ~~Edge hardware~~ — Jetson Orin Nano Super (§13). Referee camera model / fps / count still open.
- Flight-tracking vs impact-detection for darts (spike result).
- Hit-zone definition on the robot body; HP / scoring rules.
- Can AI robots use the edge's ground-truth robot poses, or only
  their own camera? (Fairness vs AI quality.)
- Long-term replacement for KVS WebRTC (coturn + own signaling vs
  a managed TURN provider). KVS is the interim choice (2026-11-27).
- Spectator streaming: referee cams only, or robot POV too?
