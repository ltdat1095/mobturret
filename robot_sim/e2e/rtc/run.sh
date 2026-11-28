#!/usr/bin/env bash
# Real-time plane e2e on an isolated stack (own ports / names, does not touch
# the main compose stack): Mosquitto :18830, DynamoDB Local :18181, server
# :18088 (go run), robot_sim --rtc (built in the robot_sim-dev image), and an
# aiortc client playing the app. Usage: robot_sim/e2e/rtc/run.sh
# Env overrides (to run beside another stack): MQ_PORT, DDB_PORT, API_PORT,
# BUILD_VOLUME (docker volume holding the robot_sim build; default
# mt-build-video), E2E_PREFIX (container names).
# ARENA=1: also run arena_sim (from the same build) and robot_sim --arena;
# the client then checks that status.pose moves while driving.
set -u
MQ_PORT=${MQ_PORT:-18830}
DDB_PORT=${DDB_PORT:-18181}
API_PORT=${API_PORT:-18088}
BUILD_VOLUME=${BUILD_VOLUME:-mt-build-video}
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
W=$(mktemp -d)
P=${E2E_PREFIX:-mt-rtc-e2e}
ARENA=${ARENA:-0}
cleanup() {
  kill "${SRV:-}" 2>/dev/null
  docker rm -f $P-mq $P-ddb $P-sim $P-arena >/dev/null 2>&1
  rm -rf "$W"
}
trap cleanup EXIT

printf 'listener 1883\nallow_anonymous true\n' >"$W/mosquitto.conf"
docker rm -f $P-mq $P-ddb $P-sim $P-arena >/dev/null 2>&1
docker run -d --name $P-mq -p $MQ_PORT:1883 -v "$W/mosquitto.conf:/mosquitto/config/mosquitto.conf:ro" eclipse-mosquitto:2 >/dev/null
docker run -d --name $P-ddb -p $DDB_PORT:8000 amazon/dynamodb-local >/dev/null
openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out "$W/jwt.pem" 2>/dev/null
openssl pkey -in "$W/jwt.pem" -pubout -out "$W/jwt.pub.pem"
touch "$W/passwd"

export PORT=$API_PORT LOG_FORMAT=console LOG_LEVEL=info JWT_PRIVATE_KEY_FILE="$W/jwt.pem" JWT_ISSUER=mobturret-local \
  AWS_REGION=us-east-1 AWS_ACCESS_KEY_ID=x AWS_SECRET_ACCESS_KEY=x DYNAMODB_ENDPOINT=http://localhost:$DDB_PORT \
  DYNAMODB_CREATE_TABLES=true USERS_TABLE=RtcE2E_Users TURRETS_TABLE=RtcE2E_Turrets \
  MQTT_BROKER_URL=tcp://localhost:$MQ_PORT MQTT_USERNAME=srv MQTT_PASSWORD=x MQTT_CLIENT_ID=$P-server \
  MOSQUITTO_PASSWD_FILE="$W/passwd" MOSQUITTO_RELOAD_CMD=true RTC_LEASE_TTL=5s
cd "$ROOT/server"
go build -o "$W/server" ./cmd/server && go build -o "$W/provision" ./cmd/provision || exit 1
sleep 2
"$W/server" >"$W/server.log" 2>&1 & SRV=$!
for _ in $(seq 1 40); do curl -sf localhost:$API_PORT/healthz >/dev/null && break; sleep 0.5; done
curl -sf localhost:$API_PORT/healthz >/dev/null || { echo "server not healthy"; tail -30 "$W/server.log"; exit 1; }
"$W/provision" -env "" >"$W/robot.env" 2>"$W/prov.log" || { cat "$W/prov.log"; exit 1; }
. "$W/robot.env"
echo "robot $ROBOT_ID"

ARENA_ARGS=""
CLIENT_MODE=""
if [ "$ARENA" = 1 ]; then
  docker run --rm -v $BUILD_VOLUME:/build:ro robot_sim-dev test -x /build/apps/arena_sim/arena_sim ||
    { echo "ARENA=1: no arena_sim in $BUILD_VOLUME (build the arena_sim target)"; exit 1; }
  docker run -d --name $P-arena --network host -v $BUILD_VOLUME:/build:ro robot_sim-dev \
    /build/apps/arena_sim/arena_sim --broker tcp://localhost:$MQ_PORT --client-id $P-arena >/dev/null
  ARENA_ARGS="--arena true"
  CLIENT_MODE=arena
fi
docker run -d --name $P-sim --network host -v $BUILD_VOLUME:/build:ro -v "$W:/w:ro" robot_sim-dev \
  /build/apps/robot_sim/robot_sim --robot-id "$ROBOT_ID" --broker tcp://localhost:$MQ_PORT \
  --username "$MQTT_USERNAME" --password "$MQTT_PASSWORD" --rtc true --lease-pubkey /w/jwt.pub.pem $ARENA_ARGS >/dev/null
sleep 2

docker run --rm --network host -v "$ROOT/robot_sim/e2e/rtc:/e:ro" python:3.12-slim sh -c \
  "pip -q install aiortc av requests >/dev/null 2>&1 && python /e/client.py http://localhost:$API_PORT rtc-e2e@example.com correct-horse-battery '$CLAIM_QR' $CLIENT_MODE"
rc=$?
if [ $rc != 0 ]; then
  echo "--- robot_sim"; docker logs $P-sim 2>&1 | tail -30
  echo "--- server"; tail -20 "$W/server.log"
  [ "$ARENA" = 1 ] && { echo "--- arena_sim"; docker logs $P-arena 2>&1 | tail -20; }
fi
exit $rc
