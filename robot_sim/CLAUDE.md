# robot_sim — software robot simulator (C++)

**Status: planned (Phase 1 M4–M5).** Nothing is built yet.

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
  §3.2.1 (`state/desired`, `state/reported`, `telemetry`, `status`
  LWT, `evt/*`, `req/resp`). Payload schemas live in
  [`../contracts/`](../contracts/) (to be written before M3/M4).
- Phase 3: WebRTC peer + controller lease (`design.md` §3.3–3.4).
- Phase 6: arena edge broker, multiple instances (`ARENA.md`).

Server and app must **not** be able to tell `robot_sim` from a real
robot. No sim-only topics, no sim-only fields on shared topics.

Same safety rule as the real robot: **fire / target are never
accepted from MQTT** (`design.md` §3.1).

---

## Architecture — written to be reused by the real robot

```
            ┌──────────────── core/  (reused by real cloud_bridge) ───────────────┐
 MQTT  ◀──▶ │ ControlPlane   — one MQTT connection, LWT, reconnect               │
            │ DesiredState   — apply only newer `version`, report applied version│
            │ RuleEnforcer   — mode, armed, cooldown, ammo; e-stop; heartbeat    │
            │ TelemetryPub   — 1–10 Hz from backend readings                     │
            │ LeaseVerifier  — ES256 lease check (Phase 3)                       │
            │ RtcSession     — WebRTC peer + SignalingClient (Phase 3)           │
            └──────────────────────────────┬──────────────────────────────────────┘
                                           │ TurretBackend (interface)
                       ┌───────────────────┴───────────────────┐
                 sim/SimTurret                      (later, real robot)
                 virtual kinematics,               RpmsgTurret → M33 via rpmsg_char
                 battery, temp, faults             or RosTurret → gun_controller
```

```cpp
// core/include/mobturret/turret_backend.hpp (sketch)
struct TurretReading {
  int16_t yaw_cdeg, pitch_cdeg;     // centi-degrees (repo convention)
  uint16_t batt_mv; int8_t temp_c;
  uint32_t fault_flags;
};
class TurretBackend {
 public:
  virtual ~TurretBackend() = default;
  virtual void set_mode(Mode m) = 0;                 // MANUAL / AUTO / SAFE
  virtual void set_target(int16_t yaw, int16_t pitch) = 0;
  virtual bool fire(uint16_t duration_ms) = 0;       // false if refused
  virtual void emergency_stop() = 0;
  virtual TurretReading read() = 0;
};
```

When the real robot comes back, `cloud_bridge` = `core/` + a real
`TurretBackend`. The sim proves `core/` first.

---

## Virtual turret model (`sim/`)

Defaults are taken from the real hardware so behaviour is plausible;
all are flags.

| Parameter | Default | Source |
|---|---|---|
| Slew rate | 3000 cdeg/s (30°/s) | Below the measured safe envelope (~37°/s, `../gun_bot/SERVO_SETUP.md` §0) |
| Yaw / pitch range | ±9000 / −1500…+4500 cdeg | Placeholder until the mechanism is final |
| Fire cooldown | 250 ms | `../IPC.md` (M33 hardware cooldown) |
| Ammo | 12 | Placeholder (arena rules override via desired `rules`) |
| Battery | 12600 mV → linear drain | Placeholder (3S pack) |
| Temperature | ambient + load-dependent rise | Placeholder |
| Heartbeat loss → SAFE | 1 s | `../ARENA.md` §8 |

### Fault injection (flags or console)

`disconnect <sec>` (drop MQTT, exercises LWT/OFFLINE + reconnect
convergence), `battery_low`, `overtemp`, `servo_fault <id>`,
`stall`. Faults surface exactly like real faults would (telemetry
flags, `evt/alert`, `reported.errors`).

### Local console (Phase 1 only)

Until the Phase 3 WebRTC data channel exists, a stdin console drives
the real-time inputs that would come from the lease holder:
`target <yaw_cdeg> <pitch_cdeg>`, `fire [ms]`, `estop`. This replaces
the `ros2 topic pub` testing described for the real robot. It is
**local only** — never exposed over MQTT.

---

## Planned layout

```
robot_sim/
├── CMakeLists.txt
├── CMakePresets.json        # debug / release (Linux, Docker)
├── core/                    # reusable control-plane library (see above)
│   ├── include/mobturret/
│   └── src/
├── sim/                     # SimTurret + fault injection
├── apps/robot_sim/          # main(): flags/env, console, wiring
├── tests/                   # GoogleTest: DesiredState, RuleEnforcer, SimTurret
└── docker/Dockerfile        # Ubuntu 22.04 build + runtime image
```

## Dependencies (planned)

| Lib | Why |
|---|---|
| CMake ≥ 3.22, C++17 | Matches what the Yocto SDK will build for the A55 |
| `paho-mqttpp3` (+ `paho.mqtt.c`) | MQTT client; same lib planned for the real `cloud_bridge` |
| `nlohmann_json` | JSON payloads |
| `spdlog` | Logging |
| `CLI11` | Flags |
| GoogleTest | Unit tests |
| Phase 3: KVS WebRTC C SDK, GStreamer (`videotestsrc` + overlay) | Same WebRTC peer as the real robot (`design.md` §3.4.1) |

Avoid anything the Yocto image is unlikely to have, so `core/` stays
portable to the A55.

## Build & run (target)

Primary path is **Docker** (the dev machine is Windows; the robot is
Linux):

```bash
docker compose up -d dynamodb mosquitto server
docker compose run --rm robot-sim \
  --robot-id <uuid> --broker tcp://mosquitto:1883 \
  --username <robot_user> --password <robot_pass>
```

Native Linux / WSL2:

```bash
cmake --preset=debug && cmake --build --preset=debug
ctest --preset=debug
./build/debug/apps/robot_sim/robot_sim --robot-id <uuid> --broker tcp://localhost:1883
```

Multiple robots (arena testing): run several instances with
different `--robot-id` (compose services `robot-sim-1..4`).

## Config

Flags with env fallbacks: `ROBOT_ID`, `BROKER_URL`, `MQTT_USERNAME`,
`MQTT_PASSWORD`, `TELEMETRY_HZ` (default 2), `SLEW_CDEG_S`,
`FAULTS`. Credentials come from the M3 provisioning script and are
**never committed**.

## Related docs

- [`../design.md`](../design.md) §3 — communication model
- [`../PLAN.md`](../PLAN.md) — M4 / M5 (this sim), R1 / R2 (deferred real robot)
- [`../gun_bot_controller/CLAUDE.md`](../gun_bot_controller/CLAUDE.md) — real A55 side that will reuse `core/`
