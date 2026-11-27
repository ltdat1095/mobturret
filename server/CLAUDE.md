# server — Cloud backend subproject

**Status: Phase 1 local server (M1–M3) built** — Go module at
`server/` (`cmd/server`, `cmd/devinit`, `cmd/provision`,
`internal/…`). `aws/` and `gun_bot_server/` (Phase 2) are still
placeholders. Setup and commands: [Phase 1 — run it](#phase-1--run-it).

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

## Module layout (as built, M1–M3)

```
server/
├── cmd/
│   ├── server/                       # main.go + wire.go (injector) + wire_gen.go (generated, committed)
│   ├── devinit/                      # dev bootstrap: .env, ES256 key, server Mosquitto user
│   └── provision/                    # register a robot (M3), prints KEY=VALUE credentials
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
│   ├── payload/                      # contracts/mqtt payloads: typed desired, tolerant validation of reported/telemetry/status
│   ├── turrets/                      # authority logic: provision, claim, PATCH desired (versioned), MQTT ingest
│   ├── mqtt/                         # paho.golang autopaho connection (publish desired, subscribe robot topics)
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
- **Desired version:** read → merge → conditional write
  `desired.version = :prev` (retry with backoff on conflict), then
  publish the full document QoS 1 retained. A per-robot in-process
  lock keeps retained publishes in version order. If the publish fails
  after the write, PATCH returns 500 and the next PATCH publishes a
  newer full document.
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

**Same code, two runtimes.** The handlers in `internal/handlers/`
are written against `internal/wire`-provided dependencies. The
local server wires them into a Gin engine; the Lambda runtime
(`server/gun_bot_server/cmd/<handler>/main.go`) re-wraps the same
handler functions as `lambda.Start(...)` with a stripped-down Wire
set (no HTTP, no Viper — Lambda env vars + `os.Getenv` instead).
See [`./gun_bot_server/CLAUDE.md`](./gun_bot_server/CLAUDE.md).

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
