/*
 * Ethos-U65 NPU service on the M33, next to the turret firmware.
 *
 * Linux's `ethosu` kernel driver normally boots NXP's `ethosu_firmware` on
 * the M33 and talks to it over the RPMsg channel "rpmsg-ethosu-channel".
 * That makes the NPU and the turret firmware mutually exclusive. This module
 * announces the same channel from the turret firmware and speaks the same
 * protocol (drivers/staging/ethosu/ethosu_core_interface.h), so both run at
 * once. See docs/robot-bringup.md "Camera and NPU".
 */
#ifndef NPU_H
#define NPU_H

#include <stddef.h>
#include <stdint.h>

#define NPU_EPT_NAME "rpmsg-ethosu-channel"

/* Init the NPU hardware + driver. 0 = ready, <0 = no NPU service. */
int npu_init(void);

/* Called from the RPMsg thread for every message on the ethosu channel.
 * Must not block: it only queues the message for the NPU thread. */
void npu_on_rx(const uint8_t *data, size_t len);

/* Provided by rpmsg_hello.c: send on the ethosu channel (thread safe). */
int npu_transport_send(const uint8_t *buf, size_t len);

#endif /* NPU_H */
