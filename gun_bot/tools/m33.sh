#!/usr/bin/env bash
#
# m33.sh -- automated build / deploy / restart loop for the FRDM-iMX93 M33.
#
# Wraps the manual procedure in gun_bot/HOW_TO_DEBUG.md into one command so
# an RPMsg bisect iteration is a single step.  Every rule that the bisect
# logs (gun_bot/RPMSG_BISECT_20260902.md, gun_bot/RPMSG_BISECT_20260903.md)
# taught us is enforced here rather than left to memory:
#
#   * the M33 is stopped BEFORE the console is drained  (stale-buffer rule)
#   * the console is drained for >= 30 s                 (v22 false positive)
#   * the console reader is started BEFORE `echo start`  (boot banner is
#     printed within the first second)
#   * the console is read for >= 60 s                   (LPUART2 liveness)
#   * the A55 wifi is pinged right after the start       (SoC-crash signal)
#
# Usage:
#   gun_bot/tools/m33.sh deploy          # build + upload + restart + verify
#   gun_bot/tools/m33.sh build           # build only
#   gun_bot/tools/m33.sh restart         # restart the M33 with the current ELF
#   gun_bot/tools/m33.sh probe           # A55-side diagnostics, no restart
#   gun_bot/tools/m33.sh console         # capture the M33 console
#   gun_bot/tools/m33.sh status          # board + remoteproc state
#   gun_bot/tools/m33.sh rollback        # boot the known-good ping-only ELF
#   gun_bot/tools/m33.sh reboot          # full A55 reboot (drops wifi!)
#
# Options:
#   --host IP        A55 address              (default 192.168.1.94)
#   --tag NAME       extra suffix on the firmware name
#   --no-build       reuse the existing debug/zephyr/zephyr.elf
#   --clean          wipe debug/ before building
#   --console-secs N seconds of console capture   (default 60)
#   --drain-secs N   seconds to drain the console   (default 30)
#   --fast           short drain/capture (5 s / 15 s) -- for quick pokes only
#   --no-console     skip console capture entirely
#   --no-probe       skip the A55-side diagnostics
#   --no-helloworld do not run the A55 helloworld endpoint test
#   --reboot-a55     reboot the A55 Linux board before deploying
#   --insecure-host-key
#                    skip SSH host-key checking (only right after a reflash,
#                    when the board's host key changed; the default is
#                    StrictHostKeyChecking=accept-new)
#
# Env: M33_HOST, M33_CONSOLE_PORT, M33_CONSOLE_BAUD
set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
FW_DIR="$REPO/gun_bot/m33_firmware/gun_controller"
ELF="$FW_DIR/debug/zephyr/zephyr.elf"
LOG_ROOT="$HERE/logs"

HOST="${M33_HOST:-192.168.1.94}"
CONSOLE_PORT="${M33_CONSOLE_PORT:-/dev/ttyACM1}"
CONSOLE_BAUD="${M33_CONSOLE_BAUD:-115200}"

DRAIN_SECS=30
CAPTURE_SECS=60
DO_BUILD=1
DO_CLEAN=0
DO_CONSOLE=1
DO_PROBE=1
DO_HELLOWORLD=1
REBOOT_A55=0
TAG=""
LOGDIR=""

SSH_OPTS=(-o StrictHostKeyChecking=accept-new
          -o ConnectTimeout=6 -o LogLevel=ERROR -o BatchMode=yes)
INSECURE_HOST_KEY=0
# Overridable transport, so the flow can be exercised against a mock board
# (see gun_bot/tools/tests/).
SSH_BIN="${M33_SSH:-ssh}"
SCP_BIN="${M33_SCP:-scp}"
PING_BIN="${M33_PING:-ping}"

# The board's SSH host key lives on its own rootfs, so it only changes after
# a reflash.  `accept-new` (the default) accepts an unknown key once and
# refuses a *changed* one -- use --insecure-host-key right after a reflash.
apply_host_key_mode() {
    if ((INSECURE_HOST_KEY)); then
        SSH_OPTS[0]="-o StrictHostKeyChecking=no"
        SSH_OPTS+=(-o UserKnownHostsFile=/dev/null)
    fi
}

# --------------------------------------------------------------------------
# helpers
# --------------------------------------------------------------------------

