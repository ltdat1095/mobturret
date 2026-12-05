#include "npu.h"

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#ifdef CONFIG_ETHOS_U

#include <ethosu_driver.h>

/* The NPU itself (register base, IRQ, ethosu_init) is brought up by Zephyr's
 * Ethos-U driver from the `arm,ethos-u` node in the board overlay. Here we only
 * use the driver handle. */
#include <string.h>
#include "npu_proto.h"

#define NPU_Q_DEPTH   4
#define NPU_MSG_MAX   (sizeof(struct npu_msg_hdr) + sizeof(struct npu_inference_req))

struct npu_qmsg {
	uint16_t len;
	uint8_t data[NPU_MSG_MAX];
};

K_MSGQ_DEFINE(npu_q, sizeof(struct npu_qmsg), NPU_Q_DEPTH, 4);

#define NPU_STACK 4096
K_THREAD_STACK_DEFINE(npu_stack, NPU_STACK);
static struct k_thread npu_thread;

static struct ethosu_hw_info npu_hw;
static struct ethosu_driver_version npu_dv;

static void send_msg(uint32_t type, const void *payload, uint32_t plen)
{
	uint8_t buf[sizeof(struct npu_msg_hdr) + sizeof(struct npu_err)];
	struct npu_msg_hdr *h = (struct npu_msg_hdr *)buf;

	h->magic = NPU_MSG_MAGIC;
	h->type = type;
	h->length = plen;
	if (plen) {
		memcpy(buf + sizeof(*h), payload, plen);
	}
	int r = npu_transport_send(buf, sizeof(*h) + plen);

	if (r < 0) {
		printk("[npu] send type %u failed: %d\n", (unsigned)type, r);
	}
}

static void do_inference(const struct npu_inference_req *rq)
{
	struct npu_inference_rsp rsp;

	memset(&rsp, 0, sizeof(rsp));
	rsp.user_arg = rq->user_arg;
	rsp.ofm_count = rq->ofm_count;
	for (uint32_t i = 0; i < rq->ofm_count && i < NPU_BUFFER_MAX; i++) {
		rsp.ofm_size[i] = rq->ofm[i].size;
	}
	rsp.status = NPU_STATUS_ERROR;

	if (rq->inference_type == NPU_INFERENCE_OP &&
	    rq->network.type == NPU_NETWORK_BUFFER && rq->ifm_count >= 1) {
		struct ethosu_driver *drv = ethosu_reserve_driver();

		if (drv) {
			uint64_t base[3];
			size_t sz[3];
			uint32_t arena = rq->ifm[0].ptr + rq->arena_offset;
			uint32_t flash = rq->ifm_count > 1 ? rq->ifm[1].ptr + rq->flash_offset : 0;

			base[0] = flash;
			sz[0] = rq->ifm_count > 1 ? rq->ifm[1].size : 0;
			base[1] = arena;
			sz[1] = rq->ifm[0].size;
			base[2] = arena;
			sz[2] = rq->ifm[0].size;
			int r = ethosu_invoke_v3(drv, (const void *)(uintptr_t)rq->network.buffer.ptr,
						 (int)rq->network.buffer.size, base, sz, 3, NULL);

			ethosu_release_driver(drv);
			rsp.status = (r == 0) ? NPU_STATUS_OK : NPU_STATUS_ERROR;
			if (r) {
				printk("[npu] invoke failed: %d\n", r);
			}
		}
	} else {
		printk("[npu] unsupported inference (type %u net %u)\n",
		       (unsigned)rq->inference_type, (unsigned)rq->network.type);
	}
	send_msg(NPU_MSG_INFERENCE_RSP, &rsp, sizeof(rsp));
}

