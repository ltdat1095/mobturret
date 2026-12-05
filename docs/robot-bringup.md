# Real-robot bring-up — start here

**State as of 2026-11-29 (branch `mobturret/robot-bringup`):** the app's
joystick drives the real servo. App → WebRTC `aim` → board
(`robot_sim --backend rpmsg`) → RPMsg `MSG_SET_RATE` → M33 → SC15 servo
ID 2 turns left/right in safe envelope steps. Verified by the user.

```
webapp (Flutter web) ─WebRTC "control" aim (20 Hz)─▶ A55: robot_sim --backend rpmsg ─RPMsg turret-ctrl─▶ M33 ─LPUART3─▶ SC15 ID 2
          ◀─────────────── MQTT state/telemetry via the laptop broker ────────┘
```

## What works

| Layer | State | Where |
|---|---|---|
| Board image | `imx93-gunbot` Yocto image **booting from the SD card** (SW1 `1100`); eMMC keeps the stock NXP image as recovery (SW1 `0100`) | `gun_bot_controller/CLAUDE.md` § Yocto project |
| A55 ↔ M33 RPMsg | channel `turret-ctrl`, IPC.md frames, selftest 17/17 on every deploy | `gun_bot/RPMSG.md`, `IPC.md`, `gun_bot/IPC.md` |
| M33 firmware | IPC v1, 1 Hz `SERVO_DIAG`, `SERVO_JOG` (bring-up), `SET_RATE` (joystick, stepped, dead-man 150 ms) | `gun_bot/m33_firmware/gun_controller/src/{ipc.c,main.cpp}` |
| A55 robot | `robot_sim` core + `RpmsgTurret` backend, cross-compiled with the SDK | `gun_bot_controller/ipc/`, `gun_bot_controller/tools/run_robot.sh` |
| Tools | `gun_bot/tools/m33.sh` (build/deploy/selftest loop), `gun_bot_controller/tools/ipc_tool.py` (ping/mode/jog/rate/listen/selftest) | — |
| SDK | `~/sdk/imx93-gunbot` — plain C++ cross-compiles; ROS2 (ament/rosidl) does **not** | `gun_bot_controller/CLAUDE.md` |

## Resume checklist (new session)

1. **Board up?** `ping 192.168.88.79` (DHCP on wifi; TDat primary, Ngan
   Phung backup — `gun_bot_controller/CLAUDE.md`). Serial: `/dev/ttyACM0`
   = A55 console, `/dev/ttyACM1` = M33 console. ModemManager grabs
   ttyACM0 for a few s after plug-in (EBUSY) — retry.
2. **Set the board clock** (no NTP in the image; lease JWTs fail with a
   1970 clock): `ssh root@192.168.88.79 'date -u -s @'$(date -u +%s)`
3. **M33 firmware:** `M33_HOST=192.168.88.79 gun_bot/tools/m33.sh deploy`
   (builds, uploads, starts, runs the IPC selftest — expect `17/17 PASS`).
   The M33 is not started at boot (Linux-only imx-boot by design).
4. **Server stack** the app talks to (dev): server `:18088`, broker
   `:18830`, DynamoDB `:18181`, webapp `python3 -m http.server 18090` in
   `~/Desktop/mobturret-app/gun_bot_mobile/build/web`. On 2026-11-29 it was
   started by another session from its scratchpad (`rtc-dev`); if it is
   gone, bring up a stack per `docs/run-sheet.md` and re-provision.
