#!/usr/bin/env python3
"""A mock FRDM-iMX93 board, used to test the m33.sh deploy flow offline.

It pretends to be `ssh` and `scp` (dispatch on argv[0], or on MOCK_MODE) and
serves a tiny fake rootfs:

  <root>/sys/class/remoteproc/remoteproc0/{state,firmware}
  <root>/lib/firmware/*.elf
  <root>/dev/rpmsg*          (appear once the M33 is started)
  <root>/dmesg.log

Remote commands are executed with real bash against the fake rootfs: the
absolute paths are rewritten to point inside <root> first.  That keeps the
mock honest -- the scripts m33.sh sends are the ones that actually run.

Usage:
  MOCK_MODE=ssh MOCK_BOARD_ROOT=/tmp/board mock_board.py [-o opt]... root@host CMD...
  MOCK_MODE=scp MOCK_BOARD_ROOT=/tmp/board mock_board.py [-o opt]... SRC root@host:DST

Set MOCK_BOARD_ROOT to choose the fake rootfs; MOCK_PING_FAIL=1 makes the
board look like a crashed SoC (ping fails) so the crash path can be tested.
"""

from __future__ import annotations

import os
import shutil
import subprocess
import sys

ROOT = os.path.abspath(os.environ.get("MOCK_BOARD_ROOT", "/tmp/m33-mock/board"))
MODE = os.environ.get("MOCK_MODE", "ssh")


def _rewrite(text: str) -> str:
    """Point absolute board paths at the fake rootfs."""
    for path in ("/sys/class/remoteproc", "/lib/firmware", "/dev/rpmsg"):
        text = text.replace(path, ROOT + path)
    # The remoteproc stop-retry loop sleeps 2 s between attempts; the mock
    # does not need the wait, and the loop's own logic is what we test.
    text = text.replace("sleep 2", "sleep 0.05")
    return text


def _ensure_layout() -> None:
    for sub in ("sys/class/remoteproc/remoteproc0", "lib/firmware", "dev", "mockbin"):
        os.makedirs(os.path.join(ROOT, sub), exist_ok=True)
    state = os.path.join(ROOT, "sys/class/remoteproc/remoteproc0/state")
    if not os.path.exists(state):
        with open(state, "w") as fh:
            fh.write("offline\n")
    fw = os.path.join(ROOT, "sys/class/remoteproc/remoteproc0/firmware")
    if not os.path.exists(fw):
        with open(fw, "w") as fh:
            fh.write("")
    # a fake `dmesg` that reads the mock kernel log
    dmesg = os.path.join(ROOT, "mockbin/dmesg")
    with open(dmesg, "w") as fh:
        fh.write(
            "#!/bin/sh\n"
            'cat "$(dirname "$0")/../dmesg.log" 2>/dev/null || echo ""\n'
        )
    os.chmod(dmesg, 0o755)


def _apply_remoteproc_effect() -> None:
    """`echo start > state` / `echo stop > state` really do write text into
    the file -- translate that into a state machine."""
    state_path = os.path.join(ROOT, "sys/class/remoteproc/remoteproc0/state")
    fw_path = os.path.join(ROOT, "sys/class/remoteproc/remoteproc0/firmware")
    try:
        with open(state_path) as fh:
            content = fh.read().strip()
    except OSError:
        return
    log = os.path.join(ROOT, "dmesg.log")
    if content == "start":
        with open(state_path, "w") as fh:
            fh.write("running\n")
        with open(log, "a") as fh:
            fh.write("remoteproc remoteproc0: Booting fw image mock, size 799200\n")
            fh.write("remoteproc remoteproc0: remote processor imx-rproc is now up\n")
            fh.write("virtio_rpmsg_bus virtio0: rpmsg host is online\n")
            fh.write("rproc-virtio rproc-virtio.1.auto: registered virtio0 (type 7)\n")
            fh.write("rpmsg_char: registered new rpmsg_client device rpmsg_ctrl0\n")
        for dev in ("rpmsg_ctrl0", "rpmsg0"):
            p = os.path.join(ROOT, "dev", dev)
            if not os.path.exists(p):
                with open(p, "w") as fh:
                    fh.write("")
    elif content == "stop":
        with open(state_path, "w") as fh:
            fh.write("offline\n")
        for dev in ("rpmsg_ctrl0", "rpmsg0"):
            p = os.path.join(ROOT, "dev", dev)
            if os.path.exists(p):
                os.remove(p)
    elif content == "running" or content == "offline":
        pass
    else:
        # something wrote a firmware path
        with open(fw_path, "w") as fh:
            fh.write(content + "\n")


def _run(command: str, stdin_data: str | None) -> int:
    _ensure_layout()
    script = _rewrite(command)
    path = os.path.join(ROOT, "mockbin")
    env = dict(os.environ)
    env["PATH"] = path + os.pathsep + env.get("PATH", "")
    env["MOCK_BOARD_ROOT"] = ROOT
    if command == "__script__":
        # `bash -s` -- the script arrives on stdin
        tmp = os.path.join(ROOT, "mockbin/.script.sh")
        with open(tmp, "w") as fh:
            fh.write(_rewrite(stdin_data or ""))
        argv = ["bash", tmp]
    else:
        argv = ["bash", "-c", script]
    proc = subprocess.run(
        argv,
        input="" if stdin_data is None else stdin_data,
        capture_output=True,
        text=True,
        env=env,
        cwd=ROOT,
    )
    sys.stdout.write(proc.stdout)
    sys.stderr.write(proc.stderr)
    _apply_remoteproc_effect()
    return proc.returncode


def _strip_ssh_args(argv: list[str]) -> tuple[str | None, list[str]]:
    """Drop the -o options and the root@host target; return the command."""
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == "-o":
            i += 2
            continue
        if a.startswith("-"):
            i += 1
            continue
        i += 1  # the root@host target
        break
    return (" ".join(argv[i:]) if i < len(argv) else None), argv[i:]


def do_ssh(argv: list[str]) -> int:
    cmd, _rest = _strip_ssh_args(argv)
    if cmd is None:
        return 0
    if cmd in ("bash -s", "sh -s"):
        return _run("__script__", sys.stdin.read())
    return _run(cmd, None)


def do_scp(argv: list[str]) -> int:
    positional: list[str] = []
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == "-o":
            i += 2
            continue
        if a.startswith("-"):
            i += 1
            continue
        positional.append(a)
        i += 1
    if len(positional) < 2:
        return 2
    src = positional[0]
    dst = positional[-1].split(":", 1)[1]
    _ensure_layout()
    target = _rewrite(dst)
    shutil.copyfile(src, target)
    print(f"{src} -> {dst}")
    return 0


def main() -> int:
    argv = sys.argv[1:]
    mode = MODE
    if mode == "auto":
        mode = "scp" if argv and argv[-1].startswith("root@") and ":" in argv[-1] else "ssh"
    if mode == "scp":
        return do_scp(argv)
    return do_ssh(argv)


if __name__ == "__main__":
    sys.exit(main())
