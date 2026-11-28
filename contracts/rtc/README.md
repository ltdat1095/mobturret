# contracts/rtc — real-time plane (Phase 3, **draft v1**)

Wire contract for app ⇄ robot WebRTC sessions (`design.md` §3.3–3.4).
Same rules as the rest of `contracts/`: producers strict, consumers
tolerant, `v` bumps only on breaking changes. Validated by
`../tools/validate.py` together with the MQTT schemas.

> **Draft v1, merged 2026-11-27** from the app-side draft and the
> robot_sim / server implementation. Implemented by `robot_sim`
> (`core/rtc_bridge`, `core/rtc_session`), the server (`internal/rtc`,
> `internal/lease`, dev page `/dev/rtc`) and the app
> (`gun_bot_mobile/lib/features/control/`). Verified end to end by
> `robot_sim/e2e/rtc/run.sh` (aiortc client playing the app). Change
> these files instead of diverging.

| File | What |
|---|---|
| `signal.schema.json` | Canonical signaling message: `hello` / `offer` / `answer` / `candidate` / `bye` |
| `lease.schema.json` | Claim set of the controller lease JWS (`robot_id`, `controller`, `iss`, `exp` in **seconds**, `seq`) |
| `dc-control.schema.json` | Data channel `control`: `aim` (app → robot), `status` (robot → app) |
| `dc-fire.schema.json` | Data channel `fire`: `lease`, `fire` (app → robot); `lease_ack`, `fire_result` (robot → app) |
| `examples/valid`, `examples/invalid` | Fixtures, matched to schemas by filename prefix |

REST side: `POST /turrets/{id}/rtc-session`, `POST|DELETE
/turrets/{id}/lease`, `POST|GET /turrets/{id}/rtc-signal` in
`../http/openapi.yaml`.

## Session flow

```
App                          Server (authority + relay)          Robot (robot_sim / A55)
 │ POST /turrets/{id}/rtc-session ─▶ owner? ONLINE? other holder? → lease, session_id
 │ ◀── {robot_id, session_id, lease, lease_exp_ms, signaling:{type:"relay",url}, ice_servers}
 │ POST url {hello} ───────────────▶ MQTT signal/in ─────────────▶ new peer, creates DCs
 │ GET url?since=N (poll) ◀────────── MQTT signal/out ◀──────────── offer, candidates
 │ POST url {answer}, {candidate} ─▶ MQTT signal/in ─────────────▶
 │ ══════════════ WebRTC up: video ◀── , data channels ⇄ ══════════════
 │ fire: lease (FIRST message) ─────────────────────────────────────▶ verify ES256 locally
 │ ◀─────────────────────────────────────────────────── fire: lease_ack
 │ control: aim @ 20 Hz ────────────────────────────────────────────▶ rate → target (capped)
 │ ◀────────────────────────────────────────────── control: status @ 10 Hz
 │ every 2 s: POST /lease {session_id} ─▶ new lease (seq+1)
 │ fire: lease ─────────────────────────────────────────────────────▶
 │ fire: fire {seq} ────────────────────────────────────────────────▶ rules → M33 / sim
 │ ◀──────────────────────────────────────── fire: fire_result {seq}  (+ evt/fire on MQTT)
 │ leave: aim 0,0 ; bye ; DELETE /lease
```

- **Signaling types** (`rtc-session.signaling.type`; the app branches on
  nothing else):
  - `relay` — the API relays canonical messages over MQTT
    `turret/{id}/signal/{in,out}`. `url` is a path relative to the API;
    `POST` one message, `GET ?since=N` → `{items:[{seq,msg}], next}`.
    Only the current lease holder may use it (409 `LEASE_HELD`). The
    buffer is reset when a session starts. Phase 3 local server.
  - `ws` — the same messages, one per WebSocket text frame (LAN arena
    edge, later the cloud relay after KVS).
  - `kvs` — KVS viewer protocol, translated by the app adapter.
