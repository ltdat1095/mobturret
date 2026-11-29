/*
 * MobTurret M33 firmware — IPC v1 over RPMsg + read-only SC15 diagnostics.
 *
 * Hardware targets (FRDM-iMX93, M33 core):
 *   - LPUART2 (console)  → /dev/ttyACM1 on the host
 *   - LPUART3 (servo bus) → GPIO_IO14 (TX), GPIO_IO15 (RX), 1 Mbaud
 *   - MU1 (mailbox)       → 0x44230000, IRQ 21, used for RPMsg doorbell
 *
 * Boot order:
 *   prio 0  — imx93_m33_clock_init: SDK-direct clock root + IP gate
 *             bring-up for BOTH Lpuart2 (console) and Lpuart3 (servo bus).
 *             Zephyr's clock_control_mcux_ccm_rev2.c only sets the IP gate
 *             (CLOCK_EnableClock) — it does NOT call CLOCK_SetRootClock,
 *             so the clock root's OFF bit stays set. Without this hook,
 *             LPUART TX hangs on TDRE and trips the SoC watchdog.
 *             See gun_bot/INIT_SOURCE_PROBLEM.md §2.3 for the full diagnosis.
 *   prio 50 — Zephyr mcux_lpuart driver binds for LPUART2/LPUART3, calls
 *             LPUART_Init() with the baud-search loop.
 *             Zephyr mbox-imx-mu driver also binds at this prio, exposes
 *             the IPM device used by the OpenAMP backend.
 *   prio 60 — imx93_lpuart3_baud_fixup: forces BAUD = 0x17000001 by direct
 *             register write, AFTER the driver has run. This bypasses any
 *             wrong (OSR, SBR) the SDK's baud-search may have produced.
 *   prio 7  — servo_thread: sole owner of LPUART3. Every 5 s PING-scan
 *             IDs 1..5; every 1 s READ regs 56..63 (pos/speed/load/volt/
 *             temp) of the present IDs and publish MSG_SERVO_DIAG.
 *   coop 8  — rpmsg_mng (src/rpmsg_hello.c): OpenAMP link, "turret-ctrl"
 *             endpoint, IPC.md frames via src/ipc.c, 1 Hz ipc_tick().
 *
 * Motion only via MSG_SERVO_JOG (bring-up): wheel-mode steps inside the
 * SERVO_SETUP.md §0 envelope, MODE_MANUAL only. MSG_SET_TARGET and MSG_FIRE
 * are still answered ACK_UNSUPPORTED.
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/init.h>
#include <zephyr/sys/printk.h>

#include <fsl_clock.h>    /* SDK clock root + IP gate control */
#include <fsl_lpuart.h>   /* pulls in MIMX9352_cm33_COMMON.h with LPUART3_BASE */

#include <string.h>

#include "ipc.h"

/* LPUART3 base for the M33 non-secure view. Matches the DTS overlay's
 * `reg` property and the SC15 servo bus pinout. */
#define LPUART3_BASE_NS        0x42570000UL

/* BAUD register value for 1 Mbaud at 24 MHz Lpuart3 clock root:
 *   OSR = 23 (bits 28:24), SBR = 1 (bits 12:0)
 *   baud = 24e6 / ((OSR + 1) * SBR) = 24e6 / 24 = 1,000,000 */
#define LPUART3_BAUD_1MBPS     ((23U << 24) | 1U)   /* 0x17000001 */

/* LPUART register offsets (NXP LPUART IP) */
#define LPUART_BAUD_OFFSET   0x10U
#define LPUART_STAT_OFFSET   0x14U

#define STACKSIZE 2048
#define PRIORITY  7

/* SCSCL PING (INST_PING=0x01). 6 bytes total — well under the 16-byte RX
 * FIFO. Packet layout (bytes 0..5):
 *   0,1   0xFF, 0xFF   header
 *   2     ID            target ID (0xFE = broadcast; 1..253 = specific)
 *   3     0x02          length (instruction + checksum = 2)
 *   4     0x01          INST_PING
 *   5     ~sum          checksum = ~(ID + Length + Instr), low byte
 *
 * Built per-ping in run_ping_test() so we can target different IDs. */
#define INST_PING         0x01U
#define PING_PACKET_LEN   6U
#define PING_SCAN_ID_MIN  1U
#define PING_SCAN_ID_MAX  5U

static const struct device *const lpuart3_dev =
	DEVICE_DT_GET(DT_NODELABEL(lpuart3));

