#!/usr/bin/env bash
# robot_sim end-to-end check against a real Mosquitto (mosquitto_pub stands
# in for the server / authority). Reproduces the PLAN.md M4 + M5 "Done
# when" lines, then validates every captured robot payload against
# contracts/mqtt.
#
#   robot_sim/e2e/run.sh          build image, run scenario, tear down
#   robot_sim/e2e/run.sh --keep   leave broker + sims running afterwards
#   SKIP_BUILD=1 ...              reuse an existing robot_sim:dev image
#
# Needs Docker. Works from Git Bash on Windows and from Linux.
set -euo pipefail
export MSYS_NO_PATHCONV=1

HERE=$(cd "$(dirname "$0")" && (pwd -W 2>/dev/null || pwd))
SIM_DIR=$(cd "$(dirname "$0")/.." && (pwd -W 2>/dev/null || pwd))
CONTRACTS=$(cd "$(dirname "$0")/../../contracts" && (pwd -W 2>/dev/null || pwd))
KEEP=${1:-}
IMAGE=robot_sim:dev
NET=rse2e_default
BROKER=rse2e-broker
A=a1b2c3d4-0000-4000-8000-00000000000a
B=a1b2c3d4-0000-4000-8000-00000000000b
SERVER_PW="srv-$RANDOM$RANDOM"
A_PW="a-$RANDOM$RANDOM"
B_PW="b-$RANDOM$RANDOM"
OUT="$HERE/out"
PASS=0
FAIL=0

say()  { printf '\n=== %s\n' "$*"; }
ok()   { printf '  PASS %s\n' "$*"; PASS=$((PASS + 1)); }
bad()  { printf '  FAIL %s\n' "$*"; FAIL=$((FAIL + 1)); }

compose() { docker compose -f "$HERE/docker-compose.yml" "$@"; }

cleanup() {
  [ "$KEEP" = "--keep" ] && { echo "kept running (broker on localhost:11883, server pw: $SERVER_PW)"; return; }
  docker rm -f rse2e-sim-a rse2e-sim-b rse2e-capture >/dev/null 2>&1 || true
  compose down -v >/dev/null 2>&1 || true
}
trap cleanup EXIT

# --- MQTT helpers (run inside the broker container) -------------------------
pub_desired() {  # <robot_id> <json>
  docker exec "$BROKER" mosquitto_pub -u server -P "$SERVER_PW" -q 1 -r -t "turret/$1/state/desired" -m "$2"
}
retained() {  # <topic>  -> retained payload or empty
  docker exec "$BROKER" mosquitto_sub -u server -P "$SERVER_PW" -t "$1" -C 1 -W 2 2>/dev/null || true
}
desired() {  # <version> <mode> <armed> [extra json members]
  printf '{"v":1,"version":%s,"issued_at_ms":%s,"mode":"%s","armed":%s%s}' "$1" "$(date +%s)000" "$2" "$3" "${4:-}"
}
# wait_retained <topic> <fixed-string>... : retained payload contains all strings (<= 20 s)
wait_retained() {
  local topic=$1; shift
  local p
  for _ in $(seq 1 40); do
    p=$(retained "$topic")
    local all=1
    for s in "$@"; do [[ "$p" == *"$s"* ]] || all=0; done
    [ $all = 1 ] && { LAST="$p"; return 0; }
    sleep 0.5
  done
  LAST="$p"
  return 1
}
check_retained() {  # <description> <topic> <string>...
  local d=$1; shift
  if wait_retained "$@"; then ok "$d"; else bad "$d (got: $LAST)"; fi
}

# --- capture of everything on turret/# --------------------------------------
cap()       { docker logs rse2e-capture 2>/dev/null; }
cap_lines() { cap | wc -l; }
cap_since() { cap | tail -n +"$(($1 + 1))"; }

