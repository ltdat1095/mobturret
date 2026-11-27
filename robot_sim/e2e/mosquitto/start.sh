#!/bin/sh
# Builds the password file from MQ_USERS="user:pass user2:pass2" (passed
# by run.sh, never written to the host), then starts Mosquitto.
set -e
mkdir -p /mosquitto/data
: > /mosquitto/data/passwd
for u in $MQ_USERS; do
  mosquitto_passwd -b /mosquitto/data/passwd "${u%%:*}" "${u#*:}"
done
cp /mosquitto/config/acl /mosquitto/data/acl
chown mosquitto:mosquitto /mosquitto/data/passwd /mosquitto/data/acl
chmod 0600 /mosquitto/data/passwd /mosquitto/data/acl
exec mosquitto -c /mosquitto/config/mosquitto.conf