/* ===========================================================================
 * PRE_KERNEL_1 prio 0: SDK-direct clock-tree bring-up.
 *
 * iMX93 reset state: every clock root has OFF bit set. Zephyr's
 * clock_control_mcux_ccm_rev2.c only sets the LPCG IP gate; it does NOT
 * clear the root OFF bit or set mux/div. Calling the SDK directly bypasses
 * that gap and configures both Lpuart2 (console) and Lpuart3 (servo bus)
 * for a 24 MHz functional clock sourced from Osc24M with div=1.
 *
 * v18: also enable the Mu_A IP gate. The M33's MU1 (mu1 in dtsi, mapped
 * to Mu_A in the kSDK) is the peripheral the MBOX driver probes for
 * the A55↔M33 RPMsg link. Without CLOCK_EnableClock(kCLOCK_Mu_A), the
 * MBOX driver reads garbage from the MU registers at probe time
 * (PRE_KERNEL_1 prio 50), and the rpmsg_service sys_init at POST_KERNEL
 * prio 48 then waits forever for an IPM device that never became
 * ready. Sympton: M33 firmware boots, LPUART3 servo scan runs, but
 * LPUART2 console is silent (the rpmsg_service init wedges the
 * printk mutex / system worker) and no endpoint is registered.
 * =========================================================================*/

static int imx93_m33_clock_init(void)
{
	const clock_root_config_t rootCfg = {
		.clockOff = false,
		.mux      = 0,
		.div      = 1,
	};
	CLOCK_SetRootClock(kCLOCK_Root_Lpuart2, &rootCfg);
	CLOCK_EnableClock(kCLOCK_Lpuart2);
	CLOCK_SetRootClock(kCLOCK_Root_Lpuart3, &rootCfg);
	CLOCK_EnableClock(kCLOCK_Lpuart3);
	/* RPMsg/OpenAMP link: enable the Mu_A IP gate so the MBOX
	 * driver can read/write MU1 side A at 0x44220000 (the M33's
	 * side; the A55 uses side B at 0x44230000). No clock root
	 * (24 MHz direct from osc), so just the IP gate. */
	CLOCK_EnableClock(kCLOCK_Mu_A);
	return 0;
}
SYS_INIT(imx93_m33_clock_init, PRE_KERNEL_1, 0);

/* ===========================================================================
 * PRE_KERNEL_1 prio 60: force LPUART3 BAUD to 1 Mbaud.
 *
 * Runs after the LPUART driver init (prio 50) has potentially written
 * its own (OSR, SBR). We overwrite with the exact integer divisor that
 * yields 1,000,000 baud at the 24 MHz Lpuart3 root: OSR=23, SBR=1.
 * =========================================================================*/

static int imx93_lpuart3_baud_fixup(void)
{
	*(volatile uint32_t *)(LPUART3_BASE_NS + LPUART_BAUD_OFFSET) =
		LPUART3_BAUD_1MBPS;
	return 0;
}
SYS_INIT(imx93_lpuart3_baud_fixup, PRE_KERNEL_1, 60);

/* ===========================================================================
 * Helpers
 * =========================================================================*/

static inline uint32_t lpuart3_read(uint32_t offset)
{
	return *(volatile uint32_t *)(LPUART3_BASE + offset);
}

/* ===========================================================================
 * SC15 ping test — pure Zephyr (uart_poll_in / uart_poll_out).
 *
 * Send a 6-byte SCSCL PING targeted at one ID and try to read a 6-byte
 * response. The response is a status packet:
 *   0,1   0xFF, 0xFF   header
 *   2     ID            responding servo's ID
 *   3     0x02          length
 *   4     ERR           error code (0 = OK)
 *   5     ~sum          checksum
 *
 * Identical UART polling pattern to the snapshot loopback test — that's
 * the known-good path. Only the packet and response check change.
 * =========================================================================*/

static bool run_ping_test(uint8_t target_id, uint8_t *const resp_id_out)
{
	uint8_t rx_buf[PING_PACKET_LEN] = {0};
	uint32_t idx = 0;
	unsigned char c;
	int rc;

	/* Drain stale RX from previous iterations / responses. */
	while (uart_poll_in(lpuart3_dev, &c) == 0) { /* discard */ }

	/* Build the SCSCL PING packet for this target ID. */
	const uint8_t chk = (uint8_t)~(target_id + 0x02U + INST_PING);
	uint8_t pkt[PING_PACKET_LEN] = {
		0xFF, 0xFF, target_id, 0x02, INST_PING, chk
	};

	/* TX packet byte-by-byte. */
	for (size_t i = 0; i < PING_PACKET_LEN; i++) {
		uart_poll_out(lpuart3_dev, pkt[i]);
	}

	/* Read with busy-wait timeout. 6 bytes × 10 bit-times at 1 Mbaud
	 * fits well within 50000 iterations of the inner poll loop. */
	for (uint32_t waited = 0;
	     waited < 50000U && idx < PING_PACKET_LEN;
	     waited++) {
		rc = uart_poll_in(lpuart3_dev, &c);
		if (rc == 0) {
			rx_buf[idx++] = (uint8_t)c;
		}
		for (volatile int d = 0; d < 20; d++) {
			__asm__ volatile("nop");
		}
	}

	if (idx != PING_PACKET_LEN) {
		return false;
	}
	/* Header must be 0xFF 0xFF. */
	if (rx_buf[0] != 0xFF || rx_buf[1] != 0xFF) {
		return false;
	}
	/* Responding ID is the third byte. */
	if (resp_id_out) {
		*resp_id_out = rx_buf[2];
	}
	return true;
}