# --- sims: console via a FIFO so the harness can type commands ---------------
start_sim() {  # <name> <robot_id> <password> [extra robot_sim args...]
  local name=$1 id=$2 pw=$3; shift 3
  docker rm -f "$name" >/dev/null 2>&1 || true
  docker run -d --name "$name" --network "$NET" \
    -e ROBOT_ID="$id" -e BROKER_URL=tcp://mosquitto:1883 -e MQTT_USERNAME="$id" -e MQTT_PASSWORD="$pw" \
    --entrypoint sh "$IMAGE" -c \
    'mkfifo /tmp/console; sleep infinity > /tmp/console & exec robot_sim "$@" < /tmp/console' sh "$@" >/dev/null
}
console() {  # <name> <command lines...>
  local name=$1; shift
  docker exec "$name" sh -c 'printf "%s\n" "$@" > /tmp/console' sh "$@"
}

# ============================================================================
say "setup"
mkdir -p "$OUT"
if [ -z "${SKIP_BUILD:-}" ]; then
  docker build -q -t "$IMAGE" -f "$SIM_DIR/docker/Dockerfile" "$SIM_DIR" >/dev/null
fi
MQ_USERS="server:$SERVER_PW $A:$A_PW $B:$B_PW" compose up -d mosquitto >/dev/null 2>&1
for _ in $(seq 1 20); do
  rc=0; docker exec "$BROKER" mosquitto_sub -u server -P "$SERVER_PW" -t probe -W 1 >/dev/null 2>&1 || rc=$?
  [ $rc = 27 ] && break  # 27 = timed out waiting for a message, i.e. connected fine
  sleep 0.5
done
[ "${rc:-1}" = 27 ] || { docker logs "$BROKER"; echo "broker not ready"; exit 1; }
docker rm -f rse2e-capture >/dev/null 2>&1 || true
docker run -d --name rse2e-capture --network "$NET" eclipse-mosquitto:2 \
  mosquitto_sub -h mosquitto -u server -P "$SERVER_PW" -v -t 'turret/#' >/dev/null
echo "broker up, capture running"

# ============================================================================
say "M4: connect, ONLINE, initial reported"
start_sim rse2e-sim-a "$A" "$A_PW"
check_retained "A status ONLINE (retained)" "turret/$A/status" '"state":"ONLINE"'
check_retained "A reported version_applied=0 mode=SAFE controller=none" "turret/$A/state/reported" \
  '"version_applied":0' '"mode":"SAFE"' '"controller":"none"' '"firmware_version":"robot_sim-0.1.0"'

say "M4: desired (retained) -> reported version_applied"
pub_desired "$A" "$(desired 1 SAFE false)"
check_retained "A applies v1" "turret/$A/state/reported" '"version_applied":1' '"mode":"SAFE"' '"errors":[]'
pub_desired "$A" "$(desired 1 AUTO true)"
sleep 1
check_retained "A ignores a non-newer version (still SAFE)" "turret/$A/state/reported" '"version_applied":1' '"mode":"SAFE"'

say "contracts: every valid state-desired example is applied"
V=10
for f in "$CONTRACTS"/mqtt/examples/valid/state-desired.*.json; do
  V=$((V + 1))
  pub_desired "$A" "$(sed -E "s/\"version\":[0-9]+/\"version\":$V/" "$f")"
  if wait_retained "turret/$A/state/reported" "\"version_applied\":$V" && [[ "$LAST" != *DESIRED_REJECTED* ]]; then
    ok "applied $(basename "$f") as v$V"
  else
    bad "$(basename "$f") as v$V (got: $LAST)"
  fi
done
APPLIED=$V
say "contracts: invalid state-desired examples are rejected"
for f in "$CONTRACTS"/mqtt/examples/invalid/state-desired.*.json; do
  V=$((V + 1))
  pub_desired "$A" "$(sed -E "s/\"version\":[0-9]+/\"version\":$V/" "$f")"
  check_retained "rejected $(basename "$f") as v$V, version_applied stays $APPLIED" "turret/$A/state/reported" \
    "\"version_applied\":$APPLIED" 'DESIRED_REJECTED' "version $V:"
done
V=$((V + 1))
pub_desired "$A" "$(desired $V MANUAL false)"
check_retained "next valid desired clears DESIRED_REJECTED" "turret/$A/state/reported" "\"version_applied\":$V" '"errors":[]'

