#!/usr/bin/env bash
# MobTurret Phase 1 end-to-end test (PLAN.md M8).
#
# Real Go server + Mosquitto + DynamoDB Local + real robot_sim, driven only
# through the public REST API, the way the app drives it.
#
#   scripts/e2e.sh           # from the repo root; brings the stack up itself
#   scripts/e2e.sh --down    # ... and tears it down (volumes too) at the end
#
# Needs: bash, docker compose v2, go, curl, python3 (or python).
# Env:   GO (default: go), API (default: http://localhost:8080)
set -u
cd "$(dirname "$0")/.."

GO=${GO:-go}
API=${API:-http://localhost:8080}
PY=$(command -v python3 || command -v python) || { echo "need python3"; exit 2; }
DOWN=0; [ "${1:-}" = "--down" ] && DOWN=1
WORK=$(mktemp -d)
SIMS=()
PASS=0; FAIL=0

ok()  { echo "PASS  $*"; PASS=$((PASS+1)); }
bad() { echo "FAIL  $*"; FAIL=$((FAIL+1)); }
# js EXPR: evaluate a Python expression over the JSON on stdin (bound to d).
js()  { "$PY" -c "import sys,json; d=json.load(sys.stdin); print(eval(sys.argv[1]))" "$1"; }

cleanup() {
  for c in "${SIMS[@]}"; do docker rm -f "$c" >/dev/null 2>&1; done
  if [ "$DOWN" = 1 ]; then docker compose down -v >/dev/null 2>&1; fi
  rm -rf "$WORK"
}
trap cleanup EXIT

# --- 1. stack ---
echo "== stack"
(cd server && "$GO" run ./cmd/devinit) || exit 1
docker compose up -d --build dynamodb mosquitto server || exit 1
docker compose --profile sim build robot-sim >/dev/null || exit 1
for _ in $(seq 1 60); do
  [ "$(curl -s -o /dev/null -w '%{http_code}' "$API/healthz")" = 200 ] && break
  sleep 1
done
[ "$(curl -s -o /dev/null -w '%{http_code}' "$API/healthz")" = 200 ] || { echo "server not healthy"; docker compose logs server | tail -30; exit 1; }

# --- 2. provision a robot (server side) ---
(cd server && "$GO" run ./cmd/provision) >"$WORK/robot.env" 2>"$WORK/provision.log" || { cat "$WORK/provision.log"; exit 1; }
# shellcheck disable=SC1091
. "$WORK/robot.env"
echo "robot: $ROBOT_ID"

start_sim() {  # $1 = container name
  docker rm -f "$1" >/dev/null 2>&1
  docker compose --profile sim run -d --name "$1" \
    -e ROBOT_ID="$ROBOT_ID" -e MQTT_USERNAME="$MQTT_USERNAME" -e MQTT_PASSWORD="$MQTT_PASSWORD" \
    robot-sim >/dev/null
  SIMS+=("$1")
}
# wait_for EXPR TIMEOUT_S: poll GET /turrets/{id} until EXPR is True; prints elapsed ms.
wait_for() {
  local t0 deadline body=""
  t0=$(date +%s%3N); deadline=$(( $(date +%s) + $2 ))
  while [ "$(date +%s)" -le "$deadline" ]; do
    body=$(curl -s -H "Authorization: Bearer $TOKEN" "$API/turrets/$ROBOT_ID")
    if [ "$(echo "$body" | js "$1" 2>/dev/null)" = "True" ]; then echo $(( $(date +%s%3N) - t0 )); return 0; fi
    sleep 0.1
  done
  echo "timeout; last body: $body" >&2; return 1
}
patch() {  # $1 = token, $2 = JSON body; prints the response body
  curl -s -X PATCH "$API/turrets/$ROBOT_ID/desired" -H "Authorization: Bearer $1" \
    -H 'Content-Type: application/json' -d "$2"
}
signup_login() {  # $1 = email; prints a token
  curl -s -o /dev/null -X POST "$API/auth/signup" -H 'Content-Type: application/json' \
    -d "{\"email\":\"$1\",\"password\":\"$PW\"}"
  curl -s -X POST "$API/auth/login" -H 'Content-Type: application/json' \
    -d "{\"email\":\"$1\",\"password\":\"$PW\"}" | js "d['token']"
}

echo "== scenario"
PW="correct-horse-battery"
EMAIL="e2e-$(date +%s)-$$@example.com"
code=$(curl -s -o /dev/null -w "%{http_code}" -X POST "$API/auth/signup" -H 'Content-Type: application/json' \
  -d "{\"email\":\"$EMAIL\",\"password\":\"$PW\"}")
[ "$code" = 201 ] && ok "signup 201" || bad "signup $code"
TOKEN=$(curl -s -X POST "$API/auth/login" -H 'Content-Type: application/json' \
  -d "{\"email\":\"$EMAIL\",\"password\":\"$PW\"}" | js "d['token']")
[ -n "$TOKEN" ] && ok "login -> token" || bad "login"

# Claim with exactly the QR payload printed by provisioning.
code=$(curl -s -o /dev/null -w "%{http_code}" -X POST "$API/turrets/claim" -H "Authorization: Bearer $TOKEN" \
  -H 'Content-Type: application/json' -d "$CLAIM_QR")
[ "$code" = 200 ] && ok "claim with CLAIM_QR 200" || bad "claim $code"

# --- 3. robot comes online and converges to the retained desired v1 ---
start_sim mt-e2e-sim-1
ms=$(wait_for "d['status']=='ONLINE' and d.get('reported',{}).get('version_applied')==1 and 'last_telemetry' in d" 30) \
  && ok "sim ONLINE, applied desired v1, telemetry visible (${ms} ms)" || bad "sim did not come online"

# --- 4-6. PATCH mode=AUTO, robot reports the new version and mode ---
v=$(patch "$TOKEN" '{"mode":"AUTO"}' | js "d['version']")
[ "$v" = 2 ] && ok "PATCH mode=AUTO -> 202 version 2" || bad "PATCH version=$v"
ms=$(wait_for "d['reported']['version_applied']==2 and d['reported']['mode']=='AUTO'" 10) \
  && ok "robot reported version 2, reported.mode=AUTO (${ms} ms)" || bad "v2 not applied"

v=$(patch "$TOKEN" '{"mode":"MANUAL","armed":true}' | js "d['version']")
ms=$(wait_for "d['reported']['version_applied']==3 and d['reported']['mode']=='MANUAL' and d['reported']['armed']==True" 10) \
  && ok "MANUAL + armed applied (v$v, ${ms} ms)" || bad "v3 not applied"

patch "$TOKEN" '{"config":{"telemetry_hz":5}}' >/dev/null
wait_for "d['reported']['version_applied']==4" 10 >/dev/null && ok "config patch applied (v4)" || bad "v4 not applied"

code=$(curl -s -o /dev/null -w "%{http_code}" -X PATCH "$API/turrets/$ROBOT_ID/desired" -H "Authorization: Bearer $TOKEN" \
  -H 'Content-Type: application/json' -d '{"fire":true}')
[ "$code" = 400 ] && ok "PATCH {fire:true} rejected 400" || bad "fire patch got $code"

# --- unclean death -> LWT -> OFFLINE; desired changed while offline converges ---
docker kill mt-e2e-sim-1 >/dev/null
ms=$(wait_for "d['status']=='OFFLINE'" 30) && ok "kill sim -> OFFLINE via LWT (${ms} ms)" || bad "no OFFLINE after kill"
v=$(patch "$TOKEN" '{"mode":"SAFE","armed":false}' | js "d['version']")
[ "$v" = 5 ] && ok "PATCH while offline -> version 5" || bad "offline PATCH version=$v"
start_sim mt-e2e-sim-2
ms=$(wait_for "d['status']=='ONLINE' and d['reported']['version_applied']==5 and d['reported']['mode']=='SAFE'" 30) \
  && ok "restarted sim converged to v5 (SAFE) (${ms} ms)" || bad "restart did not converge"

# --- ownership isolation ---
TOKEN2=$(signup_login "e2e2-$(date +%s)-$$@example.com")
code=$(curl -s -o /dev/null -w "%{http_code}" -H "Authorization: Bearer $TOKEN2" "$API/turrets/$ROBOT_ID")
[ "$code" = 404 ] && ok "other user GET robot -> 404" || bad "other user got $code"
code=$(curl -s -o /dev/null -w "%{http_code}" -X POST "$API/turrets/claim" -H "Authorization: Bearer $TOKEN2" \
  -H 'Content-Type: application/json' -d "$CLAIM_QR")
[ "$code" = 409 ] && ok "other user claim with valid code -> 409" || bad "other claim got $code"

# --- CORS preflight for the Flutter web build ---
hdrs=$(curl -s -o /dev/null -D - -X OPTIONS "$API/turrets/$ROBOT_ID/desired" -H 'Origin: http://localhost:5555' \
  -H 'Access-Control-Request-Method: PATCH' -H 'Access-Control-Request-Headers: authorization,content-type' | tr -d '\r')
if echo "$hdrs" | grep -qi '^access-control-allow-headers:.*authorization' \
   && echo "$hdrs" | grep -qi '^access-control-allow-methods:.*PATCH'; then
  ok "CORS preflight allows PATCH + Authorization"
else
  bad "CORS preflight"; echo "$hdrs"
fi

echo "== result: $PASS passed, $FAIL failed"
if [ "$FAIL" != 0 ]; then docker compose logs --tail 40 server mosquitto; fi
[ "$FAIL" = 0 ]