say()  { printf '\n\033[1;36m==> %s\033[0m\n' "$*"; }
info() { printf '    %s\n' "$*"; }
warn() { printf '\033[1;33m    WARN: %s\033[0m\n' "$*"; }
err()  { printf '\033[1;31m    ERR:  %s\033[0m\n' "$*" >&2; }
die()  { err "$*"; exit 1; }

# The console capture runs in the background; never leave it behind.
CAP_PID=""
cleanup_capture() {
    if [[ -n "${CAP_PID:-}" ]] && kill -0 "$CAP_PID" 2>/dev/null; then
        kill "$CAP_PID" 2>/dev/null
    fi
}
trap cleanup_capture EXIT

ssh_() { "$SSH_BIN" "${SSH_OPTS[@]}" "root@$HOST" "$@"; }

board_ping() {
    "$PING_BIN" -c "${1:-3}" -W 2 "$HOST" >/dev/null 2>&1
}

require_tools() {
    local missing=()
    for t in "$@"; do
        command -v "$t" >/dev/null 2>&1 || missing+=("$t")
    done
    ((${#missing[@]} == 0)) || die "missing tool(s): ${missing[*]}"
}

# Ask the board for a value; returns non-zero if the board is unreachable.
board() { ssh_ "$@" 2>/dev/null; }

# Same, but always prints something and never fails the caller.
board_out() {
    local o
    o="$(board "$@")" || { echo "<unreachable>"; return 0; }
    if [[ -z "$o" ]]; then echo "<none>"; else printf '%s\n' "$o"; fi
}

# --------------------------------------------------------------------------
# board primitives (mirrors HOW_TO_DEBUG.md section 3)
# --------------------------------------------------------------------------

remoteproc_stop() {
    ssh_ 'bash -s' <<'REMOTE' >/dev/null 2>&1
for i in 1 2 3 4 5 6 7 8; do
  s=$(cat /sys/class/remoteproc/remoteproc0/state 2>/dev/null)
  [ "$s" = "offline" ] && break
  echo stop > /sys/class/remoteproc/remoteproc0/state 2>/dev/null
  sleep 2
done
REMOTE
    local st
    st="$(board 'cat /sys/class/remoteproc/remoteproc0/state')"
    [ "$st" = "offline" ] || [ -z "$st" ]
}

remoteproc_start() {
    local name="$1"
    # Bare file name: the kernel's request_firmware() already searches
    # /lib/firmware. An absolute path only worked on the stock NXP image
    # (usermode fallback); on the imx93-gunbot image it times out (-110).
    ssh_ "echo $name > /sys/class/remoteproc/remoteproc0/firmware && \
          echo start > /sys/class/remoteproc/remoteproc0/state"
    sleep 3
    local st
    st="$(board 'cat /sys/class/remoteproc/remoteproc0/state')"
    if [[ "$st" != "running" ]]; then
        warn "remoteproc state is '${st:-<unknown>}', expected 'running'"
        warn "the M33 did not come up -- check dmesg on the A55"
    fi
    printf '%s\n' "$st"
}

# --------------------------------------------------------------------------
# version numbering
# --------------------------------------------------------------------------

next_version() {
    local max=0 v n
    # The board is authoritative -- it holds every firmware we ever ran.
    while read -r v; do
        [[ "$v" =~ ^v([0-9]+)$ ]] || continue
        n="${BASH_REMATCH[1]}"
        ((n > max)) && max=$n
    done < <(board 'ls /lib/firmware/ 2>/dev/null' | grep -oE '_v[0-9]+\.elf' \
             | sed -E 's/_v([0-9]+)\.elf/\1/; s/^/v/')
    # A local counter covers the case where old firmware was pruned.
    if [[ -f "$LOG_ROOT/.version" ]]; then
        local local_max
        local_max="$(cat "$LOG_ROOT/.version")"
        [[ "$local_max" =~ ^[0-9]+$ ]] && ((local_max > max)) && max=$local_max
    fi
    local next=$((max + 1))
    printf '%s\n' "$next" > "$LOG_ROOT/.version"
    echo "$next"
}

# --------------------------------------------------------------------------
# build
# --------------------------------------------------------------------------

cmd_build() {
    require_tools cmake
    say "Building M33 firmware"
    if ((DO_CLEAN)); then
        info "wiping debug/"
        rm -rf "$FW_DIR/debug"
    fi
    ( cd "$FW_DIR" && cmake --preset=debug && cmake --build --preset=debug ) \
        || die "build failed"
    [[ -f "$ELF" ]] || die "no ELF at $ELF"
    info "$(stat -c '%s bytes' "$ELF")  $ELF"
}

check_resource_table() {
    # The A55 imx-rproc driver needs a .resource_table section in the ELF.
    # With CONFIG_OPENAMP_COPY_RSC_TABLE=y the firmware copies it at boot to
    # the overlay's zephyr,ipc_rsc_table (M33 0x2001e000 == A55 0x2021e000,
    # the DTB rsc-table node), so the section's own link address does not
    # matter -- only that it exists (gun_bot/RPMSG.md section 2).
    local out=""
    if command -v readelf >/dev/null 2>&1; then
        out="$(readelf -SW "$ELF" 2>/dev/null | grep -i 'resource_table' || true)"
    elif command -v objdump >/dev/null 2>&1; then
        out="$(objdump -h "$ELF" 2>/dev/null | grep -i 'resource_table' || true)"
    fi
    if [[ -n "$out" ]]; then
        info "resource_table: PRESENT"
    else
        warn "resource_table: ABSENT -- the A55 will print 'No resource table in elf'"
        warn "                and no virtio/RPMsg channel will ever form."
    fi
}

# --------------------------------------------------------------------------
# console
# --------------------------------------------------------------------------

drain_console() {
    ((DO_CONSOLE)) || return 0
    [ -e "$CONSOLE_PORT" ] || { warn "no $CONSOLE_PORT -- skipping drain"; return 0; }
    say "Draining $CONSOLE_PORT for ${DRAIN_SECS}s (clear stale firmware bytes)"
    python3 "$HERE/m33_console.py" --port "$CONSOLE_PORT" --baud "$CONSOLE_BAUD" \
        drain --seconds "$DRAIN_SECS" 2>&1 | sed 's/^/    /'
}

start_console_capture() {
    ((DO_CONSOLE)) || return 1
    [ -e "$CONSOLE_PORT" ] || { warn "no $CONSOLE_PORT -- console capture disabled"; return 1; }
    python3 "$HERE/m33_console.py" --port "$CONSOLE_PORT" --baud "$CONSOLE_BAUD" \
        capture --seconds "$CAPTURE_SECS" --out "$LOGDIR/console.log" \
        >"$LOGDIR/console.capture.log" 2>&1 &
    CAP_PID=$!
    info "console capture running (pid $CAP_PID, ${CAPTURE_SECS}s) -> $LOGDIR/console.log"
    return 0
}

# --------------------------------------------------------------------------
# A55-side diagnostics
# --------------------------------------------------------------------------

probe_board() {
    say "A55 diagnostics"
    board 'bash -s' <<'REMOTE' 2>&1 | sed 's/^/    /'
echo "== remoteproc state =="
cat /sys/class/remoteproc/remoteproc0/state 2>&1
echo "== firmware =="
cat /sys/class/remoteproc/remoteproc0/firmware 2>&1
echo "== rpmsg devices =="
ls -l /dev/rpmsg* 2>&1
echo "== rpmsg channels (sysfs) =="
ls /sys/bus/rpmsg/devices 2>&1
echo "== dmesg (rpmsg/remoteproc filtered) =="
dmesg 2>/dev/null | grep -Ei 'remoteproc|rpmsg|virtio|imx_rproc|invalid addr|kick|mu[0-9]' | tail -40
echo "== full dmesg tail =="
dmesg 2>/dev/null | tail -20
REMOTE
}

run_helloworld() {
    # RPMsg echo test: bind rpmsg_char to the M33's "turret-ctrl" channel
    # and check that 20 messages come back verbatim (Phase-0 echo firmware).
    ((DO_HELLOWORLD)) || return 0
    say "A55 RPMsg echo test (turret-ctrl)"
    board 'bash -s' <<'REMOTE' 2>&1 | sed 's/^/    /'
sleep 1
D=$(ls -d /sys/bus/rpmsg/devices/*turret-ctrl* 2>/dev/null | head -1)
[ -n "$D" ] || { echo "FAIL: no turret-ctrl channel (M33 did not announce it)"; exit 0; }
modprobe rpmsg_char 2>/dev/null
before=$(ls /dev/rpmsg[0-9]* 2>/dev/null)
echo rpmsg_chrdev > "$D/driver_override"
echo "$(basename "$D")" > /sys/bus/rpmsg/drivers/rpmsg_chrdev/bind 2>/dev/null
sleep 0.5
dev=$(ls /dev/rpmsg[0-9]* 2>/dev/null | grep -vxF "$before" | head -1)
[ -n "$dev" ] || dev=$(ls /dev/rpmsg[0-9]* 2>/dev/null | tail -1)
python3 - "$dev" <<'PY'
import os, select, sys
fd = os.open(sys.argv[1], os.O_RDWR)
ok = 0
for i in range(20):
    msg = b"echo-%02d" % i
    os.write(fd, msg)
    r, _, _ = select.select([fd], [], [], 1.0)
    if r and os.read(fd, 512) == msg:
        ok += 1
print("%s: echo %d/20 %s" % (sys.argv[1], ok, "PASS" if ok == 20 else "FAIL"))
PY
REMOTE
}

# --------------------------------------------------------------------------
# crash check (HOW_TO_DEBUG.md section 4)
# --------------------------------------------------------------------------

crash_check() {
    say "Crash check (A55 wifi must stay up)"
    local ok=1
    for i in 1 2 3; do
        if board_ping 4; then
            info "ping $HOST ok (attempt $i)"
            ok=0
            break
        fi
        info "ping $HOST FAILED (attempt $i)"
        sleep 5
    done
    if ((ok != 0)); then
        err "A55 wifi is DOWN -- the M33 firmware crashed the SoC."
        err ""
        err "Do NOT try to recover this in software. There is no /sbin/reboot"
        err "and no sudo on this host. Recovery is physical:"
        err "  1. unplug the QinHeng USB cable from the dev box"
        err "  2. wait ~15 s (capacitor drain)"
        err "  3. replug"
        err "  4. wait ~30 s for the A55 to boot"
        err "  5. ssh in and run the /a55-wifi skill to restore wifi"
        exit 1
    fi
    info "no SoC crash detected"
}

# --------------------------------------------------------------------------
# summary
# --------------------------------------------------------------------------

print_summary() {
    local bytes=0
    if ((DO_CONSOLE)) && [[ -f "$LOGDIR/console.log" ]]; then
        bytes="$(stat -c '%s' "$LOGDIR/console.log")"
    fi
    say "Summary"
    {
        echo "run:        $(date -Is)"
        echo "host:       $HOST"
        echo "firmware:   ${FIRMWARE_NAME:-<none>}"
        echo "elf md5:    ${ELF_MD5:-<none>}"
        echo "console:    $bytes bytes captured"
        echo "remoteproc: $(board_out 'cat /sys/class/remoteproc/remoteproc0/state')"
        echo "rpmsg devs: $(board_out 'ls /dev/rpmsg* 2>/dev/null' | tr '\n' ' ')"
        echo "logs:       $LOGDIR"
    } | tee "$LOGDIR/summary.txt" | sed 's/^/    /'

    if [[ -f "$LOGDIR/console.log" ]] && ((bytes > 0)); then
        say "M33 console (first 60 lines)"
        head -60 "$LOGDIR/console.log" | tr -d '\r' \
            | sed 's/[^[:print:]\t]/./g' | sed 's/^/    /'
    elif ((DO_CONSOLE)); then
        warn "console captured 0 bytes -- LPUART2 is SILENT."
        warn "Re-read the run with a longer --console-secs (60 s minimum)."
    fi
}

# --------------------------------------------------------------------------
# commands
# --------------------------------------------------------------------------

cmd_deploy() {
    require_tools ssh scp python3 ping
    ((DO_CONSOLE)) && { command -v python3 >/dev/null || die "need python3"; }

    local stamp
    stamp="$(date +%Y%m%d_%H%M%S)"
    LOGDIR="$LOG_ROOT/$stamp"
    mkdir -p "$LOGDIR"
    say "Run directory: $LOGDIR"

    if ! board_ping 2; then
        err "board $HOST is not reachable (ping failed)."
        err "Check: is the FRDM powered? Is the QinHeng cable plugged in?"
        err "Is wifi up on the A55 (see the /a55-wifi skill)?"
        exit 1
    fi
    if ! board 'true'; then
        err "ssh to root@$HOST failed"
        exit 1
    fi

    if ((REBOOT_A55)); then
        cmd_reboot
    fi

    ((DO_BUILD)) && cmd_build
    [[ -f "$ELF" ]] || die "no ELF at $ELF -- run '$0 build' first"
    check_resource_table

    ELF_MD5="$(md5sum "$ELF" | cut -d' ' -f1)"
    local ver name
    ver="$(next_version)"
    name="zephyr_rpmsg_$(date +%Y%m%d)_v${ver}"
    [[ -n "$TAG" ]] && name="${name}_${TAG}"
    FIRMWARE_NAME="${name}.elf"

    say "Uploading $FIRMWARE_NAME"
    local remote_md5
    remote_md5="$(board "md5sum /lib/firmware/$FIRMWARE_NAME 2>/dev/null | cut -d' ' -f1")"
    if [[ "$remote_md5" == "$ELF_MD5" ]]; then
        warn "an identical ELF is already on the board -- this is a re-run, not a new build"
    fi
    "$SCP_BIN" "${SSH_OPTS[@]}" "$ELF" "root@$HOST:/lib/firmware/$FIRMWARE_NAME" \
        || die "scp failed"
    info "$(board "ls -l /lib/firmware/$FIRMWARE_NAME" | awk '{print $5" bytes"}')"

    say "Stopping the M33"
    if ! remoteproc_stop; then
        warn "remoteproc did not reach 'offline' -- continuing anyway"
    else
        info "remoteproc offline"
    fi

    # Order matters: drain (stale bytes) -> start capture (banner) -> start M33.
    drain_console
    start_console_capture

    say "Starting $FIRMWARE_NAME"
    local state
    state="$(remoteproc_start "$FIRMWARE_NAME")"
    info "remoteproc state: ${state:-<unknown>}"

    crash_check

    if ((DO_CONSOLE)) && [[ -n "${CAP_PID:-}" ]]; then
        say "Waiting for the console capture window (${CAPTURE_SECS}s)"
        wait "$CAP_PID" 2>/dev/null
        CAP_PID=""
    fi

    ((DO_PROBE)) && probe_board
    ((DO_PROBE)) && run_helloworld
    print_summary
    return 0
}

cmd_restart() {
    require_tools ssh ping python3
    local stamp
    stamp="$(date +%Y%m%d_%H%M%S)"
    LOGDIR="$LOG_ROOT/$stamp"
    mkdir -p "$LOGDIR"
    local cur
    cur="$(board 'cat /sys/class/remoteproc/remoteproc0/firmware' | sed 's#.*/##')"
    [[ -n "$cur" ]] || die "cannot read the current firmware from the board"
    FIRMWARE_NAME="$cur"
    say "Restarting the M33 with $cur"
    remoteproc_stop
    drain_console
    start_console_capture
    local state
    state="$(remoteproc_start "$cur")"
    info "remoteproc state: ${state:-<unknown>}"
    crash_check
    if [[ -n "${CAP_PID:-}" ]]; then
        wait "$CAP_PID" 2>/dev/null
        CAP_PID=""
    fi
    ((DO_PROBE)) && probe_board
    print_summary
    return 0
}

cmd_probe() {
    require_tools ssh
    board_ping 2 || die "board $HOST is not reachable"
    probe_board
    run_helloworld
    return 0
}

cmd_console() {
    require_tools python3
    local stamp
    stamp="$(date +%Y%m%d_%H%M%S)"
    LOGDIR="$LOG_ROOT/$stamp"
    mkdir -p "$LOGDIR"
    say "Capturing $CONSOLE_PORT for ${CAPTURE_SECS}s"
    python3 "$HERE/m33_console.py" --port "$CONSOLE_PORT" --baud "$CONSOLE_BAUD" \
        capture --seconds "$CAPTURE_SECS" --out "$LOGDIR/console.log" --echo
    return 0
}

cmd_status() {
    require_tools ssh
    say "Board $HOST"
    if ! board_ping 2; then
        warn "ping failed -- board unreachable"
    else
        info "ping ok"
    fi
    say "remoteproc"
    board 'bash -s' <<'REMOTE' 2>&1 | sed 's/^/    /'
echo "state:    $(cat /sys/class/remoteproc/remoteproc0/state 2>&1)"
echo "firmware: $(cat /sys/class/remoteproc/remoteproc0/firmware 2>&1)"
REMOTE
    say "firmware files on the board (newest last)"
    board 'ls -lt /lib/firmware/zephyr*.elf 2>/dev/null | head -15' | sed 's/^/    /'
    say "rpmsg"
    board 'ls -l /dev/rpmsg* 2>&1' | sed 's/^/    /'
    return 0
}

cmd_rollback() {
    require_tools ssh ping python3
    local stamp
    stamp="$(date +%Y%m%d_%H%M%S)"
    LOGDIR="$LOG_ROOT/$stamp"
    mkdir -p "$LOGDIR"
    say "Looking for the known-good ping-only firmware"
    local cand
    cand="$(board 'ls -t /lib/firmware/zephyr_ping_*.elf 2>/dev/null | head -1')"
    if [[ -z "$cand" ]]; then
        err "no zephyr_ping_*.elf on the board -- nothing to roll back to."
        err "Build the ping-only firmware from branch mobturret/m33-firmware-working-snapshot:"
        err "  git -C $REPO stash && git -C $REPO checkout mobturret/m33-firmware-working-snapshot"
        exit 1
    fi
    FIRMWARE_NAME="$(basename "$cand")"
    say "Rolling back to $FIRMWARE_NAME"
    remoteproc_stop
    drain_console
    start_console_capture
    local state
    state="$(remoteproc_start "$FIRMWARE_NAME")"
    info "remoteproc state: ${state:-<unknown>}"
    crash_check
    if [[ -n "${CAP_PID:-}" ]]; then
        wait "$CAP_PID" 2>/dev/null
        CAP_PID=""
    fi
    print_summary
}

cmd_reboot() {
    require_tools ssh
    say "Rebooting the A55 board"
    warn "wifi will be lost. Restore it afterwards with the /a55-wifi skill."
    board 'reboot' >/dev/null 2>&1
    info "waiting for the board to come back..."
    local up=0
    for _ in $(seq 1 30); do
        sleep 5
        if board_ping 1; then up=1; break; fi
    done
    if ((up)); then
        info "board is back"
    else
        warn "board did not come back within 150 s -- check the console on /dev/ttyACM0"
    fi
    return 0
}

usage() {
    sed -n '2,/^set -uo/{/^set -uo/d;p}' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
}

# --------------------------------------------------------------------------
# argument parsing
# --------------------------------------------------------------------------

CMD="${1:-}"
[[ $# -gt 0 ]] && shift
case "$CMD" in
    -h|--help) CMD="help" ;;
esac

while [[ $# -gt 0 ]]; do
    case "$1" in
        --host)          HOST="$2"; shift 2 ;;
        --tag)           TAG="$2"; shift 2 ;;
        --no-build)      DO_BUILD=0; shift ;;
        --clean)         DO_CLEAN=1; shift ;;
        --no-console)    DO_CONSOLE=0; shift ;;
        --no-probe)      DO_PROBE=0; shift ;;
        --no-helloworld) DO_HELLOWORLD=0; shift ;;
        --reboot-a55)    REBOOT_A55=1; shift ;;
        --insecure-host-key)
            INSECURE_HOST_KEY=1; shift ;;
        --host-key)      INSECURE_HOST_KEY=0; shift ;;
        --console-secs)  CAPTURE_SECS="$2"; shift 2 ;;
        --drain-secs)    DRAIN_SECS="$2"; shift 2 ;;
        --fast)          DRAIN_SECS=5; CAPTURE_SECS=15; shift ;;
        -h|--help)       usage; exit 0 ;;
        *)               die "unknown option: $1 (try --help)" ;;
    esac
done

mkdir -p "$LOG_ROOT"
apply_host_key_mode

case "$CMD" in
    deploy)   cmd_deploy ;;
    build)    cmd_build ;;
    restart)  cmd_restart ;;
    probe)    cmd_probe ;;
    console)  cmd_console ;;
    status)   cmd_status ;;
    rollback) cmd_rollback ;;
    reboot)   cmd_reboot ;;
    ""|help)  usage ;;
    *)        die "unknown command: $CMD (try --help)" ;;
esac