say "telemetry rate (default 2 Hz, then config.telemetry_hz=5)"
# Rate from the payload timestamps (docker exec/logs latency makes wall-clock windows unreliable).
rate_x10() {  # <capture line> <robot_id> -> Hz * 10 over telemetry captured since that line
  local ts n
  ts=$(cap_since "$1" | grep "^turret/$2/telemetry " | grep -o '"ts_ms":[0-9]*' | cut -d: -f2)
  n=$(printf '%s\n' "$ts" | wc -l)
  echo $(( (n - 1) * 10000 / ($(printf '%s\n' "$ts" | tail -1) - $(printf '%s\n' "$ts" | head -1)) ))
}
m=$(cap_lines); sleep 4
r=$(rate_x10 "$m" "$A")
[ "$r" -ge 18 ] && [ "$r" -le 22 ] && ok "default telemetry rate ${r}/10 Hz" || bad "default telemetry rate ${r}/10 Hz"
V=$((V + 1))
pub_desired "$A" "$(desired $V MANUAL false ',"config":{"telemetry_hz":5}')"
wait_retained "turret/$A/state/reported" "\"version_applied\":$V" || true
m=$(cap_lines); sleep 4
r=$(rate_x10 "$m" "$A")
[ "$r" -ge 45 ] && [ "$r" -le 55 ] && ok "config.telemetry_hz=5 -> ${r}/10 Hz" || bad "telemetry_hz=5 -> ${r}/10 Hz"

say "M4: kill sim -> LWT OFFLINE; restart -> converges to desired published while down"
docker kill rse2e-sim-a >/dev/null
check_retained "A status OFFLINE via LWT (no ts_ms)" "turret/$A/status" '{"state":"OFFLINE","v":1}'
V=$((V + 1))
pub_desired "$A" "$(desired $V AUTO true)"
start_sim rse2e-sim-a "$A" "$A_PW"
check_retained "A ONLINE again" "turret/$A/status" '"state":"ONLINE"'
check_retained "A converged to v$V (AUTO, armed)" "turret/$A/state/reported" "\"version_applied\":$V" '"mode":"AUTO"' '"armed":true'

say "M5: disconnect 10 -> OFFLINE -> ONLINE, no lost desired"
console rse2e-sim-a "disconnect 10"
t0=$(date +%s)
check_retained "A OFFLINE during disconnect (LWT payload)" "turret/$A/status" '{"state":"OFFLINE","v":1}'
V=$((V + 1))
pub_desired "$A" "$(desired $V MANUAL false)"
check_retained "A ONLINE after disconnect" "turret/$A/status" '"state":"ONLINE"'
dt=$(($(date +%s) - t0))
[ "$dt" -ge 9 ] && [ "$dt" -le 20 ] && ok "offline window ~10 s (${dt} s)" || bad "offline window ${dt} s, expected ~10"
check_retained "A applied desired v$V sent while offline" "turret/$A/state/reported" "\"version_applied\":$V" '"mode":"MANUAL"'

