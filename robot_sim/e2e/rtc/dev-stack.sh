#!/usr/bin/env bash
# Manual-test stack for the tank arena, isolated from the main compose
# stack: Mosquitto :18830, DynamoDB :18181, server :18088 (DEV_UI, game
# service), arena_sim, N tanks (robot_sim --rtc --arena), Flutter web app
# :18090. Players p1@example.com, p2@example.com, … (password123), each
# owning one tank. State in $D.
#   PLAYERS=2 robot_sim/e2e/rtc/dev-stack.sh up | down
set -u
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
D=${D:-/tmp/mt-rtc-dev}
P=mt-rtc-dev
down() {
  [ -f "$D/server.pid" ] && kill "$(cat "$D/server.pid")" 2>/dev/null
  [ -f "$D/web.pid" ] && kill "$(cat "$D/web.pid")" 2>/dev/null
  docker rm -f $P-mq $P-ddb $P-sim $P-arena $(docker ps -aq --filter "name=^$P-sim-") >/dev/null 2>&1
  # Whatever still holds our ports (a pid file can be stale).
  for port in 18088 18090; do
    pid=$(ss -ltnpH "sport = :$port" 2>/dev/null | sed -n 's/.*pid=\([0-9]*\).*/\1/p' | head -1)
    [ -n "$pid" ] && kill "$pid" 2>/dev/null
  done
  sleep 0.5
}
if [ "${1:-up}" = down ]; then down; echo "stopped"; exit 0; fi
down; rm -rf "$D"; mkdir -p "$D"

printf 'listener 1883\nallow_anonymous true\n' >"$D/mosquitto.conf"
docker run -d --name $P-mq -p 18830:1883 -v "$D/mosquitto.conf:/mosquitto/config/mosquitto.conf:ro" eclipse-mosquitto:2 >/dev/null
docker run -d --name $P-ddb -p 18181:8000 amazon/dynamodb-local >/dev/null
openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out "$D/jwt.pem" 2>/dev/null
openssl pkey -in "$D/jwt.pem" -pubout -out "$D/jwt.pub.pem"
touch "$D/passwd"

export PORT=18088 LOG_FORMAT=console LOG_LEVEL=info JWT_PRIVATE_KEY_FILE="$D/jwt.pem" JWT_ISSUER=mobturret-local \
  AWS_REGION=us-east-1 AWS_ACCESS_KEY_ID=x AWS_SECRET_ACCESS_KEY=x DYNAMODB_ENDPOINT=http://localhost:18181 \
  DYNAMODB_CREATE_TABLES=true USERS_TABLE=RtcDev_Users TURRETS_TABLE=RtcDev_Turrets \
  MQTT_BROKER_URL=tcp://localhost:18830 MQTT_USERNAME=srv MQTT_PASSWORD=x MQTT_CLIENT_ID=$P-server \
  MOSQUITTO_PASSWD_FILE="$D/passwd" MOSQUITTO_RELOAD_CMD=true CORS_ALLOW_ORIGINS='*' DEV_UI=true
cd "$ROOT/server"
go build -o "$D/server" ./cmd/server && go build -o "$D/provision" ./cmd/provision || exit 1
sleep 2
(cd "$D" && setsid nohup ./server >"$D/server.log" 2>&1 </dev/null & echo $! >"$D/server.pid")
for _ in $(seq 1 40); do curl -sf localhost:18088/healthz >/dev/null && break; sleep 0.5; done
curl -sf localhost:18088/healthz >/dev/null || { echo "server not healthy"; tail -30 "$D/server.log"; exit 1; }
API=http://localhost:18088 PW=password123
N=${PLAYERS:-2}

docker run -d --name $P-arena --network host -v mobturret-rs-build:/build:ro robot_sim-dev \
  /build/apps/arena_sim/arena_sim --broker tcp://localhost:18830 --client-id $P-arena >/dev/null

: >"$D/players.txt"
for i in $(seq 1 "$N"); do
  "$D/provision" -env "" >"$D/robot$i.env" 2>"$D/prov.log" || { cat "$D/prov.log"; exit 1; }
  ( . "$D/robot$i.env"
    EMAIL=p$i@example.com
    curl -s -o /dev/null -X POST $API/auth/signup -H 'Content-Type: application/json' -d "{\"email\":\"$EMAIL\",\"password\":\"$PW\"}"
    TOKEN=$(curl -s -X POST $API/auth/login -H 'Content-Type: application/json' -d "{\"email\":\"$EMAIL\",\"password\":\"$PW\"}" | python3 -c 'import sys,json;print(json.load(sys.stdin)["token"])')
    curl -s -o /dev/null -X POST $API/turrets/claim -H "Authorization: Bearer $TOKEN" -H 'Content-Type: application/json' -d "$CLAIM_QR"
    docker run -d --name $P-sim-$i --network host -v mobturret-rs-build:/build:ro -v "$D:/w:ro" robot_sim-dev \
      /build/apps/robot_sim/robot_sim --robot-id "$ROBOT_ID" --broker tcp://localhost:18830 \
      --username "$MQTT_USERNAME" --password "$MQTT_PASSWORD" --rtc true --arena true \
      --lease-pubkey /w/jwt.pub.pem >/dev/null
    echo "$EMAIL / $PW  robot $ROBOT_ID  (logs: docker logs -f $P-sim-$i)" >>"$D/players.txt" )
done
cp "$D/robot1.env" "$D/robot.env"   # single-robot tools (e2e client) keep working

if [ "${SKIP_WEB:-0}" != 1 ]; then
  cd "$ROOT/gun_bot_mobile"
  PATH=$HOME/flutter/bin:$PATH flutter build web --dart-define=API_BASE_URL=$API >"$D/web-build.log" 2>&1 \
    || { tail -20 "$D/web-build.log"; exit 1; }
  (cd build/web && setsid nohup python3 -m http.server 18090 >"$D/web.log" 2>&1 </dev/null & echo $! >"$D/web.pid")
fi
sleep 1
cat "$D/players.txt"
