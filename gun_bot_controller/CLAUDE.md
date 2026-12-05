# gun_bot_controller — A55 Linux subproject

**Status (2026-11-29): active.** The real turret runs
[`../robot_sim/`](../robot_sim/CLAUDE.md)'s core on the board with this
folder's `ipc/` RPMsg backend, and the app drives the servo — see
"Real turret from the app" below and
[`../docs/robot-bringup.md`](../docs/robot-bringup.md) (resume
checklist). Built today: `ipc/` (IPC.md codec + `RpmsgTurret`),
`tools/ipc_tool.py`, `tools/run_robot.sh`. Vision, video and the ROS2
nodes are still planned.

The A55 side of the FRDM-iMX93 runs Linux and handles the heavy
workloads that the deterministic M33 firmware shouldn't touch: vision
inference, network I/O, video encoding, and all cloud / mobile
communication.

## Responsibilities (per `design.md` §2.1.1)

- **Computer vision.** Ingest RGB-D USB camera stream; run YOLOv8
  (nano / small) on the Ethos-U65 NPU via TFLite + Vela (FPS target
  to be set by the Phase 4 benchmark spike); produce bounding
  boxes and 3D vectors $(x, y, z)$ relative to the muzzle.
- **Control plane.** One MQTT connection to the current broker
  (Mosquitto in Phase 1, AWS IoT Core from Phase 2, arena edge in
  Phase 6). Publish `state/reported`, telemetry, events, LWT status;
  apply `state/desired` (`../design.md` §3.2.1). Never accepts
  fire/target over MQTT.
- **Real-time plane.** WebRTC session with the current lease holder:
  VPU H.264 video + `control` / `fire` data channels; verify the
  ES256 controller lease locally (`../design.md` §3.3–3.4).
- **Rule enforcement.** `armed`, cooldown, ammo from desired state
  are enforced here (and again on the M33) — see `../ARENA.md` §6.
- **Inter-core IPC.** Send `MSG_SET_TARGET`, `MSG_FIRE`, `MSG_MODE`,
  etc. to the M33 over RPMsg and consume `MSG_TELEMETRY`,
  `MSG_ALERT`, `MSG_SERVO_DIAG` back. **Wire contract:
  [`../IPC.md`](../IPC.md)** (canonical), mirrored at
  [`./IPC.md`](./IPC.md) (A55-side handler map).
  **Transport implementation: [`./RPMSG.md`](./RPMSG.md)** — the
  A55-side guide to the i.MX93 RPMsg/OpenAMP plumbing (remoteproc
  boot, `rpmsg_char` / `/dev/rpmsg*`, endpoint names, pitfalls).
  The M33 side is at [`../gun_bot/RPMSG.md`](../gun_bot/RPMSG.md).
  Wire format and transport are split into two docs so a wire-format
  change never has to touch the transport doc, and vice versa.

## Planned layout (as built: `ipc/` + `tools/`; the rest is planned)

```
gun_bot_controller/
├── ros2_ws/
│   └── src/
│       ├── gun_controller/         # Phase 1 R1 (deferred)
│       ├── cloud_bridge/           # Phase 1 R2 (deferred; reuses ../robot_sim/core/)
│       └── gun_msgs/               # custom msg types (Target, Mode, Fire, State, Telemetry, ServoDiag)
│           ├── CLAUDE.md
│           └── msg/*.msg           # ← already written; see ros2_ws/src/gun_msgs/
├── vision/                 # YOLOv8 (TFLite/Vela, Ethos-U65) + markers + depth fusion (Phase 4)
├── net/                    # MQTT control plane (Phase 1+), lease verification (Phase 3)
├── streaming/              # WebRTC peer (KVS WebRTC C SDK, interim) + SignalingClient (KVS | edge), VPU H.264 (Phase 3)
├── ipc/                    # RPMsg client to M33 (kernel rpmsg_char — locked)
├── systemd/                # service units
├── config/                 # device cert, broker endpoint, trusted lease issuer keys
└── README.md
```

## Runtime stack (locked decisions)

- **OS / distro:** A55 Linux image is built by a **separate Yocto
  project** that lives outside this repo (scarthgap, Linux 6.6.36,
  glibc 2.39 — see "Yocto project" below). That Yocto build also
  produces the SDK we cross-compile against.
