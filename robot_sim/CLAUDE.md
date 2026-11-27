# robot_sim — software robot simulator (C++)

**Status: Phase 1 M4 + M5 implemented** (control plane, console,
fault injection, multi-instance), verified against a real Mosquitto
with `e2e/run.sh`. Server-side parts of the M4/M5 "Done when" lines
(`GET /turrets/{id}`, owners) are checked once the Go server joins
(M8).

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
- Phase 3: WebRTC peer + controller lease (`design.md` §3.3–3.4).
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
| `apps/robot_sim/` | `main()` (flags/env, wiring, loop) + `Console` |

Threading: the main loop (50 ms) runs `ControlPlane::poll()` (reconnect,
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
  (when `rules.match_phase` is set and not `LIVE`) → `NO_AMMO` →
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
- Not implemented (later phases): leases, heartbeat-loss → SAFE (needs
  the Phase 3 data channel), `no_fire_on_human` (needs CV), `hp`.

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
├── tests/                   # GoogleTest: DesiredState (+ contracts/ examples), RuleEnforcer, SimTurret, Robot
├── e2e/                     # test broker (same ACL) + run.sh scenario + capture validator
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

# full M4/M5 scenario + contract validation of captured payloads
bash robot_sim/e2e/run.sh            # SKIP_BUILD=1 to reuse robot_sim:dev, --keep to leave it up
```

Root compose (service `robot-sim`, context `./robot_sim`,
`docker/Dockerfile`, entrypoint = `robot_sim`, env `ROBOT_ID`,
`BROKER_URL`, `MQTT_USERNAME`, `MQTT_PASSWORD`; flags override env):

```bash
docker compose up -d dynamodb mosquitto server
docker compose run --rm robot-sim                       # creds from env
docker compose run --rm robot-sim --faults battery_low  # extra flags
```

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
| `--broker` | `BROKER_URL` | `tcp://localhost:1883` |
| `--username` | `MQTT_USERNAME` | robot id |
| `--password` | `MQTT_PASSWORD` | none |
| `--telemetry-hz` | `TELEMETRY_HZ` | 2 (desired `config.telemetry_hz` wins) |
| `--slew-cdeg-s` | `SLEW_CDEG_S` | 3000 |
| `--faults` | `FAULTS` | none; e.g. `battery_low,servo_fault:2` |
| `--ammo` | — | 12 (-1 = unlimited) |
| `--log-level` | `LOG_LEVEL` | info |

`firmware_version` = `robot_sim-<project version>`. Credentials come
from the M3 provisioning script and are **never committed** (the e2e
broker generates throwaway ones per run, in-container).

## Related docs

- [`../design.md`](../design.md) §3 — communication model
- [`../PLAN.md`](../PLAN.md) — M4 / M5 (this sim), R1 / R2 (deferred real robot)
- [`../gun_bot_controller/CLAUDE.md`](../gun_bot_controller/CLAUDE.md) — real A55 side that will reuse `core/`
