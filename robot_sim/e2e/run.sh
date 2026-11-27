#!/usr/bin/env bash
# robot_sim end-to-end check against a real Mosquitto (mosquitto_pub stands
# in for the server / authority). Reproduces the PLAN.md M4 + M5 "Done
# when" lines, checks the per-robot ACL, then validates every captured
# robot payload against contracts/mqtt.
#
#   robot_sim/e2e/run.sh          build image, run scenario, tear down
#   robot_sim/e2e/run.sh --tls    same scenario over mutual TLS (P2-M3): the
#                                 broker mirrors AWS IoT Core's identity rules
#                                 (client cert required, identity = cert CN =
#                                 robot_id), plus negative TLS cases
#   ... --keep                    leave broker + sims running afterwards
#   SKIP_BUILD=1 ...              reuse an existing image
#   IMAGE=<tag> ...               image to build / use (default robot_sim:dev)
#
# Needs Docker. Works from Git Bash on Windows and from Linux.
set -euo pipefail
export MSYS_NO_PATHCONV=1

HERE=$(cd "$(dirname "$0")" && (pwd -W 2>/dev/null || pwd))
SIM_DIR=$(cd "$(dirname "$0")/.." && (pwd -W 2>/dev/null || pwd))
CONTRACTS=$(cd "$(dirname "$0")/../../contracts" && (pwd -W 2>/dev/null || pwd))
KEEP=
TLS=
for arg in "$@"; do
  case $arg in
    --keep) KEEP=1 ;;
    --tls) TLS=1 ;;
    *) echo "usage: $0 [--tls] [--keep]" >&2; exit 2 ;;
  esac
done
IMAGE=${IMAGE:-robot_sim:dev}
A=a1b2c3d4-0000-4000-8000-00000000000a
B=a1b2c3d4-0000-4000-8000-00000000000b
C=a1b2c3d4-0000-4000-8000-00000000000c  # --tls negative cases only
SERVER_PW="srv-$RANDOM$RANDOM"
A_PW="a-$RANDOM$RANDOM"
B_PW="b-$RANDOM$RANDOM"
if [ -n "$TLS" ]; then
  P=rse2etls                # compose project + container prefix
  COMPOSE_FILE=docker-compose.tls.yml
  SVC=mosquitto-tls
  BROKER_URL=ssl://mosquitto-tls:8883
  CERTS=${P}_certs          # volume filled by mosquitto/gen-certs.sh
  CERTVOL=(-v "$CERTS:/certs:ro")
  # The authority is client cert CN "server" (same ACL line as the password broker).
  SRV=(-p 8883 --cafile /certs/ca.crt --cert /certs/server.crt --key /certs/server.key)
  AS_A=(-p 8883 --cafile /certs/ca.crt --cert "/certs/$A.crt" --key "/certs/$A.key")
  CAPTURE_FILE=capture-tls.txt
else
  P=rse2e
  COMPOSE_FILE=docker-compose.yml
  SVC=mosquitto
  BROKER_URL=tcp://mosquitto:1883
  CERTVOL=()
  SRV=(-u server -P "$SERVER_PW")
  AS_A=(-u "$A" -P "$A_PW")
  CAPTURE_FILE=capture.txt
fi
NET=${P}_default
BROKER=$P-broker
OUT="$HERE/out"
PASS=0
FAIL=0

say()  { printf '\n=== %s\n' "$*"; }
ok()   { printf '  PASS %s\n' "$*"; PASS=$((PASS + 1)); }
bad()  { printf '  FAIL %s\n' "$*"; FAIL=$((FAIL + 1)); }

compose() { docker compose -f "$HERE/$COMPOSE_FILE" "$@"; }

cleanup() {
  if [ -n "$KEEP" ]; then
    if [ -n "$TLS" ]; then echo "kept running (mTLS broker on localhost:18883, certs in volume $CERTS)"
    else echo "kept running (broker on localhost:11883, server pw: $SERVER_PW)"; fi
    return
  fi
  docker rm -f $P-sim-a $P-sim-b $P-sim-c $P-capture >/dev/null 2>&1 || true
  compose down -v >/dev/null 2>&1 || true
}
trap cleanup EXIT

