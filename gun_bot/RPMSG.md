# RPMSG — M33-side implementation guide

This is the **M33 (Zephyr) implementation** of the A55 ↔ M33
inter-core link. The wire format — header layout, message IDs, ACK
semantics, versioning — lives in [`./IPC.md`](./IPC.md). This doc
covers the **transport** below the wire: resource table, MU mailbox,
the i.MX93 address map, and the Zephyr build flags.

**Status (2026-11-28): RPMsg works.** The M33 publishes the
`turret-ctrl` channel; the A55 binds `rpmsg_char` to it and gets
`/dev/rpmsgN`. First verified with an echo firmware (100/100
round-trips, ~480 msg/s at 64 B, survives repeated remoteproc
stop/start); since 2026-11-29 the channel carries IPC.md frames
(`src/ipc.c`) and `gun_bot/tools/m33.sh deploy` runs the IPC selftest
(`gun_bot_controller/tools/ipc_tool.py selftest`) on every deploy. Root cause of
the v1–v51 failures: §8.

## Two-doc relationship

| Doc | Scope |
|---|---|
| [`./IPC.md`](./IPC.md) | Wire format, message IDs, ACK/ALERT semantics, versioning |
| [`./RPMSG.md`](./RPMSG.md) (this) | Resource table, MU mailbox, vring/buffer regions, Zephyr config, build steps |

If you change the wire format, edit `IPC.md` and bump `ver`. If you
change transport addresses, drivers, or build flags, edit this file
and keep `IPC.md` untouched.

## 1. Address map

**The two cores see some regions at different addresses.** The A55
DTB (`imx93-11x11-frdm.dtb`, Linux 6.6.36) uses A55/system addresses;
the M33 firmware must use **M33-side** addresses. Mixing them up was
the whole v1–v51 bug (§8).