say "M5: console fire / rules"
m=$(cap_lines)
console rse2e-sim-a "fire"
V=$((V + 1))
pub_desired "$A" "$(desired $V MANUAL true ',"rules":{"fire_cooldown_ms":1000,"ammo_left":2}')"
wait_retained "turret/$A/state/reported" "\"version_applied\":$V" '"ammo_left":2' || bad "arm desired not applied"
console rse2e-sim-a "fire 120" "fire 120"
sleep 1.3; console rse2e-sim-a "fire 120"
sleep 1.3; console rse2e-sim-a "fire 120"
V=$((V + 1))
pub_desired "$A" "$(desired $V MANUAL true ',"rules":{"ammo_left":null}')"
wait_retained "turret/$A/state/reported" "\"version_applied\":$V" '"ammo_left":null' || bad "unlimited desired not applied"
console rse2e-sim-a "fire" "fire"
sleep 0.4; console rse2e-sim-a "fire"
console rse2e-sim-a "estop"
check_retained "estop -> reported SAFE, disarmed" "turret/$A/state/reported" '"mode":"SAFE"' '"armed":false'
console rse2e-sim-a "fire"
V=$((V + 1))
pub_desired "$A" "$(desired $V AUTO true)"
wait_retained "turret/$A/state/reported" "\"version_applied\":$V" '"mode":"AUTO"' || bad "AUTO desired not applied"
console rse2e-sim-a "fire"
sleep 1
fires=$(cap_since "$m" | grep "^turret/$A/evt/fire " || true)
expect_fire() {  # <shot_seq> <FIRED|reason> [ammo]
  local line
  line=$(printf '%s\n' "$fires" | grep "\"shot_seq\":$1," || true)
  if [ "$2" = FIRED ]; then
    [[ "$line" == *'"result":"FIRED"'* && "$line" == *"\"ammo_left\":$3"* ]] && ok "shot $1 FIRED (ammo_left $3)" || bad "shot $1 expected FIRED ammo $3: $line"
  else
    [[ "$line" == *"\"refuse_reason\":\"$2\""* ]] && ok "shot $1 REFUSED $2" || bad "shot $1 expected REFUSED $2: $line"
  fi
}
expect_fire 1 NOT_ARMED
expect_fire 2 FIRED 1
expect_fire 3 COOLDOWN
expect_fire 4 FIRED 0
expect_fire 5 NO_AMMO
expect_fire 6 FIRED null
expect_fire 7 COOLDOWN       # 250 ms default cooldown
expect_fire 8 FIRED null     # 400 ms later
expect_fire 9 ESTOP
expect_fire 10 MODE          # AUTO: console (human stand-in) may not fire
n=$(printf '%s\n' "$fires" | grep -c . || true)
[ "$n" = 10 ] && ok "exactly one evt/fire per request (10)" || bad "evt/fire count $n, expected 10"

say "M5: second instance side by side + faults"
start_sim rse2e-sim-b "$B" "$B_PW" --faults battery_low --telemetry-hz 1
check_retained "B ONLINE" "turret/$B/status" '"state":"ONLINE"'
pub_desired "$B" "$(desired 1 MANUAL false)"
check_retained "B applies its own v1" "turret/$B/state/reported" '"version_applied":1' '"mode":"MANUAL"' 'BATTERY_LOW'
check_retained "A unaffected (v$V AUTO)" "turret/$A/state/reported" "\"version_applied\":$V" '"mode":"AUTO"'
m=$(cap_lines)
console rse2e-sim-b "overtemp" "servo_fault 2" "stall"
check_retained "B reported errors list all faults" "turret/$B/state/reported" \
  BATTERY_LOW OVERTEMP SERVO_FAULT STALL '"detail":"servo 2"'
sleep 2
alerts=$(cap | grep "^turret/$B/evt/alert " || true)
for k in BATTERY_LOW OVERTEMP SERVO_FAULT STALL; do
  c=$(printf '%s\n' "$alerts" | grep -c "\"kind\":\"$k\"" || true)
  [ "$c" = 1 ] && ok "one evt/alert $k" || bad "evt/alert $k count $c"
done
cap_since "$m" | grep "^turret/$B/telemetry " | tail -1 | grep -q '"fault_flags":15' \
  && ok "B telemetry fault_flags=15" || bad "B telemetry fault_flags"
console rse2e-sim-b "clear"
check_retained "B clear -> errors []" "turret/$B/state/reported" '"errors":[]'
[ -z "$(cap | grep "^turret/$A/evt/alert " || true)" ] && ok "no alerts leaked to A" || bad "A got alerts"

say "clean shutdown publishes OFFLINE itself"
docker stop -t 5 rse2e-sim-b >/dev/null
check_retained "B status OFFLINE with ts_ms (self-published)" "turret/$B/status" '"state":"OFFLINE"' '"ts_ms":'

say "contract validation of every captured robot payload"
sleep 1
cap > "$OUT/capture.txt"
echo "captured $(wc -l < "$OUT/capture.txt") messages -> e2e/out/capture.txt"
if docker run --rm -v "$CONTRACTS:/contracts:ro" -v "$OUT:/out:ro" -v "$HERE:/e2e:ro" python:3.12-slim sh -c \
  "pip install -q --root-user-action=ignore jsonschema referencing >/dev/null 2>&1 && python -I /e2e/validate_capture.py /contracts /out/capture.txt"; then
  ok "captured payloads match contracts/mqtt"
else
  bad "captured payloads failed contract validation"
fi

say "result: $PASS passed, $FAIL failed"
[ "$FAIL" = 0 ]