- **ROS2:** **Humble Hawksbill** built into the Yocto image by
  `meta-ros2-humble` (installed under `/opt/ros/humble` on the
  target) — not Ubuntu.
- **Language:** C++ (`rclcpp`). Rust ROS2 clients are still
  experimental; revisit if a hard requirement appears.
- **RPMsg transport:** **Linux kernel `rpmsg_char` driver**
  (mainline `drivers/rpmsg/rpmsg_char.c`). Exposes RPMsg endpoints
  as `/dev/rpmsg_ctrlN` + `/dev/rpmsgN`. Wire protocol is identical
  to OpenAMP, but we avoid the userspace OpenAMP dependency in the
  Yocto image and get normal gdb + tooling.
- **Custom msg package:** `gun_msgs` — see
  [`./ros2_ws/src/gun_msgs/`](./ros2_ws/src/gun_msgs/) for the
  schema (Target, Mode, Fire, State, Telemetry, ServoDiag). Locked.
- **Build (decided 2026-11-28):** ROS2 packages (`gun_msgs`,
  `gun_controller`, `cloud_bridge`) are **Yocto recipes in
  `meta-planer`**, developed with `devtool` and pushed to the board with
  `devtool deploy-target`. The SDK is used for **plain C++** only (no
  ament/rosidl) — see "Why not colcon + SDK" below. Fixing the SDK for
  ROS2 is deferred.

## Yocto project (where things live — as of 2026-11-28)

| What | Where |
|---|---|
| Yocto tree (NXP BSP, scarthgap) | `~/Desktop/autonomous_explorer/imx93-frdm-yocto/` |
| Build dir | `…/imx93-frdm-yocto/frdm-imx93` (MACHINE=`imx93-frdm`, `local.conf` DISTRO=`imx93-gunbot` → `conf/distro/imx93-gunbot.conf`, which itself sets `DISTRO = "imx93-planer"`, so bitbake and SDK file names say `imx93-planer`) |
| Our layer | `…/imx93-frdm-yocto/sources/meta-planer` (own git repo) |
| Image recipe | `meta-planer/recipes-core/images/imx93-gunbot.bb` |
| A55 device tree | `meta-planer/recipes-kernel/linux/files/imx93-gunbot.dts` (includes `imx93-11x11-frdm.dts`; **`&lpuart3` disabled** — the M33 owns the servo bus) |
| Wifi at boot | `meta-planer/recipes-core/wifi-autoconnect/` → `/etc/wifi/wpa_supplicant.conf` (TDat primary, Ngan Phung backup) |
| Boot mode (dev) | `conf/machine/imx93-frdm.conf`: `IMXBOOT_TARGETS = "flash_singleboot"` — Linux-only imx-boot, the A55 loads the M33 via remoteproc. `flash_singleboot_m33` only for the product, once the M33 firmware is stable |
| Boot medium (dev) | **SD card** (`/dev/mmcblk1`, U-Boot `mmc 1`) via `MENDER_*:forcevariable` overrides in `frdm-imx93/conf/local.conf`; eMMC keeps the stock NXP image as recovery. `mender-setup.inc` (eMMC, 25 GB) is the product layout |
| ATF (dev) | `meta-planer/recipes-bsp/imx-atf`: patches 0001+0002 only, OP-TEE on (NXP default). **Product TODO:** `0003-Add-M33-DID2-in-TRDC_W.patch` and `MACHINE_FEATURES:remove = "optee"` hung BL31 on SD boot (2026-11-29) — kept commented, re-test separately before the `flash_singleboot_m33` build |
| M33 firmware baked into the image | `meta-planer/recipes-bsp/imx93-gunbot-firmware/files/imx93-m33-fw.elf` |
| Built image | `frdm-imx93/tmp/deploy/images/imx93-frdm/imx93-gunbot-imx93-frdm.sdimg.zst` (2026-11-29, SD layout + flash_singleboot; this is what is on the board's SD card) |
| SDK installer | `frdm-imx93/tmp/deploy/sdk/imx93-planer-glibc-x86_64-imx93-gunbot-armv8a-imx93-frdm-toolchain-1.0.sh` (1.4 GB, built 2026-11-29) |
| SDK installed | `~/sdk/imx93-gunbot` (7.9 GB; `/opt` needs sudo). Env: `. ~/sdk/imx93-gunbot/environment-setup-armv8a-poky-linux` |

The image ships ROS2 Humble (`rclcpp`, `ros2cli`, CycloneDDS + FastDDS),
`gcc`, and the `rpmsg_char` / `rpmsg_ctrl` modules. `paho-mqtt-cpp`,
`paho-mqtt-c`, `nlohmann-json`, `spdlog` were added to the recipe on
2026-11-28 (plus `-dev` packages in `TOOLCHAIN_TARGET_TASK` for the SDK)
and are in the 2026-11-29 image/SDK.

**The board runs this image from the SD card** (since 2026-11-29):
`i.MX03 Planner 1.0`, kernel `…-g15ccf1048117`, ROS2 Humble at
`/opt/ros/humble` (`source /opt/ros/humble/setup.sh`), wifi via
`wifi-autoconnect`. Boot switch SW1 (UM12181 Table 12): `0011` = SD,
`0010` = eMMC (stock NXP image, kept as recovery), `0001` = USB serial
download; on the switch itself that is positions 1→4 `1100` / `0100` /
`1000`. Write a new image with
`zstd -dc <img>.sdimg.zst | ssh root@<board> 'dd of=/dev/mmcblk1 bs=4M iflag=fullblock oflag=direct'`
while booted from eMMC (unmount the auto-mounted `mmcblk1p*` first); a
bootloader-only update is `dd of=/dev/mmcblk1 bs=1024 seek=32` of
`imx-boot`. RPMsg + IPC selftest verified on this image.

**`/opt/jetson-perception-sdk` is NOT this SDK.** It is the Jetson Orin
edge-server SDK (DISTRO `nano-perception`, CUDA, FastDDS-only ROS2).
Same toolchain generation (gcc 13.4, glibc 2.39) but different ROS
libraries — don't link A55 binaries against it. `/opt/ros/humble` is
the laptop's x86_64 ROS (useful for `ros2 topic echo` against the
board over DDS, not for cross-compiling).