| Region | A55 DTB address | M33 address | Size | Notes |
|---|---|---|---:|---|
| `rsc-table` | `0x2021e000` | **`0x2001e000`** | 4 KB | M33 DTCM (sys TCM); A55 sees TCM at +0x200000 |
| `vdev0vring0` / `vring1` | `0xa4000000` / `0xa4008000` | same | 32 KB each | DDR, identical from both cores |
| `vdev1vring0` / `vring1` | `0xa4010000` / `0xa4018000` | same | 32 KB each | Second vdev — unused by our firmware (one vdev) |
| `vdevbuffer` | `0xa4020000` | same | 1 MB | RPMsg buffers (Linux allocates) |
| `ele-reserved` | `0xa4120000` | — | 1 MB | EdgeLock enclave; never touch |
| MU1 | `0x44230000` (**side B**, A55's end) | **`0x44220000`** (side A, dtsi default) | 4 KB | One MU, two register windows — one per core |
| MU channel | `mboxes = <&mu1 0 1>, <&mu1 1 1>, <&mu1 3 1>` | `<&mu1 1>` for both tx and rx | — | A55 uses TR1/RR1 → the M33 must too |

The M33 overlay (`m33_firmware/gun_controller/boards/imx93_evk_mimx9352_m33.overlay`)
encodes the right-hand column: `zephyr,ipc_rsc_table` at `0x2001e000`,
`zephyr,ipc_shm` at `0xa4000000` (0x120000, vrings + buffers), MU1 at
its dtsi address, and DTCM shrunk to 120 KB so Zephyr's RAM never
overlaps the rsc page (the last 4 KB stays reserved for the M33 ROM).

**No extra MPU regions are needed.** Privileged code uses the default
memory map for addresses outside Zephyr's static regions. Do not
program MPU registers by hand — `CONFIG_MPU_GAP_FILLING=y` means
Zephyr owns more than the FLASH/SRAM regions.

## 2. Resource table

Zephyr's `subsys/ipc/open-amp/resource_table.c` provides it
(`CONFIG_OPENAMP_RSC_TABLE=y`): one `RSC_VDEV` with 2 vrings,
addresses `FW_RSC_ADDR_ANY` (Linux fills them in), 8 buffers.

The ELF section `.resource_table` is linked into ITCM by the SoC
linker script; its link address does not matter. Boot sequence:

1. Linux parses `.resource_table` from the ELF, loads the firmware,
   copies its table into the DTB `rsc-table` (0x2021e000) and starts
   the M33.
2. The M33 (`CONFIG_OPENAMP_COPY_RSC_TABLE=y`) copies the compiled
   table to `0x2001e000` — the same memory — in `rsc_table_get()`.
3. After `fsl,startup-delay-ms = 500`, Linux probes virtio and writes
   the vring `da` values and `DRIVER_OK` status into that table. The
   M33 is blocked in `rproc_virtio_wait_remote_ready()` until then.

## 3. MU1 mailbox client

`CONFIG_MBOX_NXP_IMX_MU=y` + a `zephyr,mbox-ipm` node
(`ipc0_mbox`, `mboxes = <&mu1 1>, <&mu1 1>`), used through the IPM
API. `CONFIG_MBOX_INIT_PRIORITY=0` so the MU is ready before the IPM
wrapper. `main.cpp`'s PRE_KERNEL_1 clock hook enables the `Mu_A` IP
gate.

The IPM callback only gives a semaphore; the `rpmsg_mng` thread calls
`rproc_virtio_notified(vdev, RSC_NOTIFY_ID_ANY)` to service both
vrings on every kick.

## 4. Zephyr build configuration (`prj.conf`)

```
CONFIG_OPENAMP=y
CONFIG_OPENAMP_MASTER=n
CONFIG_OPENAMP_RSC_TABLE=y
CONFIG_OPENAMP_RSC_TABLE_NUM_RPMSG_BUFF=8
CONFIG_OPENAMP_COPY_RSC_TABLE=y
CONFIG_IPM=y
CONFIG_MBOX=y
CONFIG_MBOX_NXP_IMX_MU=y
CONFIG_MBOX_INIT_PRIORITY=0
```

`CONFIG_LOG` stays off; `printk` on LPUART2 (`/dev/ttyACM1`) is the
console. This is the upstream recipe from
`nxp_zephyr/samples/subsys/ipc/openamp_rsc_table/` — when in doubt,
diff against it.

## 5. Endpoints and the A55 side

| Endpoint | Name (M33 announces via NS) | Status |
|---|---|---|
| ctrl | `"turret-ctrl"` | **Live** — IPC.md frames, both directions (commands, ACK, alerts, heartbeats, `SERVO_DIAG`) |
| telemetry | `"turret-telemetry"` | Not used — everything is multiplexed on `turret-ctrl` |
| ethosu | `"rpmsg-ethosu-channel"` | **Live** (2026-12-05) — Linux `ethosu` driver protocol v0.2.0 served by `src/npu.c` (Ethos-U65); not IPC.md frames |

The M33 creates the endpoint with `rpmsg_create_ept()`; the name
service makes Linux create `virtio0.turret-ctrl.-1.1024`
(M33 address `0x400`). `rpmsg_char` only auto-binds channels named
`rpmsg-raw`, so bind it explicitly:

```sh
modprobe rpmsg_char
D=/sys/bus/rpmsg/devices/virtio0.turret-ctrl.-1.1024
echo rpmsg_chrdev > $D/driver_override
echo $(basename $D) > /sys/bus/rpmsg/drivers/rpmsg_chrdev/bind
# -> /dev/rpmsg0: write() sends one message, read() returns one
```

The channel name changes number only if the M33 endpoint address
changes; match on `*turret-ctrl*`. After a remoteproc stop/start the
channel is recreated and must be re-bound.

## 6. Bring-up / verification

`M33_HOST=<ip> gun_bot/tools/m33.sh deploy` — expect on the console:

```
[rpmsg] init (rsc table @ 0x2001e000, shm @ 0xa4000000)
[rpmsg] waiting for A55 virtio driver...
[rpmsg] vring0 da=0xa4000000 num=8  vring1 da=0xa4008000
[rpmsg] LINK UP: endpoint turret-ctrl addr=0x400
```

and from the A55 test: `selftest: 17/17 PASS`. On the A55,
`dmesg` shows `virtio_rpmsg_bus virtio0: creating channel turret-ctrl
addr 0x400`.

Sanity check of the A55 side alone: the NXP reference firmware
`/lib/firmware/imx93-11x11-evk_m33_TCM_rpmsg_lite_str_echo_rtos.elf`
on the board echoes over `/dev/ttyRPMSG30` (`modprobe imx_rpmsg_tty`).

## 7. What this gets you, and what it doesn't

**Gets you:** a working message channel between A55 userland and the
M33 firmware, ready to carry the wire format from [`IPC.md`](./IPC.md).

**Doesn't get you:**
- **YOLOv8 / vision** — runs on the A55, never crosses RPMsg.
- **SCSCL servo protocol** — a separate
  [`./SERVO_SETUP.md`](./SERVO_SETUP.md) concern (LPUART3 at
  1 Mbaud). RPMsg delivers `MSG_SET_TARGET`; the M33 turns it into
  servo packets.
- **The A55 → mobile / cloud transports** — A55 userland.

Next (R1): replace the echo in `src/rpmsg_hello.c` with the IPC.md
header parser + handlers, add telemetry, and build the A55 client.

## 8. Root cause of the v1–v51 failures (fixed 2026-11-28)

The earlier bisects (`RPMSG_BISECT_20260902.md`, `…0903.md`) used A55
addresses on the M33 side:

1. **MU1 overridden to `0x44230000`.** That is the A55's side (B) of
   MU1. The M33 then read and wrote the A55's own registers, so the
   A55's kick never reached the M33 — the
   `imx_rproc_kick: failed (0, err:-62)` timeouts and the `invalid addr`
   errors. The dtsi's `0x44220000` was right all along.
2. **TX on MU channel 0.** Linux uses channel index 1 both ways.
3. **rsc table at `0x2021e000` (M33 view).** That address is not
   the TCM from the M33's side; the real page is `0x2001e000`. The
   hand-written MPU hook (regions for `0x20200000`, `0x44230000`,
   `0xa4000000`) was a workaround for faults caused by this wrong
   address, and it also clobbered Zephyr-managed MPU regions — removed.
4. **`rpmsg_mng_task` was a stub** (bisect leftover): it never set up
   the vdev or endpoint.

Also from the bisects, still true: drain `/dev/ttyACM1` before reading
a fresh console (the CH9102 bridge buffers stale bytes; `m33.sh`
does this).

## Related docs

- [`./CLAUDE.md`](./CLAUDE.md) — M33 subproject entry point
- [`./IPC.md`](./IPC.md) — wire format (mirror of root `../IPC.md`)
- [`./HOW_TO_DEBUG.md`](./HOW_TO_DEBUG.md) — deploy + console capture
- [`./SERVO_SETUP.md`](./SERVO_SETUP.md) — SC15 bus, separate from RPMsg
- [`./INIT_SOURCE_PROBLEM.md`](./INIT_SOURCE_PROBLEM.md) — clock + SDK archaeology
- [`./RPMSG_BISECT_20260902.md`](./RPMSG_BISECT_20260902.md),
  [`./RPMSG_BISECT_20260903.md`](./RPMSG_BISECT_20260903.md) —
  historical bisects (their address conclusions are superseded by §8)
- [`../gun_bot_controller/RPMSG.md`](../gun_bot_controller/RPMSG.md) — the A55 side