# --- MQTT helpers (run inside the broker container) -------------------------
pub_desired() {  # <robot_id> <json>
  docker exec "$BROKER" mosquitto_pub "${SRV[@]}" -q 1 -r -t "turret/$1/state/desired" -m "$2"
}
retained() {  # <topic>  -> retained payload or empty
  docker exec "$BROKER" mosquitto_sub "${SRV[@]}" -t "$1" -C 1 -W 2 2>/dev/null || true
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
cap()       { docker logs $P-capture 2>/dev/null; }
cap_lines() { cap | wc -l; }
cap_since() { cap | tail -n +"$(($1 + 1))"; }

# --- sims: console via a FIFO so the harness can type commands ---------------
start_sim() {  # <name> <robot_id> <password> [extra robot_sim args...]
  local name=$1 id=$2 pw=$3; shift 3
  local auth=(-e MQTT_USERNAME="$id" -e MQTT_PASSWORD="$pw")
  [ -n "$TLS" ] && auth=("${CERTVOL[@]}" -e MQTT_CA_FILE=/certs/ca.crt \
    -e MQTT_CERT_FILE="/certs/$id.crt" -e MQTT_KEY_FILE="/certs/$id.key")
  docker rm -f "$name" >/dev/null 2>&1 || true
  docker run -d --name "$name" --network "$NET" \
    -e ROBOT_ID="$id" -e BROKER_URL="$BROKER_URL" "${auth[@]}" \
    --entrypoint sh "$IMAGE" -c \
    'mkfifo /tmp/console; sleep infinity > /tmp/console & exec robot_sim "$@" < /tmp/console' sh "$@" >/dev/null
}
console() {  # <name> <command lines...>
  local name=$1; shift
  docker exec "$name" sh -c 'printf "%s\n" "$@" > /tmp/console' sh "$@"
}

# ============================================================================
say "setup ($BROKER_URL)"
mkdir -p "$OUT"
if [ -z "${SKIP_BUILD:-}" ]; then
  docker build -q -t "$IMAGE" -f "$SIM_DIR/docker/Dockerfile" "$SIM_DIR" >/dev/null
fi
if [ -n "$TLS" ]; then  # compose runs certgen (throw-away PKI into the certs volume) first
  IMAGE=$IMAGE TLS_CNS="server $A $B $C" compose up -d "$SVC" >/dev/null 2>&1 \
    || { compose logs; echo "TLS broker failed to start"; exit 1; }
else
  MQ_USERS="server:$SERVER_PW $A:$A_PW $B:$B_PW" compose up -d "$SVC" >/dev/null 2>&1
fi
for _ in $(seq 1 20); do
  rc=0; docker exec "$BROKER" mosquitto_sub "${SRV[@]}" -t probe -W 1 >/dev/null 2>&1 || rc=$?
  [ $rc = 27 ] && break  # 27 = timed out waiting for a message, i.e. connected fine
  sleep 0.5
done
[ "${rc:-1}" = 27 ] || { docker logs "$BROKER"; echo "broker not ready"; exit 1; }
docker rm -f $P-capture >/dev/null 2>&1 || true
docker run -d --name $P-capture --network "$NET" ${CERTVOL[@]+"${CERTVOL[@]}"} eclipse-mosquitto:2 \
  mosquitto_sub -h "$SVC" "${SRV[@]}" -v -t 'turret/#' >/dev/null
echo "broker up, capture running"

# ============================================================================
say "M4: connect, ONLINE, initial reported"
start_sim $P-sim-a "$A" "$A_PW"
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
docker kill $P-sim-a >/dev/null
check_retained "A status OFFLINE via LWT (no ts_ms)" "turret/$A/status" '{"state":"OFFLINE","v":1}'
V=$((V + 1))
pub_desired "$A" "$(desired $V AUTO true)"
start_sim $P-sim-a "$A" "$A_PW"
check_retained "A ONLINE again" "turret/$A/status" '"state":"ONLINE"'
check_retained "A converged to v$V (AUTO, armed)" "turret/$A/state/reported" "\"version_applied\":$V" '"mode":"AUTO"' '"armed":true'

say "M5: disconnect 10 -> OFFLINE -> ONLINE, no lost desired"
console $P-sim-a "disconnect 10"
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
console $P-sim-a "fire"
V=$((V + 1))
pub_desired "$A" "$(desired $V MANUAL true ',"rules":{"fire_cooldown_ms":1000,"ammo_left":2}')"
wait_retained "turret/$A/state/reported" "\"version_applied\":$V" '"ammo_left":2' || bad "arm desired not applied"
console $P-sim-a "fire 120" "fire 120"
sleep 1.3; console $P-sim-a "fire 120"
sleep 1.3; console $P-sim-a "fire 120"
V=$((V + 1))
pub_desired "$A" "$(desired $V MANUAL true ',"rules":{"ammo_left":null}')"
wait_retained "turret/$A/state/reported" "\"version_applied\":$V" '"ammo_left":null' || bad "unlimited desired not applied"
console $P-sim-a "fire" "fire"
sleep 0.4; console $P-sim-a "fire"
console $P-sim-a "estop"
check_retained "estop -> reported SAFE, disarmed" "turret/$A/state/reported" '"mode":"SAFE"' '"armed":false'
console $P-sim-a "fire"
V=$((V + 1))
pub_desired "$A" "$(desired $V AUTO true)"
wait_retained "turret/$A/state/reported" "\"version_applied\":$V" '"mode":"AUTO"' || bad "AUTO desired not applied"
console $P-sim-a "fire"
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
start_sim $P-sim-b "$B" "$B_PW" --faults battery_low --telemetry-hz 1
check_retained "B ONLINE" "turret/$B/status" '"state":"ONLINE"'
pub_desired "$B" "$(desired 1 MANUAL false)"
check_retained "B applies its own v1" "turret/$B/state/reported" '"version_applied":1' '"mode":"MANUAL"' 'BATTERY_LOW'
check_retained "A unaffected (v$V AUTO)" "turret/$A/state/reported" "\"version_applied\":$V" '"mode":"AUTO"'
m=$(cap_lines)
console $P-sim-b "overtemp" "servo_fault 2" "stall"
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
console $P-sim-b "clear"
check_retained "B clear -> errors []" "turret/$B/state/reported" '"errors":[]'
[ -z "$(cap | grep "^turret/$A/evt/alert " || true)" ] && ok "no alerts leaked to A" || bad "A got alerts"

say "ACL: robot A's identity reaches only its own topics"
m=$(cap_lines)
for t in "turret/$B/state/reported" "turret/$B/status" "turret/$B/state/desired" "turret/$A/state/desired"; do
  docker exec "$BROKER" mosquitto_pub "${AS_A[@]}" -q 1 -t "$t" -m '{"forged":true}' >/dev/null 2>&1 \
    || bad "A's identity could not connect (publish to $t)"
done
sleep 1
[ -z "$(cap_since "$m" | grep forged || true)" ] \
  && ok "A cannot publish to B's topics or to any desired" || bad "forged publish got through: $(cap_since "$m" | grep forged)"
own=$(docker exec "$BROKER" mosquitto_sub "${AS_A[@]}" -t "turret/$A/state/desired" -C 1 -W 3 2>/dev/null || true)
[[ "$own" == *'"version":'* ]] && ok "A reads its own retained desired" || bad "A cannot read its own desired: $own"
other=$(docker exec "$BROKER" mosquitto_sub "${AS_A[@]}" -t "turret/$B/state/desired" -C 1 -W 3 2>/dev/null || true)
[ -z "$other" ] && ok "A cannot read B's retained desired" || bad "A read B's desired: $other"

if [ -n "$TLS" ]; then
  say "mTLS negative cases"
  rc=0; docker exec "$BROKER" mosquitto_pub -p 8883 --cafile /certs/ca.crt -q 1 -t "turret/$A/telemetry" -m x \
    >/dev/null 2>&1 || rc=$?
  [ $rc != 0 ] && ok "no client cert -> connection refused (mosquitto_pub rc $rc)" || bad "connected without a client cert"
  rc=0; docker exec "$BROKER" mosquitto_pub -p 8883 --cafile /certs/ca.crt --cert /certs/rogue.crt --key /certs/rogue.key \
    -q 1 -t probe -m x >/dev/null 2>&1 || rc=$?
  [ $rc != 0 ] && ok "client cert CN=server from another CA -> refused (rc $rc)" || bad "rogue-CA cert accepted"

  # The sim must verify the broker: wrong CA bundle -> no connection.
  docker rm -f $P-sim-c >/dev/null 2>&1 || true
  docker run -d --name $P-sim-c --network "$NET" "${CERTVOL[@]}" -e ROBOT_ID="$C" -e BROKER_URL="$BROKER_URL" \
    -e MQTT_CA_FILE=/certs/rogue-ca.crt -e MQTT_CERT_FILE="/certs/$C.crt" -e MQTT_KEY_FILE="/certs/$C.key" \
    "$IMAGE" >/dev/null
  sleep 5
  logs=$(docker logs $P-sim-c 2>&1)
  if [[ "$logs" == *"connect to $BROKER_URL failed"* && "$logs" == *"certificate verify failed"* && "$logs" != *"connected to"* ]]; then
    ok "sim with the wrong CA rejects the broker certificate"
  else
    bad "sim with the wrong CA: $logs"
  fi
  [ -z "$(retained "turret/$C/status")" ] && ok "... and never came ONLINE" || bad "C came ONLINE with the wrong CA"
  docker rm -f $P-sim-c >/dev/null 2>&1 || true

  # TLS >= 1.2: a TLS 1.1-only server (openssl s_server) is refused.
  out=$(docker run --rm "${CERTVOL[@]}" --entrypoint sh "$IMAGE" -c '
    openssl s_server -quiet -accept 9443 -tls1_1 -cipher "DEFAULT@SECLEVEL=0" \
      -cert /certs/broker.crt -key /certs/broker.key >/dev/null 2>&1 &
    sleep 1
    timeout 4 robot_sim --robot-id "$1" --broker ssl://localhost:9443 --ca /certs/ca.crt \
      --cert "/certs/$1.crt" --key "/certs/$1.key" </dev/null' sh "$C" 2>&1 || true)
  [[ "$out" == *"protocol version"* && "$out" != *"connected to"* ]] \
    && ok "TLS 1.1-only server refused (client minimum is TLS 1.2)" || bad "TLS 1.1 server: $out"

  # Clear startup errors, exit code 2.
  for case in "cert without key|-e MQTT_CERT_FILE=/certs/$C.crt|must be given together" \
              "missing cert file|-e MQTT_CERT_FILE=/certs/nope.crt -e MQTT_KEY_FILE=/certs/$C.key|missing, unreadable or empty" \
              "cert on tcp://|-e BROKER_URL=tcp://x:1883 -e MQTT_CERT_FILE=/certs/$C.crt -e MQTT_KEY_FILE=/certs/$C.key|need an ssl://"; do
    IFS='|' read -r what envs msg <<<"$case"
    # shellcheck disable=SC2086  # $envs is a list of -e flags
    rc=0; out=$(docker run --rm "${CERTVOL[@]}" -e ROBOT_ID="$C" -e BROKER_URL="$BROKER_URL" $envs "$IMAGE" 2>&1) || rc=$?
    [ $rc = 2 ] && [[ "$out" == *"$msg"* ]] && ok "$what -> startup error (exit 2)" || bad "$what: rc $rc: $out"
  done
fi

say "clean shutdown publishes OFFLINE itself"
docker stop -t 5 $P-sim-b >/dev/null
check_retained "B status OFFLINE with ts_ms (self-published)" "turret/$B/status" '"state":"OFFLINE"' '"ts_ms":'

say "contract validation of every captured robot payload"
sleep 1
cap > "$OUT/$CAPTURE_FILE"
echo "captured $(wc -l < "$OUT/$CAPTURE_FILE") messages -> e2e/out/$CAPTURE_FILE"
if docker run --rm -v "$CONTRACTS:/contracts:ro" -v "$OUT:/out:ro" -v "$HERE:/e2e:ro" python:3.12-slim sh -c \
  "pip install -q --root-user-action=ignore jsonschema referencing >/dev/null 2>&1 && python -I /e2e/validate_capture.py /contracts /out/$CAPTURE_FILE"; then
  ok "captured payloads match contracts/mqtt"
else
  bad "captured payloads failed contract validation"
fi

say "result: $PASS passed, $FAIL failed"
[ "$FAIL" = 0 ]
