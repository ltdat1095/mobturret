# contracts — the shared wire contract

The single source of truth for **what goes over the wire** between the
server, `robot_sim` (and later the real robot), and the app. Each
side tests against these files; none of them redefines the shapes.

| Path | What |
|---|---|
| `mqtt/*.schema.json` | JSON Schema (draft 2020-12) for every robot MQTT payload |
| `mqtt/common.schema.json` | Shared types: `robot_id`, `mode`, `cdeg`, `controller`, `rules`, `config`, error codes |
| `mqtt/examples/valid/` | Payloads that **must** pass — use them as test fixtures |
| `mqtt/examples/invalid/` | Payloads that **must** fail — each pins one rule |
| `http/openapi.yaml` | OpenAPI 3.1 for the M2/M3 REST API; robot state shapes `$ref` the MQTT schemas |
| `rtc/` | **Phase 3 draft:** WebRTC signaling + data-channel messages (`control`, `fire`) — see [`rtc/README.md`](rtc/README.md) |
| `tools/validate.py` | Checks all of the above |

Topic semantics (who publishes, QoS, retained) live in
[`../design.md`](../design.md) §3.2.1. This folder defines payloads.

## Topic → schema

| Topic | Schema | QoS / retained |
|---|---|---|
| `turret/{robot_id}/state/desired` | `state-desired.schema.json` | 1 / retained |
| `turret/{robot_id}/state/reported` | `state-reported.schema.json` | 1 / retained |
| `turret/{robot_id}/telemetry` | `telemetry.schema.json` | 0 / no |
| `turret/{robot_id}/status` (+ LWT) | `status.schema.json` | 1 / retained |
| `turret/{robot_id}/evt/fire` | `evt-fire.schema.json` | 1 / no |
| `turret/{robot_id}/evt/alert` | `evt-alert.schema.json` | 1 / no |
| `turret/{robot_id}/req/*`, `resp/*`, `signal/*` | *later phases* | — |

## Rules

- **Producers are strict, consumers are tolerant.** Schemas use
  `additionalProperties: false` so a producer's tests catch typos and
  sim-only fields. Consumers must ignore unknown fields, so adding an
  **optional** field is not a breaking change.
- **`v` is the payload schema version** (currently `1`). Bump it only
  for breaking changes (removing / renaming a field, changing a type
  or unit, tightening a range). Same spirit as `IPC.md`'s `ver`.
- **Desired state is a full document**, not a patch. The robot applies
  it only if `version` > last applied, then reports `version_applied`.
  The REST `PATCH /turrets/{id}/desired` is a merge on the server
  side; what goes on the wire is always complete.
- **No fire / target on the control plane.** There is deliberately no
  MQTT schema for them; `invalid/state-desired.fire-command.json` keeps
  it that way (`design.md` §3.1). Fire exists only on the WebRTC `fire`
  data channel (`rtc/dc-fire.schema.json`), and carries no target.
- **`rules.ammo_left` is a refill.** The robot sets its magazine to
  that value only when it differs from the previously applied
  desired document. Republishing the same value (retained
  redelivery, a `config` change) does not refill; `reported.ammo_left`
  and `evt/fire.ammo_left` are the live count.
- **`telemetry.fault_flags` bits:** 0 `BATTERY_LOW`, 1 `OVERTEMP`,
  2 `SERVO_FAULT`, 3 `STALL`; others reserved. Each set bit also
  appears in `reported.errors[]` with the same code.
- **Rejected desired documents** show up as a `DESIRED_REJECTED`
  entry in `reported.errors[]`, with `version` when the robot could
  read it. `version_applied` stays unchanged.
- **Units follow repo conventions** (`../CLAUDE.md`): centi-degrees,
  ms, mV, °C, raw SCSCL positions.

## Claim QR code

The QR on each robot (and the `CLAIM_QR` line printed by
`server/cmd/provision`) is a compact JSON object, UTF-8, no
whitespace required:

```json
{"robot_id":"<uuid>","claim_code":"<26 chars, A-Z2-7>"}
```

Readers take `robot_id` and `claim_code` and ignore unknown keys;
those two fields are the body of `POST /turrets/claim`
(`http/openapi.yaml`).

## Validate

No local install needed:

```bash
docker run --rm -v "$PWD/contracts:/contracts:ro" python:3.12-slim sh -c \
  "pip install -q jsonschema referencing openapi-spec-validator pyyaml && \
   python -I /contracts/tools/validate.py /contracts"
```

(Git Bash on Windows: prefix with `MSYS_NO_PATHCONV=1`.)

Run it after any change here; CI will run it too (M8).

## Changing a contract

1. Edit the schema, add/adjust examples (one invalid example per new
   rule), run the validator.
2. If it's breaking, bump `v` and note it in the commit message.
3. Update server, `robot_sim` and app in the same change set.
