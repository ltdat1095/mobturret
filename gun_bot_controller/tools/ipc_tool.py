#!/usr/bin/env python3
"""A55-side test tool for the A55 <-> M33 IPC contract (../../IPC.md).

Runs on the FRDM-iMX93 (Python 3, stdlib only). Binds rpmsg_char to the
M33's "turret-ctrl" RPMsg channel if needed and talks IPC.md frames.

  ipc_tool.py ping                 # MSG_PING -> expect MSG_ACK(OK) + MSG_PONG
  ipc_tool.py mode safe|manual|auto
  ipc_tool.py estop
  ipc_tool.py jog <id> <+1|-1> <steps>   # MOVES THE SERVO (bring-up, MSG_SERVO_JOG)
  ipc_tool.py rate <yaw -1..1> <seconds> # MOVES THE SERVO: joystick-style MSG_SET_RATE @ 20 Hz
  ipc_tool.py listen [seconds]     # send heartbeats, print every inbound frame
  ipc_tool.py selftest             # protocol checks; exit 0 = PASS

The codec (crc16 / build / parse) has no board dependency and is unit
tested on the dev machine: `python3 ipc_tool.py --unit-test`.
"""
import glob
import os
import select
import struct
import sys
import time

PROTOCOL_VER = 1
FLAG_ACK = 0x01
HDR = struct.Struct("<HBBHHI")  # msg_id, ver, flags, length, reserved, seq

MSG = {
    "SET_TARGET": 0x0001, "FIRE": 0x0002, "MODE": 0x0003, "HEARTBEAT": 0x0004,
    "CONFIG": 0x0005, "EMERGENCY_STOP": 0x0006, "PING": 0x0007,
    "SERVO_JOG": 0x0010, "SET_RATE": 0x0011,
    "TELEMETRY": 0x0081, "ACK": 0x0082, "ALERT": 0x0083, "PONG": 0x0084,
    "SERVO_DIAG": 0x0085,
}
MSG_NAME = {v: k for k, v in MSG.items()}
ACK_STATUS = {0: "OK", 1: "BUSY", 2: "BAD_PAYLOAD", 3: "UNSUPPORTED", 4: "FAULT"}
ALERT_CODE = {1: "LOW_VOLT", 2: "OVERCURRENT", 3: "OVERTEMP", 4: "STALL",
              5: "SEQ_GAP", 6: "WATCHDOG"}
MODES = {"manual": 0, "auto": 1, "safe": 2}
JOG_ABORT = {0: "-", 1: "BUS", 2: "NOT_STOPPED", 3: "NO_MOTION", 4: "DELTA",
             5: "OVERTEMP", 6: "SESSION_CAP", 7: "INTERRUPTED", 8: "QUEUE_FULL"}


# --- codec -----------------------------------------------------------------

def crc16(data: bytes) -> int:
    """CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF)."""
    crc = 0xFFFF
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def build(msg_id: int, seq: int, payload: bytes = b"", flags: int = 0,
          ver: int = PROTOCOL_VER) -> bytes:
    body = HDR.pack(msg_id, ver, flags, len(payload), 0, seq) + payload
    frame = body + struct.pack("<H", crc16(body))
    return frame + b"\0" * (-len(frame) % 4)


def parse(buf: bytes):
    """Return (msg_id, ver, flags, seq, payload) or raise ValueError."""
    if len(buf) < HDR.size + 2:
        raise ValueError("short frame (%d bytes)" % len(buf))
    msg_id, ver, flags, length, _res, seq = HDR.unpack_from(buf)
    end = HDR.size + length
    if end + 2 > len(buf):
        raise ValueError("length %d exceeds frame" % length)
    (crc,) = struct.unpack_from("<H", buf, end)
    if crc != crc16(buf[:end]):
        raise ValueError("bad crc")
    return msg_id, ver, flags, seq, buf[HDR.size:end]


def describe(msg_id: int, seq: int, p: bytes) -> str:
    name = MSG_NAME.get(msg_id, "0x%04x" % msg_id)
    if msg_id == MSG["ACK"] and len(p) >= 5:
        orig, status, detail = struct.unpack_from("<HBH", p)
        extra = " (%s)" % JOG_ABORT.get(detail, "?") if orig == MSG["SERVO_JOG"] else ""
        return "ACK seq=%d orig=%s status=%s detail=%d%s" % (
            seq, MSG_NAME.get(orig, hex(orig)), ACK_STATUS.get(status, status), detail, extra)
    if msg_id == MSG["ALERT"] and len(p) >= 6:
        code, param = struct.unpack_from("<HI", p)
        return "ALERT seq=%d %s param=%d" % (seq, ALERT_CODE.get(code, code), param)
    if msg_id == MSG["SERVO_DIAG"] and len(p) >= 8:
        sid, pos, load, mv, temp = struct.unpack_from("<BHHHb", p)
        return "SERVO_DIAG seq=%d id=%d pos=%d load=%d %.1fV %dC" % (
            seq, sid, pos, load, mv / 1000.0, temp)
    return "%s seq=%d len=%d" % (name, seq, len(p))