/* ===========================================================================
 * SC15 read-only diagnostics (no writes to any servo register).
 *
 * One READ instruction for registers 56..63:
 *   56-57 PRESENT_POSITION, 58-59 PRESENT_SPEED, 60-61 PRESENT_LOAD,
 *   62 PRESENT_VOLTAGE (0.1 V), 63 PRESENT_TEMPERATURE (degC)
 * TX: FF FF ID 04 02 38 08 ~sum            (8 bytes)
 * RX: FF FF ID 0A ERR d0..d7 ~sum          (14 bytes, < 16-byte RX FIFO)
 * SCSCL 16-bit values are big-endian on the wire (L register = high
 * byte), as in the SCServo library's SCSCL (End=1).
 * =========================================================================*/

#define INST_READ          0x02U
#define REG_DIAG_FIRST     56U
#define REG_DIAG_LEN       8U
#define DIAG_RESP_LEN      (6U + REG_DIAG_LEN)

struct servo_diag {
	uint8_t err;
	uint16_t pos;
	uint16_t speed;
	uint16_t load;
	uint8_t volt_dv;   /* 0.1 V */
	uint8_t temp_c;
};

/* Generic SCSCL READ of n (<= 10) registers starting at addr. The
 * response (6 + n bytes) must fit the 16-byte LPUART RX FIFO because we
 * poll. Returns the status byte (servo error flags) via *err. */
static bool read_regs(uint8_t id, uint8_t addr, uint8_t n, uint8_t *data,
		      uint8_t *err)
{
	uint8_t rx[16] = {0};
	const uint32_t want = 6U + n;
	uint32_t idx = 0;
	unsigned char c;

	if (n == 0U || want > sizeof(rx)) {
		return false;
	}
	while (uart_poll_in(lpuart3_dev, &c) == 0) { /* drain */ }

	const uint8_t chk = (uint8_t)~(id + 0x04U + INST_READ + addr + n);
	const uint8_t pkt[8] = {0xFF, 0xFF, id, 0x04, INST_READ, addr, n, chk};

	for (size_t i = 0; i < sizeof(pkt); i++) {
		uart_poll_out(lpuart3_dev, pkt[i]);
	}
	for (uint32_t waited = 0; waited < 80000U && idx < want; waited++) {
		if (uart_poll_in(lpuart3_dev, &c) == 0) {
			rx[idx++] = (uint8_t)c;
		}
		for (volatile int d = 0; d < 20; d++) {
			__asm__ volatile("nop");
		}
	}
	if (idx != want || rx[0] != 0xFF || rx[1] != 0xFF || rx[2] != id ||
	    rx[3] != n + 2U) {
		return false;
	}
	uint8_t sum = 0;

	for (size_t i = 2; i < want - 1U; i++) {
		sum = (uint8_t)(sum + rx[i]);
	}
	if ((uint8_t)~sum != rx[want - 1U]) {
		return false;
	}
	memcpy(data, &rx[5], n);
	if (err) {
		*err = rx[4];
	}
	return true;
}

/* Read-only pre-flight dump (SERVO_SETUP.md §0.4): firmware version,
 * angle limits (0/0 = wheel mode), torque enable, EPROM lock. */
static void preflight_dump(uint8_t id)
{
	uint8_t a[10], b[9], err = 0;

	if (!read_regs(id, 3, 10, a, &err)) {
		printk("[servo] id=%u preflight read 3..12 failed\n", id);
		return;
	}
	if (!read_regs(id, 40, 9, b, &err)) {
		printk("[servo] id=%u preflight read 40..48 failed\n", id);
		return;
	}
	const uint16_t min_lim = (uint16_t)((a[6] << 8) | a[7]);  /* reg 9-10 */
	const uint16_t max_lim = (uint16_t)((a[8] << 8) | a[9]);  /* reg 11-12 */

	printk("[servo] id=%u preflight: fw=%u.%u id_reg=%u baud_reg=%u "
	       "min_lim=%u max_lim=%u (%s) torque=%u goal_pos=%u goal_time=%u "
	       "goal_speed=%u lock=%u err=0x%02x\n",
	       id, a[0], a[1], a[2], a[3], min_lim, max_lim,
	       (min_lim == 0U && max_lim == 0U) ? "WHEEL mode" : "POSITION mode",
	       b[0], (unsigned)((b[2] << 8) | b[3]), (unsigned)((b[4] << 8) | b[5]),
	       (unsigned)((b[6] << 8) | b[7]), b[8], err);
}

static bool read_diag(uint8_t id, struct servo_diag *out)
{
	uint8_t d[REG_DIAG_LEN], err = 0;

	if (!read_regs(id, REG_DIAG_FIRST, REG_DIAG_LEN, d, &err)) {
		return false;
	}
	out->err = err;
	out->pos = (uint16_t)((d[0] << 8) | d[1]);
	out->speed = (uint16_t)((d[2] << 8) | d[3]);
	out->load = (uint16_t)((d[4] << 8) | d[5]);
	out->volt_dv = d[6];
	out->temp_c = d[7];
	return true;
}