- **The robot is the offerer.** The app opens with `hello`; every
  `hello` makes the robot drop any previous peer and offer again (so
  Reconnect works). The robot creates both data channels: exactly
  `control` (`ordered: false`, `maxRetransmits: 0`) and `fire`
  (`ordered: true`, reliable); the app adopts them by label.
- **Video:** the offer also carries one `sendonly` H.264 video track
  (`m=video`, payload type 96, `profile-level-id=42e01f`
  (Constrained Baseline 3.1), `packetization-mode=1`, no B-frames,
  SPS/PPS repeated on every IDR, IDR every ~2 s and on PLI/FIR). The
  app answers `recvonly` and renders it from `onTrack`. `robot_sim`
  streams 640×360 @ 30 fps, ~1500 kbps (`--video-fps`, `--video-kbps`;
  `--video false` drops the m-line). The robot only encodes while a
  viewer's track is open.
- Candidates are nested: `{"candidate": {"candidate", "sdp_mid",
  "sdp_mline_index"}}`.

## Timing and robot obligations

| What | Value | Who enforces |
|---|---|---|
| `aim` rate | 20 Hz, **also when idle** (zero vector) | app |
| Dead-man: no `aim` received | > 300 ms → robot stops motion (rate 0) | robot |
| Lease TTL | a few seconds (`RTC_LEASE_TTL`, server default 8 s; `exp` in the JWS, Unix **seconds**) | authority |
| Lease renewal | every 2 s via REST, forwarded on `fire` | app |
| Lease expired / never valid | `aim` and `fire` ignored; robot → SAFE (or AUTO if the lease policy says `fallback: ai`) | robot |
| `fire_result` | one per `fire`, same `seq`; app gives up after 2 s | robot / app |
| `status` | 10 Hz on `control` | robot |
| Aim rate cap | full stick = 3000 cdeg/s (30 °/s, inside `SERVO_SETUP.md` §0) | robot |

- `aim.yaw` / `aim.pitch` are **normalised rates** in [-1, 1]
  (+yaw right, +pitch up). The robot maps them onto its own speed cap
  (`gun_bot/SERVO_SETUP.md` §0) and position limits. The app never
  sends absolute angles or speeds (`invalid/dc-control.aim-absolute-angle.json`).
- `aim` with a `seq` not greater than the last used one is dropped
  (the `control` channel is unordered).
- The robot compares the lease `exp` with **wall-clock** (Unix) time,
  never a monotonic boot clock.
- A rejected lease gets `lease_ack {ok:false, reason}`; an already valid
  lease stays in force. `lease` on the `control` channel is ignored.
- After the last `aim`, the turret may still travel for the dead-man
  window plus the target lead (≤ 300 ms of motion + 3°).
- `fire` carries **no target** (`invalid/dc-fire.fire-with-target.json`):
  the robot fires where it is pointing. Fire is accepted only with a
  valid lease, `armed=true`, `mode=MANUAL`, cooldown/ammo/rules OK —
  otherwise `fire_result REFUSED` with the same `refuse_reason`
  codes as `evt/fire`. Every request also produces an `evt/fire` on
  MQTT, as today.
- Mode and armed are **not** set over the data channel; they stay on
  the control plane (`PATCH /turrets/{id}/desired`).

## Open points

- **KVS offer direction:** the canonical flow has the robot (master)
  offer after `hello`; with KVS the viewer normally offers. Settle when
  KVS lands (P2/P3): either the app offers on KVS only, or the robot
  offers to the viewer's client id.
- **Lease holders and the relay buffer live in server memory** (one
  process). They must move to DynamoDB before the API runs on Lambda.
- Issuer key distribution to the robot: today `--lease-pubkey` /
  `LEASE_PUBKEY_FILE` (PEM of the server's ES256 key). Later: JWKS cached
  at provisioning, plus arena edge keys.
- Video: `robot_sim` sends a test pattern until the sim camera
  (3D renderer) is wired in; the real robot will use the VPU encoder
  with the same SDP.