# --- transport -------------------------------------------------------------

def open_channel(name="turret-ctrl") -> int:
    devs = glob.glob("/sys/bus/rpmsg/devices/*%s*" % name)
    if not devs:
        sys.exit("no %s rpmsg channel -- is the M33 running?" % name)
    d = devs[0]
    drv = os.path.join(d, "driver")
    if not os.path.exists(drv):
        os.system("modprobe rpmsg_char 2>/dev/null")
        with open(os.path.join(d, "driver_override"), "w") as f:
            f.write("rpmsg_chrdev")
        with open("/sys/bus/rpmsg/drivers/rpmsg_chrdev/bind", "w") as f:
            f.write(os.path.basename(d))
        time.sleep(0.3)
    nodes = glob.glob(os.path.join(d, "rpmsg", "rpmsg*")) or \
        glob.glob(os.path.join(d, "*", "rpmsg*"))
    node = None
    for n in nodes:
        if os.path.basename(n).startswith("rpmsg") and \
                os.path.basename(n)[5:].isdigit():
            node = "/dev/" + os.path.basename(n)
    if node is None:  # fall back to the newest rpmsgN
        cands = sorted(glob.glob("/dev/rpmsg[0-9]*"), key=os.path.getmtime)
        if not cands:
            sys.exit("rpmsg_char bound but no /dev/rpmsgN")
        node = cands[-1]
    fd = os.open(node, os.O_RDWR)
    drain(fd)
    return fd


def drain(fd):
    while select.select([fd], [], [], 0)[0]:
        os.read(fd, 512)


class Link:
    def __init__(self, fd):
        self.fd = fd
        self.seq = 0

    def send(self, name, payload=b"", flags=0, **kw):
        self.seq += 1
        os.write(self.fd, build(MSG[name] if isinstance(name, str) else name,
                                self.seq, payload, flags, **kw))

    def send_raw(self, frame: bytes):
        os.write(self.fd, frame)

    def recv(self, timeout=1.0):
        """Yield parsed frames until timeout of silence."""
        while select.select([self.fd], [], [], timeout)[0]:
            buf = os.read(self.fd, 512)
            try:
                yield parse(buf)
            except ValueError as e:
                print("  !! unparsable frame (%s): %s" % (e, buf.hex()))

    def wait_for(self, msg_name, timeout=1.0, match=None):
        deadline = time.time() + timeout
        seen = []
        while time.time() < deadline:
            for f in self.recv(max(0.0, deadline - time.time())):
                seen.append(f)
                if f[0] == MSG[msg_name] and (match is None or match(f)):
                    return f, seen
        return None, seen


def ack_for(orig):
    return lambda f: struct.unpack_from("<H", f[4])[0] == MSG[orig]


# --- commands --------------------------------------------------------------

def cmd_ping(link):
    link.send("PING", flags=FLAG_ACK)
    for f in link.recv(0.5):
        print(describe(f[0], f[3], f[4]))


def cmd_listen(link, seconds=10.0):
    end = time.time() + seconds
    next_hb = 0.0
    while time.time() < end:
        if time.time() >= next_hb:
            link.send("HEARTBEAT")
            next_hb = time.time() + 1.0
        for f in link.recv(0.2):
            print("%8.2f  %s" % (seconds - (end - time.time()), describe(f[0], f[3], f[4])))


def cmd_jog(link, sid, direction, steps):
    """MANUAL -> MSG_SERVO_JOG -> wait for its ACK (heartbeats keep the M33
    watchdog fed) -> back to SAFE, always."""
    try:
        link.send("MODE", bytes([MODES["manual"], 0, 0, 0]), flags=FLAG_ACK)
        ack, _ = link.wait_for("ACK", 1.0, ack_for("MODE"))
        if not ack or ack[4][2] != 0:
            print("MODE manual not acknowledged")
            return 1
        link.send("SERVO_JOG", struct.pack("<BbBB", sid, direction, steps, 0), flags=FLAG_ACK)
        deadline = time.time() + 2.0 + steps * 1.0
        next_hb = 0.0
        while time.time() < deadline:
            if time.time() >= next_hb:
                link.send("HEARTBEAT")
                next_hb = time.time() + 0.5
            for f in link.recv(0.2):
                if f[0] == MSG["HEARTBEAT"]:
                    continue
                print(describe(f[0], f[3], f[4]))
                if f[0] == MSG["ACK"] and ack_for("SERVO_JOG")(f):
                    return 0 if f[4][2] == 0 else 1
        print("no JOG ACK before timeout")
        return 1
    finally:
        link.send("MODE", bytes([MODES["safe"], 0, 0, 0]), flags=FLAG_ACK)
        link.wait_for("ACK", 1.0, ack_for("MODE"))
        print("mode -> SAFE")