/* ===========================================================================
 * Motion: step-wise wheel-mode jog — gun_bot/SERVO_SETUP.md §0 / §7.
 *
 * Hard-coded safety envelope (§0.5). DO NOT CHANGE without the §0.6
 * calibration protocol and the user's OK.
 *
 * Voltage abort (§0.3 #6) is intentionally NOT enforced: the bench servo
 * reports 9.9 V with err bit0 (voltage) set, and the user decided on
 * 2026-11-29 that the supply/adapter is fine. Everything else in §0.3 is.
 * =========================================================================*/

#define MAX_SAFE_SPEED            10U     /* GOAL_TIME_L byte (wheel speed) */
#define MAX_SAFE_DUR_MS           108U    /* drive time per step */
#define MAX_STEPS_PER_SESSION     20U     /* per M33 boot */
#define PRESENT_SPEED_TIMEOUT_MS  250U    /* settle after stop */
#define MID_DRIVE_CHECK_MS        50U     /* PRESENT_SPEED sample while driving */
#define STEP_SETTLE_MS            100U
#define MAX_DELTA_PER_STEP_RAW    200     /* PRESENT_POSITION units (0..1023, BE) */
#define MAX_SAFE_TEMP_C           60U

#define INST_WRITE         0x03U
#define REG_TORQUE_ENABLE  40U
#define REG_GOAL_TIME_L    44U
#define REG_PRESENT_POS    56U
#define REG_PRESENT_SPEED  58U
#define SERVO_ERR_FATAL    0x24U   /* bit2 overheat, bit5 overload */

static bool write_regs(uint8_t id, uint8_t addr, const uint8_t *data, uint8_t n)
{
	uint8_t pkt[16];
	unsigned char c;
	uint8_t rx[6] = {0};
	uint32_t idx = 0;

	if (n > sizeof(pkt) - 7U) {
		return false;
	}
	pkt[0] = 0xFF;
	pkt[1] = 0xFF;
	pkt[2] = id;
	pkt[3] = (uint8_t)(n + 3U);
	pkt[4] = INST_WRITE;
	pkt[5] = addr;
	memcpy(&pkt[6], data, n);
	uint8_t sum = 0;

	for (uint32_t i = 2; i < 6U + n; i++) {
		sum = (uint8_t)(sum + pkt[i]);
	}
	pkt[6 + n] = (uint8_t)~sum;

	while (uart_poll_in(lpuart3_dev, &c) == 0) { /* drain */ }
	for (uint32_t i = 0; i < 7U + n; i++) {
		uart_poll_out(lpuart3_dev, pkt[i]);
	}
	for (uint32_t waited = 0; waited < 50000U && idx < sizeof(rx); waited++) {
		if (uart_poll_in(lpuart3_dev, &c) == 0) {
			rx[idx++] = (uint8_t)c;
		}
		for (volatile int d = 0; d < 20; d++) {
			__asm__ volatile("nop");
		}
	}
	return idx == sizeof(rx) && rx[0] == 0xFF && rx[1] == 0xFF && rx[2] == id;
}

/* Wheel speed: SCSCL 16-bit registers are BIG-endian (first byte = high).
 * The value is magnitude | bit10 direction (SCSCL::WritePWM). The §0/§7
 * "speed=10" envelope was calibrated by writing bytes [10, 0x00], i.e. the
 * value 0x0A00 — so the verified-safe command is "high byte 0x0A". We keep
 * exactly that byte and only add the direction bit (bit10 = 0x04 in the
 * high byte). [speed, 0x04] from the old §7 table put 0x04 in the LOW byte
 * and never reversed (observed 2026-11-29: both directions turned the same
 * way). Stop = [0, 0]. MAX_SAFE_SPEED must keep bit2 clear (10 = 0x0A). */
static bool set_wheel_speed(uint8_t id, int8_t dir, uint8_t speed)
{
	if (speed > MAX_SAFE_SPEED) {
		speed = MAX_SAFE_SPEED;
	}
	speed &= (uint8_t)~0x04U;
	const uint8_t d[2] = {(uint8_t)(speed | ((dir < 0 && speed) ? 0x04U : 0x00U)),
			      0x00U};

	return write_regs(id, REG_GOAL_TIME_L, d, 2);
}

static bool stop_servo(uint8_t id)
{
	/* Retry: a lost stop is the dangerous failure. */
	for (int i = 0; i < 3; i++) {
		if (set_wheel_speed(id, 0, 0)) {
			return true;
		}
	}
	return false;
}

/* Reads during a jog retry up to 3 times: single polled reads on the
 * half-duplex bus occasionally drop (seen 2026-11-29). */
static bool read_u16(uint8_t id, uint8_t reg, uint16_t *v, uint8_t *err)
{
	uint8_t d[2];

	for (int attempt = 0; attempt < 5; attempt++) {
		if (read_regs(id, reg, 2, d, err)) {
			*v = (uint16_t)((d[0] << 8) | d[1]);
			return true;
		}
		k_msleep(5);
	}
	return false;
}

