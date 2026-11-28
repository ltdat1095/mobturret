#!/usr/bin/env bash
#
# Offline tests for gun_bot/tools/m33.sh, driven by the mock board in
# mock_board.py.  No hardware required.
#
#   gun_bot/tools/tests/run_tests.sh
#
# What it checks:
#   1. a full `deploy` against the mock board: version numbering, upload,
#      remoteproc stop/start, console capture, A55 probe, summary file
#   2. the version counter increments between deploys
#   3. the deploy refuses to run when the board is unreachable
#   4. the console capture picks up the boot banner (via a socat pty pair)
set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TOOLS="$(cd "$HERE/.." && pwd)"
M33="$TOOLS/m33.sh"
MOCK="$HERE/mock_board.py"

WORK="$(mktemp -d)"
ROOT="$WORK/board"
PASS=0
FAIL=0

ok()  { echo "PASS  $*"; PASS=$((PASS + 1)); }
bad() { echo "FAIL  $*"; FAIL=$((FAIL + 1)); }

cleanup() {
    [[ -n "${SOCAT_PID:-}" ]] && kill "$SOCAT_PID" 2>/dev/null
    rm -rf "$WORK"
}
trap cleanup EXIT

export MOCK_BOARD_ROOT="$ROOT"
export M33_SSH="$HERE/mock_ssh.sh"
export M33_SCP="$HERE/mock_scp.sh"
export M33_CONSOLE_PORT="$WORK/ttyA"

# --- fake board prep -------------------------------------------------------
mkdir -p "$ROOT/lib/firmware" "$ROOT/sys/class/remoteproc/remoteproc0" "$ROOT/dev"
printf 'offline\n' > "$ROOT/sys/class/remoteproc/remoteproc0/state"
# Pre-existing firmware: the version counter must continue past v33.
: > "$ROOT/lib/firmware/zephyr_rpmsg_20260903_v33.elf"
: > "$ROOT/lib/firmware/zephyr_ping_20260902.elf"

# --- fake M33 console (a pty pair wired to socat) --------------------------
# The banner is printed when the mock board's remoteproc reaches "running",
# which is what the real M33 does on boot.
if command -v socat >/dev/null 2>&1; then
    socat pty,raw,echo=0,link="$WORK/ttyA" pty,raw,echo=0,link="$WORK/ttyB" &
    SOCAT_PID=$!
    sleep 1
    (
        exec 3>"$WORK/ttyB"
        printed=0
        for _ in $(seq 1 200); do
            if [[ "$(cat "$ROOT/sys/class/remoteproc/remoteproc0/state" 2>/dev/null)" == "running" ]] && ((printed == 0)); then
                printf '============================================================\n MobTurret M33 firmware — RPMsg build\n LPUART3 BAUD  = 0x17000001\n' >&3
                printed=1
            fi
            sleep 0.1
        done
    ) &
else
    echo "SKIP  console test (socat not installed)"
fi

run_deploy() {  # $1 = extra args
    "$M33" deploy --host 127.0.0.1 --no-build --no-helloworld \
        --drain-secs 1 --console-secs 3 "$@" 2>&1
}

# --- 1. full deploy --------------------------------------------------------
echo "== deploy"
OUT="$(run_deploy)"
echo "$OUT" | sed 's/^/    /'

LOGS="$(ls -1dt "$TOOLS"/logs/*/ 2>/dev/null | head -1)"
[[ -n "$LOGS" ]] && ok "run directory created" || bad "no run directory created"

# The version must continue past v33 (the last version in the bisect log).
FIRST_VER="$(ls "$ROOT/lib/firmware/" | grep -oE '_v[0-9]+\.elf$' | tr -d '_v.elf' | sort -n | tail -1)"
[[ -n "$FIRST_VER" ]] && ((FIRST_VER > 33)) \
    && ok "firmware uploaded as v${FIRST_VER} (continues past v33)" \
    || bad "firmware not uploaded with the expected version"

