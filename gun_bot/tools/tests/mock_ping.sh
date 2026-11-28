#!/usr/bin/env bash
# Mock `ping` for the offline tests -- see mock_board.py.
#
# Succeeds normally, but fails once the mock board's remoteproc is
# "running" and MOCK_CRASH=1 -- that simulates the SoC crash where the M33
# takes the A55's wifi down with it.
ROOT="${MOCK_BOARD_ROOT:-/tmp/m33-mock/board}"
STATE="$ROOT/sys/class/remoteproc/remoteproc0/state"

crashed=0
if [[ "${MOCK_CRASH:-0}" == "1" && "$(cat "$STATE" 2>/dev/null)" == "running" ]]; then
    crashed=1
fi

if ((crashed)); then
    echo "--- ping statistics for the board ---"
    echo "4 packets transmitted, 0 received, +DUP, 100% packet loss, time 3062ms"
    exit 1
fi

exec ping "$@"