static int16_t wrap_delta(uint16_t from, uint16_t to)
{
	int32_t d = (int32_t)(to & 0x3FFU) - (int32_t)(from & 0x3FFU);

	if (d > 512) {
		d -= 1024;
	} else if (d < -512) {
		d += 1024;
	}
	return (int16_t)d;
}

struct jog_req {
	uint8_t id;
	int8_t dir;
	uint8_t steps;
};

K_MSGQ_DEFINE(jog_q, sizeof(struct jog_req), 1, 4);
static uint32_t session_steps;   /* steps executed since boot */

extern "C" bool servo_request_jog(uint8_t servo_id, int8_t dir, uint8_t steps)
{
	struct jog_req r = {servo_id, dir, steps};

	return k_msgq_put(&jog_q, &r, K_NO_WAIT) == 0;
}

static bool jog_interrupted(void)
{
	return ipc_estop_latched() || ipc_mode() != MODE_MANUAL;
}

/* Runs one jog request; returns ACK status, *detail = abort reason. */
static uint8_t run_jog(const struct jog_req *r, uint16_t *detail)
{
	const uint8_t id = r->id;
	uint8_t err = 0;
	uint8_t done = 0;

	*detail = 0;
	if (session_steps + r->steps > MAX_STEPS_PER_SESSION) {
		printk("[jog] refused: %u + %u steps > session cap %u\n",
		       (unsigned)session_steps, r->steps, MAX_STEPS_PER_SESSION);
		*detail = JOG_ABORT_SESSION_CAP;
		return ACK_FAULT;
	}
	const uint8_t on = 1;

	if (!write_regs(id, REG_TORQUE_ENABLE, &on, 1)) {
		*detail = JOG_ABORT_BUS;
		return ACK_FAULT;
	}
	printk("[jog] id=%u dir=%d steps=%u (speed=%u, %u ms/step)\n", id, r->dir,
	       r->steps, MAX_SAFE_SPEED, MAX_SAFE_DUR_MS);

	uint8_t status = ACK_OK;

	for (done = 0; done < r->steps; done++) {
		uint16_t start, end, spd_mid = 0, spd_end = 0;
		struct servo_diag dg;

		if (jog_interrupted()) {
			*detail = JOG_ABORT_INTERRUPTED;
			status = ACK_FAULT;
			break;
		}
		if (!read_u16(id, REG_PRESENT_POS, &start, &err)) {
			*detail = JOG_ABORT_BUS;
			status = ACK_FAULT;
			break;
		}
		/* drive */
		if (!set_wheel_speed(id, r->dir, MAX_SAFE_SPEED)) {
			stop_servo(id);
			*detail = JOG_ABORT_BUS;
			status = ACK_FAULT;
			break;
		}
		k_msleep(MID_DRIVE_CHECK_MS);
		bool mid_ok = read_u16(id, REG_PRESENT_SPEED, &spd_mid, &err);

		k_msleep(MAX_SAFE_DUR_MS - MID_DRIVE_CHECK_MS);
		/* stop — always, before evaluating anything */
		bool stopped_cmd = stop_servo(id);

		session_steps++;
		k_msleep(PRESENT_SPEED_TIMEOUT_MS);

		/* PRESENT_SPEED is unreliable as a stop/motion indicator (reads
		 * 0 mid-drive and stale non-zero after stop, 2026-11-29), so
		 * both checks use position; the speed register is logged only. */
		uint16_t end2 = 0;
		bool end_ok = read_u16(id, REG_PRESENT_POS, &end, &err);

		(void)read_u16(id, REG_PRESENT_SPEED, &spd_end, &err);
		k_msleep(100);
		end_ok = end_ok && read_u16(id, REG_PRESENT_POS, &end2, &err);
		int16_t delta = end_ok ? wrap_delta(start, end) : 0;
		int16_t drift = end_ok ? wrap_delta(end, end2) : 0;

		printk("[jog] step %u/%u: pos %u -> %u (delta %d, drift %d) speed mid=0x%04x end=0x%04x err=0x%02x\n",
		       done + 1U, r->steps, start, end, delta, drift, spd_mid, spd_end, err);
		(void)mid_ok;

		if (!stopped_cmd || !end_ok) {
			stop_servo(id);
			*detail = JOG_ABORT_BUS;
			status = ACK_FAULT;
			break;
		}
		if (drift > 2 || drift < -2) {            /* §0.3 #1: still turning */
			stop_servo(id);
			*detail = JOG_ABORT_NOT_STOPPED;
			status = ACK_FAULT;
			break;
		}
		if (delta == 0) {                         /* §0.3 #2: stuck */
			*detail = JOG_ABORT_NO_MOTION;
			status = ACK_FAULT;
			break;
		}
		if (delta > MAX_DELTA_PER_STEP_RAW || delta < -MAX_DELTA_PER_STEP_RAW) {
			*detail = JOG_ABORT_DELTA;       /* §0.3 #3 */
			status = ACK_FAULT;
			break;
		}
		if (err & SERVO_ERR_FATAL) {
			*detail = JOG_ABORT_OVERTEMP;
			status = ACK_FAULT;
			break;
		}
		if (read_diag(id, &dg)) {
			ipc_send_servo_diag(id, dg.pos, dg.load,
					    (uint16_t)(dg.volt_dv * 100U),
					    (int8_t)dg.temp_c);
			if (dg.temp_c > MAX_SAFE_TEMP_C) {   /* §0.3 #5 */
				*detail = JOG_ABORT_OVERTEMP;
				status = ACK_FAULT;
				break;
			}
		}
		k_msleep(STEP_SETTLE_MS);
	}

	stop_servo(id);
	const uint8_t off = 0;

	(void)write_regs(id, REG_TORQUE_ENABLE, &off, 1);   /* leave it free */
	printk("[jog] %s after %u step(s), detail=%u, session %u/%u\n",
	       status == ACK_OK ? "done" : "ABORT", done, *detail,
	       (unsigned)session_steps, MAX_STEPS_PER_SESSION);
	return status;
}