static void handle(const uint8_t *d, size_t len)
{
	const struct npu_msg_hdr *h = (const void *)d;

	switch (h->type) {
	case NPU_MSG_PING:
		send_msg(NPU_MSG_PONG, NULL, 0);
		break;
	case NPU_MSG_VERSION_REQ: {
		struct npu_version v = { NPU_PROTO_MAJOR, NPU_PROTO_MINOR, NPU_PROTO_PATCH, 0 };

		send_msg(NPU_MSG_VERSION_RSP, &v, sizeof(v));
		break;
	}
	case NPU_MSG_CAPABILITIES_REQ: {
		struct npu_capabilities_rsp c;
		uint64_t ua = 0;

		if (h->length >= sizeof(ua)) {
			memcpy(&ua, d + sizeof(*h), sizeof(ua));
		}
		memset(&c, 0, sizeof(c));
		c.user_arg = ua;
		c.version_status = npu_hw.version.version_status;
		c.version_minor = npu_hw.version.version_minor;
		c.version_major = npu_hw.version.version_major;
		c.product_major = npu_hw.version.product_major;
		c.arch_patch_rev = npu_hw.version.arch_patch_rev;
		c.arch_minor_rev = npu_hw.version.arch_minor_rev;
		c.arch_major_rev = npu_hw.version.arch_major_rev;
		c.driver_patch_rev = npu_dv.patch;
		c.driver_minor_rev = npu_dv.minor;
		c.driver_major_rev = npu_dv.major;
		c.macs_per_cc = npu_hw.cfg.macs_per_cc;
		c.cmd_stream_version = npu_hw.cfg.cmd_stream_version;
		c.custom_dma = npu_hw.cfg.custom_dma;
		send_msg(NPU_MSG_CAPABILITIES_RSP, &c, sizeof(c));
		break;
	}
	case NPU_MSG_POWER_REQ:
		send_msg(NPU_MSG_POWER_RSP, NULL, 0);
		break;
	case NPU_MSG_CANCEL_INFERENCE_REQ: {
		struct npu_cancel_rsp r = { 0, NPU_STATUS_OK };

		if (h->length >= 8) {
			memcpy(&r.user_arg, d + sizeof(*h), 8);
		}
		send_msg(NPU_MSG_CANCEL_INFERENCE_RSP, &r, sizeof(r));
		break;
	}
	case NPU_MSG_NETWORK_INFO_REQ: {
		struct npu_network_info_rsp r;

		memset(&r, 0, sizeof(r));
		if (h->length >= 8) {
			memcpy(&r.user_arg, d + sizeof(*h), 8);
		}
		r.status = NPU_STATUS_ERROR;
		send_msg(NPU_MSG_NETWORK_INFO_RSP, &r, sizeof(r));
		break;
	}
	case NPU_MSG_INFERENCE_REQ:
		if (h->length >= sizeof(struct npu_inference_req)) {
			do_inference((const struct npu_inference_req *)(d + sizeof(*h)));
		}
		break;
	default:
		printk("[npu] unknown msg type %u len %u\n", (unsigned)h->type, (unsigned)len);
		break;
	}
}

static void npu_task(void *a, void *b, void *c)
{
	struct npu_qmsg m;

	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	while (true) {
		k_msgq_get(&npu_q, &m, K_FOREVER);
		handle(m.data, m.len);
	}
}

int npu_init(void)
{
	struct ethosu_driver *drv;

	ethosu_get_driver_version(&npu_dv);
	drv = ethosu_reserve_driver();
	if (!drv) {
		printk("[npu] no Ethos-U driver instance (init failed?)\n");
		return -ENODEV;
	}
	ethosu_get_hw_info(drv, &npu_hw);
	ethosu_release_driver(drv);
	printk("[npu] Ethos-U arch %u.%u.%u macs_per_cc=%u ready\n",
	       (unsigned)npu_hw.version.arch_major_rev, (unsigned)npu_hw.version.arch_minor_rev,
	       (unsigned)npu_hw.version.arch_patch_rev, (unsigned)npu_hw.cfg.macs_per_cc);
	k_thread_create(&npu_thread, npu_stack, K_THREAD_STACK_SIZEOF(npu_stack), npu_task,
			NULL, NULL, NULL, K_PRIO_PREEMPT(10), 0, K_NO_WAIT);
	k_thread_name_set(&npu_thread, "npu");
	return 0;
}

void npu_on_rx(const uint8_t *data, size_t len)
{
	struct npu_qmsg m;
	const struct npu_msg_hdr *h = (const void *)data;

	if (len < sizeof(*h) || h->magic != NPU_MSG_MAGIC ||
	    len < sizeof(*h) + h->length || len > sizeof(m.data)) {
		return; /* e.g. the kernel's initial plain-text hello */
	}
	m.len = (uint16_t)len;
	memcpy(m.data, data, len);
	if (k_msgq_put(&npu_q, &m, K_NO_WAIT)) {
		printk("[npu] queue full, dropped type %u\n", (unsigned)h->type);
	}
}

#else /* !CONFIG_ETHOS_U */

int npu_init(void)
{
	return -1;
}

void npu_on_rx(const uint8_t *data, size_t len)
{
	ARG_UNUSED(data);
	ARG_UNUSED(len);
}

#endif
