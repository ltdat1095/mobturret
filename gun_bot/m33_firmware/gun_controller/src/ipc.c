/*
 * MobTurret A55 <-> M33 IPC frame layer (M33 side). See ipc.h.
 */
#include "ipc.h"

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <string.h>

static K_MUTEX_DEFINE(tx_lock);

static volatile bool link_up;
static uint32_t tx_seq;           /* last seq we sent (first frame = 1) */

static uint8_t mode = MODE_SAFE;  /* boot state: no motion until MODE_* */
static bool estop_latched;
static uint32_t config_flags;

static bool host_seen;            /* any valid inbound frame */
static uint32_t last_rx_ms;
static bool watchdog_fired;
static uint32_t last_rx_seq;
static bool have_rx_seq;

static uint32_t rx_frames, rx_bad_crc, rx_bad_hdr;

/* --- little-endian helpers ------------------------------------------- */

static inline void put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static inline void put32(uint8_t *p, uint32_t v)
{
	put16(p, (uint16_t)v);
	put16(p + 2, (uint16_t)(v >> 16));
}

static inline uint16_t get16(const uint8_t *p)
{
	return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t get32(const uint8_t *p)
{
	return (uint32_t)get16(p) | ((uint32_t)get16(p + 2) << 16);
}

/* --- codec ------------------------------------------------------------ */

uint16_t ipc_crc16(const uint8_t *data, size_t len)
{
	uint16_t crc = 0xFFFFU;

	for (size_t i = 0; i < len; i++) {
		crc ^= (uint16_t)data[i] << 8;
		for (int b = 0; b < 8; b++) {
			crc = (crc & 0x8000U) ? (uint16_t)((crc << 1) ^ 0x1021U)
					      : (uint16_t)(crc << 1);
		}
	}
	return crc;
}

size_t ipc_build_frame(uint8_t *out, uint16_t msg_id, uint8_t flags,
		       uint32_t seq, const uint8_t *payload, uint16_t len)
{
	if (len > IPC_MAX_PAYLOAD) {
		return 0;
	}
	put16(out + 0, msg_id);
	out[2] = IPC_PROTOCOL_VER;
	out[3] = flags;
	put16(out + 4, len);
	put16(out + 6, 0);
	put32(out + 8, seq);
	if (len) {
		memcpy(out + IPC_HEADER_LEN, payload, len);
	}
	size_t n = IPC_HEADER_LEN + len;

	put16(out + n, ipc_crc16(out, n));
	n += IPC_CRC_LEN;
	while (n & 3U) {
		out[n++] = 0;
	}
	return n;
}

/* --- send helpers ----------------------------------------------------- */

static int send_msg(uint16_t msg_id, const uint8_t *payload, uint16_t len)
{
	static uint8_t frame[IPC_MAX_FRAME];
	int ret;

	if (!link_up) {
		return -EAGAIN;
	}
	k_mutex_lock(&tx_lock, K_FOREVER);
	size_t n = ipc_build_frame(frame, msg_id, 0, tx_seq + 1U, payload, len);

	ret = n ? ipc_transport_send(frame, n) : -EINVAL;
	if (ret >= 0) {
		tx_seq++;
	}
	k_mutex_unlock(&tx_lock);
	return ret;
}

void ipc_send_ack(uint16_t orig_id, uint8_t status, uint16_t detail)
{
	uint8_t p[5];

	put16(p, orig_id);
	p[2] = status;
	put16(p + 3, detail);
	(void)send_msg(MSG_ACK, p, sizeof(p));
}

void ipc_send_alert(uint16_t code, uint32_t param)
{
	uint8_t p[6];

	put16(p, code);
	put32(p + 2, param);
	(void)send_msg(MSG_ALERT, p, sizeof(p));
}

/* --- inbound ---------------------------------------------------------- */

static void reply(uint8_t flags, uint16_t id, uint8_t status, uint16_t detail)
{
	if (flags & IPC_FLAG_ACK) {
		ipc_send_ack(id, status, detail);
	}
}

/* Expected payload length per msg_id; -1 = unknown id. */
static int expected_len(uint16_t id)
{
	switch (id) {
	case MSG_SET_TARGET:     return 4;
	case MSG_FIRE:           return 4;
	case MSG_MODE:           return 4;
	case MSG_HEARTBEAT:      return 0;
	case MSG_CONFIG:         return 4;
	case MSG_EMERGENCY_STOP: return 0;
	case MSG_PING:           return 0;
	case MSG_SERVO_JOG:      return 4;
	case MSG_SET_RATE:       return 4;
	default:                 return -1;
	}
}

void ipc_on_rx(const uint8_t *buf, size_t len)
{
	if (len < IPC_HEADER_LEN + IPC_CRC_LEN) {
		rx_bad_hdr++;
		return;
	}
	uint16_t id = get16(buf + 0);
	uint8_t ver = buf[2];
	uint8_t flags = buf[3];
	uint16_t plen = get16(buf + 4);
	uint32_t seq = get32(buf + 8);

	if (plen > IPC_MAX_PAYLOAD || IPC_HEADER_LEN + plen + IPC_CRC_LEN > len) {
		rx_bad_hdr++;
		return;
	}
	if (get16(buf + IPC_HEADER_LEN + plen) !=
	    ipc_crc16(buf, IPC_HEADER_LEN + plen)) {
		rx_bad_crc++;
		printk("[ipc] drop: bad crc (id=0x%04x)\n", id);
		return;
	}

	/* A valid frame: the link is alive. */
	rx_frames++;
	host_seen = true;
	last_rx_ms = k_uptime_get_32();
	watchdog_fired = false;

	if (have_rx_seq && seq != last_rx_seq + 1U && seq > last_rx_seq) {
		ipc_send_alert(ALERT_SEQ_GAP, last_rx_seq);
	}
	last_rx_seq = seq;
	have_rx_seq = true;

	if (ver > IPC_PROTOCOL_VER || id == 0x0000U || id == 0xFFFFU ||
	    id >= 0x0080U) {
		reply(flags | IPC_FLAG_ACK, id, ACK_UNSUPPORTED, 0);
		return;
	}
	int want = expected_len(id);

	if (want < 0) {
		reply(flags | IPC_FLAG_ACK, id, ACK_UNSUPPORTED, 0);
		return;
	}
	if (plen != (uint16_t)want) {
		reply(flags | IPC_FLAG_ACK, id, ACK_BAD_PAYLOAD,
		      (uint16_t)(IPC_HEADER_LEN + (plen < want ? plen : want)));
		return;
	}
	const uint8_t *p = buf + IPC_HEADER_LEN;

	switch (id) {
	case MSG_HEARTBEAT:
		/* no reply, per IPC.md */
		break;
	case MSG_PING:
		reply(flags | IPC_FLAG_ACK, id, ACK_OK, 0);
		(void)send_msg(MSG_PONG, NULL, 0);
		break;
	case MSG_MODE:
		if (p[0] > MODE_SAFE) {
			reply(flags | IPC_FLAG_ACK, id, ACK_BAD_PAYLOAD,
			      IPC_HEADER_LEN);
			break;
		}
		mode = p[0];
		estop_latched = false;  /* a new MSG_MODE clears e-stop */
		printk("[ipc] mode=%u\n", mode);
		reply(flags, id, ACK_OK, 0);
		break;
	case MSG_CONFIG:
		config_flags = get32(p);
		reply(flags, id, ACK_OK, 0);
		break;
	case MSG_EMERGENCY_STOP:
		estop_latched = true;
		mode = MODE_SAFE;
		printk("[ipc] EMERGENCY STOP latched\n");
		reply(flags | IPC_FLAG_ACK, id, ACK_OK, 0);
		break;
	case MSG_SET_RATE: {
		int16_t yaw = (int16_t)get16(p), pitch = (int16_t)get16(p + 2);

		if (yaw < -1000 || yaw > 1000 || pitch < -1000 || pitch > 1000) {
			reply(flags | IPC_FLAG_ACK, id, ACK_BAD_PAYLOAD,
			      IPC_HEADER_LEN + ((yaw < -1000 || yaw > 1000) ? 0 : 2));
			break;
		}
		if (estop_latched || mode != MODE_MANUAL) {
			reply(flags, id, ACK_BUSY, JOG_ABORT_INTERRUPTED);
			break;
		}
		servo_set_rate(yaw, pitch);
		reply(flags, id, ACK_OK, 0);
		break;
	}
	case MSG_SERVO_JOG:
		/* Validation here; the servo thread replies MSG_ACK when done. */
		if (estop_latched || mode != MODE_MANUAL) {
			ipc_send_ack(id, ACK_BUSY, JOG_ABORT_INTERRUPTED);
			break;
		}
		if (p[0] == 0U || p[0] > 5U || ((int8_t)p[1] != 1 && (int8_t)p[1] != -1)) {
			ipc_send_ack(id, ACK_BAD_PAYLOAD, IPC_HEADER_LEN + (p[0] == 0U || p[0] > 5U ? 0 : 1));
			break;
		}
		if (p[2] == 0U) {
			ipc_send_ack(id, ACK_BAD_PAYLOAD, IPC_HEADER_LEN + 2);
			break;
		}
		if (!servo_request_jog(p[0], (int8_t)p[1], p[2])) {
			ipc_send_ack(id, ACK_BUSY, JOG_ABORT_QUEUE_FULL);
		}
		break;
	case MSG_SET_TARGET:
	case MSG_FIRE:
		/* Motion is not part of this build (read-only servo access). */
		reply(flags | IPC_FLAG_ACK, id, ACK_UNSUPPORTED, 0);
		break;
	default:
		reply(flags | IPC_FLAG_ACK, id, ACK_UNSUPPORTED, 0);
		break;
	}
}

/* --- housekeeping ----------------------------------------------------- */

void ipc_link_up(void)
{
	link_up = true;
}

/* Periodic traffic (heartbeat, diag) only while the host is talking to
 * us: Linux rpmsg_char queues every inbound message without a limit when
 * no reader has the device open, so a free-running 1 Hz stream would
 * leak A55 memory. Before first contact the endpoint has no destination
 * address anyway (learned from the host's first message). */
static bool host_active(uint32_t now_ms)
{
	return host_seen && (uint32_t)(now_ms - last_rx_ms) <= IPC_WATCHDOG_MS;
}

void ipc_tick(uint32_t now_ms)
{
	if (host_active(now_ms)) {
		(void)send_msg(MSG_HEARTBEAT, NULL, 0);
	}

	if (host_seen && !watchdog_fired &&
	    (uint32_t)(now_ms - last_rx_ms) > IPC_WATCHDOG_MS) {
		watchdog_fired = true;
		mode = MODE_SAFE;
		printk("[ipc] watchdog: no host frame for %u ms -> SAFE\n",
		       (unsigned)(now_ms - last_rx_ms));
		ipc_send_alert(ALERT_WATCHDOG, now_ms - last_rx_ms);
	}
}

void ipc_send_servo_diag(uint8_t servo_id, uint16_t pos, uint16_t load,
			 uint16_t voltage_mv, int8_t temp_c)
{
	uint8_t p[11] = {0};

	if (!host_active(k_uptime_get_32())) {
		return;
	}
	p[0] = servo_id;
	put16(p + 1, pos);
	put16(p + 3, load);
	put16(p + 5, voltage_mv);
	p[7] = (uint8_t)temp_c;
	(void)send_msg(MSG_SERVO_DIAG, p, sizeof(p));
}

uint8_t ipc_mode(void)
{
	return mode;
}

bool ipc_estop_latched(void)
{
	return estop_latched;
}
