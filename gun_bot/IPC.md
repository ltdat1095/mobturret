# gun_bot IPC — M33 side

This file mirrors the canonical A55 ↔ M33 RPMsg contract at
[`../IPC.md`](../IPC.md). Read that first for the wire format,
message IDs, payload layouts, and versioning rules.

This file is the **M33-side implementation map**: which messages the
M33 firmware currently handles, which it sends, and any M33-specific
behaviour the canonical spec doesn't capture.

## Status (2026-11-29)

Implemented in `m33_firmware/gun_controller/src/ipc.c` (frames, CRC,
seq, handlers) + `src/main.cpp` (servo thread). Verified on the board
with `gun_bot_controller/tools/ipc_tool.py selftest` (15/15), run by
`gun_bot/tools/m33.sh deploy` on every deploy.

| Message | State |
|---|---|
| `PING` → `ACK` + `PONG`, `HEARTBEAT`, `MODE`, `CONFIG`, `EMERGENCY_STOP` | ✅ |
| `SET_TARGET`, `FIRE` | ⏳ answered `ACK_UNSUPPORTED` (no angle calibration yet) |
| `SERVO_JOG` (0x0010, bring-up) | ✅ wheel-mode steps inside the `SERVO_SETUP.md` §0 envelope, `MODE_MANUAL` only, ≤ 20 steps per M33 boot, torque off afterwards. `ipc_tool.py jog <id> <±1> <steps>` |
| `SET_RATE` (0x0011, joystick) | ✅ held \|yaw\| ≥ 0.2 → repeated §0 envelope steps on servo ID 2 (+yaw = right), dead-man 150 ms, no 20-step cap (option (a), 2026-11-29: not calibrated beyond §0), 3 consecutive bus errors / not-stopped / delta / overtemp → stop + torque off + `ALERT_STALL`, latched until `MODE`. ~3.5 steps/s. `ipc_tool.py rate <yaw> <s>` |
| `SERVO_DIAG` | ✅ 1 Hz per present servo (pos/load/voltage/temp), read-only |
| `HEARTBEAT` (out), `ALERT_SEQ_GAP`, `ALERT_WATCHDOG` (→ SAFE) | ✅ periodic traffic only while the host is active (rpmsg_char queues unboundedly with no reader) |
| `TELEMETRY` | ⏳ needs the yaw/pitch mapping |

Voltage abort (§0.3 #6) is not enforced: the bench servo reports 9.9 V
with error bit 0 set; the user accepted the supply (2026-11-29).

The tables below are the planned handler map.

## Inbound (A55 → M33)

| `msg_id` | Name | M33 handler | Notes |
|---:|---|---|---|
| `0x0001` | `MSG_SET_TARGET` | `on_set_target()` | Slew rate-limited per servo (planned); clamped to safe yaw/pitch range |
| `0x0002` | `MSG_FIRE` | `on_fire()` | Enforces 250 ms hardware cooldown between shots |
| `0x0003` | `MSG_MODE` | `on_mode()` | `MODE_SAFE` zeroes all servo torque |
| `0x0004` | `MSG_HEARTBEAT` | `rpmsg_rx_thread` | Resets watchdog timer |
| `0x0005` | `MSG_CONFIG` | `on_config()` | Persists to non-volatile storage on next reboot |
| `0x0006` | `MSG_EMERGENCY_STOP` | `on_estop()` | Always FLAG_ACK; cancels in-flight `MSG_FIRE`; safe pose |
| `0x0007` | `MSG_PING` | `on_ping()` | Replies with `MSG_PONG` using the same `seq` |

Unknown `msg_id` → reply `MSG_ACK` with `status = ACK_UNSUPPORTED`.
Malformed payload → reply with `status = ACK_BAD_PAYLOAD`,
`detail = offset of first invalid byte`.

## Outbound (M33 → A55)

| `msg_id` | Name | Cadence | Notes |
|---:|---|---|---|
| `0x0081` | `MSG_TELEMETRY` | 10 Hz | Filled from servo feedback + on-board sensors |
| `0x0082` | `MSG_ACK` | on demand | Replies to any FLAG_ACK message |
| `0x0083` | `MSG_ALERT` | event-driven | See `code` values in `../IPC.md` |
| `0x0084` | `MSG_PONG` | on demand | Carries the `seq` of the triggering `MSG_PING` |
| `0x0085` | `MSG_SERVO_DIAG` | on stall / 1 Hz | Per-servo health dump |

## M33-specific notes

- **Boot state:** M33 advertises a `MSG_HEARTBEAT` once per second
  from `main()` until it sees a host heartbeat. Once a heartbeat is
  received, the watchdog timer starts; `ALERT_WATCHDOG` fires after
  3 s of silence.
- **Hardware cooldown:** `MSG_FIRE` requests that arrive within
  250 ms of a previous accepted fire are rejected with
  `MSG_ACK { status = ACK_BUSY }`.
- **Safe pose:** on `MSG_EMERGENCY_STOP` or `MSG_MODE = MODE_SAFE`,
  yaw/pitch servos move to `SAFE_YAW_CENTIDEG` / `SAFE_PITCH_CENTIDEG`
  (defined in `src/servo/safe_pose.h`).
- **Servo discovery:** the SC15 ping at boot uses broadcast ID `0xFE`
  at 1 Mbaud. Discovery runs once and populates `servo_id_table[]`;
  re-discovery is triggered by `MSG_CONFIG` flag bit 1 (reserved for
  this — see `../IPC.md` versioning rules).

## Versioning

When `../IPC.md` bumps `ver`, update the `PROTOCOL_VER` constant in
`src/ipc.h` and rebuild. The M33 must reply with `ACK_UNSUPPORTED` to
any inbound frame whose `ver` is higher than its own.