## Cross-compile workflow (target)

### One-time setup — build the image + SDK installer

```bash
cd ~/Desktop/autonomous_explorer/imx93-frdm-yocto
source setup-environment frdm-imx93   # existing build dir: no MACHINE/DISTRO needed
bitbake imx93-gunbot                  # ~95 tasks after a recipe change; rest from sstate
bitbake imx93-gunbot -c populate_sdk
```

This produces `tmp/deploy/sdk/<distro>-<arch>-imx93-gunbot-<machine>-toolchain-<version>.sh`.
The ROS2 SDK build needs ~15 GB free on top of the existing ~37 GB build dir.

### One-time setup — install the SDK on the dev machine

```bash
<installer>.sh -y -d ~/sdk/imx93-gunbot
. ~/sdk/imx93-gunbot/environment-setup-armv8a-poky-linux
echo $OECORE_TARGET_SYSROOT   # ~/sdk/imx93-gunbot/sysroots/armv8a-poky-linux
```

### Plain C++ with the SDK (works)

Verified 2026-11-29: a CMake project using `find_package(PahoMqttCpp)`,
`nlohmann_json`, `spdlog` builds to an aarch64 binary. Use this for the
`robot_sim/core/` reuse and other non-ament code:

```bash
. ~/sdk/imx93-gunbot/environment-setup-armv8a-poky-linux
cmake -S . -B build && cmake --build build
scp build/<bin> root@<board>:/usr/local/bin/
```

### Why not colcon + SDK (for now)

The SDK has the ROS2 headers/libs (`rclcpp-dev`, `std-msgs-dev`,
`rosidl-default-generators`, …) and a host Python 3.12, but meta-ros
builds the ament build tools only as `-native` recipes, so the SDK lacks
`ament_cmake_core`, `ament_cmake_libraries`, `ament_cmake_target_dependencies`,
the `ament_package` Python module and the rosidl generator toolchain
(`find_package(ament_cmake)` fails on `ament_cmake_libraries`). Fixing it
means adding `nativesdk` variants for ~20 ament/rosidl/python recipes —
deferred.

### ROS2 packages — Yocto recipe + devtool (the path we use)

