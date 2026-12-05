/*
 * MobTurret M33 firmware — RPMsg bring-up (remote side, low-level OpenAMP).
 *
 * Port of the upstream NXP/Zephyr sample
 * nxp_zephyr/samples/subsys/ipc/openamp_rsc_table/src/main_remote.c.
 * Addresses come from the board overlay (see gun_bot/RPMSG.md §1):
 * MU1 side A channel 1, rsc table 0x2001e000, shm 0xa4000000.
 *
 * Bring-up sequence (rpmsg_mng thread):
 *   1. metal_init, map shm + resource table, enable the IPM (MU1)
 *   2. create the virtio device from the rsc table and wait for the
 *      A55 virtio driver (status DRIVER_OK, written ~500 ms after
 *      remoteproc start — fsl,startup-delay-ms in the A55 DTB)
 *   3. init both vrings with the addresses Linux wrote into the table
 *   4. rpmsg_init_vdev, then create the "turret-ctrl" endpoint; the
 *      name-service announcement makes the A55 create the channel
 *      virtio0.turret-ctrl.-1.<addr>
 *   5. loop: each MU kick -> process all vrings
 *
 * Every inbound message on "turret-ctrl" is an IPC.md frame and goes
 * to ipc_on_rx() (src/ipc.c); ipc_transport_send() sends frames back
 * on the same endpoint. The thread also runs ipc_tick() at 1 Hz.
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/ipm.h>
#include <zephyr/sys/printk.h>

#include <openamp/open_amp.h>
#include <openamp/remoteproc.h>
#include <metal/sys.h>
#include <metal/io.h>
#include <resource_table.h>
#include <addr_translation.h>

#include <string.h>

#include "ipc.h"
#include "npu.h"

#define SHM_START_ADDR DT_REG_ADDR(DT_CHOSEN(zephyr_ipc_shm))
#define SHM_SIZE       DT_REG_SIZE(DT_CHOSEN(zephyr_ipc_shm))

#define CTRL_EPT_NAME "turret-ctrl"

#if CONFIG_IPM_MAX_DATA_SIZE > 0
#define IPM_SEND(dev, w, id, d, s) ipm_send(dev, w, id, d, s)
#else
#define IPM_SEND(dev, w, id, d, s) ipm_send(dev, w, id, NULL, 0)
#endif

static const struct device *const ipm_handle =
	DEVICE_DT_GET(DT_CHOSEN(zephyr_ipc));

static metal_phys_addr_t shm_physmap = SHM_START_ADDR;
static metal_phys_addr_t rsc_tab_physmap;

static struct metal_io_region shm_io_data;
static struct metal_io_region rsc_io_data;
static struct metal_io_region *const shm_io = &shm_io_data;
static struct metal_io_region *const rsc_io = &rsc_io_data;

static struct rpmsg_virtio_device rvdev;
static void *rsc_table;
static struct rpmsg_device *rpdev;

static struct rpmsg_endpoint ctrl_ept;
static struct rpmsg_endpoint npu_ept;
static K_MUTEX_DEFINE(tx_lock); /* ctrl (servo thread, tick) and NPU thread both send */

static K_SEM_DEFINE(kick_sem, 0, 1);

static void platform_ipm_callback(const struct device *dev, void *context,
				  uint32_t id, volatile void *data)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(context);
	ARG_UNUSED(id);
	ARG_UNUSED(data);
	k_sem_give(&kick_sem);
}

static int mailbox_notify(void *priv, uint32_t id)
{
	ARG_UNUSED(priv);
	IPM_SEND(ipm_handle, 0, id, &id, 4);
	return 0;
}

static int ctrl_rx_cb(struct rpmsg_endpoint *ept, void *data, size_t len,
		      uint32_t src, void *priv)
{
	ARG_UNUSED(ept);
	ARG_UNUSED(src);
	ARG_UNUSED(priv);

	ipc_on_rx((const uint8_t *)data, len);
	return RPMSG_SUCCESS;
}

int ipc_transport_send(const uint8_t *buf, size_t len)
{
	k_mutex_lock(&tx_lock, K_FOREVER);
	int r = rpmsg_send(&ctrl_ept, buf, (int)len);

	k_mutex_unlock(&tx_lock);
	return r;
}

int npu_transport_send(const uint8_t *buf, size_t len)
{
	k_mutex_lock(&tx_lock, K_FOREVER);
	int r = rpmsg_send(&npu_ept, buf, (int)len);

	k_mutex_unlock(&tx_lock);
	return r;
}

static int npu_rx_cb(struct rpmsg_endpoint *ept, void *data, size_t len,
		     uint32_t src, void *priv)
{
	ARG_UNUSED(ept);
	ARG_UNUSED(src);
	ARG_UNUSED(priv);
	npu_on_rx((const uint8_t *)data, len);
	return RPMSG_SUCCESS;
}

static void ctrl_unbind_cb(struct rpmsg_endpoint *ept)
{
	ARG_UNUSED(ept);
	printk("[rpmsg] " CTRL_EPT_NAME " unbound by A55\n");
}