/* ===========================================================================
 * Joystick rate mode (MSG_SET_RATE, option (a) of 2026-11-29): while a
 * fresh, non-zero yaw rate is held, drive the yaw servo in discrete
 * envelope steps (MAX_SAFE_DUR_MS at MAX_SAFE_SPEED, then stop + check).
 * The 20-step session cap does NOT apply here (it would end a game in
 * seconds); every other §0 check does. Not calibrated beyond §0: the
 * step is the verified one, only repeated.
 * =========================================================================*/

#define YAW_SERVO_ID          2U      /* bench: the only servo, ID 2 */
#define RATE_DEADBAND         200     /* |yaw| < 0.2 = idle */
#define RATE_SETTLE_MS        150U    /* after stop, before the first read */
#define RATE_DRIFT_GAP_MS     50U     /* between the two stop-check reads */
#define RATE_TORQUE_IDLE_MS   500U    /* torque off after this idle time */

static volatile int16_t rate_yaw;
static volatile uint32_t rate_ts;
static volatile bool rate_have;

extern "C" void servo_set_rate(int16_t yaw, int16_t pitch)
{
	ARG_UNUSED(pitch);   /* no pitch servo on the bench yet */
	rate_yaw = yaw;
	rate_ts = k_uptime_get_32();
	rate_have = true;
}

static bool rate_wanted(int8_t *dir)
{
	if (!rate_have || ipc_estop_latched() || ipc_mode() != MODE_MANUAL) {
		return false;
	}
	if ((uint32_t)(k_uptime_get_32() - rate_ts) > SET_RATE_DEADMAN_MS) {
		return false;
	}
	int16_t y = rate_yaw;

	if (y > -RATE_DEADBAND && y < RATE_DEADBAND) {
		return false;
	}
	/* dc-control: +yaw = right; observed: jog dir -1 = right. */
	*dir = (y > 0) ? -1 : 1;
	return true;
}

/* One envelope step for rate mode. Returns 0 or a JOG_ABORT_* reason. */
static uint16_t rate_step(uint8_t id, int8_t dir)
{
	uint16_t start, end, end2;
	uint8_t err = 0;

	if (!read_u16(id, REG_PRESENT_POS, &start, &err)) {
		return JOG_ABORT_BUS;
	}
	if (!set_wheel_speed(id, dir, MAX_SAFE_SPEED)) {
		stop_servo(id);
		return JOG_ABORT_BUS;
	}
	k_msleep(MAX_SAFE_DUR_MS);
	bool stopped_cmd = stop_servo(id);

	k_msleep(RATE_SETTLE_MS);
	bool ok = read_u16(id, REG_PRESENT_POS, &end, &err);

	k_msleep(RATE_DRIFT_GAP_MS);
	ok = ok && read_u16(id, REG_PRESENT_POS, &end2, &err);
	if (!stopped_cmd || !ok) {
		stop_servo(id);
		return JOG_ABORT_BUS;
	}
	int16_t delta = wrap_delta(start, end), drift = wrap_delta(end, end2);

	if (drift > 2 || drift < -2) {
		stop_servo(id);
		return JOG_ABORT_NOT_STOPPED;
	}
	if (delta > MAX_DELTA_PER_STEP_RAW || delta < -MAX_DELTA_PER_STEP_RAW) {
		return JOG_ABORT_DELTA;
	}
	/* "stuck" only outside the pot dead zone (position pins at 0). */
	if (delta == 0 && start != 0U && end != 0U) {
		return JOG_ABORT_NO_MOTION;
	}
	if (err & SERVO_ERR_FATAL) {
		return JOG_ABORT_OVERTEMP;
	}
	return 0;
}

