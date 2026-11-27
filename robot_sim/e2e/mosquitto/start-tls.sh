#!/bin/sh
# Copies the broker's cert/key (from gen-certs.sh, volume /certs) and the
# shared ACL where the mosquitto user can read them, then starts the mTLS
# broker.
set -e
mkdir -p /mosquitto/data/certs
cp /certs/ca.crt /certs/broker.crt /certs/broker.key /mosquitto/data/certs/
cp /mosquitto/config/acl /mosquitto/data/acl
chown -R mosquitto:mosquitto /mosquitto/data
chmod 0600 /mosquitto/data/certs/broker.key /mosquitto/data/acl
exec mosquitto -c /mosquitto/config/mosquitto-tls.conf