static int platform_init(void)
{
	struct metal_init_params metal_params = METAL_INIT_DEFAULTS;
	int rsc_size;
	int ret;

	ret = metal_init(&metal_params);
	if (ret) {
		printk("[rpmsg] metal_init failed: %d\n", ret);
		return ret;
	}

	metal_io_init(shm_io, (void *)SHM_START_ADDR, &shm_physmap, SHM_SIZE,
		      -1, 0, addr_translation_get_ops(shm_physmap));

	rsc_table_get(&rsc_table, &rsc_size);
	rsc_tab_physmap = (uintptr_t)rsc_table;
	metal_io_init(rsc_io, rsc_table, &rsc_tab_physmap, rsc_size, -1, 0,
		      NULL);

	if (!device_is_ready(ipm_handle)) {
		printk("[rpmsg] IPM (MU1) not ready\n");
		return -ENODEV;
	}
	ipm_register_callback(ipm_handle, platform_ipm_callback, NULL);
	ret = ipm_set_enabled(ipm_handle, 1);
	if (ret) {
		printk("[rpmsg] ipm_set_enabled failed: %d\n", ret);
		return ret;
	}
	return 0;
}

static struct rpmsg_device *platform_create_rpmsg_vdev(void)
{
	struct fw_rsc_vdev_vring *vring_rsc;
	struct virtio_device *vdev;
	int ret;

	vdev = rproc_virtio_create_vdev(VIRTIO_DEV_DEVICE, VDEV_ID,
					rsc_table_to_vdev(rsc_table), rsc_io,
					NULL, mailbox_notify, NULL);
	if (!vdev) {
		printk("[rpmsg] rproc_virtio_create_vdev failed\n");
		return NULL;
	}

	printk("[rpmsg] waiting for A55 virtio driver...\n");
	rproc_virtio_wait_remote_ready(vdev);

	vring_rsc = rsc_table_get_vring0(rsc_table);
	printk("[rpmsg] vring0 da=0x%08x num=%u  ",
	       (unsigned)vring_rsc->da, (unsigned)vring_rsc->num);
	ret = rproc_virtio_init_vring(vdev, 0, vring_rsc->notifyid,
				      (void *)vring_rsc->da, rsc_io,
				      vring_rsc->num, vring_rsc->align);
	if (ret) {
		printk("\n[rpmsg] init vring0 failed: %d\n", ret);
		goto fail;
	}

	vring_rsc = rsc_table_get_vring1(rsc_table);
	printk("vring1 da=0x%08x\n", (unsigned)vring_rsc->da);
	ret = rproc_virtio_init_vring(vdev, 1, vring_rsc->notifyid,
				      (void *)vring_rsc->da, rsc_io,
				      vring_rsc->num, vring_rsc->align);
	if (ret) {
		printk("[rpmsg] init vring1 failed: %d\n", ret);
		goto fail;
	}

	ret = rpmsg_init_vdev(&rvdev, vdev, NULL, shm_io, NULL);
	if (ret) {
		printk("[rpmsg] rpmsg_init_vdev failed: %d\n", ret);
		goto fail;
	}
	return rpmsg_virtio_get_rpmsg_device(&rvdev);

fail:
	rproc_virtio_remove_vdev(vdev);
	return NULL;
}

static void rpmsg_mng_task(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	printk("[rpmsg] init (rsc table @ 0x%08x, shm @ 0x%08x)\n",
	       (unsigned)DT_REG_ADDR(DT_CHOSEN(zephyr_ipc_rsc_table)),
	       (unsigned)SHM_START_ADDR);

	if (platform_init() != 0) {
		return;
	}

	rpdev = platform_create_rpmsg_vdev();
	if (!rpdev) {
		return;
	}

	int ret = rpmsg_create_ept(&ctrl_ept, rpdev, CTRL_EPT_NAME,
				   RPMSG_ADDR_ANY, RPMSG_ADDR_ANY, ctrl_rx_cb,
				   ctrl_unbind_cb);
	if (ret) {
		printk("[rpmsg] create ept " CTRL_EPT_NAME " failed: %d\n", ret);
		return;
	}
	printk("[rpmsg] LINK UP: endpoint " CTRL_EPT_NAME " addr=0x%x\n",
	       (unsigned)ctrl_ept.addr);
	ipc_link_up();
	if (npu_init() == 0) {
		ret = rpmsg_create_ept(&npu_ept, rpdev, NPU_EPT_NAME, RPMSG_ADDR_ANY,
				       RPMSG_ADDR_ANY, npu_rx_cb, NULL);
		printk("[rpmsg] endpoint " NPU_EPT_NAME " %s (%d)\n", ret ? "FAILED" : "up", ret);
	}

	uint32_t next_tick = k_uptime_get_32() + 1000U;

	while (true) {
		if (k_sem_take(&kick_sem, K_MSEC(100)) == 0) {
			rproc_virtio_notified(rvdev.vdev, RSC_NOTIFY_ID_ANY);
		}
		uint32_t now = k_uptime_get_32();

		if ((int32_t)(now - next_tick) >= 0) {
			next_tick = now + 1000U;
			ipc_tick(now);
		}
	}
}

#define RPMSG_MNG_STACK 4096
K_THREAD_STACK_DEFINE(rpmsg_mng_stack, RPMSG_MNG_STACK);
static struct k_thread rpmsg_mng_thread;

void rpmsg_hello_start(void)
{
	k_thread_create(&rpmsg_mng_thread, rpmsg_mng_stack,
			K_THREAD_STACK_SIZEOF(rpmsg_mng_stack), rpmsg_mng_task,
			NULL, NULL, NULL, K_PRIO_COOP(8), 0, K_NO_WAIT);
	k_thread_name_set(&rpmsg_mng_thread, "rpmsg_mng");
}
