/*
 * Wire format of the Linux `ethosu` kernel driver <-> Ethos-U firmware RPMsg
 * channel ("rpmsg-ethosu-channel"), protocol v0.2.0. Layout mirrors the
 * kernel's drivers/staging/ethosu/ethosu_core_interface.h (all fields are
 * little-endian; uint64_t is 8-byte aligned on both A55 and M33), re-declared
 * here with fixed-width types. The sizeof() asserts below are what the kernel
 * checks on every response (header.length must match exactly).
 */
#ifndef NPU_PROTO_H
#define NPU_PROTO_H

#include <stdint.h>

#define NPU_MSG_MAGIC         0x41457631u
#define NPU_PROTO_MAJOR       0
#define NPU_PROTO_MINOR       2
#define NPU_PROTO_PATCH       0

#define NPU_BUFFER_MAX        4
#define NPU_DIM_MAX           4
#define NPU_PMU_MAX           4

#define NPU_INFERENCE_MODEL   0 /* whole .tflite: needs a TFLM interpreter, not supported here */
#define NPU_INFERENCE_OP      1 /* raw Vela command stream: what the i.MX ethosu delegate sends */

enum npu_msg_type {
	NPU_MSG_ERR = 1,
	NPU_MSG_PING,
	NPU_MSG_PONG,
	NPU_MSG_INFERENCE_REQ,
	NPU_MSG_INFERENCE_RSP,
	NPU_MSG_VERSION_REQ,
	NPU_MSG_VERSION_RSP,
	NPU_MSG_CAPABILITIES_REQ,
	NPU_MSG_CAPABILITIES_RSP,
	NPU_MSG_NETWORK_INFO_REQ,
	NPU_MSG_NETWORK_INFO_RSP,
	NPU_MSG_CANCEL_INFERENCE_REQ,
	NPU_MSG_CANCEL_INFERENCE_RSP,
	NPU_MSG_POWER_REQ,
	NPU_MSG_POWER_RSP,
};

enum npu_status {
	NPU_STATUS_OK,
	NPU_STATUS_ERROR,
	NPU_STATUS_RUNNING,
	NPU_STATUS_REJECTED,
	NPU_STATUS_ABORTED,
	NPU_STATUS_ABORTING,
};

struct npu_msg_hdr {
	uint32_t magic;
	uint32_t type;
	uint32_t length; /* payload bytes after this header */
};

struct npu_buffer {
	uint32_t ptr;  /* physical (DMA) address, identical for A55, NPU and M33 */
	uint32_t size;
};

#define NPU_NETWORK_BUFFER 1
#define NPU_NETWORK_INDEX  2

struct npu_network {
	uint32_t type;
	union {
		struct npu_buffer buffer;
		uint32_t index;
	};
};

struct npu_inference_req {
	uint64_t user_arg;
	uint32_t ifm_count;
	struct npu_buffer ifm[NPU_BUFFER_MAX];
	uint32_t ofm_count;
	struct npu_buffer ofm[NPU_BUFFER_MAX];
	struct npu_network network;
	uint8_t pmu_event_config[NPU_PMU_MAX];
	uint32_t pmu_cycle_counter_enable;
	uint32_t arena_offset;
	uint32_t flash_offset;
	uint32_t inference_type;
};

struct npu_inference_rsp {
	uint64_t user_arg;
	uint32_t ofm_count;
	uint32_t ofm_size[NPU_BUFFER_MAX];
	uint32_t status;
	uint8_t pmu_event_config[NPU_PMU_MAX];
	uint32_t pmu_event_count[NPU_PMU_MAX];
	uint32_t pmu_cycle_counter_enable;
	uint64_t pmu_cycle_counter_count;
};

struct npu_network_info_req {
	uint64_t user_arg;
	struct npu_network network;
};

struct npu_network_info_rsp {
	uint64_t user_arg;
	char desc[32];
	uint32_t is_vela;
	uint32_t ifm_count;
	uint32_t ifm_size[NPU_BUFFER_MAX];
	uint32_t ifm_types[NPU_BUFFER_MAX];
	uint32_t ifm_offset[NPU_BUFFER_MAX];
	uint32_t ifm_dims[NPU_BUFFER_MAX];
	uint32_t ifm_shapes[NPU_BUFFER_MAX][NPU_DIM_MAX];
	uint32_t ofm_count;
	uint32_t ofm_size[NPU_BUFFER_MAX];
	uint32_t ofm_types[NPU_BUFFER_MAX];
	uint32_t ofm_offset[NPU_BUFFER_MAX];
	uint32_t ofm_dims[NPU_BUFFER_MAX];
	uint32_t ofm_shapes[NPU_BUFFER_MAX][NPU_DIM_MAX];
	uint32_t status;
};

struct npu_version {
	uint8_t major, minor, patch, reserved;
};

struct npu_capabilities_req {
	uint64_t user_arg;
};

struct npu_capabilities_rsp {
	uint64_t user_arg;
	uint32_t version_status;
	uint32_t version_minor;
	uint32_t version_major;
	uint32_t product_major;
	uint32_t arch_patch_rev;
	uint32_t arch_minor_rev;
	uint32_t arch_major_rev;
	uint32_t driver_patch_rev;
	uint32_t driver_minor_rev;
	uint32_t driver_major_rev;
	uint32_t macs_per_cc;
	uint32_t cmd_stream_version;
	uint32_t custom_dma;
};

struct npu_cancel_req {
	uint64_t user_arg;
	uint64_t inference_handle;
};

struct npu_cancel_rsp {
	uint64_t user_arg;
	uint32_t status;
};

struct npu_err {
	uint32_t type;
	char msg[128];
};

_Static_assert(sizeof(struct npu_msg_hdr) == 12, "hdr");
_Static_assert(sizeof(struct npu_inference_req) == 112, "inference_req");
_Static_assert(sizeof(struct npu_inference_rsp) == 64, "inference_rsp");
_Static_assert(sizeof(struct npu_version) == 4, "version");
_Static_assert(sizeof(struct npu_capabilities_rsp) == 64, "capabilities_rsp");
_Static_assert(sizeof(struct npu_err) == 132, "err");

#endif /* NPU_PROTO_H */