/* ===========================================================================
 * Servo thread (sole owner of LPUART3): every 5 s re-scan IDs 1..5 with
 * PING; every 1 s read diagnostics of the present IDs and publish
 * MSG_SERVO_DIAG to the A55. Read-only: no torque/position/speed writes.
 * =========================================================================*/

static void publish_diag(uint8_t present, bool log)
{
	for (uint8_t id = PING_SCAN_ID_MIN; id <= PING_SCAN_ID_MAX; id++) {
		if (!(present & (1U << id))) {
			continue;
		}
		struct servo_diag dg;

		if (!read_diag(id, &dg)) {
			printk("[servo] id=%u diag read failed\n", id);
			continue;
		}
		if (log) {
			printk("[servo] id=%u pos=%u speed=%u load=%u %u.%uV %uC err=0x%02x\n",
			       id, dg.pos, dg.speed, dg.load, dg.volt_dv / 10U,
			       dg.volt_dv % 10U, dg.temp_c, dg.err);
		}
		ipc_send_servo_diag(id, dg.pos, dg.load,
				    (uint16_t)(dg.volt_dv * 100U), (int8_t)dg.temp_c);
	}
}

static uint8_t scan_servos(uint8_t present)
{
	uint8_t found = 0U;

	for (uint8_t id = PING_SCAN_ID_MIN; id <= PING_SCAN_ID_MAX; id++) {
		uint8_t resp_id = 0U;

		if (run_ping_test(id, &resp_id)) {
			found |= (uint8_t)(1U << id);
		}
	}
	if (found != present) {
		printk("[servo] present ids mask 0x%02x -> 0x%02x\n", present, found);
		for (uint8_t id = PING_SCAN_ID_MIN; id <= PING_SCAN_ID_MAX; id++) {
			if ((found & ~present) & (1U << id)) {
				preflight_dump(id);
			}
		}
	}
	return found;
}

void servo_thread(void)
{
	uint8_t present = 0U;   /* bit N = ID N answered the last scan */
	uint32_t next_diag = 0U, next_scan = 0U, diag_count = 0U;
	bool torque_on = false, rate_fault = false;
	uint32_t last_step_ms = 0U, rate_steps = 0U, bus_errs = 0U;

	while (true) {
		const uint32_t now = k_uptime_get_32();
		int8_t dir = 0;

		/* a new MODE (anything but MANUAL in between) clears a rate fault */
		if (rate_fault && ipc_mode() != MODE_MANUAL) {
			rate_fault = false;
			rate_have = false;
		}

		if (!rate_fault && (present & (1U << YAW_SERVO_ID)) && rate_wanted(&dir)) {
			if (!torque_on) {
				const uint8_t on = 1;

				torque_on = write_regs(YAW_SERVO_ID, REG_TORQUE_ENABLE, &on, 1);
				printk("[rate] torque on (%s)\n", torque_on ? "ok" : "FAILED");
				if (!torque_on) {
					rate_fault = true;
					ipc_send_alert(ALERT_STALL, YAW_SERVO_ID);
					continue;
				}
			}
			uint16_t why = rate_step(YAW_SERVO_ID, dir);

			rate_steps++;
			last_step_ms = k_uptime_get_32();
			/* §0.3 #5 while the stick is held (diag is skipped then) */
			if (!why && rate_steps % 5U == 0U) {
				struct servo_diag dg;

				if (!read_diag(YAW_SERVO_ID, &dg)) {
					why = JOG_ABORT_BUS;
				} else {
					ipc_send_servo_diag(YAW_SERVO_ID, dg.pos, dg.load,
							    (uint16_t)(dg.volt_dv * 100U),
							    (int8_t)dg.temp_c);
					if (dg.temp_c > MAX_SAFE_TEMP_C) {
						why = JOG_ABORT_OVERTEMP;
					}
				}
			}
			/* A single dropped read on the polled bus is not a fault in
			 * rate mode (stop was already sent); 3 in a row is. */
			if (why == JOG_ABORT_BUS) {
				stop_servo(YAW_SERVO_ID);
				if (++bus_errs < 3U) {
					printk("[rate] bus error %u/3 (stopped, continuing)\n",
					       (unsigned)bus_errs);
					continue;
				}
			} else if (!why) {
				bus_errs = 0U;
			}
			if (why) {
				bus_errs = 0U;
				stop_servo(YAW_SERVO_ID);
				const uint8_t off = 0;

				(void)write_regs(YAW_SERVO_ID, REG_TORQUE_ENABLE, &off, 1);
				torque_on = false;
				rate_fault = true;
				printk("[rate] ABORT reason=%u after %u steps -> latched until next MODE\n",
				       why, (unsigned)rate_steps);
				ipc_send_alert(ALERT_STALL, ((uint32_t)why << 8) | YAW_SERVO_ID);
			}
			continue;   /* keep stepping while the stick is held */
		}

		if (torque_on && (uint32_t)(now - last_step_ms) > RATE_TORQUE_IDLE_MS) {
			stop_servo(YAW_SERVO_ID);
			const uint8_t off = 0;

			(void)write_regs(YAW_SERVO_ID, REG_TORQUE_ENABLE, &off, 1);
			torque_on = false;
			printk("[rate] idle -> torque off (%u steps)\n", (unsigned)rate_steps);
			rate_steps = 0U;
			bus_errs = 0U;
		}

		if ((int32_t)(now - next_scan) >= 0) {
			present = scan_servos(present);
			next_scan = now + 5000U;
		}
		if ((int32_t)(now - next_diag) >= 0) {
			publish_diag(present, diag_count % 5U == 0U);
			diag_count++;
			next_diag = now + 1000U;
		}

		struct jog_req req;

		if (!torque_on && k_msgq_get(&jog_q, &req, K_NO_WAIT) == 0) {
			uint16_t detail = 0;
			uint8_t st;

			if (!(present & (1U << req.id))) {
				st = ACK_FAULT;
				detail = JOG_ABORT_BUS;
			} else {
				st = run_jog(&req, &detail);
			}
			ipc_send_ack(MSG_SERVO_JOG, st, detail);
		}
		k_msleep(20);
	}
}

