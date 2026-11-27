# Run sheet — Phase 1 local stack on a fresh laptop

Brings up server + DynamoDB Local + Mosquitto + a simulated robot, then
the app. Linux, macOS or Windows (Git Bash). Commands run from the repo
root unless a `cd` says otherwise.

## 0. Install

| Tool | Version used | Check |
|---|---|---|
| Docker Desktop / Engine + Compose v2 | 29.x | `docker compose version` |
| Go | 1.27.x (`server/go.mod`) | `go version` |
| Python | 3.10+ (e2e script, contract validator) | `python3 --version` |
| Flutter | 3.50.x stable (app only) | `flutter doctor` |
| curl | any | `curl --version` |

Windows: use Git Bash for the `.sh` scripts. For `flutter build windows`
turn on **Developer Mode** (Settings → System → For developers); Chrome
and Android targets don't need it. Android: run
`flutter doctor --android-licenses` once.

## 1. Automated check (≈3 min, first run longer for image builds)

```bash
scripts/e2e.sh            # leaves the stack running
scripts/e2e.sh --down     # same, then removes containers + volumes
```

It prints one `PASS`/`FAIL` line per check and exits non-zero on any
failure. If it's green, the stack is good; skip to step 4 for the app.

## 2. Manual bring-up

```bash
cd server && go run ./cmd/devinit && cd ..     # .env, JWT key, broker user (idempotent, gitignored)
docker compose up -d --build                   # dynamodb :8181, mosquitto :1883, server :8080
curl localhost:8080/healthz                    # {"status":"ok"}  (retry for a few s after start)
```

## 3. Provision and run a simulated robot

```bash
cd server && go run ./cmd/provision > secrets/robot.env && cd ..
cat server/secrets/robot.env                   # ROBOT_ID, CLAIM_CODE, CLAIM_QR, MQTT_*
(set -a; . server/secrets/robot.env; docker compose --profile sim run --rm robot-sim)
```

The sim has a console (`help`): `fire`, `disconnect 10`, `battery_low`, `clear`, …
Keep the `CLAIM_QR` value — the claim code is shown only once.

## 4. App against the local server

```bash
cd gun_bot_mobile
flutter run -d chrome                                          # web
flutter run -d emulator-5554                                   # Android emulator → http://10.0.2.2:8080
flutter run --dart-define=API_BASE_URL=http://<laptop-ip>:8080 # physical phone on the same Wi-Fi
```

Sign up, then **Claim robot** and scan (or paste) the `CLAIM_QR` JSON.
The robot shows `ONLINE` within ~1 s; mode changes show "pending" until
the robot reports the new version.

## 5. Troubleshooting

| Symptom | Cause / fix |
|---|---|
| server exits: JWT key missing | run `go run ./cmd/devinit` in `server/` |
| sim logs `not authorized` | stale `robot.env`, or Mosquitto not reloaded: `docker compose kill -s SIGHUP mosquitto` |
| robot stays `OFFLINE` | sim not running, or it was provisioned against another DynamoDB volume (`docker compose down -v` wipes it) |
| `/healthz` connection refused right after `up` | server is still creating tables; wait a few seconds |
| port 8080 / 1883 / 8181 in use | another stack is running; stop it or change the `ports:` mapping |
| `flutter build windows` symlink error | enable Windows Developer Mode |

## 6. Reset

```bash
docker compose down -v                  # drops tables + retained MQTT messages
rm -f server/secrets/robot.env          # devinit files can stay
```
