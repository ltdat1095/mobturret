#!/usr/bin/env python3
"""Console reader for the M33 LPUART2 channel on the FRDM-iMX93.

The M33 console is the CH9102 dual-USB-serial channel B, exposed on the
host as /dev/ttyACM1 @ 115200 baud (mode 0666 -- no sudo needed).

Two modes, both needed by the automated deploy loop
(gun_bot/tools/m33.sh):

  drain    Read and discard, to flush stale bytes from the *previous*
           firmware out of the CH9102 buffer.  The CH9102 buffers; a
           restart does not flush it, so the previous firmware's
           printk output can be read as if the new firmware were
           alive.  That was the v22 false positive recorded in
           gun_bot/RPMSG_BISECT_20260903.md.

  capture  Read and save to a file.  MUST be started *before* the M33
           is started -- the boot banner prints within the first
           second of boot and is otherwise lost.

Usage:
  m33_console.py drain   --seconds 30
  m33_console.py capture --seconds 60 --out /tmp/console.log [--echo]
"""

from __future__ import annotations

import argparse
import signal
import sys
import time


def _open_port(port: str, baud: int):
    try:
        import serial  # type: ignore
    except ImportError:
        sys.stderr.write(
            "error: pyserial is not installed (pip install pyserial)\n"
        )
        sys.exit(2)
    try:
        return serial.Serial(port, baud, timeout=0.2)
    except Exception as exc:  # noqa: BLE001 - surface any open failure
        sys.stderr.write(f"error: cannot open {port}: {exc}\n")
        sys.exit(3)


def cmd_drain(args: argparse.Namespace) -> int:
    """Read and discard.  Used to clear the CH9102 buffer between runs."""
    ser = _open_port(args.port, args.baud)
    t0 = time.monotonic()
    total = 0
    try:
        while time.monotonic() - t0 < args.seconds:
            chunk = ser.read(4096)
            if chunk:
                total += len(chunk)
    finally:
        ser.close()
    print(f"drained {total} bytes from {args.port} in {args.seconds:.0f}s")
    return 0


def cmd_capture(args: argparse.Namespace) -> int:
    """Read and save.  Started before the M33 boot so the banner is kept."""
    ser = _open_port(args.port, args.baud)
    stopping = False

    def _handle_stop(_signum, _frame):
        nonlocal stopping
        stopping = True

    signal.signal(signal.SIGTERM, _handle_stop)
    signal.signal(signal.SIGINT, _handle_stop)

    t0 = time.monotonic()
    total = 0
    try:
        with open(args.out, "wb") as out:
            while not stopping and time.monotonic() - t0 < args.seconds:
                chunk = ser.read(4096)
                if chunk:
                    out.write(chunk)
                    out.flush()
                    total += len(chunk)
                    if args.echo:
                        sys.stdout.write(chunk.decode("utf-8", errors="replace"))
                        sys.stdout.flush()
    finally:
        ser.close()
    print(f"captured {total} bytes from {args.port} -> {args.out}")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--port", default="/dev/ttyACM1")
    ap.add_argument("--baud", type=int, default=115200)
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_drain = sub.add_parser("drain", help="read and discard (flush stale bytes)")
    p_drain.add_argument("--seconds", type=float, default=30.0)
    p_drain.set_defaults(func=cmd_drain)

    p_cap = sub.add_parser("capture", help="read and save to a file")
    p_cap.add_argument("--seconds", type=float, default=60.0)
    p_cap.add_argument("--out", required=True)
    p_cap.add_argument("--echo", action="store_true", help="also print to stdout")
    p_cap.set_defaults(func=cmd_capture)

    args = ap.parse_args()
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
