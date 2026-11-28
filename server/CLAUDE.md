# server — Cloud backend subproject

**Status: Phase 1 local server (M1–M3) built; Phase 2 P2-M1 (Lambda
entry points) built** — Go module at `server/` (`cmd/server`,
`cmd/devinit`, `cmd/provision`, `cmd/lambda-api`, `cmd/lambda-ingest`,
`internal/…`). `gun_bot_server/` is still a placeholder. Setup and
commands: [Phase 1 — run it](#phase-1--run-it),
[Phase 2 — Lambda](#phase-2--lambda-p2-m1).

Serverless AWS backend for MobTurret. Receives telemetry and alerts
from the edge robot via AWS IoT Core, fans them out to the Flutter
mobile app via push notifications, and exposes a REST API for the
mobile app's auth, device management, and media gallery.

## Layout

| Subfolder | Role |
|---|---|
| [`./aws/`](./aws/) | **CloudFormation** templates — every AWS resource (API Gateway, Lambdas, DynamoDB tables, IoT things, SNS topics, S3 buckets, IAM roles, etc.) is declared here as code. |
| [`./gun_bot_server/`](./gun_bot_server/) | **Go Lambda functions** — `go.mod` workspace, one binary per handler (auth, telemetry ingest, alert router, presign upload, media list, …). Source of truth for handler behaviour. |

CloudFormation references Go binaries via S3 — the build pipeline
zips each handler and uploads to a deploy bucket; the templates
reference that bucket. See [`./aws/CLAUDE.md`](./aws/) for the
exact `Code` wiring and [`./gun_bot_server/CLAUDE.md`](./gun_bot_server/)
for the build / upload flow.

## Responsibilities (per `design.md` §4)

- **API Gateway + Lambda** — JWT-authenticated REST API for the
  Flutter app (login, list turrets, fetch telemetry, list saved
  media).
- **DynamoDB** — tables for `Users`, `Turrets`, `UsageLogs`,
  `SavedMedia` (schemas in `design.md` §5).
- **S3** — short-video alert clips uploaded from the A55 via
  pre-signed URLs.
- **IoT Core + Rule Engine** — MQTT topic ingest, route alert
  events to a notification Lambda.
- **SNS → FCM / APNs** — push notifications when an alert fires.

## Lambda handlers

| Handler | Trigger | Role |
|---|---|---|
| `auth` | API Gateway | Issue ES256 JWTs for the Flutter app; publish the public key as JWKS (edges/robots verify offline) |
| `telemetry_ingest` | IoT Rule (`turret/+/telemetry`) | Persist telemetry to DynamoDB |
| `alert_router` | IoT Rule (`turret/+/evt/alert`) | Record alert + push notification (the robot decides clip capture itself — `design.md` §4.2) |
| `presign_upload` | IoT Rule (`turret/+/req/presign`) → reply on `resp/presign` | Hand the A55 a pre-signed S3 PUT URL for video clip upload |
| `media_list` | API Gateway | Query `SavedMedia` and return pre-signed GET URLs |
| `rtc_session` | API Gateway `POST /turrets/{id}/rtc-session` | Check/issue controller lease, call KVS `GetIceServerConfig`, return pre-signed KVS viewer WSS URL + ICE servers (Phase 3; KVS is interim — `design.md` §3.4.1) |

See [`./gun_bot_server/CLAUDE.md`](./gun_bot_server/) for the
per-handler code map.

## Local dev runtime

- **HTTP framework:** Gin
- **CORS:** **`github.com/gin-contrib/cors`** — the Flutter app hits
  the API from a different origin (Android emulator `10.0.2.2`,
  physical device on LAN). Without CORS, the browser preflight
  blocks. Permissive in dev (allow `*`); locked-down in prod (allow
  the deployed API Gateway origin only).
- **UUIDs:** **`github.com/google/uuid`** — generates `user_id`
  (PK in `Users` table, M2) and `request_id` (per-request log
  correlation). Tiny dep, used everywhere.
- **Config loader:** **Viper** (`github.com/spf13/viper`) — reads
  `.env` (dev) and environment variables (prod / Lambda; env wins).
  Loaded once at start-up (no `WatchConfig` live reload — restart to
  apply). Every key is documented in `.env.example` (`PORT`,
  `JWT_PRIVATE_KEY_FILE`, `DYNAMODB_ENDPOINT`, table names, MQTT, …).
- **Logger:** **Zap** (`go.uber.org/zap`) — structured, leveled,
  high-performance. JSON encoder in prod (`LOG_FORMAT=json`),
  console encoder in dev (`LOG_FORMAT=console`). Every request gets
  a request ID via Gin middleware; handlers log via
  `logger.With(zap.String("request_id", id))`.
- **DI:** **Google Wire** (`github.com/google/wire`) — compile-time
  DI. Provider functions in `internal/wire/` declare the
  dependency graph; `wire ./cmd/server` generates `wire_gen.go` at
  build time. No runtime reflection, no service locators.
- **DynamoDB:** DynamoDB Local in Docker on **port 8181** (no admin
  UI; use `aws dynamodb …` against the local endpoint to inspect)
- **JWT:** ES256, private key from `JWT_PRIVATE_KEY_FILE` (loaded by
  Viper); public key served at `/.well-known/jwks.json`
- **MQTT:** server connects to Mosquitto (Phase 1) as the robot
  authority — publishes `turret/{id}/state/desired`, subscribes
  `state/reported`, `telemetry`, `status` (`design.md` §3.2.1)
- **DynamoDB client:** `aws-sdk-go-v2/service/dynamodb`, endpoint
  URL pointed at `http://localhost:8181` in dev via Viper

## Module layout (as built, M1–M3 + P2-M1)

```
server/
├── cmd/
│   ├── server/                       # main.go + wire.go (injector) + wire_gen.go (generated, committed)
│   ├── devinit/                      # dev bootstrap: .env, ES256 key, server Mosquitto user
│   ├── provision/                    # register a robot (M3), prints KEY=VALUE credentials; --iot = IoT thing + cert (P2-M3)
│   ├── lambda-api/                   # P2-M1: same Gin engine on Lambda (HTTP API payload 2.0), publisher = IoT Data Plane
│   └── lambda-ingest/                # P2-M1: IoT topic-rule events + lifecycle `disconnected` → turrets ingest
├── internal/
│   ├── wire/                         # Wire provider set (providers.go) + Gin engine (server.go)
│   ├── config/                       # Config struct + Viper defaults
│   ├── logger/                       # Zap factory
│   ├── handlers/                     # Gin handlers = contracts/http/openapi.yaml
│   ├── middleware/
│   │   ├── request_id.go             # uuid.NewString() → context + X-Request-ID; access log; error envelope
│   │   ├── cors.go                   # gin-contrib/cors wrapper
│   │   └── auth.go                   # ES256 bearer verify
│   ├── auth/                         # ES256 key load, JWT issue/verify, JWKS
│   ├── db/                           # db.Users / db.Turrets interfaces + DynamoDB impl (SQLite for the arena edge later)
│   │   └── memdb/                    # test-only in-memory Users + Turrets (unit tests, no DynamoDB Local)
│   ├── payload/                      # contracts/mqtt payloads: typed desired, tolerant validation of reported/telemetry/status
│   ├── rtc/                          # Phase 3: rtc-session, lease renew/release (holder per robot, in memory), signaling relay (HTTP ⇄ MQTT signal/{in,out})
│   ├── lease/                        # controller lease ES256 issue/verify (same key as user JWTs, contracts/rtc/lease.schema.json)
│   ├── webui/                        # DEV_UI=true: browser harness at /dev/rtc (relay signaling, aim/fire)
│   ├── game/                         # arena game service: rooms, match lifecycle, HP/score, referee hits (in memory)
│   ├── turrets/                      # authority logic: provision, claim, PATCH desired (versioned, republish-if-newer), ingest, lifecycle
│   ├── mqtt/                         # paho.golang autopaho connection (publish desired, subscribe robot topics)
│   ├── iot/                          # IoT Data Plane publisher (PUBLISHER=iot)
│   ├── mosquitto/                    # dev broker password file ($7$ PBKDF2-SHA512) + SIGHUP reload
│   ├── contracttest/                 # test-only: validates against ../contracts (jsonschema v6)
│   └── integration/                  # tests against real DynamoDB Local + Mosquitto
├── .env.example                      # committed; documents every Viper key
├── Dockerfile                        # compose `server` service
├── go.mod
└── go.sum
```

No Makefile: the dev box is Windows without `make`, and the root
`.gitignore` ignores `**/Makefile` (CMake outputs). Use the `go`
commands below.

## Phase 1 — run it

Prereqs: Go 1.27, Docker + Compose v2. All commands from `server/`
unless noted.

```bash
# 1. Dev secrets (idempotent): creates .env (random MQTT_PASSWORD),
#    secrets/jwt_es256.pem, and the server user in
#    ../docker/mosquitto/config/passwd. All gitignored.
go run ./cmd/devinit

# 2. Stack (repo root): DynamoDB Local :8181, Mosquitto :1883, server :8080
docker compose up -d --build          # or: up -d dynamodb mosquitto + `go run ./cmd/server`
curl localhost:8080/healthz           # {"status":"ok"}

# 3. Provision a robot (needs dynamodb + mosquitto up)
go run ./cmd/provision > secrets/robot.env
cat secrets/robot.env
#   ROBOT_ID=<uuid>
#   CLAIM_CODE=<26 chars, A-Z2-7>     # shown once; only its SHA-256 is stored
#   CLAIM_QR='{"claim_code":"…","robot_id":"…"}'   # exact QR payload the app parses
#   MQTT_USERNAME=<uuid>              # = ROBOT_ID
#   MQTT_PASSWORD=<26 chars>

# 4. Run robot_sim with those credentials (repo root). Use a subshell:
#    exported MQTT_* would otherwise override the server's own
#    MQTT_PASSWORD for a later `go run ./cmd/server` in the same shell.
(set -a; . server/secrets/robot.env; docker compose --profile sim run --rm robot-sim)
```

Provisioning writes the Turrets item (status `OFFLINE`, desired
`{version 1, SAFE, armed false}`), publishes that desired document
retained, appends the robot to the Mosquitto password file and runs
`MOSQUITTO_RELOAD_CMD` (default
`docker compose -f ../docker-compose.yml kill -s SIGHUP mosquitto`).

**JWT key:** the server never generates a key; it exits at start-up if
`JWT_PRIVATE_KEY_FILE` is missing or not a P-256 PEM. Only
`cmd/devinit` creates one (dev). `kid` = RFC 7638 thumbprint.

### Tests

```bash
go vet ./...
go test ./...                                   # unit + contract tests (no Docker)
MT_INTEGRATION=1 go test -count=1 ./...         # + integration (needs devinit + dynamodb + mosquitto up)
```

Contract tests compile `../contracts` (JSON Schema 2020-12 +
OpenAPI 3.1). Every REST response in the integration tests is
validated against `openapi.yaml`, every published desired document
against `state-desired.schema.json`, and the MQTT parsers are run
against `contracts/mqtt/examples/{valid,invalid}`. Integration tests
use throw-away table names and remove their robots' retained
messages and passwd entries.

### Behaviour notes

- **MQTT ingest:** `state/reported`, `telemetry`, `status` are
  validated with the schema rules minus `additionalProperties`
  (unknown fields are ignored and not stored); invalid payloads are
  logged and dropped. Only the latest value is stored. `last_seen` is
  the server receive time of any robot message, except retained
  messages replayed on (re)subscribe.
- **Status ordering:** every status write stores its time in
  `status_ms` (receive time; on Lambda the IoT rule's `rx_ms`, or the
  lifecycle event's `timestamp`) and is conditional on
  `status_ms <= :at`, so an older status (a late LWT, a late
  `disconnected` event after a reconnect) never overwrites a newer
  one (`db.ErrStaleStatus`, logged at info and dropped).
- **Desired version:** read → merge → conditional write
  `desired.version = :prev` (retry with backoff on conflict), then
  publish the full document QoS 1 retained. A per-robot in-process
  lock keeps retained publishes in version order within one process;
  across processes (Lambda instances) each writer re-reads the item
  after its publish and republishes the stored document while it is
  newer than the last one it published (at most 5 re-reads), so the
  last retained publish always carries the newest version. If the
  publish fails after the write, PATCH returns 500 and the next PATCH
  publishes a newer full document.
- **REST bodies are strict** (OpenAPI `additionalProperties: false`):
  unknown fields and `null` values → 400 `VALIDATION_FAILED`, so
  `{"fire": true}` can never be accepted. A malformed `robot_id` in a
  path → 404 (the contract has no 400 for GET).
- **Passwords:** bcrypt over base64(SHA-256(password)), because bcrypt
  truncates at 72 bytes and the contract allows 128 characters.
- **Email uniqueness** is checked through the `email-index` GSI; two
  concurrent signups with the same email can both succeed (Phase 1
  accepted; fix with a uniqueness item / Cognito in Phase 2).
- **Tables** (`DYNAMODB_CREATE_TABLES=true`, dev): `Users` (PK
  `user_id`, GSI `email-index`), `Turrets` (PK `robot_id`, sparse GSI
  `owner-index` on `owner_id`). `desired` / `reported` /
  `last_telemetry` are DynamoDB Maps mirroring the JSON exactly
  (nulls preserved).

**Same code, two runtimes.** `cmd/server` (Wire) and
`cmd/lambda-api` (plain calls to the same `internal/wire` providers)
build the same Gin engine, config (Viper, env vars only on Lambda) and
`turrets.Service`; only the publisher differs. `cmd/lambda-ingest`
feeds the same `turrets` ingest as the MQTT subscription.

## Arena game service (`internal/game`)

Edge-only (ARENA.md): the edge server is the game / referee authority;
robots only enforce the `rules` it writes into their desired state.
`GAME_ENABLED` (default `true`) enables it in `cmd/server`;
`cmd/lambda-api` never serves rooms (`/rooms` is 404 there).

- **Endpoints** (`openapi.yaml`, schema `Room`): `GET/POST /rooms`,
  `GET /rooms/{id}`, `POST /rooms/{id}/join|leave|start`. Create: caller
  = host (not a player until it joins). Join: robot owned by the caller
  (else 404) and ONLINE (409 `ROBOT_OFFLINE`), LOBBY only
  (`ROOM_NOT_JOINABLE`), `max_players` (`ROOM_FULL`), one room per robot
  among rooms not ENDED (`ROBOT_BUSY`), one robot per player (re-join with
  another robot swaps it). Start: host only (`NOT_HOST`), ≥ 2 players
  (`NOT_ENOUGH_PLAYERS`). Leave: LOBBY removes; COUNTDOWN/LIVE forfeits
  (hp 0, alive false, robot disarmed, listed until the end); ENDED clears
  the robot's rules; a non-player leave is a no-op. Colours in join order
  (first free of `#e53935 #1e88e5 #43a047 #fdd835`).
- **Lifecycle** (ticker `Run`, 100 ms): start → COUNTDOWN
  (`starts_at_ms = now + 3 s`, `ends_at_ms = starts_at_ms + duration_s`)
  → LIVE → ENDED when ≤ 1 player is alive or at `ends_at_ms`. Winner: most
  hp, then most score; a tie on both → `winner_user_id: null`. ENDED rooms
  are dropped after 30 min (players that never left get their rules
  cleared then; joining another room also clears them).
- **Rules written** (`turrets.Service.SetRules`: same versioned / persisted /
  republished path as PATCH, not owner-restricted, not on HTTP; rules
  replace `desired.rules` as a whole; `ammo_left`, `match_phase`, `hp` are
  always serialized, null included):

  | When | `rules` | also |
  |---|---|---|
  | COUNTDOWN | `{match_phase: COUNTDOWN, hp: hp_start, ammo_left: ammo_start, fire_cooldown_ms: 500}` | `armed: true`, `mode: MANUAL` |
  | LIVE / every hit | `{match_phase: LIVE, hp, ammo_left: ammo_start, fire_cooldown_ms: 500}` | hp 0 (or forfeit) → `armed: false` |
  | ENDED | `{match_phase: ENDED, hp, ammo_left: 0, fire_cooldown_ms: 500}` | `armed: false` |
  | left / released | `{match_phase: null, hp: null, ammo_left: null}` | — |

  `ammo_left` is a refill (robot reloads only when the value changes): it
  stays `ammo_start` through a match; ENDED sets 0 so the next match's
  `ammo_start` is a change again. Mode/armed are not restored after a
  match. A failed write is retried every tick until a newer write for that
  robot succeeds.
- **Referee**: `game.RefereeSource`; `game.MQTTReferee` is fed by the MQTT
  ingest (`arena/referee/hit`, QoS 1, subscribed separately from the robot
  topics — the broker ACL must grant the server read on `arena/#`).
  Tolerant decode (`contracts/arena/referee-hit.schema.json`). A hit counts
  only in LIVE, shooter and target alive players of the same room, target ≠
  shooter, once per (shooter, shot_seq): target hp − 1, shooter score + 1.
- **rtc gating**: while a robot is in a COUNTDOWN/LIVE match only its player
  may open / renew an rtc session (`rtc.Service.SetMatchGate`).
- **In memory**: one process; a restart loses every room (robots keep their
  last desired rules). Persist (SQLite on the edge / DynamoDB online) later.

- **Scoreboard `arena/match`** (`internal/game/match_state.go`,
  `contracts/arena/match-state.schema.json`): QoS 1 retained; the latest
  COUNTDOWN / LIVE room (an ENDED one for 30 s, else idle with
  `room_id: null`); published by the ticker on every change and at 1 Hz
  while a match runs. Robots draw health bars over the other tanks from
  it; display only.
- **Re-arm on reconnect:** `rtc.Service.Session` calls the gate's
  optional `ReconnectHook.PlayerReconnected`; the game re-writes MANUAL +
  armed (with the current rules) for an alive player in COUNTDOWN / LIVE,
  because the robot dropped to SAFE when the old lease expired.

## Phase 2 — Lambda (P2-M1)

No AWS account is needed to build or test this; P2-M4 is the first
real deploy (`server/aws/`).

```bash
# Lambda binaries (provided.al2023, arm64): one `bootstrap` per zip
GOOS=linux GOARCH=arm64 CGO_ENABLED=0 go build -tags lambda.norpc -o bootstrap ./cmd/lambda-api
GOOS=linux GOARCH=arm64 CGO_ENABLED=0 go build -tags lambda.norpc -o bootstrap ./cmd/lambda-ingest
go test ./cmd/lambda-api ./cmd/lambda-ingest   # recorded events in cmd/*/testdata
```

| Binary | Trigger | What it does |
|---|---|---|
| `cmd/lambda-api` | API Gateway HTTP API, `$default` route, payload format **2.0** | Gin engine via `aws-lambda-go-api-proxy` (`ginadapter.NewV2`). CORS stays in Gin: preflight `OPTIONS` reaches the Lambda through `$default`. Needs `PUBLISHER=iot` (no MQTT client) |
| `cmd/lambda-ingest` | IoT topic rules (async invoke) | Robot messages and lifecycle events, see below |

**Env keys** (set by the CloudFormation stack; all documented in
`.env.example`): `LOG_FORMAT=json`, `LOG_LEVEL`, `USERS_TABLE`,
`TURRETS_TABLE`, `JWT_ISSUER`, `JWT_TTL`, `CORS_ALLOW_ORIGINS`,
`JWT_PRIVATE_KEY_SSM_PARAM`, `PUBLISHER=iot`, `IOT_DATA_ENDPOINT`,
`DYNAMODB_CREATE_TABLES=false`; `AWS_REGION` comes from Lambda.
There is no `.env` on Lambda; `config.Load(".env")` then reads env
vars only. `lambda-ingest` uses only the log, table and region keys.

- **Publisher** (`PUBLISHER`): `mqtt` (default, `internal/mqtt`) or
  `iot` (`internal/iot`: IoT Data Plane `Publish`, QoS 1,
  `retain=true`, topic `turret/{id}/state/desired`, same JSON as the
  MQTT path) at `IOT_DATA_ENDPOINT`. `cmd/server` accepts both but
  still ingests over MQTT.
- **JWT key:** `JWT_PRIVATE_KEY_SSM_PARAM` set → SSM `GetParameter`
  with decryption (SecureString, e.g. `/mobturret/dev/jwt_es256_pem`),
  same P-256 check and `kid` as the file. Missing / wrong key → the
  Lambda fails at init.
- **Ingest events** (`lambda-ingest`):
  - Robot messages — rules
    `SELECT encode(*, 'base64') AS payload_b64, topic() AS topic, timestamp() AS rx_ms FROM 'turret/+/state/reported'`
    (same for `turret/+/telemetry`, `turret/+/status`) →
    `{"topic","payload_b64","rx_ms"}` → `Service.IngestAt` with
    `retained=false`, `rx_ms` as receive time (`last_seen`,
    `status_ms`).
  - Lifecycle — rule `SELECT * FROM '$aws/events/presence/disconnected/+'`
    → `Service.Disconnected(clientId, timestamp)`: marks the robot
    OFFLINE unless its stored status is newer (see *Status ordering*).
    Non-robot client IDs (the server, tools) and unknown robots are
    ignored; `disconnectReason: DUPLICATE_CLIENT_ID` is ignored (a
    newer session of the same robot kicked the old one).
  - Malformed events / payloads are logged and dropped (return nil);
    only storage errors are returned, so Lambda retries.
- **Robot on IoT Core** (`cmd/provision --iot`, P2-M3): needs AWS
  credentials. Use `-env ""` so a dev `.env` (DynamoDB Local
  endpoint) is not read, and set `AWS_REGION`, `USERS_TABLE`,
  `TURRETS_TABLE`, `IOT_ROBOT_POLICY` (or `--iot-policy`;
  stack export `mobturret-<env>-robot`):

  ```bash
  AWS_REGION=ap-southeast-1 TURRETS_TABLE=… USERS_TABLE=… \
    go run ./cmd/provision --iot -env "" --iot-policy mobturret-dev-robot > secrets/robot-iot.env
  #   ROBOT_ID / CLAIM_CODE / CLAIM_QR   as without --iot
  #   BROKER_URL=ssl://<prefix>-ats.iot.<region>.amazonaws.com:8883   (iot:DescribeEndpoint, iot:Data-ATS)
  #   MQTT_CERT_FILE=server/secrets/robots/<robot_id>/cert.pem          (relative to the repo root)
  #   MQTT_KEY_FILE=server/secrets/robots/<robot_id>/key.pem
  ```

  Steps: Turrets item + claim code (unchanged) → initial desired via
  the IoT Data Plane (`IOT_DATA_ENDPOINT`, else the ATS endpoint) →
  `CreateThing` (`<robot_id>`) → `CreateKeysAndCertificate`
  (active) → cert/key written (0600, gitignored `secrets/`) →
  `AttachPolicy` → `AttachThingPrincipal`. No Mosquitto passwd entry.
  On an IoT error the claim lines are still printed (the code is shown
  once) and the key stays on disk. Without `--iot` the output is
  unchanged. The Amazon root CA for the robot is not downloaded.

## Open questions still to settle

- Auth: Cognito user pool vs custom JWT issuer (the `auth` Lambda
  will implement whichever we pick) — deferred to Phase 2
- Single-region or multi-region with CloudFront in front — Phase 2
- Pre-signed URL TTL for video upload (current draft: 5 min) —
  Phase 2
- DynamoDB single-table or multi-table (`design.md` mentions both) —
  Phase 2
- Alert-clip S3 lifecycle (delete after N days?) — Phase 2

## Locked dependencies (Phase 1 + Phase 2)

| Lib | Why |
|---|---|
| `github.com/gin-gonic/gin` | HTTP framework (local dev) |
| `github.com/gin-contrib/cors` | CORS middleware for Flutter mobile/web clients |
| `github.com/google/uuid` | `user_id` + `request_id` generation |
| `github.com/spf13/viper` | Config from `.env` + env vars |
| `go.uber.org/zap` | Structured logging |
| `github.com/google/wire` | Compile-time DI |
| `github.com/aws/aws-sdk-go-v2/...` | DynamoDB, S3, SNS, IoT Data |
| `github.com/golang-jwt/jwt/v5` | ES256 JWT issue/verify |
| `github.com/eclipse/paho.golang` | MQTT v5 client (server ⇄ Mosquitto in Phase 1) |
| `golang.org/x/crypto/bcrypt` | Password hashing |
| `github.com/aws/aws-lambda-go/lambda` | Lambda runtime for Phase 2 |

## Deferred dependencies (decide per-milestone)

| Lib | When to add |
|---|---|
| `github.com/go-playground/validator/v10` | M2 if request DTOs need more than Gin's built-in `binding` tags |
| `github.com/stretchr/testify` | M2 if test boilerplate gets painful without it |
| `github.com/swaggo/swag` + `swaggo/gin-swagger` | When the REST API surface stabilises (mid-Phase 1) |
| `github.com/natefinch/lumberjack` | When we wire prod log shipping (Phase 2) |
| `golang/mock` (gomock) | Only if hand-written DynamoDB stubs become painful |
| `github.com/spf13/cobra` | When we add `migrate` / `seed` CLI subcommands (M3) |

## Related docs

- [`../CLAUDE.md`](../CLAUDE.md) — MobTurret root
- [`../design.md`](../design.md) §4 (cloud infra) and §5 (DynamoDB)
  — authoritative spec