```bash
cd ~/Desktop/autonomous_explorer/imx93-frdm-yocto && source setup-environment frdm-imx93
# one-time: recipe in meta-planer/recipes-ros/<pkg>/<pkg>_git.bb (inherit ros_distro_humble,
#           ros_component, ros_ament_cmake; SRC_URI -> this repo's gun_bot_controller/ros2_ws/src/<pkg>)
devtool modify <pkg>                  # workspace points at the source tree
devtool build <pkg>                   # runs ament/rosidl natively inside Yocto
devtool deploy-target <pkg> root@<board-ip>   # copies the install tree over SSH
devtool finish <pkg> meta-planer      # when done; add to IMAGE_INSTALL for the product image
```

## Real turret from the app (works since 2026-11-29)

The board runs **`robot_sim` with `--backend rpmsg`**: the same core
(MQTT control plane, lease, WebRTC data channels) as the simulator, with
`ipc/rpmsg_turret.cpp` as the `TurretBackend`. The joystick `aim` rates
go straight to the M33 as `MSG_SET_RATE` (`TurretBackend::supports_rate`
→ `Robot::rate`, gated by lease + dead-man + MANUAL); the M33 turns them
into envelope steps (`../gun_bot/IPC.md`). Verified: the app's joystick
turns servo ID 2 left/right as expected.

```bash
# cross-compile (plain C++ with the SDK; libdatachannel/CLI11 are fetched)
. ~/sdk/imx93-gunbot/environment-setup-armv8a-poky-linux
cmake -S robot_sim -B /tmp/rs_arm -DCMAKE_BUILD_TYPE=Release -DMOBTURRET_ENABLE_VIDEO=OFF -DBUILD_TESTING=OFF
cmake --build /tmp/rs_arm -j12
# deploy: binary -> /opt/mobturret/bin, every built *.so* -> /opt/mobturret/lib,
#         tools/run_robot.sh -> /opt/mobturret/bin
# one-time on the board: /opt/mobturret/etc/robot.env (ROBOT_ID, MQTT_USERNAME,
#   MQTT_PASSWORD from `server/cmd/provision`) + lease.pub.pem (server JWT public key)
ssh root@<board> 'date -u -s @'$(date -u +%s)   # no NTP in the image yet: lease JWTs need the clock
ssh root@<board> 'BROKER_URL=tcp://<laptop-ip>:<port> nohup /opt/mobturret/bin/run_robot.sh > /tmp/robot.log 2>&1 &'
```

Gaps: camera via `--camera /dev/video0` (720p, see `../docs/robot-bringup.md`), no trigger (`fire` → REFUSED), yaw only
(one servo), no NTP, not a systemd service yet.

## Open questions still to settle

- ~~ROS2 ↔ server protocol~~ — **decided 2026-11-27: MQTT** with
  desired/reported state (`../design.md` §3.2).
- ~~Local auth for the Manual-mode TCP socket~~ — **decided: WebRTC
  + ES256 controller lease** (`../design.md` §3.3–3.4).
- ~~RPMsg endpoint names~~ — **one channel, `turret-ctrl`**, both
  directions (in `../IPC.md` §Transport; bind with `driver_override`,
  `../gun_bot/RPMSG.md` §5). `turret-telemetry` dropped unless needed.

## Related docs

- [`../CLAUDE.md`](../CLAUDE.md) — MobTurret root
- [`../IPC.md`](../IPC.md) — A55 ↔ M33 wire contract (canonical)
- [`./IPC.md`](./IPC.md) — A55-side mirror with implementation notes
  (handler map: which messages the A55 emits in response to cloud /
  mobile input)
- [`./RPMSG.md`](./RPMSG.md) — **A55-side transport implementation of
  the inter-core link** (remoteproc boot, `rpmsg_char` /
  `/dev/rpmsg*` usage, endpoint names, liveness, pitfalls). Read
  this before writing any A55 IPC client. [`../IPC.md`](../IPC.md) is
  the wire format; this is what makes the A55 actually open the
  endpoints.
- [`../gun_bot/RPMSG.md`](../gun_bot/RPMSG.md) — the M33 side of the
  same link (resource table, MU1 client, Zephyr Kconfig). The two
  RPMSG docs together are the "how to make the link work" pair.
- [`../gun_bot/HOW_TO_DEBUG.md`](../gun_bot/HOW_TO_DEBUG.md) — the
  deploy + console-capture playbook (used by both sides)
- [`../design.md`](../design.md) — full architecture