5. **Robot identity:** board robot `e585e78e-1e4e-4328-a4b1-2f6c9c60814d`
   (claimed by `p1@example.com` in that stack). Credentials live on the
   board in `/opt/mobturret/etc/robot.env` (+ `lease.pub.pem` = the
   server's JWT public key). A new stack needs `server/cmd/provision`,
   a claim, and both files refreshed.
6. **Start the robot:**
   `ssh root@192.168.88.79 'pkill -x robot_sim; nohup /opt/mobturret/bin/run_robot.sh > /tmp/robot.log 2>&1 < /dev/null &'`
   (`BROKER_URL=tcp://<laptop-ip>:<port>` overrides the default
   `tcp://192.168.88.246:18830`). Expect `connected to …` and
   `desired v1 applied` in `/tmp/robot.log`; the robot shows ONLINE.
   Use `pkill -x`, not `pkill -f` (it kills your own ssh shell).
7. **Drive:** webapp → log in → robot `e585e78e…` → MANUAL → joystick.

Rebuild/redeploy the A55 side after code changes: see
`gun_bot_controller/CLAUDE.md` § Real turret from the app.

## Camera and NPU (2026-12-05)

- **Camera:** Orbbec Astra Pro HD (UVC `2bc5:0501`, `/dev/video0`; the depth
  sensor `2bc5:0403` has no driver). **720p30 MJPEG is its maximum** (no
  1080p). `robot_sim --camera /dev/video0` (`core/v4l2_camera.cpp`) decodes
  MJPEG with libjpeg → I420 → x264 → the WebRTC track; `run_robot.sh` uses
  `--video-fps 15 --video-kbps 1500`. There is no hardware H.264 encoder on
  the i.MX93: gst x264 ultrafast did ~18 fps at 720p (pipeline measurement).
- **Camera stream verified (2026-12-05)** with headless Chrome as viewer
  (`gun_bot_controller/tools/camera_check/`): data channels open, 107 frames
  of 1280x720 decoded, robot logs `video: streaming 1280x720 @ 15 fps`.
- **NPU (Ethos-U65) runs inside the turret firmware (merged 2026-12-05).**
  Linux's `ethosu` driver normally boots NXP's `ethosu_firmware` on the M33.
  Our firmware now announces the same RPMsg channel
  `rpmsg-ethosu-channel` (`src/npu.c`, `src/npu_proto.h`, Zephyr Ethos-U core
  driver, `arm,ethos-u` node in the overlay) and serves the kernel protocol
  v0.2.0: ping, version, capabilities, power, cancel and raw command-stream
  (`OP`) inferences, which is what the i.MX delegate sends. `/dev/ethosu0`
  appears with the turret firmware running; no stop/swap needed. Not supported:
  `MODEL` (whole .tflite) inferences and network-info (replies an error).
  **Do not load `ethosu_firmware` over it** (remoteproc refuses; harmless).
- Test: `gun_bot_controller/npu/` (`make_test_model.py` → Vela 3.12.0,
  `--accelerator-config ethos-u65-256 --config vela.ini --system-config
  Ethos_U65_High_End --memory-mode Shared_Sram`; `npu_infer.py` runs it with
  `libethosu_delegate.so`). Result: 1/1 node delegated, NPU 0.19 ms vs CPU
  0.69 ms, logits within 1 int8 step. Userspace came from bitbake
  (`tensorflow-lite`, `tensorflow-lite-ethosu-delegate`, `ethos-u-driver-stack`,
  `ethos-u-firmware`) and was copied to the running board; it is **not in the
  image yet** (a reflash loses it).
- Verified with the turret firmware running: `npu_infer.py` NPU 0.20 ms vs CPU
  0.67 ms, selftest unchanged. Cost: +~30 KB flash, ~4 KB NPU thread stack.
- With the servo supply off (2026-12-05) the M33 selftest is 16/17 by design:
  no servo answers, so there is no `SERVO_DIAG`. Power the servo for 17/17.

## Safety rules that still apply

- `gun_bot/SERVO_SETUP.md` §0 envelope: one step = high byte `0x0A`
  (≈ half power, **not** "speed 10") for 108 ms, then stop + check.
  Joystick mode repeats that step (option (a), **not calibrated** for
  continuous motion; continuous needs the §0.6 protocol + the user).
- Voltage abort is disabled: the servo reads 9.9 V with err bit 0; the
  user accepted the supply (2026-11-29).
- Motion only in `MODE_MANUAL`; SAFE on watchdog (3 s), e-stop, any
  abort (latched until the next `MODE`).

## Open items (next)

1. **NTP** in the image + a **systemd unit** for `run_robot.sh`.
2. **Fire**: no trigger hardware yet (`fire` → REFUSED, `MSG_FIRE` →
   `ACK_UNSUPPORTED`).
3. **Pitch**: only one servo (ID 2 = yaw) on the bench.
4. **Smoother motion**: calibrate a continuous-rate envelope (§0.6).
5. **Yocto repo** (`~/Desktop/autonomous_explorer/imx93-frdm-yocto`,
   `sources/meta-planer`) has **uncommitted** changes (DTS, image
   recipe, wifi conf, machine conf, ATF bbappend, `local.conf`
   SD overrides). `wpa_supplicant.conf` holds plaintext wifi PSKs —
   ask before committing/pushing.
6. **Product image** TODOs: `flash_singleboot_m33` + eMMC layout, and
   re-test the TRDC_W ATF patch / OP-TEE removal separately (they hung
   BL31 on SD boot) — `gun_bot_controller/CLAUDE.md` ATF row.
7. **ROS2 path (R1/R2)** is optional now that `robot_sim` runs on the
   board; if wanted, ROS2 packages go through `meta-planer` recipes +
   `devtool` (the SDK can't build ament packages).
8. **SDK fix** for ament/rosidl (nativesdk recipes) — deferred.

## Key findings (don't re-learn these)

- RPMsg failed for v1–v51 because the M33 used **A55-side addresses**
  (MU1 side B, rsc table at 0x2021e000) — `gun_bot/RPMSG.md` §8.
- SCSCL registers are **big-endian**; the old wheel-direction bytes
  never reversed — `gun_bot/SERVO_SETUP.md` §7 correction.
- PRESENT_SPEED is unreliable; motion/stop are checked by position;
  position pins at 0 in a pot dead zone.
- The polled servo bus drops a read now and then: retries everywhere,
  rate mode aborts only after 3 consecutive bus errors.
- `m33.sh` writes the bare firmware name to remoteproc (absolute paths
  time out on the gunbot image).
- The SD write over SSH once failed with "mmc1: card removed": reseat
  the card, unmount the auto-mounted `mmcblk1p*`, write with
  `oflag=direct`.