def cmd_rate(link, yaw, seconds):
    """Joystick emulation: MANUAL, MSG_SET_RATE at 20 Hz (+ heartbeats) for
    `seconds`, then rate 0 and SAFE -- always."""
    y = max(-1000, min(1000, int(round(yaw * 1000))))
    try:
        link.send("MODE", bytes([MODES["manual"], 0, 0, 0]), flags=FLAG_ACK)
        ack, _ = link.wait_for("ACK", 1.0, ack_for("MODE"))
        if not ack or ack[4][2] != 0:
            print("MODE manual not acknowledged")
            return 1
        end = time.time() + seconds
        next_hb = 0.0
        while time.time() < end:
            link.send("SET_RATE", struct.pack("<hh", y, 0))
            if time.time() >= next_hb:
                link.send("HEARTBEAT")
                next_hb = time.time() + 0.5
            for f in link.recv(0.05):
                if f[0] in (MSG["ALERT"], MSG["SERVO_DIAG"]) or \
                        (f[0] == MSG["ACK"] and f[4][2] != 0):
                    print(describe(f[0], f[3], f[4]))
        return 0
    finally:
        link.send("SET_RATE", struct.pack("<hh", 0, 0))
        link.send("MODE", bytes([MODES["safe"], 0, 0, 0]), flags=FLAG_ACK)
        link.wait_for("ACK", 1.0, ack_for("MODE"))
        print("rate -> 0, mode -> SAFE")


def cmd_selftest(link):
    results = []

    def check(name, ok, info=""):
        results.append(ok)
        print("%s  %s %s" % ("PASS" if ok else "FAIL", name, info))

    link.send("PING", flags=FLAG_ACK)
    ack, seen = link.wait_for("ACK", 1.0, ack_for("PING"))
    pong, seen2 = link.wait_for("PONG", 1.0)
    pong = pong or next((f for f in seen if f[0] == MSG["PONG"]), None)
    check("ping -> ACK(OK)", bool(ack) and ack[4][2] == 0)
    check("ping -> PONG", bool(pong))
    check("M33 frames carry ver=1", all(f[1] == PROTOCOL_VER for f in seen + seen2))

    link.send("MODE", bytes([MODES["safe"], 0, 0, 0]), flags=FLAG_ACK)
    ack, _ = link.wait_for("ACK", 1.0, ack_for("MODE"))
    check("MODE safe -> ACK(OK)", bool(ack) and ack[4][2] == 0)

    link.send("MODE", bytes([7, 0, 0, 0]), flags=FLAG_ACK)
    ack, _ = link.wait_for("ACK", 1.0, ack_for("MODE"))
    check("MODE 7 -> ACK(BAD_PAYLOAD)", bool(ack) and ack[4][2] == 2)

    link.send("SET_TARGET", struct.pack("<hh", 0, 0), flags=FLAG_ACK)
    ack, _ = link.wait_for("ACK", 1.0, ack_for("SET_TARGET"))
    check("SET_TARGET -> ACK(UNSUPPORTED) (no motion in this build)",
          bool(ack) and ack[4][2] == 3)

    link.send("FIRE", struct.pack("<HBB", 50, 10, 0), flags=FLAG_ACK)
    ack, _ = link.wait_for("ACK", 1.0, ack_for("FIRE"))
    check("FIRE -> ACK(UNSUPPORTED) (no motion in this build)",
          bool(ack) and ack[4][2] == 3)

    # JOG must be refused outside MODE_MANUAL (we are in SAFE here): no motion
    link.send("SERVO_JOG", struct.pack("<BbBB", 2, 1, 1, 0), flags=FLAG_ACK)
    ack, _ = link.wait_for("ACK", 1.0, ack_for("SERVO_JOG"))
    check("SERVO_JOG in SAFE -> ACK(BUSY, INTERRUPTED), no motion",
          bool(ack) and ack[4][2] == 1 and struct.unpack_from("<H", ack[4], 3)[0] == 7)

    link.send("SET_RATE", struct.pack("<hh", 500, 0), flags=FLAG_ACK)
    ack, _ = link.wait_for("ACK", 1.0, ack_for("SET_RATE"))
    check("SET_RATE in SAFE -> ACK(BUSY), no motion", bool(ack) and ack[4][2] == 1)

    link.send("SET_RATE", struct.pack("<hh", 1500, 0), flags=FLAG_ACK)
    ack, _ = link.wait_for("ACK", 1.0, ack_for("SET_RATE"))
    check("SET_RATE yaw=1.5 -> ACK(BAD_PAYLOAD)", bool(ack) and ack[4][2] == 2)

    link.send(0x0042, flags=FLAG_ACK)
    ack, _ = link.wait_for("ACK", 1.0, lambda f: struct.unpack_from("<H", f[4])[0] == 0x42)
    check("unknown msg_id -> ACK(UNSUPPORTED)", bool(ack) and ack[4][2] == 3)

    link.send("PING", flags=FLAG_ACK, ver=2)
    ack, _ = link.wait_for("ACK", 1.0, ack_for("PING"))
    check("ver=2 -> ACK(UNSUPPORTED)", bool(ack) and ack[4][2] == 3)

    link.send("HEARTBEAT", b"\x01\x02\x03\x04", flags=FLAG_ACK)
    ack, _ = link.wait_for("ACK", 1.0, ack_for("HEARTBEAT"))
    check("HEARTBEAT with payload -> ACK(BAD_PAYLOAD)", bool(ack) and ack[4][2] == 2)

    link.seq += 1
    bad = bytearray(build(MSG["PING"], link.seq, b"", FLAG_ACK))
    bad[12] ^= 0xFF  # corrupt CRC
    link.send_raw(bytes(bad))
    ack, _ = link.wait_for("ACK", 0.5, ack_for("PING"))
    check("bad CRC -> dropped (no reply)", ack is None)

    link.seq += 5  # skip 4 seq numbers
    link.send("HEARTBEAT")
    alert, _ = link.wait_for("ALERT", 1.0)
    check("seq gap -> ALERT(SEQ_GAP)",
          bool(alert) and struct.unpack_from("<H", alert[4])[0] == 5)

    # heartbeats keep the link alive; expect M33 heartbeats + servo diag
    hb = diag = 0
    for _ in range(3):
        link.send("HEARTBEAT")
        for f in link.recv(1.0):
            hb += f[0] == MSG["HEARTBEAT"]
            if f[0] == MSG["SERVO_DIAG"]:
                diag += 1
                last_diag = describe(f[0], f[3], f[4])
    check("M33 heartbeat at ~1 Hz", hb >= 2, "(%d in 3 s)" % hb)
    check("SERVO_DIAG at ~1 Hz", diag >= 2,
          "(%d in 3 s; last: %s)" % (diag, last_diag if diag else "-"))

    print("selftest: %d/%d %s" % (sum(results), len(results),
                                  "PASS" if all(results) else "FAIL"))
    return 0 if all(results) else 1