STATE="$(cat "$ROOT/sys/class/remoteproc/remoteproc0/state" 2>/dev/null)"
[[ "$STATE" == "running" ]] && ok "remoteproc state = running" \
    || bad "remoteproc state = '$STATE', expected running"

[[ -f "$ROOT/dev/rpmsg_ctrl0" ]] && ok "/dev/rpmsg_ctrl0 appeared after start" \
    || bad "/dev/rpmsg_ctrl0 missing"

if [[ -f "$LOGS/summary.txt" ]]; then
    ok "summary.txt written"
    grep -q 'rpmsg devs:.*rpmsg_ctrl0' "$LOGS/summary.txt" \
        && ok "summary lists the rpmsg devices" \
        || bad "summary does not list the rpmsg devices"
else
    bad "summary.txt missing"
fi

if [[ -n "${SOCAT_PID:-}" ]]; then
    if [[ -f "$LOGS/console.log" ]] && grep -q 'LPUART3 BAUD' "$LOGS/console.log"; then
        ok "console capture picked up the boot banner"
    else
        bad "console capture did not pick up the boot banner"
    fi
fi

# --- 2. version counter increments ----------------------------------------
echo "== version counter"
OUT2="$(run_deploy)"
SECOND_VER="$(ls "$ROOT/lib/firmware/" | grep -oE '_v[0-9]+\.elf$' | tr -d '_v.elf' | sort -n | tail -1)"
[[ -n "$SECOND_VER" ]] && ((SECOND_VER == FIRST_VER + 1)) \
    && ok "second deploy used v${SECOND_VER} (one past v${FIRST_VER})" \
    || bad "second deploy used v${SECOND_VER}, expected v$((FIRST_VER + 1))"

# --- 3. unreachable board --------------------------------------------------
echo "== unreachable board"
OUT3="$("$M33" deploy --host 192.0.2.1 --no-build 2>&1)"
RC=$?
[[ $RC -ne 0 ]] && ok "deploy exits non-zero when the board is down" \
    || bad "deploy exited 0 with an unreachable board"
grep -q "not reachable" <<<"$OUT3" && ok "unreachable board is reported clearly" \
    || bad "no clear 'not reachable' message"

# --- 4. rollback ------------------------------------------------------------
echo "== rollback"
OUT4="$("$M33" rollback --host 127.0.0.1 --drain-secs 1 --console-secs 2 2>&1)"
grep -q "zephyr_ping_20260902.elf" <<<"$OUT4" && ok "rollback picks the ping-only firmware" \
    || bad "rollback did not pick the ping-only firmware"

# --- 5. SoC crash path ------------------------------------------------------
# The M33 takes the A55's wifi down with it: the script must stop and ask
# for the physical unplug, never try to "fix" it in software.
echo "== SoC crash"
printf 'offline\n' > "$ROOT/sys/class/remoteproc/remoteproc0/state"
OUT5="$(MOCK_CRASH=1 M33_PING="$HERE/mock_ping.sh" \
        "$M33" deploy --host 127.0.0.1 --no-build --no-helloworld \
        --drain-secs 1 --console-secs 2 2>&1)"
RC5=$?
[[ $RC5 -ne 0 ]] && ok "deploy exits non-zero on a SoC crash" \
    || bad "deploy exited 0 despite a crashed SoC"
grep -q "crashed the SoC" <<<"$OUT5" && ok "the crash is named in the output" \
    || bad "no clear crash message"
grep -qi "unplug" <<<"$OUT5" && ok "the physical recovery is spelled out" \
    || bad "the output does not tell the user to unplug the cable"
grep -qiE "reboot|software" <<<"$OUT5" && ok "the output warns against a software recovery" \
    || bad "no warning against a software recovery"

echo
echo "passed: $PASS   failed: $FAIL"
[[ $FAIL -eq 0 ]]