K_THREAD_DEFINE(servo_id_thread, STACKSIZE, servo_thread, NULL, NULL, NULL,
		PRIORITY, 0, 0);

/* ===========================================================================
 * Phase A: RPMsg hello-world — see src/rpmsg_hello.c.
 *
 * The RPMsg bring-up is in a separate C file because the rpmsg_service
 * header transitively pulls in libmetal's <atomic>, which requires the
 * C++ standard library. picolibc (our libc) does not ship a C++
 * stdlib, so the rpmsg code must be in a C TU to take the libmetal
 * C branch instead. main.cpp declares the entry point with extern "C".
 * =========================================================================*/

extern "C" void rpmsg_hello_start(void);

/* ===========================================================================
 * Main thread — runs once, prints banner + initial state, then sleeps.
 * =========================================================================*/

static int print_boot_banner(void)
{
	uint32_t baud = lpuart3_read(LPUART_BAUD_OFFSET);
	uint32_t stat = lpuart3_read(LPUART_STAT_OFFSET);

	if (!device_is_ready(lpuart3_dev)) {
		printk("BOOT FAIL: lpuart3 device not ready\n");
		return -ENODEV;
	}

	/* Clock root prio 0 hook (imx93_m33_clock_init) must have run before
	 * main(). After the prio 60 baud_fixup hook, BAUD should be 0x17000001. */
	if (baud == 0U) {
		printk("BOOT FAIL: LPUART3 BAUD=0 (clock root not configured)\n");
		return -ENODEV;
	}

	/* Expected BAUD at 24 MHz clock, OSR=23, SBR=1:
	 *   BAUD = (OSR-1) << 24 | SBR = (23 << 24) | 1 = 0x17000001. */
	const bool baud_ok = (baud == 0x17000001U);

	printk("\n");
	printk("============================================================\n");
	printk(" MobTurret M33 firmware — IPC v1, servo diag + step jog\n");
	printk(" Zephyr SDK 1.0.1 / GCC 14.3.0\n");
	printk(" Console: LPUART2 -> /dev/ttyACM1 (host)\n");
	printk(" Servo bus: LPUART3 @ 0x%08x, GPIO_IO14/IO15\n",
	       (unsigned)LPUART3_BASE);
	printk("------------------------------------------------------------\n");
	printk(" LPUART3 BAUD  = 0x%08x %s\n",
	       (unsigned)baud, baud_ok ? "(1 Mbaud OK)" : "(NOT 1 Mbaud!)");
	printk(" LPUART3 STAT  = 0x%08x\n", (unsigned)stat);
	/* Common STAT bits: TDRE=1<<23, TC=1<<22, RDRF=1<<21, OR=1<<19, ... */
	if (stat & (1U << 19)) {
		printk("   ! STAT[OR] overrun flag set\n");
	}
	if (stat & (1U << 16)) {
		printk("   ! STAT[LBKDIF] LIN break detect\n");
	}
	if (stat & (1U << 15)) {
		printk("   ! STAT[MA1F] match-1\n");
	}
	if (stat & 0x000F0000U) {
		/* Clear any latched error flags (W1C). */
		*(volatile uint32_t *)(LPUART3_BASE + LPUART_STAT_OFFSET) =
			0x000F0000U;
	}
	(void)baud_ok;
	return 0;
}

int main(void)
{
	int rc = print_boot_banner();
	if (rc != 0) {
		/* Stay here so the failure is visible. */
		while (true) {
			k_msleep(1000);
		}
	}

	/* Phase A: spin up the RPMsg hello-world thread. Runs in
	 * parallel with the LPUART3 ping loop (priority 7). The OpenAMP
	 * backend's SYS_INIT brings up the IPM device + rpmsg_service
	 * before main() returns, so register_endpoint() succeeds
	 * immediately; binding waits for the A55 ioctl. */
	rpmsg_hello_start();

	while (true) {
		k_msleep(1000);
	}
	return 0;
}