#!/bin/sh
# Real-turret robot on the FRDM-iMX93: robot_sim core + RpmsgTurret backend.
. /opt/mobturret/etc/robot.env
export LD_LIBRARY_PATH=/opt/mobturret/lib
exec /opt/mobturret/bin/robot_sim \
  --robot-id "$ROBOT_ID" --username "$MQTT_USERNAME" --password "$MQTT_PASSWORD" \
  --broker "${BROKER_URL:-tcp://192.168.88.246:18830}" \
  --rtc true --video true --camera /dev/video0 --video-fps 15 --video-kbps 1500 --lease-pubkey /opt/mobturret/etc/lease.pub.pem \
  --backend rpmsg --log-level info