def unit_test():
    assert crc16(b"123456789") == 0x29B1, hex(crc16(b"123456789"))
    f = build(MSG["SET_TARGET"], 7, struct.pack("<hh", -1500, 300), FLAG_ACK)
    assert len(f) % 4 == 0 and len(f) == 20, len(f)
    mid, ver, flags, seq, p = parse(f)
    assert (mid, ver, flags, seq) == (1, 1, 1, 7) and struct.unpack("<hh", p) == (-1500, 300)
    assert len(build(MSG["PING"], 1)) == 16  # minimum frame per IPC.md
    bad = bytearray(f)
    bad[13] ^= 1
    try:
        parse(bytes(bad))
        raise AssertionError("bad crc accepted")
    except ValueError:
        pass
    print("unit tests: OK")


def main(argv):
    if not argv or argv[0] in ("-h", "--help"):
        print(__doc__)
        return 0
    if argv[0] == "--unit-test":
        unit_test()
        return 0
    link = Link(open_channel())
    cmd = argv[0]
    if cmd == "ping":
        cmd_ping(link)
    elif cmd == "mode":
        link.send("MODE", bytes([MODES[argv[1]], 0, 0, 0]), flags=FLAG_ACK)
        for f in link.recv(0.5):
            print(describe(f[0], f[3], f[4]))
    elif cmd == "estop":
        link.send("EMERGENCY_STOP", flags=FLAG_ACK)
        for f in link.recv(0.5):
            print(describe(f[0], f[3], f[4]))
    elif cmd == "jog":
        if len(argv) != 4:
            print("usage: jog <id> <+1|-1> <steps>")
            return 2
        return cmd_jog(link, int(argv[1]), int(argv[2]), int(argv[3]))
    elif cmd == "rate":
        if len(argv) != 3:
            print("usage: rate <yaw -1..1> <seconds>")
            return 2
        return cmd_rate(link, float(argv[1]), float(argv[2]))
    elif cmd == "listen":
        cmd_listen(link, float(argv[1]) if len(argv) > 1 else 10.0)
    elif cmd == "selftest":
        return cmd_selftest(link)
    else:
        print(__doc__)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
